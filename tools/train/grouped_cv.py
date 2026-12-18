"""Subject-grouped 5-fold CV for the OCEC eye-state model.

Why
---
The shipped v1 test split has only four MRL subjects.  A four-subject split
cannot support a "37-subject generalisation" claim: it is easy for one hard
subject to be in the training set, and one lucky subject to carry the test
number.  This script re-partitions *all* MRL subjects into five
subject-disjoint folds and trains one model per fold.

Protocol
--------
For fold f:

    test  = fold f
    val   = fold (f + 1) % 5
    train = the other three folds

Every subject is test exactly once.  Validation is subject-disjoint and never
overlaps train or test.  Training uses only 3/5 of the subjects, so these
models are smaller than the shipped model; the CV result is a conservative
estimate, not a replacement checkpoint.

Assignment
----------
MRL subject closed-eye priors range from 1.8 % to 100 %, so a naive
round-robin can make one fold entirely closed and another almost entirely
open.  Subjects are sorted by closed-eye fraction and dealt to folds in a
snake order, which spreads both the priors and the fold sizes.

Outputs
-------
    data/models/cv/fold{0..4}/ocec.pt
    data/models/cv/fold{0..4}/ocec.json
    data/models/cv/fold{0..4}/test_preds.npz
    data/models/cv/summary.json

Usage
-----
    python -m tools.train.grouped_cv --dry-run
    python -m tools.train.grouped_cv
    python -m tools.train.grouped_cv --epochs 8 --fold 0   # debug one fold
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import subprocess
import sys
from pathlib import Path

import numpy as np

from tools.adapt.calibration import auc, binary_metrics

ROOT = Path(__file__).resolve().parents[2]
MIN_PER_CLASS = 20


def subject_stats(manifest: Path) -> dict[str, dict[str, int | float]]:
    """Count labelled rows and closed-eye rows per subject."""
    stats: dict[str, dict[str, int | float]] = {}
    with manifest.open(newline="", encoding="utf-8") as handle:
        for row in csv.DictReader(handle):
            try:
                label = int(row["label"])
            except (TypeError, ValueError):
                continue
            if label not in (0, 1):
                continue
            subject = row["subject"]
            entry = stats.setdefault(subject, {"n": 0, "closed": 0})
            entry["n"] = int(entry["n"]) + 1
            entry["closed"] = int(entry["closed"]) + label
    for entry in stats.values():
        entry["closed_rate"] = float(entry["closed"]) / max(int(entry["n"]), 1)
    return stats


def make_folds(
    stats: dict[str, dict[str, int | float]], k: int
) -> list[list[str]]:
    """Deterministic snake dealing, sorted by closed-eye prior."""
    order = sorted(stats, key=lambda s: (-float(stats[s]["closed_rate"]), s))
    pattern = list(range(k)) + list(range(k - 1, -1, -1))
    folds: list[list[str]] = [[] for _ in range(k)]
    for i, subject in enumerate(order):
        folds[pattern[i % len(pattern)]].append(subject)
    return [sorted(fold) for fold in folds]


def write_fold_manifest(
    source: Path, target: Path, split_of: dict[str, str]
) -> None:
    with source.open(newline="", encoding="utf-8") as handle:
        reader = csv.DictReader(handle)
        fields = reader.fieldnames
        if fields is None:
            raise SystemExit(f"{source}: empty manifest")
        with target.open("w", newline="", encoding="utf-8") as out:
            writer = csv.DictWriter(out, fieldnames=fields)
            writer.writeheader()
            for row in reader:
                row["split"] = split_of.get(row["subject"], "train")
                writer.writerow(row)


def fold_split(
    folds: list[list[str]], index: int
) -> tuple[list[str], list[str], list[str], dict[str, str]]:
    k = len(folds)
    test = folds[index]
    val = folds[(index + 1) % k]
    test_set, val_set = set(test), set(val)
    train = [s for fold in folds for s in fold if s not in test_set and s not in val_set]
    split_of = {s: "train" for s in train}
    split_of.update({s: "val" for s in val})
    split_of.update({s: "test" for s in test})
    return train, val, test, split_of


def run_fold(args: argparse.Namespace, index: int, manifest: Path) -> Path:
    fold_dir = Path(args.out_dir) / f"fold{index}"
    fold_dir.mkdir(parents=True, exist_ok=True)
    report = fold_dir / "ocec.json"
    if args.reuse and report.exists():
        print(f"fold {index}: reusing {report}")
        return fold_dir

    cmd = [
        sys.executable,
        "-m",
        "tools.train.train_ocec",
        "--manifests",
        str(manifest),
        "--data-root",
        str(args.data_root),
        "--size",
        str(args.size),
        "--width",
        str(args.width),
        "--epochs",
        str(args.epochs),
        "--batch",
        str(args.batch),
        "--lr",
        str(args.lr),
        "--seed",
        str(args.seed),
        "--out-dir",
        str(fold_dir),
        "--export",
        str(fold_dir / "ocec.onnx"),
        "--dump-test-preds",
    ]
    if args.threads:
        cmd.extend(["--threads", str(args.threads)])
    print("$ " + " ".join(cmd), flush=True)
    subprocess.run(cmd, cwd=str(ROOT), check=True)
    return fold_dir


def read_fold(fold_dir: Path) -> dict:
    report = json.loads((fold_dir / "ocec.json").read_text(encoding="utf-8"))
    preds = np.load(fold_dir / "test_preds.npz", allow_pickle=False)
    y = preds["y"]
    p = preds["p"]
    subjects = preds["subject"]
    rows = {}
    for subject in sorted(set(subjects.tolist())):
        mask = subjects == subject
        m = binary_metrics(p[mask], y[mask], 0.5)
        rows[subject] = {
            "n": int(mask.sum()),
            "closed": int(y[mask].sum()),
            "open": int(mask.sum() - y[mask].sum()),
            "balanced_acc": float(m["balanced_acc"]),
            "closed_recall": float(m["closed_recall"]),
            "open_recall": float(m["open_recall"]),
            "fpr": float(m["fpr"]),
            "auc": float(auc(y[mask], p[mask])),
            "threshold": 0.5,
        }
    return {
        "test": report["test"],
        "breakdown": report.get("breakdown", {}),
        "subject_rows": rows,
        "history": report.get("history", []),
    }


def finite(values: list[float]) -> list[float]:
    return [v for v in values if np.isfinite(v)]


def json_safe(value):
    """Replace NaN/inf with null so summary.json is strict JSON."""
    if isinstance(value, dict):
        return {key: json_safe(item) for key, item in value.items()}
    if isinstance(value, (list, tuple)):
        return [json_safe(item) for item in value]
    if isinstance(value, (float, np.floating)) and not math.isfinite(float(value)):
        return None
    return value


def describe(values: list[float]) -> dict[str, float | int]:
    vals = finite(values)
    if not vals:
        return {"n": 0}
    return {
        "n": len(vals),
        "mean": float(np.mean(vals)),
        "std": float(np.std(vals, ddof=1)) if len(vals) > 1 else 0.0,
        "min": float(np.min(vals)),
        "max": float(np.max(vals)),
    }


def summarize(
    args: argparse.Namespace,
    folds: list[list[str]],
    fold_results: list[dict],
) -> dict:
    all_subjects: dict[str, dict] = {}
    for result in fold_results:
        for subject, row in result["subject_rows"].items():
            if subject in all_subjects:
                raise SystemExit(f"subject {subject} appears in two test folds")
            all_subjects[subject] = row

    per_fold = []
    for index, (subjects, result) in enumerate(zip(folds, fold_results)):
        per_fold.append(
            {
                "fold": index,
                "test_subjects": subjects,
                "test": result["test"],
                "subject_rows": result["subject_rows"],
            }
        )

    eligible = {
        subject: row
        for subject, row in all_subjects.items()
        if row["closed"] >= MIN_PER_CLASS and row["open"] >= MIN_PER_CLASS
    }
    both_classes = {
        subject: row
        for subject, row in all_subjects.items()
        if np.isfinite(row["balanced_acc"])
    }

    def excluded(subject: str, row: dict) -> dict:
        if row["open"] == 0:
            reason = "no_open_patches"
        elif row["closed"] == 0:
            reason = "no_closed_patches"
        else:
            reason = f"fewer_than_{MIN_PER_CLASS}_per_class"
        return {
            "subject": subject,
            "n": row["n"],
            "closed": row["closed"],
            "open": row["open"],
            "closed_recall": row["closed_recall"],
            "reason": reason,
        }

    weak = sorted(
        eligible.items(), key=lambda item: item[1]["balanced_acc"]
    )[:8]
    return {
        "config": {
            "manifest": str(args.manifest),
            "folds": args.folds,
            "epochs": args.epochs,
            "batch": args.batch,
            "width": args.width,
            "lr": args.lr,
            "seed": args.seed,
            "protocol": "test=fold f, val=fold f+1, train=other 3",
            "min_per_class": MIN_PER_CLASS,
        },
        "fold_assignment": {f"fold{i}": fold for i, fold in enumerate(folds)},
        "per_fold": per_fold,
        "subjects": all_subjects,
        "aggregate": {
            "n_subjects": len(all_subjects),
            "n_eligible": len(eligible),
            "eligible": {
                "balanced_acc": describe(
                    [r["balanced_acc"] for r in eligible.values()]
                ),
                "auc": describe([r["auc"] for r in eligible.values()]),
                "closed_recall": describe(
                    [r["closed_recall"] for r in eligible.values()]
                ),
                "fpr": describe([r["fpr"] for r in eligible.values()]),
            },
            "all_both_classes": {
                "n": len(both_classes),
                "balanced_acc": describe(
                    [r["balanced_acc"] for r in both_classes.values()]
                ),
                "auc": describe(
                    [r["auc"] for r in both_classes.values()]
                ),
            },
            "excluded": [
                excluded(subject, row)
                for subject, row in sorted(all_subjects.items())
                if subject not in eligible
            ],
            "weakest": [
                {"subject": subject, **row} for subject, row in weak
            ],
        },
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Subject-grouped CV for OCEC")
    parser.add_argument(
        "--manifest",
        default=str(ROOT / "data" / "manifests" / "mrl.csv"),
    )
    parser.add_argument("--data-root", default=str(ROOT / "data"))
    parser.add_argument("--out-dir", default=str(ROOT / "data" / "models" / "cv"))
    parser.add_argument("--folds", type=int, default=5)
    parser.add_argument("--epochs", type=int, default=12)
    parser.add_argument("--batch", type=int, default=256)
    parser.add_argument("--size", type=int, default=32)
    parser.add_argument("--width", type=float, default=1.0)
    parser.add_argument("--lr", type=float, default=2e-3)
    parser.add_argument("--threads", type=int, default=0)
    parser.add_argument("--seed", type=int, default=0)
    parser.add_argument("--fold", type=int, default=None, help="run one fold only")
    parser.add_argument("--reuse", action="store_true", help="skip completed folds")
    parser.add_argument("--dry-run", action="store_true", help="print folds only")
    args = parser.parse_args(argv)

    manifest = Path(args.manifest)
    stats = subject_stats(manifest)
    if len(stats) < args.folds:
        raise SystemExit(f"{manifest}: only {len(stats)} subjects for {args.folds} folds")
    folds = make_folds(stats, args.folds)
    print(f"subjects: {len(stats)}  folds: {args.folds}")
    for index, fold in enumerate(folds):
        n = sum(int(stats[s]["n"]) for s in fold)
        closed = sum(int(stats[s]["closed"]) for s in fold)
        print(
            f"  fold {index}: {len(fold):2d} subjects, {n:6d} rows, "
            f"{closed:6d} closed ({closed / max(n, 1):.1%})"
        )

    if args.dry_run:
        for index, fold in enumerate(folds):
            print(f"\nfold {index}: {', '.join(fold)}")
        return 0

    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    indices = [args.fold] if args.fold is not None else list(range(args.folds))
    results = []
    for index in indices:
        train, val, test, split_of = fold_split(folds, index)
        fold_manifest = out_dir / f"fold{index}_manifest.csv"
        write_fold_manifest(manifest, fold_manifest, split_of)
        print(
            f"\n=== fold {index}: train={len(train)} val={len(val)} "
            f"test={len(test)} subjects ===\n"
            f"  train: {', '.join(train)}\n"
            f"  val:   {', '.join(val)}\n"
            f"  test:  {', '.join(test)}",
            flush=True,
        )
        fold_dir = run_fold(args, index, fold_manifest)
        results.append(read_fold(fold_dir))

    if args.fold is not None:
        return 0

    summary = summarize(args, folds, results)
    summary_path = out_dir / "summary.json"
    summary_path.write_text(
        json.dumps(json_safe(summary), indent=2), encoding="utf-8"
    )

    print("\n=== subject-grouped CV summary ===")
    for item in summary["per_fold"]:
        m = item["test"]
        print(
            f"fold {item['fold']}: n={m['n']:5d} bal={m['balanced_accuracy']:.4f} "
            f"auc={m['auc']:.4f} closed_recall={m['recall_closed']:.4f} "
            f"fpr={(1.0 - m['recall_open']):.4f}"
        )
    agg = summary["aggregate"]
    e = agg["eligible"]
    print(
        f"\nsubjects={agg['n_subjects']} eligible={agg['n_eligible']} "
        f"(>= {summary['config']['min_per_class']} per class)  "
        f"bal mean={e['balanced_acc']['mean']:.4f} "
        f"std={e['balanced_acc']['std']:.4f} "
        f"min={e['balanced_acc']['min']:.4f} "
        f"max={e['balanced_acc']['max']:.4f}"
    )
    print(
        f"auc mean={e['auc']['mean']:.4f} std={e['auc']['std']:.4f} "
        f"min={e['auc']['min']:.4f} max={e['auc']['max']:.4f}"
    )
    b = agg["all_both_classes"]
    print(
        f"all both-classes n={b['n']} "
        f"bal mean={b['balanced_acc']['mean']:.4f} "
        f"min={b['balanced_acc']['min']:.4f} "
        f"(includes subjects with too few open/closed patches)"
    )
    print("excluded from eligible:")
    for row in agg["excluded"]:
        print(
            f"  {row['subject']}: closed={row['closed']:5d} open={row['open']:5d} "
            f"closed_recall={row['closed_recall']:.4f} ({row['reason']})"
        )
    print("\nweakest eligible subjects:")
    for row in agg["weakest"]:
        print(
            f"  {row['subject']}: n={row['n']:5d} closed={row['closed']:5d} "
            f"bal={row['balanced_acc']:.4f} auc={row['auc']:.4f} "
            f"recall={row['closed_recall']:.4f} fpr={row['fpr']:.4f}"
        )
    print(f"\nsummary: {summary_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
