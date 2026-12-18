"""Make the trained model safe to hand to ESP-PPQ / ESP-DL.

Two graph rewrites, both mathematically exact in float32, both there to avoid
int8 problems that are hard to debug on the target:

1. BatchNorm -> Conv
   A separate BN node after a Conv is fine in float but two quantisations of
   the same tensor in a row (conv out, then BN out) waste dynamic range. In
   eval mode BN is an affine map, so it belongs inside the conv.

2. Input normalisation -> first Conv
   The trained graph wants `(pixel/255 - mean) / std`. Baking Sub/Div on the
   input would force a quantised elementwise op at the graph head and makes the
   input scale something other than "one step per grey level". Since conv is
   linear, both operations fold into its kernel:

       W' = W / S,   b' = b - (M/S) * sum(W)

   after which the graph input is simply the raw 0..255 patch, which is what
   the firmware already has in PSRAM. No preprocessing on the S3.

The rewrite is verified against the original model on real patches; a mismatch
here would silently shift every prediction on the device.

Usage
-----
    python -m tools.deploy.fold_export \
        --ckpt data/models/v4/ocec.pt --out data/models/v4/ocec_int8ready.onnx

    python -m tools.deploy.fold_export --selftest
"""

from __future__ import annotations

import argparse
import copy
import sys
from pathlib import Path

import numpy as np
import torch
import torch.nn as nn

ROOT = Path(__file__).resolve().parents[2]


def fuse_bn(model: nn.Module) -> nn.Module:
    """Fold every Conv->BN pair into the conv, in place on a deep copy."""
    model = copy.deepcopy(model).eval()

    for module in model.modules():
        if not isinstance(module, nn.Sequential):
            continue
        children = list(module.named_children())
        for (name_a, a), (name_b, b) in zip(children, children[1:]):
            if not (isinstance(a, nn.Conv2d) and isinstance(b, nn.BatchNorm2d)):
                continue
            with torch.no_grad():
                gamma = b.weight
                beta = b.bias
                mean = b.running_mean
                var = b.running_var
                eps = b.eps
                scale = gamma / torch.sqrt(var + eps)

                w = a.weight * scale.view(-1, 1, 1, 1)
                if a.bias is None:
                    bias = -mean * scale
                else:
                    bias = (a.bias - mean) * scale
                bias = bias + beta

                a.weight.copy_(w)
                if a.bias is None:
                    a.bias = nn.Parameter(bias.clone())
                else:
                    a.bias.copy_(bias)

            # Replace the BN with identity so the Sequential keeps its layout.
            setattr(module, name_b, nn.Identity())
    return model


def fold_input_norm(
    model: nn.Module, mean: float, std: float, pixel_scale: float = 255.0
) -> nn.Module:
    """Absorb `(x/pixel_scale - mean)/std` into a 1x1 conv at the graph head.

    Why not fold it into the existing 3x3 conv, which looks like the obvious
    thing to do? Because that fold is only valid in the interior of the image.

    With x_n = a*x - c, linearity gives conv(x_n) = a*conv(x) - c*conv(1). The
    tempting step is to treat c*conv(1) as a constant and push it into the bias
    as -c*sum(W). But conv(1) is NOT sum(W) everywhere: with zero padding the
    border taps see padded zeros instead of the constant, so conv(1) is smaller
    near the edges. The mismatch is exactly c*(sum(W) - valid_taps) and it is
    severe: measured max |dlogit| = 3.1 with that approach.

    A 1x1 conv has no padding and therefore no border, so

        y[p] = w*x[p] + b,   w = 1/(pixel_scale*std),  b = -mean/std

    reproduces the normalisation exactly at every pixel. The following 3x3
    layer then zero-pads the *normalised* tensor, which is precisely what the
    original graph did. It costs 1024 MACs per frame.
    """
    model = copy.deepcopy(model).eval()

    norm = nn.Conv2d(1, 1, kernel_size=1, padding=0, bias=True)
    with torch.no_grad():
        norm.weight.fill_(1.0 / (pixel_scale * std))
        norm.bias.fill_(-mean / std)

    model.features = nn.Sequential(norm, *list(model.features))
    return model


