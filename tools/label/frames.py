"""Frame iteration shared by the dataset builder and the probe.

Kept in its own module so `probe.py` can reuse it without importing
`make_dataset` (which pulls in the teacher and would create an import cycle
once `make_dataset` starts calling the probe).
"""

from __future__ import annotations

from pathlib import Path
from typing import Iterator

import cv2

IMAGE_SUFFIXES = {".jpg", ".jpeg", ".png", ".bmp", ".webp"}


def iter_frames(path: Path, stride: int = 1) -> Iterator[tuple[int, float, "cv2.Mat"]]:
    """Yield (frame_idx, t_sec, frame_bgr) for a video file or an image folder."""
    path = Path(path)
    if path.is_dir():
        files = sorted(p for p in path.iterdir() if p.suffix.lower() in IMAGE_SUFFIXES)
        for idx, file in enumerate(files):
            if idx % stride:
                continue
            frame = cv2.imread(str(file), cv2.IMREAD_COLOR)
            if frame is None:
                continue
            yield idx, idx / 30.0, frame
        return

    cap = cv2.VideoCapture(str(path))
    if not cap.isOpened():
        raise SystemExit(f"cannot open video: {path}")
    fps = cap.get(cv2.CAP_PROP_FPS) or 30.0
    try:
        idx = 0
        while True:
            ok, frame = cap.read()
            if not ok:
                break
            if idx % stride == 0:
                yield idx, idx / fps, frame
            idx += 1
    finally:
        cap.release()


def video_info(path: Path) -> dict[str, float]:
    """Width/height/fps/frames/duration without decoding the whole file."""
    path = Path(path)
    if path.is_dir():
        n = sum(1 for p in path.iterdir() if p.suffix.lower() in IMAGE_SUFFIXES)
        return {"width": 0, "height": 0, "fps": 30.0, "frames": n, "duration_s": n / 30.0}
    cap = cv2.VideoCapture(str(path))
    if not cap.isOpened():
        raise SystemExit(f"cannot open video: {path}")
    try:
        fps = float(cap.get(cv2.CAP_PROP_FPS) or 30.0)
        n = float(cap.get(cv2.CAP_PROP_FRAME_COUNT) or 0.0)
        return {
            "width": float(cap.get(cv2.CAP_PROP_FRAME_WIDTH) or 0.0),
            "height": float(cap.get(cv2.CAP_PROP_FRAME_HEIGHT) or 0.0),
            "fps": fps,
            "frames": n,
            "duration_s": n / fps if fps > 0 else 0.0,
        }
    finally:
        cap.release()
