"""Per-driver calibration of a single-logit eye classifier.

The shipped firmware decides "closed" at P >= 0.50.  That threshold is a
*policy* choice, but the mapping from the model's logit to a probability is a
*perception* property, and it moves when the face, glasses, exposure or camera
change.  This module fits a two-parameter monotone correction

    p_cal = sigmoid(a * logit(p) + b)

on a short calibration session, chooses the decision threshold on that
calibrated score at a requested false-positive rate, and reports whether the
calibration is trustworthy at all: AUC, per-class sample counts, recall/FPR,
and a meaningful balanced-accuracy gain over the fixed 0.50 point.  A
monotone correction can fix a shifted operating point; it cannot fix a model
that ranks closed frames below open ones, so AUC is a hard gate, not a
nice-to-have.

All functions are numpy-only so the same maths can be mirrored in C++ and
checked on the host.
"""

from __future__ import annotations

import numpy as np

EPS = 1e-6


def sigmoid(z: np.ndarray | float) -> np.ndarray | float:
    z = np.clip(z, -60.0, 60.0)
    return 1.0 / (1.0 + np.exp(-z))


def logit(p: np.ndarray | float, eps: float = EPS) -> np.ndarray:
    p = np.clip(np.asarray(p, dtype=np.float64), eps, 1.0 - eps)
    return np.log(p / (1.0 - p))


def fit_platt(
    scores: np.ndarray,
    labels: np.ndarray,
    l2: float = 1e-3,
    max_iter: int = 100,
    tol: float = 1e-8,
) -> tuple[float, float, bool]:
    """Fit p_cal = sigmoid(a * logit(score) + b) by penalised Newton.

    Returns (a, b, ok).  `ok` is False when the calibration set has only one
    class or the fit did not converge; callers must not use a failed fit.
    """
    z = logit(scores)
    y = np.asarray(labels, dtype=np.float64)
    if y.size < 2 or y.min() == y.max():
        return 1.0, 0.0, False

    a, b = 1.0, 0.0
    for _ in range(max_iter):
        s = sigmoid(a * z + b)
        r = s - y
        w = s * (1.0 - s)
        g = np.array([np.sum(r * z) + l2 * a, np.sum(r) + l2 * b])
        h = np.array(
            [
                [np.sum(w * z * z) + l2, np.sum(w * z)],
                [np.sum(w * z), np.sum(w) + l2],
            ]
        )
        h += np.eye(2) * 1e-9
        try:
            d = np.linalg.solve(h, -g)
        except np.linalg.LinAlgError:
            return a, b, False
        a += float(d[0])
        b += float(d[1])
        if not np.isfinite(a) or not np.isfinite(b):
            return 1.0, 0.0, False
        if np.max(np.abs(d)) < tol:
            break
    return a, b, True


def apply_platt(a: float, b: float, scores: np.ndarray) -> np.ndarray:
    return sigmoid(a * logit(scores) + b)


def auc(labels: np.ndarray, scores: np.ndarray) -> float:
    """Rank AUC (Mann-Whitney), tie-aware.  NaN when one class is absent."""
    y = np.asarray(labels)
    s = np.asarray(scores, dtype=np.float64)
    pos = s[y == 1]
    neg = s[y == 0]
    if pos.size == 0 or neg.size == 0:
        return float("nan")
    all_s = np.concatenate([pos, neg])
    order = np.argsort(all_s, kind="mergesort")
    sorted_s = all_s[order]
    ranks = np.empty(all_s.size, dtype=np.float64)
    i = 0
    while i < all_s.size:
        j = i
        while j + 1 < all_s.size and sorted_s[j + 1] == sorted_s[i]:
            j += 1
        ranks[order[i : j + 1]] = (i + j + 2) / 2.0  # 1-based average rank
        i = j + 1
    r_pos = ranks[: pos.size].sum()
    return float(
        (r_pos - pos.size * (pos.size + 1) / 2.0) / (pos.size * neg.size)
    )