def prepare(ckpt_path: Path) -> tuple[nn.Module, int]:
    from tools.train.train_ocec import TinyOCEC

    ckpt = torch.load(ckpt_path, map_location="cpu", weights_only=False)
    width = ckpt.get("width")
    if width is None:
        # Older checkpoints predate the width field; infer it from the first
        # conv, whose channel count is 16 * width.
        width = ckpt["model"]["features.0.weight"].shape[0] / 16.0
    size = int(ckpt.get("size", 32))
    model = TinyOCEC(width=float(width), size=size)
    model.load_state_dict(ckpt["model"])
    model.eval()

    model = fuse_bn(model)
    model = fold_input_norm(model, float(ckpt["mean"]), float(ckpt["std"]))
    return model, size


def export_onnx(model: nn.Module, size: int, out_path: Path) -> None:
    out_path.parent.mkdir(parents=True, exist_ok=True)
    dummy = torch.full((1, 1, size, size), 128.0)   # 0..255 range, not [0,1]
    torch.onnx.export(
        model, dummy, str(out_path),
        input_names=["input"], output_names=["logit"],
        opset_version=12, do_constant_folding=True, dynamo=False,
    )


def selftest() -> int:
    """Fold, export, and prove onnxruntime agrees with torch on real patches."""
    import csv

    import cv2
    import onnxruntime as ort

    ckpt_path = ROOT / "data" / "models" / "v4" / "ocec.pt"
    if not ckpt_path.exists():
        print(f"missing {ckpt_path} — train first")
        return 1

    ckpt = torch.load(ckpt_path, map_location="cpu", weights_only=False)
    size = int(ckpt.get("size", 32))
    mean, std = float(ckpt["mean"]), float(ckpt["std"])

    from tools.train.train_ocec import TinyOCEC

    ref = TinyOCEC(width=float(ckpt.get("width", 1.0)), size=size)
    ref.load_state_dict(ckpt["model"])
    ref.eval()

    folded = prepare(ckpt_path)[0]
    out_path = ROOT / "data" / "models" / "_fold_check.onnx"
    export_onnx(folded, size, out_path)

    sess = ort.InferenceSession(str(out_path), providers=["CPUExecutionProvider"])

    # Real patches, not noise: a rewrite bug can hide on synthetic input.
    manifest = ROOT / "data" / "manifests" / "mrl.csv"
    rows = []
    if manifest.exists():
        with manifest.open(newline="", encoding="utf-8") as handle:
            for i, row in enumerate(csv.DictReader(handle)):
                if i >= 2000:
                    break
                rows.append(row)
    if not rows:
        print("no manifest rows; skipping equivalence check")
        return 1

    patches = np.stack([
        cv2.imread(str(ROOT / "data" / r["patch_path"]), cv2.IMREAD_GRAYSCALE)
        for r in rows
    ]).astype(np.float32)

    with torch.no_grad():
        x = (torch.from_numpy(patches).unsqueeze(1) / 255.0 - mean) / std
        logit_ref = ref(x).numpy()

    # The exported graph is fixed-batch (the device only ever runs one eye), so
    # it cannot be fed a stack. One-at-a-time keeps the deployed graph shape
    # identical to what gets quantised.
    logit_onnx = np.concatenate([
        sess.run(None, {"input": patches[i : i + 1, None, :, :]})[0].reshape(-1)
        for i in range(len(patches))
    ])

    diff = np.abs(logit_ref - logit_onnx)
    print(f"patches checked : {len(patches)}")
    print(f"max |dlogit|    : {diff.max():.2e}")
    print(f"mean |dlogit|   : {diff.mean():.2e}")
    print(f"max |dp|        : {(np.abs(1/(1+np.exp(-logit_ref)) - 1/(1+np.exp(-logit_onnx)))).max():.2e}")

    ok = diff.max() < 5e-3
    print("FOLD SELFTEST", "PASSED" if ok else "FAILED")
    return 0 if ok else 1


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Fold BN + input norm for int8 export")
    parser.add_argument("--ckpt", default=str(ROOT / "data" / "models" / "v4" / "ocec.pt"))
    parser.add_argument("--out", default=str(ROOT / "data" / "models" / "v4" / "ocec_int8ready.onnx"))
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args(argv)

    if args.selftest:
        return selftest()

    model, size = prepare(Path(args.ckpt))
    export_onnx(model, size, Path(args.out))
    print(f"wrote {args.out}  ({Path(args.out).stat().st_size/1024:.0f} KB)")
    print("input: raw 0..255 grey patch, shape [1,1,%d,%d]" % (size, size))
    return 0


if __name__ == "__main__":
    sys.exit(main())
