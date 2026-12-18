#pragma once

#include <cstddef>
#include <cstdint>

/// Per-frame overlay for the desktop preview: the geometry the frame loop
/// already computed for the exact JPEG a client fetched from `GET /frame`.
///
/// Why a fixed binary block instead of JSON: the block is paired with one
/// JPEG, so a magic + version + fixed size is enough to validate it, and the
/// device only has to memcpy it. Every field is a fixed-width little-endian
/// integer (both the ESP32-S3 and the x64 desktop are little-endian); the
/// offsets are asserted below and mirrored in `docs/protocol.md` and
/// `desktop/core/OverlayData.cs`. A field is meaningful only when its flag is
/// set in `flags`; the block is otherwise all zeroes.
///
/// Pixel coordinates are in the JPEG's own space (the frame the detector saw),
/// so a client only has to scale them to the window. They are deliberately not
/// normalised: at 640x480 an int16 has room to spare and the PNG-style 0..1
/// float would need a magnitude convention for every field.
constexpr uint16_t PREVIEW_OVERLAY_MAGIC = 0x0A7D;
constexpr uint8_t PREVIEW_OVERLAY_VERSION = 1;
constexpr size_t PREVIEW_OVERLAY_BYTES = 360;

enum PreviewOverlayFlags : uint8_t {
    OV_FACE = 1 << 0, ///< face[4], kp[10]
    OV_EYES = 1 << 1, ///< eye_l[4], eye_r[4], p_eye[2]
    OV_LM68 = 1 << 2, ///< lm[136], lm_n, lm_age
    OV_POSE = 1 << 3, ///< axis[8], ang[3]
};

struct PreviewOverlay {
    uint16_t magic;   ///< PREVIEW_OVERLAY_MAGIC
    uint8_t version;  ///< PREVIEW_OVERLAY_VERSION
    uint8_t flags;    ///< PreviewOverlayFlags
    uint32_t frame;   ///< loop frame counter of the frame this describes
    uint32_t up_ms;   ///< millis() when the frame was committed
    uint16_t img_w;   ///< JPEG width
    uint16_t img_h;   ///< JPEG height
    int16_t face[4];  ///< detector box x0,y0,x1,y1
    int16_t kp[10];   ///< MNP 5 keypoints, x,y interleaved
    int16_t eye_l[4]; ///< left crop the classifier actually read
    int16_t eye_r[4]; ///< right crop
    /// Nose-tip pixel position then the three axis tips (X right, Y down,
    /// Z away), projected with the solved pose. The 50 mm axis length is
    /// arbitrary: the focal length is approximate, so the tripod's *length*
    /// is not a measurement, only its direction.
    int16_t axis[8];
    int16_t ang[3];   ///< pitch, yaw, roll in 0.1 degrees
    int16_t p_eye[2]; ///< closed probability * 1000, -1 when not classified
    uint8_t lm_n;     ///< 68 when OV_LM68, else 0
    uint8_t lm_age;   ///< age of the landmarks in 20 ms units, 255 = none
    int16_t lm[136];  ///< 68 iBUG points, x,y interleaved
};

static_assert(sizeof(PreviewOverlay) == PREVIEW_OVERLAY_BYTES,
              "preview overlay layout changed; update the desktop parser and docs/protocol.md");
static_assert(offsetof(PreviewOverlay, magic) == 0, "overlay layout");
static_assert(offsetof(PreviewOverlay, frame) == 4, "overlay layout");
static_assert(offsetof(PreviewOverlay, img_w) == 12, "overlay layout");
static_assert(offsetof(PreviewOverlay, face) == 16, "overlay layout");
static_assert(offsetof(PreviewOverlay, eye_l) == 44, "overlay layout");
static_assert(offsetof(PreviewOverlay, axis) == 60, "overlay layout");
static_assert(offsetof(PreviewOverlay, ang) == 76, "overlay layout");
static_assert(offsetof(PreviewOverlay, p_eye) == 82, "overlay layout");
static_assert(offsetof(PreviewOverlay, lm_age) == 87, "overlay layout");
static_assert(offsetof(PreviewOverlay, lm) == 88, "overlay layout");
