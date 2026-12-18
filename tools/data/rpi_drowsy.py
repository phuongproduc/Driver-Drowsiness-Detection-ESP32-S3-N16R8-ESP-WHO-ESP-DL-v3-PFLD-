"""Import the Bina Nusantara / Raspberry Pi 5 drowsiness dataset.

Source : https://data.mendeley.com/datasets/chvz7vh2dc/1
DOI    : 10.17632/chvz7vh2dc.1
Licence: CC BY 4.0 (the article and the Mendeley record both state this).
Content: 32 participants, five illumination levels (0, 28, 45, 86, 615 lux),
         640x480 @ 30 fps, Camera Module 3 on a vehicle dashboard at 60 cm,
         visible + 850 nm IR.  The archive used here is ``other_testing.zip``:
         47 sessions, 16,844 extracted frames and per-frame eye/mouth boxes.

Why this dataset matters
------------------------
This is the first public dataset that matches the *deployment geometry* closely
enough to be called an external target-domain proxy: vehicle dashboard, 60 cm
face distance, 640x480, 30 fps, day/night with 850 nm IR, Southeast Asian
participants and glasses/hijab/hat variants.  It is not the project's own
camera, not Vietnamese drivers, and not real driving (the vehicle is
stationary).  It is therefore a target-domain proxy, not a target-domain claim.

Critical caveat: no subject IDs
-------------------------------
The archive names sessions by timestamp.  The paper says 32 participants and
the 47 sessions include repeated captures, but the public files do not contain a
participant ID.  Consequently a split here can be *session-disjoint* but not
*subject-disjoint*.  Do not report its per-session spread as a 32-subject
generalisation result.  It is still useful for:
  * zero-shot target-domain accuracy / calibration,
  * day/night and accessory breakdowns,
  * checking whether the MRL-only model's operating point survives the target
    framing and illumination.

Labels
------
Eye boxes use the Indonesian labels preserved from the source:
``mata_terbuka`` = open, ``mata_terpejam`` = closed.  The mouth boxes
(``menguap`` / ``tidak_menguap``) are ignored by this importer.
"""

from __future__ import annotations

import argparse
import csv
import json
import re
import sys
import zipfile
from collections import Counter
from pathlib import Path

import cv2
import numpy as np

from ..label import config as cfg
from ..label import degrade
from .rtbene import match_framing_rect

EYE_LABELS = {"mata_terbuka": 0, "mata_terpejam": 1}
DEFAULT_ZIP = cfg.DATA / "raw" / "rpi_drowsy" / "other_testing.zip"


def frame_index(name: str) -> int:
    match = re.search(r"frame_(\d+)", name)
    return int(match.group(1)) if match else 0


def session_id(folder: str) -> str:
    """Turn 'other_testing/output_video_20250127_064004' into a stable id."""
    name = Path(folder.replace("\\", "/")).name
    match = re.search(r"(\d{8}_\d{6})", name)
    return f"rpi_{match.group(1)}" if match else f"rpi_{name}"


def load_sessions(zf: zipfile.ZipFile) -> list[tuple[str, str]]:
    labels = [
        name
        for name in zf.namelist()
        if name.endswith("/output.labels") and "__MACOSX" not in name
    ]
    return [(name.rsplit("/", 1)[0], name) for name in sorted(labels)]


def read_label_file(zf: zipfile.ZipFile, member: str) -> dict:
    return json.loads(zf.read(member).decode("utf-8"))


def clamp_box(box: dict, width: int, height: int) -> tuple[int, int, int, int] | None:
    x = int(round(float(box.get("x", 0))))
    y = int(round(float(box.get("y", 0))))
    w = int(round(float(box.get("width", 0))))
    h = int(round(float(box.get("height", 0))))
    x0, y0 = max(0, x), max(0, y)
    x1, y1 = min(width, x + w), min(height, y + h)
    if x1 - x0 < 8 or y1 - y0 < 8:
        return None
    return x0, y0, x1, y1


