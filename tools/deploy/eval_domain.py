"""Evaluate the OCEC model on a *different* domain than it was trained on.

The MRL test split answers "does the model work on more MRL subjects". It says
nothing about whether it transfers to a 640x480 visible-light clip from the
target camera. This script answers the second question, per manifest, so the
gap can be reported instead of assumed.

Beyond accuracy it prints two things that matter more than accuracy here:

  * confidence  mean |p - 0.5|, i.e. how often the crop is recognised at all.
    The firmware turns this into EYES_HIDDEN, so a model that is accurate but
    unsure on half the frames is not deployable.
  * luma bins  balanced accuracy per brightness tercile. If accuracy collapses
    in the dark bin, the model learned illumination, not eyelids, and a dim car
    cabin will break it.

    python -m tools.deploy.eval_domain \
        --onnx data/models/v4/ocec_int8ready.onnx \
        --manifests data/manifests/self_dim.csv data/manifests/self_bright.csv
"""

from __future__ import annotations

import argparse
import csv
import sys
from pathlib import Path

import cv2
import numpy as np

ROOT = Path(__file__).resolve().parents[2]


def roc_auc(y: np.ndarray, p: np.ndarray) -> float:
    order = np.argsort(p, kind="mergesort")
    ranks = np.empty(len(p), dtype=np.float64)
    ranks[order] = np.arange(1, len(p) + 1)
    sp = p[order]
    i = 0
    while i < len(sp):
        j = i
        while j + 1 < len(sp) and sp[j + 1] == sp[i]:
            j += 1
        if j > i:
            ranks[order[i : j + 1]] = (i + j + 2) / 2.0
        i = j + 1
    npos = int((y == 1).sum())
    nneg = int((y == 0).sum())
    if npos == 0 or nneg == 0:
        return float("nan")
    return float((ranks[y == 1].sum() - npos * (npos + 1) / 2.0) / (npos * nneg))


def scores(y: np.ndarray, p: np.ndarray) -> dict:
    pred = (p >= 0.5).astype(int)
    tp = int(((pred == 1) & (y == 1)).sum())
    tn = int(((pred == 0) & (y == 0)).sum())
    fp = int(((pred == 1) & (y == 0)).sum())
    fn = int(((pred == 0) & (y == 1)).sum())
    rec_c = tp / max(tp + fn, 1)
    rec_o = tn / max(tn + fp, 1)
    return {
        "n": len(y),
        "closed": int((y == 1).sum()),
        "acc": float((pred == y).mean()),
        "bal": (rec_c + rec_o) / 2.0,
        "recall_closed": rec_c,
        "recall_open": rec_o,
        "false_alarm": fp / max(fp + tn, 1),
        "auc": roc_auc(y, p),
        "conf": float(np.abs(p - 0.5).mean()),
        "unsure_frac": float((np.abs(p - 0.5) < 0.08).mean()),
    }


def load(manifests: list[Path], data_root: Path, size: int):
    x, y, luma, source, subject = [], [], [], [], []
    for manifest in manifests:
        if not Path(manifest).exists():
            print(f"[WARN] missing {manifest}")
            continue
        with Path(manifest).open(newline="", encoding="utf-8") as handle:
            for row in csv.DictReader(handle):
                if row.get("split") not in (None, "", "test"):
                    continue
                if int(row.get("label", -1)) not in (0, 1):
                    continue
                patch = cv2.imread(str(data_root / row["patch_path"]), cv2.IMREAD_GRAYSCALE)
                if patch is None:
                    continue
                if patch.shape != (size, size):
                    patch = cv2.resize(patch, (size, size), interpolation=cv2.INTER_AREA)
                x.append(patch)
                y.append(int(row["label"]))
                luma.append(float(patch.mean()))
                stem = Path(manifest).stem
                source.append(stem)
                subject.append(row.get("subject") or stem)
    if not x:
        return (
            np.zeros((0, 1, size, size), np.float32),
            np.zeros(0, np.int8),
            np.zeros(0),
            np.zeros(0, dtype=object),
            np.zeros(0, dtype=object),
        )
    return (
        np.stack(x)[:, None, :, :].astype(np.float32),
        np.asarray(y, dtype=np.int8),
        np.asarray(luma, dtype=np.float32),
        np.asarray(source, dtype=object),
        np.asarray(subject, dtype=object),
    )


