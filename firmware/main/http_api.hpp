#pragma once

#include <cstddef>
#include <cstdint>

#include "preview_overlay.hpp"

/// Local HTTP endpoints for the demo UI: `/` (page + live preview),
/// `/api/status` (JSON), `/api/ack` (silence the alarm, like the physical
/// button), `/snapshot` (one JPEG), `/stream` (MJPEG) and `/frame` (one JPEG
/// preceded by its PreviewOverlay, for the desktop camera tab).
///
/// The preview copies the JPEG the detector just decoded, once per frame, into
/// one of two PSRAM buffers. The copy is ~20 KB (well under 1 ms) and the frame
/// loop never waits for a slow HTTP client: publishing is best-effort and the
/// request handlers work from their own copy.
///
/// Two-step publication: `publish_frame` stages the JPEG at grab time (that is
/// the only moment the driver buffer is alive), and `commit_frame` attaches the
/// geometry after detection and makes the pair visible. A staged frame is never
/// served, so `/frame` always describes the exact pixels it returns.
namespace http_api {

/// What the main loop publishes for the status page. Kept as a plain struct so
/// the JSON formatting has no dependency on the monitor types.
struct View {
    uint32_t uptime_ms = 0;
    uint32_t frames = 0;
    float fps = 0.0f;
    uint8_t level = 0;
    uint8_t obs = 0;
    float perclos = 0.0f;
    float coverage = 0.0f;
    float iod = 0.0f;
    float mar = -1.0f;
    float nod = 0.0f;
    bool pose_valid = false;
    uint32_t yawns = 0;
    bool alarm = false;
    uint32_t sounding_ms = 0;
    uint32_t events_pending = 0;
    uint32_t events_dropped = 0;
    uint32_t telemetry_sent = 0;
};

bool start(uint16_t port);

/// Publish a snapshot for `/api/status`. Cheap enough for the 5 Hz path.
void update(const View &v);

/// Consume a remote acknowledge request (POST /api/ack). Returns at most once
/// per request, so holding the page open cannot keep the alarm silenced.
bool take_ack();

/// Stage the newest JPEG for the preview endpoints. Called from the frame loop
/// as soon as the camera buffer exists; never blocks for more than a few
/// hundred microseconds. Staged frames are not served until commit_frame().
void publish_frame(const uint8_t *jpeg, size_t len);

/// Attach this frame's geometry and make the staged JPEG visible. Called once
/// per iteration after detection; when the lock is busy the frame is dropped
/// rather than making the loop wait, exactly like publish_frame().
void commit_frame(const PreviewOverlay &ov);

/// Copy of the newest published JPEG, for the one-shot bring-up dump. The
/// caller owns the buffer and must free it with heap_caps_free().
bool copy_frame(uint8_t **buf, size_t *cap, size_t *len);

} // namespace http_api
