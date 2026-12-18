// Host-side tests for the per-driver threshold calibration.
//
// Build & run (no ESP32 needed):
//   python -m ziglang c++ -std=c++17 -O1 -o firmware/build-host/calibration_test.exe \
//       firmware/test/calibration_test.cpp firmware/main/calibration.cpp
//   firmware/build-host/calibration_test.exe

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../main/calibration.hpp"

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

void check_near(float got, float want, float tol, const char *expr, int line)
{
    ++g_checks;
    if (std::fabs(got - want) > tol) {
        ++g_failures;
        std::printf("    FAIL line %d: %s = %.4f, want %.4f +/- %.4f\n", line, expr, got, want, tol);
    }
}

#define CHECK(e) check((e), #e, __LINE__)
#define CHECK_NEAR(g, w, t) check_near((g), (w), (t), #g " ~= " #w, __LINE__)

// Threshold-selection tests isolate the operating-point maths from the
// separate "must actually help" gate.
calib::Config no_gain_gate()
{
    calib::Config cfg;
    cfg.min_gain = 0.0f;
    return cfg;
}

void add(calib::Sample *s, int &n, float p, bool closed)
{
    s[n++] = calib::Sample{p, static_cast<uint8_t>(closed ? 1 : 0)};
}

void test_separable()
{
    calib::Sample s[calib::kMaxSamples];
    int n = 0;
    for (int i = 0; i < 60; ++i) {
        add(s, n, 0.02f + 0.18f * static_cast<float>(i) / 59.0f, false);
    }
    for (int i = 0; i < 60; ++i) {
        add(s, n, 0.80f + 0.19f * static_cast<float>(i) / 59.0f, true);
    }
    const calib::Result r = calib::fit(s, n, no_gain_gate());
    CHECK(r.valid);
    CHECK_NEAR(r.auc, 1.0f, 1e-4f);
    CHECK(r.threshold >= 0.20f);
    CHECK(r.threshold <= 0.80f);
    CHECK_NEAR(r.closed_recall, 1.0f, 1e-4f);
    CHECK_NEAR(r.fpr, 0.0f, 1e-4f);
}

void test_shifted_operating_point()
{
    calib::Sample s[calib::kMaxSamples];
    int n = 0;
    for (int i = 0; i < 80; ++i) {
        add(s, n, 0.35f + 0.10f * static_cast<float>(i) / 79.0f, false);
    }
    for (int i = 0; i < 80; ++i) {
        add(s, n, 0.55f + 0.10f * static_cast<float>(i) / 79.0f, true);
    }
    const calib::Result r = calib::fit(s, n, no_gain_gate());
    CHECK(r.valid);
    CHECK(r.threshold >= 0.45f);
    CHECK(r.threshold <= 0.65f);
    CHECK_NEAR(r.closed_recall, 1.0f, 1e-4f);
    CHECK_NEAR(r.fpr, 0.0f, 1e-4f);
}

void test_poor_ranking_is_refused()
{
    calib::Sample s[calib::kMaxSamples];
    int n = 0;
    for (int i = 0; i < 60; ++i) {
        const float p = static_cast<float>(i) / 59.0f;
        add(s, n, p, false);
        add(s, n, p, true);
    }
    const calib::Result r = calib::fit(s, n);
    CHECK(!r.valid);
    CHECK(std::strcmp(r.reason, "auc_below_gate") == 0);
}

void test_single_class_is_refused()
{
    calib::Sample s[calib::kMaxSamples];
    int n = 0;
    for (int i = 0; i < 50; ++i) {
        add(s, n, 0.1f, false);
    }
    const calib::Result r = calib::fit(s, n);
    CHECK(!r.valid);
    CHECK(std::strcmp(r.reason, "single_class") == 0);
}

void test_too_few_is_refused()
{
    calib::Sample s[calib::kMaxSamples];
    int n = 0;
    for (int i = 0; i < 9; ++i) {
        add(s, n, 0.1f, false);
        add(s, n, 0.9f, true);
    }
    const calib::Result r = calib::fit(s, n);
    CHECK(!r.valid);
    CHECK(std::strcmp(r.reason, "too_few_samples") == 0);
}

void test_too_few_per_class_is_refused()
{
    // 19 closures among 119 frames: enough total samples, but not enough
    // closures to place the threshold.  The CV audit found this gate catches
    // a calibration that passes on its fit half and then degrades.
    calib::Sample s[calib::kMaxSamples];
    int n = 0;
    for (int i = 0; i < 19; ++i) {
        add(s, n, 0.90f, true);
    }
    for (int i = 0; i < 100; ++i) {
        add(s, n, 0.10f, false);
    }
    const calib::Result r = calib::fit(s, n);
    CHECK(!r.valid);
    CHECK(std::strcmp(r.reason, "too_few_per_class") == 0);
}

void test_minimum_per_class_is_accepted()
{
    calib::Sample s[calib::kMaxSamples];
    int n = 0;
    for (int i = 0; i < 20; ++i) {
        add(s, n, 0.90f, true);
    }
    for (int i = 0; i < 20; ++i) {
        add(s, n, 0.10f, false);
    }
    const calib::Result r = calib::fit(s, n, no_gain_gate());
    CHECK(r.valid);
    CHECK_NEAR(r.threshold, 0.90f, 1e-5f);
    CHECK_NEAR(r.closed_recall, 1.0f, 1e-4f);
    CHECK_NEAR(r.fpr, 0.0f, 1e-4f);
}

