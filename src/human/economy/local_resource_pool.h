#pragma once

#include <algorithm>
#include <cstdint>
#include <string>

#include "human/building/building_piece.h"

namespace human::economy {

using ResourcePoolId = uint32_t;

// 聚落步行圈内的自然可再生/不可再生资源池（如周边林班木材、黏土露头、矿脉、井泉补给）：
// 采伐/采掘设施直接向其扣减真实存量；砍光后存量归零，触发采伐设施真实断料休眠（Dormant）、转职乃至弃屋荒废。
struct LocalResourcePool {
    ResourcePoolId id = 0;
    std::string item;           // 产出原物料键，如 "timber", "firewood", "clay", "iron_ore", "water"
    double x = 0.0;
    double z = 0.0;
    double current_stock = 0.0;
    double max_stock = 100.0;
    double regrowth_per_day = 0.0; // 自然再生速率（林木/井水 > 0，不可再生矿脉 = 0）

    building::Chunk2 chunk() const noexcept { return building::chunk_of_world(x, z); }
    bool depleted() const noexcept { return current_stock <= 1e-6; }
};

} // namespace human::economy
