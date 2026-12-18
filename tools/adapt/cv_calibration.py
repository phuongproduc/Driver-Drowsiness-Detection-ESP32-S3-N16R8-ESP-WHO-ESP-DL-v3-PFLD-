"""Per-driver calibration audit on the grouped-CV out-of-fold predictions.

The grouped-CV run leaves one prediction file per fold:

    data/models/cv/fold*/test_preds.npz

Each subject appears in exactly one fold, so those files are a subject-disjoint
set of scores even though five different models produced them.  This script
uses them to ask the calibration question on **all 37 MRL subjects**, not just
the four-subject shipped test split:

    pick a 50/50 split inside one subject's held-out predictions,
    fit the one-parameter threshold on the calibration half with the gates,
    apply it to the evaluation half, and report whether the gate helped.

The gates are AUC >= 0.90, closed recall >= 0.95, FPR <= 0.05, at least
20 samples per class, and a meaningful balanced-accuracy gain over the fixed
0.50 point on the calibration half.  The last gate is the difference between
"the threshold is admissible" and "the session shows a reason to move it";
without it, a subject whose 0.50 point already works can be made worse.

The split is random at patch level, matching `run_lab.mrl_section`.  Adjacent
video frames are correlated, so this is an optimistic simulation of a separate
calibration session, not a substitute for recording one.  A chronological
split is not available: for every subject with both classes, MRL numbers all
closed frames before all open frames (for example, `mrl_s0014` is 3,768 closed
then 5,116 open), so a first-half/second-half split is single-class.  The
random split is the only surrogate this manifest supports.  When the gate
fails, the policy falls back
to the fixed p >= 0.50 threshold and would report `UNRELIABLE`; that is scored,
not silently dropped.

A single split is noisy near the gates, so `--sweep N` repeats the same audit
over N deterministic seeds and reports the range.  The checked-in CSV is the
single `--seed 0` split; the sweep is the honest summary.

    .venv-ppq\\Scripts\\python.exe -m tools.adapt.cv_calibration
    .venv-ppq\\Scripts\\python.exe -m tools.adapt.cv_calibration --sweep 50
"""

from __future__ import annotations

import argparse
import csv
import json
import math
from collections import Counter
from pathlib import Path
from typing import Any

import numpy as np

from . import calibration as cal

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_CV = ROOT / "data" / "models" / "cv"


def load_predictions(cv_dir: Path) -> dict[str, tuple[np.ndarray, np.ndarray]]:
    files = sorted(cv_dir.glob("fold*/test_preds.npz"))
    if not files:
        raise SystemExit(f"{cv_dir}: no fold*/test_preds.npz files")
    grouped: dict[str, list[tuple[float, int]]] = {}
    for path in files:
        data = np.load(path, allow_pickle=False)
        for subject, p, y in zip(data["subject"], data["p"], data["y"]):
            grouped.setdefault(str(subject), []).append((float(p), int(y)))
    out = {}
    for subject, rows in grouped.items():
        arr = np.asarray(rows, dtype=np.float64)
        out[subject] = (arr[:, 0], arr[:, 1].astype(np.int64))
    return out


def split_half(
    p: np.ndarray, y: np.ndarray, seed: int
) -> tuple[np.ndarray, np.ndarray]:
    del y  # split is label-agnostic; kept in the signature for readability
    rng = np.random.default_rng(seed)
    idx = rng.permutation(len(p))
    cut = len(p) // 2
    return idx[:cut], idx[cut:]


def fmt(value: Any) -> str:
    if value is None:
        return ""
    if isinstance(value, float) and not np.isfinite(value):
        return ""
    if isinstance(value, float):
        return f"{value:.6f}"
    return str(value)


def json_safe(value: Any) -> Any:
    if isinstance(value, dict):
        return {key: json_safe(item) for key, item in value.items()}
    if isinstance(value, (list, tuple)):
        return [json_safe(item) for item in value]
    if isinstance(value, (float, np.floating)) and not math.isfinite(float(value)):
        return None
    return value


