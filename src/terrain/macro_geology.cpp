#include "macro_geology.h"

#include "skyisle/island/island_body_3d.hpp"
#include <algorithm>
#include <cmath>

namespace MacroGeology {
namespace isl = skyisle::island;
namespace {

// 沿用 IslandBedSampler 的 TxDOT 表 4-7 床面先验与河槽优先级。
// 无独立硬岩、矿脉、浮石阻力标定，统一沿用裸露不规则岩床。
double roughness(uint8_t mat, uint8_t zone) {
    if (mat == isl::SUB_TALUS) return 0.055;
    if (zone == 1) return 0.040;
    if (mat == isl::SUB_ALLUVIUM) return 0.035;
    if (mat == isl::SUB_REGOLITH) return 0.030;
    return 0.040;
}

bool hollow(const isl::GeologyPoint3D &g) {
    // 断层富矿脉也可能有 cavity_id，只有晶洞的空气或水属于空腔。
    return g.mat == isl::SUB_CAVE_AIR || g.mat == isl::SUB_CAVE_WATER;
}

double probe_y(const ResolvedColumn &col) {
    return col.top_y - std::min(probe_m, (col.top_y - col.bottom_y) * 0.5);
}

ResolvedColumn candidate(const isl::ContinuousSurfaceSample &sf, const MacroTerrainEdits *edits, double x, double z) {
    ResolvedColumn col;
    col.valid_land = sf.land;
    col.top_y = sf.ground_y;
    col.bottom_y = sf.bottom_y;
    col.surface_mat = sf.surface_mat;
    col.bedrock_lith = sf.bedrock_lith;
    if (!sf.land || !edits) return col;
    const auto *c = edits->at(x, z);
    if (!c) return col;
    if (c->has_top) col.top_y = std::min(col.top_y, c->top_m);
    if (c->has_bottom) col.bottom_y = std::max(col.bottom_y, c->bottom_m);
    col.edited = col.top_y < sf.ground_y || col.bottom_y > sf.bottom_y;
    if (col.edited) col.bottom_y = std::max(col.bottom_y, edits->bottom_min_y());
    return col;
}

ResolvedColumn through(ResolvedColumn col) {
    col.valid_land = false;
    col.through_void = true;
    col.surface_mat = isl::SUB_AIR;
    col.bedrock_lith = isl::LI_VOID;
    return col;
}

// 从切面向下找第一处实体。不可对整根柱一次二分，下面还可能有另一层空腔。
void descend(const isl::IslandBody3D &body, double x, double z, double inside,
             const isl::GeologyPoint3D &hit, ResolvedColumn &col) {
    col.exposed_cavity = true;
    col.cavity_id = hit.cavity_id;
    col.cavity_water_hit = hit.mat == isl::SUB_CAVE_WATER;
    for (const auto &c : body.cavities) {
        if (c.id == hit.cavity_id) {
            col.cavity_kind = c.kind;
            break;
        }
    }
    const auto in_cave = [&](double y) {
        const auto g = body.sample_geology_3d(x, y, z);
        if (g.mat == isl::SUB_CAVE_WATER) col.cavity_water_hit = true;
        return hollow(g);
    };
    while (inside > col.bottom_y) {
        double below = std::max(col.bottom_y, inside - 0.001);
        if (!in_cave(below)) {
            while (inside - below > 1.e-6) {
                const double mid = (inside + below) * 0.5;
                if (in_cave(mid)) inside = mid;
                else below = mid;
            }
            col.top_y = below;
            return;
        }
        inside = below;
    }
    col.top_y = col.bottom_y;
}

} // namespace

ResolvedColumn resolve(const isl::IslandBody3D &body, const MacroTerrainEdits *edits, double x, double z) {
    const auto sf = body.sample_surface(x, z);
    auto col = candidate(sf, edits, x, z);
    if (!sf.land) return col;
    if (!col.edited) {
        col.ksat_m_day = isl::subsurface_mat_ksat_m_day(sf.surface_mat);
        col.manning_n = roughness(sf.surface_mat, sf.zone);
        return col;
    }

    col.top_cut_m = sf.ground_y - col.top_y;
    col.bottom_cut_m = col.bottom_y - sf.bottom_y;
    if (col.top_y <= col.bottom_y) return through(col);

    double y = probe_y(col);
    auto g = body.sample_geology_3d(x, y, z);
    if (hollow(g)) {
        descend(body, x, z, y, g, col);
        col.top_cut_m = sf.ground_y - col.top_y;
        if (col.top_y <= col.bottom_y) return through(col);
        y = probe_y(col);
        g = body.sample_geology_3d(x, y, z);
        // 探深若已落进下层空腔，改取二分保留的上层薄岩片实体端点。
        if (hollow(g)) {
            y = col.top_y;
            g = body.sample_geology_3d(x, y, z);
        }
    }
    col.sampled_geology = true;
    col.surface_mat = g.mat;
    // 矿脉是穿插体，宿主岩性仍按切面所在深度的层序判定。松散层保留天然下伏岩性。
    if (y <= sf.rock_y)
        col.bedrock_lith = isl::lith_at(y, sf.strat_top_y, sf.skel_top_y, body.strat);
    col.tensile_mpa = g.tensile_mpa;
    col.repose_deg = g.repose_deg;
    col.ksat_m_day = g.ksat_m_day;
    col.manning_n = roughness(g.mat, sf.zone);
    return col;
}

MacroImpact affected(const isl::IslandBody3D &body, const MacroTerrainEdits &edits,
                     MacroBounds box, const TileLayout &layout) {
    MacroImpact result;
    edits.visit(box, [&](double x, double z, const MacroEdit &) {
        // 叶块的原点来自 WorldGrid，不能假定为 128 m 的整倍数。共边顶点两侧都需重建。
        constexpr double reach = MacroTerrainEdits::CELL_M * 0.5 + 1.e-6;
        for (double d : {-reach, reach}) {
            for (double v : {-reach, reach}) result.leaves.insert(layout.leaf_at(x + d, z + v));
            result.water_tiles.insert(swe::TileKey::at(x + d, z));
            result.water_tiles.insert(swe::TileKey::at(x, z + d));
        }
        // 沿用 ZIB1 的空间索引。这里只需确认切面命中的洞号，不必为整个区域逐柱搜索洞底。
        if (body.buckets.empty()) return;
        const int i = std::clamp(int(std::floor((z - body.z0_m) / body.CHUNK_SIZE_M)), 0, body.bucket_rows - 1);
        const int j = std::clamp(int(std::floor((x - body.x0_m) / body.CHUNK_SIZE_M)), 0, body.bucket_cols - 1);
        if (body.buckets[size_t(i) * body.bucket_cols + j].cavity_ids.empty()) return;
        const auto col = candidate(body.sample_surface(x, z), &edits, x, z);
        if (!col.edited || col.top_y <= col.bottom_y) return;
        const auto hit = body.sample_geology_3d(x, probe_y(col), z);
        if (hollow(hit)) result.cavity_ids.insert(hit.cavity_id);
    });
    return result;
}
} // namespace MacroGeology
