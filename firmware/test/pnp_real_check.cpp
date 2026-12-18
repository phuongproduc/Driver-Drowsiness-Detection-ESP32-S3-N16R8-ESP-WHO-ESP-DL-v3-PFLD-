// Run the shipping PnP solver on real landmarks, and compare with the reference.
//
//   python -m tools.deploy.dump_landmarks --stride 20 --out data/raw/self/pnp_landmarks.csv
//   python -m tools.deploy.dump_landmarks --sweep --out data/raw/self/pnp_sweep_landmarks.csv
//   python -m ziglang c++ -std=c++17 -O2 -o firmware/build-host/pnp_real_check.exe \
//       firmware/test/pnp_real_check.cpp firmware/main/pnp.cpp
//   ./firmware/build-host/pnp_real_check.exe data/raw/self/pnp_landmarks.csv
//   ./firmware/build-host/pnp_real_check.exe data/raw/self/pnp_sweep_landmarks.csv
//
// Why a separate harness and not another Python script
// ---------------------------------------------------
// An earlier check solved the same six points with OpenCV, but fed it a +Y-up
// model while reading the angles with the firmware's +Y-down formula. Mixing the
// two conventions produced angles near 180 degrees and looked like a solver
// failure. With matching conventions OpenCV agrees where it converges
// (r = +0.97, MAE 1.5°) but clears a 4 px reprojection gate on only 37 % of real
// frames, against 89 % for `head_pose_from_68`. Six nearly coplanar points is
// exactly where a general-purpose solver and this damped Gauss-Newton started
// from R = I differ, so only the device's own solver is worth measuring.
//
// So the measurement runs `head_pose_from_68` itself, on landmarks in the
// device domain (640x480, JPEG, PFLD-68), and reports two things:
//
//   * pass rate under the gates `pnp.cpp` applies, and why frames were refused;
//   * agreement with the reference, with each clip's median removed, because the
//     generic model is not MediaPipe's canonical face and a constant offset is
//     expected. The *slope* is the number that matters: it says whether the
//     angle scale survives the generic model and the uncalibrated focal length.
//
// The reference is the column the CSV carries: `pitch_mp` (the teacher, on the
// axis proven by `mp_axis_sign.py`) or `applied` (a rotation applied to the
// frame by construction, which no estimator produced).
//
// The synthetic inverse-projection test (pnp_test.cpp) is what says the maths is
// right. This says whether the six PFLD points carry a usable angle.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "../main/pnp.hpp"

