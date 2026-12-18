"""Dump device-domain landmarks for the firmware's own PnP solver.

Why this exists
---------------
The head-pose feature has to be measured by the code the device actually runs.
An earlier Python check solved the same six points with OpenCV, but fed it a
+Y-up model while reading the angles with the firmware's +Y-down Euler formula -
a mixed convention, which produced angles near 180 degrees and looked like a
solver failure. Re-run with matching conventions, OpenCV agrees with the teacher
on the frames where it converges (r = +0.97, MAE 1.5°) but clears a 4 px
reprojection gate on only 37 % of real frames, against 89 % for
`firmware/main/pnp.cpp`. A near-coplanar six-point set is where a general-purpose
solver and a damped Gauss-Newton started from R = I differ most, so the device's
own solver is the only one worth measuring.

So this script only dumps landmarks, in the device domain, and the harness does
the solving. Two kinds of file:

* `--out` - one row per frame on the real clips:

      clip,t_s,pitch_mp,x0,y0,x1,y1,...,x67,y67

  `pitch_mp` is the teacher's pitch in degrees (through the axis proven by
  `tools/deploy/mp_axis_sign.py`) and the rest is PFLD-68 in **frame pixels** on
  the 640x480 device-domain frame, exactly what `landmark.cpp` produces.

* `--sweep` - frames warped by a rotation applied by construction:

      clip,t_s,applied,x0,y0,x1,y1,...,x67,y67

  The frame is warped by `H = K R K^-1`, PFLD is re-run on the warped image, and
  `applied` is the known angle. That is the only reference in this repository
  that does not come from another estimator, so it is what fixes the *scale* of
  the recovered angle.

    python -m tools.deploy.dump_landmarks --stride 20 --out data/raw/self/pnp_landmarks.csv
    python -m tools.deploy.dump_landmarks --sweep --out data/raw/self/pnp_sweep_landmarks.csv
"""

from __future__ import annotations

import argparse
import csv
import math
import sys
from pathlib import Path

import numpy as np

from tools.deploy.pnp_rotation_sweep import (
    camera_matrix,
    warp_points,
    warp_rotate,
)
from tools.deploy.validate_mar import Pfld, face_box_from_landmarks
from tools.label import config as cfg
from tools.label import degrade, geometry, probe
from tools.label.face_teacher import FaceTeacher
from tools.label.frames import iter_frames

ROOT = Path(__file__).resolve().parents[2]
PFLD_ONNX = ROOT / "reference" / "prev-project" / "model" / "pfld68.onnx"

#: The rows the C++ harness consumes start with three scalars, then 68 x,y pairs.
LABELS = ("pitch_mp", "applied")


def mp_pitch(matrix: np.ndarray) -> float:
    """Teacher pitch, on the axis `mp_axis_sign.py` proves is the nod axis."""
    r = np.asarray(matrix, dtype=np.float64)[:3, :3]
    return math.degrees(math.atan2(r[2, 1], r[2, 2]))


def landmarks_row(clip: str, t_s: float, label: str, value: float,
                  pts: np.ndarray) -> dict:
    row = {"clip": clip, "t_s": round(float(t_s), 3), label: round(float(value), 3)}
    for i in range(68):
        row[f"x{i}"] = round(float(pts[i, 0]), 2)
        row[f"y{i}"] = round(float(pts[i, 1]), 2)
    return row


def write_rows(path: Path, label: str, rows: list[dict]) -> None:
    header = ["clip", "t_s", label] + [
        f"{axis}{i}" for i in range(68) for axis in ("x", "y")
    ]
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=header)
        writer.writeheader()
        writer.writerows(rows)


def clip_scale(clip: Path) -> float:
    meta = probe.probe_clip(clip, sample=30, verbose=False)
    return float((meta.get("fit") or {}).get("scale", 1.0))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Dump landmarks for the firmware PnP check")
    parser.add_argument("--clips", default=str(ROOT / "data" / "raw" / "self"))
    parser.add_argument("--pfld", default=str(PFLD_ONNX))
    parser.add_argument("--stride", type=int, default=20)
    parser.add_argument("--limit", type=int, default=0)
    parser.add_argument("--fov", type=float, default=68.0)
    parser.add_argument("--sweep", action="store_true",
                        help="warp each frame by known angles instead of using the teacher")
    parser.add_argument("--angles", type=float, nargs="+",
                        default=[-20.0, -15.0, -10.0, -5.0, 0.0, 5.0, 10.0, 15.0, 20.0])
    parser.add_argument("--out", default=None)
    args = parser.parse_args(argv)

    default_out = ("data/raw/self/pnp_sweep_landmarks.csv" if args.sweep
                   else "data/raw/self/pnp_landmarks.csv")
    out = Path(args.out or default_out)
    label = "applied" if args.sweep else "pitch_mp"

    pfld = Pfld(Path(args.pfld))
    cam = camera_matrix(cfg.DEVICE_SIZE[0], cfg.DEVICE_SIZE[1], args.fov)
    rows: list[dict] = []

    for clip in sorted(Path(args.clips).glob("*.mp4")):
        scale = clip_scale(clip)
        kept = 0
        with FaceTeacher(cfg.MODEL_PATH, video_mode=True, with_transform=True) as teacher:
            for _idx, t_sec, frame in iter_frames(clip, args.stride):
                if args.limit and kept >= args.limit:
                    break
                dev = degrade.simulate_device(
                    frame, size=cfg.DEVICE_SIZE, jpeg_q=cfg.DEFAULT_JPEG_Q, scale=scale
                )
                lm = teacher.detect(dev, int(round(t_sec * 1000)))
                if lm is None or teacher.last_transform is None:
                    continue
                h, w = dev.shape[:2]
                px = geometry.to_px(lm, w, h)
                if geometry.iod_px(px) < cfg.MIN_IOD_PX:
                    continue
                if not args.sweep:
                    pts = pfld(dev, face_box_from_landmarks(px, w, h, 0.10))
                    if len(pts) < 68:
                        continue
                    rows.append(landmarks_row(clip.name, t_sec, label,
                                              mp_pitch(teacher.last_transform), pts))
                    kept += 1
                    continue

                for deg in args.angles:
                    warped, homography = warp_rotate(dev, cam, deg)
                    wpx = warp_points(px, homography)
                    pts = pfld(warped, face_box_from_landmarks(wpx, w, h, 0.10))
                    if len(pts) < 68:
                        continue
                    rows.append(landmarks_row(clip.name, t_sec, label, deg, pts))
                    kept += 1
        print(f"{clip.name}: {kept} rows")

    write_rows(out, label, rows)
    print(f"csv: {out} ({len(rows)} rows)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
