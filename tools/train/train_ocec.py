"""Train the OCEC eye-state model (1x32x32 grayscale -> P(closed)).

Why one logit and not two classes
---------------------------------
The firmware needs more than a decision, it needs a *confidence*. With
softmax over two logits we get p(open) and p(closed) that always sum to 1, so
"the model is unsure" and "the model is 50/50 between two real classes" look
identical. With a single logit we get p = P(closed), and `|p - 0.5|` is a free
observability signal: near 0 means the crop is not an eye we can read (glasses
glare, motion blur, eye too small). That directly feeds the EYES_HIDDEN state
the design requires.

Usage
-----
    python -m tools.train.train_ocec --manifests data/manifests/mrl.csv
    python -m tools.train.train_ocec --manifests data/manifests/mrl.csv \
        --epochs 12 --export data/models/ocec.onnx

Outputs
-------
    data/models/ocec.pt      torch checkpoint (best val)
    data/models/ocec.onnx    opset-12 graph, input NCHW float [0,1]
    data/models/ocec.json    metrics + class/domain breakdown
"""

from __future__ import annotations

import argparse
import csv
import json
import sys
import time
from pathlib import Path

import cv2
import numpy as np
import torch
import torch.nn as nn

ROOT = Path(__file__).resolve().parents[2]


# --------------------------------------------------------------------------- #
# model
# --------------------------------------------------------------------------- #
class TinyOCEC(nn.Module):
    """~53k params, ~1.1 MMAC at 32x32. Designed to fit ESP-DL int8 easily."""

    def __init__(
        self, width: float = 1.0, p_drop: float = 0.1, size: int = 32
    ) -> None:
        super().__init__()
        if size % 8:
            raise ValueError(f"size must be divisible by 8, got {size}")
        c1 = max(1, int(round(16 * width)))
        c2 = max(1, int(round(32 * width)))
        c3 = max(1, int(round(48 * width)))
        h = max(1, int(round(32 * width)))
        hw = size // 8
        self.features = nn.Sequential(
            nn.Conv2d(1, c1, 3, padding=1, bias=False),
            nn.BatchNorm2d(c1),
            nn.ReLU(inplace=True),
            nn.MaxPool2d(2),                      # 16x16
            nn.Conv2d(c1, c2, 3, padding=1, bias=False),
            nn.BatchNorm2d(c2),
            nn.ReLU(inplace=True),
            nn.MaxPool2d(2),                      # 8x8
            nn.Conv2d(c2, c3, 3, padding=1, bias=False),
            nn.BatchNorm2d(c3),
            nn.ReLU(inplace=True),
            nn.MaxPool2d(2),                      # 4x4
        )
        self.head = nn.Sequential(
            nn.Flatten(),
            nn.Linear(c3 * hw * hw, h),
            nn.ReLU(inplace=True),
            nn.Dropout(p_drop),
            nn.Linear(h, 1),
        )

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        return self.head(self.features(x)).squeeze(1)


# --------------------------------------------------------------------------- #
# data
# --------------------------------------------------------------------------- #
def load_rows(manifest: Path, limit: int = 0) -> list[dict]:
    with manifest.open(newline="", encoding="utf-8") as handle:
        rows = [r for r in csv.DictReader(handle) if int(r["label"]) in (0, 1)]
    if limit:
        rows = rows[:limit]
    return rows


def load_patches(rows: list[dict], data_root: Path, size: int, tag: str) -> np.ndarray:
    out = np.zeros((len(rows), size, size), dtype=np.uint8)
    missing = 0
    t0 = time.perf_counter()
    for i, row in enumerate(rows):
        patch = cv2.imread(str(data_root / row["patch_path"]), cv2.IMREAD_GRAYSCALE)
        if patch is None:
            missing += 1
            continue
        if patch.shape != (size, size):
            patch = cv2.resize(patch, (size, size), interpolation=cv2.INTER_AREA)
        out[i] = patch
        if i and i % 20000 == 0:
            print(f"  {tag}: {i}/{len(rows)} ({time.perf_counter() - t0:.0f}s)")
    print(f"  {tag}: {len(rows)} patches in {time.perf_counter() - t0:.0f}s"
          + (f", {missing} MISSING" if missing else ""))
    return out


