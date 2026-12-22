#pragma once

#include <cstdint>

#include "cover_blend.h"

// 与业务无关的纯几何地表覆写窄契约（默认不挂载 = nullptr，即 100% 原始自然地形）。
// 自然地形、水面网格裁切、地皮混合与天然植被散布仅通过此纯几何接口询问可选覆写，
// 严禁在 src/terrain/ 中引入任何码头、船坞、村落、农田或政治诸邦概念。
class TerrainSurfaceOverlay {
public:
    // 纯几何禁挖/禁垦分区位标志（供上层按需标记硬化平坪或开挖干坑，地形层不解释业务语义）
    static constexpr uint8_t ZONE_APRON = 1u << 0;
    static constexpr uint8_t ZONE_BASIN = 1u << 1;

    virtual ~TerrainSurfaceOverlay() = default;

    virtual uint64_t revision() const noexcept { return 0; }

    // 空间粗筛：点 (x, z) 外扩 p_margin 内是否存在任何高程/干坑/地皮/散布覆写
    virtual bool active_near(double p_x, double p_z, double p_margin = 0.0) const noexcept = 0;

    // 可选高程塑形（p_river_bank ∈ [0, 1] 为河漫滩让河权重）；0 改地时原样返回 p_natural_top
    virtual double shape_height(double p_x, double p_z, double p_natural_top, float p_river_bank) const noexcept {
        (void)p_x;
        (void)p_z;
        (void)p_river_bank;
        return p_natural_top;
    }

    // 可选静态水面排斥（例如围堰/干坞凹坑内不铺静态河湖水面网格）
    virtual bool excludes_water(double p_x, double p_z, double p_margin = 0.0) const noexcept {
        (void)p_x;
        (void)p_z;
        (void)p_margin;
        return false;
    }

    virtual bool excludes_water_box(double p_x0, double p_z0, double p_x1, double p_z1, double p_margin = 0.0) const noexcept {
        (void)p_x0;
        (void)p_z0;
        (void)p_x1;
        (void)p_z1;
        (void)p_margin;
        return false;
    }

    // 可选几何分区位掩码查询
    virtual uint8_t zone_mask(double p_x, double p_z, double p_margin = 0.0) const noexcept {
        (void)p_x;
        (void)p_z;
        (void)p_margin;
        return 0;
    }

    // 可选地皮份额覆写（踩踏土径、开垦耕土、荒废演替回草灌林）
    virtual void shape_cover(double p_x, double p_z, double p_footprint, CoverMix &r_mix) const noexcept {
        (void)p_x;
        (void)p_z;
        (void)p_footprint;
        (void)r_mix;
    }

    // 可选天然散布清除掩码（true = 隐去该点外扩 p_margin 内的乔木/灌木/散石）
    virtual bool clears_scatter(double p_x, double p_z, double p_margin = 0.0) const noexcept {
        (void)p_x;
        (void)p_z;
        (void)p_margin;
        return false;
    }
};
