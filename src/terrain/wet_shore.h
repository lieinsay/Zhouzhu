#pragma once

#include "dynamic_bed_sampler.h"
#include <cstdint>
#include <vector>

namespace swe {

struct DynamicWaterSnapshot;

// 随已接受的 2 m 水柱帧发布。纯表土光学量，不是 Solver 库存或 ZHWS 状态。
struct WetShore {
    static constexpr int side=256;
    static constexpr double cell_m=2., lift_m=.45, reach_m=6., film_m=.01, drying_s=300.;
    double west=0, north=0;
    std::vector<float> target;
    std::vector<uint8_t> barrier; // 东西南北的阻水面，渲染外场与细窗共用
    static uint8_t mask(const DynamicBedSample &site);
    static void spread(const DynamicWaterSnapshot &field,const std::vector<uint8_t> &barriers,
                       std::vector<float> &strength);
    std::vector<double> moisture;
    std::vector<uint8_t> rg; // R 湿痕，G 当前淹没程度，不能用退水痕屏蔽雨洼
    int wet_cells=0, receding_cells=0;
    double compute_ms=0;

    // 输出与输入记忆分离，取消候选帧不会影响上次已接受的湿痕。
    void update(const DynamicWaterSnapshot &water,const WetShore *previous,double dt,
                const std::vector<DynamicBedSample> &bed);
    double sample(double x,double z,int channel=0) const;
};

} // namespace swe
