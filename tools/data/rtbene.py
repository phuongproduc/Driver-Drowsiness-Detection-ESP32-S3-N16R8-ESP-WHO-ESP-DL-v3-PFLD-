"""Import the RT-BENE eye patches into the project's OCEC patch format.

Source : https://zenodo.org/records/3685316
Content: 17 subjects, 243,714 eye images (218,548 open, 10,444 closed,
         14,722 uncertain) from the "noglasses" part of RT-GENE.
Licence: CC BY-NC-SA 4.0 -- research use, commercial use NOT permitted.
         Do not redistribute the data.

Why this dataset is the first addition after MRL
------------------------------------------------
MRL is infrared and balanced, but it is still only 37 subjects from one
acquisition family. RT-BENE adds *visible-light* natural-appearance eye patches
with subject IDs and an official subject-disjoint 3-fold split. It does not
replace a target-camera test set, but it is the cheapest way to check whether
the eye-state model has learned eyelids rather than the MRL IR texture.

Labels
------
The label CSV is per frame (left-eye filename) with

    0.0  open
    1.0  blink / closed
    0.5  annotator disagreement -> label -1, kept for audit but never trained

The right-eye crop for the same frame index gets the same label.  The dataset
does not provide a separate right-eye annotation file.

Split policy
------------
RT-BENE's metadata marks four subjects as `validation` and one as `discarded`.
The remaining twelve are split into three folds.  For a fixed, subject-disjoint
train/val/test run:

    validation subjects          -> test
    training subjects, fold 0    -> val
    training subjects, fold 1/2  -> train
    discarded subject            -> skipped

`fold` is kept in the manifest so a later grouped-CV run can use the official
3-fold split instead.

Framing
-------
RT-BENE patches are tight and not square (typically 60x36).  MRL's `match_framing`
assumes a square crop, so this module uses a rectangular version: pad the tight
crop to a square of its larger side, then pad to 1/EYE_BOX_SCALE of the frame so
the eye occupies the same fraction as on the device.
"""

from __future__ import annotations

import argparse
import csv
import os
import sys
import tarfile
from collections import Counter
from pathlib import Path

import cv2
import numpy as np

from ..label import config as cfg
from ..label import degrade

RTBENE_RECORD = "3685316"
RTBENE_BASE = f"https://zenodo.org/records/{RTBENE_RECORD}/files"


def parse_label(raw: str) -> int:
    """Map RT-BENE's 0.0/0.5/1.0 annotation to 0/ -1 /1."""
    try:
        value = float(raw)
    except (TypeError, ValueError):
        return -1
    if value <= 0.25:
        return 0
    if value >= 0.75:
        return 1
    return -1


def parse_index(name: str) -> int | None:
    """Extract the numeric frame index from left_000123_rgb.png."""
    stem = Path(name).stem
    parts = stem.split("_")
    if len(parts) < 3:
        return None
    try:
        return int(parts[1])
    except ValueError:
        return None


def match_framing_rect(patch: np.ndarray, eye_fill: float, out: int) -> np.ndarray:
    """Pad a tight, possibly rectangular eye crop to the device framing."""
    if not 0.2 <= eye_fill < 1.0:
        raise ValueError("eye_fill must be in [0.2, 1.0)")
    height, width = patch.shape[:2]
    tight = max(height, width)
    side = max(tight, int(round(tight / eye_fill)))
    canvas = np.full((side, side), int(np.median(patch)), dtype=np.uint8)
    y0 = (side - height) // 2
    x0 = (side - width) // 2
    canvas[y0 : y0 + height, x0 : x0 + width] = patch
    interp = cv2.INTER_AREA if side > out else cv2.INTER_LINEAR
    return cv2.resize(canvas, (out, out), interpolation=interp)


def read_subjects(path: Path) -> list[dict]:
    """Read rt_bene_subjects.csv.

    Columns are:
        id, label csv, left path, right path, category, fold
    The CSV has no header.
    """
    rows: list[dict] = []
    with path.open(newline="", encoding="utf-8") as handle:
        for raw in csv.reader(handle):
            if len(raw) < 6:
                continue
            sid = raw[0].strip()
            if not sid.isdigit():
                continue
            rows.append(
                {
                    "id": int(sid),
                    "subject": f"s{int(sid):03d}",
                    "labels": raw[1].strip(),
                    "left": raw[2].strip(),
                    "right": raw[3].strip(),
                    "category": raw[4].strip(),
                    "fold": int(raw[5]),
                }
            )
    return rows


def split_for(category: str, fold: int) -> str | None:
    if category == "validation":
        return "test"
    if category == "training":
        return "val" if fold == 0 else "train"
    return None


def read_labels(path: Path) -> list[tuple[int, int, float]]:
    """Return (frame_idx, label, label_raw) for every annotated frame."""
    out: list[tuple[int, int, float]] = []
    with path.open(newline="", encoding="utf-8") as handle:
        for raw in csv.reader(handle):
            if len(raw) < 2:
                continue
            idx = parse_index(raw[0].strip())
            if idx is None:
                continue
            try:
                raw_label = float(raw[1])
            except ValueError:
                raw_label = 0.5
            out.append((idx, parse_label(str(raw_label)), raw_label))
    return out


def tar_members(archive: Path) -> dict[tuple[str, int], tarfile.TarInfo]:
    """Map (eye, frame_idx) -> tar member for all PNGs in the archive."""
    members: dict[tuple[str, int], tarfile.TarInfo] = {}
    with tarfile.open(archive) as tf:
        for member in tf.getmembers():
            if not member.isfile() or not member.name.lower().endswith(".png"):
                continue
            normalized = member.name.replace("\\", "/")
            if "/left/" in normalized:
                eye = "left"
            elif "/right/" in normalized:
                eye = "right"
            else:
                continue
            idx = parse_index(normalized.rsplit("/", 1)[-1])
            if idx is not None:
                members[(eye, idx)] = member
    return members


