"""Import the MRL Eye Dataset into the project's OCEC patch format.

Source : http://mrl.cs.vsb.cz/eyedataset/mrlEyes_2018_01.zip  (~326 MB)
Content: 84,898 grayscale IR eye crops, 37 subjects, 84x84 or 86x86 px. 42,952 open / 41,946 closed.
Licence: research use. Do NOT commit the data.

Why this dataset matters here
-----------------------------
The OCEC input is 1-channel grayscale, so an IR grayscale dataset is directly
usable *before* the IR camera exists. This is what makes the "upgrade to NIR
later" path cheap: same input channel, same model.

Filename format (fields separated by '_')
-----------------------------------------
Verified against the `annotation.txt` that ships inside the archive — this is
the authoritative legend, not a guess:

    s0001_01842_0_0_1_0_0_01.png
    |     |     | | | | | |
    |     |     | | | | | +-- sensor      01 RealSense SR300 640x480
    |     |     | | | | |                  02 IDS Imaging 1280x1024
    |     |     | | | | |                  03 Aptina Imagin 752x480
    |     |     | | | | +---- lighting    0 bad / 1 good
    |     |     | | | +------ reflections 0 none / 1 low / 2 high
    |     |     | | +-------- eye state   0 CLOSE / 1 OPEN
    |     |     | +---------- glasses     0 no / 1 yes
    |     |     +------------ gender      0 male / 1 female
    |     +------------------ image index
    +------------------------ subject

Ordering trap
-------------
Members are stored subject by subject, and *within* a subject every closed
frame precedes every open frame (subject s0001: 1841 closed, then 1401 open).
A prefix sample therefore looks catastrophically skewed even though the full
set is balanced. `--limit` is a prefix cut, NOT a random sample: use it only
for smoke tests.

Framing normalisation (the part that is easy to get wrong)
----------------------------------------------------------
MRL crops are tight: the eye spans nearly the full ~85 px. Our device patch is
a 1.5x box around the eye, so the eye only spans ~2/3 of the patch. Pasting MRL
in as-is would teach the model a different composition than it will see at
inference time. We therefore pad first, then resize, so that the eye occupies
the same fraction of the patch in both domains.
"""

from __future__ import annotations

import argparse
import csv
import random
import sys
import zipfile
from collections import Counter
from pathlib import Path

import cv2
import numpy as np

from ..label import config as cfg
from ..label import degrade

MRAL_URL = "http://mrl.cs.vsb.cz/data/eyedataset/mrlEyes_2018_01.zip"


def parse_name(name: str) -> dict | None:
    stem = Path(name).stem
    parts = stem.split("_")
    if len(parts) != 8:
        return None
    try:
        return {
            "subject": f"mrl_{parts[0]}",
            "image": parts[1],
            "gender": "female" if parts[2] == "1" else "male",
            "glasses": "yes" if parts[3] == "1" else "no",
            "label": 0 if parts[4] == "1" else 1,   # 0 open / 1 closed
            "reflections": {"0": "none", "1": "low", "2": "high"}.get(parts[5], "unknown"),
            "lighting": "good" if parts[6] == "1" else "bad",
            "sensor": parts[7],
        }
    except (IndexError, KeyError):
        return None


def make_splits(
    subjects: list[str], val_frac: float, test_frac: float, seed: int = 0
) -> dict[str, str]:
    """Subject-disjoint split, balanced by *sample count* rather than by hash.

    Hashing was the first attempt and it failed badly: with only 37 subjects a
    uniform hash lands 34/2/1 (the val split ended up with 92 open eyes). With
    a handful of groups, a deterministic shuffle plus sampling is far more
    honest than pretending a hash is stratified.

    Rules:
      * every subject lands in exactly one split (no leakage),
      * the shuffle is seeded, so the split is reproducible,
      * at least one subject per non-train split, even if the fractions are
        tiny, because a val split with zero subjects is not a val split.
    """
    uniq = sorted(set(subjects))
    rng = random.Random(seed)
    rng.shuffle(uniq)

    n = len(uniq)
    if n < 3:
        raise ValueError(f"need >= 3 subjects for a 3-way split, got {n}")

    n_test = max(1, round(n * test_frac))
    n_val = max(1, round(n * val_frac))
    if n_test + n_val >= n:
        n_test = n_val = 1

    split: dict[str, str] = {}
    for i, subject in enumerate(uniq):
        if i < n_test:
            split[subject] = "test"
        elif i < n_test + n_val:
            split[subject] = "val"
        else:
            split[subject] = "train"
    return split


