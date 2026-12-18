"""Offline evidence for the adaptive layer.

Run with the quantization venv, because it has onnxruntime:

    .venv-ppq\\Scripts\\python.exe -m tools.adapt.run_lab --section all

Sections:

  mrl     per-subject calibration on the MRL test split (4 subjects)
  rtbene  the same calibration check on the RT-BENE test split (4 subjects)
  rpi     the same check on the RPi5 target proxy (47 sessions, no subject IDs)
  eyeblink8  the same check on 8 Eyeblink8 video folders (no participant IDs)
  domain  source -> target calibration on the self/glasses clips
  drift   histogram/PSI drift on the conditional score distributions
  hard    active-learning capture rate for confidently-wrong frames

Nothing here changes the firmware.  A section that does not beat the fixed
threshold is a reason NOT to port it.
"""

from __future__ import annotations

import argparse
from pathlib import Path

import numpy as np

from . import calibration as cal
from . import drift
from . import hard_examples as hard
from .data import (
    DATA,
    frames_from_rows,
    flat_samples,
    frame_features,
    load_manifest,
    predict_rows,
)

_CACHE: dict[tuple[str, str | None], list[dict]] = {}


def make_session(onnx: Path):
    import onnxruntime as ort

    return ort.InferenceSession(str(onnx), providers=["CPUExecutionProvider"])


def frames(name: str, sess, split: str | None = None) -> list[dict]:
    key = (name, split)
    if key not in _CACHE:
        rows = load_manifest(DATA / "manifests" / f"{name}.csv", split=split)
        _CACHE[key] = frames_from_rows(predict_rows(rows, sess))
    return _CACHE[key]


def from_pred(y: np.ndarray, pred: np.ndarray) -> dict[str, float]:
    y = np.asarray(y, dtype=np.int64)
    pred = np.asarray(pred, dtype=np.int64)
    tp = int(np.sum((pred == 1) & (y == 1)))
    fp = int(np.sum((pred == 1) & (y == 0)))
    tn = int(np.sum((pred == 0) & (y == 0)))
    fn = int(np.sum((pred == 0) & (y == 1)))
    closed = tp / (tp + fn) if (tp + fn) else float("nan")
    opened = tn / (tn + fp) if (tn + fp) else float("nan")
    fpr = fp / (fp + tn) if (fp + tn) else float("nan")
    return {
        "n": y.size,
        "closed_recall": closed,
        "open_recall": opened,
        "balanced_acc": 0.5 * (closed + opened),
        "fpr": fpr,
        "tp": tp,
        "fp": fp,
        "tn": tn,
        "fn": fn,
    }


def pct(values: list[float], q: float) -> float:
    return float(np.percentile(values, q)) if values else float("nan")


def print_metrics(label: str, m: dict[str, float]) -> None:
    print(
        f"  {label:<30} n={m['n']:5d}  closed={m['closed_recall'] * 100:6.2f}%"
        f"  open={m['open_recall'] * 100:6.2f}%  bal={m['balanced_acc'] * 100:6.2f}%"
        f"  FPR={m['fpr'] * 100:5.2f}%"
    )


def split_half(fs: list[dict], seed: int = 0) -> tuple[list[dict], list[dict]]:
    rng = np.random.default_rng(seed)
    idx = rng.permutation(len(fs))
    cut = len(fs) // 2
    return [fs[i] for i in idx[:cut]], [fs[i] for i in idx[cut:]]


