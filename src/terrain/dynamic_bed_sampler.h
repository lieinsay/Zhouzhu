#pragma once

#include <cstdint>

// 世界 X/Z 平面，Y 向上，长度单位 m。任一侧标明阻水即封闭该共享面。
struct DynamicBedSample {
    double bed_y = 0.0;
    bool valid_land = false;
    bool through_void = false;
    uint8_t surface_mat = 0;
    double manning_n = 0.0;
    double infiltration_m_s = 0.0;
    struct {
        bool west = false, east = false, north = false, south = false;
    } blocked;

    bool holds_water() const { return valid_land && !through_void; }
};

// 版本涵盖床高、开口、材质和边界。定床求解器只在构造时借用采样器，
// 持有同一版本的格心快照。岛缘和贯穿洞均可接收外排，自身不存水。
class DynamicBedSampler {
public:
    virtual ~DynamicBedSampler() = default;
    virtual uint64_t terrain_version() const = 0;
    virtual DynamicBedSample sample(double x, double z) const = 0;
};
