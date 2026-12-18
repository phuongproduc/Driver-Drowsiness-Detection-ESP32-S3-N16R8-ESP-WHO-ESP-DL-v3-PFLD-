"""Evaluate a folded OCEC ONNX model by glasses/reflection attributes.

The headline MRL number hides the failure that matters. This read-only harness
runs one ONNX model on a manifest split, joins each prediction to the manifest,
and prints balanced accuracy, closed recall, open-eye FPR and AUC per attribute.
It is the frozen measurement lever for the glasses hillclimb.

The ONNX input must be the folded 0..255 graph used by the device
(`tools.deploy.fold_export` / `quantize_ocec`), not the raw training graph.

Usage:
    python -m tools.adapt.glasses_report
    python -m tools.adapt.glasses_report --onnx data/models/v4/ocec_int8ready.onnx
    python -m tools.adapt.glasses_report --split test --dump-npz preds.npz
"""
from __future__ import annotations

import argparse
import csv
from pathlib import Path

import cv2
import numpy as np

from .calibration import auc, binary_metrics

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_ONNX = str(ROOT / "data" / "models" / "v4" / "ocec_int8ready.onnx")
DEFAULT_MANIFEST = str(ROOT / "data" / "manifests" / "mrl.csv")


def load_rows(manifest: Path, split: str) -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    with manifest.open(newline="", encoding="utf-8") as handle:
        for row in csv.DictReader(handle):
            if split and split != "all" and row.get("split") not in (None, "", split):
                continue
            if int(row.get("label", -1)) not in (0, 1):
                continue
            rows.append(row)
    return rows


def load_patches(
    rows: list[dict[str, str]], data_root: Path, size: int
) -> np.ndarray:
    out = np.zeros((len(rows), 1, size, size), dtype=np.float32)
    missing = 0
    for i, row in enumerate(rows):
        patch = cv2.imread(
            str(data_root / row["patch_path"]), cv2.IMREAD_GRAYSCALE
        )
        if patch is None:
            missing += 1
            continue
        if patch.shape != (size, size):
            patch = cv2.resize(patch, (size, size), interpolation=cv2.INTER_AREA)
        out[i, 0] = patch.astype(np.float32)
    if missing:
        print(f"WARN: {missing} missing patches")
    return out


def predict(onnx_path: Path, x: np.ndarray, batch: int) -> np.ndarray:
    import onnxruntime as ort

    sess = ort.InferenceSession(
        str(onnx_path), providers=["CPUExecutionProvider"]
    )
    name = sess.get_inputs()[0].name
    fixed_batch = sess.get_inputs()[0].shape[0]
    if isinstance(fixed_batch, int):
        batch = fixed_batch
    logits = np.empty(len(x), dtype=np.float32)
    for start in range(0, len(x), batch):
        chunk = x[start : start + batch]
        logits[start : start + batch] = np.asarray(
            sess.run(None, {name: chunk})[0]
        ).reshape(-1)
    return 1.0 / (1.0 + np.exp(-logits))


def metrics(y: np.ndarray, p: np.ndarray, threshold: float) -> dict[str, float]:
    m = binary_metrics(p, y, threshold)
    return {
        "n": int(m["n"]),
        "closed": int(np.sum(y == 1)),
        "bal": float(m["balanced_acc"]),
        "recall": float(m["closed_recall"]),
        "fpr": float(m["fpr"]),
        "auc": float(auc(y, p)),
    }


def print_metrics(tag: str, y: np.ndarray, p: np.ndarray, threshold: float) -> None:
    m = metrics(y, p, threshold)
    print(
        f"{tag:28s} n={m['n']:5d} closed={m['closed']:5d} "
        f"bal={m['bal']:.4f} recall={m['recall']:.4f} "
        f"fpr={m['fpr']:.4f} auc={m['auc']:.4f}"
    )


def grouped(
    rows: list[dict[str, str]],
    y: np.ndarray,
    p: np.ndarray,
    attribute: str,
    threshold: float,
) -> None:
    values: dict[str, list[int]] = {}
    for i, row in enumerate(rows):
        values.setdefault(row.get(attribute) or "unknown", []).append(i)
    print(f"\n[{attribute}]")
    for value, indices in sorted(values.items()):
        idx = np.asarray(indices)
        print_metrics(value, y[idx], p[idx], threshold)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="OCEC metrics by attribute")
    parser.add_argument("--onnx", default=DEFAULT_ONNX)
    parser.add_argument("--manifest", default=DEFAULT_MANIFEST)
    parser.add_argument("--data-root", default=str(ROOT / "data"))
    parser.add_argument("--split", default="test",
                        help="manifest split to use; empty string means all rows")
    parser.add_argument("--subject", default="",
                        help="only rows for this subject (e.g. mrl_s0018)")
    parser.add_argument("--size", type=int, default=32)
    parser.add_argument("--batch", type=int, default=256)
    parser.add_argument("--threshold", type=float, default=0.5)
    parser.add_argument("--dump-npz", default=None,
                        help="write y/p/patch_path for attribute_report.py")
    args = parser.parse_args(argv)

    manifest = Path(args.manifest)
    rows = load_rows(manifest, args.split)
    if args.subject:
        rows = [r for r in rows if r.get("subject") == args.subject]
    if not rows:
        raise SystemExit(
            f"no labelled rows in {manifest} split={args.split!r} "
            f"subject={args.subject!r}"
        )
    print(f"model: {args.onnx}")
    print(
        f"manifest: {manifest} split={args.split!r} "
        f"subject={args.subject!r} rows={len(rows)}"
    )
    x = load_patches(rows, Path(args.data_root), args.size)
    y = np.asarray([int(r["label"]) for r in rows], dtype=np.int64)
    p = predict(Path(args.onnx), x, args.batch)

    print_metrics("all", y, p, args.threshold)
    for attribute in ("glasses", "reflections", "lighting", "subject"):
        grouped(rows, y, p, attribute, args.threshold)

    print("\n[glasses x reflections]")
    combos: dict[str, list[int]] = {}
    for i, row in enumerate(rows):
        key = f"{row.get('glasses') or 'unknown'}/{row.get('reflections') or 'unknown'}"
        combos.setdefault(key, []).append(i)
    for key, indices in sorted(combos.items()):
        idx = np.asarray(indices)
        print_metrics(key, y[idx], p[idx], args.threshold)

    if args.dump_npz:
        np.savez_compressed(
            args.dump_npz,
            y=y,
            p=p,
            patch_path=np.asarray([r["patch_path"] for r in rows]),
            subject=np.asarray([r.get("subject", "unknown") for r in rows]),
            glasses=np.asarray([r.get("glasses", "unknown") for r in rows]),
            reflections=np.asarray([r.get("reflections", "unknown") for r in rows]),
        )
        print(f"\ndumped: {args.dump_npz}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
