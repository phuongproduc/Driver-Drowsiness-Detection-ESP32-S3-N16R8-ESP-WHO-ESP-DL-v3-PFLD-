"""Camera-rotation helpers: project a known rotation onto a frame.

Why these live in one place
---------------------------
There are two independent questions about the head-pose feature, and they need
two different references:

* **Is the solver right?** `firmware/test/pnp_test.cpp` builds a rotation,
  projects the model through the same pinhole camera, and asks the solver to
  recover the angle. No data, no convention to guess.
* **Do real landmarks carry a usable angle?** The reference there is a rotation
  applied to a *real frame* by construction, so it is not another estimator.

This module is the second reference, and nothing else. `warp_rotate` warps a
frame by ``H = K R K^-1``. For a projected point ``x = K R_obj X`` that gives
``K R (R_obj X)``, i.e. the same rigid object with pose ``R R_obj``, so the pose
solved from the warped landmarks must be *plus* the applied angle. A slope of +1
against the applied angle therefore means the recovered angle is in degrees of
actual head rotation - the only way to check the scale of an estimate whose model
is generic and whose focal length is nominal.

Both ends of that measurement run today:

    python -m tools.deploy.dump_landmarks --sweep --out data/raw/self/pnp_sweep_landmarks.csv
    firmware/build-host/pnp_real_check.exe data/raw/self/pnp_sweep_landmarks.csv

An earlier version of this file also solved the pose with OpenCV's `solvePnP` and
printed the comparison. That was removed: six face points are nearly coplanar,
and OpenCV's iterative solver is weak exactly there, so it was measuring a
different optimiser from the one the device runs. The solver under test has to
be `head_pose_from_68`, and the harness above is the only thing that calls it.
"""

from __future__ import annotations

import math

import cv2
import numpy as np


def camera_matrix(width: int, height: int, fov_diag_deg: float) -> np.ndarray:
    """Pinhole intrinsics from the diagonal FOV, matching `pnp_focal_px`."""
    diag = math.hypot(width, height)
    f = 0.5 * diag / math.tan(0.5 * math.radians(fov_diag_deg))
    return np.array([[f, 0.0, width / 2.0], [0.0, f, height / 2.0], [0.0, 0.0, 1.0]])


def rot_x(deg: float) -> np.ndarray:
    """Rotation about the camera x axis. +Y down, so +deg pitches the face down."""
    t = math.radians(deg)
    c, s = math.cos(t), math.sin(t)
    return np.array([[1.0, 0.0, 0.0], [0.0, c, -s], [0.0, s, c]])


def warp_rotate(frame: np.ndarray, cam: np.ndarray, deg: float) -> tuple[np.ndarray, np.ndarray]:
    """Rotate the *camera* by +deg about x; return the warped frame and H.

    ``H = K R K^-1`` on a projected point ``x = K R_obj X`` gives
    ``K R (R_obj X)``, i.e. the same rigid object with pose ``R R_obj``. So the
    pose PnP recovers from the warped landmarks must be *plus* the applied
    angle - a slope of +1, which is what the measurement found. The sign of
    "pitch increases when nodding" is fixed separately by the host test, which
    builds the rotation from the model convention instead of assuming it.
    """
    k_inv = np.linalg.inv(cam)
    h = cam @ rot_x(deg) @ k_inv
    out = cv2.warpPerspective(
        frame, h, (frame.shape[1], frame.shape[0]), flags=cv2.INTER_LINEAR,
        borderMode=cv2.BORDER_REPLICATE,
    )
    return out, h


def warp_points(px: np.ndarray, h: np.ndarray) -> np.ndarray:
    """Apply the same homography to the 68 landmarks, so the crop follows them."""
    pts = np.hstack([px, np.ones((len(px), 1), dtype=px.dtype)])
    out = (h @ pts.T).T
    return (out[:, :2] / out[:, 2:3]).astype(np.float32)