def run(args: argparse.Namespace) -> int:
    cfg.ensure_dirs()
    archive = Path(args.zip)
    if not archive.exists():
        print(f"missing archive: {archive}")
        print("download with:")
        print(
            "  curl -L -o data/raw/rpi_drowsy/other_testing.zip "
            "https://data.mendeley.com/public-files/datasets/chvz7vh2dc/"
            "files/0194ae03-b9bd-4c95-a6a2-080c5338594e/file_downloaded"
        )
        return 1

    crop_root = (Path(args.out) / "crops" / "rpi_drowsy").resolve()
    crop_root.mkdir(parents=True, exist_ok=True)
    manifest_path = Path(args.manifest)
    manifest_path.parent.mkdir(parents=True, exist_ok=True)
    eye_fill = 1.0 / cfg.EYE_BOX_SCALE

    stats: Counter[str] = Counter()
    rows: list[dict] = []
    seen_sessions = 0

    with zipfile.ZipFile(archive) as zf:
        sessions = load_sessions(zf)
        print(f"label files: {len(sessions)}")
        for folder, label_member in sessions:
            if args.session and args.session not in folder:
                continue
            if args.limit_sessions and seen_sessions >= args.limit_sessions:
                break
            seen_sessions += 1
            sid = session_id(folder)
            try:
                payload = read_label_file(zf, label_member)
            except (OSError, ValueError) as exc:
                print(f"[WARN] {label_member}: {exc}")
                stats["bad_label_file"] += 1
                continue

            for item in payload.get("files", []):
                name = item.get("name") or Path(item.get("path", "")).name
                if not name:
                    continue
                boxes = [
                    b
                    for b in item.get("boundingBoxes", [])
                    if b.get("label") in EYE_LABELS
                ]
                if not boxes:
                    stats["no_eye_box"] += 1
                    continue
                image_member = f"{folder}/{name}"
                try:
                    raw = zf.read(image_member)
                except KeyError:
                    stats["missing_image"] += 1
                    continue
                image = cv2.imdecode(np.frombuffer(raw, np.uint8), cv2.IMREAD_GRAYSCALE)
                if image is None:
                    stats["bad_image"] += 1
                    continue
                height, width = image.shape[:2]
                boxes = sorted(
                    ((box, clamp_box(box, width, height)) for box in boxes),
                    key=lambda pair: pair[1][0] if pair[1] else 10**9,
                )
                centers: list[float] = []
                frame_rows: list[dict] = []
                for eye_idx, (box, rect) in enumerate(boxes):
                    if rect is None:
                        stats["tiny_box"] += 1
                        continue
                    x0, y0, x1, y1 = rect
                    patch = image[y0:y1, x0:x1]
                    if patch.size == 0:
                        stats["empty_crop"] += 1
                        continue
                    patch = match_framing_rect(patch, eye_fill, args.patch)
                    quality = degrade.patch_quality(patch)
                    label = EYE_LABELS[str(box["label"])]
                    fidx = frame_index(name)
                    sample_id = f"{sid}_{fidx:05d}_{eye_idx}"
                    patch_rel = Path("crops") / "rpi_drowsy" / f"{sample_id}.png"
                    cv2.imwrite(str(Path(args.out).resolve() / patch_rel), patch)
                    row = {
                        "sample_id": sample_id,
                        "source": "rpi_drowsy",
                        "frame_idx": fidx,
                        "t_sec": round(fidx / 30.0, 3),
                        "eye": "left" if eye_idx == 0 else ("right" if eye_idx == 1 else f"eye{eye_idx}"),
                        "subject": sid,
                        "split": "test",
                        "condition": "",
                        "glasses": "",
                        "label": label,
                        "ear": "",
                        "iod_px": float("nan"),
                        "fit_scale": 1.0,
                        "pitch_proxy": "",
                        "yaw_proxy": "",
                        "roll_deg": "",
                        "box_x": x0,
                        "box_y": y0,
                        "box_side": max(x1 - x0, y1 - y0),
                        "sharpness": round(quality["sharpness"], 2),
                        "luma_mean": round(quality["luma_mean"], 2),
                        "luma_std": round(quality["luma_std"], 2),
                        "clip_frac": round(quality["clip_frac"], 4),
                        "patch_path": str(patch_rel).replace("\\", "/"),
                        "session": sid,
                        "domain": "rpi5_vehicle_ir_visible",
                        "frame_name": name,
                    }
                    frame_rows.append(row)
                    centers.append((x0 + x1) / 2.0)
                    stats["label_closed" if label == 1 else "label_open"] += 1
                    if quality["luma_mean"] < cfg.LUMA_MIN:
                        stats["crop_dark"] += 1
                    if quality["sharpness"] < cfg.MIN_SHARPNESS:
                        stats["crop_blur"] += 1
                if len(centers) >= 2:
                    iod = abs(centers[1] - centers[0])
                    for row in frame_rows:
                        row["iod_px"] = round(iod, 1)
                rows.extend(frame_rows)
                if args.max_frames and len(rows) >= args.max_frames:
                    break
            if args.max_frames and len(rows) >= args.max_frames:
                break
            print(f"  {sid}: {len(rows)} patches", flush=True)

    columns = list(cfg.MANIFEST_COLUMNS) + ["session", "domain", "frame_name"]
    with manifest_path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=columns)
        writer.writeheader()
        writer.writerows(rows)

    print(f"sessions : {seen_sessions}")
    print(f"samples  : {len(rows)}")
    print(f"manifest : {manifest_path}")
    if rows:
        print(
            "labels   : "
            + ", ".join(
                f"{k}={v}" for k, v in sorted(Counter(r["label"] for r in rows).items())
            )
        )
        print(
            "subjects : "
            + str(len({r["subject"] for r in rows}))
            + " (sessions; NOT participant IDs)"
        )
    for key in sorted(stats):
        print(f"  {key:18s} {stats[key]}")
    return 0 if rows else 1


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Import Raspberry Pi 5 drowsiness data")
    parser.add_argument("--zip", default=str(DEFAULT_ZIP))
    parser.add_argument("--out", default=str(cfg.DATA))
    parser.add_argument("--manifest", default=str(cfg.DATA / "manifests" / "rpi_drowsy.csv"))
    parser.add_argument("--patch", type=int, default=cfg.PATCH)
    parser.add_argument("--session", default="", help="only folders containing this text")
    parser.add_argument("--limit-sessions", type=int, default=0)
    parser.add_argument("--max-frames", type=int, default=0)
    return parser


if __name__ == "__main__":
    sys.exit(run(build_parser().parse_args()))