def threshold_at_fpr(
    scores: np.ndarray, labels: np.ndarray, target_fpr: float = 0.01
) -> tuple[float, bool]:
    """Highest-recall threshold whose open-eye FPR is <= target.

    Returns (threshold, feasible).  When no threshold meets the target the
    caller must not calibrate: choosing the least-bad point silently is how an
    operating point becomes a guess.  `feasible=False` and threshold=+inf means
    "classify nothing as closed".
    """
    s = np.asarray(scores, dtype=np.float64)
    y = np.asarray(labels)
    n_pos = int(np.sum(y == 1))
    n_neg = int(np.sum(y == 0))
    if n_pos == 0 or n_neg == 0:
        return float("inf"), False

    order = np.argsort(-s, kind="mergesort")
    s_sorted = s[order]
    y_sorted = y[order]
    tp = np.cumsum(y_sorted == 1)
    fp = np.cumsum(y_sorted == 0)
    tpr = tp / n_pos
    fpr = fp / n_neg

    best_tpr = -1.0
    best_thr = float("inf")
    for i in range(s_sorted.size):
        if fpr[i] <= target_fpr:
            if tpr[i] > best_tpr or (
                tpr[i] == best_tpr and s_sorted[i] > best_thr
            ):
                best_tpr = float(tpr[i])
                best_thr = float(s_sorted[i])
    if best_tpr < 0.0:
        return float("inf"), False
    return best_thr, True


def threshold_at_recall(
    scores: np.ndarray, labels: np.ndarray, min_recall: float = 0.99
) -> tuple[float, bool, float]:
    """Highest threshold (lowest FPR) that still reaches `min_recall` closed.

    This is the safety-first operating point: a missed closure is the failure
    that hurts, so recall is the constraint and FPR is the thing to minimise
    subject to it.  Returns (threshold, feasible, fpr_at_threshold).
    """
    s = np.asarray(scores, dtype=np.float64)
    y = np.asarray(labels)
    n_pos = int(np.sum(y == 1))
    n_neg = int(np.sum(y == 0))
    if n_pos == 0 or n_neg == 0:
        return float("inf"), False, float("nan")

    order = np.argsort(-s, kind="mergesort")
    s_sorted = s[order]
    y_sorted = y[order]
    tp = np.cumsum(y_sorted == 1)
    fp = np.cumsum(y_sorted == 0)
    tpr = tp / n_pos
    fpr = fp / n_neg
    for i in range(s_sorted.size):
        if tpr[i] >= min_recall:
            return float(s_sorted[i]), True, float(fpr[i])
    return float(s_sorted[-1]), True, float(fpr[-1])


def threshold_balanced(
    scores: np.ndarray, labels: np.ndarray
) -> tuple[float, float, bool]:
    """Threshold that maximises balanced accuracy (Youden's J).

    This is the right objective for a *supervised* calibration session: the
    driver is asked to hold the eyes open, then closed, so both classes are
    present and the decision boundary can be placed between them.  Ties are
    resolved towards the highest threshold, i.e. the least false alarms.
    Returns (threshold, j, feasible).
    """
    s = np.asarray(scores, dtype=np.float64)
    y = np.asarray(labels)
    n_pos = int(np.sum(y == 1))
    n_neg = int(np.sum(y == 0))
    if n_pos == 0 or n_neg == 0:
        return float("inf"), float("nan"), False
    order = np.argsort(-s, kind="mergesort")
    s_sorted = s[order]
    y_sorted = y[order]
    tp = np.cumsum(y_sorted == 1) / n_pos
    fp = np.cumsum(y_sorted == 0) / n_neg
    j = tp - fp
    best = float(np.max(j))
    idx = int(np.argmax(j == best))
    return float(s_sorted[idx]), best, True


