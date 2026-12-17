#include "drs.h"

#include <algorithm>
#include <cmath>

namespace pssr {

void DynamicResolution::configure(const PssrDrsParams& params, float min_scale, float max_scale, float start) {
    p_ = params;
    if (!(min_scale <= max_scale)) min_scale = max_scale;
    level_count_ = 0;
    levels_[level_count_++] = max_scale;
    for (const auto& prof : kProfiles)
        if (prof.scale < max_scale - 1e-4f && prof.scale > min_scale + 1e-4f) levels_[level_count_++] = prof.scale;
    if (min_scale < max_scale - 1e-4f) levels_[level_count_++] = min_scale;
    level_ = 0;
    float best = 2.0f;
    for (uint32_t i = 0; i < level_count_; ++i) {
        const float d = std::fabs(levels_[i] - start);
        if (d < best - 1e-6f) { best = d; level_ = i; }
    }
    head_ = count_ = since_switch_ = 0;
    since_upscale_ = ~0u;
    backoff_ = changes_ = ignored_ = 0;
    reason_ = PSSR_REASON_NONE;
    bottleneck_ = PSSR_BOTTLENECK_UNKNOWN;
    gpu_median_ = cpu_median_ = 0;
}

float DynamicResolution::percentile(const float* ring, uint32_t n, float p) const {
    if (!n) return 0;
    if (n > count_) n = count_;
    for (uint32_t i = 0; i < n; ++i) scratch_[i] = ring[(head_ + kRing - n + i) % kRing];
    uint32_t k = uint32_t(p * float(n - 1) + 0.5f);
    if (k >= n) k = n - 1;
    std::nth_element(scratch_, scratch_ + k, scratch_ + n);
    return scratch_[k];
}

float DynamicResolution::median(const float* ring, uint32_t n) const { return percentile(ring, n, 0.5f); }

void DynamicResolution::switchTo(uint32_t level, PssrReason why) {
    level_ = level;
    ++changes_;
    reason_ = why;
    since_switch_ = 0;
    head_ = count_ = 0;
}

bool DynamicResolution::observe(const PssrFrameTiming& t) {
    ++since_switch_;
    if (since_upscale_ != ~0u) ++since_upscale_;
    const float fps = p_.target_fps > 1 ? p_.target_fps : 30.0f;
    const uint32_t minute = uint32_t(fps * 60.0f);
    if (backoff_ && minute && since_switch_ % minute == 0) --backoff_;  // a stable minute relaxes the back-off
    const float budget = 1000.0f / fps;
    // Loading, stalls and hitches never steer the resolution: a single frame four budgets long is not
    // a GPU load the scale could fix (a GPU-bound frame at half rate is two budgets).
    if (!t.representative || !isFinite(t.gpu_ms) || !isFinite(t.cpu_ms) || !isFinite(t.frame_ms) ||
        t.gpu_ms <= 0 || t.frame_ms <= 0 || t.frame_ms > 4.0f * budget) {
        ++ignored_;
        return false;
    }
    // The GPU time read now belongs to a frame queued before the switch: skip those.
    if (since_switch_ <= p_.settle_frames) return false;
    gpu_[head_] = t.gpu_ms;
    cpu_[head_] = t.cpu_ms;
    head_ = (head_ + 1) % kRing;
    if (count_ < kRing) ++count_;

    const uint32_t down_n = p_.downscale_window_frames;
    if (count_ < down_n) return false;
    gpu_median_ = median(gpu_, down_n);
    cpu_median_ = median(cpu_, down_n);
    if (gpu_median_ < p_.upscale_threshold_ms && cpu_median_ < p_.upscale_threshold_ms) bottleneck_ = PSSR_BOTTLENECK_NONE;
    else bottleneck_ = gpu_median_ >= cpu_median_ ? PSSR_BOTTLENECK_GPU : PSSR_BOTTLENECK_CPU;
    if (since_switch_ < p_.switch_cooldown_frames) return false;

    // Down quickly, but only when the GPU is the limit: a CPU-bound frame gains nothing from fewer pixels.
    if (level_ + 1 < level_count_ && gpu_median_ > p_.downscale_threshold_ms && gpu_median_ >= cpu_median_) {
        const uint32_t steps = gpu_median_ > 1.25f * p_.downscale_threshold_ms ? 2u : 1u;
        const uint32_t target = std::min(level_ + steps, level_count_ - 1);
        // Falling back within ten seconds of an upscale: that upscale was premature, wait longer next time.
        if (since_upscale_ < uint32_t(fps * 10.0f) && backoff_ < kMaxBackoff) ++backoff_;
        since_upscale_ = ~0u;
        switchTo(target, PSSR_REASON_GPU_OVER_BUDGET);
        return true;
    }
    // Up slowly: the whole (backed-off) window has headroom and the prediction stays under the target.
    uint32_t up_n = uint32_t(p_.upscale_window_frames) << backoff_;
    if (up_n > kRing) up_n = kRing;
    if (level_ > 0 && count_ >= up_n) {
        const float p90 = percentile(gpu_, up_n, 0.9f);
        const float r = levels_[level_ - 1] / levels_[level_];
        const float predicted = p90 * (1.0f + p_.fill_fraction * (r * r - 1.0f));
        if (p90 < p_.upscale_threshold_ms && predicted <= p_.gpu_target_ms) {
            switchTo(level_ - 1, PSSR_REASON_GPU_HEADROOM);
            since_upscale_ = 0;
            return true;
        }
    }
    return false;
}

}  // namespace pssr