def stats(values: list[float]) -> dict[str, float]:
    if not values:
        return {
            "mean": float("nan"),
            "std": float("nan"),
            "min": float("nan"),
            "max": float("nan"),
        }
    return {
        "mean": float(np.mean(values)),
        "std": float(np.std(values)),
        "min": float(np.min(values)),
        "max": float(np.max(values)),
    }


def audit(
    predictions: dict[str, tuple[np.ndarray, np.ndarray]],
    seed: int,
    min_auc: float,
    min_recall: float,
    max_fpr: float,
    min_per_class: int,
    min_gain: float = 0.05,
) -> tuple[list[dict], dict]:
    rows = []
    reasons: Counter[str] = Counter()
    for index, subject in enumerate(sorted(predictions)):
        p, y = predictions[subject]
        cal_idx, eval_idx = split_half(p, y, seed + index)
        cal_p, cal_y = p[cal_idx], y[cal_idx]
        eval_p, eval_y = p[eval_idx], y[eval_idx]
        cal_fixed = cal.binary_metrics(cal_p, cal_y, 0.5)["balanced_acc"]
        result = cal.calibrate_threshold(
            cal_p,
            cal_y,
            min_auc=min_auc,
            min_recall=min_recall,
            max_fpr=max_fpr,
            min_per_class=min_per_class,
            min_gain=min_gain,
        )
        fixed = cal.binary_metrics(eval_p, eval_y, 0.5)
        if result["valid"]:
            calibrated = cal.binary_metrics(eval_p, eval_y, result["threshold"])
        else:
            calibrated = fixed
        reasons[result["reason"]] += 1
        rows.append(
            {
                "subject": subject,
                "n": len(p),
                "closed": int(y.sum()),
                "open": int((y == 0).sum()),
                "cal_n": len(cal_p),
                "eval_n": len(eval_p),
                "cal_closed": int(cal_y.sum()),
                "cal_open": int((cal_y == 0).sum()),
                "cal_auc": float(result["auc"]),
                "valid": bool(result["valid"]),
                "reason": result["reason"],
                "threshold": float(result["threshold"]),
                "cal_fixed_bal": float(cal_fixed),
                "cal_cal_bal": (
                    float(
                        cal.binary_metrics(
                            cal_p, cal_y, result["threshold"]
                        )["balanced_acc"]
                    )
                    if np.isfinite(result["threshold"])
                    else float("nan")
                ),
                "cal_gain": (
                    float(result["gain"])
                    if np.isfinite(result["gain"])
                    else float("nan")
                ),
                "eval_auc": float(cal.auc(eval_y, eval_p)),
                "fixed_bal": float(fixed["balanced_acc"]),
                "fixed_recall": float(fixed["closed_recall"]),
                "fixed_fpr": float(fixed["fpr"]),
                "cal_bal": float(calibrated["balanced_acc"]),
                "cal_recall": float(calibrated["closed_recall"]),
                "cal_fpr": float(calibrated["fpr"]),
                "delta_bal": float(
                    calibrated["balanced_acc"] - fixed["balanced_acc"]
                ),
            }
        )

    eval_rows = [
        row
        for row in rows
        if row["closed"] > 0
        and row["open"] > 0
        and np.isfinite(row["fixed_bal"])
        and np.isfinite(row["cal_bal"])
    ]
    valid = [row for row in eval_rows if row["valid"]]
    improved = [row for row in valid if row["delta_bal"] > 1e-9]
    worsened = [row for row in valid if row["delta_bal"] < -1e-9]
    same = len(valid) - len(improved) - len(worsened)

    def mean(key: str, selected: list[dict]) -> float:
        return (
            float(np.mean([row[key] for row in selected]))
            if selected
            else float("nan")
        )

    summary = {
        "config": {
            "seed": seed,
            "split": "random 50/50 patch split within each subject",
            "min_auc": min_auc,
            "min_recall": min_recall,
            "max_fpr": max_fpr,
            "min_per_class": min_per_class,
            "min_gain": min_gain,
        },
        "n_subjects": len(rows),
        "n_evaluable": len(eval_rows),
        "n_valid": len(valid),
        "n_invalid": len(eval_rows) - len(valid),
        "reasons": dict(sorted(reasons.items())),
        "valid": {
            "n": len(valid),
            "improved": len(improved),
            "worsened": len(worsened),
            "same": same,
            "fixed_bal": mean("fixed_bal", valid),
            "cal_bal": mean("cal_bal", valid),
            "delta_bal": mean("delta_bal", valid),
            "fixed_recall": mean("fixed_recall", valid),
            "cal_recall": mean("cal_recall", valid),
            "fixed_fpr": mean("fixed_fpr", valid),
            "cal_fpr": mean("cal_fpr", valid),
        },
        "policy_all_evaluable": {
            "n": len(eval_rows),
            "fixed_bal": mean("fixed_bal", eval_rows),
            "policy_bal": mean("cal_bal", eval_rows),
            "delta_bal": mean("delta_bal", eval_rows),
            "fixed_recall": mean("fixed_recall", eval_rows),
            "policy_recall": mean("cal_recall", eval_rows),
            "fixed_fpr": mean("fixed_fpr", eval_rows),
            "policy_fpr": mean("cal_fpr", eval_rows),
        },
        "subjects": rows,
    }
    return rows, summary


