"""Manifest loading + ONNX inference shared by the adaptive lab."""

from __future__ import annotations

import csv
import math
from pathlib import Path

import cv2
import numpy as np

ROOT = Path(__file__).resolve().parents[2]
DATA = ROOT / "data"


def load_manifest(path: Path, split: str | None = None) -> list[dict]:
    with Path(path).open(newline="", encoding="utf-8") as handle:
        rows = list(csv.DictReader(handle))
    if split is not None:
        rows = [r for r in rows if r.get("split") == split]
    return rows


def predict_rows(
    rows: list[dict], sess, data_root: Path = DATA, size: int = 32
) -> list[dict]:
    """Run the int8-ready ONNX graph on every manifest row.

    One row is one eye crop.  The returned dict keeps everything the lab needs
    to group frames and to compute drift features.
    """
    name = sess.get_inputs()[0].name
    out: list[dict] = []
    for i, row in enumerate(rows):
        patch_path = data_root / row["patch_path"]
        patch = cv2.imread(str(patch_path), cv2.IMREAD_GRAYSCALE)
        if patch is None:
            continue
        if patch.shape != (size, size):
            patch = cv2.resize(patch, (size, size), interpolation=cv2.INTER_AREA)
        x = patch.astype(np.float32)[None, None]
        logit = float(sess.run(None, {name: x})[0].reshape(-1)[0])
        p = 1.0 / (1.0 + math.exp(-max(min(logit, 60.0), -60.0)))
        label = int(row.get("label", -1))
        out.append(
            {
                "sample_id": row.get("sample_id", str(i)),
                "subject": row.get("subject", "unknown"),
                "frame_idx": int(row["frame_idx"]) if "frame_idx" in row else i,
                "t": float(row["t_sec"]) if "t_sec" in row else float(i),
                "eye": row.get("eye", "eye0"),
                "p": p,
                "label": label,
                "iod": float(row["iod_px"]) if "iod_px" in row else float("nan"),
                "sharpness": float(row["sharpness"])
                if "sharpness" in row
                else float("nan"),
                "luma": float(row["luma_mean"]) if "luma_mean" in row else float("nan"),
            }
        )
    return out


def frames_from_rows(records: list[dict]) -> list[dict]:
    """Group per-eye rows into per-frame records, ordered by time."""
    groups: dict[object, dict] = {}
    for r in records:
        key = (r["subject"], r["frame_idx"])
        g = groups.setdefault(
            key,
            {
                "subject": r["subject"],
                "t": r["t"],
                "p": {},
                "label": {},
                "iod": [],
                "sharpness": [],
                "luma": [],
            },
        )
        g["p"][r["eye"]] = r["p"]
        g["label"][r["eye"]] = r["label"]
        if np.isfinite(r["iod"]):
            g["iod"].append(r["iod"])
        if np.isfinite(r["sharpness"]):
            g["sharpness"].append(r["sharpness"])
        if np.isfinite(r["luma"]):
            g["luma"].append(r["luma"])
    frames = sorted(groups.values(), key=lambda f: f["t"])
    return frames


def flat_samples(frames: list[dict]) -> tuple[np.ndarray, np.ndarray]:
    ps: list[float] = []
    ys: list[int] = []
    for f in frames:
        for eye, p in f["p"].items():
            y = f["label"].get(eye, -1)
            if y in (0, 1) and p is not None:
                ps.append(p)
                ys.append(y)
    return np.asarray(ps, dtype=np.float64), np.asarray(ys, dtype=np.int64)


def frame_features(frames: list[dict], edge: float = 0.08) -> list[dict]:
    """Per-frame features for DriftMonitor (never per-eye)."""
    out: list[dict] = []
    for f in frames:
        ps = [p for p in f["p"].values() if p is not None]
        if not ps:
            continue
        arr = np.asarray(ps, dtype=np.float64)
        out.append(
            {
                "t": f["t"],
                "p_mean": float(arr.mean()),
                "p_std": float(arr.std()),
                "hidden_frac": float(np.mean(np.abs(arr - 0.5) < edge)),
                "p_closed": float(arr[arr > 0.8].mean())
                if np.any(arr > 0.8)
                else float("nan"),
                "p_open": float(arr[arr < 0.2].mean())
                if np.any(arr < 0.2)
                else float("nan"),
                "disagree": float(arr.max() - arr.min()) if arr.size > 1 else 0.0,
                "iod": float(np.mean(f["iod"])) if f["iod"] else float("nan"),
                "sharp_log": float(np.log1p(np.mean(f["sharpness"])))
                if f["sharpness"]
                else float("nan"),
                "luma": float(np.mean(f["luma"])) if f["luma"] else float("nan"),
            }
        )
    return out


