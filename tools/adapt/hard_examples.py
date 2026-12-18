"""Hard-example selection for the data flywheel.

A safety detector fails on a small, weird tail: glare, a lid crease, a head
tilt, a pair of glasses at the wrong angle.  Uploading every frame is
expensive and privacy-hostile; uploading the *uncertain* and *confidently
wrong* frames is the point of active learning.

This module quantifies the capture rate of a selection strategy on recorded
data: of all the frames the model got confidently wrong, what fraction would
the strategy have sent for a human label at a given budget?
"""

from __future__ import annotations

import numpy as np


def entropy(p: float) -> float:
    p = min(max(p, 1e-6), 1.0 - 1e-6)
    return -(p * np.log2(p) + (1.0 - p) * np.log2(1.0 - p))


def frame_records(frames: list[dict], edge: float = 0.08) -> list[dict]:
    """One record per frame (not per eye), with the label and error class."""
    records: list[dict] = []
    for f in frames:
        ps = [p for p in f["p"].values() if p is not None]
        labels = [l for l in f["label"].values() if l in (0, 1)]
        if not ps or not labels:
            continue
        p = float(np.mean(ps))
        y = int(np.mean(labels) > 0.5)
        records.append(
            {
                "t": float(f.get("t", 0.0)),
                "p": p,
                "label": y,
                "margin": 1.0 - abs(p - 0.5) * 2.0,
                "entropy": entropy(p),
                "disagree": abs(max(ps) - min(ps)) if len(ps) > 1 else 0.0,
                "confident_wrong": (y == 1 and p < 0.5 - edge)
                or (y == 0 and p > 0.5 + edge),
                "uncertain": abs(p - 0.5) < edge,
            }
        )
    return records


def select(records: list[dict], k: int, strategy: str = "margin", seed: int = 0) -> list[int]:
    """Return indices of the k records to label, highest priority first."""
    if k >= len(records):
        return list(range(len(records)))
    if strategy == "random":
        rng = np.random.default_rng(seed)
        return list(rng.choice(len(records), size=k, replace=False))
    key = {
        "margin": lambda r: r["margin"],
        "entropy": lambda r: r["entropy"],
        "disagree": lambda r: r["disagree"],
    }[strategy]
    order = sorted(range(len(records)), key=lambda i: key(records[i]), reverse=True)
    return order[:k]


def capture(records: list[dict], k: int, strategy: str = "margin", seed: int = 0) -> dict:
    """What fraction of the interesting frames lands in a k-frame budget."""
    total_cw = sum(1 for r in records if r["confident_wrong"])
    total_unc = sum(1 for r in records if r["uncertain"])
    chosen = set(select(records, k, strategy, seed))
    cw = sum(1 for i in chosen if records[i]["confident_wrong"])
    unc = sum(1 for i in chosen if records[i]["uncertain"])
    return {
        "budget": k,
        "budget_frac": k / max(len(records), 1),
        "confident_wrong_total": total_cw,
        "confident_wrong_captured": cw,
        "confident_wrong_rate": cw / total_cw if total_cw else float("nan"),
        "uncertain_total": total_unc,
        "uncertain_captured": unc,
        "uncertain_rate": unc / total_unc if total_unc else float("nan"),
    }
