"""Honest per-subject report for a manifest's test split.

The pooled balanced accuracy hides the subject-level spread.  The current MRL
manifest has four test subjects, not 37; a single weak subject must not be
averaged away by the other three.  This script prints one row per subject and
the pooled number, so the two can be compared.

    .venv-ppq\\Scripts\\python.exe -m tools.adapt.mrl_report
    .venv-ppq\\Scripts\\python.exe -m tools.adapt.mrl_report --name rtbene
    .venv-ppq\\Scripts\\python.exe -m tools.adapt.mrl_report --name rtbene --eye right

It is read-only: no model, manifest or firmware file is modified.
"""

from __future__ import annotations

import argparse
from pathlib import Path

import numpy as np

from . import calibration as cal
from .data import DATA, flat_samples
from .run_lab import frames, make_session


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Per-subject manifest report")
    parser.add_argument(
        "--onnx", default=str(DATA / "models" / "v4" / "ocec_int8ready.onnx")
    )
    parser.add_argument("--name", default="mrl", help="manifest stem in data/manifests")
    parser.add_argument("--split", default="test")
    parser.add_argument(
        "--eye",
        default=None,
        help="only this eye label (RT-BENE: left/right); default pools both",
    )
    parser.add_argument("--threshold", type=float, default=0.5)
    parser.add_argument(
        "--target-fpr",
        type=float,
        default=0.05,
        help="report the closed recall achievable at this open-eye FPR",
    )
    args = parser.parse_args(argv)

    sess = make_session(Path(args.onnx))
    fs = frames(args.name, sess, split=args.split)
    subjects = sorted({f["subject"] for f in fs})
    print(
        f"manifest={args.name}  split={args.split}  subjects={len(subjects)}"
        f"  threshold={args.threshold}"
        + (f"  eye={args.eye}" if args.eye else "  eyes=pooled")
    )

    def samples(selected: list[dict]) -> tuple[np.ndarray, np.ndarray]:
        if args.eye is None:
            return flat_samples(selected)
        ps: list[float] = []
        ys: list[int] = []
        for frame in selected:
            p = frame["p"].get(args.eye)
            y = frame["label"].get(args.eye, -1)
            if p is not None and y in (0, 1):
                ps.append(p)
                ys.append(y)
        return np.asarray(ps, dtype=np.float64), np.asarray(ys, dtype=np.int64)

    all_p: list[np.ndarray] = []
    all_y: list[np.ndarray] = []
    balanced: list[float] = []
    for subject in subjects:
        sf = [f for f in fs if f["subject"] == subject]
        p, y = samples(sf)
        if p.size == 0:
            continue
        all_p.append(p)
        all_y.append(y)
        m = cal.binary_metrics(p, y, args.threshold)
        balanced.append(float(m["balanced_acc"]))
        thr_fpr, feasible = cal.threshold_at_fpr(p, y, args.target_fpr)
        m_fpr = cal.binary_metrics(p, y, thr_fpr)
        rec_at_fpr = m_fpr["closed_recall"] if feasible else 0.0
        print(
            f"{subject} n={len(p):5d}  closed={m['closed_recall'] * 100:6.2f}%"
            f"  open={m['open_recall'] * 100:6.2f}%"
            f"  bal={m['balanced_acc'] * 100:6.2f}%"
            f"  AUC={cal.auc(y, p):.4f}"
            f"  rec@FPR{args.target_fpr * 100:g}%={rec_at_fpr * 100:5.1f}%"
        )

    if not all_p:
        print("no labelled samples")
        return 1
    p = np.concatenate(all_p)
    y = np.concatenate(all_y)
    if args.eye and p.size == 0:
        print(f"no labelled samples for eye={args.eye}")
        return 1
    m = cal.binary_metrics(p, y, args.threshold)
    b = np.asarray(balanced)
    print(
        f"POOLED n={len(p)}  closed={m['closed_recall'] * 100:.2f}%"
        f"  open={m['open_recall'] * 100:.2f}%"
        f"  bal={m['balanced_acc'] * 100:.2f}%  AUC={cal.auc(y, p):.4f}"
    )
    if b.size > 1:
        print(
            f"per-subject bal  mean={b.mean() * 100:.2f}%  std={b.std(ddof=1) * 100:.2f}%"
            f"  min={b.min() * 100:.2f}%  max={b.max() * 100:.2f}%"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
