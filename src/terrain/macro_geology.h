#pragma once

#include "macro_terrain_edits.h"
#include "macro_tile.h"
#include "terrain_tile.h"
#include <set>

namespace skyisle::island { struct ContinuousSurfaceSample; }
struct ResolvedColumn {
    bool valid_land = false, edited = false, through_void = false;
    double top_y = 0, bottom_y = 0;
    double top_cut_m = 0, bottom_cut_m = 0; // 含落到洞底的实际削除量
    uint8_t surface_mat = 0, bedrock_lith = 0;
    double ksat_m_day = 0, manning_n = 0;
    // 未切面沿用天然材质快速路径，不额外做三维力学采样。
    bool sampled_geology = false;
    double tensile_mpa = 0, repose_deg = 0;
    bool exposed_cavity = false, cavity_water_hit = false;
    int cavity_id = -1, cavity_kind = -1;
    int descent_queries = 0; // 向下搜索中实际调用三维源查询的次数
};

struct MacroImpact {
    std::set<TileKey> leaves;
    std::set<swe::TileKey> water_tiles;
    std::set<int> cavity_ids;
};

namespace MacroGeology {
// 地质查询均落在剩余柱内。对薄于两倍探深的岩片取中点。
constexpr double probe_m = 0.0001;
ResolvedColumn resolve(const skyisle::island::IslandBody3D &body, const MacroTerrainEdits *edits, double x, double z);
ResolvedColumn resolve(const skyisle::island::IslandBody3D &body, const MacroTerrainEdits *edits, double x, double z,
                       const skyisle::island::ContinuousSurfaceSample &sf);

// 覆盖格及共享边界的重建块。洞号取自与水力表相同的 2 m 格心，按 ID 去重。
// 清除时对清除前的快照查询，替换时取新旧快照受影响块的并集。
MacroImpact affected(const skyisle::island::IslandBody3D &body, const MacroTerrainEdits &edits,
                     MacroBounds box, const TileLayout &layout);
} // namespace MacroGeology