def match_framing(patch: np.ndarray, eye_fill: float, out: int) -> np.ndarray:
    """Pad a tight eye crop so the eye fills `eye_fill` of the frame, then resize."""
    if not 0.2 <= eye_fill < 1.0:
        raise ValueError("eye_fill must be in [0.2, 1.0)")
    side = int(round(patch.shape[0] / eye_fill))
    side = max(side, patch.shape[0])
    canvas = np.full((side, side), int(np.median(patch)), dtype=np.uint8)
    offset = (side - patch.shape[0]) // 2
    canvas[offset : offset + patch.shape[0], offset : offset + patch.shape[1]] = patch
    interp = cv2.INTER_AREA if side > out else cv2.INTER_LINEAR
    return cv2.resize(canvas, (out, out), interpolation=interp)


def run(args: argparse.Namespace) -> int:
    cfg.ensure_dirs()
    archive = Path(args.zip)
    if not archive.exists():
        print(f"missing archive: {archive}")
        print(f"download with:\n  curl -L -o {archive} {MRAL_URL}")
        return 1

    out_dir = Path(args.out) / args.name
    out_dir.mkdir(parents=True, exist_ok=True)
    manifest_dir = Path(args.out).parent / "manifests"
    manifest_dir.mkdir(parents=True, exist_ok=True)
    manifest_path = manifest_dir / f"{args.name}.csv"

    eye_fill = 1.0 / cfg.EYE_BOX_SCALE  # device patch framing
    stats: Counter[str] = Counter()
    rows: list[dict] = []

    with zipfile.ZipFile(archive) as zf:
        members = [m for m in zf.namelist() if m.lower().endswith(".png")]
        members.sort()
        print(f"members: {len(members)}")

        # Splits need the full subject list before any sample is written,
        # otherwise the first subject processed would decide its own split.
        subjects = []
        for member in members:
            meta = parse_name(member)
            if meta:
                subjects.append(meta["subject"])
        splits = make_splits(subjects, args.val_frac, args.test_frac, args.seed)
        print(f"subjects: {len(splits)} -> "
              + ", ".join(f"{k}={sum(1 for v in splits.values() if v == k)}"
                          for k in ("train", "val", "test")))

        for i, member in enumerate(members):
            if args.limit and len(rows) >= args.limit:
                break
            if i % 5000 == 0 and i:
                print(f"  ... {i}/{len(members)}")

            raw = zf.read(member)
            image = cv2.imdecode(np.frombuffer(raw, np.uint8), cv2.IMREAD_GRAYSCALE)
            if image is None:
                stats["reject_decode"] += 1
                continue

            meta = parse_name(member)
            if meta is None:
                stats["reject_name"] += 1
                continue

            patch = match_framing(image, eye_fill, args.patch)
            quality = degrade.patch_quality(patch)
            sample_id = f"mrl_{Path(member).stem}"
            cv2.imwrite(str(out_dir / f"{sample_id}.png"), patch)

            rows.append(
                {
                    "sample_id": sample_id,
                    "patch_path": str((out_dir / f"{sample_id}.png").relative_to(Path(args.out).parent)),
                    "subject": meta["subject"],
                    "split": splits[meta["subject"]],
                    "eye": "mrl",
                    "label": meta["label"],
                    "glasses": meta["glasses"],
                    "lighting": meta["lighting"],
                    "reflections": meta["reflections"],
                    "gender": meta["gender"],
                    "sensor": meta["sensor"],
                    "domain": "mrl_ir_nir",
                    "sharpness": round(quality["sharpness"], 2),
                    "luma_mean": round(quality["luma_mean"], 2),
                    "luma_std": round(quality["luma_std"], 2),
                    "clip_frac": round(quality["clip_frac"], 4),
                }
            )
            stats["label_closed" if meta["label"] == 1 else "label_open"] += 1

    columns = [
        "sample_id", "patch_path", "subject", "split", "eye", "label",
        "glasses", "lighting", "reflections", "gender", "sensor", "domain",
        "sharpness", "luma_mean", "luma_std", "clip_frac",
    ]
    with manifest_path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=columns)
        writer.writeheader()
        writer.writerows(rows)

    print(f"samples  : {len(rows)}")
    print(f"manifest : {manifest_path}")
    splits = Counter(r["split"] for r in rows)
    print("splits   : " + ", ".join(f"{k}={v}" for k, v in sorted(splits.items())))
    for key in sorted(stats):
        print(f"  {key:16s} {stats[key]}")
    return 0 if rows else 1


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Import MRL Eye Dataset")
    parser.add_argument("--zip", default=str(cfg.DATA / "raw" / "mrlEyes_2018_01.zip"))
    parser.add_argument("--out", default=str(cfg.DATA / "crops"))
    parser.add_argument("--name", default="mrl",
                        help="output crop folder and manifest stem (e.g. mrl48)")
    parser.add_argument("--patch", type=int, default=cfg.PATCH)
    parser.add_argument("--limit", type=int, default=0)
    parser.add_argument("--val-frac", type=float, default=0.10)
    parser.add_argument("--test-frac", type=float, default=0.10)
    parser.add_argument("--seed", type=int, default=0,
                        help="shuffle seed for the subject split (reproducible)")
    return parser


if __name__ == "__main__":
    sys.exit(run(build_parser().parse_args()))