JITTER = {"trans": 0.12, "scale": 0.08, "rot_deg": 6.0}


def augment(batch: torch.Tensor, gen: torch.Generator) -> torch.Tensor:
    """Photometric *and geometric* jitter, in the pixel domain [0,1].

    Geometry used to be left alone on the theory that the crop follows the
    landmarks perfectly. Measured on the ESP32 that theory is false: two dumps
    taken seconds apart put the same eye 4 px higher in the 32x32 window, and
    shifting a patch's content 4 px up turned 37.5 % of the open eyes into
    "closed" (tools/deploy/jitter_sweep.py). A classifier that decides from the
    lid line's absolute row is a knife-edge: it needs the box good to ~2 px,
    which a 5-point detector at 2 Hz cannot promise.

    Jittering translation/scale/rotation makes the network use what actually
    distinguishes the states - sclera and iris visible vs a lid edge and
    lashes - instead of where that edge happens to land in the window.

    Magnitudes are pixel/degree units on the [0,1] image: +-12 % translation
    (+-3.8 px of 32), +-8 % scale, +-6 deg, applied to ~80 % of samples so the
    canonical crop stays sharp.
    """
    b = batch.shape[0]
    gain = torch.empty(b, 1, 1, 1).uniform_(0.85, 1.15, generator=gen)
    bias = torch.empty(b, 1, 1, 1).uniform_(-0.06, 0.06, generator=gen)   # +-15 levels
    out = batch * gain + bias
    noise = torch.randn(batch.shape, generator=gen) * 0.012               # ~3 levels
    out = (out + noise).clamp(0.0, 1.0)

    keep = torch.rand(b, generator=gen) < 0.20
    t = JITTER["trans"]
    s = JITTER["scale"]
    r = JITTER["rot_deg"] * (3.14159265 / 180.0)
    tx = torch.empty(b).uniform_(-t, t, generator=gen)
    ty = torch.empty(b).uniform_(-t, t, generator=gen)
    sc = torch.empty(b).uniform_(1.0 - s, 1.0 + s, generator=gen)
    rot = torch.empty(b).uniform_(-r, r, generator=gen)
    tx = torch.where(keep, torch.zeros_like(tx), tx)
    ty = torch.where(keep, torch.zeros_like(ty), ty)
    sc = torch.where(keep, torch.ones_like(sc), sc)
    rot = torch.where(keep, torch.zeros_like(rot), rot)

    cos = torch.cos(rot) / sc
    sin = torch.sin(rot) / sc
    theta = torch.zeros(b, 2, 3)
    theta[:, 0, 0], theta[:, 0, 1], theta[:, 0, 2] = cos, -sin, tx
    theta[:, 1, 0], theta[:, 1, 1], theta[:, 1, 2] = sin, cos, ty
    grid = torch.nn.functional.affine_grid(theta, out.shape, align_corners=False)
    return torch.nn.functional.grid_sample(out, grid, align_corners=False,
                                           padding_mode="border")


# --------------------------------------------------------------------------- #
# metrics
# --------------------------------------------------------------------------- #
def roc_auc(y: np.ndarray, p: np.ndarray) -> float:
    """Rank-based AUC; avoids a sklearn dependency for one function."""
    order = np.argsort(p)
    ranks = np.empty(len(p), dtype=np.float64)
    ranks[order] = np.arange(1, len(p) + 1)
    # average ties so the metric is exact, not approximate
    sorted_p = p[order]
    i = 0
    while i < len(sorted_p):
        j = i
        while j + 1 < len(sorted_p) and sorted_p[j + 1] == sorted_p[i]:
            j += 1
        if j > i:
            ranks[order[i : j + 1]] = (i + j + 2) / 2.0
        i = j + 1
    n_pos = int((y == 1).sum())
    n_neg = int((y == 0).sum())
    if n_pos == 0 or n_neg == 0:
        return float("nan")
    sum_pos = ranks[y == 1].sum()
    return float((sum_pos - n_pos * (n_pos + 1) / 2.0) / (n_pos * n_neg))