namespace {

constexpr int W = 640;
constexpr int H = 480;
constexpr float FOV = 68.0f;

struct Row {
    std::string clip;
    double t_s = 0.0;
    double ref = 0.0;
    float xy[68 * 2] = {};
};

struct Stats {
    std::vector<double> ref;
    std::vector<double> pnp;
    int total = 0;
    int rms_fail = 0;
    int pitch_fail = 0;
    int yaw_fail = 0;
    int roll_fail = 0;
    std::vector<float> rms_all;
};

std::vector<std::string> split(const std::string &line)
{
    std::vector<std::string> out;
    std::string cell;
    for (char c : line) {
        if (c == ',') {
            out.push_back(cell);
            cell.clear();
        } else if (c != '\r') {
            cell.push_back(c);
        }
    }
    out.push_back(cell);
    return out;
}

int column(const std::vector<std::string> &head, const std::string &name)
{
    for (size_t i = 0; i < head.size(); ++i) {
        if (head[i] == name) {
            return (int)i;
        }
    }
    return -1;
}

/// Resolve columns by name. A shifted layout would otherwise be read as valid
/// and produce a confident, wrong measurement.
bool load(const char *path, std::vector<Row> &rows, std::string &ref_name)
{
    std::ifstream in(path);
    if (!in) {
        std::printf("cannot open %s\n", path);
        return false;
    }
    std::string line;
    if (!std::getline(in, line)) {
        return false;
    }
    const std::vector<std::string> head = split(line);
    const int c_clip = column(head, "clip");
    const int c_t = column(head, "t_s");
    const int c_mp = column(head, "pitch_mp");
    const int c_applied = column(head, "applied");
    if (c_clip < 0 || c_t < 0 || (c_mp < 0 && c_applied < 0)) {
        std::printf("missing clip/t_s/pitch_mp|applied columns\n");
        return false;
    }
    const int c_ref = c_mp >= 0 ? c_mp : c_applied;
    ref_name = c_mp >= 0 ? "pitch_mp" : "applied";

    int ix[68];
    int iy[68];
    for (int i = 0; i < 68; ++i) {
        ix[i] = column(head, "x" + std::to_string(i));
        iy[i] = column(head, "y" + std::to_string(i));
        if (ix[i] < 0 || iy[i] < 0) {
            std::printf("missing x%d/y%d columns\n", i, i);
            return false;
        }
    }

    while (std::getline(in, line)) {
        if (line.empty()) {
            continue;
        }
        const std::vector<std::string> c = split(line);
        if (c.size() != head.size()) {
            continue;
        }
        Row r;
        r.clip = c[c_clip];
        r.t_s = std::atof(c[c_t].c_str());
        r.ref = std::atof(c[c_ref].c_str());
        for (int i = 0; i < 68; ++i) {
            r.xy[i * 2] = (float)std::atof(c[ix[i]].c_str());
            r.xy[i * 2 + 1] = (float)std::atof(c[iy[i]].c_str());
        }
        rows.push_back(r);
    }
    return !rows.empty();
}

double median(std::vector<double> v)
{
    if (v.empty()) {
        return 0.0;
    }
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

double percentile(std::vector<float> v, double p)
{
    if (v.empty()) {
        return 0.0;
    }
    std::sort(v.begin(), v.end());
    const double idx = (p / 100.0) * (double)(v.size() - 1);
    return (double)v[(size_t)std::lround(idx)];
}

double stddev(const std::vector<double> &v)
{
    if (v.size() < 2) {
        return 0.0;
    }
    double m = 0.0;
    for (double x : v) {
        m += x;
    }
    m /= (double)v.size();
    double s = 0.0;
    for (double x : v) {
        s += (x - m) * (x - m);
    }
    return std::sqrt(s / (double)(v.size() - 1));
}

/// Mean |y - x|, the angle error that a threshold has to clear.
double mean_abs(const std::vector<double> &y, const std::vector<double> &x)
{
    if (x.empty() || x.size() != y.size()) {
        return 0.0;
    }
    double s = 0.0;
    for (size_t i = 0; i < x.size(); ++i) {
        s += std::fabs(y[i] - x[i]);
    }
    return s / (double)x.size();
}

double pearson(const std::vector<double> &a, const std::vector<double> &b)
{
    if (a.size() < 3 || a.size() != b.size()) {
        return 0.0;
    }
    const double ma = [&] {
        double s = 0.0;
        for (double x : a) s += x;
        return s / (double)a.size();
    }();
    const double mb = [&] {
        double s = 0.0;
        for (double x : b) s += x;
        return s / (double)b.size();
    }();
    double sa = 0.0, sb = 0.0, sab = 0.0;
    for (size_t i = 0; i < a.size(); ++i) {
        const double da = a[i] - ma;
        const double db = b[i] - mb;
        sa += da * da;
        sb += db * db;
        sab += da * db;
    }
    if (sa < 1e-12 || sb < 1e-12) {
        return 0.0;
    }
    return sab / std::sqrt(sa * sb);
}

/// Least-squares `y = slope * x + intercept`, the gain the nod rule thresholds.
void fit(const std::vector<double> &x, const std::vector<double> &y,
         double &slope, double &intercept)
{
    slope = 0.0;
    intercept = 0.0;
    if (x.size() < 3 || x.size() != y.size()) {
        return;
    }
    double mx = 0.0, my = 0.0;
    for (size_t i = 0; i < x.size(); ++i) {
        mx += x[i];
        my += y[i];
    }
    mx /= (double)x.size();
    my /= (double)y.size();
    double sxx = 0.0, sxy = 0.0;
    for (size_t i = 0; i < x.size(); ++i) {
        sxx += (x[i] - mx) * (x[i] - mx);
        sxy += (x[i] - mx) * (y[i] - my);
    }
    if (sxx < 1e-12) {
        return;
    }
    slope = sxy / sxx;
    intercept = my - slope * mx;
}

/// One clip's agreement with the reference, per-clip median removed. The median,
/// not the mean: a few frames where the head is down must not move the baseline.
void report_clip(const std::string &clip, const Stats &s)
{
    const double br = median(s.ref);
    const double bp = median(s.pnp);
    std::vector<double> rr;
    std::vector<double> rp;
    for (size_t i = 0; i < s.ref.size(); ++i) {
        rr.push_back(s.ref[i] - br);
        rp.push_back(s.pnp[i] - bp);
    }
    double bias = 0.0;
    double mae = 0.0;
    for (size_t i = 0; i < rr.size(); ++i) {
        bias += rp[i] - rr[i];
        mae += std::fabs(rp[i] - rr[i]);
    }
    if (!rr.empty()) {
        bias /= (double)rr.size();
        mae /= (double)rr.size();
    }
    double slope = 0.0, intercept = 0.0;
    fit(rr, rp, slope, intercept);
    const double pass = s.total ? 100.0 * (double)s.ref.size() / (double)s.total : 0.0;
    std::printf("%-20s %5d %5.0f%% %+7.3f %+7.2f %6.2f %7.2f %6.2f %6.2f "
                "rms p50/p95=%5.2f/%5.2f\n",
                clip.c_str(), s.total, pass, pearson(rr, rp), bias, mae, slope,
                stddev(s.ref), stddev(s.pnp),
                percentile(s.rms_all, 50.0), percentile(s.rms_all, 95.0));
}

/// For `applied`, the informative quantity is the *change* within one frame:
/// the same base frame is solved at every applied angle, so subtracting its 0°
/// pitch removes that frame's own pose and leaves only the applied rotation.
/// Comparing raw angles across frames instead would be dominated by the spread
/// of the frames themselves (sd ~10°), which is why the pooled r on raw values
/// understates what the solver does.
void report_applied(const std::vector<Row> &rows, const std::vector<HeadPose> &poses)
{
    // key -> angle -> pitch, so each frame is its own control.
    std::map<std::string, std::map<int, double>> frames;
    for (size_t i = 0; i < rows.size(); ++i) {
        if (!poses[i].ok) {
            continue;
        }
        char key[256];
        std::snprintf(key, sizeof(key), "%s|%.3f", rows[i].clip.c_str(), rows[i].t_s);
        frames[key][(int)std::lround(rows[i].ref)] = (double)poses[i].pitch_deg;
    }

    std::map<int, std::vector<double>> delta;
    std::map<std::string, std::vector<double>> per_clip_x;
    std::map<std::string, std::vector<double>> per_clip_y;
    std::vector<double> xs;
    std::vector<double> ys;
    int used_frames = 0;
    for (auto &kv : frames) {
        const auto base = kv.second.find(0);
        if (base == kv.second.end()) {
            continue; // no control, cannot difference
        }
        ++used_frames;
        const std::string clip = kv.first.substr(0, kv.first.find('|'));
        for (auto &a : kv.second) {
            if (a.first == 0) {
                continue;
            }
            const double d = a.second - base->second;
            delta[a.first].push_back(d);
            xs.push_back((double)a.first);
            ys.push_back(d);
            per_clip_x[clip].push_back((double)a.first);
            per_clip_y[clip].push_back(d);
        }
    }

    std::printf("%8s %6s %10s %6s %9s\n", "applied", "n", "mean d", "sd", "MAE");
    for (auto &kv : delta) {
        const std::vector<double> &v = kv.second;
        double mean = 0.0;
        double mae = 0.0;
        for (double x : v) {
            mean += x;
            mae += std::fabs(x - (double)kv.first);
        }
        mean /= (double)v.size();
        mae /= (double)v.size();
        std::printf("%+8.1f %6zu %+10.2f %6.2f %9.2f\n", (double)kv.first, v.size(),
                    mean, stddev(v), mae);
    }

    double slope = 0.0, intercept = 0.0;
    fit(xs, ys, slope, intercept);
    std::printf("\nframes with a 0 deg control: %d\n", used_frames);
    std::printf("pooled within-frame change: n=%zu  r=%+0.3f  slope=%+0.3f  "
                "intercept=%+0.2f  MAE=%.2f deg\n",
                xs.size(), pearson(xs, ys), slope, intercept,
                mean_abs(ys, xs));

    std::printf("\n%-20s %6s %7s %7s\n", "clip", "n", "slope", "r");
    for (auto &kv : per_clip_x) {
        double s = 0.0, b = 0.0;
        fit(kv.second, per_clip_y[kv.first], s, b);
        std::printf("%-20s %6zu %+7.3f %+7.3f\n", kv.first.c_str(), kv.second.size(), s,
                    pearson(kv.second, per_clip_y[kv.first]));
    }
}

} // namespace

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "data/raw/self/pnp_landmarks.csv";
    std::vector<Row> rows;
    std::string ref_name;
    if (!load(path, rows, ref_name)) {
        return 1;
    }
    const bool applied = (ref_name == "applied");

