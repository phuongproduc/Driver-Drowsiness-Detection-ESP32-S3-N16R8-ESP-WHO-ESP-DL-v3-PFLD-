"""Evaluate a folded OCEC ONNX model on the FL3D target-domain split.

FL3D is night-time in-car video with frame labels alert / microsleep / yawning.
This report treats microsleep as closed-eye and alert as open-eye, drops yawning
(label -1), and keeps the deployed decision threshold fixed at 0.50. It prints
per-video-ID rows plus equal-weight macro averages, because the pooled number is
dominated by the two longest held-out videos.

The five held-out video IDs are not a clean subject-disjoint set: the FL3D card
says three are new drivers and two are repeat drivers. Use the per-video spread
as target-domain evidence, not as a 21-driver generalisation result.

Usage:
    python -m tools.adapt.fl3d_report \
        --manifest data/manifests/fl3d_test.csv \
        --onnx data/models/v5_candidate/ocec_folded.onnx --size 48 \
        --out-json data/models/v5_candidate/eval_fl3d_test.json
"""

from __future__ import annotations

import argparse
import csv
import json
import math
from pathlib import Path
from typing import Any

import numpy as np

from . import calibration as cal
from .glasses_report import load_patches, predict

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_MANIFEST = ROOT / "data" / "manifests" / "fl3d_test.csv"
DEFAULT_ONNX = ROOT / "data" / "models" / "v5_candidate" / "ocec_folded.onnx"


def read_rows(path: Path) -> list[dict[str, str]]:
    with path.open(newline="", encoding="utf-8") as handle:
        return [row for row in csv.DictReader(handle) if int(row.get("label", -1)) in (0, 1)]


def metrics(y: np.ndarray, p: np.ndarray, threshold: float) -> dict[str, float]:
    m = cal.binary_metrics(p, y, threshold)
    return {
        "n": int(m["n"]),
        "closed": int(np.sum(y == 1)),
        "open": int(np.sum(y == 0)),
        "bal": float(m["balanced_acc"]),
        "recall": float(m["closed_recall"]),
        "fpr": float(m["fpr"]),
        "auc": float(cal.auc(y, p)),
        "conf": float(np.abs(p - 0.5).mean()),
        "unsure": float((np.abs(p - 0.5) < 0.08).mean()),
    }


def clean_json(value):
    if isinstance(value, dict):
        return {key: clean_json(item) for key, item in value.items()}
    if isinstance(value, list):
        return [clean_json(item) for item in value]
    if isinstance(value, float) and not math.isfinite(value):
        return None
    return value


def fmt(tag: str, m: dict[str, float]) -> str:
    return (
        f"{tag:20s} n={m['n']:5d} closed={m['closed']:4d} "
        f"bal={m['bal']:.4f} rec={m['recall']:.4f} "
        f"fpr={m['fpr']:.4f} auc={m['auc']:.4f} "
        f"conf={m['conf']:.3f} unsure={m['unsure'] * 100:.1f}%"
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Evaluate OCEC on FL3D")
    parser.add_argument("--manifest", default=str(DEFAULT_MANIFEST))
    parser.add_argument("--onnx", default=str(DEFAULT_ONNX))
    parser.add_argument("--data-root", default=str(ROOT / "data"))
    parser.add_argument("--size", type=int, default=48)
    parser.add_argument("--threshold", type=float, default=0.50)
    parser.add_argument("--out-json", default="")
    parser.add_argument("--out-txt", default="")
    args = parser.parse_args(argv)

    rows = read_rows(Path(args.manifest))
    if not rows:
        print("no labelled alert/microsleep rows")
        return 1
    x = load_patches(rows, Path(args.data_root), args.size)
    p = predict(Path(args.onnx), x, batch=64)
    y = np.asarray([int(r["label"]) for r in rows], dtype=np.int64)
    subjects = np.asarray([r["subject"] for r in rows], dtype=object)
    subject_ids = sorted(set(subjects.tolist()))
    closed_ids = sorted({s for s in subject_ids if np.any((subjects == s) & (y == 1))})
    subject_note = (
        f"{len(subject_ids)} FL3D video IDs; {len(closed_ids)} have alert+microsleep, "
        f"{len(subject_ids) - len(closed_ids)} are open-eye only; video IDs are not "
        "verified participant IDs. The official test split has 3 new + 2 repeat drivers."
    )

    lines: list[str] = [
        f"model      : {args.onnx}",
        f"manifest   : {args.manifest}",
        f"threshold  : {args.threshold:.2f} (fixed; no sweep)",
        f"rows       : {len(rows)}",
        "label rule : microsleep=closed, alert=open, yawning dropped",
        f"subjects   : {subject_note}",
        "",
    ]
    print("\n".join(lines))
    subject_metrics: dict[str, dict[str, float]] = {}
    for subject in sorted(set(subjects.tolist())):
        mask = subjects == subject
        subject_metrics[subject] = metrics(y[mask], p[mask], args.threshold)
        print(fmt(subject, subject_metrics[subject]))
        lines.append(fmt(subject, subject_metrics[subject]))

    pooled = metrics(y, p, args.threshold)
    valid = [m for m in subject_metrics.values() if m["closed"] > 0 and m["open"] > 0]
    invalid = [m for m in subject_metrics.values() if not (m["closed"] > 0 and m["open"] > 0)]
    macro = {
        key: float(np.mean([m[key] for m in valid]))
        for key in ("bal", "recall", "fpr", "auc", "conf", "unsure")
    } if valid else {}
    macro_fpr_all = float(np.mean([m["fpr"] for m in subject_metrics.values()])) if subject_metrics else float("nan")
    macro_valid = {
        **macro,
        "n": int(sum(m["n"] for m in valid)),
        "closed": int(sum(m["closed"] for m in valid)),
    }
    if valid:
        print(fmt(f"MACRO closed-capable ({len(valid)})", macro_valid))
        lines.append(fmt(f"MACRO closed-capable ({len(valid)})", macro_valid))
    print(
        f"MACRO all video IDs ({len(subject_metrics)})      "
        f"fpr={macro_fpr_all:.4f}  (open-only IDs={len(invalid)})"
    )
    lines.append(
        f"MACRO all video IDs ({len(subject_metrics)})      "
        f"fpr={macro_fpr_all:.4f}  (open-only IDs={len(invalid)})"
    )
    print(fmt("POOLED", pooled))
    lines.append(fmt("POOLED", pooled))
    lines.append(
        f"coverage  : {len(valid)}/{len(subject_metrics)} video IDs have both "
        f"alert and microsleep; {len(invalid)} are open-eye FPR only"
    )
    print(lines[-1])
    if args.out_txt:
        Path(args.out_txt).parent.mkdir(parents=True, exist_ok=True)
        Path(args.out_txt).write_text("\n".join(lines) + "\n", encoding="utf-8")
    if args.out_json:
        payload: dict[str, Any] = {
            "manifest": args.manifest,
            "onnx": args.onnx,
            "size": args.size,
            "threshold": args.threshold,
            "label_rule": "microsleep=closed, alert=open, yawning dropped",
            "subject_note": subject_note,
            "subjects": subject_metrics,
            "macro_closed_capable": macro_valid,
            "macro_fpr_all": macro_fpr_all,
            "closed_capable_video_ids": len(valid),
            "open_only_video_ids": len(invalid),
            "pooled": pooled,
        }
        Path(args.out_json).parent.mkdir(parents=True, exist_ok=True)
        Path(args.out_json).write_text(
            json.dumps(clean_json(payload), indent=2, allow_nan=False) + "\n",
            encoding="utf-8",
        )
        print(f"\nwrote {args.out_json}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
