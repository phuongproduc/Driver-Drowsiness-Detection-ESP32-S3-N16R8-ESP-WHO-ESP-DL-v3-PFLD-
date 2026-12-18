"""Report OCEC hard-example metrics by capture attribute.

The MRL failure is not uniform across subjects.  This read-only report joins
the grouped-CV out-of-fold predictions to the manifest and prints balanced
accuracy / closed recall / open-eye FPR for each glasses, lighting and
reflection value.  It is how the "worst subject" question is separated into
"glasses/reflection failure" and "everything else".

Usage:
    python -m tools.adapt.attribute_report
    python -m tools.adapt.attribute_report --subject mrl_s0018
    python -m tools.adapt.attribute_report --attribute glasses reflections
"""

from __future__ import annotations

import argparse
import csv
from glob import glob
from pathlib import Path

import numpy as np

from . import calibration as cal

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_PREDS = str(ROOT / "data" / "models" / "cv" / "fold*" / "test_preds.npz")
DEFAULT_MANIFEST = str(ROOT / "data" / "manifests" / "mrl.csv")


def load_manifest(path: Path) -> dict[str, dict[str, str]]:
    rows: dict[str, dict[str, str]] = {}
    with path.open(newline="", encoding="utf-8") as handle:
        for row in csv.DictReader(handle):
            rows[row["patch_path"]] = row
    return rows


def load_predictions(pattern: str) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    files = sorted(Path(p) for p in glob(pattern))
    if not files:
        raise SystemExit(f"no prediction files match {pattern}")
    ys, ps, paths = [], [], []
    for path in files:
        data = np.load(path, allow_pickle=False)
        ys.append(data["y"])
        ps.append(data["p"])
        paths.append(data["patch_path"])
    return (
        np.concatenate(ys).astype(int),
        np.concatenate(ps).astype(float),
        np.concatenate(paths),
    )


def metrics(y: np.ndarray, p: np.ndarray, threshold: float) -> dict[str, float]:
    m = cal.binary_metrics(p, y, threshold)
    return {
        "n": int(len(y)),
        "closed": int(y.sum()),
        "balanced": float(m["balanced_acc"]),
        "recall_closed": float(m["closed_recall"]),
        "fpr": float(m["fpr"]),
        "auc": float(cal.auc(y, p)),
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="OCEC metrics by attribute")
    parser.add_argument("--preds", default=DEFAULT_PREDS,
                        help="npz glob or file from --dump-test-preds")
    parser.add_argument("--manifest", default=DEFAULT_MANIFEST)
    parser.add_argument("--attributes", nargs="+",
                        default=["glasses", "lighting", "reflections"])
    parser.add_argument("--subject", default=None,
                        help="restrict to one subject before grouping")
    parser.add_argument("--threshold", type=float, default=0.5)
    args = parser.parse_args(argv)

    manifest = load_manifest(Path(args.manifest))
    y, p, paths = load_predictions(args.preds)
    keep = np.ones(len(y), dtype=bool)
    if args.subject:
        keep = np.array([
            manifest.get(str(path), {}).get("subject") == args.subject
            for path in paths
        ])
    y, p, paths = y[keep], p[keep], paths[keep]
    if not len(y):
        raise SystemExit("no rows after filtering")

    print(f"rows={len(y)} threshold={args.threshold}")
    overall = metrics(y, p, args.threshold)
    print(
        f"all: n={overall['n']} closed={overall['closed']} "
        f"bal={overall['balanced']:.4f} recall={overall['recall_closed']:.4f} "
        f"fpr={overall['fpr']:.4f} auc={overall['auc']:.4f}"
    )

    for attribute in args.attributes:
        values: dict[str, list[int]] = {}
        for i, path in enumerate(paths):
            value = manifest.get(str(path), {}).get(attribute) or "unknown"
            values.setdefault(value, []).append(i)
        print(f"\n[{attribute}]")
        for value, indices in sorted(values.items()):
            idx = np.asarray(indices)
            m = metrics(y[idx], p[idx], args.threshold)
            print(
                f"  {value:8s} n={m['n']:6d} closed={m['closed']:6d} "
                f"bal={m['balanced']:.4f} recall={m['recall_closed']:.4f} "
                f"fpr={m['fpr']:.4f} auc={m['auc']:.4f}"
            )

    # Oracle threshold at 5% open-eye FPR.  This is a ceiling, not a policy:
    # it shows whether a threshold change could fix the group at all.
    print("\n[oracle threshold at FPR <= 5%]")
    for attribute in args.attributes:
        values: dict[str, list[int]] = {}
        for i, path in enumerate(paths):
            value = manifest.get(str(path), {}).get(attribute) or "unknown"
            values.setdefault(value, []).append(i)
        for value, indices in sorted(values.items()):
            idx = np.asarray(indices)
            yy, pp = y[idx], p[idx]
            best = None
            for t in np.linspace(0.05, 0.95, 181):
                m = metrics(yy, pp, float(t))
                if m["fpr"] <= 0.05 and (best is None or m["recall_closed"] > best[1]):
                    best = (float(t), m["recall_closed"], m["balanced"])
            if best is None:
                print(f"  {attribute}={value}: no threshold meets FPR<=5%")
            else:
                print(
                    f"  {attribute}={value}: t={best[0]:.3f} "
                    f"recall={best[1]:.4f} bal={best[2]:.4f}"
                )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
