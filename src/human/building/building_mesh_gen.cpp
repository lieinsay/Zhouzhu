#include "building_mesh_gen.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace human::building {

namespace {

struct Vec3f {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

struct Color4f {
    float r = 0.6f, g = 0.5f, b = 0.4f, a = 1.0f;
};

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
    if (p_collision) {
        p_collision->insert(p_collision->end(), {
                v0.x, v0.y, v0.z, v1.x, v1.y, v1.z, v2.x, v2.y, v2.z,
                v0.x, v0.y, v0.z, v2.x, v2.y, v2.z, v3.x, v3.y, v3.z,
        });
    }
}

void push_box(std::vector<float> &r_pos, std::vector<float> &r_nrm, std::vector<float> &r_col,
        std::vector<int32_t> &r_idx, std::vector<float> *p_collision,
        float x0, float y0, float z0, float x1, float y1, float z1, Color4f col) {
    if (x1 <= x0 || y1 <= y0 || z1 <= z0) {
        return;
    }
    // 顶面 (+Y) 与底面 (-Y)
    push_quad(r_pos, r_nrm, r_col, r_idx, p_collision,
            { x0, y1, z0 }, { x1, y1, z0 }, { x1, y1, z1 }, { x0, y1, z1 }, col);
    push_quad(r_pos, r_nrm, r_col, r_idx, p_collision,
            { x0, y0, z1 }, { x1, y0, z1 }, { x1, y0, z0 }, { x0, y0, z0 }, col);
    // 北 (-Z)、南 (+Z)、西 (-X)、东 (+X)
    push_quad(r_pos, r_nrm, r_col, r_idx, p_collision,
            { x1, y1, z0 }, { x0, y1, z0 }, { x0, y0, z0 }, { x1, y0, z0 }, col);
    push_quad(r_pos, r_nrm, r_col, r_idx, p_collision,
            { x0, y1, z1 }, { x1, y1, z1 }, { x1, y0, z1 }, { x0, y0, z1 }, col);
    push_quad(r_pos, r_nrm, r_col, r_idx, p_collision,
            { x0, y1, z0 }, { x0, y1, z1 }, { x0, y0, z1 }, { x0, y0, z0 }, col);
    push_quad(r_pos, r_nrm, r_col, r_idx, p_collision,
            { x1, y1, z1 }, { x1, y1, z0 }, { x1, y0, z0 }, { x1, y0, z1 }, col);
}

void append_box_both(ChunkBuildingMesh &m, bool include_in_shell, bool collidable,
        float x0, float y0, float z0, float x1, float y1, float z1, Color4f col) {
    push_box(m.positions, m.normals, m.colors, m.indices, collidable ? &m.collision_faces : nullptr,
            x0, y0, z0, x1, y1, z1, col);
    if (include_in_shell) {
        push_box(m.shell_positions, m.shell_normals, m.shell_colors, m.shell_indices, nullptr,
                x0, y0, z0, x1, y1, z1, col);
    }
}

double query_ground_y(const TerrainHeightFn &fn, double x, double z, double fallback_y) {
    if (fn) {
        const double ty = fn(x, z);
        if (std::isfinite(ty)) {
            return ty;
        }
    }
    return fallback_y;
}

} // namespace

