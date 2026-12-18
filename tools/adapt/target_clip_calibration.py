"""Chronological calibration audit on one target-camera clip.

The target clip is labelled by frame order, not by a human.  This harness
splits the clip by time, fits the one-parameter threshold on the earlier half,
and scores the later half, so a calibration gate cannot be read as a lucky
within-clip fit.  Both halves are also reported at the fixed 0.50 threshold.

The split is per eye patch, not per frame, so both eyes of the same instant can
land on the same side of the boundary.

Usage:
    python -m tools.adapt.target_clip_calibration \\
        --manifest data/manifests/face_glass_1.csv \\
        --onnx data/models/v4/ocec_int8ready.onnx \\
        --size 32 --out-json out.json --out-txt out.txt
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
REQUIRED_FIELDS = ("patch_path", "label", "t_sec", "eye", "subject")


def load_rows(manifest: Path) -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    with manifest.open(newline="", encoding="utf-8") as handle:
        reader = csv.DictReader(handle)
        missing = [
            field
            for field in REQUIRED_FIELDS
            if field not in (reader.fieldnames or [])
        ]
        if missing:
            raise SystemExit(
                f"{manifest}: missing required columns {', '.join(missing)}"
            )
        for row in reader:
            try:
                label = int(row.get("label", -1))
            except (TypeError, ValueError):
                continue
            if label not in (0, 1):
                continue
            rows.append(row)
    rows.sort(key=_order_key)
    return rows


def _order_key(row: dict[str, str]) -> tuple[float, int]:
    try:
        frame = int(row.get("frame_idx") or 0)
    except ValueError:
        frame = 0
    try:
        t_sec = float(row["t_sec"])
    except (TypeError, ValueError):
        t_sec = float("inf")
    return t_sec, frame


def split_rows(
    rows: list[dict[str, str]], fraction: float
) -> tuple[list[dict[str, str]], list[dict[str, str]]]:
    if not rows:
        raise SystemExit("no labelled rows to split")
    cut = int(len(rows) * fraction)
    if cut <= 0 or cut >= len(rows):
        raise SystemExit(
            f"split fraction {fraction} leaves an empty half "
            f"({len(rows)} rows)"
        )
    return rows[:cut], rows[cut:]


def half_info(rows: list[dict[str, str]]) -> dict[str, float | int]:
    return {
        "n": len(rows),
        "closed": sum(int(row["label"]) == 1 for row in rows),
        "open": sum(int(row["label"]) == 0 for row in rows),
        "t_start": float(rows[0]["t_sec"]),
        "t_end": float(rows[-1]["t_sec"]),
    }


def score(
    y: np.ndarray, p: np.ndarray, threshold: float
) -> dict[str, float | int]:
    m = cal.binary_metrics(p, y, threshold)
    return {
        "n": int(m["n"]),
        "closed": int(np.sum(y == 1)),
        "balanced_acc": float(m["balanced_acc"]),
        "closed_recall": float(m["closed_recall"]),
        "open_recall": float(m["open_recall"]),
        "fpr": float(m["fpr"]),
        "auc": float(cal.auc(y, p)),
    }


def calibration_summary(result: dict[str, Any]) -> dict[str, Any]:
    return {
        "valid": bool(result["valid"]),
        "threshold": result["threshold"],
        "reason": str(result["reason"]),
        "auc": result["auc"],
        "closed_recall": result["closed_recall"],
        "fpr": result["fpr"],
        "fixed_balanced": result["fixed_balanced"],
        "gain": result["gain"],
    }


def json_safe(value: Any) -> Any:
    if isinstance(value, dict):
        return {key: json_safe(item) for key, item in value.items()}
    if isinstance(value, (list, tuple)):
        return [json_safe(item) for item in value]
    if isinstance(value, (float, np.floating)):
        number = float(value)
        return number if math.isfinite(number) else None
    if isinstance(value, np.integer):
        return int(value)
    return value


def fmt(value: Any, width: int = 0) -> str:
    if value is None:
        text = "-"
    elif isinstance(value, float):
        text = f"{value:.4f}" if math.isfinite(value) else "-"
    else:
        text = str(value)
    return text.rjust(width)


def metric_line(tag: str, m: dict[str, Any] | None) -> str:
    if m is None:
        return f"  {tag:12s} not used (calibration gate failed)"
    return (
        f"  {tag:12s} n={m['n']:5d} closed={m['closed']:5d} "
        f"bal={fmt(m['balanced_acc'])} recall={fmt(m['closed_recall'])} "
        f"open_recall={fmt(m['open_recall'])} fpr={fmt(m['fpr'])} "
        f"auc={fmt(m['auc'])}"
    )


def build_report(report: dict[str, Any]) -> str:
    split = report["split"]
    calibration = report["calibration"]
    metrics = report["metrics"]
    lines = [
        "target clip chronological calibration",
        f"  manifest:      {report['manifest']}",
        f"  onnx:          {report['onnx']}",
        f"  size:          {report['size']}",
        f"  fixed thresh:  {fmt(report['fixed_threshold'])}",
        f"  label source:  {report['label_source']}",
        f"  split:         {split['mode']} @ {fmt(split['fraction'])}",
    ]
    for name in ("calibration", "evaluation"):
        info = split[name]
        lines.append(
            f"    {name:11s} n={info['n']:5d} closed={info['closed']:5d} "
            f"open={info['open']:5d} t={fmt(info['t_start'])}.."
            f"{fmt(info['t_end'])}"
        )

    lines.append("")
    lines.append(
        f"calibration gate: valid={str(calibration['valid']):5s} "
        f"threshold={fmt(calibration['threshold'])} "
        f"reason={calibration['reason']}"
    )
    lines.append(
        f"  auc={fmt(calibration['auc'])} "
        f"closed_recall={fmt(calibration['closed_recall'])} "
        f"fpr={fmt(calibration['fpr'])} "
        f"fixed_balanced={fmt(calibration['fixed_balanced'])} "
        f"gain={fmt(calibration['gain'])}"
    )
    lines.append("")
    for name in ("calibration", "evaluation"):
        lines.append(f"{name} half")
        lines.append(metric_line("fixed", metrics[name]["fixed"]))
        lines.append(metric_line("calibrated", metrics[name]["calibrated"]))
        lines.append("")
    return "\n".join(lines).rstrip() + "\n"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Chronological calibration audit on one target clip"
    )
    parser.add_argument("--manifest", required=True)
    parser.add_argument("--onnx", required=True)
    parser.add_argument("--data-root", default=str(ROOT / "data"))
    parser.add_argument("--size", type=int, default=32)
    parser.add_argument("--batch", type=int, default=256)
    parser.add_argument("--split-frac", type=float, default=0.5)
    parser.add_argument("--threshold", type=float, default=0.5)
    parser.add_argument("--label-source", default="manifest")
    parser.add_argument("--out-json", default=None)
    parser.add_argument("--out-txt", default=None)
    args = parser.parse_args(argv)
    if not 0.0 < args.split_frac < 1.0:
        parser.error("--split-frac must be in (0, 1)")
    if args.size < 1 or args.batch < 1:
        parser.error("--size and --batch must be >= 1")

    manifest = Path(args.manifest)
    rows = load_rows(manifest)
    cal_rows, eval_rows = split_rows(rows, args.split_frac)
    data_root = Path(args.data_root)

    x = load_patches(rows, data_root, args.size)
    y = np.asarray([int(row["label"]) for row in rows], dtype=np.int64)
    p = predict(Path(args.onnx), x, args.batch)
    n_cal = len(cal_rows)
    cal_y, cal_p = y[:n_cal], p[:n_cal]
    eval_y, eval_p = y[n_cal:], p[n_cal:]

    gate = cal.calibrate_threshold(cal_p, cal_y)
    calibrated = (
        {
            "calibration": score(cal_y, cal_p, gate["threshold"]),
            "evaluation": score(eval_y, eval_p, gate["threshold"]),
        }
        if gate["valid"]
        else {"calibration": None, "evaluation": None}
    )

    report = {
        "manifest": str(manifest),
        "onnx": str(args.onnx),
        "size": int(args.size),
        "fixed_threshold": float(args.threshold),
        "label_source": str(args.label_source),
        "split": {
            "mode": "chronological",
            "fraction": float(args.split_frac),
            "calibration": half_info(cal_rows),
            "evaluation": half_info(eval_rows),
        },
        "calibration": calibration_summary(gate),
        "metrics": {
            "calibration": {
                "fixed": score(cal_y, cal_p, args.threshold),
                "calibrated": calibrated["calibration"],
            },
            "evaluation": {
                "fixed": score(eval_y, eval_p, args.threshold),
                "calibrated": calibrated["evaluation"],
            },
        },
    }

    text = build_report(report)
    if args.out_json:
        out_json = Path(args.out_json)
        out_json.parent.mkdir(parents=True, exist_ok=True)
        out_json.write_text(
            json.dumps(json_safe(report), indent=2), encoding="utf-8"
        )
    if args.out_txt:
        out_txt = Path(args.out_txt)
        out_txt.parent.mkdir(parents=True, exist_ok=True)
        out_txt.write_text(text, encoding="utf-8")
    print(text, end="")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
