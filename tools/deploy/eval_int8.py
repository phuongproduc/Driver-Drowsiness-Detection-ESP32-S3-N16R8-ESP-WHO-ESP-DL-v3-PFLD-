"""Measure what int8 quantisation costs, before the firmware exists.

Runs in `.venv-ppq`. The point is to separate two very different failures:

  * the model is wrong  -> accuracy was already bad in fp32
  * int8 broke it       -> fp32 is fine, quantised output is not

Without this split, an on-device regression is unattributable.

    .venv-ppq\\Scripts\\python.exe -m tools.deploy.eval_int8 \
        --onnx data/models/v4/ocec_int8ready.onnx \
        --espdl data/models/v4/ocec.espdl --limit 1000
"""

from __future__ import annotations

import argparse
import csv
import sys
from pathlib import Path

try:
    import onnxsim

    onnxsim.simplify = lambda model, *a, **k: (model, True)
    sys.modules["onnxsim"].simplify = onnxsim.simplify
except ImportError:
    pass

import cv2
import numpy as np

ROOT = Path(__file__).resolve().parents[2]


def roc_auc(y: np.ndarray, p: np.ndarray) -> float:
    order = np.argsort(p)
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


def metrics(y: np.ndarray, p: np.ndarray) -> dict:
    pred = (p >= 0.5).astype(int)
    rec_c = float(((pred == 1) & (y == 1)).sum() / max((y == 1).sum(), 1))
    rec_o = float(((pred == 0) & (y == 0)).sum() / max((y == 0).sum(), 1))
    return {
        "n": len(y),
        "acc": float((pred == y).mean()),
        "bal": (rec_c + rec_o) / 2.0,
        "recall_closed": rec_c,
        "recall_open": rec_o,
        "auc": roc_auc(y, p),
    }


def load_test_patches(manifests: list[Path], data_root: Path, size: int, limit: int):
    paths, labels = [], []
    for manifest in manifests:
        if not Path(manifest).exists():
            continue
        with Path(manifest).open(newline="", encoding="utf-8") as handle:
            for row in csv.DictReader(handle):
                if row.get("split") not in (None, "", "test"):
                    continue
                if int(row.get("label", -1)) not in (0, 1):
                    continue
                paths.append(data_root / row["patch_path"])
                labels.append(int(row["label"]))
    if limit and len(paths) > limit:
        step = max(1, len(paths) // limit)
        paths, labels = paths[::step][:limit], labels[::step][:limit]
    x = np.full((len(paths), 1, size, size), 128, dtype=np.float32)
    for i, path in enumerate(paths):
        patch = cv2.imread(str(path), cv2.IMREAD_GRAYSCALE)
        if patch is None:
            continue
        if patch.shape != (size, size):
            patch = cv2.resize(patch, (size, size), interpolation=cv2.INTER_AREA)
        x[i, 0] = patch.astype(np.float32)   # 0..255, folded graph
    return x, np.array(labels, dtype=np.int8)


def sigmoid(z: np.ndarray) -> np.ndarray:
    return 1.0 / (1.0 + np.exp(-z))


def run_quantised(
    onnx_path: Path,
    espdl_path: Path,
    manifests: list[Path],
    data_root: Path,
    x: np.ndarray,
    size: int,
) -> np.ndarray:
    """Quantise with the real calibration set, then execute the int8 graph.

    Re-using `quantize_ocec.quantize` is deliberate: measuring an int8 model
    that was calibrated on different data than the shipped one would report a
    number for a model we do not build.
    """
    import torch
    from esp_ppq.executor.torch import TorchExecutor

    from tools.deploy.quantize_ocec import quantize

    graph = quantize(
        onnx_path, espdl_path, manifests, data_root, size,
        verbose=0, error_report=False,
    )
    executor = TorchExecutor(graph, device="cpu")

    out = np.zeros(len(x), dtype=np.float32)
    for i in range(len(x)):
        # Graph batch is fixed at 1, exactly as on the device.
        result = executor.forward([torch.from_numpy(x[i : i + 1])])
        out[i] = float(result[0].flatten()[0])
    return out


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Compare fp32 vs int8 OCEC accuracy")
    parser.add_argument("--onnx", default=str(ROOT / "data/models/v4/ocec_int8ready.onnx"))
    parser.add_argument("--espdl", default=str(ROOT / "data/models/v4/ocec.espdl"))
    parser.add_argument("--manifests", nargs="+",
                        default=[str(ROOT / "data/manifests/mrl.csv")])
    parser.add_argument("--data-root", default=str(ROOT / "data"))
    parser.add_argument("--size", type=int, default=32)
    parser.add_argument("--limit", type=int, default=1000)
    args = parser.parse_args(argv)

    x, y = load_test_patches([Path(m) for m in args.manifests],
                             Path(args.data_root), args.size, args.limit)
    if len(x) == 0:
        print("no test patches")
        return 1
    print(f"test patches: {len(x)}  (closed={int((y==1).sum())}, open={int((y==0).sum())})")

    import onnxruntime as ort

    sess = ort.InferenceSession(str(args.onnx), providers=["CPUExecutionProvider"])
    names = [i.name for i in sess.get_inputs()]
    # Fixed batch 1 in the exported graph (one eye per inference on device).
    logit32 = np.array([
        float(sess.run(None, {names[0]: x[i : i + 1]})[0].reshape(-1)[0])
        for i in range(len(x))
    ], dtype=np.float32)
    m32 = metrics(y, sigmoid(logit32))

    print("\nfp32 (onnxruntime):")
    for k, v in m32.items():
        print(f"  {k:14s} {v if isinstance(v, int) else f'{v:.4f}'}")

    m8 = None
    if Path(args.espdl).exists():
        try:
            logit8 = run_quantised(
                Path(args.onnx), Path(args.espdl),
                [Path(m) for m in args.manifests],
                Path(args.data_root), x, args.size,
            )
            m8 = metrics(y, sigmoid(logit8))
            print("\nint8 (esp-ppq executor):")
            for k, v in m8.items():
                print(f"  {k:14s} {v if isinstance(v, int) else f'{v:.4f}'}")
            print("\ndelta (int8 - fp32):")
            for k in ("acc", "bal", "auc"):
                print(f"  {k:14s} {m8[k] - m32[k]:+.4f}")
            dp = np.abs(sigmoid(logit8) - sigmoid(logit32))
            print(f"  max |dp|       {dp.max():.4f}   mean {dp.mean():.4f}")
        except Exception as exc:                      # noqa: BLE001
            print(f"\n[WARN] could not execute quantised graph: {type(exc).__name__}: {exc}")
    else:
        print(f"\n{args.espdl} not found — run quantize_ocec first")

    return 0


if __name__ == "__main__":
    sys.exit(main())
