"""Mouth Aspect Ratio (MAR) — the geometric yawn signal.

Why MAR at all
--------------
The eye model is a classifier because eyelid appearance at 32x32 carries more
information than eyelid distance. The mouth is the opposite case: an open mouth
is a large, unambiguous geometric change, and MAR is the standard measure for
it (same family as EAR, Soukupova & Cech 2016). No training data is needed — a
threshold and a minimum duration are, and both are measured from the clips.

One definition, two landmark spaces
-----------------------------------
The teacher (MediaPipe, 478 points) and the on-device model (PFLD, 68 iBUG
points) index the same face differently. If the calibration is measured with
one definition and the device applies another, the threshold is meaningless.
So both are reduced to the same two measurements:

    vertical opening  inner-lip gap  (MediaPipe 13/14, iBUG 62/66)
    mouth width       outer corners  (MediaPipe 61/291, iBUG 48/54)

    MAR = vertical / width

Both are scale invariant, so MAR does not change when the face moves closer.
"""

from __future__ import annotations

import numpy as np

# --- MediaPipe FaceMesh ------------------------------------------------------
MP_MOUTH_LEFT = 61
MP_MOUTH_RIGHT = 291
MP_LIP_TOP = 13
MP_LIP_BOTTOM = 14

# --- iBUG / 300-W 68 (what PFLD emits) --------------------------------------
IBUG_MOUTH_LEFT = 48
IBUG_MOUTH_RIGHT = 54
IBUG_LIP_TOP = 62
IBUG_LIP_BOTTOM = 66


def mar_from_points(top, bottom, left, right) -> float:
    """MAR from four (x, y) points. Returns 0.0 on a degenerate mouth."""
    width = float(np.linalg.norm(np.asarray(right, dtype=np.float64) - np.asarray(left, dtype=np.float64)))
    if width < 1e-6:
        return 0.0
    vertical = float(np.linalg.norm(np.asarray(top, dtype=np.float64) - np.asarray(bottom, dtype=np.float64)))
    return vertical / width


def mar_mediapipe(px: np.ndarray) -> float:
    return mar_from_points(
        px[MP_LIP_TOP], px[MP_LIP_BOTTOM], px[MP_MOUTH_LEFT], px[MP_MOUTH_RIGHT]
    )


def mar_ibug(lm: np.ndarray) -> float:
    return mar_from_points(
        lm[IBUG_LIP_TOP], lm[IBUG_LIP_BOTTOM], lm[IBUG_MOUTH_LEFT], lm[IBUG_MOUTH_RIGHT]
    )


def mouth_box(px: np.ndarray, scale: float = 1.7) -> tuple[float, float, float, float]:
    """Square crop centred on the mouth, wide enough for open lips.

    `scale` is relative to the outer-mouth width. 1.7 keeps the corners and the
    chin-side lip inside the crop while staying tight enough that a 32x32 patch
    is not mostly cheek.
    """
    left = px[MP_MOUTH_LEFT]
    right = px[MP_MOUTH_RIGHT]
    top = px[MP_LIP_TOP]
    bottom = px[MP_LIP_BOTTOM]
    centre = (left + right + top + bottom) / 4.0
    # Vertical centre sits between the lips, but a wide-open mouth extends
    # further down than up; bias the box down by a quarter of the width.
    width = float(np.linalg.norm(right - left))
    centre = centre + np.array([0.0, 0.15 * width])
    side = width * scale
    return (float(centre[0] - side / 2.0), float(centre[1] - side / 2.0), side, side)


def classify_mar(value: float, open_thr: float, closed_thr: float) -> int:
    """1 = open (candidate yawn), 0 = closed, -1 = ambiguous band."""
    if value >= open_thr:
        return 1
    if value <= closed_thr:
        return 0
    return -1
