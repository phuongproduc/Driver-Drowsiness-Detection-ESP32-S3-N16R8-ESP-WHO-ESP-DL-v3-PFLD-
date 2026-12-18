#include "pnp.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

//: The six stable iBUG indices, in the same order as `kModel`.
constexpr int kIdx[6] = {30, 8, 36, 45, 48, 54};

//: Generic face, millimetres, +X right, +Y **down**, +Z away from the camera.
/// Y is down on purpose: with that convention an upright, frontal face is
/// R ~= I, so "pitch" is a small angle and does not sit next to a 180 degree
/// ambiguity the way an OpenCV-style +Y-up model does.
///
/// The z column is the part that is easy to get wrong, and it *was* wrong here.
/// +Z is away from the camera, so a face seen from the front has its nose tip
/// closest to the lens, i.e. at the smallest z: eyes, mouth and chin are
/// **behind** it and must be positive. With the sign inverted the six points
/// form a concave mask instead of a convex face, and on real frames the fit
/// then lands on a mirrored pose: measured over 561 frames, r = -0.93 against
/// the teacher and MAE 8.4 deg, versus r = +0.92 and MAE 1.7 deg with the
/// ordering below. The synthetic test cannot catch this, because it projects
/// *the same table*, so it un-projects consistently either way; that is why
/// `pnp_test.cpp` now asserts the depth ordering itself.
constexpr double kModel[6][3] = {
    {0.0, 0.0, 0.0},         // 30 nose tip, nearest the camera
    {0.0, 63.6, 12.5},       // 8  chin, behind the nose tip
    {-43.3, -32.7, 26.0},    // 36 right eye, outer corner (image left)
    {43.3, -32.7, 26.0},     // 45 left eye, outer corner (image right)
    {-28.9, 28.9, 24.1},     // 48 mouth corner, image left
    {28.9, 28.9, 24.1},      // 54 mouth corner, image right
};

constexpr int N = 6;   // parameters: rvec(3) + tvec(3)
constexpr int M = 12;  // residuals: 6 points x (u, v)
constexpr int ITER = 30;

inline double deg(double rad) { return rad * 57.29577951308232; }

/// Rodrigues: rotation vector -> 3x3 row-major matrix.
void rvec_to_mat(const double r[N], double R[9])
{
    const double th = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
    if (th < 1e-12) {
        R[0] = 1.0; R[1] = 0.0; R[2] = 0.0;
        R[3] = 0.0; R[4] = 1.0; R[5] = 0.0;
        R[6] = 0.0; R[7] = 0.0; R[8] = 1.0;
        return;
    }
    const double kx = r[0] / th, ky = r[1] / th, kz = r[2] / th;
    const double c = std::cos(th), s = std::sin(th), v = 1.0 - c;
    R[0] = c + kx * kx * v;
    R[1] = kx * ky * v - kz * s;
    R[2] = kx * kz * v + ky * s;
    R[3] = ky * kx * v + kz * s;
    R[4] = c + ky * ky * v;
    R[5] = ky * kz * v - kx * s;
    R[6] = kz * kx * v - ky * s;
    R[7] = kz * ky * v + kx * s;
    R[8] = c + kz * kz * v;
}

/// Project the six model points with the six parameters.
bool project(const double p[N], const double uv[6][2], double f, double cx, double cy, double out[M])
{
    double R[9];
    rvec_to_mat(p, R);
    const double tx = p[3], ty = p[4], tz = p[5];
    if (tz <= 1e-6) {
        return false;
    }
    for (int i = 0; i < N; ++i) {
        const double x = kModel[i][0], y = kModel[i][1], z = kModel[i][2];
        const double X = R[0] * x + R[1] * y + R[2] * z + tx;
        const double Y = R[3] * x + R[4] * y + R[5] * z + ty;
        const double Z = R[6] * x + R[7] * y + R[8] * z + tz;
        if (Z <= 1e-6) {
            return false;
        }
        out[i * 2] = f * X / Z + cx - uv[i][0];
        out[i * 2 + 1] = f * Y / Z + cy - uv[i][1];
    }
    return true;
}

double sum_sq(const double r[M])
{
    double s = 0.0;
    for (int i = 0; i < M; ++i) {
        s += r[i] * r[i];
    }
    return s;
}

