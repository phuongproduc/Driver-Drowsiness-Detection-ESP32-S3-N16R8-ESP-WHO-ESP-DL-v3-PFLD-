"""Do the 2D ratios actually separate a nodded head from an open mouth?

This is a re-examination, and it exists because the first answer was wrong.

`nod_probe.py` originally labelled `atan2(-R[2][0], hypot(R[2][1], R[2][2]))` as
pitch. That is the yaw axis; `mp_axis_sign.py` settled it by warping a frame by
a known rotation. Measured against the *wrong* column, the ratios looked
confounded: the correlation was -0.49 on one clip and 0.03 on another, and a
yawn moved the ratio much more than any plausible nod.

Against the right column the picture changes, and the yawn turns out not to be a
false *nod* at all - it pushes the signal the other way. The question this
script answers precisely is:

    for a frame with pitch >= 15 deg, what is P(proxy below the upright range)?
    for a frame with the mouth open but the head level, does the proxy cross?

Separation is reported as AUC between "nodded" and "upright" frames, and
"upright + mouth open" is checked separately, because a rule that cannot tell a
yawn from a nod is useless even if its AUC against upright is high.

    python -m tools.label.nod_proxy_separation --csv data/raw/self/nod.csv
"""

from __future__ import annotations

import argparse
import csv
import sys
from pathlib import Path

import numpy as np

NOD_DEG = 15.0
UPRIGHT_DEG = 5.0


def auc(pos: np.ndarray, neg: np.ndarray, lower_is_nod: bool) -> float:
    if len(pos) == 0 or len(neg) == 0:
        return float("nan")
    if lower_is_nod:
        pos, neg = -pos, -neg
    a = pos[:, None]
    b = neg[None, :]
    return float(((a > b).sum() + 0.5 * (a == b).sum()) / (len(pos) * len(neg)))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="2D nod proxies vs the corrected pitch axis")
    parser.add_argument("--csv", default="data/raw/self/nod.csv")
    parser.add_argument("--nod-deg", type=float, default=NOD_DEG)
    parser.add_argument("--upright-deg", type=float, default=UPRIGHT_DEG)
    args = parser.parse_args(argv)

    rows = list(csv.DictReader(open(args.csv, newline="", encoding="utf-8")))
    by: dict[str, list[dict]] = {}
    for r in rows:
        by.setdefault(r["clip"], []).append(r)

    print(f"nod >= {args.nod_deg:.0f} deg, upright < {args.upright_deg:.0f} deg, "
          f"mouth-open = nose_mouth above its upright p95\n")

    for clip, rs in by.items():
        pitch = np.array([float(x["pitch"]) for x in rs])
        iod = np.array([float(x["iod"]) for x in rs])
        # IOD jumps 62 px in the device domain; a frame with no usable face
        # would poison the percentiles below.
        keep = np.isfinite(pitch)
        pitch = pitch[keep]
        rs = [x for x, k in zip(rs, keep) if k]
        base = float(np.median(pitch))

        nod_mask = pitch >= base + args.nod_deg
        up_mask = np.abs(pitch - base) < args.upright_deg
        print(f"=== {clip}: n={len(rs)}  pitch {pitch.min():+.1f}..{pitch.max():+.1f} "
              f"(baseline {base:+.1f})  nod {nod_mask.sum()} frames, "
              f"upright {up_mask.sum()} frames")

        for key in ("nose_mouth", "eye_nose", "ratio"):
            v = np.array([float(x[key]) for x in rs])
            up = v[up_mask]
            nd = v[nod_mask]
            if len(up) < 5 or len(nd) < 5:
                print(f"  {key:<12} too few frames in one class")
                continue
            up_p95 = float(np.percentile(up, 95))
            up_p05 = float(np.percentile(up, 5))
            # Mouth-open frames: the lower face lengthens, which is the opposite
            # direction from a nod (foreshortening).
            mouth_open = v > up_p95
            a = auc(nd, up, lower_is_nod=True)
            # Does a threshold just below the upright minimum catch nods?
            thr = up_p05
            caught = float(np.mean(nd < thr)) if len(nd) else float("nan")
            fa_open = float(np.mean(v[mouth_open & ~nod_mask] < thr)) if (mouth_open & ~nod_mask).any() else float("nan")
            print(f"  {key:<12} upright p5/p50/p95 "
                  f"{up_p05:.3f}/{np.median(up):.3f}/{up_p95:.3f}  "
                  f"nod p5/p50/p95 {np.percentile(nd,5):.3f}/{np.median(nd):.3f}/"
                  f"{np.percentile(nd,95):.3f}  AUC {a:.3f}  "
                  f"nod below upright-p5 {100*caught:.0f}%  "
                  f"mouth-open below it {100*fa_open:.0f}%")
        print()

    return 0


if __name__ == "__main__":
    sys.exit(main())