void test_fpr_gate_is_refused()
{
    // A high AUC can still hide a threshold that labels 10 % of open frames
    // closed.  That is the alarm-fatigue failure, so the fit must be refused.
    calib::Sample s[calib::kMaxSamples];
    int n = 0;
    for (int i = 0; i < 90; ++i) {
        add(s, n, 0.01f, false);
    }
    for (int i = 0; i < 10; ++i) {
        add(s, n, 0.99f, false);
    }
    for (int i = 0; i < 100; ++i) {
        add(s, n, 0.99f, true);
    }
    const calib::Result r = calib::fit(s, n);
    CHECK(!r.valid);
    CHECK(std::strcmp(r.reason, "fpr_above_gate") == 0);
}

void test_recall_floor_lowers_threshold()
{
    // Best Youden point is 0.90 with recall 0.94.  The floor is 0.95, so the
    // fit must move to 0.60, where recall is 0.95 and FPR is 0.03.
    calib::Sample s[calib::kMaxSamples];
    int n = 0;
    for (int i = 0; i < 94; ++i) {
        add(s, n, 0.90f, true);
    }
    add(s, n, 0.60f, true);
    for (int i = 0; i < 5; ++i) {
        add(s, n, 0.40f, true);
    }
    for (int i = 0; i < 3; ++i) {
        add(s, n, 0.70f, false);
    }
    for (int i = 0; i < 4; ++i) {
        add(s, n, 0.45f, false);
    }
    for (int i = 0; i < 93; ++i) {
        add(s, n, 0.10f, false);
    }
    const calib::Result r = calib::fit(s, n, no_gain_gate());
    CHECK(r.valid);
    CHECK_NEAR(r.threshold, 0.60f, 1e-5f);
    CHECK_NEAR(r.closed_recall, 0.95f, 1e-4f);
    CHECK_NEAR(r.fpr, 0.03f, 1e-4f);
}

void test_zero_gain_is_refused()
{
    // The fixed 0.50 point already separates these classes perfectly.  Moving
    // the threshold would only chase sampling noise, so the default gate must
    // refuse the calibration and leave the shipped point alone.
    calib::Sample s[calib::kMaxSamples];
    int n = 0;
    for (int i = 0; i < 100; ++i) {
        add(s, n, 0.02f + 0.18f * static_cast<float>(i) / 99.0f, false);
    }
    for (int i = 0; i < 100; ++i) {
        add(s, n, 0.80f + 0.19f * static_cast<float>(i) / 99.0f, true);
    }
    const calib::Result r = calib::fit(s, n);
    CHECK(!r.valid);
    CHECK(std::strcmp(r.reason, "gain_below_gate") == 0);
    CHECK_NEAR(r.fixed_balanced, 1.0f, 1e-4f);
    CHECK_NEAR(r.gain, 0.0f, 1e-4f);
}

void test_meaningful_gain_is_accepted()
{
    // The fixed 0.50 point labels every open eye as closed.  A threshold
    // between the two bands fixes that and clears the default gain gate.
    calib::Sample s[calib::kMaxSamples];
    int n = 0;
    for (int i = 0; i < 100; ++i) {
        add(s, n, 0.55f + 0.10f * static_cast<float>(i) / 99.0f, false);
    }
    for (int i = 0; i < 100; ++i) {
        add(s, n, 0.70f + 0.10f * static_cast<float>(i) / 99.0f, true);
    }
    const calib::Result r = calib::fit(s, n);
    CHECK(r.valid);
    CHECK(r.threshold >= 0.65f);
    CHECK(r.threshold <= 0.75f);
    CHECK_NEAR(r.closed_recall, 1.0f, 1e-4f);
    CHECK_NEAR(r.fpr, 0.0f, 1e-4f);
    CHECK_NEAR(r.fixed_balanced, 0.5f, 1e-4f);
    CHECK(r.gain >= 0.05f);
}

void test_too_many_is_refused()
{
    calib::Sample s[calib::kMaxSamples + 1];
    int n = 0;
    for (int i = 0; i <= calib::kMaxSamples; ++i) {
        add(s, n, i % 2 ? 0.9f : 0.1f, i % 2 != 0);
    }
    const calib::Result r = calib::fit(s, n);
    CHECK(!r.valid);
    CHECK(std::strcmp(r.reason, "too_many_samples") == 0);
}

void test_non_finite_is_refused()
{
    calib::Sample s[calib::kMaxSamples];
    int n = 0;
    for (int i = 0; i < 20; ++i) {
        add(s, n, 0.1f, false);
        add(s, n, 0.9f, true);
    }
    s[3].p = std::nanf("");
    const calib::Result r = calib::fit(s, n);
    CHECK(!r.valid);
    CHECK(std::strcmp(r.reason, "non_finite_score") == 0);
}

} // namespace

int main()
{
    test_separable();
    test_shifted_operating_point();
    test_poor_ranking_is_refused();
    test_single_class_is_refused();
    test_too_few_is_refused();
    test_too_few_per_class_is_refused();
    test_minimum_per_class_is_accepted();
    test_fpr_gate_is_refused();
    test_recall_floor_lowers_threshold();
    test_zero_gain_is_refused();
    test_meaningful_gain_is_accepted();
    test_too_many_is_refused();
    test_non_finite_is_refused();

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
