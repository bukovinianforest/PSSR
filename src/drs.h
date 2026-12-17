// Dynamic resolution controller: chooses the world render scale from measured frame times.
// Host-buildable, no SDK, no allocation (fixed sample rings), one call per frame.
#pragma once

#include <cstdint>

#include "core.h"
#include "pssr/pssr.h"

namespace pssr {

class DynamicResolution {
public:
    static constexpr uint32_t kMaxLevels = kProfileCount + 2;
    static constexpr uint32_t kRing = 1024;  // >= upscale window (240 max) << kMaxBackoff
    static constexpr uint32_t kMaxBackoff = 2;

    // Levels: max_scale, every profile strictly between, min_scale (descending). Starts at `start`'s
    // nearest level (normally max_scale).
    void configure(const PssrDrsParams& params, float min_scale, float max_scale, float start);
    // Returns true when the level changed (applies from the next frame).
    bool observe(const PssrFrameTiming& t);

    float scale() const { return levels_[level_]; }
    uint32_t level() const { return level_; }
    uint32_t levelCount() const { return level_count_; }
    float levelScale(uint32_t i) const { return levels_[i < level_count_ ? i : level_count_ - 1]; }
    uint32_t changes() const { return changes_; }
    PssrReason lastReason() const { return reason_; }
    PssrBottleneck bottleneck() const { return bottleneck_; }
    uint32_t ignoredFrames() const { return ignored_; }
    uint32_t backoff() const { return backoff_; }
    float gpuMedian() const { return gpu_median_; }
    float cpuMedian() const { return cpu_median_; }

private:
    void switchTo(uint32_t level, PssrReason why);
    float median(const float* ring, uint32_t last_n) const;
    float percentile(const float* ring, uint32_t last_n, float p) const;

    PssrDrsParams p_{};
    float levels_[kMaxLevels] = {1.0f};
    uint32_t level_count_ = 1, level_ = 0;
    float gpu_[kRing] = {}, cpu_[kRing] = {};
    mutable float scratch_[kRing] = {};
    uint32_t head_ = 0, count_ = 0;   // samples since the last switch (after settling)
    uint32_t since_switch_ = 0;       // observed frames since the last switch
    uint32_t since_upscale_ = ~0u;    // frames since the last upscale (ping-pong detection)
    uint32_t backoff_ = 0;            // upscale window = base << backoff
    uint32_t changes_ = 0, ignored_ = 0;
    PssrReason reason_ = PSSR_REASON_NONE;
    PssrBottleneck bottleneck_ = PSSR_BOTTLENECK_UNKNOWN;
    float gpu_median_ = 0, cpu_median_ = 0;
};

}  // namespace pssr