/// Solve A x = b in place, 6x6, partial pivoting. False if singular.
bool solve6(double A[N][N], double b[N], double x[N])
{
    for (int col = 0; col < N; ++col) {
        int piv = col;
        for (int r = col + 1; r < N; ++r) {
            if (std::fabs(A[r][col]) > std::fabs(A[piv][col])) {
                piv = r;
            }
        }
        if (std::fabs(A[piv][col]) < 1e-12) {
            return false;
        }
        if (piv != col) {
            for (int c = 0; c < N; ++c) {
                const double t = A[col][c];
                A[col][c] = A[piv][c];
                A[piv][c] = t;
            }
            const double t = b[col];
            b[col] = b[piv];
            b[piv] = t;
        }
        for (int r = col + 1; r < N; ++r) {
            const double m = A[r][col] / A[col][col];
            if (m == 0.0) {
                continue;
            }
            for (int c = col; c < N; ++c) {
                A[r][c] -= m * A[col][c];
            }
            b[r] -= m * b[col];
        }
    }
    for (int r = N - 1; r >= 0; --r) {
        double s = b[r];
        for (int c = r + 1; c < N; ++c) {
            s -= A[r][c] * x[c];
        }
        x[r] = s / A[r][r];
    }
    return true;
}

} // namespace

float pnp_focal_px(int img_w, int img_h, float fov_diag_deg)
{
    if (img_w <= 0 || img_h <= 0) {
        return 0.0f;
    }
    const double diag = std::sqrt((double)img_w * img_w + (double)img_h * img_h);
    const double half = 0.5 * (double)fov_diag_deg * 3.14159265358979 / 180.0;
    if (half <= 0.0 || half >= 1.5) {
        return 0.0f;
    }
    return (float)(0.5 * diag / std::tan(half));
}

