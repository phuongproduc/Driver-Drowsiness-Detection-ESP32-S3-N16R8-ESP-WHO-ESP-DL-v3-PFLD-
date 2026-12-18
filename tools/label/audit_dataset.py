"""Audit a labelled dataset before it is used for training.

Two jobs:

1. Numbers — class balance, reject reasons, IOD/sharpness/luma distributions.
   These become the "dataset" table of the report.
2. Eyes — an HTML contact sheet so a human can actually check the labels.
   Pseudo-labels from a teacher are only as good as their measured error rate;
   this file is how that error rate gets measured.

Usage
-----
    python -m tools.label.audit_dataset --manifests data/manifests
    python -m tools.label.audit_dataset --manifests data/manifests --verify 500
"""

from __future__ import annotations

import argparse
import base64
import csv
import html
import random
import statistics
import sys
from pathlib import Path

import cv2

from . import config as cfg

LABEL_NAMES = {1: "closed", 0: "open", -1: "uncertain"}


def load_manifests(paths: list[Path]) -> list[dict]:
    rows: list[dict] = []
    for path in paths:
        path = Path(path)
        # A directory means "every manifest in it"; a file means just that one,
        # so a single session can be audited without copying it elsewhere.
        files = sorted(path.glob("*.csv")) if path.is_dir() else [path]
        for manifest in files:
            with manifest.open(newline="", encoding="utf-8") as handle:
                for row in csv.DictReader(handle):
                    row["_manifest"] = manifest.stem
                    rows.append(row)
    return rows


def summarise(rows: list[dict]) -> None:
    print(f"samples: {len(rows)}")
    if not rows:
        return

    counts: dict[str, int] = {}
    for row in rows:
        counts[row["label"]] = counts.get(row["label"], 0) + 1
    for key in sorted(counts):
        name = LABEL_NAMES.get(int(key), key)
        print(f"  label {name:9s} {counts[key]:7d}  ({counts[key] / len(rows):5.1%})")

    # Manifests come from two different producers (live capture and the MRL
    # importer) and therefore do not share a schema. Only report what exists.
    by_eye: dict[str, int] = {}
    for row in rows:
        eye = row.get("eye") or "n/a"
        by_eye[eye] = by_eye.get(eye, 0) + 1
    print("  per eye: " + ", ".join(f"{k}={v}" for k, v in sorted(by_eye.items())))

    for field in ("iod_px", "sharpness", "luma_mean", "ear"):
        values = sorted(float(r[field]) for r in rows if r.get(field) not in (None, ""))
        if not values:
            continue
        p50 = statistics.median(values)
        p05 = values[int(0.05 * (len(values) - 1))]
        p95 = values[int(0.95 * (len(values) - 1))]
        print(f"  {field:12s} p05={p05:8.2f}  p50={p50:8.2f}  p95={p95:8.2f}")

    for field in ("split", "glasses", "lighting"):
        if not any(r.get(field) for r in rows):
            continue
        tally: dict[str, int] = {}
        for row in rows:
            key = row.get(field) or "unknown"
            tally[key] = tally.get(key, 0) + 1
        print(f"  {field:12s} " + ", ".join(f"{k}={v}" for k, v in sorted(tally.items())))

    sessions: dict[str, int] = {}
    for row in rows:
        sessions[row["_manifest"]] = sessions.get(row["_manifest"], 0) + 1
    print("  sessions: " + ", ".join(f"{k}={v}" for k, v in sorted(sessions.items())))

    uncertain = sum(1 for r in rows if int(r["label"]) == -1)
    if uncertain:
        print(f"  NOTE: {uncertain} uncertain samples present — drop them before training.")

    subjects = {r.get("subject") for r in rows if r.get("subject")}
    if subjects:
        print(f"  subjects: {len(subjects)}")
        if len(subjects) == 1:
            print("  WARNING: only one subject — any accuracy number is a "
                  "subject-specific number, not a generalisation result.")


