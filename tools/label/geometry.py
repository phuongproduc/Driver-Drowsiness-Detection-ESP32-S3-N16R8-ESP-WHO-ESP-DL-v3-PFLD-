"""Eye geometry on MediaPipe FaceMesh landmarks.

MediaPipe gives 478 landmarks, not the 68 of iBUG. We therefore use the
6-point EAR formulation (Soukupova & Cech 2016) on the *contour* points that
correspond to the iBUG eye corners / lids. This keeps the metric comparable
to the literature while using the teacher we actually have.
"""

from __future__ import annotations

import math

import numpy as np

# MediaPipe FaceMesh eye contours (6 points, ordered as a cycle).
# eye0 = the eye that appears on the left of the image for a frontal face.
EYE_IDX = {
    "eye0": [33, 160, 158, 133, 153, 144],
    "eye1": [362, 385, 387, 263, 373, 380],
}

NOSE_TIP = 1
MOUTH_LEFT = 61
MOUTH_RIGHT = 291
CHIN = 152

EYES = tuple(EYE_IDX.keys())


def to_px(landmarks, width: int, height: int) -> np.ndarray:
    """Normalised landmarks -> pixel coordinates, shape (N, 2)."""
    return np.array([[lm.x * width, lm.y * height] for lm in landmarks], dtype=np.float32)


def eye_points(px: np.ndarray, eye: str) -> np.ndarray:
    return px[EYE_IDX[eye]]


def ear(pts: np.ndarray) -> float:
    """Eye Aspect Ratio of a 6-point contour.

    ear = (|p2-p6| + |p3-p5|) / (2 * |p1-p4|)
    """
    p1, p2, p3, p4, p5, p6 = pts
    horizontal = float(np.linalg.norm(p1 - p4))
    if horizontal < 1e-6:
        return 0.0
    vertical = float(np.linalg.norm(p2 - p6) + np.linalg.norm(p3 - p5))
    return vertical / (2.0 * horizontal)


def eye_box(pts: np.ndarray, scale: float = 1.5) -> tuple[float, float, float, float]:
    """Square box centred on the eye contour: (x, y, side, side)."""
    centre = pts.mean(axis=0)
    width = float(np.linalg.norm(pts[0] - pts[3]))
    height = float(np.linalg.norm(pts[1] - pts[5]))
    side = max(width, height) * scale
    return (float(centre[0] - side / 2.0), float(centre[1] - side / 2.0), side, side)


def eye_centres(px: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    return (
        px[EYE_IDX["eye0"]].mean(axis=0),
        px[EYE_IDX["eye1"]].mean(axis=0),
    )


def iod_px(px: np.ndarray) -> float:
    """Inter-ocular distance in pixels: the scale reference for everything."""
    e0, e1 = eye_centres(px)
    return float(np.linalg.norm(e0 - e1))


def pose_proxy(px: np.ndarray) -> tuple[float, float, float]:
    """Cheap 2D head-pose proxies. NOT a solvePnP result.

    Returns (pitch_proxy, yaw_proxy, roll_deg).

    pitch_proxy grows when the driver nods forward: the nose moves closer to
    the mouth and further from the eye line. This is the signal the user
    described as "cu'i thi mu~i se~ ga^`n mie^.ng".
    """
    e0, e1 = eye_centres(px)
    eye_mid = (e0 + e1) / 2.0
    iod = float(np.linalg.norm(e0 - e1))
    if iod < 1e-6:
        return (0.0, 0.0, 0.0)

    nose = px[NOSE_TIP]
    mouth = (px[MOUTH_LEFT] + px[MOUTH_RIGHT]) / 2.0

    eye_to_nose = float(nose[1] - eye_mid[1])
    nose_to_mouth = max(float(mouth[1] - nose[1]), 1e-3)
    pitch = eye_to_nose / nose_to_mouth

    yaw = float((nose[0] - eye_mid[0]) / iod)
    roll = float(math.degrees(math.atan2(float(e1[1] - e0[1]), float(e1[0] - e0[0]))))
    return (pitch, yaw, roll)


def classify_ear(value: float, closed_thr: float, open_thr: float) -> int:
    """1 = closed, 0 = open, -1 = ambiguous (dropped downstream)."""
    if value < closed_thr:
        return 1
    if value > open_thr:
        return 0
    return -1