def run(args: argparse.Namespace) -> int:
    cfg.ensure_dirs()
    raw_dir = Path(args.raw)
    meta_dir = raw_dir / "meta"
    subjects_csv = meta_dir / "rt_bene_subjects.csv"
    if not subjects_csv.exists():
        print(f"missing metadata: {subjects_csv}")
        print(f"download with:\n  curl -L -o {subjects_csv} {RTBENE_BASE}/rt_bene_subjects.csv?download=1")
        return 1

    data_root = cfg.DATA.resolve()
    out_dir = (Path(args.out) / "rtbene").resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    manifest_path = Path(args.manifest)
    manifest_path.parent.mkdir(parents=True, exist_ok=True)

    wanted = set(args.subjects) if args.subjects else None
    eye_fill = 1.0 / cfg.EYE_BOX_SCALE
    stats: Counter[str] = Counter()
    rows: list[dict] = []

    subjects = read_subjects(subjects_csv)
    for meta in subjects:
        subject = meta["subject"]
        if wanted is not None and subject not in wanted:
            continue
        split = split_for(meta["category"], meta["fold"])
        if split is None:
            stats["subject_discarded"] += 1
            print(f"  skip {subject}: {meta['category']}")
            continue

        archive = raw_dir / f"{subject}_noglasses_eyes.tar"
        labels_path = meta_dir / meta["labels"]
        if not archive.exists():
            stats["subject_missing_tar"] += 1
            print(f"  skip {subject}: missing {archive.name}")
            continue
        if not labels_path.exists():
            stats["subject_missing_labels"] += 1
            print(f"  skip {subject}: missing {labels_path.name}")
            continue

        labels = read_labels(labels_path)
        members = tar_members(archive)
        print(f"  {subject}: {len(labels)} frames, split={split}, fold={meta['fold']}")
        used = 0
        with tarfile.open(archive) as tf:
            for frame_idx, label, label_raw in labels:
                if args.limit_per_subject and used >= args.limit_per_subject:
                    break
                left_member = members.get(("left", frame_idx))
                right_member = members.get(("right", frame_idx))
                if left_member is None or right_member is None:
                    stats["missing_eye_pair"] += 1
                    continue
                for eye, member in (("left", left_member), ("right", right_member)):
                    handle = tf.extractfile(member)
                    if handle is None:
                        stats["reject_extract"] += 1
                        continue
                    image = cv2.imdecode(
                        np.frombuffer(handle.read(), np.uint8), cv2.IMREAD_GRAYSCALE
                    )
                    if image is None:
                        stats["reject_decode"] += 1
                        continue
                    patch = match_framing_rect(image, eye_fill, args.patch)
                    quality = degrade.patch_quality(patch)
                    sample_id = f"rtbene_{subject}_{frame_idx:06d}_{eye}"
                    patch_path = out_dir / f"{sample_id}.png"
                    cv2.imwrite(str(patch_path), patch)
                    rows.append(
                        {
                            "sample_id": sample_id,
                            "patch_path": os.path.relpath(patch_path, data_root),
                            "subject": f"rtbene_{subject}",
                            "split": split,
                            "fold": meta["fold"],
                            "eye": eye,
                            "label": label,
                            "label_raw": label_raw,
                            "glasses": "no",
                            "lighting": "unknown",
                            "reflections": "unknown",
                            "gender": "unknown",
                            "sensor": "rgb",
                            "domain": "rtbene_visible_noglasses",
                            "frame_idx": frame_idx,
                            "t_sec": round(frame_idx / 30.0, 3),
                            "sharpness": round(quality["sharpness"], 2),
                            "luma_mean": round(quality["luma_mean"], 2),
                            "luma_std": round(quality["luma_std"], 2),
                            "clip_frac": round(quality["clip_frac"], 4),
                        }
                    )
                    stats["label_closed" if label == 1 else "label_open" if label == 0 else "label_uncertain"] += 1
                used += 1

    columns = [
        "sample_id",
        "patch_path",
        "subject",
        "split",
        "fold",
        "eye",
        "label",
        "label_raw",
        "glasses",
        "lighting",
        "reflections",
        "gender",
        "sensor",
        "domain",
        "frame_idx",
        "t_sec",
        "sharpness",
        "luma_mean",
        "luma_std",
        "clip_frac",
    ]
    with manifest_path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=columns)
        writer.writeheader()
        writer.writerows(rows)

    print(f"\nsamples  : {len(rows)}")
    print(f"manifest : {manifest_path}")
    split_counts = Counter(r["split"] for r in rows)
    print("splits   : " + ", ".join(f"{k}={v}" for k, v in sorted(split_counts.items())))
    for key in sorted(stats):
        print(f"  {key:24s} {stats[key]}")
    return 0 if rows else 1


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Import RT-BENE eye patches")
    parser.add_argument("--raw", default=str(cfg.DATA / "raw" / "rtbene"))
    parser.add_argument("--out", default=str(cfg.DATA / "crops"))
    parser.add_argument("--manifest", default=str(cfg.DATA / "manifests" / "rtbene.csv"))
    parser.add_argument("--patch", type=int, default=cfg.PATCH)
    parser.add_argument(
        "--subjects",
        nargs="*",
        default=None,
        help="subject ids to import, e.g. s000 s001 (default: all downloaded)",
    )
    parser.add_argument(
        "--limit-per-subject",
        type=int,
        default=0,
        help="smoke-test only: import N frames per subject",
    )
    return parser


if __name__ == "__main__":
    sys.exit(run(build_parser().parse_args()))
