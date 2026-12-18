"""Import the Eyeblink8 videos into the project's eye-patch format.

Source : https://www.blinkingmatters.com/research
Content: 8 videos, 4 individuals (one with glasses), 408 blinks, 70,992
         annotated frames, 640x480, home environment.
Licence: the site publishes the data under GPL-3.0.  This importer does not
         change that licence.

Why add it
----------
RPi5 and CEW are still-image / sampled-frame tests.  Eyeblink8 adds continuous
video with per-frame face and eye-corner annotations and an explicit
"fully closed" flag per eye.  It is a useful video-domain stress test, but it
has only four individuals and no participant IDs in the archive, so it is
session-disjoint at best.  Test-only: no training, no threshold copying.

Annotation format
-----------------
The `.tag` file is::

    frame : blink_id : NF : LE_FC : LE_NV : RE_FC : RE_NV :
    F_X : F_Y : F_W : F_H :
    LE_LX : LE_LY : LE_RX : LE_RY : RE_LX : RE_LY : RE_RX : RE_RY

``FC == C`` means the eye is fully closed (90-100 %), ``NV == N`` means not
visible.  The eye corners define a tight eye box; the importer expands it to
the deployment 1.5x framing before the 32x32 resize, like the other datasets.
"""

from __future__ import annotations

import argparse
import csv
import re
import sys
from collections import Counter
from pathlib import Path

import cv2
import numpy as np

from ..label import config as cfg
from ..label import degrade
from .rtbene import match_framing_rect

DEFAULT_RAW = cfg.DATA / "raw" / "eyeblink8" / "eyeblink8"


def read_tag(path: Path) -> tuple[dict[int, list[str]], bool]:
    glasses = False
    ann: dict[int, list[str]] = {}
    in_rows = False
    with path.open(encoding="utf-8", errors="replace") as handle:
        for line in handle:
            line = line.strip()
            if line.startswith("#glasses:"):
                glasses = "yes" in line.lower()
            if line == "#start":
                in_rows = True
                continue
            if line == "#end":
                break
            if not in_rows or not line or line.startswith("#"):
                continue
            parts = line.split(":")
            if len(parts) != 19:
                continue
            try:
                frame_id = int(parts[0])
            except ValueError:
                continue
            ann[frame_id] = parts
    return ann, glasses


def eye_boxes(parts: list[str]) -> list[tuple[str, tuple[int, int, int, int], str, str]]:
    """Return (eye, box, closed_flag, visible_flag) for both eyes."""
    values = [int(v) for v in parts[7:19]]
    fx, fy, fw, fh, lx1, ly1, lx2, ly2, rx1, ry1, rx2, ry2 = values
    out = []
    for eye, x1, y1, x2, y2, fc, nv in (
        ("left", lx1, ly1, lx2, ly2, parts[3], parts[4]),
        ("right", rx1, ry1, rx2, ry2, parts[5], parts[6]),
    ):
        width = max(8.0, abs(x2 - x1))
        height = max(8.0, width * 0.8)
        cx, cy = (x1 + x2) / 2.0, (y1 + y2) / 2.0
        x0 = int(round(cx - width / 2.0))
        y0 = int(round(cy - height / 2.0))
        x3 = int(round(cx + width / 2.0))
        y3 = int(round(cy + height / 2.0))
        out.append((eye, (x0, y0, x3, y3), fc, nv))
    return out