def sweep_summary(
    seed_values: list[dict],
    start_seed: int,
    min_auc: float,
    min_recall: float,
    max_fpr: float,
    min_per_class: int,
    min_gain: float,
) -> dict:
    n_valid = [float(v["n_valid"]) for v in seed_values]
    worsened = [float(v["valid"]["worsened"]) for v in seed_values]
    valid_delta = [float(v["valid"]["delta_bal"]) for v in seed_values]
    policy_delta = [float(v["policy_all_evaluable"]["delta_bal"]) for v in seed_values]
    policy_bal = [float(v["policy_all_evaluable"]["policy_bal"]) for v in seed_values]
    histogram = Counter(int(v) for v in worsened)

    subjects = sorted(
        {row["subject"] for seed in seed_values for row in seed["subjects"]}
    )
    stability: dict[str, dict] = {
        subject: {
            "pass": 0,
            "evaluable": 0,
            "improved": 0,
            "worsened": 0,
            "same": 0,
            "delta_bal": [],
        }
        for subject in subjects
    }
    for seed in seed_values:
        for row in seed["subjects"]:
            item = stability[row["subject"]]
            evaluable = (
                row["closed"] > 0
                and row["open"] > 0
                and math.isfinite(row["fixed_bal"])
                and math.isfinite(row["cal_bal"])
            )
            if evaluable:
                item["evaluable"] += 1
            if not row["valid"]:
                continue
            item["pass"] += 1
            item["delta_bal"].append(float(row["delta_bal"]))
            if row["delta_bal"] > 1e-9:
                item["improved"] += 1
            elif row["delta_bal"] < -1e-9:
                item["worsened"] += 1
            else:
                item["same"] += 1
    subject_stability = {
        subject: {
            "pass": item["pass"],
            "evaluable": item["evaluable"],
            "pass_freq": (
                item["pass"] / item["evaluable"] if item["evaluable"] else None
            ),
            "improved": item["improved"],
            "worsened": item["worsened"],
            "same": item["same"],
            "delta_bal": stats(item["delta_bal"]),
        }
        for subject, item in stability.items()
    }

    return {
        "config": {
            "start_seed": start_seed,
            "n_seeds": len(seed_values),
            "split": "random 50/50 patch split within each subject",
            "min_auc": min_auc,
            "min_recall": min_recall,
            "max_fpr": max_fpr,
            "min_per_class": min_per_class,
            "min_gain": min_gain,
        },
        "n_valid": stats(n_valid),
        "valid_worsened": stats(worsened),
        "valid_delta_bal": stats(valid_delta),
        "policy_delta_bal": stats(policy_delta),
        "policy_bal": stats(policy_bal),
        "policy_positive": sum(1 for v in policy_delta if v > 0),
        "valid_positive": sum(1 for v in valid_delta if v > 0),
        "worsened_histogram": {str(k): histogram[k] for k in sorted(histogram)},
        "subject_stability": subject_stability,
    }