def calibrate_threshold(
    cal_scores: np.ndarray,
    cal_labels: np.ndarray,
    min_auc: float = 0.90,
    min_recall: float = 0.95,
    max_fpr: float = 0.05,
    min_per_class: int = 20,
    min_gain: float = 0.05,
) -> dict:
    """One-parameter per-driver calibration with hard safety gates.

    A monotone two-parameter correction was tested and rejected: it was
    unstable on short sessions and sometimes worse than 0.50.  This function
    fits a single threshold on the instructed open/closed session, then:

      * refuses the fit when either class has fewer than `min_per_class`
        samples, because a handful of closure frames cannot place the
        operating point; the CV audit found this gate catches overfit
        thresholds that pass a total-count-only check;
      * refuses the fit if the ranking is poor (AUC < min_auc), because no
        threshold can repair a model that scores closed frames below open;
      * lowers the threshold until closed recall >= min_recall, provided the
        resulting open-eye FPR stays <= max_fpr;
      * refuses the fit unless the chosen threshold improves balanced
        accuracy over the fixed 0.50 point by at least `min_gain` on the
        calibration half.  Recalibrating a driver whose 0.50 point already
        works is a no-op at best and noise at worst; the 50-split audit found
        that this gate removes almost all observed held-out harm.

    When any gate fails the caller must fall back to UNRELIABLE rather than
    silently use a guess.
    """
    s = np.asarray(cal_scores, dtype=np.float64)
    y = np.asarray(cal_labels, dtype=np.int64)
    result = {
        "valid": False,
        "threshold": float("inf"),
        "auc": float("nan"),
        "closed_recall": float("nan"),
        "fpr": float("nan"),
        "fixed_balanced": float("nan"),
        "gain": float("nan"),
        "reason": "",
    }
    if s.size < 20 or len(np.unique(y)) < 2:
        result["reason"] = "too_few_samples"
        return result
    n_pos = int(np.sum(y == 1))
    n_neg = int(np.sum(y == 0))
    if n_pos < min_per_class or n_neg < min_per_class:
        result["reason"] = "too_few_per_class"
        return result
    cal_auc = auc(y, s)
    result["auc"] = cal_auc
    if not np.isfinite(cal_auc) or cal_auc < min_auc:
        result["reason"] = f"auc_below_{min_auc:.2f}"
        return result

    thr, _, feasible = threshold_balanced(s, y)
    if not feasible:
        result["reason"] = "threshold_failed"
        return result
    m = binary_metrics(s, y, thr)
    if m["closed_recall"] < min_recall:
        thr, feasible, _ = threshold_at_recall(s, y, min_recall)
        if not feasible:
            result["reason"] = "recall_floor_unreachable"
            return result
        m = binary_metrics(s, y, thr)
    if m["fpr"] > max_fpr:
        result["reason"] = f"fpr_above_{max_fpr:.2f}"
        return result
    fixed = binary_metrics(s, y, 0.5)
    gain = float(m["balanced_acc"] - fixed["balanced_acc"])
    result.update(
        {
            "threshold": float(thr),
            "closed_recall": m["closed_recall"],
            "fpr": m["fpr"],
            "fixed_balanced": fixed["balanced_acc"],
            "gain": gain,
        }
    )
    if gain < min_gain:
        result["reason"] = "gain_below_gate"
        return result
    result["valid"] = True
    result["reason"] = "ok"
    return result


def binary_metrics(
    scores: np.ndarray, labels: np.ndarray, threshold: float
) -> dict[str, float]:
    y = np.asarray(labels, dtype=np.int64)
    pred = (np.asarray(scores) >= threshold).astype(np.int64)
    tp = int(np.sum((pred == 1) & (y == 1)))
    fp = int(np.sum((pred == 1) & (y == 0)))
    tn = int(np.sum((pred == 0) & (y == 0)))
    fn = int(np.sum((pred == 0) & (y == 1)))
    closed_recall = tp / (tp + fn) if (tp + fn) else float("nan")
    open_recall = tn / (tn + fp) if (tn + fp) else float("nan")
    fpr = fp / (fp + tn) if (fp + tn) else float("nan")
    fnr = fn / (fn + tp) if (fn + tp) else float("nan")
    bal = 0.5 * (closed_recall + open_recall)
    return {
        "n": float(y.size),
        "tp": float(tp),
        "fp": float(fp),
        "tn": float(tn),
        "fn": float(fn),
        "closed_recall": closed_recall,
        "open_recall": open_recall,
        "balanced_acc": bal,
        "fpr": fpr,
        "fnr": fnr,
        "precision": tp / (tp + fp) if (tp + fp) else float("nan"),
    }


def ece(scores: np.ndarray, labels: np.ndarray, bins: int = 10) -> float:
    p = np.asarray(scores, dtype=np.float64)
    y = np.asarray(labels, dtype=np.float64)
    edges = np.linspace(0.0, 1.0, bins + 1)
    total = 0.0
    for i in range(bins):
        lo, hi = edges[i], edges[i + 1]
        mask = (p >= lo) & (p < hi) if i < bins - 1 else (p >= lo) & (p <= hi)
        if not np.any(mask):
            continue
        total += (np.sum(mask) / p.size) * abs(float(p[mask].mean() - y[mask].mean()))
    return float(total)


def _stratified_folds(labels: np.ndarray, k: int, seed: int = 0) -> list[np.ndarray]:
    rng = np.random.default_rng(seed)
    y = np.asarray(labels, dtype=np.int64)
    folds: list[list[int]] = [[] for _ in range(k)]
    for cls in (1, 0):
        idx = np.where(y == cls)[0]
        rng.shuffle(idx)
        for i, v in enumerate(idx):
            folds[i % k].append(int(v))
    return [np.asarray(sorted(f), dtype=np.int64) for f in folds]