def report(tag: str, y: np.ndarray, p: np.ndarray, luma: np.ndarray | None = None,
           sweep: bool = False) -> dict:
    s = scores(y, p)
    baseline = float(max((y == 1).mean(), (y == 0).mean()))
    print(f"\n{tag}: {s['n']} patches ({s['closed']} closed)")
    print(f"  accuracy      {s['acc']:.4f}   (always-open baseline {baseline:.4f})")
    print(f"  balanced acc  {s['bal']:.4f}")
    print(f"  recall closed {s['recall_closed']:.4f}   recall open {s['recall_open']:.4f}")
    print(f"  false alarms  {s['false_alarm']:.4f}")
    print(f"  AUC           {s['auc']:.4f}")
    print(f"  confidence    mean |p-0.5| = {s['conf']:.3f}, unsure (<0.08) = {s['unsure_frac'] * 100:.1f} %")
    if luma is not None and len(luma) > 30:
        edges = np.percentile(luma, [33, 67])
        print("  by patch luma tercile:")
        bins = (
            ("dark  ", -np.inf, edges[0], luma <= edges[0]),
            ("mid   ", edges[0], edges[1], (luma > edges[0]) & (luma <= edges[1])),
            ("bright", edges[1], np.inf, luma > edges[1]),
        )
        for name, lo, hi, mask in bins:
            if mask.sum() < 10 or len(set(y[mask].tolist())) < 2:
                print(f"    {name} n={int(mask.sum()):5d}  (single class, skipped)")
                continue
            b = scores(y[mask], p[mask])
            print(
                f"    {name} luma {lo:.0f}-{hi:.0f}  n={int(mask.sum()):5d}  bal={b['bal']:.3f}  "
                f"rec_closed={b['recall_closed']:.3f}  conf={b['conf']:.3f}"
            )
        corr = float(np.corrcoef(luma, p)[0, 1]) if len(luma) > 2 else float("nan")
        print(f"  corr(patch luma, p_closed) = {corr:+.3f}  (a large |r| means illumination shortcut)")

    if sweep:
        print("  threshold sweep (balanced accuracy | recall closed):")
        best_t, best_b = 0.5, -1.0
        for t in (0.10, 0.15, 0.20, 0.25, 0.30, 0.40, 0.50, 0.60, 0.70):
            pred = (p >= t).astype(int)
            rc = float(((pred == 1) & (y == 1)).sum() / max((y == 1).sum(), 1))
            ro = float(((pred == 0) & (y == 0)).sum() / max((y == 0).sum(), 1))
            bal = (rc + ro) / 2.0
            if bal > best_b:
                best_t, best_b = t, bal
            print(f"    p>={t:.2f}  bal={bal:.4f}  rec_closed={rc:.4f}  rec_open={ro:.4f}")
        print(f"    best threshold {best_t:.2f} -> bal {best_b:.4f}")
    return s


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Evaluate OCEC on another domain")
    parser.add_argument("--onnx", default=str(ROOT / "data/models/v4/ocec_int8ready.onnx"))
    parser.add_argument("--manifests", nargs="+", required=True)
    parser.add_argument("--data-root", default=str(ROOT / "data"))
    parser.add_argument("--size", type=int, default=32)
    parser.add_argument("--sweep", action="store_true", help="print per-manifest threshold sweep")
    args = parser.parse_args(argv)

    import onnxruntime as ort

    x, y, luma, source, subject = load(
        [Path(m) for m in args.manifests], Path(args.data_root), args.size
    )
    if len(x) == 0:
        print("no labelled patches")
        return 1

    sess = ort.InferenceSession(str(args.onnx), providers=["CPUExecutionProvider"])
    name = sess.get_inputs()[0].name
    logits = np.array(
        [float(sess.run(None, {name: x[i : i + 1]})[0].reshape(-1)[0]) for i in range(len(x))],
        dtype=np.float32,
    )
    p = 1.0 / (1.0 + np.exp(-logits))

    print(f"model: {args.onnx}")
    for src in sorted(set(source.tolist())):
        mask = source == src
        report(f"[{src}]", y[mask], p[mask], luma[mask], sweep=args.sweep)
    report("[all]", y, p, luma, sweep=args.sweep)

    subjects = sorted(set(subject.tolist()))
    if len(subjects) == 1:
        # Split-half consistency: a subject-disjoint test would look like this,
        # but it is not one - both halves are the same person. Reported as a
        # sanity check on stability, never as a generalisation number.
        rng = np.random.default_rng(0)
        idx = rng.permutation(len(y))
        for k in range(2):
            part = idx[k::2]
            report(f"[half {k + 1}/2, same subject]", y[part], p[part])
        print(
            "\nNOTE: every manifest above is the same person. These numbers are "
            "a calibration/cross-domain check, not a generalisation result."
        )
    else:
        print(
            f"\nNOTE: this evaluation mixes {len(subjects)} subjects. The pooled "
            "number is not a per-subject result; use "
            "`python -m tools.adapt.mrl_report --name <manifest>` for the "
            "subject rows."
        )
    return 0


if __name__ == "__main__":
    sys.exit(main())