    std::vector<HeadPose> poses(rows.size());
    std::map<std::string, Stats> by;
    for (size_t i = 0; i < rows.size(); ++i) {
        const Row &r = rows[i];
        Stats &s = by[r.clip];
        ++s.total;
        const HeadPose p = head_pose_from_68(r.xy, 68, W, H, FOV);
        poses[i] = p;
        s.rms_all.push_back(p.reproj_px);
        if (!p.ok) {
            // Attribute the refusal: "the reprojection gate is tight" and "the
            // fit landed in a mirrored branch" need different answers.
            if (p.reproj_px >= 4.0f) {
                ++s.rms_fail;
            } else if (std::fabs(p.pitch_deg) > PNP_MAX_PITCH_DEG) {
                ++s.pitch_fail;
            } else if (std::fabs(p.yaw_deg) > PNP_MAX_YAW_DEG) {
                ++s.yaw_fail;
            } else {
                ++s.roll_fail;
            }
            continue;
        }
        s.ref.push_back(r.ref);
        s.pnp.push_back((double)p.pitch_deg);
    }

    std::printf("reference: %s | fov %.0f deg, focal %.1f px | gate: rms < max(4 px, "
                "0.075 IOD), "
                "|pitch| <= %.0f, |yaw| <= %.0f, |roll| <= %.0f deg\n\n",
                ref_name.c_str(), (double)FOV, (double)pnp_focal_px(W, H, FOV),
                (double)PNP_MAX_PITCH_DEG, (double)PNP_MAX_YAW_DEG,
                (double)PNP_MAX_ROLL_DEG);

