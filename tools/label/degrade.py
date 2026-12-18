"""Deployment-domain simulation and patch extraction.

The failure mode this module exists to prevent:

    train on a 1080p phone crop  ->  deploy on a 640x480 JPEG crop

At 1080p an eye is ~90 px wide; at VGA it is ~24 px. A model trained on the
former learns eyelash and iris detail that simply is not present at inference
time. So the *whole frame* is downscaled first, then compressed, then cropped.
Cropping before downscaling would leak detail the device never has.
"""

from __future__ import annotations

import math

import cv2
import numpy as np


def simulate_device(
    frame_bgr: np.ndarray,
    size: tuple[int, int] = (640, 480),
    jpeg_q: int = 60,
    scale: float = 1.0,
) -> np.ndarray:
    """Emulate what the ESP32 sees for a frame recorded by a phone.

    Three steps, in this order, and the order is the whole point:

    1. uniform area downscale by `scale`, so the eye ends up with the same
       number of pixels it has on the device (see `config.DEVICE_IOD_PX`);
    2. place the result on a `size` canvas. A phone clip is zoomed in on the
       face; a 68 degree VGA camera at 50 cm sees the face occupying ~10 % of
       the frame width, i.e. a lot of background around it. Padding with edge
       replication reproduces that framing. It also matters that this happens
       before the JPEG step, so block artefacts fall where they really would;
    3. JPEG round-trip at `jpeg_q`.

    If the scaled frame is larger than `size` it is centre-cropped instead of
    padded (that is what a too-small `scale` would mean: the recording was more
    zoomed *out* than the device, which cannot be fixed by padding).
    """
    if frame_bgr is None:
        raise ValueError("frame_bgr is None")

    if abs(scale - 1.0) > 1e-6:
        target_w = max(1, int(round(frame_bgr.shape[1] * scale)))
        target_h = max(1, int(round(frame_bgr.shape[0] * scale)))
        interp = cv2.INTER_AREA if scale < 1.0 else cv2.INTER_LINEAR
        small = cv2.resize(frame_bgr, (target_w, target_h), interpolation=interp)
    else:
        small = frame_bgr

    out_w, out_h = size
    h, w = small.shape[:2]
    if h > out_h or w > out_w:
        x0 = max(0, (w - out_w) // 2)
        y0 = max(0, (h - out_h) // 2)
        small = small[y0 : y0 + out_h, x0 : x0 + out_w]
        h, w = small.shape[:2]

    pad_bottom = max(0, out_h - h)
    pad_right = max(0, out_w - w)
    if pad_bottom or pad_right:
        top = pad_bottom // 2
        left = pad_right // 2
        small = cv2.copyMakeBorder(
            small, top, pad_bottom - top, left, pad_right - left, cv2.BORDER_REPLICATE
        )

    ok, buf = cv2.imencode(".jpg", small, [int(cv2.IMWRITE_JPEG_QUALITY), int(jpeg_q)])
    if not ok:
        return small
    decoded = cv2.imdecode(buf, cv2.IMREAD_COLOR)
    return decoded if decoded is not None else small


def scale_for_iod(iod_native: float, target_iod: float) -> float:
    """Uniform rescale factor that moves an eye from `iod_native` to `target_iod`."""
    if iod_native is None or iod_native <= 1e-6 or target_iod <= 0:
        return 1.0
    return float(target_iod) / float(iod_native)


def crop_patch(
    gray: np.ndarray,
    box: tuple[float, float, float, float],
    out: int = 32,
) -> np.ndarray:
    """Crop `box` from a grayscale image and resize to (out, out).

    Out-of-frame boxes are padded with edge replication rather than clipped,
    because clipping changes the aspect ratio and silently shifts the eye
    inside the patch.
    """
    x, y, w, h = box
    height, width = gray.shape[:2]

    x0 = int(math.floor(x))
    y0 = int(math.floor(y))
    x1 = int(math.ceil(x + w))
    y1 = int(math.ceil(y + h))

    left = max(0, -x0)
    top = max(0, -y0)
    right = max(0, x1 - width)
    bottom = max(0, y1 - height)
    if left or top or right or bottom:
        gray = cv2.copyMakeBorder(gray, top, bottom, left, right, cv2.BORDER_REPLICATE)
        x0 += left
        x1 += left
        y0 += top
        y1 += top

    patch = gray[y0:y1, x0:x1]
    if patch.size == 0:
        return np.full((out, out), 127, dtype=np.uint8)

    shrinking = patch.shape[0] > out or patch.shape[1] > out
    interp = cv2.INTER_AREA if shrinking else cv2.INTER_LINEAR
    patch = cv2.resize(patch, (out, out), interpolation=interp)
    return patch


def patch_quality(patch: np.ndarray) -> dict[str, float]:
    """Sharpness / exposure metrics used as observability features.

    These same three numbers are what the firmware computes at runtime to
    decide whether the eye is observable at all, so they must be defined
    identically in both places.
    """
    lap = cv2.Laplacian(patch, cv2.CV_64F)
    return {
        "sharpness": float(lap.var()),
        "luma_mean": float(patch.mean()),
        "luma_std": float(patch.std()),
        "clip_frac": float(((patch <= 2) | (patch >= 253)).mean()),
    }


def is_usable(q: dict[str, float], cfg) -> tuple[bool, str]:
    if q["sharpness"] < cfg.MIN_SHARPNESS:
        return False, "blur"
    if q["luma_mean"] < cfg.LUMA_MIN:
        return False, "dark"
    if q["luma_mean"] > cfg.LUMA_MAX:
        return False, "bright"
    if q["clip_frac"] > cfg.CLIP_MAX:
        return False, "clipped"
    return True, "ok"
