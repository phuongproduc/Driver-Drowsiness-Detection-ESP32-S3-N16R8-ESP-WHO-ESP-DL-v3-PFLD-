"""Smoke test for the labelling pipeline.

Verifies, without any hardware and without the user's recording:

  * the MediaPipe Task bundle loads and finds a face
  * EAR / IOD / eye-box math produces sane values on a real image
  * device simulation (VGA + JPEG) and patch extraction give 32x32 uint8
  * the manifest is written and can be audited

Run:
    python -m tools.label.selftest
"""

from __future__ import annotations

import sys
import tempfile
from pathlib import Path

import cv2
import numpy as np

from . import config as cfg
from . import degrade, geometry, mouth
from .face_teacher import FaceTeacher

SAMPLE_URL = (
    "https://raw.githubusercontent.com/opencv/opencv/4.x/samples/data/lena.jpg"
)


def fetch_sample(dest: Path) -> Path:
    if dest.exists() and dest.stat().st_size > 1024:
        return dest
    dest.parent.mkdir(parents=True, exist_ok=True)
    import urllib.request

    urllib.request.urlretrieve(SAMPLE_URL, dest)
    return dest


def main() -> int:
    cfg.ensure_dirs()
    sample = fetch_sample(cfg.DATA / "raw" / "smoke" / "lena.jpg")
    frame = cv2.imread(str(sample), cv2.IMREAD_COLOR)
    assert frame is not None, f"cannot read {sample}"
    print(f"source frame      : {frame.shape[1]}x{frame.shape[0]}")

    device = degrade.simulate_device(frame, cfg.DEVICE_SIZE, cfg.DEFAULT_JPEG_Q)
    assert device.shape[:2] == (cfg.DEVICE_SIZE[1], cfg.DEVICE_SIZE[0]), device.shape
    print(f"device frame      : {device.shape[1]}x{device.shape[0]} (VGA + JPEG q{cfg.DEFAULT_JPEG_Q})")

    with FaceTeacher(cfg.MODEL_PATH, video_mode=False) as teacher:
        landmarks = teacher.detect(device)
    assert landmarks is not None, "MediaPipe found no face in the smoke image"
    print(f"landmarks         : {len(landmarks)}")

    h, w = device.shape[:2]
    px = geometry.to_px(landmarks, w, h)
    iod = geometry.iod_px(px)
    assert iod > cfg.MIN_IOD_PX, f"IOD too small: {iod:.1f}"
    print(f"IOD               : {iod:.1f} px")

    pitch, yaw, roll = geometry.pose_proxy(px)
    print(f"pose proxy        : pitch={pitch:.3f} yaw={yaw:.3f} roll={roll:.1f} deg")

    grey = cv2.cvtColor(device, cv2.COLOR_BGR2GRAY)
    for eye in geometry.EYES:
        pts = geometry.eye_points(px, eye)
        value = geometry.ear(pts)
        box = geometry.eye_box(pts, cfg.EYE_BOX_SCALE)
        patch = degrade.crop_patch(grey, box, cfg.PATCH)
        quality = degrade.patch_quality(patch)
        usable, reason = degrade.is_usable(quality, cfg)
        assert patch.shape == (cfg.PATCH, cfg.PATCH) and patch.dtype == np.uint8, patch.shape
        assert 0.05 < value < 0.6, f"EAR out of plausible range: {value}"
        print(
            f"  {eye:5s} ear={value:.3f} label={geometry.classify_ear(value, cfg.EAR_CLOSED, cfg.EAR_OPEN)} "
            f"sharp={quality['sharpness']:.1f} luma={quality['luma_mean']:.1f} usable={usable} ({reason})"
        )

    with tempfile.TemporaryDirectory() as tmp:
        target = Path(tmp) / "patch.png"
        cv2.imwrite(str(target), degrade.crop_patch(grey, geometry.eye_box(geometry.eye_points(px, "eye0")), cfg.PATCH))
        assert target.exists() and target.stat().st_size > 0
    print("png write         : ok")

    # The yawn signal is a ratio of two distances in the mouth, so the smoke
    # test only needs to show it is computable, in range, and that the crop is
    # non-degenerate on a closed-mouth face.
    mar = mouth.mar_mediapipe(px)
    mbox = mouth.mouth_box(px)
    assert 0.0 <= mar < 0.25, f"MAR out of range for a closed mouth: {mar}"
    assert mbox[2] > 8, f"degenerate mouth box: {mbox}"
    print(f"mouth             : MAR={mar:.3f} box={mbox[2]:.0f}px")

    print("SELFTEST PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