ChunkBuildingMesh build_chunk_building_mesh(const BuildingWorld &p_world, Chunk2 p_chunk,
        const TerrainHeightFn &p_terrain_height) {
    ChunkBuildingMesh mesh;
    mesh.chunk = p_chunk;

    const int32_t gx0 = p_chunk.cx * CHUNK_CELLS;
    const int32_t gx1 = gx0 + CHUNK_CELLS;
    const int32_t gz0 = p_chunk.cz * CHUNK_CELLS;
    const int32_t gz1 = gz0 + CHUNK_CELLS;

    // 1. 地板、吊脚木桩架空柱（StiltPiers）、实心台基（PlinthBase）、屋顶与楼梯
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
            append_box_both(mesh, cp.cell.story == 0, true, x0, fy - 0.14f, z0, x1, fy, z1, floor_col);
        }

        // 0 改地吊脚木桩：四角立柱各自向下插到真实斜坡地形高程（陡坡上长短脚自适应！）
        if (cp.foundation == FoundationKind::StiltPiers) {
            const Color4f pier_col = material_color(BuildMaterial::Timber, cp.floor_health, 0.78f);
            const std::array<std::pair<float, float>, 4> corners = { {
                    { x0 + 0.18f, z0 + 0.18f },
                    { x1 - 0.18f, z0 + 0.18f },
                    { x0 + 0.18f, z1 - 0.18f },
                    { x1 - 0.18f, z1 - 0.18f },
            } };
            for (const auto &pt : corners) {
                const double gy = query_ground_y(p_terrain_height, pt.first, pt.second, fy - 1.2);
                const float bot = static_cast<float>(std::min(static_cast<double>(fy - 0.25f), gy - 0.15));
                append_box_both(mesh, true, true,
                        pt.first - 0.10f, bot, pt.second - 0.10f,
                        pt.first + 0.10f, fy - 0.12f, pt.second + 0.10f, pier_col);
            }
        } else if (cp.foundation == FoundationKind::PlinthBase) {
            const double gy0 = query_ground_y(p_terrain_height, x0, z0, fy - 0.8);
            const double gy1 = query_ground_y(p_terrain_height, x1, z1, fy - 0.8);
            const float bot = static_cast<float>(std::min({ static_cast<double>(fy - 0.3f), gy0 - 0.2, gy1 - 0.2 }));
            const Color4f plinth_col = material_color(BuildMaterial::BrickStone, cp.floor_health, 0.82f);
            append_box_both(mesh, true, true, x0, bot, z0, x1, fy - 0.14f, z1, plinth_col);
        }

        // 屋顶（平顶 / 双坡 / 单坡披水 / 草棚）
        if (cp.intact_roof()) {
            const float cy = static_cast<float>(cp.ceiling_y());
            const Color4f roof_col = material_color(cp.material, cp.roof_health, 0.72f);
            if (cp.roof == RoofKind::Flat || cp.roof == RoofKind::ThatchShed) {
                append_box_both(mesh, true, true, x0 - 0.12f, cy, z0 - 0.12f, x1 + 0.12f, cy + 0.18f, z1 + 0.12f, roof_col);
            } else if (cp.roof == RoofKind::GableNS) {
                const float xm = 0.5f * (x0 + x1);
                const float zm = 0.5f * (z0 + z1);
                (void)xm;
                // 北坡面与南坡面
                push_quad(mesh.positions, mesh.normals, mesh.colors, mesh.indices, &mesh.collision_faces,
                        { x0 - 0.1f, cy, z0 - 0.15f }, { x1 + 0.1f, cy, z0 - 0.15f },
                        { x1 + 0.1f, cy + 0.75f, zm }, { x0 - 0.1f, cy + 0.75f, zm }, roof_col);
                push_quad(mesh.positions, mesh.normals, mesh.colors, mesh.indices, &mesh.collision_faces,
                        { x1 + 0.1f, cy, z1 + 0.15f }, { x0 - 0.1f, cy, z1 + 0.15f },
                        { x0 - 0.1f, cy + 0.75f, zm }, { x1 + 0.1f, cy + 0.75f, zm }, roof_col);
                push_quad(mesh.shell_positions, mesh.shell_normals, mesh.shell_colors, mesh.shell_indices, nullptr,
                        { x0 - 0.1f, cy, z0 - 0.15f }, { x1 + 0.1f, cy, z0 - 0.15f },
                        { x1 + 0.1f, cy + 0.75f, zm }, { x0 - 0.1f, cy + 0.75f, zm }, roof_col);
                push_quad(mesh.shell_positions, mesh.shell_normals, mesh.shell_colors, mesh.shell_indices, nullptr,
                        { x1 + 0.1f, cy, z1 + 0.15f }, { x0 - 0.1f, cy, z1 + 0.15f },
                        { x0 - 0.1f, cy + 0.75f, zm }, { x1 + 0.1f, cy + 0.75f, zm }, roof_col);
            } else {
                // GableEW 或 LeanTo 统一输出抗雨斜顶板
                append_box_both(mesh, true, true, x0 - 0.12f, cy, z0 - 0.12f, x1 + 0.12f, cy + 0.42f, z1 + 0.12f, roof_col);
            }
        }

        // 楼梯踏步（4 级可行走碰撞踏步连接 story 与 story + 1）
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
                append_box_both(mesh, false, true, x0 + 0.35f, sy0, sz0, x1 - 0.35f, sy1, sz1, stair_col);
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
                append_box_both(mesh, is_exterior_wall, true, wx0, y_lo, wz - half_t, wx1, y_hi, wz + half_t, c);
            } else {
                const float wx = static_cast<float>(wp.key.gx * CELL_M);
                const float wz0 = static_cast<float>(wp.key.gz * CELL_M) + u0;
                const float wz1 = static_cast<float>(wp.key.gz * CELL_M) + u1;
                append_box_both(mesh, is_exterior_wall, true, wx - half_t, y_lo, wz0, wx + half_t, y_hi, wz1, c);
            }
        };

        switch (ek) {
            case WallKind::SolidWall:
                add_span_segment(0.0f, 2.0f, fy, cy, wcol);
                break;
            case WallKind::Fence:
                add_span_segment(0.0f, 2.0f, fy, fy + 1.25f, wcol);
                break;
            case WallKind::Doorway:
                // 两侧门垛 [0..0.45] 与 [1.55..2.0] + 门楣 [2.15..2.8]，中间 1.1 m × 2.15 m 真净空可穿行！
                add_span_segment(0.0f, 0.45f, fy, cy, wcol);
                add_span_segment(1.55f, 2.0f, fy, cy, wcol);
                add_span_segment(0.45f, 1.55f, fy + 2.15f, cy, wcol);
                if (wp.lock_mode == DoorLockMode::HardLocked) {
                    // 硬锁死时闭上厚门板碰撞阻挡
                    add_span_segment(0.46f, 1.54f, fy, fy + 2.14f, material_color(BuildMaterial::Timber, wp.health, 0.65f));
                }
                break;
            case WallKind::Window:
                // 窗台 [0..0.95] + 两侧窗框 + 窗楣 [1.95..2.8]
                add_span_segment(0.0f, 2.0f, fy, fy + 0.95f, wcol);
                add_span_segment(0.0f, 0.50f, fy + 0.95f, fy + 1.95f, wcol);
                add_span_segment(1.50f, 2.0f, fy + 0.95f, fy + 1.95f, wcol);
                add_span_segment(0.0f, 2.0f, fy + 1.95f, cy, wcol);
                break;
            case WallKind::BreachHole:
                // 残垣断壁：仅两侧残根，中间破口可穿行
                add_span_segment(0.0f, 0.35f, fy, fy + 1.3f, wcol);
                add_span_segment(1.65f, 2.0f, fy, fy + 1.1f, wcol);
                break;
            case WallKind::FacilityPassThrough:
                // 预留水轮传动轴孔 / 溜槽孔（离地 1.0~1.6 m 中央留 0.6m 孔洞，挡人通行）
                add_span_segment(0.0f, 2.0f, fy, fy + 1.0f, wcol);
                add_span_segment(0.0f, 0.7f, fy + 1.0f, fy + 1.6f, wcol);
                add_span_segment(1.3f, 2.0f, fy + 1.0f, fy + 1.6f, wcol);
                add_span_segment(0.0f, 2.0f, fy + 1.6f, cy, wcol);
                break;
            case WallKind::None:
                break;
        }
    }

    // 3. 三形态设施与废墟物资堆实体网格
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
            // 室内摆件（木箱 / 铁砧 / 火塘 / 床）
            append_box_both(mesh, false, true, x0 + 0.55f, fy, z0 + 0.55f, x0 + 1.45f, fy + 0.85f, z0 + 1.45f, fcol);
        } else if (fac.form == FacilityForm::StandaloneStructure) {
            // 独立大构筑物（高脚大圆粮囤 / 大砖窑 / 高炉 / 水井）
            const float x1 = x0 + static_cast<float>(std::max<int16_t>(1, fac.span_x) * CELL_M);
            const float z1 = z0 + static_cast<float>(std::max<int16_t>(1, fac.span_z) * CELL_M);
            const float top_y = fy + static_cast<float>(std::max<int16_t>(1, fac.stories_high) * STORY_H_M);
            append_box_both(mesh, true, true, x0 + 0.25f, fy, z0 + 0.25f, x1 - 0.25f, top_y, z1 - 0.25f, fcol);
        } else if (fac.form == FacilityForm::EnclosedVolume) {
            // 溜粮闸口 / 水池阀门框体
            append_box_both(mesh, true, false, x0 + 0.65f, fy, z0 + 0.65f, x0 + 1.35f, fy + 1.15f, z0 + 1.35f, fcol);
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
        append_box_both(mesh, false, false, x0 + 0.35f, fy, z0 + 0.35f, x0 + 1.65f, fy + h, z0 + 1.65f,
                Color4f{ 0.58f, 0.49f, 0.31f, 1.0f });
    }

    return mesh;
}

} // namespace human::building
