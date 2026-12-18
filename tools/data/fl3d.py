"""Import FL3D (Frame Level Driver Drowsiness Detection).

Source : https://www.kaggle.com/datasets/matjazmuc/frame-level-driver-drowsiness-detection-fl3d
Author : Matjaz Muc (FL3D), built from NITYMED
Licence: CC BY-SA 4.0

Why this dataset
----------------
NITYMED is night-time, in-car video from a dashboard camera. FL3D samples
frames from it and gives every frame one of three labels: alert, microsleep,
yawning. The microsleep class contains only frames where the driver's eyes are
closed; blinks were removed. Alert frames are the normal open-eye driving state.
Yawning frames are kept in the manifest with label -1 because the eyes may be
open or closed, so they cannot be used as an eye-state label.

This is target-domain evidence for the *drowsiness task*: night driving,
visible-light cabin, multiple drivers, glasses present in the source. It is not
the project's own camera and it is not a per-eye human annotation. It is also
not fully subject-disjoint: the dataset card says the five held-out videos
contain three new drivers and two repeat drivers. Report the held-out result as
"5 held-out video IDs (3 new, 2 repeat)" unless the repeat drivers are removed.

The importer crops one square around each of the two eye landmarks supplied by
FL3D. The square side is ``--eye-scale`` times the inter-ocular distance. The
default 0.604 matches the target manifests' box_side / iod_px ratio, so the
patches go through the same framing as the deployment camera.
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import re
from collections import Counter
from pathlib import Path

import cv2

from ..label import config as cfg
from ..label import degrade

STATES = {"alert": 0, "microsleep": 1, "yawning": -1}
DEFAULT_ROOT = cfg.DATA / "raw" / "fl3d" / "classification_frames"


def frame_index(name: str) -> int:
    match = re.search(r"frame(\d+)", name)
    return int(match.group(1)) if match else -1


def crop_square(image, cx: float, cy: float, side: int):
    height, width = image.shape[:2]
    side = int(side)
    if side < 8 or side > min(width, height):
        return None
    x0 = int(round(cx - side / 2.0))
    y0 = int(round(cy - side / 2.0))
    x0 = max(0, min(x0, width - side))
    y0 = max(0, min(y0, height - side))
    return image[y0 : y0 + side, x0 : x0 + side], (x0, y0, side)


def image_path(root: Path, key: str) -> Path:
    rel = key[2:] if key.startswith("./") else key
    return root.parent / rel


def run(args: argparse.Namespace) -> int:
    root = Path(args.root)
    annotations = Path(args.annotations) if args.annotations else root / f"annotations_{args.split}.json"
    if not annotations.exists():
        print(f"missing annotations: {annotations}")
        return 1

    out_root = Path(args.out).resolve()
    crop_dir = out_root / "crops" / "fl3d"
    crop_dir.mkdir(parents=True, exist_ok=True)
    manifest_path = Path(args.manifest)
    manifest_path.parent.mkdir(parents=True, exist_ok=True)

    payload = json.loads(annotations.read_text(encoding="utf-8"))
    print(f"annotations: {annotations}")
    print(f"frames     : {len(payload)}")
    print(f"split      : {args.split}")

    rows: list[dict] = []
    stats: Counter[str] = Counter()
    for key, item in payload.items():
        if args.limit and len(rows) >= args.limit:
            break

        state = str(item.get("driver_state", "")).lower()
        if state not in STATES:
            stats["unknown_state"] += 1
            continue
        landmarks = item.get("landmarks") or []
        if len(landmarks) < 2:
            stats["no_eye_landmarks"] += 1
            continue

        path = image_path(root, key)
        image = cv2.imread(str(path), cv2.IMREAD_GRAYSCALE)
        if image is None:
            stats["bad_image"] += 1
            continue

        (lx, ly), (rx, ry) = landmarks[0], landmarks[1]
        iod = math.dist((lx, ly), (rx, ry))
        if not math.isfinite(iod) or iod < 4.0:
            stats["tiny_iod"] += 1
            continue
        side = max(8, int(round(args.eye_scale * iod)))
        fidx = frame_index(Path(key).name)
        subject = path.parent.name
        label = STATES[state]

        frame_rows: list[dict] = []
        for eye_idx, (cx, cy) in enumerate(((lx, ly), (rx, ry))):
            cropped = crop_square(image, cx, cy, side)
            if cropped is None:
                stats["bad_crop"] += 1
                continue
            patch, (x0, y0, side_used) = cropped
            patch = cv2.resize(patch, (args.patch, args.patch), interpolation=cv2.INTER_AREA)
            quality = degrade.patch_quality(patch)
            sample_id = f"fl3d_{subject}_{fidx:05d}_{eye_idx}"
            patch_rel = Path("crops") / "fl3d" / f"{sample_id}.png"
            cv2.imwrite(str(out_root / patch_rel), patch)
            frame_rows.append(
                {
                    "sample_id": sample_id,
                    "source": "fl3d",
                    "frame_idx": fidx,
                    "t_sec": round(fidx / args.fps, 3),
                    "eye": "left" if eye_idx == 0 else "right",
                    "subject": subject,
                    "split": args.split,
                    "condition": "night_drive",
                    "glasses": "",
                    "label": label,
                    "ear": "",
                    "iod_px": round(iod, 1),
                    "fit_scale": 1.0,
                    "pitch_proxy": "",
                    "yaw_proxy": "",
                    "roll_deg": "",
                    "box_x": x0,
                    "box_y": y0,
                    "box_side": side_used,
                    "sharpness": round(quality["sharpness"], 2),
                    "luma_mean": round(quality["luma_mean"], 2),
                    "luma_std": round(quality["luma_std"], 2),
                    "clip_frac": round(quality["clip_frac"], 4),
                    "patch_path": str(patch_rel).replace("\\", "/"),
                    "driver_state": state,
                    "annotation_split": annotations.stem.replace("annotations_", ""),
                    "domain": "nitymed_night_drive_facecrop",
                    "frame_name": key,
                }
            )
        if len(frame_rows) != 2:
            stats["incomplete_pair"] += 1
        rows.extend(frame_rows)
        stats[f"state_{state}"] += 1

    columns = list(cfg.MANIFEST_COLUMNS) + [
        "driver_state",
        "annotation_split",
        "domain",
        "frame_name",
    ]
    with manifest_path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=columns)
        writer.writeheader()
        writer.writerows(rows)

    print(f"patches    : {len(rows)}")
    print(f"manifest   : {manifest_path}")
    if rows:
        labels = Counter(row["label"] for row in rows)
        print("eye labels : " + ", ".join(f"{k}={labels[k]}" for k in sorted(labels)))
        print(
            "states     : "
            + ", ".join(
                f"{k}={v}" for k, v in sorted(Counter(r['driver_state'] for r in rows).items())
            )
        )
        print(f"video ids  : {len({row['subject'] for row in rows})} (held-out video IDs, not verified participant IDs)")
        print(
            "note       : yawning rows are label -1 and are ignored by eval_domain; "
            "microsleep is closed-eye, alert is open-eye"
        )
    for key in sorted(stats):
        if key.startswith("state_"):
            continue
        print(f"  {key:18s} {stats[key]}")
    return 0 if rows else 1


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Import FL3D frame-level driver state data")
    parser.add_argument("--root", default=str(DEFAULT_ROOT))
    parser.add_argument("--annotations", default="")
    parser.add_argument("--split", default="test", choices=["train", "val", "test", "holdout"])
    parser.add_argument("--out", default=str(cfg.DATA))
    parser.add_argument("--manifest", default="")
    parser.add_argument("--patch", type=int, default=48)
    parser.add_argument("--eye-scale", type=float, default=0.604)
    parser.add_argument("--fps", type=float, default=25.0)
    parser.add_argument("--limit", type=int, default=0, help="stop after this many eye patches (smoke tests only)")
    args = parser.parse_args()
    if not args.manifest:
        args.manifest = str(cfg.DATA / "manifests" / f"fl3d_{args.split}.csv")
    return args


def main() -> int:
    return run(build_parser())


if __name__ == "__main__":
    raise SystemExit(main())
