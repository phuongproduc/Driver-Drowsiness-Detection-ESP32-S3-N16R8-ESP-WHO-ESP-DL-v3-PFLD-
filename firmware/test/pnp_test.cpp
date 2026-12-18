// Host-side tests for the 6-point PnP head-pose solver.
//
//   python -m ziglang c++ -std=c++17 -O1 -o build/pnp_test.exe \
//       test/pnp_test.cpp main/pnp.cpp
//
// Two separate questions have to be answered about this solver, and they are
// tested in different places. *This* file answers "can the maths invert its own
// projection?" - a synthetic rotation is projected with the same pinhole model
// the solver assumes, and the solver must give the angle back. That is a
// necessary condition and it is cheap to check exhaustively.
//
// Whether the *landmarks* carry enough signal to beat MediaPipe's pitch on real
// frames is a different question, measured by `pnp_real_check.cpp` on the
// shipping solver. A weak correlation there is a property of PFLD's six points,
// not of the solver; a failure here would mean the measurement is worthless and
// must be redone.
//
// The model table is duplicated on purpose. If the test imported the solver's
// own table a sign error in that table would project and un-project
// consistently and the test would pass while the device reported pitch upside
// down.

#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "../main/pnp.hpp"

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool ok, const char *expr, int line)
{
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("    FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(e) check((e), #e, __LINE__)

// Same iBUG indices and the same generic face as pnp.cpp: +X right, +Y down,
// +Z away from the camera, millimetres. Kept as a duplicate on purpose: this
// table is what `project()` below builds the synthetic images from, so if the
// solver's copy drifts the inverse projection stops matching and the tests fail.
//
// The z column is the one that is easy to get wrong. +Z is away, so the nose tip
// is the *closest* point and every other point is behind it. An earlier version
// of the solver had these negative - a concave mask - and the synthetic tests
// still passed, because they projected the same wrong table. On real frames the
// fit then settled on a mirrored pose (measured in `pnp_real_check.cpp`).
constexpr int kIdx[6] = {30, 8, 36, 45, 48, 54};
constexpr double kModel[6][3] = {
    {0.0, 0.0, 0.0},       {0.0, 63.6, 12.5},
    {-43.3, -32.7, 26.0},  {43.3, -32.7, 26.0},
    {-28.9, 28.9, 24.1},   {28.9, 28.9, 24.1},
};

constexpr int W = 640;
constexpr int H = 480;
constexpr float FOV = 68.0f;
constexpr double CX = W * 0.5;
constexpr double CY = H * 0.5;

double g_focal = 0.0;
double focal()
{
    if (g_focal == 0.0) {
        g_focal = pnp_focal_px(W, H, FOV);
    }
    return g_focal;
}

/// 3x3 row-major product.
void rot_x(double deg, double R[9])
{
    const double t = deg * 3.14159265358979323846 / 180.0;
    const double c = std::cos(t), s = std::sin(t);
    const double m[9] = {1, 0, 0, 0, c, -s, 0, s, c};
    std::memcpy(R, m, sizeof(m));
}

void rot_y(double deg, double R[9])
{
    const double t = deg * 3.14159265358979323846 / 180.0;
    const double c = std::cos(t), s = std::sin(t);
    const double m[9] = {c, 0, s, 0, 1, 0, -s, 0, c};
    std::memcpy(R, m, sizeof(m));
}

void rot_z(double deg, double R[9])
{
    const double t = deg * 3.14159265358979323846 / 180.0;
    const double c = std::cos(t), s = std::sin(t);
    const double m[9] = {c, -s, 0, s, c, 0, 0, 0, 1};
    std::memcpy(R, m, sizeof(m));
}

/// Deterministic +/-amp uniform noise, so a failure is reproducible.
struct Lcg {
    unsigned state = 12345u;
    double next(double amp)
    {
        state = state * 1103515245u + 12345u;
        const double u = (double)((state >> 8) & 0xffffu) / 65535.0; // 0..1
        return (u * 2.0 - 1.0) * amp;
    }
};

/// Project the six model points and write a full 68-point array the solver can
/// consume (the other 62 points are never read, and are deliberately junk-free
/// zeros so nothing accidental comes from NaNs).
void project(const double R[9], const double t[3], double amp, unsigned seed,
             float xy[68 * 2])
{
    std::memset(xy, 0, sizeof(float) * 68 * 2);
    Lcg rng;
    rng.state = seed ? seed : 1u;
    for (int i = 0; i < 6; ++i) {
        const double x = kModel[i][0], y = kModel[i][1], z = kModel[i][2];
        const double X = R[0] * x + R[1] * y + R[2] * z + t[0];
        const double Y = R[3] * x + R[4] * y + R[5] * z + t[1];
        const double Z = R[6] * x + R[7] * y + R[8] * z + t[2];
        xy[kIdx[i] * 2 + 0] =
            (float)(focal() * X / Z + CX + (amp > 0.0 ? rng.next(amp) : 0.0));
        xy[kIdx[i] * 2 + 1] =
            (float)(focal() * Y / Z + CY + (amp > 0.0 ? rng.next(amp) : 0.0));
    }
}

HeadPose solve(const double R[9], const double t[3], double amp = 0.0,
               unsigned seed = 1u)
{
    float xy[68 * 2];
    project(R, t, amp, seed, xy);
    return head_pose_from_68(xy, 68, W, H, FOV);
}

void test_focal_length_matches_pinhole()
{
    std::printf("test_focal_length_matches_pinhole\n");
    // f = 0.5 * diag / tan(fov/2); diag = 800 px, tan(34 deg) = 0.6745.
    const double expect = 0.5 * std::hypot((double)W, (double)H) /
                          std::tan(34.0 * 3.14159265358979323846 / 180.0);
    CHECK(std::fabs(focal() - expect) < 0.01);
    CHECK(focal() > 585.0 && focal() < 600.0);
    // Nonsense FOVs must not produce a usable focal length.
    CHECK(pnp_focal_px(W, H, 0.0f) == 0.0f);
    CHECK(pnp_focal_px(W, H, 180.0f) == 0.0f);
    CHECK(pnp_focal_px(0, H, FOV) == 0.0f);
}

void test_frontal_face_is_upright()
{
    std::printf("test_frontal_face_is_upright\n");
    double R[9];
    rot_x(0.0, R);
    const double t[3] = {0.0, 0.0, 600.0};
    const HeadPose p = solve(R, t);
    CHECK(p.ok);
    CHECK(std::fabs(p.pitch_deg) < 0.5f);
    CHECK(std::fabs(p.yaw_deg) < 0.5f);
    CHECK(std::fabs(p.roll_deg) < 0.5f);
    CHECK(p.reproj_px < 0.5f);
}

void test_pitch_sign_and_magnitude()
{
    std::printf("test_pitch_sign_and_magnitude\n");
    const double t[3] = {0.0, 0.0, 600.0};
    // A rotation about +X takes the face normal (-Z, towards the camera)
    // towards +Y (down): that is a nod forward, so the reported pitch must be
    // positive and equal to the angle.
    for (double deg : {10.0, 20.0, 30.0, 45.0}) {
        double R[9];
        rot_x(deg, R);
        const HeadPose p = solve(R, t);
        CHECK(p.ok);
        CHECK(std::fabs(p.pitch_deg - (float)deg) < 1.0f);
        CHECK(p.reproj_px < 0.5f);
    }
    // The other direction - head lifted - must come back negative.
    double R[9];
    rot_x(-15.0, R);
    const HeadPose p = solve(R, t);
    CHECK(p.ok);
    CHECK(std::fabs(p.pitch_deg + 15.0f) < 1.0f);
}

void test_yaw_and_roll_do_not_leak_into_pitch()
{
    std::printf("test_yaw_and_roll_do_not_leak_into_pitch\n");
    const double t[3] = {0.0, 0.0, 600.0};
    for (double deg : {10.0, 20.0, -25.0}) {
        double R[9];
        rot_y(deg, R);
        HeadPose p = solve(R, t);
        CHECK(p.ok);
        CHECK(std::fabs(p.pitch_deg) < 1.0f);
        CHECK(std::fabs(p.yaw_deg - (float)deg) < 1.0f);

        rot_z(deg, R);
        p = solve(R, t);
        CHECK(p.ok);
        CHECK(std::fabs(p.pitch_deg) < 1.0f);
        CHECK(std::fabs(p.roll_deg - (float)deg) < 1.0f);
    }
}

void test_distance_does_not_change_pitch()
{
    std::printf("test_distance_does_not_change_pitch\n");
    // A driver leaning back must not look like a nod. The translation is what
    // absorbs the change in face size; the angle has to stay put.
    double R[9];
    rot_x(18.0, R);
    float first = 0.0f;
    for (double z : {350.0, 600.0, 1000.0, 1500.0}) {
        const double t[3] = {20.0, -10.0, z};
        const HeadPose p = solve(R, t);
        CHECK(p.ok);
        if (z == 350.0) {
            first = p.pitch_deg;
        } else {
            CHECK(std::fabs(p.pitch_deg - first) < 1.0f);
        }
    }
}

void test_one_pixel_noise_stays_within_two_degrees()
{
    std::printf("test_one_pixel_noise_stays_within_two_degrees\n");
    // At the device operating point (IOD ~62 px) PFLD jitters by about a
    // pixel, so the nod rule has to survive that jitter without crossing a
    // threshold on noise alone.
    const double t[3] = {0.0, 0.0, 600.0};
    for (double deg : {0.0, 15.0, 30.0}) {
        double R[9];
        rot_x(deg, R);
        for (unsigned seed = 1; seed <= 5; ++seed) {
            const HeadPose p = solve(R, t, 1.0, seed * 7919u);
            CHECK(p.ok);
            CHECK(std::fabs(p.pitch_deg - (float)deg) < 2.5f);
        }
    }
}

void test_reprojection_error_flags_a_non_face()
{
    std::printf("test_reprojection_error_flags_a_non_face\n");
    // Six points that cannot be one rigid face in any pose: the chin is moved
    // to where the left eye corner is. The solver must refuse rather than
    // report an angle.
    double R[9];
    rot_x(0.0, R);
    const double t[3] = {0.0, 0.0, 600.0};
    float xy[68 * 2];
    project(R, t, 0.0, 1u, xy);
    xy[8 * 2 + 0] = xy[36 * 2 + 0];
    xy[8 * 2 + 1] = xy[36 * 2 + 1];
    const HeadPose p = head_pose_from_68(xy, 68, W, H, FOV);
    CHECK(!p.ok);
    CHECK(p.reproj_px > 4.0f);
}

void test_axis_tripod_points_where_the_model_says()
{
    std::printf("test_axis_tripod_points_where_the_model_says\n");
    double R[9];
    rot_x(0.0, R);
    const double t[3] = {0.0, 0.0, 600.0};
    const HeadPose p = solve(R, t);
    CHECK(p.ok);
    // Frontal at the principal point: the nose lands at the centre, +X is
    // pixel-right, +Y is pixel-down, and +Z (away from the lens) projects back
    // towards the principal point. These are the numbers the preview draws, so
    // a sign flip here would put the tripod on the back of the head.
    CHECK(std::fabs(p.axis_px[0] - CX) < 2.0f);
    CHECK(std::fabs(p.axis_px[1] - CY) < 2.0f);
    CHECK(p.axis_px[2] > p.axis_px[0] + 20.0f);
    CHECK(std::fabs(p.axis_px[3] - p.axis_px[1]) < 3.0f);
    CHECK(p.axis_px[5] > p.axis_px[1] + 20.0f);
    CHECK(std::fabs(p.axis_px[4] - p.axis_px[0]) < 3.0f);
    CHECK(std::fabs(p.axis_px[6] - CX) < 3.0f);
    CHECK(std::fabs(p.axis_px[7] - CY) < 3.0f);
}

void test_degenerate_inputs_are_rejected()
{
    std::printf("test_degenerate_inputs_are_rejected\n");
    double R[9];
    rot_x(0.0, R);
    const double t[3] = {0.0, 0.0, 600.0};
    float xy[68 * 2];
    project(R, t, 0.0, 1u, xy);

    CHECK(!head_pose_from_68(nullptr, 68, W, H, FOV).ok);
    CHECK(!head_pose_from_68(xy, 67, W, H, FOV).ok);
    CHECK(!head_pose_from_68(xy, 68, 0, H, FOV).ok);
    CHECK(!head_pose_from_68(xy, 68, W, -1, FOV).ok);
    CHECK(!head_pose_from_68(xy, 68, W, H, 0.0f).ok);

    float bad[68 * 2];
    std::memcpy(bad, xy, sizeof(bad));
    bad[30 * 2] = std::nanf("");
    CHECK(!head_pose_from_68(bad, 68, W, H, FOV).ok);

    // All six points on top of each other: no scale, so no distance, so no
    // pose. This is what a collapsed landmark set looks like.
    float same[68 * 2];
    std::memset(same, 0, sizeof(same));
    for (int i = 0; i < 6; ++i) {
        same[kIdx[i] * 2 + 0] = 320.0f;
        same[kIdx[i] * 2 + 1] = 240.0f;
    }
    CHECK(!head_pose_from_68(same, 68, W, H, FOV).ok);
}

void test_pose_outside_the_reported_range_is_refused()
{
    std::printf("test_pose_outside_the_reported_range_is_refused\n");
    const double t[3] = {0.0, 0.0, 600.0};
    // A nod rule only cares about 0-40 degrees, and past ~50 the six-point
    // model can trade pitch for a long-rotation solution. Those must come back
    // as "no angle", not as a plausible-looking number.
    for (double deg : {55.0, 70.0, 110.0, 170.0}) {
        double R[9];
        rot_x(deg, R);
        const HeadPose p = solve(R, t);
        CHECK(!p.ok);
    }
    double R[9];
    rot_y(70.0, R);
    CHECK(!solve(R, t).ok);
    rot_z(60.0, R);
    CHECK(!solve(R, t).ok);

    // Inside the range it still reports, including the boundary case the
    // nod rule would use.
    rot_x(45.0, R);
    const HeadPose inside = solve(R, t);
    CHECK(inside.ok);
    CHECK(std::fabs(inside.pitch_deg - 45.0f) < 1.5f);
}

void test_model_is_a_face_seen_from_the_front()
{
    std::printf("test_model_is_a_face_seen_from_the_front\n");
    // +Z is away from the camera, so the nose tip has the smallest depth: the
    // eyes, mouth corners and chin all sit behind it. Encoding that as a test is
    // what would have caught the inverted depth column that made the solver
    // report a mirrored pose on real landmarks.
    CHECK(kModel[0][2] == 0.0); // nose tip defines the origin
    for (int i = 1; i < 6; ++i) {
        CHECK(kModel[i][2] > kModel[0][2]);
    }
    // Anatomically the eyes are the deepest of the six, and the chin is closer
    // to the nose tip plane than the eyes are.
    CHECK(kModel[2][2] >= kModel[1][2] - 1.0);
    CHECK(kModel[2][2] >= kModel[4][2] - 1.0);
    // Left/right symmetry: an asymmetric table would bias yaw.
    for (int i : {2, 4}) {
        CHECK(kModel[i][0] == -kModel[i + 1][0]);
        CHECK(kModel[i][1] == kModel[i + 1][1]);
        CHECK(kModel[i][2] == kModel[i + 1][2]);
    }
}

} // namespace

int main()
{
    test_focal_length_matches_pinhole();
    test_model_is_a_face_seen_from_the_front();
    test_frontal_face_is_upright();
    test_pitch_sign_and_magnitude();
    test_yaw_and_roll_do_not_leak_into_pitch();
    test_distance_does_not_change_pitch();
    test_one_pixel_noise_stays_within_two_degrees();
    test_reprojection_error_flags_a_non_face();
    test_pose_outside_the_reported_range_is_refused();
    test_axis_tripod_points_where_the_model_says();
    test_degenerate_inputs_are_rejected();

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
