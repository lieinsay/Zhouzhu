#pragma once

#include "liquid_water/container/types.h"

#include <vector>

namespace zhouzhu::liquid_water::container {

// 刚性自由落体延迟切片队列：返回本步 [t0, t1] 结算后真正落地的水量（m^3）。
// 保证严格守恒：入队总量 == 落地总量 + inflight_m3，且关闸后历史切片继续按 t + delay_s 落地。
double advance_waterfall_queue(std::vector<WaterfallSlice> &slices, double &inflight_m3,
        double t0_s, double t1_s, double delay_s, double inflow_vol_m3);

} // namespace zhouzhu::liquid_water::container
