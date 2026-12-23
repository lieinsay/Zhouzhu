#include "building_mesh_gen.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <sstream>
#include <tuple>

namespace human::building {

namespace {

struct Vec3f {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

struct Color4f {
    float r = 0.6f, g = 0.5f, b = 0.4f, a = 1.0f;
};

constexpr double STILT_INSET_M = 0.18;
constexpr double STILT_HALF_W_M = 0.10;
constexpr double STANDALONE_INSET_M = 0.25;

Color4f material_color(BuildMaterial p_mat, float p_health, float p_shade = 1.0f) noexcept {
    Color4f c;
    switch (p_mat) {
        case BuildMaterial::ThatchWood:  c = { 0.68f, 0.57f, 0.36f, 1.0f }; break;
        case BuildMaterial::Timber:      c = { 0.52f, 0.36f, 0.22f, 1.0f }; break;
        case BuildMaterial::RammedEarth: c = { 0.64f, 0.53f, 0.39f, 1.0f }; break;
        case BuildMaterial::BrickStone:  c = { 0.54f, 0.55f, 0.57f, 1.0f }; break;
    }
    const float dmg = 0.65f + 0.35f * std::clamp(p_health, 0.0f, 1.0f);
    c.r *= p_shade * dmg;
    c.g *= p_shade * dmg;
    c.b *= p_shade * dmg;
    return c;
}

void push_quad(std::vector<float> &r_pos, std::vector<float> &r_nrm, std::vector<float> &r_col,
        std::vector<int32_t> &r_idx, std::vector<float> *p_collision,
        std::vector<uint8_t> *p_cats, uint8_t p_cat,
        Vec3f v0, Vec3f v1, Vec3f v2, Vec3f v3, Color4f col) {
    const float ux = v1.x - v0.x, uy = v1.y - v0.y, uz = v1.z - v0.z;
    const float vx = v2.x - v0.x, vy = v2.y - v0.y, vz = v2.z - v0.z;
    // Godot 顺时针正面法线 = (v2 - v0) × (v1 - v0)
    float nx = vy * uz - vz * uy;
    float ny = vz * ux - vx * uz;
    float nz = vx * uy - vy * ux;
    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (len > 1e-6f) {
        nx /= len;
        ny /= len;
        nz /= len;
    } else {
        ny = 1.0f;
    }
    const int32_t base = static_cast<int32_t>(r_pos.size() / 3);
    const Vec3f verts[4] = { v0, v1, v2, v3 };
    for (const Vec3f &v : verts) {
        r_pos.insert(r_pos.end(), { v.x, v.y, v.z });
        r_nrm.insert(r_nrm.end(), { nx, ny, nz });
        r_col.insert(r_col.end(), { col.r, col.g, col.b, col.a });
    }
    r_idx.insert(r_idx.end(), { base + 0, base + 1, base + 2, base + 0, base + 2, base + 3 });
    if (p_cats) {
        p_cats->push_back(p_cat);
        p_cats->push_back(p_cat);
    }
    if (p_collision) {
        p_collision->insert(p_collision->end(), {
                v0.x, v0.y, v0.z, v1.x, v1.y, v1.z, v2.x, v2.y, v2.z,
                v0.x, v0.y, v0.z, v2.x, v2.y, v2.z, v3.x, v3.y, v3.z,
        });
    }
}

void push_box(std::vector<float> &r_pos, std::vector<float> &r_nrm, std::vector<float> &r_col,
        std::vector<int32_t> &r_idx, std::vector<float> *p_collision,
        std::vector<uint8_t> *p_cats, uint8_t p_cat,
        float x0, float y0, float z0, float x1, float y1, float z1, Color4f col) {
    if (x1 <= x0 || y1 <= y0 || z1 <= z0) {
        return;
    }
    // 顶面 (+Y) 与底面 (-Y)
    push_quad(r_pos, r_nrm, r_col, r_idx, p_collision, p_cats, p_cat,
            { x0, y1, z0 }, { x1, y1, z0 }, { x1, y1, z1 }, { x0, y1, z1 }, col);
    push_quad(r_pos, r_nrm, r_col, r_idx, p_collision, p_cats, p_cat,
            { x0, y0, z1 }, { x1, y0, z1 }, { x1, y0, z0 }, { x0, y0, z0 }, col);
    // 北 (-Z)、南 (+Z)、西 (-X)、东 (+X)
    push_quad(r_pos, r_nrm, r_col, r_idx, p_collision, p_cats, p_cat,
            { x1, y1, z0 }, { x0, y1, z0 }, { x0, y0, z0 }, { x1, y0, z0 }, col);
    push_quad(r_pos, r_nrm, r_col, r_idx, p_collision, p_cats, p_cat,
            { x0, y1, z1 }, { x1, y1, z1 }, { x1, y0, z1 }, { x0, y0, z1 }, col);
    push_quad(r_pos, r_nrm, r_col, r_idx, p_collision, p_cats, p_cat,
            { x0, y1, z0 }, { x0, y1, z1 }, { x0, y0, z1 }, { x0, y0, z0 }, col);
    push_quad(r_pos, r_nrm, r_col, r_idx, p_collision, p_cats, p_cat,
            { x1, y1, z1 }, { x1, y1, z0 }, { x1, y0, z0 }, { x1, y0, z1 }, col);
}

// 四角各自探底的台基裙边棱柱（角点顺序：0=(x0,z0), 1=(x1,z0), 2=(x1,z1), 3=(x0,z1)）
void push_sloped_plinth(std::vector<float> &r_pos, std::vector<float> &r_nrm, std::vector<float> &r_col,
        std::vector<int32_t> &r_idx, std::vector<float> *p_collision,
        std::vector<uint8_t> *p_cats, uint8_t p_cat,
        float x0, float z0, float x1, float z1, float top_y,
        const std::array<float, 4> &bot_y, Color4f col) {
    if (x1 <= x0 || z1 <= z0) {
        return;
    }
    const float b00 = std::min(bot_y[0], top_y - 0.02f);
    const float b10 = std::min(bot_y[1], top_y - 0.02f);
    const float b11 = std::min(bot_y[2], top_y - 0.02f);
    const float b01 = std::min(bot_y[3], top_y - 0.02f);
    // 顶面 (+Y) 与斜底面 (-Y)
    push_quad(r_pos, r_nrm, r_col, r_idx, p_collision, p_cats, p_cat,
            { x0, top_y, z0 }, { x1, top_y, z0 }, { x1, top_y, z1 }, { x0, top_y, z1 }, col);
    push_quad(r_pos, r_nrm, r_col, r_idx, p_collision, p_cats, p_cat,
            { x0, b01, z1 }, { x1, b11, z1 }, { x1, b10, z0 }, { x0, b00, z0 }, col);
    // 北 (-Z)、南 (+Z)、西 (-X)、东 (+X)
    push_quad(r_pos, r_nrm, r_col, r_idx, p_collision, p_cats, p_cat,
            { x1, top_y, z0 }, { x0, top_y, z0 }, { x0, b00, z0 }, { x1, b10, z0 }, col);
    push_quad(r_pos, r_nrm, r_col, r_idx, p_collision, p_cats, p_cat,
            { x0, top_y, z1 }, { x1, top_y, z1 }, { x1, b11, z1 }, { x0, b01, z1 }, col);
    push_quad(r_pos, r_nrm, r_col, r_idx, p_collision, p_cats, p_cat,
            { x0, top_y, z0 }, { x0, top_y, z1 }, { x0, b01, z1 }, { x0, b00, z0 }, col);
    push_quad(r_pos, r_nrm, r_col, r_idx, p_collision, p_cats, p_cat,
            { x1, top_y, z1 }, { x1, top_y, z0 }, { x1, b10, z0 }, { x1, b11, z1 }, col);
}

void append_box_both(ChunkBuildingMesh &m, bool include_in_shell, bool collidable,
        bool emit_cats, uint8_t cat,
        float x0, float y0, float z0, float x1, float y1, float z1, Color4f col) {
    push_box(m.positions, m.normals, m.colors, m.indices, collidable ? &m.collision_faces : nullptr,
            emit_cats ? &m.tri_categories : nullptr, cat,
            x0, y0, z0, x1, y1, z1, col);
    if (include_in_shell) {
        push_box(m.shell_positions, m.shell_normals, m.shell_colors, m.shell_indices, nullptr,
                nullptr, cat, x0, y0, z0, x1, y1, z1, col);
    }
}

void append_plinth_both(ChunkBuildingMesh &m, bool include_in_shell, bool collidable,
        bool emit_cats, uint8_t cat,
        float x0, float z0, float x1, float z1, float top_y,
        const std::array<float, 4> &bot_y, Color4f col) {
    push_sloped_plinth(m.positions, m.normals, m.colors, m.indices, collidable ? &m.collision_faces : nullptr,
            emit_cats ? &m.tri_categories : nullptr, cat,
            x0, z0, x1, z1, top_y, bot_y, col);
    if (include_in_shell) {
        push_sloped_plinth(m.shell_positions, m.shell_normals, m.shell_colors, m.shell_indices, nullptr,
                nullptr, cat, x0, z0, x1, z1, top_y, bot_y, col);
    }
}

double sample_ground_or_nan(const TerrainHeightFn &fn, double x, double z) {
    if (!fn) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    const double ty = fn(x, z);
    return std::isfinite(ty) ? ty : std::numeric_limits<double>::quiet_NaN();
}

double query_ground_y(const TerrainHeightFn &fn, double x, double z, double fallback_y) {
    const double ty = sample_ground_or_nan(fn, x, z);
    return std::isfinite(ty) ? ty : fallback_y;
}

std::vector<SupportSample> compute_rect_plinth_supports(
        GridCell3 p_cell, bool p_standalone, FoundationKind p_kind,
        double p_x0, double p_z0, double p_x1, double p_z1,
        double p_top_y, double p_fallback_drop_m,
        const TerrainHeightFn &p_terrain_height) {
    const std::array<std::pair<double, double>, 4> corners = { {
            { p_x0, p_z0 },
            { p_x1, p_z0 },
            { p_x1, p_z1 },
            { p_x0, p_z1 },
    } };
    const double fallback_gy = p_top_y - p_fallback_drop_m;
    std::array<double, 4> gys{};
    std::array<double, 4> bots{};
    const double max_bot = p_top_y - 0.16;

    for (size_t k = 0; k < 4; ++k) {
        gys[k] = sample_ground_or_nan(p_terrain_height, corners[k].first, corners[k].second);
        const double gy_used = std::isfinite(gys[k]) ? gys[k] : fallback_gy;
        bots[k] = std::min(max_bot, gy_used - FOUNDATION_EMBED_M);
    }

    // 检查四条边中点，确保凸坡地形下裙边中段也扎在地面 -0.15 m 以下
    const std::array<std::tuple<size_t, size_t, double, double>, 4> mids = { {
            { 0, 1, 0.5 * (p_x0 + p_x1), p_z0 },
            { 1, 2, p_x1, 0.5 * (p_z0 + p_z1) },
            { 2, 3, 0.5 * (p_x0 + p_x1), p_z1 },
            { 3, 0, p_x0, 0.5 * (p_z0 + p_z1) },
    } };
    for (const auto &edge : mids) {
        const size_t a = std::get<0>(edge);
        const size_t b = std::get<1>(edge);
        const double gm = sample_ground_or_nan(p_terrain_height, std::get<2>(edge), std::get<3>(edge));
        if (std::isfinite(gm)) {
            const double edge_mid_bot = 0.5 * (bots[a] + bots[b]);
            const double need_bot = gm - FOUNDATION_EMBED_M;
            if (edge_mid_bot > need_bot) {
                const double drop = edge_mid_bot - need_bot;
                bots[a] -= drop;
                bots[b] -= drop;
            }
        }
    }

    // 检查中心点，确保中心下方不悬空
    const double gc = sample_ground_or_nan(p_terrain_height, 0.5 * (p_x0 + p_x1), 0.5 * (p_z0 + p_z1));
    if (std::isfinite(gc)) {
        const double avg_bot = 0.25 * (bots[0] + bots[1] + bots[2] + bots[3]);
        const double need_bot = gc - FOUNDATION_EMBED_M;
        if (avg_bot > need_bot) {
            const double drop = avg_bot - need_bot;
            for (double &b : bots) {
                b -= drop;
            }
        }
    }

    std::vector<SupportSample> out;
    out.reserve(4);
    for (size_t k = 0; k < 4; ++k) {
        SupportSample s;
        s.cell = p_cell;
        s.foundation = p_kind;
        s.standalone_facility = p_standalone;
        s.x = corners[k].first;
        s.z = corners[k].second;
        s.top_y = p_top_y;
        s.bottom_y = bots[k];
        s.ground_y = gys[k];
        s.embed_depth_m = std::isfinite(gys[k]) ? (gys[k] - bots[k]) : 0.0;
        s.pillar_length_m = std::max(0.0, p_top_y - bots[k]);
        out.push_back(s);
    }
    return out;
}

bool check_floor_rect_ground(double p_x0, double p_z0, double p_x1, double p_z1,
        const TerrainHeightFn &p_terrain_height, double &r_max_gy, size_t &r_missing) {
    const double xm = 0.5 * (p_x0 + p_x1);
    const double zm = 0.5 * (p_z0 + p_z1);
    const std::array<std::pair<double, double>, 9> pts = { {
            { p_x0, p_z0 }, { xm, p_z0 }, { p_x1, p_z0 },
            { p_x0, zm },   { xm, zm },   { p_x1, zm },
            { p_x0, p_z1 }, { xm, p_z1 }, { p_x1, p_z1 },
    } };
    bool any = false;
    r_max_gy = -std::numeric_limits<double>::infinity();
    for (const auto &pt : pts) {
        const double gy = sample_ground_or_nan(p_terrain_height, pt.first, pt.second);
        if (std::isfinite(gy)) {
            any = true;
            r_max_gy = std::max(r_max_gy, gy);
        } else {
            ++r_missing;
        }
    }
    return any;
}

} // namespace

std::vector<SupportSample> compute_cell_foundation_supports(const CellPiece &p_cell,
        const TerrainHeightFn &p_terrain_height) {
    if (p_cell.cell.story != 0 || p_cell.foundation == FoundationKind::None) {
        return {};
    }
    const double x0 = static_cast<double>(p_cell.cell.gx) * CELL_M;
    const double x1 = static_cast<double>(p_cell.cell.gx + 1) * CELL_M;
    const double z0 = static_cast<double>(p_cell.cell.gz) * CELL_M;
    const double z1 = static_cast<double>(p_cell.cell.gz + 1) * CELL_M;
    const double fy = p_cell.floor_y();

    if (p_cell.foundation == FoundationKind::StiltPiers) {
        const std::array<std::pair<double, double>, 4> corners = { {
                { x0 + STILT_INSET_M, z0 + STILT_INSET_M },
                { x1 - STILT_INSET_M, z0 + STILT_INSET_M },
                { x0 + STILT_INSET_M, z1 - STILT_INSET_M },
                { x1 - STILT_INSET_M, z1 - STILT_INSET_M },
        } };
        std::vector<SupportSample> out;
        out.reserve(4);
        const double top_y = fy - 0.12;
        for (const auto &pt : corners) {
            const double gc = sample_ground_or_nan(p_terrain_height, pt.first, pt.second);
            double min_gy = std::isfinite(gc) ? gc : std::numeric_limits<double>::infinity();
            // 同步探底每根 0.20m × 0.20m 木桩底面四角，确保斜坡下坡侧木桩边缘也不露缝隙
            for (double dx : { -STILT_HALF_W_M, STILT_HALF_W_M }) {
                for (double dz : { -STILT_HALF_W_M, STILT_HALF_W_M }) {
                    const double cg = sample_ground_or_nan(p_terrain_height, pt.first + dx, pt.second + dz);
                    if (std::isfinite(cg)) {
                        min_gy = std::min(min_gy, cg);
                    }
                }
            }
            const double used_gy = std::isfinite(min_gy) ? min_gy : (fy - 1.2);
            const double bot = std::min(fy - 0.25, used_gy - FOUNDATION_EMBED_M);

            SupportSample s;
            s.cell = p_cell.cell;
            s.foundation = FoundationKind::StiltPiers;
            s.standalone_facility = false;
            s.x = pt.first;
            s.z = pt.second;
            s.top_y = top_y;
            s.bottom_y = bot;
            s.ground_y = gc;
            s.embed_depth_m = std::isfinite(gc) ? (gc - bot) : 0.0;
            s.pillar_length_m = std::max(0.0, top_y - bot);
            out.push_back(s);
        }
        return out;
    }

    if (p_cell.foundation == FoundationKind::PlinthBase) {
        return compute_rect_plinth_supports(p_cell.cell, false, FoundationKind::PlinthBase,
                x0, z0, x1, z1, fy - 0.14, 0.8, p_terrain_height);
    }

    return {};
}

std::vector<SupportSample> compute_standalone_foundation_supports(const Facility &p_fac,
        const TerrainHeightFn &p_terrain_height) {
    if (p_fac.form != FacilityForm::StandaloneStructure || p_fac.anchor_cell.story != 0) {
        return {};
    }
    const double x0 = static_cast<double>(p_fac.anchor_cell.gx) * CELL_M + STANDALONE_INSET_M;
    const double z0 = static_cast<double>(p_fac.anchor_cell.gz) * CELL_M + STANDALONE_INSET_M;
    const double x1 = static_cast<double>(p_fac.anchor_cell.gx + std::max<int16_t>(1, p_fac.span_x)) * CELL_M - STANDALONE_INSET_M;
    const double z1 = static_cast<double>(p_fac.anchor_cell.gz + std::max<int16_t>(1, p_fac.span_z)) * CELL_M - STANDALONE_INSET_M;
    const double fy = p_fac.base_y_m;
    return compute_rect_plinth_supports(p_fac.anchor_cell, true, FoundationKind::PlinthBase,
            x0, z0, x1, z1, fy, 0.8, p_terrain_height);
}

GroundingAuditReport audit_building_grounding(const BuildingWorld &p_world,
        const TerrainHeightFn &p_terrain_height) {
    GroundingAuditReport rep;

    for (const auto &kv : p_world.cells()) {
        const CellPiece &cp = kv.second;
        if (cp.cell.story != 0 || !cp.has_floor) {
            continue;
        }
        ++rep.checked_cells;
        const double x0 = static_cast<double>(cp.cell.gx) * CELL_M;
        const double x1 = static_cast<double>(cp.cell.gx + 1) * CELL_M;
        const double z0 = static_cast<double>(cp.cell.gz) * CELL_M;
        const double z1 = static_cast<double>(cp.cell.gz + 1) * CELL_M;
        const double fy = cp.floor_y();

        double max_gy = 0.0;
        if (check_floor_rect_ground(x0, z0, x1, z1, p_terrain_height, max_gy, rep.missing_terrain_samples)) {
            const double clearance = fy - max_gy;
            if (!rep.has_floor_clearance || clearance < rep.min_floor_clearance_m) {
                rep.min_floor_clearance_m = clearance;
                rep.has_floor_clearance = true;
            }
            if (fy < max_gy - GROUNDING_BURY_TOL_M) {
                ++rep.buried_floor_count;
                if (rep.issues.size() < 24) {
                    std::ostringstream oss;
                    oss << "buried_floor cell=(" << cp.cell.gx << "," << cp.cell.gz
                        << ") floor_y=" << fy << " max_ground_y=" << max_gy;
                    rep.issues.push_back(oss.str());
                }
            }
        }

        const std::vector<SupportSample> supports = compute_cell_foundation_supports(cp, p_terrain_height);
        for (const SupportSample &s : supports) {
            ++rep.checked_supports;
            if (!std::isfinite(s.ground_y)) {
                ++rep.missing_terrain_samples;
                continue;
            }
            if (s.bottom_y > s.ground_y + GROUNDING_FLOAT_TOL_M) {
                ++rep.floating_support_count;
                if (rep.issues.size() < 24) {
                    std::ostringstream oss;
                    oss << "floating_support cell=(" << cp.cell.gx << "," << cp.cell.gz
                        << ") pos=(" << s.x << "," << s.z << ") bot_y=" << s.bottom_y
                        << " ground_y=" << s.ground_y;
                    rep.issues.push_back(oss.str());
                }
            }
            rep.max_embed_depth_m = std::max(rep.max_embed_depth_m, s.embed_depth_m);
            rep.max_pillar_length_m = std::max(rep.max_pillar_length_m, s.pillar_length_m);
        }
    }

    for (const auto &kv : p_world.facilities()) {
        const Facility &fac = kv.second;
        if (fac.form != FacilityForm::StandaloneStructure || fac.anchor_cell.story != 0) {
            continue;
        }
        ++rep.checked_cells;
        const double x0 = static_cast<double>(fac.anchor_cell.gx) * CELL_M + STANDALONE_INSET_M;
        const double z0 = static_cast<double>(fac.anchor_cell.gz) * CELL_M + STANDALONE_INSET_M;
        const double x1 = static_cast<double>(fac.anchor_cell.gx + std::max<int16_t>(1, fac.span_x)) * CELL_M - STANDALONE_INSET_M;
        const double z1 = static_cast<double>(fac.anchor_cell.gz + std::max<int16_t>(1, fac.span_z)) * CELL_M - STANDALONE_INSET_M;
        const double fy = fac.base_y_m;

        double max_gy = 0.0;
        if (check_floor_rect_ground(x0, z0, x1, z1, p_terrain_height, max_gy, rep.missing_terrain_samples)) {
            const double clearance = fy - max_gy;
            if (!rep.has_floor_clearance || clearance < rep.min_floor_clearance_m) {
                rep.min_floor_clearance_m = clearance;
                rep.has_floor_clearance = true;
            }
            if (fy < max_gy - GROUNDING_BURY_TOL_M) {
                ++rep.buried_floor_count;
                if (rep.issues.size() < 24) {
                    std::ostringstream oss;
                    oss << "buried_standalone id=" << fac.id << " base_y=" << fy << " max_ground_y=" << max_gy;
                    rep.issues.push_back(oss.str());
                }
            }
        }

        const std::vector<SupportSample> supports = compute_standalone_foundation_supports(fac, p_terrain_height);
        for (const SupportSample &s : supports) {
            ++rep.checked_supports;
            if (!std::isfinite(s.ground_y)) {
                ++rep.missing_terrain_samples;
                continue;
            }
            if (s.bottom_y > s.ground_y + GROUNDING_FLOAT_TOL_M) {
                ++rep.floating_support_count;
                if (rep.issues.size() < 24) {
                    std::ostringstream oss;
                    oss << "floating_standalone id=" << fac.id << " pos=(" << s.x << "," << s.z
                        << ") bot_y=" << s.bottom_y << " ground_y=" << s.ground_y;
                    rep.issues.push_back(oss.str());
                }
            }
            rep.max_embed_depth_m = std::max(rep.max_embed_depth_m, s.embed_depth_m);
            rep.max_pillar_length_m = std::max(rep.max_pillar_length_m, s.pillar_length_m);
        }
    }

    return rep;
}

BuildingProfileColumn sample_building_profile_at(const BuildingWorld &p_world,
        const TerrainHeightFn &p_terrain_height, double p_x, double p_z) {
    BuildingProfileColumn out;
    const int32_t gx = world_to_cell(p_x);
    const int32_t gz = world_to_cell(p_z);

    // 先检查该 (gx, gz) 的各层 CellPiece
    for (int16_t st = 0; st <= 4; ++st) {
        const CellPiece *cp = p_world.find_cell({ gx, gz, st });
        if (!cp) {
            continue;
        }
        out.has_building = true;
        if (st == 0 && cp->has_floor) {
            out.has_floor = true;
            out.floor_y = cp->floor_y();
            out.foundation = cp->foundation;
            const std::vector<SupportSample> sups = compute_cell_foundation_supports(*cp, p_terrain_height);
            if (!sups.empty()) {
                out.has_support = true;
                out.support_top_y = sups[0].top_y;
                if (cp->foundation == FoundationKind::PlinthBase && sups.size() == 4) {
                    // 双线性插值台基斜底面在 (p_x, p_z) 处的真实高程
                    const double x0 = static_cast<double>(gx) * CELL_M;
                    const double z0 = static_cast<double>(gz) * CELL_M;
                    const double u = std::clamp((p_x - x0) / CELL_M, 0.0, 1.0);
                    const double v = std::clamp((p_z - z0) / CELL_M, 0.0, 1.0);
                    const double b_n = sups[0].bottom_y * (1.0 - u) + sups[1].bottom_y * u;
                    const double b_s = sups[3].bottom_y * (1.0 - u) + sups[2].bottom_y * u;
                    out.support_bottom_y = b_n * (1.0 - v) + b_s * v;
                } else {
                    // StiltPiers：若切线经过某根木桩周边 0.25m 内取该桩底，否则取四角插值底线供剖面展示
                    double best_d = 1e9;
                    double best_bot = sups[0].bottom_y;
                    double sum_bot = 0.0;
                    for (const auto &s : sups) {
                        const double d = std::hypot(p_x - s.x, p_z - s.z);
                        if (d < best_d) {
                            best_d = d;
                            best_bot = s.bottom_y;
                        }
                        sum_bot += s.bottom_y;
                    }
                    out.support_bottom_y = (best_d <= 0.35) ? best_bot : (sum_bot / static_cast<double>(sups.size()));
                }
            }
        }
        double top = cp->ceiling_y();
        if (cp->intact_roof()) {
            if (cp->roof == RoofKind::GableNS) top += 0.75;
            else if (cp->roof == RoofKind::Flat || cp->roof == RoofKind::ThatchShed) top += 0.18;
            else top += 0.42;
        }
        out.roof_y = std::max(out.roof_y, top);
    }

    // 再检查独立构筑物设施（粮囤/砖窑/高炉/水井）
    for (const auto &kv : p_world.facilities()) {
        const Facility &fac = kv.second;
        if (fac.form != FacilityForm::StandaloneStructure || fac.anchor_cell.story != 0) {
            continue;
        }
        const double x0 = static_cast<double>(fac.anchor_cell.gx) * CELL_M + STANDALONE_INSET_M;
        const double z0 = static_cast<double>(fac.anchor_cell.gz) * CELL_M + STANDALONE_INSET_M;
        const double x1 = static_cast<double>(fac.anchor_cell.gx + std::max<int16_t>(1, fac.span_x)) * CELL_M - STANDALONE_INSET_M;
        const double z1 = static_cast<double>(fac.anchor_cell.gz + std::max<int16_t>(1, fac.span_z)) * CELL_M - STANDALONE_INSET_M;
        if (p_x >= x0 && p_x <= x1 && p_z >= z0 && p_z <= z1) {
            out.has_building = true;
            out.standalone_facility = true;
            out.has_floor = true;
            out.floor_y = fac.base_y_m;
            out.foundation = FoundationKind::PlinthBase;
            const double top_y = fac.base_y_m + static_cast<double>(std::max<int16_t>(1, fac.stories_high)) * STORY_H_M;
            out.roof_y = std::max(out.roof_y, top_y);
            const std::vector<SupportSample> sups = compute_standalone_foundation_supports(fac, p_terrain_height);
            if (sups.size() == 4) {
                const double u = std::clamp((p_x - x0) / std::max(0.01, x1 - x0), 0.0, 1.0);
                const double v = std::clamp((p_z - z0) / std::max(0.01, z1 - z0), 0.0, 1.0);
                const double b_n = sups[0].bottom_y * (1.0 - u) + sups[1].bottom_y * u;
                const double b_s = sups[3].bottom_y * (1.0 - u) + sups[2].bottom_y * u;
                out.has_support = true;
                out.support_top_y = fac.base_y_m;
                out.support_bottom_y = b_n * (1.0 - v) + b_s * v;
            }
            break;
        }
    }

    return out;
}

ChunkBuildingMesh build_chunk_building_mesh(const BuildingWorld &p_world, Chunk2 p_chunk,
        const TerrainHeightFn &p_terrain_height, bool p_emit_categories) {
    ChunkBuildingMesh mesh;
    mesh.chunk = p_chunk;

    const int32_t gx0 = p_chunk.cx * CHUNK_CELLS;
    const int32_t gx1 = gx0 + CHUNK_CELLS;
    const int32_t gz0 = p_chunk.cz * CHUNK_CELLS;
    const int32_t gz1 = gz0 + CHUNK_CELLS;

    // 1. 地板、吊脚木桩架空柱（StiltPiers）、逐角探底实心台基裙边（PlinthBase）、屋顶与楼梯
    for (const auto &kv : p_world.cells()) {
        const CellPiece &cp = kv.second;
        if (cp.cell.gx < gx0 || cp.cell.gx >= gx1 || cp.cell.gz < gz0 || cp.cell.gz >= gz1) {
            continue;
        }
        const float x0 = static_cast<float>(cp.cell.gx * CELL_M);
        const float x1 = static_cast<float>((cp.cell.gx + 1) * CELL_M);
        const float z0 = static_cast<float>(cp.cell.gz * CELL_M);
        const float z1 = static_cast<float>((cp.cell.gz + 1) * CELL_M);
        const float fy = static_cast<float>(cp.floor_y());
        const Color4f floor_col = material_color(cp.material, cp.floor_health, 0.92f);

        if (cp.intact_floor()) {
            append_box_both(mesh, cp.cell.story == 0, true, p_emit_categories, TRI_FLOOR,
                    x0, fy - 0.14f, z0, x1, fy, z1, floor_col);
        }

        // 首层基础：全部复用 compute_cell_foundation_supports，确保网格与审计 100% 同源
        if (cp.cell.story == 0 && cp.foundation != FoundationKind::None) {
            const std::vector<SupportSample> sups = compute_cell_foundation_supports(cp, p_terrain_height);
            if (cp.foundation == FoundationKind::StiltPiers) {
                const Color4f pier_col = material_color(BuildMaterial::Timber, cp.floor_health, 0.78f);
                for (const SupportSample &s : sups) {
                    append_box_both(mesh, true, true, p_emit_categories, TRI_FOUNDATION,
                            static_cast<float>(s.x - STILT_HALF_W_M),
                            static_cast<float>(s.bottom_y),
                            static_cast<float>(s.z - STILT_HALF_W_M),
                            static_cast<float>(s.x + STILT_HALF_W_M),
                            static_cast<float>(s.top_y),
                            static_cast<float>(s.z + STILT_HALF_W_M),
                            pier_col);
                }
            } else if (cp.foundation == FoundationKind::PlinthBase && sups.size() == 4) {
                const Color4f plinth_col = material_color(BuildMaterial::BrickStone, cp.floor_health, 0.82f);
                const std::array<float, 4> bots = {
                        static_cast<float>(sups[0].bottom_y),
                        static_cast<float>(sups[1].bottom_y),
                        static_cast<float>(sups[2].bottom_y),
                        static_cast<float>(sups[3].bottom_y),
                };
                append_plinth_both(mesh, true, true, p_emit_categories, TRI_FOUNDATION,
                        x0, z0, x1, z1, static_cast<float>(sups[0].top_y), bots, plinth_col);
            }
        }

        // 屋顶（平顶 / 双坡 / 单坡披水 / 草棚）
        if (cp.intact_roof()) {
            const float cy = static_cast<float>(cp.ceiling_y());
            const Color4f roof_col = material_color(cp.material, cp.roof_health, 0.72f);
            if (cp.roof == RoofKind::Flat || cp.roof == RoofKind::ThatchShed) {
                append_box_both(mesh, true, true, p_emit_categories, TRI_ROOF,
                        x0 - 0.12f, cy, z0 - 0.12f, x1 + 0.12f, cy + 0.18f, z1 + 0.12f, roof_col);
            } else if (cp.roof == RoofKind::GableNS) {
                const float zm = 0.5f * (z0 + z1);
                push_quad(mesh.positions, mesh.normals, mesh.colors, mesh.indices, &mesh.collision_faces,
                        p_emit_categories ? &mesh.tri_categories : nullptr, TRI_ROOF,
                        { x0 - 0.1f, cy, z0 - 0.15f }, { x1 + 0.1f, cy, z0 - 0.15f },
                        { x1 + 0.1f, cy + 0.75f, zm }, { x0 - 0.1f, cy + 0.75f, zm }, roof_col);
                push_quad(mesh.positions, mesh.normals, mesh.colors, mesh.indices, &mesh.collision_faces,
                        p_emit_categories ? &mesh.tri_categories : nullptr, TRI_ROOF,
                        { x1 + 0.1f, cy, z1 + 0.15f }, { x0 - 0.1f, cy, z1 + 0.15f },
                        { x0 - 0.1f, cy + 0.75f, zm }, { x1 + 0.1f, cy + 0.75f, zm }, roof_col);
                push_quad(mesh.shell_positions, mesh.shell_normals, mesh.shell_colors, mesh.shell_indices, nullptr,
                        nullptr, TRI_ROOF,
                        { x0 - 0.1f, cy, z0 - 0.15f }, { x1 + 0.1f, cy, z0 - 0.15f },
                        { x1 + 0.1f, cy + 0.75f, zm }, { x0 - 0.1f, cy + 0.75f, zm }, roof_col);
                push_quad(mesh.shell_positions, mesh.shell_normals, mesh.shell_colors, mesh.shell_indices, nullptr,
                        nullptr, TRI_ROOF,
                        { x1 + 0.1f, cy, z1 + 0.15f }, { x0 - 0.1f, cy, z1 + 0.15f },
                        { x0 - 0.1f, cy + 0.75f, zm }, { x1 + 0.1f, cy + 0.75f, zm }, roof_col);
            } else {
                append_box_both(mesh, true, true, p_emit_categories, TRI_ROOF,
                        x0 - 0.12f, cy, z0 - 0.12f, x1 + 0.12f, cy + 0.42f, z1 + 0.12f, roof_col);
            }
        }

        // 楼梯踏步（5 级可行走碰撞踏步连接 story 与 story + 1）
        if (cp.stair != StairKind::None) {
            const Color4f stair_col = material_color(BuildMaterial::Timber, 1.0f, 0.85f);
            constexpr int STEPS = 5;
            for (int s = 0; s < STEPS; ++s) {
                const float t0 = static_cast<float>(s) / STEPS;
                const float t1 = static_cast<float>(s + 1) / STEPS;
                const float sy0 = fy + t0 * static_cast<float>(STORY_H_M);
                const float sy1 = sy0 + 0.16f;
                const float sz0 = z0 + t0 * static_cast<float>(CELL_M);
                const float sz1 = z0 + t1 * static_cast<float>(CELL_M);
                append_box_both(mesh, false, true, p_emit_categories, TRI_STAIR,
                        x0 + 0.35f, sy0, sz0, x1 - 0.35f, sy1, sz1, stair_col);
            }
        }
    }

    // 2. 墙体（门洞留出 1.1 m 宽 × 2.15 m 高真开口、无阻挡碰撞，玩家与 NPC 可真实走进每一间屋！）
    for (const auto &kv : p_world.walls()) {
        const EdgeWallPiece &wp = kv.second;
        if (wp.key.gx < gx0 || wp.key.gx >= gx1 || wp.key.gz < gz0 || wp.key.gz >= gz1) {
            continue;
        }
        const WallKind ek = wp.effective_kind();
        if (ek == WallKind::None) {
            continue;
        }
        GridCell3 ca{}, cb{};
        if (wp.key.axis == WallAxis::NorthEdge) {
            ca = { wp.key.gx, wp.key.gz - 1, wp.key.story };
            cb = { wp.key.gx, wp.key.gz, wp.key.story };
        } else {
            ca = { wp.key.gx - 1, wp.key.gz, wp.key.story };
            cb = { wp.key.gx, wp.key.gz, wp.key.story };
        }
        const bool is_exterior_wall = (p_world.room_at(ca) == 0) || (p_world.room_at(cb) == 0);
        const float fy = static_cast<float>(wp.base_y_m + static_cast<double>(wp.key.story) * STORY_H_M);
        const float cy = fy + static_cast<float>(STORY_H_M);
        const float half_t = 0.11f;
        const Color4f wcol = material_color(wp.material, std::max(0.2f, wp.health), is_exterior_wall ? 1.0f : 0.88f);

        auto add_span_segment = [&](float u0, float u1, float y_lo, float y_hi, Color4f c) {
            if (wp.key.axis == WallAxis::NorthEdge) {
                const float wx0 = static_cast<float>(wp.key.gx * CELL_M) + u0;
                const float wx1 = static_cast<float>(wp.key.gx * CELL_M) + u1;
                const float wz = static_cast<float>(wp.key.gz * CELL_M);
                append_box_both(mesh, is_exterior_wall, true, p_emit_categories, TRI_WALL,
                        wx0, y_lo, wz - half_t, wx1, y_hi, wz + half_t, c);
            } else {
                const float wx = static_cast<float>(wp.key.gx * CELL_M);
                const float wz0 = static_cast<float>(wp.key.gz * CELL_M) + u0;
                const float wz1 = static_cast<float>(wp.key.gz * CELL_M) + u1;
                append_box_both(mesh, is_exterior_wall, true, p_emit_categories, TRI_WALL,
                        wx - half_t, y_lo, wz0, wx + half_t, y_hi, wz1, c);
            }
        };

        switch (ek) {
            case WallKind::SolidWall:
                add_span_segment(0.0f, 2.0f, fy, cy, wcol);
                break;
            case WallKind::Fence: {
                float fence_lo = fy;
                if (wp.key.story == 0 && p_terrain_height) {
                    const double wx0 = static_cast<double>(wp.key.gx) * CELL_M;
                    const double wz0 = static_cast<double>(wp.key.gz) * CELL_M;
                    const double wx1 = (wp.key.axis == WallAxis::NorthEdge) ? (wx0 + CELL_M) : wx0;
                    const double wz1 = (wp.key.axis == WallAxis::NorthEdge) ? wz0 : (wz0 + CELL_M);
                    const double gy0 = query_ground_y(p_terrain_height, wx0, wz0, fy);
                    const double gy1 = query_ground_y(p_terrain_height, wx1, wz1, fy);
                    fence_lo = static_cast<float>(std::min({ static_cast<double>(fy), gy0 - FOUNDATION_EMBED_M, gy1 - FOUNDATION_EMBED_M }));
                }
                add_span_segment(0.0f, 2.0f, fence_lo, fy + 1.25f, wcol);
                break;
            }
            case WallKind::Doorway:
                // 两侧门垛 [0..0.45] 与 [1.55..2.0] + 门楣 [2.15..2.8]，中间 1.1 m × 2.15 m 真净空可穿行！
                add_span_segment(0.0f, 0.45f, fy, cy, wcol);
                add_span_segment(1.55f, 2.0f, fy, cy, wcol);
                add_span_segment(0.45f, 1.55f, fy + 2.15f, cy, wcol);
                if (wp.lock_mode == DoorLockMode::HardLocked) {
                    add_span_segment(0.46f, 1.54f, fy, fy + 2.14f, material_color(BuildMaterial::Timber, wp.health, 0.65f));
                }
                break;
            case WallKind::Window:
                add_span_segment(0.0f, 2.0f, fy, fy + 0.95f, wcol);
                add_span_segment(0.0f, 0.50f, fy + 0.95f, fy + 1.95f, wcol);
                add_span_segment(1.50f, 2.0f, fy + 0.95f, fy + 1.95f, wcol);
                add_span_segment(0.0f, 2.0f, fy + 1.95f, cy, wcol);
                break;
            case WallKind::BreachHole:
                add_span_segment(0.0f, 0.35f, fy, fy + 1.3f, wcol);
                add_span_segment(1.65f, 2.0f, fy, fy + 1.1f, wcol);
                break;
            case WallKind::FacilityPassThrough:
                add_span_segment(0.0f, 2.0f, fy, fy + 1.0f, wcol);
                add_span_segment(0.0f, 0.7f, fy + 1.0f, fy + 1.6f, wcol);
                add_span_segment(1.3f, 2.0f, fy + 1.0f, fy + 1.6f, wcol);
                add_span_segment(0.0f, 2.0f, fy + 1.6f, cy, wcol);
                break;
            case WallKind::None:
                break;
        }
    }

    // 3. 三形态设施与废墟物资堆实体网格（独立构筑物补画逐角探底石砌台基裙边！）
    for (const auto &kv : p_world.facilities()) {
        const Facility &fac = kv.second;
        if (fac.anchor_cell.gx < gx0 || fac.anchor_cell.gx >= gx1 ||
                fac.anchor_cell.gz < gz0 || fac.anchor_cell.gz >= gz1) {
            continue;
        }
        const float fy = static_cast<float>(fac.base_y_m + static_cast<double>(fac.anchor_cell.story) * STORY_H_M);
        const float x0 = static_cast<float>(fac.anchor_cell.gx * CELL_M);
        const float z0 = static_cast<float>(fac.anchor_cell.gz * CELL_M);
        const Color4f fcol = material_color(fac.material, std::max(0.2f, fac.health), 0.95f);

        if (fac.form == FacilityForm::IndoorPlaced) {
            append_box_both(mesh, false, true, p_emit_categories, TRI_FACILITY,
                    x0 + 0.55f, fy, z0 + 0.55f, x0 + 1.45f, fy + 0.85f, z0 + 1.45f, fcol);
        } else if (fac.form == FacilityForm::StandaloneStructure) {
            const float x1 = x0 + static_cast<float>(std::max<int16_t>(1, fac.span_x) * CELL_M);
            const float z1 = z0 + static_cast<float>(std::max<int16_t>(1, fac.span_z) * CELL_M);
            const float top_y = fy + static_cast<float>(std::max<int16_t>(1, fac.stories_high) * STORY_H_M);
            const float bx0 = x0 + static_cast<float>(STANDALONE_INSET_M);
            const float bz0 = z0 + static_cast<float>(STANDALONE_INSET_M);
            const float bx1 = x1 - static_cast<float>(STANDALONE_INSET_M);
            const float bz1 = z1 - static_cast<float>(STANDALONE_INSET_M);
            if (fac.anchor_cell.story == 0) {
                const std::vector<SupportSample> sups = compute_standalone_foundation_supports(fac, p_terrain_height);
                if (sups.size() == 4) {
                    const Color4f plinth_col = material_color(BuildMaterial::BrickStone, fac.health, 0.80f);
                    const std::array<float, 4> bots = {
                            static_cast<float>(sups[0].bottom_y),
                            static_cast<float>(sups[1].bottom_y),
                            static_cast<float>(sups[2].bottom_y),
                            static_cast<float>(sups[3].bottom_y),
                    };
                    append_plinth_both(mesh, true, true, p_emit_categories, TRI_FOUNDATION,
                            bx0, bz0, bx1, bz1, fy, bots, plinth_col);
                }
            }
            append_box_both(mesh, true, true, p_emit_categories, TRI_FACILITY,
                    bx0, fy, bz0, bx1, top_y, bz1, fcol);
        } else if (fac.form == FacilityForm::EnclosedVolume) {
            append_box_both(mesh, true, false, p_emit_categories, TRI_FACILITY,
                    x0 + 0.65f, fy, z0 + 0.65f, x0 + 1.35f, fy + 1.15f, z0 + 1.35f, fcol);
        }
    }

    for (const auto &kv : p_world.debris_piles()) {
        const DebrisPile &dp = kv.second;
        if (dp.cell.gx < gx0 || dp.cell.gx >= gx1 || dp.cell.gz < gz0 || dp.cell.gz >= gz1) {
            continue;
        }
        const float fy = static_cast<float>(dp.base_y_m + static_cast<double>(dp.cell.story) * STORY_H_M);
        const float x0 = static_cast<float>(dp.cell.gx * CELL_M);
        const float z0 = static_cast<float>(dp.cell.gz * CELL_M);
        const float h = static_cast<float>(std::clamp(0.25 + 0.015 * dp.total_amount(), 0.25, 1.35));
        append_box_both(mesh, false, false, p_emit_categories, TRI_DEBRIS,
                x0 + 0.35f, fy, z0 + 0.35f, x0 + 1.65f, fy + h, z0 + 1.65f,
                Color4f{ 0.58f, 0.49f, 0.31f, 1.0f });
    }

    return mesh;
}

} // namespace human::building
