#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace sim {

enum class FoldState : uint8_t { Dormant, Steady, Periodic, Unfolded };

struct GuardBound {
    double trigger_high = std::numeric_limits<double>::infinity();
    double release_high = trigger_high;
    double trigger_low = -std::numeric_limits<double>::infinity();
    double release_low = trigger_low;
    double min_refold_cooldown_s = 0.0;
    bool active = false;
    double cooldown_s = 0.0;

    // 连续越界从最后一次越界算起。回差区内保留原状态，回到安全区才解除。
    bool update(double value, double dt_s) noexcept {
        if (value >= trigger_high || value <= trigger_low) {
            active = true;
            cooldown_s = std::max(0.0, min_refold_cooldown_s);
        } else {
            if (value <= std::min(release_high, trigger_high) && value >= std::max(release_low, trigger_low))
                active = false;
            if (dt_s > 0.0 && std::isfinite(dt_s)) cooldown_s = std::max(0.0, cooldown_s - dt_s);
        }
        return active;
    }

    bool can_refold() const noexcept { return !active && cooldown_s == 0.0; }
};

} // namespace sim