def mrl_section(
    sess,
    min_n: int = 60,
    name: str = "mrl",
    split: str = "test",
    title: str = "MRL test",
) -> None:
    all_frames = frames(name, sess, split=split)
    subjects = sorted({f["subject"] for f in all_frames})
    y_all: list[np.ndarray] = []
    raw_all: list[np.ndarray] = []
    cal_all: list[np.ndarray] = []
    y_valid: list[np.ndarray] = []
    raw_valid: list[np.ndarray] = []
    cal_valid: list[np.ndarray] = []
    thresholds: list[float] = []
    aucs: list[float] = []
    used = 0
    valid = 0

    for subject in subjects:
        fs = [f for f in all_frames if f["subject"] == subject]
        if len(fs) < min_n * 2:
            continue
        cal_f, eval_f = split_half(fs)
        cp, cy = flat_samples(cal_f)
        ep, ey = flat_samples(eval_f)
        if (
            len(cp) < min_n
            or len(ep) < min_n
            or len(np.unique(cy)) < 2
            or len(np.unique(ey)) < 2
        ):
            continue
        used += 1
        raw_pred = (ep >= 0.5).astype(np.int64)
        y_all.append(ey)
        raw_all.append(raw_pred)

        c = cal.calibrate_threshold(cp, cy)
        if c["valid"]:
            valid += 1
            cal_pred = (ep >= c["threshold"]).astype(np.int64)
            thresholds.append(float(c["threshold"]))
            y_valid.append(ey)
            raw_valid.append(raw_pred)
            cal_valid.append(cal_pred)
        else:
            cal_pred = raw_pred
        cal_all.append(cal_pred)
        aucs.append(cal.auc(ey, ep))

    print(
        f"\n=== {title}: per-subject 50/50 calibration split ({used} subjects) ==="
    )
    if not y_all:
        print("  no usable subjects")
        return
    y = np.concatenate(y_all)
    print_metrics("fixed threshold 0.50", from_pred(y, np.concatenate(raw_all)))
    print_metrics(
        "per-subject threshold", from_pred(y, np.concatenate(cal_all))
    )
    if valid:
        yv = np.concatenate(y_valid)
        print(
            f"  valid calibrations: {valid}/{used} "
            f"(AUC >= 0.90, >= 20/class, recall/FPR, >= 5pp gain)"
        )
        print_metrics("  valid subset: 0.50", from_pred(yv, np.concatenate(raw_valid)))
        print_metrics(
            "  valid subset: calibrated",
            from_pred(yv, np.concatenate(cal_valid)),
        )
        print(
            f"  threshold spread p10/p50/p90 = {pct(thresholds, 10):.3f} /"
            f" {pct(thresholds, 50):.3f} / {pct(thresholds, 90):.3f}"
        )
    print(
        f"  eval AUC p10/p50/p90 = {pct(aucs, 10):.4f} / {pct(aucs, 50):.4f} /"
        f" {pct(aucs, 90):.4f}"
    )


def domain_section(sess) -> None:
    src_frames = frames("self_bright", sess)
    sp, sy = flat_samples(src_frames)
    src = cal.calibrate_threshold(sp, sy)
    print("\n=== Domain transfer: source self_bright -> target ===")
    print(
        f"  source valid={src['valid']} reason={src['reason']}"
        f"  thr={src['threshold']:.3f}  AUC={src['auc']:.4f}"
    )
    print_metrics("source raw 0.50", from_pred(sy, (sp >= 0.5).astype(int)))

    for name in ("self_dim", "face_glass_1", "face_glass_2"):
        tf = frames(name, sess)
        tp, ty = flat_samples(tf)
        print(f"\n  -- {name} ({len(tf)} frames, {len(tp)} eye samples) --")
        print_metrics("raw 0.50", from_pred(ty, (tp >= 0.5).astype(int)))
        print(f"  AUC = {cal.auc(ty, tp):.4f}")
        if src["valid"]:
            print_metrics(
                "source threshold (no target labels)",
                from_pred(ty, (tp >= src["threshold"]).astype(int)),
            )

        cal_f, eval_f = split_half(tf)
        cp, cy = flat_samples(cal_f)
        ep, ey = flat_samples(eval_f)
        c = cal.calibrate_threshold(cp, cy)
        print(
            f"  target-oracle valid={c['valid']} reason={c['reason']}"
            f"  thr={c['threshold']:.3f}  AUC={c['auc']:.4f}"
        )
        print_metrics("target oracle raw 0.50", from_pred(ey, (ep >= 0.5).astype(int)))
        if c["valid"]:
            print_metrics(
                "target oracle calibrated",
                from_pred(ey, (ep >= c["threshold"]).astype(int)),
            )