    if (applied) {
        report_applied(rows, poses);
        std::printf("\n");
    } else {
        std::printf("%-20s %5s %5s %7s %7s %6s %7s %6s %6s %s\n", "clip", "n",
                    "pass", "r", "bias", "MAE", "slope", "sd_ref", "sd_pnp", "rms");
        for (auto &kv : by) {
            report_clip(kv.first, kv.second);
        }
        std::printf("\n");
    }

    // Pooled, with each clip's own baseline removed: the honest "does it track a
    // change" number, not "which clip is this". The applied-rotation mode has
    // already differenced within each frame, which is stronger, so it does not
    // need this.
    std::vector<double> x;
    std::vector<double> y;
    if (!applied) {
        for (auto &kv : by) {
            Stats &s = kv.second;
            const double br = median(s.ref);
            const double bp = median(s.pnp);
            for (size_t i = 0; i < s.ref.size(); ++i) {
                x.push_back(s.ref[i] - br);
                y.push_back(s.pnp[i] - bp);
            }
        }
        double slope = 0.0, intercept = 0.0;
        fit(x, y, slope, intercept);
        std::printf("pooled (per-clip baselines removed): n=%zu  r=%+0.3f  "
                    "slope=%+0.3f  intercept=%+0.2f  MAE=%.2f\n",
                    x.size(), pearson(x, y), slope, intercept, mean_abs(y, x));
    }

    int total = 0;
    int rms_fail = 0, pitch_fail = 0, yaw_fail = 0, roll_fail = 0;
    for (auto &kv : by) {
        total += kv.second.total;
        rms_fail += kv.second.rms_fail;
        pitch_fail += kv.second.pitch_fail;
        yaw_fail += kv.second.yaw_fail;
        roll_fail += kv.second.roll_fail;
    }
    const int kept = total - rms_fail - pitch_fail - yaw_fail - roll_fail;
    std::printf("frames: %d total, %d published (%.0f%%); refused by rms %d, "
                "pitch range %d, yaw range %d, roll range %d\n",
                total, kept, total ? 100.0 * kept / total : 0.0, rms_fail,
                pitch_fail, yaw_fail, roll_fail);
    return 0;
}
