#pragma once

#include <cstddef>
#include <cstdint>

#include "dl_image_define.hpp"

namespace cam {

struct Config {
    int xclk_hz = 20000000; ///< 20 MHz measured: 11 fps at VGA, grab wait ~1 ms, heap stable.
    int jpeg_quality = 12;
    int fb_count = 3;  ///< 3 buffers + GRAB_LATEST keeps latency near one frame time.
    bool vflip = true; ///< OV5640 on this module is mounted upside down.
    /// AEC target offset, the OV5640's `ae_level` (-2..+5). 0 is the sensor
    /// default (target 55/255). The AEC meters the whole frame, so a subject in
    /// front of a lit wall sits several stops down and the *eyes* end up too
    /// dark to classify (dark1.log: eyeR mean 5-20 with img 130). Raising the
    /// target lifts the whole image; the wall clips first, which costs nothing
    /// here because no measurement is taken on it. Automatic exposure stays
    /// automatic - this is a target, not a fixed exposure.
    int ae_level = 0;
    /// Multiply the sensor's frame time (VTS) by this factor, 0 = leave it.
    ///
    /// The OV5640's AEC can never use more exposure than one frame period: with
    /// VTS 984 at 640x480 the cap is ~1/30 s, and a backlit face in a normally
    /// lit room hit that cap (aec 885/984, gain 16x) with the eye patch at luma
    /// 20/255 - the sensor was out of light, not out of settings. The loop only
    /// consumes ~8 frames/s (decode 56 ms + detect 76 ms), so a camera that
    /// delivers 10 instead of 30 costs nothing and gives the AEC 3x the
    /// integration time. Exposure stays automatic and short whenever the scene
    /// is bright; only the ceiling moves.
    int vts_scale = 0;
};

/// Initialise the DVP camera in JPEG mode at VGA (640x480).
bool init(const Config &cfg = {});

/// Grab the newest frame, decode it to RGB888, return the driver buffer
/// immediately. The returned image owns heap_caps memory; call free_img().
///
/// The caller must NOT hold a camera_fb_t across inference or network I/O:
/// the DVP DMA engine needs the buffer back within a frame period.
bool grab_rgb888(dl::image::img_t &out, uint32_t *jpeg_bytes = nullptr,
                 uint32_t *wait_ms = nullptr, uint32_t *decode_ms = nullptr);

/// Raw exposure/gain state, read straight from the sensor over SCCB.
///
/// Why this exists: a capture showed eye brightness rising by 2x on a still
/// subject (whole-frame mean 84..224, eye patch correlated at r = 0.995) and the
/// open question was whether the OV5640's own AEC was hunting - which would make
/// OCEC's verdict track the camera instead of the lids. These registers answer
/// it: the trace had `aec=885 g=5` constant for the whole run, so the loop was
/// steady and the light really did change. Nothing writes them; they are only
/// logged, because freezing exposure would break as soon as the room changes.
struct SensorState {
    bool ok = false;
    int aec = -1;      ///< exposure, 1/16 line units (0x3500..0x3502)
    int gain = -1;     ///< analogue gain, 0..64 (0x350a..0x350b)
    int aec_auto = -1; ///< 1 while automatic exposure is running
    int agc_auto = -1; ///< 1 while automatic gain is running
    int vts = -1;      ///< total lines per frame (0x380e/0x380f)
    /// AWB gains, 0x400 = 1.0 (0x3400 R, 0x3402 G, 0x3404 B). A blue gain well
    /// under 1.0 is the AWB taking blue out of the scene, which is what a
    /// green-looking wall + white shirt turned out to be on this bench.
    int wb_r = -1;
    int wb_g = -1;
    int wb_b = -1;
    /// AEC target band (0x3a0f high / 0x3a10 low): level 0 is 55/255.
    int ae_hi = -1;
    int ae_lo = -1;
    /// One line time in microseconds, from the frame period measured at init.
    /// Exposure in milliseconds is `aec * line_us / 1000`, which is the only
    /// form in which "the sensor is out of light" can be told apart from "the
    /// sensor is not allowed to take more".
    float line_us = 0.0f;
    /// Exposure step covering one mains period (0 = not measured). A `aec` that
    /// is not a multiple of it is a frame with rolling-shutter banding.
    int mains_lines = 0;
};

bool sensor_state(SensorState &st);

/// Take exposure and gain away from the sensor's own AEC/AGC, so the caller can
/// drive them. The OV5640 meters the whole frame; a subject in front of a lit
/// wall pins the AEC at the wall's target and leaves the eyes 2-3 stops down
/// (measured: wall clipped at p99 254, eye patch mean 16-20). There is no
/// register that moves the AEC target onto the face, so the loop has to.
bool take_exposure_control();

/// Drive exposure (1/16 line units, clamped to VTS) and gain (1..64). Only
/// valid after take_exposure_control().
bool set_exposure(int aec, int gain);

/// Hand exposure back to the sensor; used when no face has been seen for a
/// while, so an empty bench is not left at the last subject's exposure.
bool release_exposure();

/// Exposure ceiling in the sensor's units: total lines per frame (VTS). Exposure
/// can never exceed it, which is why the frame time is stretched in init().
int max_exposure();

void free_img(dl::image::img_t &img);

/// Optional hook receiving each frame's JPEG, called before the driver buffer
/// is returned. Used by the `/snapshot` and `/stream` preview endpoints; the
/// callback must not block.
void set_frame_sink(void (*fn)(const uint8_t *jpeg, size_t len));

/// Start retaining a copy of every JPEG (PSRAM). Bring-up only: used together
/// with dump_kept_jpeg() so the frame behind an eye dump can be inspected.
void keep_frame(bool on);

/// Print the retained JPEG as base64 (JPGDUMP_BEGIN <len> ... JPGDUMP_END).
/// Blocks on the UART; call once per diagnostic, never per frame.
void dump_kept_jpeg();

void deinit();

} // namespace cam