def drift_section(sess) -> None:
    bright = frames("self_bright", sess)
    bf = frame_features(bright)
    cut = int(len(bf) * 0.6)
    base = drift.baseline_from_frames(bf[:cut])
    mon = drift.HistogramDriftMonitor(base)
    hold = max(len(bf) - cut, 1)
    first_false = None
    for i, f in enumerate(bf[cut:]):
        if mon.update(f)["drift"] and first_false is None:
            first_false = i
    print("\n=== Drift monitor (baseline = first 60% of self_bright) ===")
    print(
        f"  self_bright holdout: first drift at {str(first_false):>4} / {hold} frames"
        f"  (same clip; should be none)"
    )

    base_open = base["p_open"]
    base_closed = base["p_closed"]
    for name in ("self_dim", "face_glass_1", "face_glass_2"):
        tf = frames(name, sess)
        feats = frame_features(tf)
        mon.reset()
        first = None
        scores: list[float] = []
        for i, f in enumerate(feats):
            r = mon.update(f)
            scores.append(r["score"])
            if r["drift"] and first is None:
                first = i
        open_vals = np.asarray([f["p_open"] for f in feats if np.isfinite(f["p_open"])])
        closed_vals = np.asarray(
            [f["p_closed"] for f in feats if np.isfinite(f["p_closed"])]
        )
        ks_open = drift.ks_stat(base_open, open_vals)
        ks_closed = (
            drift.ks_stat(base_closed, closed_vals)
            if base_closed.size and closed_vals.size
            else float("nan")
        )
        print(
            f"  {name:<14} first drift at {str(first):>4} / {len(feats)} frames"
            f"  max PSI={max(scores):5.2f}  mean PSI={np.mean(scores):5.2f}"
            f"  KS(open)={ks_open:.3f}  KS(closed)={ks_closed:.3f}"
        )


def hard_section(sess) -> None:
    print("\n=== Hard-example capture (confidently-wrong frames) ===")
    for name in ("self_dim", "face_glass_1", "face_glass_2"):
        tf = frames(name, sess)
        recs = hard.frame_records(tf)
        total_cw = sum(1 for r in recs if r["confident_wrong"])
        total_unc = sum(1 for r in recs if r["uncertain"])
        print(
            f"\n  -- {name}: {len(recs)} frames, confidently wrong {total_cw},"
            f" uncertain {total_unc} --"
        )
        for frac in (0.10, 0.20):
            k = max(1, int(len(recs) * frac))
            line = [f"    budget {frac * 100:2.0f}% ({k} frames):"]
            for strat in ("margin", "entropy", "random"):
                c = hard.capture(recs, k, strat, seed=0)
                line.append(
                    f" {strat} cw={c['confident_wrong_rate'] * 100:5.1f}%"
                    f" unc={c['uncertain_rate'] * 100:5.1f}%"
                )
            print("".join(line))


def rtbene_section(sess) -> None:
    mrl_section(sess, name="rtbene", split="test", title="RT-BENE test")


def rpi_section(sess) -> None:
    mrl_section(
        sess,
        name="rpi_drowsy",
        split="test",
        title="RPi5 target proxy (session-disjoint, NOT subject-disjoint)",
    )


def eyeblink8_section(sess) -> None:
    mrl_section(
        sess,
        name="eyeblink8",
        split="test",
        title="Eyeblink8 video stress (8 folders, NOT 4 subject IDs)",
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Adaptive safety-layer lab")
    parser.add_argument(
        "--section",
        choices=(
            "all",
            "mrl",
            "rtbene",
            "rpi",
            "eyeblink8",
            "domain",
            "drift",
            "hard",
        ),
        default="all",
    )
    parser.add_argument(
        "--onnx", default=str(DATA / "models" / "v4" / "ocec_int8ready.onnx")
    )
    args = parser.parse_args(argv)

    sess = make_session(Path(args.onnx))
    if args.section in ("all", "mrl"):
        mrl_section(sess)
    if args.section == "rtbene":
        rtbene_section(sess)
    if args.section == "rpi":
        rpi_section(sess)
    if args.section == "eyeblink8":
        eyeblink8_section(sess)
    if args.section in ("all", "domain"):
        domain_section(sess)
    if args.section in ("all", "drift"):
        drift_section(sess)
    if args.section in ("all", "hard"):
        hard_section(sess)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