def write_html(rows: list[dict], data_root: Path, out_path: Path, limit: int) -> None:
    sample = rows if limit <= 0 or limit >= len(rows) else random.sample(rows, limit)

    cards = []
    for row in sample:
        path = data_root / row["patch_path"]
        patch = cv2.imread(str(path), cv2.IMREAD_GRAYSCALE)
        if patch is None:
            continue
        big = cv2.resize(patch, None, fx=4, fy=4, interpolation=cv2.INTER_NEAREST)
        big = cv2.cvtColor(big, cv2.COLOR_GRAY2BGR)
        label = int(row["label"])
        colour = {1: (60, 60, 230), 0: (60, 180, 60), -1: (40, 190, 230)}[label]
        big = cv2.copyMakeBorder(big, 2, 2, 2, 2, cv2.BORDER_CONSTANT, value=colour)
        ok, buf = cv2.imencode(".png", big)
        if not ok:
            continue
        b64 = base64.b64encode(buf.tobytes()).decode("ascii")
        caption = (
            f"{html.escape(row['sample_id'])}<br>"
            f"<b>{LABEL_NAMES.get(label, label)}</b>"
            + (f" ear={row['ear']}" if row.get("ear") else "")
            + (f" sh={row['sharpness']}" if row.get("sharpness") else "")
            + (f"<br>{html.escape(row['subject'])}" if row.get("subject") else "")
        )
        cards.append(
            f'<figure><img src="data:image/png;base64,{b64}" alt=""><figcaption>{caption}</figcaption></figure>'
        )

    legend = (
        '<p class="legend">'
        '<span style="border-color:#e63c3c">closed</span> '
        '<span style="border-color:#3cb43c">open</span> '
        '<span style="border-color:#e6be28">uncertain</span>'
        "</p>"
    )
    doc = f"""<!doctype html>
<html lang="vi"><head><meta charset="utf-8"><title>OCEC dataset audit</title>
<style>
body{{font:13px/1.4 system-ui,sans-serif;background:#141414;color:#ddd;margin:16px}}
h1{{font-size:18px;font-weight:600}}
.legend span{{border:3px solid;padding:2px 8px;margin-right:10px;border-radius:4px}}
.grid{{display:flex;flex-wrap:wrap;gap:10px}}
figure{{margin:0;background:#1e1e1e;padding:6px;border-radius:6px;width:150px}}
img{{image-rendering:pixelated;display:block;margin:0 auto}}
figcaption{{font-size:10px;color:#aaa;margin-top:4px;text-align:center;word-break:break-all}}
</style></head><body>
<h1>OCEC dataset audit — {len(cards)} patches</h1>
{legend}
<div class="grid">
{''.join(cards)}
</div>
</body></html>
"""
    out_path.write_text(doc, encoding="utf-8")
    print(f"html: {out_path}  ({len(cards)} patches)")


def write_verify(rows: list[dict], out_path: Path, count: int) -> None:
    pool = [r for r in rows if int(r["label"]) != -1]
    if count <= 0 or count >= len(pool):
        sample = pool
    else:
        sample = random.sample(pool, count)
    random.shuffle(sample)
    with out_path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.writer(handle)
        writer.writerow(["sample_id", "patch_path", "label_auto", "label_human", "note"])
        for row in sample:
            writer.writerow([row["sample_id"], row["patch_path"], row["label"], "", ""])
    print(f"verify: {out_path}  ({len(sample)} rows) — fill label_human with 0/1, then rerun stats")


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Audit an OCEC dataset")
    parser.add_argument("--manifests", nargs="+", default=[str(cfg.DATA / "manifests")],
                        help="manifest file(s) or a directory of them")
    parser.add_argument("--data-root", default=str(cfg.DATA),
                        help="root that `patch_path` is relative to (data/)")
    parser.add_argument("--html", default=str(cfg.DATA / "audit.html"))
    parser.add_argument("--html-limit", type=int, default=400)
    parser.add_argument("--verify", type=int, default=0, help="write N rows for manual checking")
    parser.add_argument("--verify-out", default=str(cfg.DATA / "verify.csv"))
    parser.add_argument("--seed", type=int, default=0)
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    random.seed(args.seed)

    manifest_dir = args.manifests
    rows = load_manifests([Path(p) for p in manifest_dir])
    if not rows:
        print(f"no manifests found in {manifest_dir}")
        return 1

    summarise(rows)
    write_html(rows, Path(args.data_root), Path(args.html), args.html_limit)
    if args.verify:
        write_verify(rows, Path(args.verify_out), args.verify)
    return 0


if __name__ == "__main__":
    sys.exit(main())