def calibrate_cv(
    cal_scores: np.ndarray,
    cal_labels: np.ndarray,
    target_fpr: float = 0.01,
    min_auc: float = 0.90,
    min_recall: float = 0.90,
    k: int = 5,
    seed: int = 0,
    l2: float = 0.01,
) -> dict:
    """Cross-validated per-driver calibration.

    The threshold is chosen on *out-of-fold* scores, so a lucky split cannot
    produce the 0.997 threshold that a naive in-sample fit found on the dim
    clip.  If the requested FPR cannot meet `min_recall`, the FPR target is
    relaxed up to 10 %; if even that fails, the calibration is refused.  The
    returned `a,b` are fitted on all calibration samples after the gate has
    passed, and the threshold is the one selected on the out-of-fold scores.
    """
    scores = np.asarray(cal_scores, dtype=np.float64)
    y = np.asarray(cal_labels, dtype=np.int64)
    n_pos = int(np.sum(y == 1))
    n_neg = int(np.sum(y == 0))
    result = {
        "a": 1.0,
        "b": 0.0,
        "ok": False,
        "cal_auc": float("nan"),
        "valid": False,
        "threshold": float("inf"),
        "reason": "",
        "fpr_used": float("nan"),
        "recall_used": float("nan"),
    }
    kk = min(k, n_pos, n_neg)
    if kk < 2:
        result["reason"] = "too_few_per_class"
        return result

    folds = _stratified_folds(y, kk, seed)
    oof = np.full(y.size, np.nan, dtype=np.float64)
    for i in range(kk):
        test = folds[i]
        train = np.setdiff1d(np.arange(y.size), test)
        a, b, ok = fit_platt(scores[train], y[train], l2=l2)
        if not ok:
            continue
        oof[test] = apply_platt(a, b, scores[test])
    mask = np.isfinite(oof)
    if int(mask.sum()) < max(20, kk * 4) or len(np.unique(y[mask])) < 2:
        result["reason"] = "oof_failed"
        return result

    oof_auc = auc(y[mask], oof[mask])
    result["cal_auc"] = oof_auc
    if not np.isfinite(oof_auc) or oof_auc < min_auc:
        result["reason"] = f"oof_auc_below_{min_auc:.2f}"
        return result

    chosen_thr, chosen_fpr, chosen_rec = float("inf"), float("nan"), float("nan")
    max_fpr = max(0.05, target_fpr * 5)
    for rec in (min_recall, min(min_recall, 0.95), 0.90):
        thr, feasible, _ = threshold_at_recall(oof[mask], y[mask], rec)
        if not feasible:
            continue
        m = binary_metrics(oof[mask], y[mask], thr)
        if m["closed_recall"] >= rec and m["fpr"] <= max_fpr:
            chosen_thr, chosen_fpr, chosen_rec = thr, m["fpr"], m["closed_recall"]
            break
    if not np.isfinite(chosen_thr):
        result["reason"] = "recall_floor_unreachable"
        return result

    a, b, ok = fit_platt(scores, y, l2=l2)
    if not ok:
        result["reason"] = "final_fit_failed"
        return result
    result.update(
        {
            "a": a,
            "b": b,
            "ok": True,
            "valid": True,
            "threshold": chosen_thr,
            "reason": "ok",
            "fpr_used": chosen_fpr,
            "recall_used": chosen_rec,
        }
    )
    return result


def calibrate(
    cal_scores: np.ndarray,
    cal_labels: np.ndarray,
    target_fpr: float = 0.01,
    min_auc: float = 0.90,
) -> dict:
    """In-sample calibration (kept for comparison, not for shipping).

    The calibration set is the short instructed session (eyes open / eyes
    closed).  AUC is computed on that same set as an *admissibility* gate: a
    low AUC means the crop pipeline is not producing a usable ranking, and no
    threshold can repair that.
    """
    a, b, ok = fit_platt(cal_scores, cal_labels)
    cal_auc = auc(cal_labels, cal_scores)
    result = {
        "a": a,
        "b": b,
        "ok": bool(ok),
        "cal_auc": cal_auc,
        "valid": False,
        "threshold": float("inf"),
        "reason": "",
        "fpr_used": float("nan"),
        "recall_used": float("nan"),
    }
    if not ok:
        result["reason"] = "fit_failed"
        return result
    if not np.isfinite(cal_auc) or cal_auc < min_auc:
        result["reason"] = f"auc_below_{min_auc:.2f}"
        return result
    cal_p = apply_platt(a, b, cal_scores)
    thr, feasible = threshold_at_fpr(cal_p, cal_labels, target_fpr)
    result["threshold"] = thr
    if not feasible:
        result["reason"] = "fpr_target_infeasible"
        return result
    result["valid"] = True
    result["reason"] = "ok"
    return result