def run(args: argparse.Namespace) -> int:
    cfg.ensure_dirs()
    raw = Path(args.raw)
    if not raw.exists():
        print(f"missing Eyeblink8 folder: {raw}")
        print("extract eyeblink8.zip and pass --raw <extract>/eyeblink8")
        return 1

    out_root = Path(args.out).resolve()
    crop_root = out_root / "crops" / "eyeblink8"
    crop_root.mkdir(parents=True, exist_ok=True)
    manifest = Path(args.manifest)
    manifest.parent.mkdir(parents=True, exist_ok=True)
    eye_fill = 1.0 / cfg.EYE_BOX_SCALE

    rows: list[dict] = []
    stats: Counter[str] = Counter()
    videos = sorted(p for p in raw.iterdir() if p.is_dir())
    if args.max_videos:
        videos = videos[: args.max_videos]
    for folder in videos:
        tags = sorted(folder.glob("*.tag"))
        avis = sorted(folder.glob("*.avi"))
        if not tags or not avis:
            stats["missing_video_or_tag"] += 1
            continue
        tag_path, video_path = tags[0], avis[0]
        ann, glasses = read_tag(tag_path)
        sid = f"eb8_{folder.name}"
        cap = cv2.VideoCapture(str(video_path))
        if not cap.isOpened():
            print(f"[WARN] cannot open {video_path}")
            stats["bad_video"] += 1
            continue
        fps = cap.get(cv2.CAP_PROP_FPS) or 30.0
        frame_no = 0
        while True:
            ok, frame = cap.read()
            if not ok:
                break
            parts = ann.get(frame_no)
            if parts is None or frame_no % args.stride:
                frame_no += 1
                continue
            gray = cv2.cvtColor(frame, cv2.COLOR_BGR2GRAY)
            height, width = gray.shape[:2]
            for eye, (x0, y0, x1, y1), fc, nv in eye_boxes(parts):
                if nv.strip().upper() == "N":
                    stats["not_visible"] += 1
                    continue
                x0, y0 = max(0, x0), max(0, y0)
                x1, y1 = min(width, x1), min(height, y1)
                if x1 - x0 < 8 or y1 - y0 < 8:
                    stats["tiny_box"] += 1
                    continue
                patch = gray[y0:y1, x0:x1]
                patch = match_framing_rect(patch, eye_fill, args.patch)
                quality = degrade.patch_quality(patch)
                label = 1 if fc.strip().upper() == "C" else 0
                sample_id = f"{sid}_{frame_no:06d}_{eye}"
                patch_rel = Path("crops") / "eyeblink8" / f"{sample_id}.png"
                cv2.imwrite(str(out_root / patch_rel), patch)
                rows.append(
                    {
                        "sample_id": sample_id,
                        "source": "eyeblink8",
                        "frame_idx": frame_no,
                        "t_sec": round(frame_no / fps, 3),
                        "eye": eye,
                        "subject": sid,
                        "split": "test",
                        "condition": "nonfrontal" if parts[2].strip().upper() == "N" else "",
                        "glasses": 1 if glasses else 0,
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
                        "domain": "eyeblink8_home_visible",
                        "frame_name": f"{video_path.name}:{frame_no}",
                    }
                )
                stats["closed" if label == 1 else "open"] += 1
                if quality["luma_mean"] < cfg.LUMA_MIN:
                    stats["crop_dark"] += 1
                if quality["sharpness"] < cfg.MIN_SHARPNESS:
                    stats["crop_blur"] += 1
            frame_no += 1
        cap.release()
        print(f"  {sid}: {len(rows)} patches", flush=True)

    columns = list(cfg.MANIFEST_COLUMNS) + ["session", "domain", "frame_name"]
    with manifest.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=columns)
        writer.writeheader()
        writer.writerows(rows)

    print(f"samples  : {len(rows)}")
    print(f"manifest : {manifest}")
    print(
        "labels   : "
        + ", ".join(f"{k}={v}" for k, v in sorted(Counter(r["label"] for r in rows).items()))
    )
    print(
        f"sessions : {len({r['subject'] for r in rows})} "
        "(archive folder IDs; NOT participant IDs)"
    )
    for key in sorted(stats):
        print(f"  {key:18s} {stats[key]}")
    return 0 if rows else 1


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Import Eyeblink8 videos")
    parser.add_argument("--raw", default=str(DEFAULT_RAW))
    parser.add_argument("--out", default=str(cfg.DATA))
    parser.add_argument(
        "--manifest", default=str(cfg.DATA / "manifests" / "eyeblink8.csv")
    )
    parser.add_argument("--patch", type=int, default=cfg.PATCH)
    parser.add_argument(
        "--stride", type=int, default=5, help="keep every Nth video frame"
    )
    parser.add_argument("--max-videos", type=int, default=0)
    return parser


if __name__ == "__main__":
    sys.exit(run(build_parser().parse_args()))
