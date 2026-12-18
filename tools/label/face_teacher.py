"""MediaPipe FaceLandmarker wrapper (Tasks API).

mediapipe 1.2.x removed the legacy `mp.solutions.face_mesh` API, so this uses
`mediapipe.tasks.python.vision.FaceLandmarker` with the float16 `.task` bundle.

The teacher is deliberately run on the *degraded* frame, not the original:
if the teacher cannot see the eyes at VGA + JPEG q60, the device cannot either.
Running it on the clean frame would produce labels for a problem the hardware
never faces.
"""

from __future__ import annotations

from pathlib import Path

import cv2
import mediapipe as mp
import numpy as np
from mediapipe.tasks import python as mp_python
from mediapipe.tasks.python import vision


class FaceTeacher:
    def __init__(
        self,
        model_path: str | Path,
        video_mode: bool = True,
        num_faces: int = 1,
        min_confidence: float = 0.3,
        with_transform: bool = False,
    ) -> None:
        model_path = Path(model_path)
        if not model_path.exists():
            raise FileNotFoundError(
                f"missing {model_path}. Download it with:\n"
                "  curl -L -o data/models/face_landmarker.task "
                "https://storage.googleapis.com/mediapipe-models/face_landmarker/"
                "face_landmarker/float16/1/face_landmarker.task"
            )

        options = vision.FaceLandmarkerOptions(
            base_options=mp_python.BaseOptions(model_asset_path=str(model_path)),
            running_mode=vision.RunningMode.VIDEO if video_mode else vision.RunningMode.IMAGE,
            num_faces=num_faces,
            min_face_detection_confidence=min_confidence,
            min_face_presence_confidence=min_confidence,
            min_tracking_confidence=min_confidence,
            output_face_blendshapes=False,
            output_facial_transformation_matrixes=with_transform,
        )
        self._landmarker = vision.FaceLandmarker.create_from_options(options)
        self._video_mode = video_mode
        self._last_ts = -1
        #: 4x4 canonical-face -> camera transform for the frame `detect()` just
        #: processed, or None.  Opt-in because computing it costs a little and
        #: only the head-pose work needs it.
        self.last_transform: np.ndarray | None = None

    def detect(self, frame_bgr: np.ndarray, timestamp_ms: int | None = None):
        """Return the landmark list for one face, or None.

        When the teacher was built with ``with_transform=True``, the 4x4 pose
        matrix for the same frame is left in :attr:`last_transform`.
        """
        self.last_transform = None
        if frame_bgr is None or frame_bgr.size == 0:
            return None

        rgb = cv2.cvtColor(frame_bgr, cv2.COLOR_BGR2RGB)
        rgb = np.ascontiguousarray(rgb)
        image = mp.Image(image_format=mp.ImageFormat.SRGB, data=rgb)

        if self._video_mode:
            if timestamp_ms is None:
                timestamp_ms = self._last_ts + 33
            timestamp_ms = int(max(timestamp_ms, self._last_ts + 1))
            self._last_ts = timestamp_ms
            result = self._landmarker.detect_for_video(image, timestamp_ms)
        else:
            result = self._landmarker.detect(image)

        if result.facial_transformation_matrixes:
            self.last_transform = np.asarray(
                result.facial_transformation_matrixes[0], dtype=np.float64
            )
        if not result.face_landmarks:
            return None
        return result.face_landmarks[0]

    def close(self) -> None:
        try:
            self._landmarker.close()
        except Exception:
            pass

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()
        return False
