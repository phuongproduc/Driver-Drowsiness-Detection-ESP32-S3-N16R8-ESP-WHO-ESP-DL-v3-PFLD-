"""Single source of truth for the labelling pipeline.

Every number here is a *decision*, not a measurement. Numbers that must be
measured on hardware are marked [MEASURE] and must not be silently changed.
"""

from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DATA = ROOT / "data"
MODEL_PATH = DATA / "models" / "face_landmarker.task"

# --- deployment domain -------------------------------------------------------
# What the ESP32 actually sees. Matching these two values is the entire point
# of the pipeline: a phone recording at 1080p has far more detail per eye than
# the device will ever have.
DEVICE_SIZE = (640, 480)   # FRAMESIZE_VGA, 4:3 -> matches MSR/MNP aspect
DEFAULT_JPEG_Q = 60        # [MEASURE] pick after E4.3 from the real fb size

# Target inter-ocular distance *in the 640x480 frame* used when simulating the
# device. The FOV budget says IOD >= 55 px, and 55-70 px is what a 68 degree
# lens gives at 50-60 cm. 62 px is the middle of that range, i.e. the operating
# point the model is meant to run at.
#
# A phone recording is always zoomed in relative to this: the face fills the
# frame, so the eye has 4-5x more pixels than it will on the device. Every
# self-recorded clip is therefore rescaled so its *median* IOD lands here, and
# the rescale factor is computed per clip, never per frame (per frame would
# destroy the distance variation we are trying to model).
DEVICE_IOD_PX = 62.0       # [MEASURE] confirm on hardware

# --- OCEC patch --------------------------------------------------------------
PATCH = 32                 # 32x32 grayscale, 1 channel
EYE_BOX_SCALE = 1.5        # box side = 1.5 x max(eye width, eye height)

# --- teacher (MediaPipe) pseudo-label thresholds -----------------------------
# EAR is normalised by eye width, so it is scale invariant. The band between
# the two thresholds is DROPPED (label -1): ambiguous frames are worse than
# fewer frames, and this band is where ~half of all label noise lives.
EAR_CLOSED = 0.16
EAR_OPEN = 0.22

# --- quality gates -----------------------------------------------------------
MIN_IOD_PX = 20.0          # below this even the teacher is unreliable
MIN_SHARPNESS = 8.0        # laplacian variance of the 32x32 patch
LUMA_MIN = 25.0
LUMA_MAX = 235.0
CLIP_MAX = 0.40            # fraction of pixels at 0/255

# --- manifest schema ---------------------------------------------------------
MANIFEST_COLUMNS = [
    "sample_id",
    "source",
    "frame_idx",
    "t_sec",
    "eye",
    "subject",
    "split",          # train/val/test, or empty when a manifest is eval-only
    "condition",
    "glasses",
    "label",          # 1 = closed, 0 = open, -1 = uncertain
    "ear",
    "iod_px",
    "fit_scale",      # uniform rescale applied to simulate the device IOD (1 = untouched)
    "pitch_proxy",
    "yaw_proxy",
    "roll_deg",
    "box_x",
    "box_y",
    "box_side",
    "sharpness",
    "luma_mean",
    "luma_std",
    "clip_frac",
    "patch_path",
]


def ensure_dirs() -> None:
    for p in (DATA / "raw", DATA / "crops", DATA / "models"):
        p.mkdir(parents=True, exist_ok=True)