def write_stability_csv(summary: dict, path: Path) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fields = [
        "subject",
        "pass",
        "evaluable",
        "pass_freq",
        "improved",
        "worsened",
        "same",
        "delta_mean",
        "delta_min",
        "delta_max",
    ]
    with path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=fields)
        writer.writeheader()
        for subject, item in sorted(summary["subject_stability"].items()):
            delta = item["delta_bal"]
            writer.writerow(
                {
                    "subject": subject,
                    "pass": item["pass"],
                    "evaluable": item["evaluable"],
                    "pass_freq": fmt(item["pass_freq"]),
                    "improved": item["improved"],
                    "worsened": item["worsened"],
                    "same": item["same"],
                    "delta_mean": fmt(delta["mean"]),
                    "delta_min": fmt(delta["min"]),
                    "delta_max": fmt(delta["max"]),
                }
            )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="CV calibration audit")
    parser.add_argument("--cv-dir", default=str(DEFAULT_CV))
    parser.add_argument("--seed", type=int, default=0)
    parser.add_argument("--max-fpr", type=float, default=0.05)
    parser.add_argument("--min-recall", type=float, default=0.95)
    parser.add_argument("--min-auc", type=float, default=0.90)
    parser.add_argument("--min-per-class", type=int, default=20)
    parser.add_argument(
        "--min-gain",
        type=float,
        default=0.05,
        help="minimum balanced-accuracy gain over 0.50 on the calibration half",
    )
    parser.add_argument(
        "--sweep",
        type=int,
        default=1,
        help="repeat over N seeds and report the range; 1 = only --seed",
    )
    parser.add_argument(
        "--out",
        default=str(ROOT / "docs" / "cv_calibration_subjects.csv"),
    )
    parser.add_argument(
        "--summary",
        default=str(ROOT / "data" / "models" / "cv" / "calibration_summary.json"),
    )
    parser.add_argument(
        "--sweep-summary",
        default=str(ROOT / "data" / "models" / "cv" / "calibration_sweep.json"),
    )
    parser.add_argument(
        "--stability-csv",
        default=str(ROOT / "docs" / "cv_calibration_stability.csv"),
    )
    args = parser.parse_args(argv)
    if args.sweep < 1:
        parser.error("--sweep must be >= 1")
    if args.min_per_class < 1:
        parser.error("--min-per-class must be >= 1")
    if not 0.0 <= args.min_gain < 1.0:
        parser.error("--min-gain must be in [0, 1)")

    predictions = load_predictions(Path(args.cv_dir))
    rows, summary = audit(
        predictions,
        args.seed,
        args.min_auc,
        args.min_recall,
        args.max_fpr,
        args.min_per_class,
        args.min_gain,
    )

    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    with out.open("w", newline="", encoding="utf-8") as handle:
        fields = [
            "subject",
            "n",
            "closed",
            "open",
            "cal_n",
            "eval_n",
            "cal_closed",
            "cal_open",
            "cal_auc",
            "valid",
            "reason",
            "threshold",
            "cal_fixed_bal",
            "cal_cal_bal",
            "cal_gain",
            "eval_auc",
            "fixed_bal",
            "fixed_recall",
            "fixed_fpr",
            "cal_bal",
            "cal_recall",
            "cal_fpr",
            "delta_bal",
        ]
        writer = csv.DictWriter(handle, fieldnames=fields)
        writer.writeheader()
        for row in rows:
            writer.writerow({key: fmt(row[key]) for key in fields})
    summary_path = Path(args.summary)
    summary_path.parent.mkdir(parents=True, exist_ok=True)
    summary_path.write_text(
        json.dumps(json_safe(summary), indent=2), encoding="utf-8"
    )

    print(
        f"subjects={summary['n_subjects']}  evaluable={summary['n_evaluable']}  "
        f"valid={summary['n_valid']}  "
        f"invalid={summary['n_invalid']}"
    )
    print(
        "reasons: "
        + ", ".join(f"{k}={v}" for k, v in summary["reasons"].items())
    )
    if summary["valid"]["n"]:
        print(
            "valid subjects: fixed bal={:.4f} -> calibrated {:.4f} "
            "({:+.4f}); recall {:.4f} -> {:.4f}; FPR {:.4f} -> {:.4f}".format(
                summary["valid"]["fixed_bal"],
                summary["valid"]["cal_bal"],
                summary["valid"]["delta_bal"],
                summary["valid"]["fixed_recall"],
                summary["valid"]["cal_recall"],
                summary["valid"]["fixed_fpr"],
                summary["valid"]["cal_fpr"],
            )
        )
        print(
            f"  improved={summary['valid']['improved']} "
            f"worsened={summary['valid']['worsened']} "
            f"same={summary['valid']['same']}"
        )
    p = summary["policy_all_evaluable"]
    print(
        f"policy (calibrate if valid, else 0.50) on {p['n']} subjects: "
        f"fixed bal={p['fixed_bal']:.4f} -> {p['policy_bal']:.4f} "
        f"({p['delta_bal']:+.4f}); recall {p['fixed_recall']:.4f} -> "
        f"{p['policy_recall']:.4f}; FPR {p['fixed_fpr']:.4f} -> "
        f"{p['policy_fpr']:.4f}"
    )
    print("per-subject rows:")
    for row in rows:
        print(
            f"  {row['subject']}: n={row['n']:5d} "
            f"cal={row['cal_n']:5d} auc={row['cal_auc']:.4f} "
            f"valid={str(row['valid']):5s} reason={row['reason']:<24s} "
            f"bal {row['fixed_bal']:.4f}->{row['cal_bal']:.4f}"
        )
    print(f"\ncsv: {out}")
    print(f"summary: {summary_path}")

    if args.sweep > 1:
        seeds = []
        for seed in range(args.seed, args.seed + args.sweep):
            _, seed_summary = audit(
                predictions,
                seed,
                args.min_auc,
                args.min_recall,
                args.max_fpr,
                args.min_per_class,
                args.min_gain,
            )
            seeds.append(seed_summary)
        agg = sweep_summary(
            seeds,
            args.seed,
            args.min_auc,
            args.min_recall,
            args.max_fpr,
            args.min_per_class,
            args.min_gain,
        )
        sweep_path = Path(args.sweep_summary)
        sweep_path.parent.mkdir(parents=True, exist_ok=True)
        sweep_path.write_text(
            json.dumps(json_safe(agg), indent=2), encoding="utf-8"
        )
        stability_path = Path(args.stability_csv)
        write_stability_csv(agg, stability_path)
        print(
            f"\nsweep {args.sweep} seeds {args.seed}.."
            f"{args.seed + args.sweep - 1}:"
        )
        for key in (
            "n_valid",
            "valid_worsened",
            "valid_delta_bal",
            "policy_delta_bal",
            "policy_bal",
        ):
            s = agg[key]
            print(
                f"  {key:18s} mean={s['mean']:+.4f} std={s['std']:.4f} "
                f"min={s['min']:+.4f} max={s['max']:+.4f}"
            )
        print(
            f"  policy gain > 0 on {agg['policy_positive']}/"
            f"{args.sweep} seeds; valid-subject gain > 0 on "
            f"{agg['valid_positive']}/{args.sweep} seeds"
        )
        stability = agg["subject_stability"]
        always = [
            subject
            for subject, item in stability.items()
            if item["pass"] == args.sweep
        ]
        any_pass = [
            subject for subject, item in stability.items() if item["pass"] > 0
        ]
        always_worse = [
            subject for subject in always if stability[subject]["worsened"] > 0
        ]
        print(
            f"  subject gates: {len(always)} pass every split, "
            f"{len(any_pass)} pass at least one; {len(always_worse)} of the "
            f"always-pass subjects worsen on at least one split"
        )
        print(f"sweep summary: {sweep_path}")
        print(f"stability csv: {stability_path}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
