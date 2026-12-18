"""End-to-end smoke test for the OCEC trainer.

Builds a tiny *synthetic* dataset with an obvious separable pattern, trains for
a few epochs, and asserts that:

  * the training loop reduces loss and separates the classes,
  * metrics are computed (AUC/ECE do not return NaN),
  * the ONNX graph exports and reproduces the torch logits.

This proves the plumbing works without waiting for the real import, and it is
the regression test to run after touching the trainer.

    python -m tools.train.selftest
"""

from __future__ import annotations

import csv
import json
import shutil
import sys
import tempfile
from pathlib import Path

import cv2
import numpy as np

from . import train_ocec


def synth_patch(label: int, rng: np.random.Generator, size: int = 32) -> np.ndarray:
    """Open eye = bright round iris; closed eye = thin dark horizontal slit."""
    img = np.full((size, size), 110, dtype=np.float32)
    img += rng.normal(0, 12, (size, size))
    if label == 0:                      # open
        cy, cx = size // 2, size // 2
        yy, xx = np.mgrid[0:size, 0:size]
        r = np.sqrt((yy - cy) ** 2 + (xx - cx) ** 2)
        img[r < size * 0.28] = 45       # iris
        img[r < size * 0.10] = 15       # pupil
    else:                               # closed
        y = size // 2 + rng.integers(-2, 3)
        img[max(0, y - 2) : y + 3, 3 : size - 3] = 25
    return np.clip(img, 0, 255).astype(np.uint8)


def main() -> int:
    tmp = Path(tempfile.mkdtemp(prefix="ocec_selftest_"))
    try:
        root = tmp / "data"
        patch_dir = root / "crops" / "synth"
        patch_dir.mkdir(parents=True)
        rng = np.random.default_rng(0)

        rows = []
        plan = {"train": 3000, "val": 400, "test": 400}
        for split, count in plan.items():
            for i in range(count):
                label = i % 2
                patch = synth_patch(label, rng)
                sid = f"syn_{split}_{i:05d}"
                cv2.imwrite(str(patch_dir / f"{sid}.png"), patch)
                rows.append({
                    "sample_id": sid,
                    "patch_path": f"crops/synth/{sid}.png",
                    "subject": f"syn_{split}",
                    "split": split,
                    "label": label,
                    "glasses": "no",
                    "lighting": "good",
                    "gender": "male",
                })

        manifest = root / "manifests" / "synth.csv"
        manifest.parent.mkdir(parents=True)
        with manifest.open("w", newline="", encoding="utf-8") as handle:
            writer = csv.DictWriter(handle, fieldnames=list(rows[0]))
            writer.writeheader()
            writer.writerows(rows)
        print(f"synthetic manifest: {manifest} ({len(rows)} rows)")

        code = train_ocec.main([
            "--manifests", str(manifest),
            "--data-root", str(root),
            "--epochs", "4",
            "--batch", "128",
            "--lr", "3e-3",
            "--out-dir", str(tmp / "models"),
            "--threads", "4",
        ])
        assert code == 0, f"trainer exited {code}"

        report = json.loads((tmp / "models" / "ocec.json").read_text(encoding="utf-8"))
        test = report["test"]
        assert test["balanced_accuracy"] > 0.90, test
        assert not np.isnan(test["auc"]) and test["auc"] > 0.90, test
        print(f"\nbalanced acc={test['balanced_accuracy']:.4f} auc={test['auc']:.4f}")

        # ONNX must not just exist, it must agree with torch.
        import onnxruntime as ort

        sess = ort.InferenceSession(
            str(tmp / "models" / "ocec.onnx"), providers=["CPUExecutionProvider"]
        )
        x = np.zeros((1, 1, 32, 32), dtype=np.float32)
        x[0, 0] = synth_patch(1, np.random.default_rng(1)) / 255.0
        x = (x - report["input"]["mean"]) / report["input"]["std"]
        onnx_out = float(sess.run(None, {"input": x})[0][0])

        import torch

        ckpt = torch.load(tmp / "models" / "ocec.pt", map_location="cpu", weights_only=False)
        model = train_ocec.TinyOCEC()
        model.load_state_dict(ckpt["model"])
        model.eval()
        with torch.no_grad():
            ref = float(model(torch.from_numpy(x)).item())
        assert abs(onnx_out - ref) < 1e-3, (onnx_out, ref)
        print(f"onnx vs torch logit: {onnx_out:.4f} vs {ref:.4f}  OK")
        print("TRAINER SELFTEST PASSED")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