def expected_calibration_error(y: np.ndarray, p: np.ndarray, bins: int = 10) -> float:
    edges = np.linspace(0.0, 1.0, bins + 1)
    total = 0.0
    for lo, hi in zip(edges[:-1], edges[1:]):
        mask = (p > lo) & (p <= hi)
        if not mask.any():
            continue
        total += mask.sum() * abs(y[mask].mean() - p[mask].mean())
    return float(total / len(p))


def evaluate(y: np.ndarray, p: np.ndarray) -> dict:
    pred = (p >= 0.5).astype(int)
    tp = int(((pred == 1) & (y == 1)).sum())
    tn = int(((pred == 0) & (y == 0)).sum())
    fp = int(((pred == 1) & (y == 0)).sum())
    fn = int(((pred == 0) & (y == 1)).sum())
    recall_c = tp / max(tp + fn, 1)
    recall_o = tn / max(tn + fp, 1)
    return {
        "n": int(len(y)),
        "accuracy": float((pred == y).mean()),
        "balanced_accuracy": float((recall_c + recall_o) / 2.0),
        "recall_closed": float(recall_c),
        "recall_open": float(recall_o),
        "auc": roc_auc(y, p),
        "ece": expected_calibration_error(y, p),
        # Fraction of samples the device would refuse to judge, i.e. the
        # observability path, not the drowsiness path.
        "abstain_frac": float((np.abs(p - 0.5) < 0.10).mean()),
    }


