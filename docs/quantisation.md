# Quantisation environment (esp-ppq)

esp-ppq pins its own PyTorch/ONNX versions and must not share the training
environment. It lives in `.venv-ppq/` (git-ignored).

```powershell
python -m venv .venv-ppq
.\.venv-ppq\Scripts\python.exe -m pip install esp-ppq onnx onnxruntime `
    opencv-python-headless numpy
```

esp-ppq supports Python 3.8–3.12; this machine has 3.11.9.

## Two non-obvious requirements

1. **Neutralise `onnxsim`.** `esp_ppq.espdl_interface` does
   `from onnxsim import simplify` at import time, and onnxsim's C++ shape
   inference fails on some otherwise valid graphs. Assigning
   `onnxsim.simplify = lambda m, *a, **k: (m, True)` *before* importing esp_ppq
   is the workaround. Both `quantize_ocec.py` and the previous project do this.

2. **Calibration data must match the deployment domain.** Quantising on random
   noise produces a model that reports success and is wrong on the device, so
   `quantize_ocec.py` refuses to run without patches.

## Pipeline

```
ocec.pt
  └─ tools.deploy.fold_export        BN→Conv, input normalisation→conv1
       └─ ocec_int8ready.onnx        input = raw 0..255 patch [1,1,32,32]
            └─ tools.deploy.quantize_ocec   (inside .venv-ppq)
                 └─ ocec.espdl       int8, target esp32s3
```

Folding the input normalisation into the first conv matters on the target: the
graph input becomes the raw patch already sitting in PSRAM, so the firmware
does no per-pixel preprocessing and the input tensor quantises to one step per
grey level. `fold_export --selftest` checks the folded ONNX against the torch
model on 2,000 real MRL patches and fails if `max |dlogit| >= 5e-3`.

## What the exported graph actually quantises to

Read from the quantiser's `.info` dump, not assumed (table below is the v2
working copy `data/models/ocec.info`, local-only; committed v4 dump is
`data/models/v4/ocec.info`):

| tensor | type/shape | exponent | meaning |
|---|---|---|---|
| `%input` | INT8 1×32×32×1 | **0** | scale 1.0 → feed raw pixel 0..255 |
| `%logit` | INT8 1 | **−4** | logit = int8 × 0.0625 |

The input exponent moved from 1 (scale 2.0, `round(pixel/2)`) to 0 (scale 1.0,
`round(pixel)`) when the model was fine-tuned. Nothing in the firmware changed:
`ImagePreprocessor(model, 0, 1)` derives the shift from the tensor's own
exponent, and `eye_state.cpp` reads the output exponent with `get_exponent()`.
Hard-coding either scale would have produced a silently wrong model, which is
why both are read from the graph.

Worst layerwise quantisation noise after the fine-tune: 0.115 % at the first
conv, ≤ 0.003 % everywhere else. End-to-end effect in `docs/results.md` §4.
