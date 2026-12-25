#include "liquid_water/container/waterfall_queue.h"

#include <algorithm>
#include <cmath>

namespace zhouzhu::liquid_water::container {

double advance_waterfall_queue(std::vector<WaterfallSlice> &slices, double &inflight_m3,
        double t0_s, double t1_s, double delay_s, double inflow_vol_m3) {
    if (inflow_vol_m3 > 0.0 && t1_s > t0_s) {
        const double rate = inflow_vol_m3 / std::max(t1_s - t0_s, 1e-12);
        if (!slices.empty()) {
            WaterfallSlice &back = slices.back();
            const double prev_rate = back.volume_m3 / std::max(back.t1_s - back.t0_s, 1e-12);
            if (std::abs(back.t1_s - t0_s) < 1e-9 &&
                    std::abs(prev_rate - rate) <= 1e-12 * std::max(1.0, rate)) {
                back.t1_s = t1_s;
                back.volume_m3 += inflow_vol_m3;
            } else {
                slices.push_back({t0_s, t1_s, inflow_vol_m3});
            }
        } else {
            slices.push_back({t0_s, t1_s, inflow_vol_m3});
        }
        inflight_m3 += inflow_vol_m3;
    }

    if (delay_s <= 0.0) {
        double landed = 0.0;
        for (const auto &s : slices) landed += s.volume_m3;
        slices.clear();
        inflight_m3 = 0.0;
        return landed;
    }

    const double cutoff = t1_s - delay_s;
    double landed = 0.0;
    size_t keep_from = 0;
    while (keep_from < slices.size()) {
        WaterfallSlice &sl = slices[keep_from];
        if (sl.t1_s <= cutoff + 1e-12) {
            landed += sl.volume_m3;
            ++keep_from;
        } else if (sl.t0_s < cutoff) {
            const double frac = (cutoff - sl.t0_s) / (sl.t1_s - sl.t0_s);
            const double take = sl.volume_m3 * frac;
            landed += take;
            sl.volume_m3 -= take;
            sl.t0_s = cutoff;
            break;
        } else {
            break;
        }
    }
    if (keep_from > 0) {
        slices.erase(slices.begin(), slices.begin() + static_cast<ptrdiff_t>(keep_from));
    }
    if (slices.empty()) {
        inflight_m3 = 0.0;
    } else {
        inflight_m3 = std::max(0.0, inflight_m3 - landed);
    }
    return landed;
}

} // namespace zhouzhu::liquid_water::container