HeadPose head_pose_from_68(const float *xy, int n, int img_w, int img_h, float fov_diag_deg)
{
    HeadPose out{};
    if (xy == nullptr || n < 68 || img_w <= 0 || img_h <= 0) {
        return out;
    }
    const float f = pnp_focal_px(img_w, img_h, fov_diag_deg);
    if (f <= 1.0f) {
        return out;
    }

    double uv[6][2];
    for (int i = 0; i < 6; ++i) {
        const float u = xy[kIdx[i] * 2];
        const float v = xy[kIdx[i] * 2 + 1];
        if (!std::isfinite(u) || !std::isfinite(v)) {
            return out;
        }
        uv[i][0] = u;
        uv[i][1] = v;
    }

    // Initial guess from the measured inter-ocular distance: a face at
    // distance d projects the model's 86.6 mm IOD to f * 86.6 / d pixels.
    const double iod_px = std::hypot(uv[3][0] - uv[2][0], uv[3][1] - uv[2][1]);
    if (iod_px < 4.0) {
        return out;
    }
    const double d = (double)f * 86.6 / iod_px;
    const double cx = img_w * 0.5, cy = img_h * 0.5;

    double p[N] = {0.0, 0.0, 0.0,
                   (uv[0][0] - cx) * d / f, (uv[0][1] - cy) * d / f, d};
    double r[M];
    if (!project(p, uv, f, cx, cy, r)) {
        return out;
    }
    double err = sum_sq(r);

    const double h = 1e-6;
    for (int it = 0; it < ITER; ++it) {
        // Numeric Jacobian: 6 projections per parameter, 36 per iteration.
        double J[M][N];
        for (int k = 0; k < N; ++k) {
            double q[N];
            std::memcpy(q, p, sizeof(q));
            q[k] += h * (std::fabs(p[k]) > 1.0 ? std::fabs(p[k]) : 1.0);
            double rp[M];
            if (!project(q, uv, f, cx, cy, rp)) {
                return out;
            }
            const double inv = 1.0 / (q[k] - p[k]);
            for (int i = 0; i < M; ++i) {
                J[i][k] = (rp[i] - r[i]) * inv;
            }
        }

        double A[N][N];
        double b[N];
        for (int a = 0; a < N; ++a) {
            for (int c = 0; c < N; ++c) {
                double s = 0.0;
                for (int i = 0; i < M; ++i) {
                    s += J[i][a] * J[i][c];
                }
                A[a][c] = s + (a == c ? 1e-6 : 0.0);
            }
            double s = 0.0;
            for (int i = 0; i < M; ++i) {
                s += J[i][a] * r[i];
            }
            b[a] = -s;
        }
        double dp[N];
        if (!solve6(A, b, dp)) {
            return out;
        }

        // Damped update: accept only if the residual did not grow.
        double cand[N];
        for (int k = 0; k < N; ++k) {
            cand[k] = p[k] + dp[k];
        }
        double rc[M];
        if (!project(cand, uv, f, cx, cy, rc)) {
            return out;
        }
        const double e2 = sum_sq(rc);
        if (!(e2 <= err)) {
            break;
        }
        const double gain = err - e2;
        std::memcpy(p, cand, sizeof(p));
        std::memcpy(r, rc, sizeof(r));
        err = e2;
        if (gain < 1e-12) {
            break;
        }
    }

    // Health check: a 6-point fit that cannot get under a couple of pixels is
    // not a face in the expected geometry, so it must not produce an angle the
    // nod rule would act on.
    const double rms = std::sqrt(err / M);
    double R[9];
    rvec_to_mat(p, R);
    out.reproj_px = (float)rms;

    // Axis tips for the preview. Projected from the solved pose, in the same
    // model frame as kModel, so the client never has to re-derive a rotation
    // convention from three Euler angles. The origin is the nose tip (the one
    // point at the rotation centre), and each tip is 50 mm along one axis;
    // f is approximate, so the lengths only look plausible at this distance.
    {
        const double L = 50.0;
        const double tx = p[3], ty = p[4], tz = p[5];
        auto to_px = [&](double x, double y, double z, float *px) -> bool {
            const double X = R[0] * x + R[1] * y + R[2] * z + tx;
            const double Y = R[3] * x + R[4] * y + R[5] * z + ty;
            const double Z = R[6] * x + R[7] * y + R[8] * z + tz;
            if (Z <= 1e-6) {
                return false;
            }
            px[0] = (float)(f * X / Z + cx);
            px[1] = (float)(f * Y / Z + cy);
            return true;
        };
        if (!to_px(0.0, 0.0, 0.0, &out.axis_px[0]) ||
            !to_px(L, 0.0, 0.0, &out.axis_px[2]) ||
            !to_px(0.0, L, 0.0, &out.axis_px[4]) ||
            !to_px(0.0, 0.0, L, &out.axis_px[6])) {
            out.axis_px[0] = out.axis_px[1] = -1.0f;
        }
    }
    out.pitch_deg = (float)deg(std::atan2(R[7], R[8]));
    out.yaw_deg = (float)deg(std::atan2(R[2], R[8]));
    out.roll_deg = (float)deg(std::atan2(R[3], R[0]));
    // A low residual is not enough on its own. The six points are nearly
    // coplanar, so the model admits a mirrored solution that re-projects almost
    // as well; with the depth ordering corrected it no longer wins on real
    // frames (0 of 561 were refused by the range gates), but a fit that does
    // land there must publish nothing rather than a branch artefact. The ranges
    // are wide enough for any nod, yaw or shoulder check a detector cares about.
    //
    // The residual gate is *relative to the face size*, not a fixed number of
    // pixels. `pnp_real_check` on the self clips (IOD p50 90 px) measured the
    // good fits at rms p50 2.6-3.6 px and p95 6.2-7.5 px: the generic
    // six-point model is not this subject's face, so the misfit is ~0.03-0.08
    // IOD no matter how far away the face is. A fixed 4 px gate therefore threw
    // away the top 11-15 % of good frames at the calibration distance, and
    // *every* frame once the camera moved closer and IOD reached 110-128 px -
    // which silently disarmed the eye-visibility gate in app_main exactly when
    // the camera was raised to eye level. 0.075 IOD is the measured p95.
    const float e0x = xy[2 * 36], e0y = xy[2 * 36 + 1];
    const float e1x = xy[2 * 45], e1y = xy[2 * 45 + 1];
    const float iod = std::sqrt((e1x - e0x) * (e1x - e0x) + (e1y - e0y) * (e1y - e0y));
    const float rms_limit = std::max(4.0f, 0.075f * iod);
    out.ok = rms < rms_limit &&
             std::fabs(out.pitch_deg) <= PNP_MAX_PITCH_DEG &&
             std::fabs(out.yaw_deg) <= PNP_MAX_YAW_DEG &&
             std::fabs(out.roll_deg) <= PNP_MAX_ROLL_DEG;
    return out;
}
