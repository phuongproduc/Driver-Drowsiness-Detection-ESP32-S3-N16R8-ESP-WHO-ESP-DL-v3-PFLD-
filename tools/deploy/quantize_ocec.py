"""Quantise the OCEC ONNX model to int8 `.espdl` for ESP32-S3.

Must run inside the dedicated venv created by `tools/setup_quant_env.md`
(`.venv-ppq`), because esp-ppq pins its own torch/onnx versions and would
otherwise fight the training environment.

    .venv-ppq\\Scripts\\python.exe -m tools.deploy.quantize_ocec \
        --onnx data/models/v4/ocec_int8ready.onnx \
        --manifests data/manifests/mrl.csv \
        --out data/models/v4/ocec.espdl

Calibration set
---------------
The calibration patches must look like what the device will feed the model.
Two sources exist and both matter:

  * MRL patches (IR, 37 subjects) — dominant, gives class/lighting coverage.
  * real VGA patches captured from the actual camera — tames the visible-light
    domain gap. Pass them as extra `--manifests` once E4 has run.

Deliberately *not* using random noise as a fallback: a model calibrated on
noise quantises to something that looks fine in the log and is wrong on the
device. If no calibration data is found, this exits with an error.
"""

from __future__ import annotations

import argparse
import csv
import os
import sys
from pathlib import Path

# esp-ppq imports `from onnxsim import simplify` at import time, and onnxsim's
# C++ shape inference chokes on some graphs. Neutralising it before the import
# is the supported workaround (same trick the previous project used).
try:
    import onnxsim

    onnxsim.simplify = lambda model, *a, **k: (model, True)
    sys.modules["onnxsim"].simplify = onnxsim.simplify
except ImportError:
    pass

import cv2
import numpy as np
import torch
from torch.utils.data import DataLoader, Dataset

ROOT = Path(__file__).resolve().parents[2]


class PatchCalibDataset(Dataset):
    """Loads eye patches as 0..255 float, matching the folded ONNX input."""

    def __init__(self, manifests: list[Path], data_root: Path, size: int, limit: int):
        self.cv2 = cv2
        self.size = size
        self.paths: list[Path] = []
        for manifest in manifests:
            if not Path(manifest).exists():
                continue
            with Path(manifest).open(newline="", encoding="utf-8") as handle:
                for row in csv.DictReader(handle):
                    if int(row.get("label", -1)) not in (0, 1):
                        continue
                    self.paths.append(data_root / row["patch_path"])
        if limit:
            # Stride rather than slice: the manifests are ordered by subject,
            # so a prefix would calibrate on one person's eye only.
            step = max(1, len(self.paths) // limit)
            self.paths = self.paths[::step][:limit]
        if not self.paths:
            raise SystemExit(
                "no calibration patches found — refusing to quantise on noise. "
                "Check --manifests and --data-root."
            )
        print(f"calibration patches: {len(self.paths)}")

    def __len__(self) -> int:
        return len(self.paths)

    def __getitem__(self, idx: int) -> torch.Tensor:
        patch = self.cv2.imread(str(self.paths[idx]), self.cv2.IMREAD_GRAYSCALE)
        if patch is None:
            patch = np.full((self.size, self.size), 128, np.uint8)
        elif patch.shape != (self.size, self.size):
            patch = self.cv2.resize(patch, (self.size, self.size),
                                    interpolation=self.cv2.INTER_AREA)
        return torch.from_numpy(patch.astype(np.float32)).unsqueeze(0)  # [1,H,W]


def collate(batch):
    return torch.stack(batch)


def quantize(
    onnx_path: Path,
    espdl_path: Path,
    manifests: list[Path],
    data_root: Path,
    size: int = 32,
    calib_steps: int = 64,
    calib_limit: int = 1024,
    bits: int = 8,
    target: str = "esp32s3",
    verbose: int = 1,
    error_report: bool = True,
):
    """Calibrate and export. Returns the PPQ graph so callers can also evaluate it."""
    from esp_ppq import QuantizationSettingFactory
    from esp_ppq.api import espdl_quantize_onnx

    dataset = PatchCalibDataset(manifests, data_root, size, calib_limit)
    loader = DataLoader(dataset, batch_size=16, shuffle=True, collate_fn=collate)

    setting = QuantizationSettingFactory.espdl_setting()
    print(f"quantising {onnx_path} -> {espdl_path} ({bits}-bit, {target})")
    graph = espdl_quantize_onnx(
        onnx_import_file=str(onnx_path),
        espdl_export_file=str(espdl_path),
        calib_dataloader=loader,
        calib_steps=calib_steps,
        input_shape=[1, 1, size, size],
        target=target,
        num_of_bits=bits,
        setting=setting,
        device="cpu",
        error_report=error_report,
        export_test_values=True,
        verbose=verbose,
    )
    return graph


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Quantise OCEC ONNX -> .espdl")
    parser.add_argument("--onnx", default=str(ROOT / "data/models/v4/ocec_int8ready.onnx"))
    parser.add_argument("--out", default=str(ROOT / "data/models/v4/ocec.espdl"))
    parser.add_argument("--manifests", nargs="+",
                        default=[str(ROOT / "data/manifests/mrl.csv")])
    parser.add_argument("--data-root", default=str(ROOT / "data"))
    parser.add_argument("--size", type=int, default=32)
    parser.add_argument("--calib-steps", type=int, default=64)
    parser.add_argument("--calib-limit", type=int, default=1024)
    parser.add_argument("--bits", type=int, default=8)
    parser.add_argument("--target", default="esp32s3")
    args = parser.parse_args(argv)

    if not Path(args.onnx).exists():
        raise SystemExit(
            f"missing {args.onnx}\nrun: python -m tools.deploy.fold_export"
        )

    quantize(
        Path(args.onnx), Path(args.out), [Path(m) for m in args.manifests],
        Path(args.data_root), args.size, args.calib_steps, args.calib_limit,
        args.bits, args.target,
    )

    size = os.path.getsize(args.out)
    print(f"OK: {args.out} ({size/1024:.1f} KB)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
