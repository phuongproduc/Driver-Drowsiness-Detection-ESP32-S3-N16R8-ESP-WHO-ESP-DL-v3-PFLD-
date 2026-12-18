"""Streaming drift detector for the eye-crop input, plus batch helpers.

The monitor does not touch the alarm.  It answers one question: "has the input
distribution moved away from the session the calibration was fitted on?"  If
yes, the safe response is to stop claiming a level and ask for a new
calibration session, not to extrapolate an old threshold into a new domain.

The firmware mirror uses the same EWMA + robust-floor rule; the batch helpers
here are for the offline lab only.
"""

from __future__ import annotations

from collections import deque

import numpy as np

# A feature's own standard deviation can be tiny on a clean clip, which would
# make every later frame look like a 10-sigma event.  These floors are the
# smallest change that is still physically meaningful on this rig.
FEATURE_FLOORS = {
    "p_mean": 0.05,
    "p_open": 0.03,
    "p_closed": 0.03,
    "p_std": 0.05,
    "hidden_frac": 0.02,
    "disagree": 0.05,
    "iod": 5.0,
    "sharp_log": 0.20,
    "luma": 10.0,
}


def ks_stat(a: np.ndarray, b: np.ndarray) -> float:
    """Two-sample Kolmogorov-Smirnov statistic in [0, 1]."""
    a = np.sort(np.asarray(a, dtype=np.float64))
    b = np.sort(np.asarray(b, dtype=np.float64))
    if a.size == 0 or b.size == 0:
        return float("nan")
    grid = np.concatenate([a, b])
    cdf_a = np.searchsorted(a, grid, side="right") / a.size
    cdf_b = np.searchsorted(b, grid, side="right") / b.size
    return float(np.max(np.abs(cdf_a - cdf_b)))


class DriftMonitor:
    """EWMA z-score monitor with a patience counter.

    `baseline` maps feature name -> 1-D array of values from the calibration
    session.  `update()` consumes one frame's feature dict and returns a score,
    the per-feature z values, and a boolean that only becomes true after
    `patience` consecutive frames over `z_limit`.
    """

    def __init__(
        self,
        baseline: dict[str, np.ndarray],
        alpha: float = 0.05,
        z_limit: float = 3.0,
        patience: int = 15,
        floors: dict[str, float] | None = None,
    ) -> None:
        self.alpha = float(alpha)
        self.z_limit = float(z_limit)
        self.patience = int(patience)
        floors = floors or FEATURE_FLOORS
        self.base_mean = {
            k: float(np.mean(v)) for k, v in baseline.items() if len(v)
        }
        self.base_std = {
            k: max(float(np.std(v)), floors.get(k, 1e-3))
            for k, v in baseline.items()
            if len(v)
        }
        self.ewma = dict(self.base_mean)
        self.streak = 0
        self.drift = False

    def update(self, sample: dict[str, float]) -> dict:
        z: dict[str, float] = {}
        for k, base in self.base_mean.items():
            if k not in sample or not np.isfinite(sample[k]):
                continue
            self.ewma[k] = (1.0 - self.alpha) * self.ewma[k] + self.alpha * float(sample[k])
            z[k] = abs(self.ewma[k] - base) / self.base_std[k]
        score = max(z.values()) if z else 0.0
        if score > self.z_limit:
            self.streak += 1
        else:
            self.streak = 0
        if self.streak >= self.patience:
            self.drift = True
        return {"score": score, "z": z, "streak": self.streak, "drift": self.drift}

    def reset(self) -> None:
        self.ewma = dict(self.base_mean)
        self.streak = 0
        self.drift = False


def baseline_from_frames(frames: list[dict]) -> dict[str, np.ndarray]:
    """Feature dict from per-frame records produced by tools/adapt/data.py."""
    keys = ("p_open", "p_closed")
    return {
        k: np.asarray([f[k] for f in frames if k in f and np.isfinite(f[k])])
        for k in keys
    }


def _hist(values: np.ndarray, bins: int) -> np.ndarray:
    counts, _ = np.histogram(values, bins=bins, range=(0.0, 1.0))
    # Laplace smoothing: an empty bin must not make PSI infinite.
    p = counts.astype(np.float64) + 1e-3
    return p / p.sum()


def psi(base: np.ndarray, cur: np.ndarray, eps: float = 1e-6) -> float:
    """Population Stability Index between two normalised histograms."""
    return float(np.sum((cur - base) * np.log((cur + eps) / (base + eps))))


class HistogramDriftMonitor:
    """Windowed histogram + PSI drift detector.

    The mean of P(closed) is a bad drift signal because normal drowsiness
    moves it.  The *conditional* distributions P(p | open) and P(p | closed)
    should be stable for a fixed driver/domain, and they are what the
    calibration maps to a threshold.  A windowed histogram catches a shape
    change that a mean z-score misses: on the dim clip the two-sample KS was
    0.54 while the mean moved by less than one floor.

    The monitor is deliberately one-sided: it flags "needs recalibration", it
    never changes the alarm policy.
    """

    def __init__(
        self,
        baseline: dict[str, np.ndarray],
        bins: int = 16,
        window: int = 128,
        psi_limit: float = 0.20,
        patience: int = 8,
        min_window: int = 32,
    ) -> None:
        self.bins = int(bins)
        self.window = int(window)
        self.psi_limit = float(psi_limit)
        self.patience = int(patience)
        self.min_window = int(min_window)
        self.base_hist = {
            k: _hist(v, self.bins)
            for k, v in baseline.items()
            if len(v) >= self.min_window
        }
        self.buf = {k: deque(maxlen=self.window) for k in self.base_hist}
        self.streak = 0
        self.drift = False

    def update(self, sample: dict[str, float]) -> dict:
        scores: dict[str, float] = {}
        for k in self.base_hist:
            value = sample.get(k)
            if value is not None and np.isfinite(value):
                self.buf[k].append(float(value))
            if len(self.buf[k]) >= self.min_window:
                cur = _hist(np.asarray(self.buf[k]), self.bins)
                scores[k] = psi(self.base_hist[k], cur)
        score = max(scores.values()) if scores else 0.0
        if score > self.psi_limit:
            self.streak += 1
        else:
            self.streak = 0
            self.drift = False
        if self.streak >= self.patience:
            self.drift = True
        return {
            "score": score,
            "psi": scores,
            "streak": self.streak,
            "drift": self.drift,
        }

    def reset(self) -> None:
        for buf in self.buf.values():
            buf.clear()
        self.streak = 0
        self.drift = False


