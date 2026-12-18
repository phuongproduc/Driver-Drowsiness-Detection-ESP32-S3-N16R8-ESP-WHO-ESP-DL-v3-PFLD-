"""Which MediaPipe Euler column moves when the head actually rotates?

`nod_probe.py` reports `atan2(-R[2][0], hypot(R[2][1], R[2][2]))` as pitch and
`atan2(R[2][1], R[2][2])` as yaw. Under the standard R = Rz*Ry*Rx decomposition
those are the Y-axis and X-axis angles respectively - i.e. if anything the two
labels are swapped. Reading the matrix cannot settle it, because the canonical
frame MediaPipe uses has its own axis directions.

So rotate something by a known amount and watch. This warps a device-domain
frame by `H = K Rx(+15) K^-1`, which adds a positive 15 degree rotation about the
camera x axis to the recovered pose (`pnp_rotation_sweep.py` proves the sign by
construction), and reports how each MediaPipe Euler column changes. The column
that moves by 15 degrees, and in which direction, settles both the label and the
sign.

    python -m tools.deploy.mp_axis_sign
"""

from __future__ import annotations

import math
import sys
from pathlib import Path

import numpy as np

from tools.deploy.pnp_rotation_sweep import camera_matrix, rot_x, warp_rotate
from tools.label import config as cfg
from tools.label import degrade, geometry
from tools.label.face_teacher import FaceTeacher
from tools.label.frames import iter_frames

ROOT = Path(__file__).resolve().parents[2]
APPLIED = 15.0


def mp_columns(matrix: np.ndarray) -> tuple[float, float, float]:
    """Exactly what `nod_probe._euler_pitch` computes, kept verbatim."""
    r = np.asarray(matrix, dtype=np.float64)[:3, :3]
    a = math.degrees(math.atan2(-r[2, 0], math.hypot(r[2, 1], r[2, 2])))
    b = math.degrees(math.atan2(r[2, 1], r[2, 2]))
    c = math.degrees(math.atan2(r[1, 0], r[0, 0]))
    return a, b, c


def main() -> int:
    clip = ROOT / "data" / "raw" / "self" / "face_1.mp4"
    cam = camera_matrix(cfg.DEVICE_SIZE[0], cfg.DEVICE_SIZE[1], 68.0)
    from tools.label import probe

    scale = float((probe.probe_clip(clip, sample=30, verbose=False).get("fit") or {})
                  .get("scale", 1.0))

    rows = []
    with FaceTeacher(cfg.MODEL_PATH, video_mode=True, with_transform=True) as teacher:
        for idx, t_sec, frame in iter_frames(clip, 90):
            if len(rows) >= 6:
                break
            dev = degrade.simulate_device(
                frame, size=cfg.DEVICE_SIZE, jpeg_q=cfg.DEFAULT_JPEG_Q, scale=scale
            )
            lm = teacher.detect(dev, int(round(t_sec * 1000)))
            if lm is None or teacher.last_transform is None:
                continue
            if geometry.iod_px(geometry.to_px(lm, dev.shape[1], dev.shape[0])) < cfg.MIN_IOD_PX:
                continue
            base = mp_columns(teacher.last_transform)
            deltas = []
            for sign in (+1.0, -1.0):
                warped, _h = warp_rotate(dev, cam, sign * APPLIED)
                lm2 = teacher.detect(warped, int(round(t_sec * 1000)) + 1)
                if lm2 is None or teacher.last_transform is None:
                    deltas.append(None)
                    continue
                now = mp_columns(teacher.last_transform)
                deltas.append(tuple(n - b for n, b in zip(now, base)))
            rows.append((idx, base, deltas))

    print(f"applied camera rotation: +/-{APPLIED} deg about the camera x axis")
    print("(a positive x rotation is a nod forward, proven by pnp_rotation_sweep)\n")
    print(f"{'frame':>6}  {'rolled by':>9}  {'d_atan2(-R20)':>13} "
          f"{'d_atan2(R21)':>12}  {'d_roll':>8}")
    for idx, _base, deltas in rows:
        for sign, d in zip(("+15", "-15"), deltas):
            if d is None:
                print(f"{idx:>6}  {sign:>9}  {'detect failed':>13}")
                continue
            print(f"{idx:>6}  {sign:>9}  {d[0]:>+13.1f} {d[1]:>+12.1f} {d[2]:>+8.1f}")

    # Which column tracks the applied rotation, and with what sign.
    for k, name in enumerate(("atan2(-R20) [called pitch]",
                              "atan2(R21)  [called yaw]",
                              "roll")):
        vals = [d[k] for _i, _b, ds in rows for d in ds if d is not None]
        if not vals:
            continue
        print(f"\n{name}: mean change {np.mean(vals):+.1f} deg, "
              f"sd {np.std(vals):.1f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