# --------------------------------------------------------------------------- #
# train
# --------------------------------------------------------------------------- #
def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Train OCEC eye-state model")
    parser.add_argument("--manifests", nargs="+",
                        default=[str(ROOT / "data" / "manifests" / "mrl.csv")])
    parser.add_argument("--data-root", default=str(ROOT / "data"))
    parser.add_argument("--size", type=int, default=32)
    parser.add_argument("--width", type=float, default=1.0,
                        help="channel-width multiplier for TinyOCEC; 1.0 is the shipped size")
    parser.add_argument("--epochs", type=int, default=12)
    parser.add_argument("--batch", type=int, default=256)
    parser.add_argument("--lr", type=float, default=2e-3)
    parser.add_argument("--label-smooth", type=float, default=0.02,
                        help="prevents logit saturation, keeps |p-0.5| usable")
    parser.add_argument("--pos-weight", type=float, default=1.0,
                        help="BCE positive-class weight; useful when fine-tuning on an "
                             "open-eye-heavy domain (1.0 preserves the old behaviour)")
    parser.add_argument("--limit", type=int, default=0, help="smoke-test only")
    parser.add_argument("--threads", type=int, default=0, help="0 = torch default")
    parser.add_argument("--out-dir", default=str(ROOT / "data" / "models"))
    parser.add_argument("--export", default=None, help="ONNX path (default out/ocec.onnx)")
    parser.add_argument("--init", default=None,
                        help="warm-start from this checkpoint (fine-tune an existing model)")
    parser.add_argument("--repeat", nargs="+", type=int, default=None,
                        help="per-manifest oversampling of its *train* rows, e.g. --repeat 1 4 "
                             "(one value per --manifests entry; 0 = do not train on it)")
    parser.add_argument("--seed", type=int, default=0)
    parser.add_argument("--dump-test-preds", action="store_true",
                        help="also save per-patch test predictions (subject-grouped CV)")
    parser.add_argument("--jit-trans", type=float, default=0.12,
                        help="max translation jitter, fraction of the 32 px crop")
    parser.add_argument("--jit-scale", type=float, default=0.08)
    parser.add_argument("--jit-rot", type=float, default=6.0, help="degrees")
    args = parser.parse_args(argv)
    JITTER.update(trans=args.jit_trans, scale=args.jit_scale, rot_deg=args.jit_rot)

    torch.manual_seed(args.seed)
    np.random.seed(args.seed)
    if args.threads:
        torch.set_num_threads(args.threads)

    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    data_root = Path(args.data_root)

    rows: list[dict] = []
    row_src: list[int] = []
    for i, manifest in enumerate(args.manifests):
        part = load_rows(Path(manifest), args.limit)
        print(f"{Path(manifest).name}: {len(part)} rows")
        rows.extend(part)
        row_src.extend([i] * len(part))
    if not rows:
        print("no labelled rows found")
        return 1
    row_src_np = np.asarray(row_src, dtype=np.int32)

    split_of = np.array([r.get("split") or "train" for r in rows])
    y_all = np.array([int(r["label"]) for r in rows], dtype=np.float32)
    x_all = load_patches(rows, data_root, args.size, "patches")

    base_train_idx = np.where(split_of == "train")[0]
    val_idx = np.where(split_of == "val")[0]
    test_idx = np.where(split_of == "test")[0]

    repeats = args.repeat or [1] * len(args.manifests)
    if len(repeats) != len(args.manifests):
        print(f"ERROR: --repeat has {len(repeats)} values for {len(args.manifests)} manifests")
        return 1
    # Oversampling is a *sampling* decision, applied only to train rows. Val and
    # test keep their natural size so the metrics stay comparable.
    parts = []
    for i, r in enumerate(repeats):
        if r <= 0:
            continue
        sel = base_train_idx[row_src_np[base_train_idx] == i]
        if len(sel) == 0:
            continue
        print(f"  train source {Path(args.manifests[i]).name}: {len(sel)} rows x{r}")
        parts.extend([sel] * r)
    train_idx = np.concatenate(parts) if parts else base_train_idx

    print(f"split sizes: train={len(train_idx)} val={len(val_idx)} test={len(test_idx)}")
    if len(val_idx) == 0 or len(test_idx) == 0:
        print("ERROR: need non-empty val and test splits (subject-disjoint).")
        return 1

    # Normalisation statistics from the *training* split only. Leaking val/test
    # statistics into the input scaling is a classic silent optimism.
    mean = float(x_all[train_idx].mean() / 255.0)
    std = float(x_all[train_idx].std() / 255.0) or 0.5
    print(f"train pixel mean={mean:.4f} std={std:.4f}")

    xt = torch.from_numpy(x_all).float()
    yt = torch.from_numpy(y_all)

    def batch(idx: np.ndarray, train: bool, gen=None):
        # Augment in [0,1] pixel space, *then* normalise. Order matters: the
        # jitter magnitudes are only meaningful in grey levels.
        xb = xt[idx].unsqueeze(1) / 255.0
        if train and gen is not None:
            xb = augment(xb, gen)
        xb = (xb - mean) / std
        return xb, yt[idx]

    model = TinyOCEC(width=args.width, size=args.size)
    n_params = sum(p.numel() for p in model.parameters())
    print(f"model params: {n_params/1e3:.1f}k")
    if args.init:
        ckpt = torch.load(args.init, map_location="cpu", weights_only=False)
        model.load_state_dict(ckpt["model"])
        print(f"warm start from {args.init} (epoch {ckpt.get('epoch', '?')})")
    optim = torch.optim.AdamW(model.parameters(), lr=args.lr, weight_decay=1e-4)
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(optim, T_max=args.epochs)
    pos_weight = torch.tensor(float(args.pos_weight), dtype=torch.float32)
    bce = nn.BCEWithLogitsLoss(pos_weight=pos_weight)

    # Label smoothing is not cosmetic here. A perfectly separable batch drives
    # the logits to +-20, sigmoid saturates to exactly 0/1, and then |p-0.5| is
    # useless as an observability signal and int8 quantisation has no dynamic
    # range left to spend. Keeping targets in [0.02, 0.98] caps how confident
    # the model is allowed to become on any single patch.
    eps = args.label_smooth

    def loss_fn(logits: torch.Tensor, targets: torch.Tensor) -> torch.Tensor:
        smooth = targets * (1.0 - eps) + 0.5 * eps
        return bce(logits, smooth)

    gen = torch.Generator().manual_seed(args.seed)

    best = -1.0
    best_path = out_dir / "ocec.pt"
    history = []

    for epoch in range(1, args.epochs + 1):
        model.train()
        perm = torch.from_numpy(np.random.permutation(train_idx))
        running, seen = 0.0, 0
        t0 = time.perf_counter()
        for start in range(0, len(perm), args.batch):
            idx = perm[start : start + args.batch].numpy()
            xb, yb = batch(idx, True, gen)
            logits = model(xb)
            loss = loss_fn(logits, yb)
            optim.zero_grad(set_to_none=True)
            loss.backward()
            optim.step()
            running += float(loss.detach()) * len(idx)
            seen += len(idx)
        sched.step()

        model.eval()
        with torch.no_grad():
            xv, yv = batch(val_idx, False)
            pv = torch.sigmoid(model(xv)).numpy()
        m = evaluate(yv.numpy(), pv)
        history.append({"epoch": epoch, "train_loss": running / max(seen, 1), **m})
        print(f"epoch {epoch:2d}  loss={running/max(seen,1):.4f}  "
              f"val acc={m['accuracy']:.4f} bal={m['balanced_accuracy']:.4f} "
              f"auc={m['auc']:.4f} ece={m['ece']:.4f}  ({time.perf_counter()-t0:.0f}s)")

        if m["balanced_accuracy"] > best:
            best = m["balanced_accuracy"]
            torch.save({"model": model.state_dict(), "mean": mean, "std": std,
                        "size": args.size, "width": float(args.width),
                        "epoch": epoch}, best_path)

    ckpt = torch.load(best_path, map_location="cpu", weights_only=False)
    model.load_state_dict(ckpt["model"])
    model.eval()
    print(f"restored best epoch {ckpt['epoch']} (val bal={best:.4f})")

    with torch.no_grad():
        xts, yts = batch(test_idx, False)
        pt = torch.sigmoid(model(xts)).numpy()
    yt_np = yts.numpy()
    if args.dump_test_preds:
        np.savez_compressed(
            out_dir / "test_preds.npz",
            y=yt_np,
            p=pt,
            subject=np.array([rows[i].get("subject", "unknown") for i in test_idx]),
            patch_path=np.array([rows[i]["patch_path"] for i in test_idx]),
        )
    test = evaluate(yt_np, pt)
    print("\nTEST (subject-disjoint):")
    for key, value in test.items():
        print(f"  {key:18s} {value if isinstance(value, int) else f'{value:.4f}'}")

    # Domain/condition breakdown: a headline number hides the failure that
    # matters (e.g. glasses). This is what the report should quote instead.
    breakdown = {}
    for field in ("glasses", "lighting", "gender", "subject"):
        groups: dict[str, list[int]] = {}
        for i, row in enumerate(test_idx):
            groups.setdefault(str(rows[row].get(field) or "unknown"), []).append(i)
        breakdown[field] = {
            key: evaluate(yt_np[idx], pt[idx]) if len(idx) >= 20 else {"n": len(idx)}
            for key, idx in sorted(groups.items())
        }

    print("\nby glasses:")
    for key, m in breakdown["glasses"].items():
        if "accuracy" in m:
            print(f"  {key:8s} n={m['n']:5d} acc={m['accuracy']:.4f} "
                  f"bal={m['balanced_accuracy']:.4f} auc={m['auc']:.4f}")

    onnx_path = Path(args.export) if args.export else out_dir / "ocec.onnx"
    model_cpu = model.eval()
    dummy = torch.zeros(1, 1, args.size, args.size)
    torch.onnx.export(
        model_cpu, dummy, str(onnx_path),
        input_names=["input"], output_names=["logit"],
        opset_version=12, do_constant_folding=True, dynamo=False,
    )
    print(f"\nonnx  : {onnx_path}  ({onnx_path.stat().st_size/1024:.0f} KB)")
    print(f"torch : {best_path}")

    meta = {
        "input": {"shape": [1, 1, args.size, args.size], "range": "[0,1] normalized",
                  "mean": mean, "std": std},
        "output": "single logit = P(closed)",
        "params": n_params,
        "epochs": args.epochs,
        "seed": args.seed,
        "width": float(args.width),
        "pos_weight": float(args.pos_weight),
        "manifests": [str(m) for m in args.manifests],
        "repeat": repeats,
        "init": args.init,
        "split_sizes": {"train": int(len(train_idx)), "train_unique": int(len(base_train_idx)),
                        "val": int(len(val_idx)), "test": int(len(test_idx))},
        "test": test,
        "breakdown": breakdown,
        "history": history,
    }
    meta_path = out_dir / "ocec.json"
    meta_path.write_text(json.dumps(meta, indent=2), encoding="utf-8")
    print(f"report: {meta_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
