#include "calibration.hpp"

#include <algorithm>
#include <cmath>

namespace calib {
namespace {

struct Row {
    float p;
    uint8_t y;
};

Result reject(const char *reason)
{
    Result r;
    r.valid = false;
    r.reason = reason;
    return r;
}

void metrics_at(const Row *rows, int n, float threshold, int &tp, int &fp)
{
    tp = 0;
    fp = 0;
    for (int i = 0; i < n; ++i) {
        if (rows[i].p >= threshold) {
            if (rows[i].y) {
                ++tp;
            } else {
                ++fp;
            }
        }
    }
}

} // namespace

Result fit(const Sample *samples, int n, const Config &cfg)
{
    if (samples == nullptr || n < cfg.min_samples) {
        return reject("too_few_samples");
    }
    if (n > kMaxSamples) {
        return reject("too_many_samples");
    }

    Row rows[kMaxSamples];
    int n_pos = 0;
    int n_neg = 0;
    for (int i = 0; i < n; ++i) {
        const float p = samples[i].p;
        if (!std::isfinite(p)) {
            return reject("non_finite_score");
        }
        rows[i] = Row{std::min(1.0f, std::max(0.0f, p)),
                      static_cast<uint8_t>(samples[i].closed ? 1 : 0)};
        if (rows[i].y) {
            ++n_pos;
        } else {
            ++n_neg;
        }
    }
    if (n_pos == 0 || n_neg == 0) {
        return reject("single_class");
    }
    // A total-count floor is not enough: a subject with 6 closed and 300 open
    // frames can pass an AUC check and still have an overfit threshold.  The
    // CV calibration audit found exactly that failure (mrl_s0028).  Require
    // enough samples in *each* class before fitting.
    if (n_pos < cfg.min_per_class || n_neg < cfg.min_per_class) {
        return reject("too_few_per_class");
    }

    // The shipped operating point is 0.50.  Calibration must beat it by a
    // meaningful amount *on the session used to choose the threshold*;
    // otherwise the driver's current point already works and changing it only
    // adds sampling noise.  The CV audit found this gate removes almost all
    // held-out harm while keeping the real improvements.
    int fixed_tp = 0;
    int fixed_fp = 0;
    metrics_at(rows, n, 0.5f, fixed_tp, fixed_fp);
    const float fixed_recall =
        static_cast<float>(fixed_tp) / static_cast<float>(n_pos);
    const float fixed_fpr =
        static_cast<float>(fixed_fp) / static_cast<float>(n_neg);
    const float fixed_balanced = 0.5f * (fixed_recall + (1.0f - fixed_fpr));

    // AUC by pairwise comparison.  n <= 256, so the O(n^2) form is trivial and
    // avoids the tie-handling bugs of a hand-rolled rank implementation.
    double concordant = 0.0;
    for (int i = 0; i < n; ++i) {
        if (!rows[i].y) {
            continue;
        }
        for (int j = 0; j < n; ++j) {
            if (rows[j].y) {
                continue;
            }
            if (rows[i].p > rows[j].p) {
                concordant += 1.0;
            } else if (rows[i].p == rows[j].p) {
                concordant += 0.5;
            }
        }
    }
    const float auc = static_cast<float>(concordant / (double(n_pos) * double(n_neg)));
    if (auc < cfg.min_auc) {
        return reject("auc_below_gate");
    }

    std::sort(rows, rows + n, [](const Row &a, const Row &b) {
        return a.p > b.p;
    });

    // Walk unique scores from high to low.  Including the whole tie group at
    // once makes the threshold independent of the sort order of equal scores.
    int tp = 0;
    int fp = 0;
    float best_j = -2.0f;
    float threshold = 1.0f;
    bool found = false;
    int i = 0;
    while (i < n) {
        int j = i;
        while (j < n && rows[j].p == rows[i].p) {
            if (rows[j].y) {
                ++tp;
            } else {
                ++fp;
            }
            ++j;
        }
        const float tpr = static_cast<float>(tp) / static_cast<float>(n_pos);
        const float fpr = static_cast<float>(fp) / static_cast<float>(n_neg);
        const float j_stat = tpr - fpr;
        if (!found || j_stat > best_j) {
            best_j = j_stat;
            threshold = rows[i].p;
            found = true;
        }
        i = j;
    }
    if (!found) {
        return reject("threshold_failed");
    }

    metrics_at(rows, n, threshold, tp, fp);
    float recall = static_cast<float>(tp) / static_cast<float>(n_pos);
    float fpr = static_cast<float>(fp) / static_cast<float>(n_neg);

    // Safety override: if the balanced-accuracy point misses too many
    // closures, lower the threshold to the first score that reaches the floor.
    if (recall < cfg.min_recall) {
        tp = 0;
        fp = 0;
        bool ok = false;
        i = 0;
        while (i < n) {
            int j = i;
            while (j < n && rows[j].p == rows[i].p) {
                if (rows[j].y) {
                    ++tp;
                } else {
                    ++fp;
                }
                ++j;
            }
            if (static_cast<float>(tp) / static_cast<float>(n_pos) >= cfg.min_recall) {
                threshold = rows[i].p;
                ok = true;
                break;
            }
            i = j;
        }
        if (!ok) {
            return reject("recall_floor_unreachable");
        }
        metrics_at(rows, n, threshold, tp, fp);
        recall = static_cast<float>(tp) / static_cast<float>(n_pos);
        fpr = static_cast<float>(fp) / static_cast<float>(n_neg);
    }

    if (fpr > cfg.max_fpr) {
        return reject("fpr_above_gate");
    }

    const float balanced = 0.5f * (recall + (1.0f - fpr));
    const float gain = balanced - fixed_balanced;
    Result r;
    r.threshold = threshold;
    r.auc = auc;
    r.closed_recall = recall;
    r.fpr = fpr;
    r.balanced = balanced;
    r.fixed_balanced = fixed_balanced;
    r.gain = gain;
    if (gain < cfg.min_gain) {
        r.valid = false;
        r.reason = "gain_below_gate";
        return r;
    }
    r.valid = true;
    r.reason = "ok";
    return r;
}

} // namespace calib
