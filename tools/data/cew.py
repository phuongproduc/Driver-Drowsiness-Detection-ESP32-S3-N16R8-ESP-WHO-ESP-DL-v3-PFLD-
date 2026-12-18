"""Import the CEW (Closed Eyes in the Wild) eye-patch release.

Source : http://parnec.nuaa.edu.cn/_upload/tpl/02/db/731/template731/pages/xtan/ClosedEyeDatabases.html
Content: 2,423 subjects, 4,846 eye patches (1,192 closed subjects, 1,231 open
         subjects; left + right eye).  The eye-patch download is a 2.6 MB RAR
         containing 24x24 JPEGs.
Licence: research only; do not redistribute.  This importer keeps the data in
         the local workspace and does not change that licence.

Why add it
----------
CEW is not a cabin dataset.  It is a visible-light, in-the-wild eye-state test
with many subjects and difficult lighting/occlusion.  It answers a different
question from MRL/RT-BENE/RPi5: does the eye-state model still separate open
from closed when the crop is a tiny 24x24 web image?  It is test-only; no
training or threshold copying.

The 24x24 patches are tight eye crops, so they are padded to the deployment
1.5x framing before the 32x32 resize, exactly like MRL/RT-BENE.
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

DEFAULT_RAW = cfg.DATA / "raw" / "cew" / "dataset_B_Eye_Images"
DIRS = {
    "closedLeftEyes": (1, "left"),
    "closedRightEyes": (1, "right"),
    "openLeftEyes": (0, "left"),
    "openRightEyes": (0, "right"),
}


def subject_id(path: Path) -> str:
    stem = path.stem
    if stem.endswith("_L") or stem.endswith("_R"):
        stem = stem[:-2]
    # The closed files are named closed_eye_0001.jpg_face_1_L.jpg; stripping
    # the extension once leaves closed_eye_0001.jpg_face_1.  Keep it readable.
    stem = stem.replace(".jpg", "")
    return re.sub(r"[^A-Za-z0-9_]+", "_", stem).strip("_") or "unknown"


def run(args: argparse.Namespace) -> int:
    cfg.ensure_dirs()
    raw = Path(args.raw)
    if not raw.exists():
        print(f"missing CEW folder: {raw}")
        print(
            "download the eye-patch RAR from the CEW page, extract it, and pass "
            "--raw <extracted>/dataset_B_Eye_Images"
        )
        return 1

    out_root = Path(args.out).resolve()
    crop_root = out_root / "crops" / "cew"
    crop_root.mkdir(parents=True, exist_ok=True)
    manifest = Path(args.manifest)
    manifest.parent.mkdir(parents=True, exist_ok=True)
    eye_fill = 1.0 / cfg.EYE_BOX_SCALE

    rows: list[dict] = []
    stats: Counter[str] = Counter()
    for dirname, (label, eye) in DIRS.items():
        folder = raw / dirname
        if not folder.exists():
            stats[f"missing_{dirname}"] += 1
            continue
        for i, path in enumerate(sorted(folder.glob("*.jpg"))):
            image = cv2.imread(str(path), cv2.IMREAD_GRAYSCALE)
            if image is None:
                stats["bad_image"] += 1
                continue
            patch = match_framing_rect(image, eye_fill, args.patch)
            quality = degrade.patch_quality(patch)
            sid = subject_id(path)
            sample_id = f"cew_{sid}_{eye}_{label}"
            patch_rel = Path("crops") / "cew" / f"{sample_id}.png"
            cv2.imwrite(str(out_root / patch_rel), patch)
            rows.append(
                {
                    "sample_id": sample_id,
                    "source": "cew",
                    "frame_idx": i,
                    "t_sec": float(i),
                    "eye": eye,
                    "subject": f"cew_{sid}",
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
                    "box_x": 0,
                    "box_y": 0,
                    "box_side": max(image.shape[:2]),
                    "sharpness": round(quality["sharpness"], 2),
                    "luma_mean": round(quality["luma_mean"], 2),
                    "luma_std": round(quality["luma_std"], 2),
                    "clip_frac": round(quality["clip_frac"], 4),
                    "patch_path": str(patch_rel).replace("\\", "/"),
                    "session": f"cew_{sid}",
                    "domain": "cew_web_visible",
                    "frame_name": path.name,
                }
            )
            stats["closed" if label == 1 else "open"] += 1
            if quality["luma_mean"] < cfg.LUMA_MIN:
                stats["crop_dark"] += 1
            if quality["sharpness"] < cfg.MIN_SHARPNESS:
                stats["crop_blur"] += 1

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
        f"subjects : {len({r['subject'] for r in rows})} "
        "(CEW image-level; not a video/subject-disjoint split)"
    )
    for key in sorted(stats):
        print(f"  {key:18s} {stats[key]}")
    return 0 if rows else 1


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Import CEW eye patches")
    parser.add_argument("--raw", default=str(DEFAULT_RAW))
    parser.add_argument("--out", default=str(cfg.DATA))
    parser.add_argument("--manifest", default=str(cfg.DATA / "manifests" / "cew.csv"))
    parser.add_argument("--patch", type=int, default=cfg.PATCH)
    return parser


if __name__ == "__main__":
    sys.exit(run(build_parser().parse_args()))
