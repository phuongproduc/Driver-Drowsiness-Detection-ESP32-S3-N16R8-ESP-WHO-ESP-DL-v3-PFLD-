"""Condition breakdown for the Raspberry Pi 5 target-domain proxy.

This manifest is session-disjoint, NOT subject-disjoint: the public archive has
no participant IDs.  The per-session spread is therefore a robustness signal,
not a 32-participant generalisation result.

    .venv-ppq\\Scripts\\python.exe -m tools.adapt.rpi_report

The session metadata comes from ``other_testing_summary.pdf`` in the Mendeley
archive.  One archive folder, ``output_video_20250127_071415``, replaces the
summary's ``output_video_20250127_071756``; the eye counts match that row, so
the alias below reuses its lux/accessory metadata.  This is documented rather
than silently merged.
"""

from __future__ import annotations

import argparse
import csv
from collections import defaultdict
from pathlib import Path

import numpy as np

from . import calibration as cal
from .data import DATA, flat_samples, frames_from_rows, load_manifest, predict_rows
from .run_lab import make_session

ALIASES = {
    "rpi_20250127_071415": "rpi_20250127_071756",
}
FIELDS = ("lux", "angle", "accessory", "gender")


def load_meta(path: Path) -> dict[str, dict]:
    with path.open(newline="", encoding="utf-8") as handle:
        return {row["session"]: row for row in csv.DictReader(handle)}


def fmt(m: dict, auc: float) -> str:
    return (
        f"n={int(m['n']):5d} closed={m['closed_recall'] * 100:6.2f}%"
        f" open={m['open_recall'] * 100:6.2f}%"
        f" bal={m['balanced_acc'] * 100:6.2f}%"
        f" FPR={m['fpr'] * 100:5.2f}% AUC={auc:.4f}"
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="RPi5 target-proxy condition report")
    parser.add_argument(
        "--onnx", default=str(DATA / "models" / "v4" / "ocec_int8ready.onnx")
    )
    parser.add_argument("--name", default="rpi_drowsy")
    parser.add_argument(
        "--meta", default=str(DATA / "manifests" / "rpi_drowsy_sessions.csv")
    )
    parser.add_argument(
        "--out", default=str(DATA / "models" / "cv" / "rpi_drowsy_report.csv")
    )
    parser.add_argument("--threshold", type=float, default=0.5)
    args = parser.parse_args(argv)

    sess = make_session(Path(args.onnx))
    rows = load_manifest(DATA / "manifests" / f"{args.name}.csv", split="test")
    frames = frames_from_rows(predict_rows(rows, sess))
    meta = load_meta(Path(args.meta)) if Path(args.meta).exists() else {}

    groups: dict[str, dict[str, list[dict]]] = {f: defaultdict(list) for f in FIELDS}
    by_session: dict[str, list[dict]] = defaultdict(list)
    all_frames: list[dict] = []
    for frame in frames:
        sid = frame["subject"]
        all_frames.append(frame)
        by_session[sid].append(frame)
        row = meta.get(sid) or meta.get(ALIASES.get(sid, ""))
        if not row:
            continue
        for field in FIELDS:
            groups[field][row[field]].append(frame)

    per_session: list[dict] = []
    for sid, session_frames in sorted(by_session.items()):
        row = meta.get(sid) or meta.get(ALIASES.get(sid, ""))
        if not row:
            continue
        p, y = flat_samples(session_frames)
        if p.size == 0:
            continue
        m = cal.binary_metrics(p, y, args.threshold)
        per_session.append(
            {
                "session": sid,
                "lux": row["lux"],
                "angle": row["angle"],
                "accessory": row["accessory"],
                "gender": row["gender"],
                "n": int(p.size),
                "closed": int((y == 1).sum()),
                "balanced_acc": m["balanced_acc"],
                "closed_recall": m["closed_recall"],
                "open_recall": m["open_recall"],
                "fpr": m["fpr"],
                "auc": cal.auc(y, p) if len(np.unique(y)) > 1 else float("nan"),
            }
        )

    print(f"model={args.onnx}")
    print(
        "NOTE: 47 sessions, but no participant IDs. This is session-disjoint "
        "target-domain evidence, not 32-subject generalisation."
    )
    p, y = flat_samples(all_frames)
    m = cal.binary_metrics(p, y, args.threshold)
    print(f"\nPOOLED {fmt(m, cal.auc(y, p))}")

    print("\nby condition (threshold 0.50):")
    for field in FIELDS:
        print(f"\n  {field}:")
        for value, fs in sorted(groups[field].items()):
            gp, gy = flat_samples(fs)
            if gp.size == 0:
                continue
            gm = cal.binary_metrics(gp, gy, args.threshold)
            print(f"    {value:8s} {fmt(gm, cal.auc(gy, gp))}")

    if per_session:
        per_session.sort(key=lambda r: r["balanced_acc"])
        b = np.asarray([r["balanced_acc"] for r in per_session])
        print(
            f"\nper-session bal  n={len(per_session)}"
            f"  mean={b.mean() * 100:.2f}%  std={b.std(ddof=1) * 100:.2f}%"
            f"  min={b.min() * 100:.2f}%  max={b.max() * 100:.2f}%"
        )
        print("\n  worst 8 sessions:")
        for r in per_session[:8]:
            print(
                f"    {r['session']} lux={r['lux']:>3s} {r['angle']:<6s}"
                f" {r['accessory']:<8s} bal={r['balanced_acc'] * 100:6.2f}%"
                f" closed={r['closed_recall'] * 100:6.2f}%"
                f" open={r['open_recall'] * 100:6.2f}%"
                f" AUC={r['auc']:.4f}"
            )

        out = Path(args.out)
        out.parent.mkdir(parents=True, exist_ok=True)
        with out.open("w", newline="", encoding="utf-8") as handle:
            writer = csv.DictWriter(handle, fieldnames=list(per_session[0]))
            writer.writeheader()
            writer.writerows(per_session)
        print(f"\nper-session CSV: {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
