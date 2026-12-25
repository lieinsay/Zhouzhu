#include "world_compose/container_water_mesh.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace zhouzhu::world_compose {
namespace {

namespace cw = zhouzhu::liquid_water::container;
namespace isl = skyisle::island;

constexpr double kPi = 3.14159265358979323846;
constexpr double kGravity = 9.81;
constexpr int kRenderCrossCols = 7; // 左岸线(d=0) + 5 个均匀内部湿点 + 右岸线(d=0)
constexpr int kCanalCrossCols = 5;  // 左坡岸线(d=0) + 左槽底脚 + 槽心 + 右槽底脚 + 右坡岸线(d=0)
constexpr int kFallCrossCols = 5;   // 5 列弧形水帘断面

using Vec3f = std::array<float, 3>;
using Vec4f = std::array<float, 4>;
using Vec2f = std::array<float, 2>;

Vec3f cross3(const Vec3f &a, const Vec3f &b) noexcept {
    return {
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    };
}

Vec3f sub3(const Vec3f &a, const Vec3f &b) noexcept {
    return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
}

float dot3(const Vec3f &a, const Vec3f &b) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Vec3f normalize3(double x, double y, double z) noexcept {
    const double n = std::sqrt(x * x + y * y + z * z);
    if (n <= 1e-9) return {0.0f, 1.0f, 0.0f};
    return {static_cast<float>(x / n), static_cast<float>(y / n), static_cast<float>(z / n)};
}

// Godot 4 ArrayMesh 正面法线约定为 (p0 - p2) x (p0 - p1) = (p2 - p0) x (p1 - p0)。
// 按目标外法线自动对齐顶点绕向，确保 island_water.gdshader 中水面上方观察时 FRONT_FACING == true。
void emit_tri_facing(const std::vector<Vec3f> &positions, std::vector<int32_t> &indices,
        int32_t i0, int32_t i1, int32_t i2, const Vec3f &desired_normal) {
    const Vec3f e1 = sub3(positions[static_cast<size_t>(i1)], positions[static_cast<size_t>(i0)]);
    const Vec3f e2 = sub3(positions[static_cast<size_t>(i2)], positions[static_cast<size_t>(i0)]);
    const Vec3f godot_face_n = cross3(e2, e1);
    if (dot3(godot_face_n, desired_normal) < 0.0f) {
        indices.push_back(i0);
        indices.push_back(i2);
        indices.push_back(i1);
    } else {
        indices.push_back(i0);
        indices.push_back(i1);
        indices.push_back(i2);
    }
}

void emit_quad_facing(const std::vector<Vec3f> &positions, std::vector<int32_t> &indices,
        int32_t i0, int32_t i1, int32_t i2, int32_t i3, const Vec3f &desired_normal) {
    emit_tri_facing(positions, indices, i0, i1, i2, desired_normal);
    emit_tri_facing(positions, indices, i0, i2, i3, desired_normal);
}

int32_t add_surface_vert(WaterSurfaceMeshData &m, const Vec3f &pos, const Vec3f &nrm,
        const Vec4f &tan, const Vec4f &c0) {
    const int32_t idx = static_cast<int32_t>(m.positions.size());
    m.positions.push_back(pos);
    m.normals.push_back(nrm);
    m.tangents.push_back(tan);
    m.custom0.push_back(c0);
    m.custom1.push_back({0.0f, 0.0f, 0.0f, 1.0f});
    return idx;
}

int32_t add_fall_vert(WaterfallMeshData &m, const Vec3f &pos, const Vec3f &nrm,
        const Vec2f &uv, const Vec4f &c0) {
    const int32_t idx = static_cast<int32_t>(m.positions.size());
    m.positions.push_back(pos);
    m.normals.push_back(nrm);
    m.uvs.push_back(uv);
    m.custom0.push_back(c0);
    return idx;
}

int32_t add_struct_vert(StructureOverlayMeshData &m, const Vec3f &pos, const Vec3f &nrm,
        const Vec4f &col) {
    const int32_t idx = static_cast<int32_t>(m.positions.size());
    m.positions.push_back(pos);
    m.normals.push_back(nrm);
    m.colors.push_back(col);
    return idx;
}

void emit_struct_quad(StructureOverlayMeshData &m,
        const Vec3f &p0, const Vec3f &p1, const Vec3f &p2, const Vec3f &p3,
        const Vec3f &outward_hint, const Vec4f &c0, const Vec4f &c1,
        const Vec4f &c2, const Vec4f &c3) {
    Vec3f n = cross3(sub3(p2, p0), sub3(p1, p0));
    if (dot3(n, outward_hint) < 0.0f) {
        n = {-n[0], -n[1], -n[2]};
    }
    n = normalize3(n[0], n[1], n[2]);
    const int32_t i0 = add_struct_vert(m, p0, n, c0);
    const int32_t i1 = add_struct_vert(m, p1, n, c1);
    const int32_t i2 = add_struct_vert(m, p2, n, c2);
    const int32_t i3 = add_struct_vert(m, p3, n, c3);
    emit_quad_facing(m.positions, m.indices, i0, i1, i2, i3, n);
}

void station_unit_tangent(const isl::ContinuousReach &rc, int32_t j, double &r_tx, double &r_tz) noexcept {
    const int32_t ns = static_cast<int32_t>(rc.stations.size());
    if (ns <= 0) {
        r_tx = 1.0;
        r_tz = 0.0;
        return;
    }
    const int32_t idx = std::clamp<int32_t>(j, 0, ns - 1);
    const auto &st = rc.stations[static_cast<size_t>(idx)];
    double tx = st.tx;
    double tz = st.tz;
    double tnorm = std::hypot(tx, tz);
    if (tnorm <= 1e-6 && ns >= 2) {
        const int32_t ja = std::max<int32_t>(0, idx - 1);
        const int32_t jb = std::min<int32_t>(ns - 1, idx + 1);
        tx = rc.stations[static_cast<size_t>(jb)].x - rc.stations[static_cast<size_t>(ja)].x;
        tz = rc.stations[static_cast<size_t>(jb)].z - rc.stations[static_cast<size_t>(ja)].z;
        tnorm = std::hypot(tx, tz);
    }
    if (tnorm > 1e-6) {
        r_tx = tx / tnorm;
        r_tz = tz / tnorm;
    } else {
        r_tx = 1.0;
        r_tz = 0.0;
    }
}

inline double cross_col_offset_m(int col_idx, double half_max_w) noexcept {
    return ((static_cast<double>(col_idx) / 4.0) - 1.0) * half_max_w;
}

ReachCrossSectionCache sample_station_cross_section(
        const isl::IslandBody3D &body,
        const isl::ContinuousReach &rc,
        int32_t station_idx,
        uint32_t &r_sample_calls) {
    ReachCrossSectionCache cs;
    cs.station_idx = station_idx;
    const auto &st = rc.stations[static_cast<size_t>(station_idx)];
    const double half_max_w = std::clamp(std::max(st.w_bf_m * 0.9, st.w_fp_m * 0.55), 2.5, 45.0);
    cs.half_max_w = static_cast<float>(half_max_w);

    double tx = 1.0;
    double tz = 0.0;
    station_unit_tangent(rc, station_idx, tx, tz);
    const double lx = -tz;
    const double lz = tx;

    uint16_t mask = 0;
    for (int col = 0; col < ReachCrossSectionCache::kCols; ++col) {
        const double off = cross_col_offset_m(col, half_max_w);
        const double sx = st.x + lx * off;
        const double sz = st.z + lz * off;
        const auto surf = body.sample_collision_surface(sx, sz);
        ++r_sample_calls;

        const double gy = std::isfinite(surf.ground_y) ? surf.ground_y : st.z_thalweg;
        const double cd = std::isfinite(surf.coast_dist_m) ? surf.coast_dist_m : -1000.0;
        cs.ground_y[static_cast<size_t>(col)] = static_cast<float>(gy);
        cs.coast_dist_m[static_cast<size_t>(col)] = static_cast<float>(cd);
        if (surf.land) {
            mask |= static_cast<uint16_t>(1u << col);
        }
        if (col == 4) {
            cs.center_land = surf.land;
            cs.center_coast_dist_m = static_cast<float>(cd);
            cs.center_bed_y = static_cast<float>(std::min(st.z_thalweg, gy));
        }
    }
    cs.land_mask = mask;
    return cs;
}

LakeTerrainGrid build_lake_terrain_grid(
        const isl::IslandBody3D &body,
        int32_t lake_id,
        uint32_t &r_sample_calls) {
    LakeTerrainGrid grid;
    grid.lake_id = lake_id;
    if (lake_id < 0 || static_cast<size_t>(lake_id) >= body.lakes.size()) {
        return grid;
    }

    const auto &lk = body.spatial_lake(static_cast<size_t>(lake_id));
    if (!(std::isfinite(lk.west) && std::isfinite(lk.east) &&
          std::isfinite(lk.north) && std::isfinite(lk.south))) {
        return grid;
    }

    grid.west_m = std::min(lk.west, lk.east) - 16.0;
    grid.east_m = std::max(lk.west, lk.east) + 16.0;
    grid.north_m = std::min(lk.north, lk.south) - 16.0;
    grid.south_m = std::max(lk.north, lk.south) + 16.0;

    const double span_x = std::max(8.0, grid.east_m - grid.west_m);
    const double span_z = std::max(8.0, grid.south_m - grid.north_m);
    const double cell_m = std::clamp(std::max(span_x, span_z) / 80.0, 4.0, 12.0);

    grid.cols = std::clamp<int32_t>(static_cast<int32_t>(std::ceil(span_x / cell_m)) + 1, 2, 85);
    grid.rows = std::clamp<int32_t>(static_cast<int32_t>(std::ceil(span_z / cell_m)) + 1, 2, 85);
    grid.step_x_m = span_x / static_cast<double>(grid.cols - 1);
    grid.step_z_m = span_z / static_cast<double>(grid.rows - 1);

    const size_t total = static_cast<size_t>(grid.rows) * static_cast<size_t>(grid.cols);
    grid.ground_y.assign(total, 0.0f);
    grid.barrier_y.assign(total, 0.0f);
    grid.land.assign(total, 0u);

    const size_t access_total = (lk.access.rows > 0 && lk.access.cols > 0)
            ? (static_cast<size_t>(lk.access.rows) * static_cast<size_t>(lk.access.cols))
            : 0u;
    const bool has_access = !lk.access.head.empty() && lk.access.step > 0.0 &&
            lk.access.cols >= 2 && lk.access.rows >= 2 &&
            lk.access.head.size() >= access_total;
    const bool has_spill_loss = !lk.access.spill_loss.empty() && lk.access.step > 0.0 &&
            lk.access.cols >= 2 && lk.access.rows >= 2 &&
            lk.access.spill_loss.size() >= access_total;
    const double dry_barrier = lk.natural_flood_ceiling_m() + 2.0;

    for (int32_t r = 0; r < grid.rows; ++r) {
        const double gz = grid.north_m + static_cast<double>(r) * grid.step_z_m;
        for (int32_t c = 0; c < grid.cols; ++c) {
            const double gx = grid.west_m + static_cast<double>(c) * grid.step_x_m;
            const auto surf = body.sample_collision_surface(gx, gz);
            ++r_sample_calls;

            const size_t idx = static_cast<size_t>(r) * static_cast<size_t>(grid.cols) + static_cast<size_t>(c);
            const bool valid_land = surf.land && std::isfinite(surf.ground_y) && surf.coast_dist_m > 0.25;
            grid.land[idx] = valid_land ? 1u : 0u;
            const double gy = std::isfinite(surf.ground_y) ? surf.ground_y : (lk.spill_m + 50.0);
            grid.ground_y[idx] = static_cast<float>(gy);

            double by = gy;
            if (!valid_land) {
                by = std::max(gy, dry_barrier);
            } else if (has_access) {
                const double acc = isl::lake_storage::sample_lake_access(lk, gx, gz);
                const double loss = has_spill_loss ? isl::lake_storage::sample_lake_spill_loss(lk, gx, gz) : 0.0;
                const double clean_acc = std::isfinite(acc) ? acc : dry_barrier;
                const double clean_loss = (std::isfinite(loss) && loss > 0.0) ? loss : 0.0;
                by = std::max(gy, clean_acc + clean_loss);
            } else if (has_spill_loss) {
                const double loss = isl::lake_storage::sample_lake_spill_loss(lk, gx, gz);
                if (std::isfinite(loss) && loss > 0.0) {
                    by = gy + loss;
                }
            }
            grid.barrier_y[idx] = static_cast<float>(by);
        }
    }

    // 若某湖缺少 access 可达水头表，回退使用盆心与 core_pts 2D BFS 连通漫水掩码抬高外谷 barrier_y（保持 ground_y 真实床高不变）
    if (!has_access) {
        const double flood_ceil = std::max(lk.spill_m + 1.8, lk.natural_flood_ceiling_m());
        std::vector<uint8_t> conn(total, 0u);
        std::vector<int32_t> bfs_q;
        bfs_q.reserve(total);

        auto try_seed = [&](double px, double pz) {
            if (!std::isfinite(px) || !std::isfinite(pz)) return;
            const int32_t cc = std::clamp<int32_t>(
                    static_cast<int32_t>(std::llround((px - grid.west_m) / grid.step_x_m)), 0, grid.cols - 1);
            const int32_t cr = std::clamp<int32_t>(
                    static_cast<int32_t>(std::llround((pz - grid.north_m) / grid.step_z_m)), 0, grid.rows - 1);
            for (int32_t dr = -1; dr <= 1; ++dr) {
                for (int32_t dc = -1; dc <= 1; ++dc) {
                    const int32_t nr = cr + dr;
                    const int32_t nc = cc + dc;
                    if (nr < 0 || nr >= grid.rows || nc < 0 || nc >= grid.cols) continue;
                    const size_t ni = static_cast<size_t>(nr) * static_cast<size_t>(grid.cols) + static_cast<size_t>(nc);
                    if (grid.land[ni] && !conn[ni] && static_cast<double>(grid.barrier_y[ni]) <= flood_ceil + 1.0) {
                        conn[ni] = 1u;
                        bfs_q.push_back(static_cast<int32_t>(ni));
                    }
                }
            }
        };

        try_seed(lk.cx, lk.cz);
        for (const auto &cp : lk.core_pts) {
            try_seed(cp[0], cp[1]);
        }

        size_t qh = 0;
        size_t basin_wet_cells = 0;
        while (qh < bfs_q.size()) {
            const int32_t cur = bfs_q[qh++];
            if (static_cast<double>(grid.barrier_y[static_cast<size_t>(cur)]) <= lk.spill_m + 0.5) {
                ++basin_wet_cells;
            }
            const int32_t r = cur / grid.cols;
            const int32_t c = cur % grid.cols;
            for (int32_t dr = -1; dr <= 1; ++dr) {
                for (int32_t dc = -1; dc <= 1; ++dc) {
                    if (dr == 0 && dc == 0) continue;
                    const int32_t nr = r + dr;
                    const int32_t nc = c + dc;
                    if (nr < 0 || nr >= grid.rows || nc < 0 || nc >= grid.cols) continue;
                    const size_t ni = static_cast<size_t>(nr) * static_cast<size_t>(grid.cols) + static_cast<size_t>(nc);
                    if (grid.land[ni] && !conn[ni] && static_cast<double>(grid.barrier_y[ni]) <= flood_ceil + 0.6) {
                        conn[ni] = 1u;
                        bfs_q.push_back(static_cast<int32_t>(ni));
                    }
                }
            }
        }

        if (basin_wet_cells > 0) {
            for (size_t i = 0; i < total; ++i) {
                if (grid.land[i] && !conn[i] && static_cast<double>(grid.barrier_y[i]) <= flood_ceil) {
                    grid.barrier_y[i] = static_cast<float>(flood_ceil + 1.5);
                }
            }
        }
    }
    return grid;
}

std::vector<std::vector<int32_t>> compute_reach_cuts(
        const isl::IslandBody3D &body,
        const cw::IslandAdapterOptions &opts) {
    const int32_t R = static_cast<int32_t>(body.reaches.size());
    std::vector<std::vector<int32_t>> incoming_stations(static_cast<size_t>(R));
    for (int32_t r = 0; r < R; ++r) {
        const auto &rc = body.reaches[static_cast<size_t>(r)];
        if (rc.down_reach >= 0 && rc.down_reach < R) {
            const int32_t dst_ns = static_cast<int32_t>(
                    body.reaches[static_cast<size_t>(rc.down_reach)].stations.size());
            if (dst_ns > 0) {
                incoming_stations[static_cast<size_t>(rc.down_reach)].push_back(
                        std::clamp<int32_t>(rc.down_station, 0, dst_ns - 1));
            }
        }
    }

    const int32_t min_spacing = std::max<int32_t>(1, opts.min_cut_spacing_stations);
    const double max_seg_m = (std::isfinite(opts.max_reach_segment_m) && opts.max_reach_segment_m >= 100.0)
            ? opts.max_reach_segment_m
            : 3000.0;

    std::vector<std::vector<int32_t>> reach_cuts(static_cast<size_t>(R));
    for (int32_t r = 0; r < R; ++r) {
        const auto &rc = body.reaches[static_cast<size_t>(r)];
        const int32_t ns = static_cast<int32_t>(rc.stations.size());
        std::vector<int32_t> final_cuts;
        if (ns <= 1) {
            final_cuts = {0, 0};
        } else {
            std::vector<int32_t> raw_cuts = {0, ns - 1};
            for (int32_t ds : incoming_stations[static_cast<size_t>(r)]) {
                raw_cuts.push_back(std::clamp<int32_t>(ds, 0, ns - 1));
            }
            if ((rc.is_main_stem || rc.order >= 2) &&
                    rc.into_cavity >= 0 && rc.from_cavity == rc.into_cavity &&
                    rc.sink_station >= 0 && rc.spring_station > rc.sink_station &&
                    (rc.spring_station - rc.sink_station) >= 150) {
                raw_cuts.push_back(std::clamp<int32_t>(rc.sink_station, 0, ns - 1));
                raw_cuts.push_back(std::clamp<int32_t>(rc.spring_station, 0, ns - 1));
            }
            std::sort(raw_cuts.begin(), raw_cuts.end());
            raw_cuts.erase(std::unique(raw_cuts.begin(), raw_cuts.end()), raw_cuts.end());

            std::vector<int32_t> merged = {0};
            for (int32_t c : raw_cuts) {
                if (c <= 0 || c >= ns - 1) continue;
                if (c - merged.back() >= min_spacing && (ns - 1) - c >= min_spacing) {
                    merged.push_back(c);
                }
            }
            merged.push_back(ns - 1);

            final_cuts.push_back(0);
            for (size_t m = 0; m + 1 < merged.size(); ++m) {
                const int32_t c0 = merged[m];
                const int32_t c1 = merged[m + 1];
                const double span_m = std::max(0.0, rc.stations[static_cast<size_t>(c1)].s_m -
                        rc.stations[static_cast<size_t>(c0)].s_m);
                int32_t n_sub = (span_m > max_seg_m && (c1 - c0) >= 2)
                        ? static_cast<int32_t>(std::ceil(span_m / max_seg_m))
                        : 1;
                n_sub = std::clamp<int32_t>(n_sub, 1, std::max<int32_t>(1, c1 - c0));
                for (int32_t s = 1; s <= n_sub; ++s) {
                    const int32_t cut_st = (s == n_sub)
                            ? c1
                            : (c0 + static_cast<int32_t>(std::llround(static_cast<double>(c1 - c0) * s / n_sub)));
                    if (cut_st > final_cuts.back()) {
                        final_cuts.push_back(cut_st);
                    }
                }
            }
            if (final_cuts.back() != ns - 1) {
                final_cuts.push_back(ns - 1);
            }
        }
        reach_cuts[static_cast<size_t>(r)] = std::move(final_cuts);
    }
    return reach_cuts;
}

double container_surface_area_m2(const cw::ContainerDef &cd, double volume_m3) {
    if (cd.knots.empty()) return 0.0;
    if (volume_m3 <= 0.0) return std::max(0.0, cd.knots.front().area_m2);
    const int32_t k = cw::find_knot_interval(cd, volume_m3);
    const cw::LinearProp p = cw::eval_linear_prop(cd, k);
    return std::max(0.0, p.a0 + p.da_dv * volume_m3);
}

// 点到折线段最近点距离辅助（用于定位水渠进水端与源河槽方向）
void project_to_seg2d(double px, double pz, double ax, double az, double bx, double bz,
        double &r_cx, double &r_cz, double &r_dist) noexcept {
    const double dx = bx - ax;
    const double dz = bz - az;
    const double len2 = dx * dx + dz * dz;
    double t = 0.0;
    if (len2 > 1e-12) {
        t = std::clamp(((px - ax) * dx + (pz - az) * dz) / len2, 0.0, 1.0);
    }
    r_cx = ax + dx * t;
    r_cz = az + dz * t;
    r_dist = std::hypot(px - r_cx, pz - r_cz);
}

struct LakeCorner {
    int32_t c = 0;
    int32_t r = 0;
    double x = 0.0;
    double z = 0.0;
    double ground_d = -1.0; // 真实光学水深 head_m - ground_y
    double d = -1.0;        // 入湖门槛判定值 head_m - barrier_y（> 0 为湿，<= 0 为干；离岛固定为 -1.0）
    bool wet = false;
};

template <typename GetWetVertFn, typename GetShoreVertFn>
void emit_marching_lake_triangle(
        WaterSurfaceMeshData &r_surface,
        const LakeCorner &a,
        const LakeCorner &b,
        const LakeCorner &c,
        const Vec3f &up_nrm,
        GetWetVertFn &&get_wet_v,
        GetShoreVertFn &&get_shore_v) {
    const int wet_cnt = (a.wet ? 1 : 0) + (b.wet ? 1 : 0) + (c.wet ? 1 : 0);
    if (wet_cnt == 0) return;

    if (wet_cnt == 3) {
        const int32_t i0 = get_wet_v(a);
        const int32_t i1 = get_wet_v(b);
        const int32_t i2 = get_wet_v(c);
        emit_tri_facing(r_surface.positions, r_surface.indices, i0, i1, i2, up_nrm);
        return;
    }

    const std::array<const LakeCorner *, 3> pts = {&a, &b, &c};
    if (wet_cnt == 1) {
        int wi = a.wet ? 0 : (b.wet ? 1 : 2);
        const LakeCorner &w = *pts[static_cast<size_t>(wi)];
        const LakeCorner &d1 = *pts[static_cast<size_t>((wi + 1) % 3)];
        const LakeCorner &d2 = *pts[static_cast<size_t>((wi + 2) % 3)];
        const int32_t iw = get_wet_v(w);
        const int32_t is1 = get_shore_v(w, d1);
        const int32_t is2 = get_shore_v(w, d2);
        emit_tri_facing(r_surface.positions, r_surface.indices, iw, is1, is2, up_nrm);
        return;
    }

    // wet_cnt == 2
    int di = !a.wet ? 0 : (!b.wet ? 1 : 2);
    const LakeCorner &dry = *pts[static_cast<size_t>(di)];
    const LakeCorner &w1 = *pts[static_cast<size_t>((di + 1) % 3)];
    const LakeCorner &w2 = *pts[static_cast<size_t>((di + 2) % 3)];
    const int32_t iw1 = get_wet_v(w1);
    const int32_t is1 = get_shore_v(w1, dry);
    const int32_t is2 = get_shore_v(w2, dry);
    const int32_t iw2 = get_wet_v(w2);
    emit_quad_facing(r_surface.positions, r_surface.indices, iw1, is1, is2, iw2, up_nrm);
}

} // namespace

double compute_container_effective_flow_m3s(
        const cw::ContainerWorld &world,
        const cw::WorldState &state,
        const cw::IslandContainerModel &model,
        int32_t container_idx,
        int32_t primary_door_idx) {
    if (container_idx < 0) return 0.0;
    const auto &g = world.graph();
    if (static_cast<size_t>(container_idx) >= g.containers.size() ||
            g.containers[static_cast<size_t>(container_idx)].retired) {
        return 0.0;
    }

    double q_in = 0.0;
    double q_out = 0.0;
    bool has_out_door = false;

    for (size_t e = 0; e < g.doors.size(); ++e) {
        const auto &dd = g.doors[e];
        if (dd.retired) continue;
        if (e < model.door_geom.size() && model.door_geom[e].is_bypass) continue;

        if (dd.a == container_idx) {
            const bool is_side_parcel = (dd.b >= 0 && static_cast<size_t>(dd.b) < g.containers.size() &&
                    g.containers[static_cast<size_t>(dd.b)].name.rfind("P-", 0) == 0);
            if (!is_side_parcel) {
                has_out_door = true;
            }
            const double q = world.door_flow_rate_m3s(state, static_cast<int32_t>(e));
            if (q > 0.0) {
                if (!is_side_parcel) q_out += q;
            } else if (dd.two_way && q < 0.0) {
                if (!is_side_parcel) q_in += (-q);
            }
        } else if (dd.b == container_idx) {
            const bool is_side_parcel = (dd.a >= 0 && static_cast<size_t>(dd.a) < g.containers.size() &&
                    g.containers[static_cast<size_t>(dd.a)].name.rfind("P-", 0) == 0);
            const double q = world.door_flow_rate_m3s(state, static_cast<int32_t>(e));
            if (q > 0.0) {
                if (!is_side_parcel) q_in += q;
            } else if (dd.two_way && q < 0.0) {
                if (!is_side_parcel) {
                    has_out_door = true;
                    q_out += (-q);
                }
            }
        }
    }

    // 若下游主门已关断或被夯土拦河坝截断且当前尚未越顶出流（q_out <= 1e-4），保持真实静水流速
    if (primary_door_idx >= 0 &&
            static_cast<size_t>(primary_door_idx) < g.doors.size() &&
            static_cast<size_t>(primary_door_idx) < state.doors.size()) {
        const auto &pd_def = g.doors[static_cast<size_t>(primary_door_idx)];
        const auto &pd_st = state.doors[static_cast<size_t>(primary_door_idx)];
        const bool door_blocked = pd_def.retired ||
                (pd_st.conductance <= 1e-3) ||
                (pd_def.erodible_boundary && q_out <= 1e-4);
        if (door_blocked && q_out <= 1e-4) {
            return std::max(0.0, q_out);
        }
    } else if (!has_out_door && q_out <= 1e-4) {
        return std::max(0.0, q_out);
    }

    if (q_out > 1e-4 && q_in > 1e-4) {
        return 0.5 * (q_in + q_out);
    }
    return std::max(q_in, q_out);
}

MeshTopoBinding build_mesh_topo_binding(
        const isl::IslandBody3D &body,
        const cw::IslandContainerModel &model,
        const cw::IslandAdapterOptions &opts) {
    const auto t0 = std::chrono::steady_clock::now();

    MeshTopoBinding out;
    const auto &g = model.graph;

    std::unordered_map<std::string, int32_t> name_to_cid;
    name_to_cid.reserve(g.containers.size());
    for (size_t i = 0; i < g.containers.size(); ++i) {
        name_to_cid.emplace(g.containers[i].name, static_cast<int32_t>(i));
    }

    const int32_t L = static_cast<int32_t>(body.lakes.size());
    out.lake_containers.assign(static_cast<size_t>(L), -1);
    for (int32_t l = 0; l < L; ++l) {
        const std::string lname = "L" + std::to_string(l);
        const auto it = name_to_cid.find(lname);
        if (it != name_to_cid.end()) {
            out.lake_containers[static_cast<size_t>(l)] = it->second;
        } else if (static_cast<size_t>(l) < g.containers.size()) {
            out.lake_containers[static_cast<size_t>(l)] = l;
        }
    }

    const auto reach_cuts = compute_reach_cuts(body, opts);
    const int32_t R = static_cast<int32_t>(body.reaches.size());
    out.door_to_reach_id.assign(g.doors.size(), -1);
    out.reach_lips.resize(static_cast<size_t>(std::max<int32_t>(0, R)));

    for (int32_t r = 0; r < R; ++r) {
        const auto &rc = body.reaches[static_cast<size_t>(r)];
        if (rc.stations.empty()) continue;
        const auto &cuts = reach_cuts[static_cast<size_t>(r)];
        const int32_t k_count = std::max<int32_t>(1, static_cast<int32_t>(cuts.size()) - 1);

        // 检查当前 opts 切分数是否与 model.graph 中 R{r}* 容器数量严格一致；若不一致则按几何端点回退匹配
        std::vector<int32_t> r_cids;
        const std::string base_name = "R" + std::to_string(r);
        if (k_count == 1) {
            if (auto it = name_to_cid.find(base_name); it != name_to_cid.end()) {
                r_cids.push_back(it->second);
            }
        }
        if (r_cids.empty()) {
            for (int32_t k = 1;; ++k) {
                auto it = name_to_cid.find(base_name + "-" + std::to_string(k));
                if (it == name_to_cid.end()) break;
                r_cids.push_back(it->second);
            }
            if (r_cids.empty()) {
                if (auto it = name_to_cid.find(base_name); it != name_to_cid.end()) {
                    r_cids.push_back(it->second);
                }
            }
        }

        const int32_t actual_k = static_cast<int32_t>(r_cids.size());
        if (actual_k <= 0) continue;

        for (int32_t k = 0; k < actual_k; ++k) {
            ReachSegMeshSpan sp;
            sp.record_id = r;
            sp.seg_idx = k;
            sp.seg_count = actual_k;
            sp.container_idx = r_cids[static_cast<size_t>(k)];

            if (actual_k == k_count && static_cast<size_t>(k + 1) < cuts.size()) {
                sp.st_lo = cuts[static_cast<size_t>(k)];
                sp.st_hi = cuts[static_cast<size_t>(k + 1)];
            } else if (static_cast<size_t>(sp.container_idx) < model.container_geom.size()) {
                const auto &cg = model.container_geom[static_cast<size_t>(sp.container_idx)];
                int32_t best_lo = 0;
                int32_t best_hi = static_cast<int32_t>(rc.stations.size()) - 1;
                double d_lo = 1e30;
                double d_hi = 1e30;
                for (int32_t si = 0; si < static_cast<int32_t>(rc.stations.size()); ++si) {
                    const double dl = std::hypot(rc.stations[static_cast<size_t>(si)].x - cg.x0_m,
                            rc.stations[static_cast<size_t>(si)].z - cg.z0_m);
                    if (dl < d_lo) {
                        d_lo = dl;
                        best_lo = si;
                    }
                    const double dh = std::hypot(rc.stations[static_cast<size_t>(si)].x - cg.x1_m,
                            rc.stations[static_cast<size_t>(si)].z - cg.z1_m);
                    if (dh < d_hi) {
                        d_hi = dh;
                        best_hi = si;
                    }
                }
                if (best_lo > best_hi) std::swap(best_lo, best_hi);
                sp.st_lo = best_lo;
                sp.st_hi = best_hi;
            }

            // 定位该子容器的主下游门（优先非旁路、非侧向干滩 P-* 的串联/汇流/离岛门）
            for (size_t e = 0; e < g.doors.size(); ++e) {
                const auto &dd = g.doors[e];
                if (dd.retired || dd.a != sp.container_idx) continue;
                if (e < model.door_geom.size() && model.door_geom[e].is_bypass) continue;
                if (dd.b >= 0 && static_cast<size_t>(dd.b) < g.containers.size() &&
                        g.containers[static_cast<size_t>(dd.b)].name.rfind("P-", 0) == 0) {
                    continue;
                }
                sp.downstream_door_idx = static_cast<int32_t>(e);
                if (dd.feeds_waterfall && k == actual_k - 1) {
                    out.door_to_reach_id[e] = r;
                }
                break;
            }

            out.reach_spans.push_back(std::move(sp));
        }
    }

    // -----------------------------------------------------------------------
    // 1. 定位所有 feeds_waterfall 外流河道的真实崖唇站 lip_station_idx，钳制河道末跨并预缓存抛物线地形剖面
    // -----------------------------------------------------------------------
    uint32_t lip_sample_calls = 0;
    for (int32_t r = 0; r < R; ++r) {
        bool has_wf_door = false;
        for (int32_t mapped_r : out.door_to_reach_id) {
            if (mapped_r == r) {
                has_wf_door = true;
                break;
            }
        }
        if (!has_wf_door) continue;

        const auto &rc = body.reaches[static_cast<size_t>(r)];
        const int32_t ns = static_cast<int32_t>(rc.stations.size());
        if (ns <= 0) continue;

        // 从末尾寻找最后一个仍处于岛内陆地 (surf.land && coast_dist_m > 0.3) 的站点 lip_idx，绝不向内陆提前回退截断河道
        int32_t lip_idx = -1;
        isl::ContinuousSurfaceSample lip_surf{};
        for (int32_t j = ns - 1; j >= 0; --j) {
            const auto &st = rc.stations[static_cast<size_t>(j)];
            const auto surf = body.sample_collision_surface(st.x, st.z);
            ++lip_sample_calls;
            if (surf.land && surf.coast_dist_m > 0.3) {
                lip_idx = j;
                lip_surf = surf;
                break;
            }
        }
        if (lip_idx < 0) {
            lip_idx = ns - 1;
            const auto &st = rc.stations[static_cast<size_t>(lip_idx)];
            lip_surf = body.sample_collision_surface(st.x, st.z);
            ++lip_sample_calls;
        }

        // 仅剔除越过海岸线 (> lip_idx) 的离岛尾点，确保末个陆上站 lip_idx 始终被纳入预采样断面
        for (auto &sp : out.reach_spans) {
            if (sp.record_id != r) continue;
            if (sp.st_hi > lip_idx) {
                sp.st_hi = lip_idx;
            }
            if (sp.st_lo > sp.st_hi) {
                sp.st_lo = sp.st_hi;
            }
        }

        const auto &lip_st = rc.stations[static_cast<size_t>(lip_idx)];

        double dir_x = 1.0;
        double dir_z = 0.0;
        station_unit_tangent(rc, lip_idx, dir_x, dir_z);

        // 结合岸距外法向校准出流切向，确保沿岸或背岸端盖也能准确朝向岛外悬崖推进
        const double cd_xm = body.sample_collision_surface(lip_st.x - 1.5, lip_st.z).coast_dist_m;
        const double cd_xp = body.sample_collision_surface(lip_st.x + 1.5, lip_st.z).coast_dist_m;
        const double cd_zm = body.sample_collision_surface(lip_st.x, lip_st.z - 1.5).coast_dist_m;
        const double cd_zp = body.sample_collision_surface(lip_st.x, lip_st.z + 1.5).coast_dist_m;
        lip_sample_calls += 4;
        const double gx = cd_xm - cd_xp;
        const double gz = cd_zm - cd_zp;
        const double gn = std::hypot(gx, gz);
        if (gn > 1e-6) {
            const double nx_out = gx / gn;
            const double nz_out = gz / gn;
            const double align = dir_x * nx_out + dir_z * nz_out;
            if (align < 0.0) {
                dir_x = nx_out;
                dir_z = nz_out;
            } else if (align < 0.60) {
                dir_x += nx_out;
                dir_z += nz_out;
                const double dn = std::hypot(dir_x, dir_z);
                if (dn > 1e-6) {
                    dir_x /= dn;
                    dir_z /= dn;
                } else {
                    dir_x = nx_out;
                    dir_z = nz_out;
                }
            }
        } else {
            const auto ahead_surf = body.sample_collision_surface(lip_st.x + dir_x * 3.0, lip_st.z + dir_z * 3.0);
            ++lip_sample_calls;
            if (ahead_surf.coast_dist_m > lip_surf.coast_dist_m + 1.0) {
                const double island_cx = body.x0_m + 0.5 * static_cast<double>(std::max(1, body.cols)) * body.spacing_m;
                const double island_cz = body.z0_m + 0.5 * static_cast<double>(std::max(1, body.rows)) * body.spacing_m;
                const double rx = lip_st.x - island_cx;
                const double rz = lip_st.z - island_cz;
                const double rn = std::hypot(rx, rz);
                if (rn > 1e-6 && (rx * dir_x + rz * dir_z) < 0.0) {
                    dir_x = -dir_x;
                    dir_z = -dir_z;
                }
            }
        }

        double true_lip_x = lip_st.x;
        double true_lip_z = lip_st.z;
        isl::ContinuousSurfaceSample true_lip_surf = lip_surf;
        const double st_bed_y = std::min(lip_st.z_thalweg,
                std::isfinite(lip_surf.ground_y) ? lip_surf.ground_y : lip_st.z_thalweg);
        double true_lip_bed_y = st_bed_y;

        // 若末站距真实悬崖外缘仍 > 1.0m，沿外流切向以 0.5m 步长向前推进（最多 80 步 = 40m），精确定位真实崖唇
        if (lip_surf.coast_dist_m > 1.0) {
            const double max_sill_rise = st_bed_y + std::max(2.0, lip_st.d_max_m * 2.0);
            for (int step = 1; step <= 80; ++step) {
                const double cand_x = lip_st.x + dir_x * (0.5 * static_cast<double>(step));
                const double cand_z = lip_st.z + dir_z * (0.5 * static_cast<double>(step));
                const auto nsurf = body.sample_collision_surface(cand_x, cand_z);
                ++lip_sample_calls;
                if (!nsurf.land || !std::isfinite(nsurf.ground_y) || nsurf.coast_dist_m <= 0.35) {
                    break;
                }
                if (nsurf.ground_y > max_sill_rise) {
                    break;
                }
                true_lip_x = cand_x;
                true_lip_z = cand_z;
                true_lip_surf = nsurf;
                true_lip_bed_y = nsurf.ground_y;
            }
        }

        // 在真实崖唇（兼参退后 3m 内侧底壳厚度）计算悬崖总落差 cliff_drop_m
        double min_bottom_y = std::numeric_limits<double>::infinity();
        if (true_lip_surf.land && std::isfinite(true_lip_surf.bottom_y)) {
            min_bottom_y = std::min(min_bottom_y, true_lip_surf.bottom_y);
        }
        const auto in_surf = body.sample_collision_surface(true_lip_x - dir_x * 3.0, true_lip_z - dir_z * 3.0);
        ++lip_sample_calls;
        if (in_surf.land && std::isfinite(in_surf.bottom_y)) {
            min_bottom_y = std::min(min_bottom_y, in_surf.bottom_y);
        }
        if (lip_surf.land && std::isfinite(lip_surf.bottom_y)) {
            min_bottom_y = std::min(min_bottom_y, lip_surf.bottom_y);
        }
        double cliff_drop_m = std::clamp(body.cliff_m, 50.0, 260.0);
        if (std::isfinite(min_bottom_y) && (true_lip_bed_y - min_bottom_y) > 10.0) {
            cliff_drop_m = std::clamp(true_lip_bed_y - min_bottom_y, 50.0, 260.0);
        }

        WaterfallLipCache wlc;
        wlc.valid = true;
        wlc.reach_id = r;
        wlc.lip_station_idx = lip_idx;
        wlc.lip_x = true_lip_x;
        wlc.lip_z = true_lip_z;
        wlc.lip_bed_y = true_lip_bed_y;
        wlc.dir_x = dir_x;
        wlc.dir_z = dir_z;
        wlc.base_w = std::max(1.2, lip_st.w_bf_m);
        wlc.cliff_drop_m = cliff_drop_m;

        for (int k = 0; k < WaterfallLipCache::kRaySamples; ++k) {
            const double dist = static_cast<double>(k) * WaterfallLipCache::kRayStepM;
            const auto rsurf = body.sample_collision_surface(wlc.lip_x + dir_x * dist, wlc.lip_z + dir_z * dist);
            ++lip_sample_calls;
            const bool on_land = rsurf.land && rsurf.coast_dist_m > 0.0 && std::isfinite(rsurf.ground_y);
            wlc.ray_land[static_cast<size_t>(k)] = on_land ? 1u : 0u;
            wlc.ray_ground_y[static_cast<size_t>(k)] = on_land
                    ? static_cast<float>(rsurf.ground_y)
                    : -1.0e9f;
        }

        out.reach_lips[static_cast<size_t>(r)] = wlc;
    }

    // -----------------------------------------------------------------------
    // 2. 为每个 ReachSegMeshSpan 确定关键采样站列表（兼顾弯道贴岸精度与总预缓存耗时 < 2s）
    // -----------------------------------------------------------------------
    size_t total_raw_stations = 0;
    double total_span_arc_m = 0.0;
    for (const auto &sp : out.reach_spans) {
        if (sp.record_id < 0 || static_cast<size_t>(sp.record_id) >= body.reaches.size()) continue;
        const auto &rc = body.reaches[static_cast<size_t>(sp.record_id)];
        if (rc.stations.empty()) continue;
        const int32_t i0 = std::clamp<int32_t>(sp.st_lo, 0, static_cast<int32_t>(rc.stations.size()) - 1);
        const int32_t i1 = std::clamp<int32_t>(sp.st_hi, i0, static_cast<int32_t>(rc.stations.size()) - 1);
        total_raw_stations += static_cast<size_t>(i1 - i0 + 1);
        total_span_arc_m += std::max(0.0, rc.stations[static_cast<size_t>(i1)].s_m -
                rc.stations[static_cast<size_t>(i0)].s_m);
    }

    const double base_step_m = (total_raw_stations > 2400u || total_span_arc_m > 8000.0)
            ? std::clamp(total_span_arc_m / 3800.0, 3.0, 5.5)
            : 0.0;

    std::vector<std::vector<int32_t>> span_station_lists(out.reach_spans.size());
    for (size_t si = 0; si < out.reach_spans.size(); ++si) {
        const auto &sp = out.reach_spans[si];
        if (sp.record_id < 0 || static_cast<size_t>(sp.record_id) >= body.reaches.size()) continue;
        const auto &rc = body.reaches[static_cast<size_t>(sp.record_id)];
        if (rc.stations.empty()) continue;
        const int32_t i0 = std::clamp<int32_t>(sp.st_lo, 0, static_cast<int32_t>(rc.stations.size()) - 1);
        const int32_t i1 = std::clamp<int32_t>(sp.st_hi, i0, static_cast<int32_t>(rc.stations.size()) - 1);

        auto &st_list = span_station_lists[si];
        const double span_arc_m = std::max(0.0,
                rc.stations[static_cast<size_t>(i1)].s_m - rc.stations[static_cast<size_t>(i0)].s_m);
        const double local_step_m = (base_step_m > 0.0 || (i1 - i0) > 300 || span_arc_m > 2500.0)
                ? std::max(base_step_m, 3.0)
                : 0.0;

        st_list.push_back(i0);
        if (i1 > i0) {
            double last_s = rc.stations[static_cast<size_t>(i0)].s_m;
            double last_tx = 1.0;
            double last_tz = 0.0;
            station_unit_tangent(rc, i0, last_tx, last_tz);

            for (int32_t j = i0 + 1; j < i1; ++j) {
                if (local_step_m <= 0.0) {
                    st_list.push_back(j);
                    continue;
                }
                const auto &st = rc.stations[static_cast<size_t>(j)];
                const double ds = st.s_m - last_s;
                double cur_tx = 1.0;
                double cur_tz = 0.0;
                station_unit_tangent(rc, j, cur_tx, cur_tz);
                const double cos_turn = last_tx * cur_tx + last_tz * cur_tz;
                const bool sharp_turn = (cos_turn < 0.985 && ds >= 1.6);
                if (ds >= local_step_m || sharp_turn) {
                    st_list.push_back(j);
                    last_s = st.s_m;
                    last_tx = cur_tx;
                    last_tz = cur_tz;
                }
            }
            st_list.push_back(i1);
        }
    }

    // 先在主线程预热各湖盆分页数据，随后多线程确定性并行完成全部河段 9 列横断面与湖泊地形格网预采样
    for (int32_t l = 0; l < L; ++l) {
        (void)body.spatial_lake(static_cast<size_t>(l));
    }
    out.lake_grids.resize(static_cast<size_t>(std::max<int32_t>(0, L)));

    const size_t n_spans = out.reach_spans.size();
    const size_t n_lakes = static_cast<size_t>(std::max<int32_t>(0, L));
    const size_t total_jobs = n_spans + n_lakes;

    std::atomic<size_t> next_job{0};
    std::atomic<uint32_t> parallel_samples{0};

    auto worker_fn = [&]() {
        uint32_t local_calls = 0;
        for (;;) {
            const size_t job = next_job.fetch_add(1, std::memory_order_relaxed);
            if (job >= total_jobs) break;

            if (job < n_spans) {
                auto &sp = out.reach_spans[job];
                const auto &st_list = span_station_lists[job];
                if (st_list.empty() || sp.record_id < 0 ||
                        static_cast<size_t>(sp.record_id) >= body.reaches.size()) {
                    continue;
                }
                const auto &rc = body.reaches[static_cast<size_t>(sp.record_id)];
                sp.cross_sections.resize(st_list.size());
                for (size_t k = 0; k < st_list.size(); ++k) {
                    sp.cross_sections[k] = sample_station_cross_section(body, rc, st_list[k], local_calls);
                }
            } else {
                const int32_t lid = static_cast<int32_t>(job - n_spans);
                out.lake_grids[static_cast<size_t>(lid)] = build_lake_terrain_grid(body, lid, local_calls);
            }
        }
        parallel_samples.fetch_add(local_calls, std::memory_order_relaxed);
    };

    const unsigned hw = std::thread::hardware_concurrency();
    const size_t n_threads = (total_jobs <= 4u)
            ? 1u
            : static_cast<size_t>(std::clamp<unsigned>(hw > 0u ? hw : 4u, 1u, 8u));

    if (n_threads <= 1u) {
        worker_fn();
    } else {
        std::vector<std::thread> pool;
        pool.reserve(n_threads);
        for (size_t ti = 0; ti < n_threads; ++ti) {
            pool.emplace_back(worker_fn);
        }
        for (auto &th : pool) {
            th.join();
        }
    }

    uint32_t total_cached_stations = 0;
    for (const auto &sp : out.reach_spans) {
        total_cached_stations += static_cast<uint32_t>(sp.cross_sections.size());
    }

    const auto t1 = std::chrono::steady_clock::now();
    out.precompute_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    out.cached_station_count = total_cached_stations;
    out.surface_sample_calls = lip_sample_calls + parallel_samples.load(std::memory_order_relaxed);
    return out;
}

namespace {

// 记录各外流河道末跨最后一个有效贴岸断面的实时几何，供悬崖瀑布崖唇零缝隙衔接
struct LiveReachTerminal {
    bool valid = false;
    double lip_x = 0.0;
    double lip_y = 0.0;
    double lip_z = 0.0;
    double dir_x = 1.0;
    double dir_z = 0.0;
    double wet_w = 0.0;
};

struct SpanHydraulics {
    double head_m = 0.0;
    double h_local = 0.0;
    double h_up = 0.0;
    double s_start = 0.0;
    double s_span = 1.0;
    int32_t st_lo = 0;
    int32_t st_hi = 0;
    bool has_dam_here = false;
};

struct SolvedReachSection {
    double bed_floor_y = 0.0;
    double y_surf = 0.0;
    double depth_m = 0.0;
    double left_offset = 0.0;
    double right_offset = 0.0;
    double wet_w = 0.0;
    double half_max_w = 4.0;
    double tx = 1.0;
    double tz = 0.0;
    double lx = 0.0;
    double lz = 1.0;
};

bool valid_world_state_for_mesh(const cw::ContainerWorld &world, const cw::WorldState &state) noexcept {
    const auto &g = world.graph();
    return !g.containers.empty() &&
            state.volumes_m3.size() == g.containers.size() &&
            state.doors.size() == g.doors.size();
}

std::unordered_set<int32_t> collect_dammed_containers(const EntityRegistry &registry) {
    std::unordered_set<int32_t> dammed;
    for (const auto &tr : registry.transforms().dense()) {
        EntityKind kind = EntityKind::RiverSegment;
        if (!registry.try_get_kind(tr.entity_id, kind) || kind != EntityKind::EarthDam) continue;
        if (const WaterBindingEntry *wb = registry.find_water_binding(tr.entity_id)) {
            if (wb->container_idx >= 0) {
                dammed.insert(wb->container_idx);
            }
        }
    }
    return dammed;
}

bool resolve_span_hydraulics(
        const isl::IslandBody3D &body,
        const cw::ContainerWorld &world,
        const cw::WorldState &state,
        const MeshTopoBinding &topo,
        const std::unordered_set<int32_t> &dammed_containers,
        size_t si,
        SpanHydraulics &r_out) {
    const auto &g = world.graph();
    const auto &sp = topo.reach_spans[si];
    if (sp.record_id < 0 || static_cast<size_t>(sp.record_id) >= body.reaches.size()) return false;
    if (sp.container_idx < 0 || static_cast<size_t>(sp.container_idx) >= g.containers.size()) return false;
    const auto &cdef = g.containers[static_cast<size_t>(sp.container_idx)];
    if (cdef.retired || cdef.knots.empty()) return false;

    const double vol = state.volumes_m3[static_cast<size_t>(sp.container_idx)];
    const double head_m = world.head_m(state, sp.container_idx);
    const double c_bed_m = cdef.knots.front().head_m;
    const double h_local = head_m - c_bed_m;
    if (vol <= 1e-6 || h_local <= 1e-4) {
        return false;
    }

    const auto &rc = body.reaches[static_cast<size_t>(sp.record_id)];
    if (rc.stations.size() < 2) return false;
    const int32_t st_lo = std::clamp<int32_t>(sp.st_lo, 0, static_cast<int32_t>(rc.stations.size()) - 1);
    const int32_t st_hi = std::clamp<int32_t>(sp.st_hi, st_lo, static_cast<int32_t>(rc.stations.size()) - 1);
    if (st_hi <= st_lo) return false;

    // 仅当上游串联子容器与本段之间未被土坝/关闸隔断时才平滑继承交界水深，保留坝前坝后真实水位落差
    double h_up = h_local;
    if (si > 0 && topo.reach_spans[si - 1].record_id == sp.record_id &&
            topo.reach_spans[si - 1].st_hi == st_lo) {
        const auto &prev_sp = topo.reach_spans[si - 1];
        const int32_t prev_cid = prev_sp.container_idx;
        bool prev_door_dammed = (dammed_containers.count(prev_cid) > 0);
        if (!prev_door_dammed && prev_sp.downstream_door_idx >= 0 &&
                static_cast<size_t>(prev_sp.downstream_door_idx) < g.doors.size()) {
            const auto &pdd = g.doors[static_cast<size_t>(prev_sp.downstream_door_idx)];
            const auto &pds = state.doors[static_cast<size_t>(prev_sp.downstream_door_idx)];
            if (pdd.erodible_boundary || pds.conductance <= 1e-3) {
                prev_door_dammed = true;
            }
        }
        if (!prev_door_dammed && prev_cid >= 0 &&
                static_cast<size_t>(prev_cid) < g.containers.size() &&
                !g.containers[static_cast<size_t>(prev_cid)].retired &&
                state.volumes_m3[static_cast<size_t>(prev_cid)] > 1e-6) {
            const double prev_head = world.head_m(state, prev_cid);
            const double prev_bed = g.containers[static_cast<size_t>(prev_cid)].knots.front().head_m;
            const double prev_h = prev_head - prev_bed;
            if (prev_h > 1e-4) {
                h_up = prev_h;
            }
        }
    }

    const bool has_dam_here = (dammed_containers.count(sp.container_idx) > 0) ||
            (sp.downstream_door_idx >= 0 &&
             static_cast<size_t>(sp.downstream_door_idx) < g.doors.size() &&
             (g.doors[static_cast<size_t>(sp.downstream_door_idx)].erodible_boundary ||
              state.doors[static_cast<size_t>(sp.downstream_door_idx)].conductance <= 1e-3));

    r_out.head_m = head_m;
    r_out.h_local = h_local;
    r_out.h_up = h_up;
    r_out.s_start = rc.stations[static_cast<size_t>(st_lo)].s_m;
    r_out.s_span = std::max(1e-3, rc.stations[static_cast<size_t>(st_hi)].s_m - r_out.s_start);
    r_out.st_lo = st_lo;
    r_out.st_hi = st_hi;
    r_out.has_dam_here = has_dam_here;
    return true;
}

bool solve_reach_station_section(
        const isl::ContinuousReach &rc,
        const ReachSegMeshSpan &sp,
        const ReachCrossSectionCache &cs,
        const SpanHydraulics &hyd,
        SolvedReachSection &r_sec) noexcept {
    const int32_t j = cs.station_idx;
    const auto &st = rc.stations[static_cast<size_t>(j)];
    const double u = std::clamp((st.s_m - hyd.s_start) / hyd.s_span, 0.0, 1.0);
    const double h_slope = hyd.h_up + (hyd.h_local - hyd.h_up) * u;

    // 内槽实测最低地面（防止局部样条/交汇端盖地面略高于 z_thalweg 时薄水钻入地下）
    double inner_min_gy = std::numeric_limits<double>::infinity();
    for (int col = 3; col <= 5; ++col) {
        if ((cs.land_mask & static_cast<uint16_t>(1u << col)) != 0 &&
                cs.coast_dist_m[static_cast<size_t>(col)] > 0.0f) {
            inner_min_gy = std::min(inner_min_gy, static_cast<double>(cs.ground_y[static_cast<size_t>(col)]));
        }
    }
    double bed_floor_y = static_cast<double>(cs.center_bed_y);
    if (std::isfinite(inner_min_gy) && inner_min_gy > bed_floor_y &&
            inner_min_gy <= st.z_thalweg + std::max(0.60, st.d_max_m * 1.25)) {
        bed_floor_y = inner_min_gy;
    }

    double y_surf = bed_floor_y + std::min(h_slope, std::max(0.25, st.d_max_m));

    // 仅在土坝雍水区、真实漫岸涨水或入湖缓流回水区允许受两岸真实山体约束的水位抬升（严禁陡坡悬空水桥）
    const bool allow_backwater = hyd.has_dam_here ||
            (hyd.h_local > st.d_max_m * 1.05 && st.slope < 0.025) ||
            (sp.seg_idx == sp.seg_count - 1 && rc.into_lake >= 0 && st.slope < 0.018);
    if (allow_backwater && hyd.head_m > y_surf) {
        double left_rim = bed_floor_y;
        double right_rim = bed_floor_y;
        for (int col = 0; col <= 4; ++col) {
            if ((cs.land_mask & static_cast<uint16_t>(1u << col)) != 0) {
                left_rim = std::max(left_rim, static_cast<double>(cs.ground_y[static_cast<size_t>(col)]));
            }
        }
        for (int col = 4; col <= 8; ++col) {
            if ((cs.land_mask & static_cast<uint16_t>(1u << col)) != 0) {
                right_rim = std::max(right_rim, static_cast<double>(cs.ground_y[static_cast<size_t>(col)]));
            }
        }
        const double valley_rim_y = std::min(left_rim, right_rim);
        const double max_backwater_y = bed_floor_y + std::max(st.d_max_m * 2.5, hyd.h_local);
        const double bank_cap_y = std::max(y_surf, valley_rim_y - 0.02);
        y_surf = std::max(y_surf, std::min({hyd.head_m, max_backwater_y, bank_cap_y}));
    }

    const double half_max_w = static_cast<double>(cs.half_max_w);
    auto col_is_valid_land = [&](int col) noexcept -> bool {
        return ((cs.land_mask & static_cast<uint16_t>(1u << col)) != 0) &&
                (cs.coast_dist_m[static_cast<size_t>(col)] > 0.0f);
    };

    // 定位河心或内槽最湿种子列
    int seed_col = -1;
    if (col_is_valid_land(4) && (y_surf - static_cast<double>(cs.ground_y[4])) > 1e-3) {
        seed_col = 4;
    } else {
        double best_seed_d = 1e-3;
        for (int cand : {3, 5, 2, 6}) {
            if (!col_is_valid_land(cand)) continue;
            if (std::abs(cross_col_offset_m(cand, half_max_w)) > 0.65 * st.w_bf_m + 1.2) continue;
            const double d_cand = y_surf - static_cast<double>(cs.ground_y[static_cast<size_t>(cand)]);
            if (d_cand > best_seed_d) {
                best_seed_d = d_cand;
                seed_col = cand;
            }
        }
    }
    if (seed_col < 0) {
        return false;
    }

    // 向左扫描干湿交界（含离岛崖缘截断与河岸背坡下坠防悬空保护）
    double left_offset = cross_col_offset_m(seed_col, half_max_w);
    double peak_left_gy = static_cast<double>(cs.ground_y[static_cast<size_t>(seed_col)]);
    for (int col = seed_col - 1; col >= 0; --col) {
        const double off_prev = cross_col_offset_m(col + 1, half_max_w);
        const double off_cur = cross_col_offset_m(col, half_max_w);
        if (!col_is_valid_land(col)) {
            const double cd_prev = std::max(0.0, static_cast<double>(cs.coast_dist_m[static_cast<size_t>(col + 1)]));
            const double cd_cur = static_cast<double>(cs.coast_dist_m[static_cast<size_t>(col)]);
            const double denom = cd_prev - cd_cur;
            const double t = (denom > 1e-6) ? std::clamp((cd_prev - 0.30) / denom, 0.0, 0.85) : 0.0;
            left_offset = off_prev + t * (off_cur - off_prev);
            break;
        }
        const double gy_cur = static_cast<double>(cs.ground_y[static_cast<size_t>(col)]);
        if (std::abs(off_cur) > 0.55 * st.w_bf_m && gy_cur < peak_left_gy - 0.20) {
            left_offset = off_prev;
            break;
        }
        peak_left_gy = std::max(peak_left_gy, gy_cur);

        const double d_prev = y_surf - static_cast<double>(cs.ground_y[static_cast<size_t>(col + 1)]);
        const double d_cur = y_surf - gy_cur;
        if (d_cur <= 0.0) {
            const double denom = d_prev - d_cur;
            const double t = (denom > 1e-9) ? std::clamp(d_prev / denom, 0.0, 1.0) : 0.5;
            left_offset = off_prev + t * (off_cur - off_prev);
            break;
        }
        left_offset = off_cur;
    }

    // 向右扫描干湿交界（含离岛崖缘截断与河岸背坡下坠防悬空保护）
    double right_offset = cross_col_offset_m(seed_col, half_max_w);
    double peak_right_gy = static_cast<double>(cs.ground_y[static_cast<size_t>(seed_col)]);
    for (int col = seed_col + 1; col < ReachCrossSectionCache::kCols; ++col) {
        const double off_prev = cross_col_offset_m(col - 1, half_max_w);
        const double off_cur = cross_col_offset_m(col, half_max_w);
        if (!col_is_valid_land(col)) {
            const double cd_prev = std::max(0.0, static_cast<double>(cs.coast_dist_m[static_cast<size_t>(col - 1)]));
            const double cd_cur = static_cast<double>(cs.coast_dist_m[static_cast<size_t>(col)]);
            const double denom = cd_prev - cd_cur;
            const double t = (denom > 1e-6) ? std::clamp((cd_prev - 0.30) / denom, 0.0, 0.85) : 0.0;
            right_offset = off_prev + t * (off_cur - off_prev);
            break;
        }
        const double gy_cur = static_cast<double>(cs.ground_y[static_cast<size_t>(col)]);
        if (std::abs(off_cur) > 0.55 * st.w_bf_m && gy_cur < peak_right_gy - 0.20) {
            right_offset = off_prev;
            break;
        }
        peak_right_gy = std::max(peak_right_gy, gy_cur);

        const double d_prev = y_surf - static_cast<double>(cs.ground_y[static_cast<size_t>(col - 1)]);
        const double d_cur = y_surf - gy_cur;
        if (d_cur <= 0.0) {
            const double denom = d_prev - d_cur;
            const double t = (denom > 1e-9) ? std::clamp(d_prev / denom, 0.0, 1.0) : 0.5;
            right_offset = off_prev + t * (off_cur - off_prev);
            break;
        }
        right_offset = off_cur;
    }

    if (right_offset - left_offset < 0.25) {
        const double mid_off = 0.5 * (left_offset + right_offset);
        left_offset = std::max(-half_max_w, mid_off - 0.14);
        right_offset = std::min(half_max_w, mid_off + 0.14);
    }
    const double wet_w = right_offset - left_offset;
    if (wet_w < 0.10) {
        return false;
    }

    double tx = 1.0;
    double tz = 0.0;
    station_unit_tangent(rc, j, tx, tz);

    r_sec.bed_floor_y = bed_floor_y;
    r_sec.y_surf = y_surf;
    r_sec.depth_m = std::max(0.02, y_surf - bed_floor_y);
    r_sec.left_offset = left_offset;
    r_sec.right_offset = right_offset;
    r_sec.wet_w = wet_w;
    r_sec.half_max_w = half_max_w;
    r_sec.tx = tx;
    r_sec.tz = tz;
    r_sec.lx = -tz;
    r_sec.lz = tx;
    return true;
}

LiveReachTerminal eval_reach_terminal_fast(
        const isl::IslandBody3D &body,
        const cw::ContainerWorld &world,
        const cw::WorldState &state,
        const MeshTopoBinding &topo,
        const std::unordered_set<int32_t> &dammed_containers,
        size_t span_idx) {
    LiveReachTerminal term;
    SpanHydraulics hyd;
    if (!resolve_span_hydraulics(body, world, state, topo, dammed_containers, span_idx, hyd)) {
        return term;
    }
    const auto &sp = topo.reach_spans[span_idx];
    const auto &rc = body.reaches[static_cast<size_t>(sp.record_id)];

    std::vector<ReachCrossSectionCache> fallback_sections;
    const std::vector<ReachCrossSectionCache> *sections_ptr = &sp.cross_sections;
    if (sections_ptr->empty()) {
        uint32_t dummy_calls = 0;
        for (int32_t j = hyd.st_lo; j <= hyd.st_hi; ++j) {
            fallback_sections.push_back(sample_station_cross_section(body, rc, j, dummy_calls));
        }
        sections_ptr = &fallback_sections;
    }

    double last_term_depth_m = 0.2;
    for (const auto &cs : *sections_ptr) {
        const int32_t j = cs.station_idx;
        if (j < hyd.st_lo || j > hyd.st_hi) continue;
        if (!cs.center_land || cs.center_coast_dist_m <= 0.28f) {
            if (sp.seg_idx == sp.seg_count - 1 && rc.exits_island()) {
                break;
            }
            continue;
        }
        SolvedReachSection sec;
        if (!solve_reach_station_section(rc, sp, cs, hyd, sec)) {
            continue;
        }
        const auto &st = rc.stations[static_cast<size_t>(j)];
        const double mid_off = 0.5 * (sec.left_offset + sec.right_offset);
        term.valid = true;
        term.lip_x = st.x + sec.lx * mid_off;
        term.lip_y = sec.y_surf;
        term.lip_z = st.z + sec.lz * mid_off;
        term.dir_x = sec.tx;
        term.dir_z = sec.tz;
        term.wet_w = sec.wet_w;
        last_term_depth_m = sec.depth_m;
    }

    if (term.valid && static_cast<size_t>(sp.record_id) < topo.reach_lips.size()) {
        const auto &wlc = topo.reach_lips[static_cast<size_t>(sp.record_id)];
        if (wlc.valid) {
            const double ext_dist = std::hypot(wlc.lip_x - term.lip_x, wlc.lip_z - term.lip_z);
            if (ext_dist > 0.5 && ext_dist <= 45.0) {
                const double h_keep = std::clamp(last_term_depth_m, 0.08, 2.5);
                const double lip_target_y = std::clamp(term.lip_y, wlc.lip_bed_y + 0.06, wlc.lip_bed_y + h_keep);
                term.lip_x = wlc.lip_x;
                term.lip_y = lip_target_y;
                term.lip_z = wlc.lip_z;
                term.dir_x = wlc.dir_x;
                term.dir_z = wlc.dir_z;
            }
        }
    }
    return term;
}

void append_static_water_surface(
        const isl::IslandBody3D &body,
        const cw::IslandContainerModel &model,
        const cw::ContainerWorld &world,
        const cw::WorldState &state,
        const EntityRegistry &registry,
        const MeshTopoBinding &topo,
        WaterSurfaceMeshData &r_surface,
        std::vector<LiveReachTerminal> *r_reach_terminals) {
    const auto &g = world.graph();
    const Vec3f kUpNormal{0.0f, 1.0f, 0.0f};
    const std::unordered_set<int32_t> dammed_containers = collect_dammed_containers(registry);

    std::vector<LiveReachTerminal> local_terminals;
    std::vector<LiveReachTerminal> &reach_terminals = r_reach_terminals ? *r_reach_terminals : local_terminals;
    reach_terminals.assign(body.reaches.size(), LiveReachTerminal{});

    // -----------------------------------------------------------------------
    // 1. 天然河道（R*）：9 列预缓存地形裁岸 + 精确 d=0 干湿交界插值 + 7 列光滑贴岸网格
    // -----------------------------------------------------------------------
    for (size_t si = 0; si < topo.reach_spans.size(); ++si) {
        SpanHydraulics hyd;
        if (!resolve_span_hydraulics(body, world, state, topo, dammed_containers, si, hyd)) {
            continue;
        }
        const auto &sp = topo.reach_spans[si];
        const auto &rc = body.reaches[static_cast<size_t>(sp.record_id)];
        const double q_eff = compute_container_effective_flow_m3s(
                world, state, model, sp.container_idx, sp.downstream_door_idx);

        std::vector<ReachCrossSectionCache> fallback_sections;
        const std::vector<ReachCrossSectionCache> *sections_ptr = &sp.cross_sections;
        if (sections_ptr->empty()) {
            uint32_t dummy_calls = 0;
            for (int32_t j = hyd.st_lo; j <= hyd.st_hi; ++j) {
                fallback_sections.push_back(sample_station_cross_section(body, rc, j, dummy_calls));
            }
            sections_ptr = &fallback_sections;
        }

        bool has_prev_row = false;
        std::array<int32_t, kRenderCrossCols> prev_row{};
        bool has_last_term_row = false;
        std::array<int32_t, kRenderCrossCols> last_term_row{};
        double last_term_bed_y = 0.0;
        double last_term_depth_m = 0.2;
        double last_term_speed = 0.0;

        for (const auto &cs : *sections_ptr) {
            const int32_t j = cs.station_idx;
            if (j < hyd.st_lo || j > hyd.st_hi) continue;

            // 严禁悬空越崖：离开陆地或临近悬崖外缘 <= 0.28m 立即截断河道水面带
            if (!cs.center_land || cs.center_coast_dist_m <= 0.28f) {
                has_prev_row = false;
                if (sp.seg_idx == sp.seg_count - 1 && rc.exits_island()) {
                    break;
                }
                continue;
            }

            SolvedReachSection sec;
            if (!solve_reach_station_section(rc, sp, cs, hyd, sec)) {
                has_prev_row = false;
                continue;
            }

            const auto &st = rc.stations[static_cast<size_t>(j)];
            const double speed = std::clamp(q_eff / std::max(0.25, sec.wet_w * sec.depth_m), 0.0, 12.0);
            const Vec4f tan{static_cast<float>(sec.tx), 0.0f, static_cast<float>(sec.tz), 1.0f};

            std::array<int32_t, kRenderCrossCols> cur_row{};
            for (int k = 0; k < kRenderCrossCols; ++k) {
                const double u_lat = static_cast<double>(k) / static_cast<double>(kRenderCrossCols - 1);
                const double off_k = sec.left_offset + u_lat * sec.wet_w;
                const bool is_shore = (k == 0 || k == kRenderCrossCols - 1);

                const float px = static_cast<float>(st.x + sec.lx * off_k);
                const float py = static_cast<float>(is_shore ? (sec.y_surf - 0.05) : sec.y_surf);
                const float pz = static_cast<float>(st.z + sec.lz * off_k);

                float d_vert = 0.0f;
                if (!is_shore) {
                    const double f_col = std::clamp(((off_k / sec.half_max_w) + 1.0) * 4.0, 0.0, 8.0);
                    const int c0 = std::min(7, static_cast<int>(std::floor(f_col)));
                    const double alpha = f_col - static_cast<double>(c0);
                    const double gy_interp =
                            (1.0 - alpha) * static_cast<double>(cs.ground_y[static_cast<size_t>(c0)]) +
                            alpha * static_cast<double>(cs.ground_y[static_cast<size_t>(c0 + 1)]);
                    d_vert = static_cast<float>(std::max(0.015, sec.y_surf - gy_interp));
                }

                // 近岸流速柔和衰减、主槽保持真实流速
                const double vel_profile = is_shore ? 0.55 : (0.75 + 0.30 * std::sin(kPi * u_lat));
                const float vx = static_cast<float>(sec.tx * speed * vel_profile);
                const float vz = static_cast<float>(sec.tz * speed * vel_profile);

                cur_row[static_cast<size_t>(k)] = add_surface_vert(
                        r_surface,
                        {px, py, pz},
                        kUpNormal,
                        tan,
                        {vx, vz, 0.0f, d_vert});
            }

            if (has_prev_row) {
                for (int k = 0; k + 1 < kRenderCrossCols; ++k) {
                    emit_quad_facing(
                            r_surface.positions,
                            r_surface.indices,
                            prev_row[static_cast<size_t>(k)],
                            prev_row[static_cast<size_t>(k + 1)],
                            cur_row[static_cast<size_t>(k + 1)],
                            cur_row[static_cast<size_t>(k)],
                            kUpNormal);
                }
            }

            prev_row = cur_row;
            has_prev_row = true;

            if (sp.seg_idx == sp.seg_count - 1) {
                const double mid_off = 0.5 * (sec.left_offset + sec.right_offset);
                auto &term = reach_terminals[static_cast<size_t>(sp.record_id)];
                term.valid = true;
                term.lip_x = st.x + sec.lx * mid_off;
                term.lip_y = sec.y_surf;
                term.lip_z = st.z + sec.lz * mid_off;
                term.dir_x = sec.tx;
                term.dir_z = sec.tz;
                term.wet_w = sec.wet_w;
                has_last_term_row = true;
                last_term_row = cur_row;
                last_term_bed_y = sec.bed_floor_y;
                last_term_depth_m = sec.depth_m;
                last_term_speed = speed;
            }
        }

        // 若该外流河道末站距离真实悬崖崖唇仍有 > 0.5m（<= 45m）的端盖距离，将最后一行湿断面平滑延伸至真实崖唇，消除崖口干段与缝隙
        if (sp.seg_idx == sp.seg_count - 1 && has_last_term_row &&
                static_cast<size_t>(sp.record_id) < topo.reach_lips.size()) {
            const auto &wlc = topo.reach_lips[static_cast<size_t>(sp.record_id)];
            auto &term = reach_terminals[static_cast<size_t>(sp.record_id)];
            if (wlc.valid && term.valid) {
                const double ext_dx = wlc.lip_x - term.lip_x;
                const double ext_dz = wlc.lip_z - term.lip_z;
                const double ext_dist = std::hypot(ext_dx, ext_dz);
                if (ext_dist > 0.5 && ext_dist <= 45.0) {
                    const double start_x = term.lip_x;
                    const double start_y = term.lip_y;
                    const double start_z = term.lip_z;
                    const double start_tx = term.dir_x;
                    const double start_tz = term.dir_z;
                    const double wet_w = term.wet_w;
                    const double h_keep = std::clamp(last_term_depth_m, 0.08, 2.5);
                    const double lip_target_y = std::clamp(start_y, wlc.lip_bed_y + 0.06, wlc.lip_bed_y + h_keep);

                    const int ext_steps = std::clamp(static_cast<int>(std::ceil(ext_dist / 2.0)), 1, 22);
                    std::array<int32_t, kRenderCrossCols> ext_prev = last_term_row;
                    for (int es = 1; es <= ext_steps; ++es) {
                        const double fu = static_cast<double>(es) / static_cast<double>(ext_steps);
                        const double cx = start_x + ext_dx * fu;
                        const double cz = start_z + ext_dz * fu;
                        const double bed_ext = (1.0 - fu) * last_term_bed_y + fu * wlc.lip_bed_y;
                        const double y_ext = std::max(bed_ext + 0.06, (1.0 - fu) * start_y + fu * lip_target_y);
                        const double d_ext = std::max(0.02, y_ext - bed_ext);

                        double tx = (1.0 - fu) * start_tx + fu * wlc.dir_x;
                        double tz = (1.0 - fu) * start_tz + fu * wlc.dir_z;
                        const double tn = std::hypot(tx, tz);
                        if (tn > 1e-6) {
                            tx /= tn;
                            tz /= tn;
                        } else {
                            tx = wlc.dir_x;
                            tz = wlc.dir_z;
                        }
                        const double lx = -tz;
                        const double lz = tx;
                        const Vec4f tan{static_cast<float>(tx), 0.0f, static_cast<float>(tz), 1.0f};

                        std::array<int32_t, kRenderCrossCols> ext_cur{};
                        for (int k = 0; k < kRenderCrossCols; ++k) {
                            const double u_lat = static_cast<double>(k) / static_cast<double>(kRenderCrossCols - 1);
                            const double off_k = (u_lat - 0.5) * wet_w;
                            const bool is_shore = (k == 0 || k == kRenderCrossCols - 1);
                            const float px = static_cast<float>(cx + lx * off_k);
                            const float py = static_cast<float>(is_shore ? (y_ext - 0.04) : y_ext);
                            const float pz = static_cast<float>(cz + lz * off_k);
                            const float d_vert = is_shore ? 0.0f : static_cast<float>(d_ext * std::sin(kPi * u_lat));
                            const double vel_profile = is_shore ? 0.60 : (0.80 + 0.25 * std::sin(kPi * u_lat));
                            ext_cur[static_cast<size_t>(k)] = add_surface_vert(
                                    r_surface,
                                    {px, py, pz},
                                    kUpNormal,
                                    tan,
                                    {static_cast<float>(tx * last_term_speed * vel_profile),
                                     static_cast<float>(tz * last_term_speed * vel_profile),
                                     0.0f,
                                     std::max(is_shore ? 0.0f : 0.015f, d_vert)});
                        }
                        for (int k = 0; k + 1 < kRenderCrossCols; ++k) {
                            emit_quad_facing(
                                    r_surface.positions,
                                    r_surface.indices,
                                    ext_prev[static_cast<size_t>(k)],
                                    ext_prev[static_cast<size_t>(k + 1)],
                                    ext_cur[static_cast<size_t>(k + 1)],
                                    ext_cur[static_cast<size_t>(k)],
                                    kUpNormal);
                        }
                        ext_prev = ext_cur;
                    }

                    term.lip_x = wlc.lip_x;
                    term.lip_y = lip_target_y;
                    term.lip_z = wlc.lip_z;
                    term.dir_x = wlc.dir_x;
                    term.dir_z = wlc.dir_z;
                }
            }
        }
    }

    // -----------------------------------------------------------------------
    // 2. 天然湖泊（L*）：真实湖盆 Marching Triangles 等值线贴岸（局部顶点缓存精确去重）
    // -----------------------------------------------------------------------
    const Vec4f kLakeTangent{1.0f, 0.0f, 0.0f, 1.0f};

    for (size_t l = 0; l < body.lakes.size() && l < topo.lake_containers.size(); ++l) {
        const int32_t cidx = topo.lake_containers[l];
        if (cidx < 0 || static_cast<size_t>(cidx) >= g.containers.size()) continue;
        const auto &cdef = g.containers[static_cast<size_t>(cidx)];
        if (cdef.retired || cdef.knots.empty()) continue;

        const double vol = state.volumes_m3[static_cast<size_t>(cidx)];
        const double head_m = world.head_m(state, cidx);
        const double bed_m = cdef.knots.front().head_m;
        const double depth_m = std::max(0.0, head_m - bed_m);
        if (vol <= 1e-6 || depth_m <= 1e-4) continue;

        const size_t idx_before_lake = r_surface.indices.size();

        if (l < topo.lake_grids.size()) {
            const auto &lg = topo.lake_grids[l];
            const size_t grid_total = static_cast<size_t>(lg.rows) * static_cast<size_t>(lg.cols);
            if (lg.cols >= 2 && lg.rows >= 2 &&
                    lg.ground_y.size() == grid_total &&
                    lg.land.size() == grid_total) {
                const bool has_barrier = (lg.barrier_y.size() == grid_total);
                const float yf = static_cast<float>(head_m);
                const float y_shore = static_cast<float>(head_m - 0.04); // 岸线微沉 4cm 防漏光

                std::vector<int32_t> wet_vid(grid_total, -1);
                std::vector<int32_t> edge_h_vid(grid_total, -1);
                std::vector<int32_t> edge_v_vid(grid_total, -1);
                std::vector<int32_t> edge_d_vid(grid_total, -1);

                auto eval_corner = [&](int32_t c, int32_t r) noexcept -> LakeCorner {
                    const size_t gi = static_cast<size_t>(r) * static_cast<size_t>(lg.cols) + static_cast<size_t>(c);
                    LakeCorner out_c;
                    out_c.c = c;
                    out_c.r = r;
                    out_c.x = lg.west_m + static_cast<double>(c) * lg.step_x_m;
                    out_c.z = lg.north_m + static_cast<double>(r) * lg.step_z_m;
                    if (!lg.land[gi]) {
                        out_c.ground_d = -1.0;
                        out_c.d = -1.0;
                        out_c.wet = false;
                    } else {
                        const double gy = static_cast<double>(lg.ground_y[gi]);
                        const double by = has_barrier ? static_cast<double>(lg.barrier_y[gi]) : gy;
                        out_c.ground_d = head_m - gy;
                        out_c.d = head_m - by;
                        out_c.wet = (out_c.d > 0.0);
                    }
                    return out_c;
                };

                auto get_wet_v = [&](const LakeCorner &p) -> int32_t {
                    const size_t gi = static_cast<size_t>(p.r) * static_cast<size_t>(lg.cols) +
                            static_cast<size_t>(p.c);
                    int32_t &slot = wet_vid[gi];
                    if (slot < 0) {
                        slot = add_surface_vert(
                                r_surface,
                                {static_cast<float>(p.x), yf, static_cast<float>(p.z)},
                                kUpNormal,
                                kLakeTangent,
                                {0.0f, 0.0f, 1.0f, static_cast<float>(std::max(0.005, p.ground_d))});
                    }
                    return slot;
                };

                auto get_shore_v = [&](const LakeCorner &w, const LakeCorner &dry) -> int32_t {
                    const int32_t min_c = std::min(w.c, dry.c);
                    const int32_t min_r = std::min(w.r, dry.r);
                    const int32_t dc = std::abs(w.c - dry.c);
                    const int32_t dr = std::abs(w.r - dry.r);
                    const size_t ei = static_cast<size_t>(min_r) * static_cast<size_t>(lg.cols) +
                            static_cast<size_t>(min_c);

                    int32_t *slot_ptr = nullptr;
                    if (dr == 0 && dc == 1) {
                        slot_ptr = &edge_h_vid[ei];
                    } else if (dc == 0 && dr == 1) {
                        slot_ptr = &edge_v_vid[ei];
                    } else if (dc == 1 && dr == 1 && (w.c - dry.c) == (w.r - dry.r)) {
                        slot_ptr = &edge_d_vid[ei];
                    }
                    if (slot_ptr && *slot_ptr >= 0) {
                        return *slot_ptr;
                    }

                    const double denom = w.d - dry.d;
                    const double t = (std::abs(denom) > 1e-9) ? std::clamp(w.d / denom, 0.0, 1.0) : 0.5;
                    const float sx = static_cast<float>(w.x + t * (dry.x - w.x));
                    const float sz = static_cast<float>(w.z + t * (dry.z - w.z));
                    const int32_t vid = add_surface_vert(
                            r_surface,
                            {sx, y_shore, sz},
                            kUpNormal,
                            kLakeTangent,
                            {0.0f, 0.0f, 1.0f, 0.0f});
                    if (slot_ptr) {
                        *slot_ptr = vid;
                    }
                    return vid;
                };

                std::vector<LakeCorner> row_top(static_cast<size_t>(lg.cols));
                std::vector<LakeCorner> row_bot(static_cast<size_t>(lg.cols));
                for (int32_t c = 0; c < lg.cols; ++c) {
                    row_top[static_cast<size_t>(c)] = eval_corner(c, 0);
                }

                for (int32_t r = 0; r + 1 < lg.rows; ++r) {
                    for (int32_t c = 0; c < lg.cols; ++c) {
                        row_bot[static_cast<size_t>(c)] = eval_corner(c, r + 1);
                    }
                    for (int32_t c = 0; c + 1 < lg.cols; ++c) {
                        const LakeCorner &p00 = row_top[static_cast<size_t>(c)];
                        const LakeCorner &p10 = row_top[static_cast<size_t>(c + 1)];
                        const LakeCorner &p11 = row_bot[static_cast<size_t>(c + 1)];
                        const LakeCorner &p01 = row_bot[static_cast<size_t>(c)];

                        if (!p00.wet && !p10.wet && !p11.wet && !p01.wet) {
                            continue;
                        }
                        emit_marching_lake_triangle(r_surface, p00, p10, p11, kUpNormal, get_wet_v, get_shore_v);
                        emit_marching_lake_triangle(r_surface, p00, p11, p01, kUpNormal, get_wet_v, get_shore_v);
                    }
                    std::swap(row_top, row_bot);
                }
            }
        }

        // 仅当某极小湖格网异常为空或水位极浅低于最粗采样格点时，回退贴岸极简多边形
        if (r_surface.indices.size() == idx_before_lake) {
            constexpr int kFallbackSlices = 16;
            const double area_m2 = container_surface_area_m2(cdef, vol);
            const double radius_m = std::sqrt(std::max(1.0, area_m2) / kPi);
            const auto &lk = body.lakes[l];
            const float y_f = static_cast<float>(head_m);
            const float y_shore = static_cast<float>(head_m - 0.04);

            const int32_t center_v = add_surface_vert(
                    r_surface,
                    {static_cast<float>(lk.cx), y_f, static_cast<float>(lk.cz)},
                    kUpNormal,
                    kLakeTangent,
                    {0.0f, 0.0f, 1.0f, static_cast<float>(depth_m)});
            const int32_t ring0 = static_cast<int32_t>(r_surface.positions.size());
            for (int s = 0; s < kFallbackSlices; ++s) {
                const double ang = (2.0 * kPi * static_cast<double>(s)) / static_cast<double>(kFallbackSlices);
                const float px = static_cast<float>(lk.cx + radius_m * std::cos(ang));
                const float pz = static_cast<float>(lk.cz + radius_m * std::sin(ang));
                add_surface_vert(
                        r_surface,
                        {px, y_shore, pz},
                        kUpNormal,
                        kLakeTangent,
                        {0.0f, 0.0f, 1.0f, 0.0f});
            }
            for (int s = 0; s < kFallbackSlices; ++s) {
                const int s_next = (s + 1) % kFallbackSlices;
                emit_tri_facing(r_surface.positions, r_surface.indices,
                        center_v, ring0 + s, ring0 + s_next, kUpNormal);
            }
        }
    }
}

void append_dynamic_overlays(
        const isl::IslandBody3D &body,
        const cw::IslandContainerModel &model,
        const cw::ContainerWorld &world,
        const cw::WorldState &state,
        const EntityRegistry &registry,
        const MeshTopoBinding &topo,
        const std::vector<LiveReachTerminal> *opt_reach_terminals,
        WaterSurfaceMeshData &r_canal_surface,
        WaterfallMeshData &r_falls,
        StructureOverlayMeshData &r_structures) {
    const auto &g = world.graph();
    const Vec3f kUpNormal{0.0f, 1.0f, 0.0f};

    std::unordered_map<int32_t, size_t> container_to_span_idx;
    std::vector<int32_t> reach_last_span_idx;
    if (!opt_reach_terminals) {
        reach_last_span_idx.assign(body.reaches.size(), -1);
    }
    container_to_span_idx.reserve(topo.reach_spans.size());
    for (size_t si = 0; si < topo.reach_spans.size(); ++si) {
        const auto &sp = topo.reach_spans[si];
        if (sp.container_idx >= 0) {
            container_to_span_idx[sp.container_idx] = si;
        }
        if (!opt_reach_terminals && sp.record_id >= 0 &&
                static_cast<size_t>(sp.record_id) < reach_last_span_idx.size() &&
                sp.seg_idx == sp.seg_count - 1) {
            reach_last_span_idx[static_cast<size_t>(sp.record_id)] = static_cast<int32_t>(si);
        }
    }

    // -----------------------------------------------------------------------
    // 1. 动态开挖水渠（ExcavatedCanal）：5 列贴合梯形渠槽（平底 width_m + 两侧 1.5m 斜坡护岸）+ 进水口 2.0m 插河衔接
    // -----------------------------------------------------------------------
    for (const auto &tr : registry.transforms().dense()) {
        EntityKind kind = EntityKind::RiverSegment;
        if (!registry.try_get_kind(tr.entity_id, kind) || kind != EntityKind::ExcavatedCanal) continue;
        const TerrainEditEntry *edit = registry.find_terrain_edit(tr.entity_id);
        const WaterBindingEntry *wb = registry.find_water_binding(tr.entity_id);
        if (!edit || !wb || wb->container_idx < 0 ||
                static_cast<size_t>(wb->container_idx) >= g.containers.size()) {
            continue;
        }
        const auto &cdef = g.containers[static_cast<size_t>(wb->container_idx)];
        if (cdef.retired) continue;

        const double vol = state.volumes_m3[static_cast<size_t>(wb->container_idx)];
        const double head_m = world.head_m(state, wb->container_idx);
        const double depth_m = head_m - edit->bed_y_m;
        if (vol <= 1e-6 || depth_m <= 1e-4) continue;

        double x0 = edit->x0_m;
        double z0 = edit->z0_m;
        double x1 = edit->x1_m;
        double z1 = edit->z1_m;
        double dx = x1 - x0;
        double dz = z1 - z0;
        double len = std::hypot(dx, dz);
        if (len <= 1e-3) continue;

        double tx = dx / len;
        double tz = dz / len;

        // 判定进水口端并向 source 水体方向延伸 2.0m 插入河槽，使渠水与河水视觉无缝连通
        int32_t src_cidx = -1;
        double q_signed = 0.0;
        if (wb->primary_door_idx >= 0 &&
                static_cast<size_t>(wb->primary_door_idx) < g.doors.size() &&
                !g.doors[static_cast<size_t>(wb->primary_door_idx)].retired) {
            const auto &pdoor = g.doors[static_cast<size_t>(wb->primary_door_idx)];
            q_signed = world.door_flow_rate_m3s(state, wb->primary_door_idx);
            if (pdoor.a == wb->container_idx) {
                src_cidx = pdoor.b;
            } else {
                src_cidx = pdoor.a;
                // pdoor 为 source(a) -> canal(b)，正流量代表从进水端流向渠尾
            }
        }

        bool extend_at_start = true;
        if (src_cidx >= 0) {
            double d0 = std::numeric_limits<double>::infinity();
            double d1 = std::numeric_limits<double>::infinity();
            auto spit = container_to_span_idx.find(src_cidx);
            if (spit != container_to_span_idx.end()) {
                const auto &src_sp = topo.reach_spans[spit->second];
                if (src_sp.record_id >= 0 && static_cast<size_t>(src_sp.record_id) < body.reaches.size()) {
                    const auto &src_rc = body.reaches[static_cast<size_t>(src_sp.record_id)];
                    if (!src_rc.stations.empty()) {
                        const int32_t i0 = std::clamp<int32_t>(
                                src_sp.st_lo, 0, static_cast<int32_t>(src_rc.stations.size()) - 1);
                        const int32_t i1 = std::clamp<int32_t>(
                                src_sp.st_hi, i0, static_cast<int32_t>(src_rc.stations.size()) - 1);
                        if (i0 == i1) {
                            const auto &st = src_rc.stations[static_cast<size_t>(i0)];
                            d0 = std::hypot(x0 - st.x, z0 - st.z);
                            d1 = std::hypot(x1 - st.x, z1 - st.z);
                        } else {
                            for (int32_t j = i0; j < i1; ++j) {
                                const auto &sa = src_rc.stations[static_cast<size_t>(j)];
                                const auto &sb = src_rc.stations[static_cast<size_t>(j + 1)];
                                double cx = 0.0, cz = 0.0, dist = 0.0;
                                project_to_seg2d(x0, z0, sa.x, sa.z, sb.x, sb.z, cx, cz, dist);
                                d0 = std::min(d0, dist);
                                project_to_seg2d(x1, z1, sa.x, sa.z, sb.x, sb.z, cx, cz, dist);
                                d1 = std::min(d1, dist);
                            }
                        }
                    }
                }
            } else if (static_cast<size_t>(src_cidx) < model.container_geom.size()) {
                const auto &cg = model.container_geom[static_cast<size_t>(src_cidx)];
                if (cg.has_segment) {
                    double cx = 0.0, cz = 0.0;
                    project_to_seg2d(x0, z0, cg.x0_m, cg.z0_m, cg.x1_m, cg.z1_m, cx, cz, d0);
                    project_to_seg2d(x1, z1, cg.x0_m, cg.z0_m, cg.x1_m, cg.z1_m, cx, cz, d1);
                } else if (std::isfinite(cg.x_m) && std::isfinite(cg.z_m)) {
                    d0 = std::hypot(x0 - cg.x_m, z0 - cg.z_m);
                    d1 = std::hypot(x1 - cg.x_m, z1 - cg.z_m);
                }
            }
            if (d1 < d0) {
                extend_at_start = false;
            }
        }

        if (extend_at_start) {
            x0 -= tx * 2.0;
            z0 -= tz * 2.0;
        } else {
            x1 += tx * 2.0;
            z1 += tz * 2.0;
        }
        dx = x1 - x0;
        dz = z1 - z0;
        len = std::hypot(dx, dz);

        const double lx = -tz;
        const double lz = tx;

        // 梯形渠槽横断面：中心平底宽 width_m + 两侧各 1.5m 线性斜坡升至 bed_y_m + trench_depth_m
        constexpr double kCanalSlopeRunM = 1.5;
        const double bed_w = std::max(0.4, edit->width_m);
        const double half_bed_w = 0.5 * bed_w;
        const double trench_depth_m = std::max(0.2, edit->depth_m);
        const double bank_fill_01 = std::clamp(depth_m / trench_depth_m, 0.0, 1.05);
        const double half_wet_w = half_bed_w + kCanalSlopeRunM * bank_fill_01;
        const double inner_toe_w = std::min(half_bed_w, 0.88 * half_wet_w);

        const double wet_area_m2 = std::max(0.10, (bed_w + kCanalSlopeRunM * bank_fill_01) * depth_m);
        const double flow_sign = extend_at_start ? 1.0 : -1.0;
        const double speed = std::clamp((q_signed * flow_sign) / wet_area_m2, -8.0, 8.0);
        const Vec4f tan{static_cast<float>(tx), 0.0f, static_cast<float>(tz), 1.0f};

        const std::array<double, kCanalCrossCols> col_offsets = {
            -half_wet_w,
            -inner_toe_w,
            0.0,
            inner_toe_w,
            half_wet_w,
        };

        const int steps = std::clamp(static_cast<int>(std::ceil(len / 3.5)), 1, 140);
        bool has_prev = false;
        std::array<int32_t, kCanalCrossCols> prev_cols{};

        for (int s = 0; s <= steps; ++s) {
            const double u = static_cast<double>(s) / static_cast<double>(steps);
            const double cx = x0 + dx * u;
            const double cz = z0 + dz * u;

            std::array<int32_t, kCanalCrossCols> cur_cols{};
            for (int c = 0; c < kCanalCrossCols; ++c) {
                const bool is_shore = (c == 0 || c == kCanalCrossCols - 1);
                const double off = col_offsets[static_cast<size_t>(c)];
                const float py = static_cast<float>(is_shore ? (head_m - 0.03) : head_m);
                const float d_col = is_shore ? 0.0f : static_cast<float>(depth_m);
                const double v_scale = is_shore ? 0.60 : 1.0;
                const Vec4f c0{
                    static_cast<float>(tx * speed * v_scale),
                    static_cast<float>(tz * speed * v_scale),
                    0.0f,
                    d_col,
                };
                cur_cols[static_cast<size_t>(c)] = add_surface_vert(
                        r_canal_surface,
                        {static_cast<float>(cx + lx * off), py, static_cast<float>(cz + lz * off)},
                        kUpNormal,
                        tan,
                        c0);
            }

            if (has_prev) {
                for (int c = 0; c + 1 < kCanalCrossCols; ++c) {
                    emit_quad_facing(
                            r_canal_surface.positions,
                            r_canal_surface.indices,
                            prev_cols[static_cast<size_t>(c)],
                            prev_cols[static_cast<size_t>(c + 1)],
                            cur_cols[static_cast<size_t>(c + 1)],
                            cur_cols[static_cast<size_t>(c)],
                            kUpNormal);
                }
            }
            prev_cols = cur_cols;
            has_prev = true;
        }
    }

    // -----------------------------------------------------------------------
    // 2. 悬崖外流瀑布水帘：真实崖唇零缝隙衔接 + 前 4 步圆弧翻唇 + 5 列拱形水帘 + 地形撞击截断 + 底部溅雾带
    // -----------------------------------------------------------------------
    constexpr int kFallSteps = 28;
    const double island_cx = body.x0_m + 0.5 * static_cast<double>(std::max(1, body.cols)) * body.spacing_m;
    const double island_cz = body.z0_m + 0.5 * static_cast<double>(std::max(1, body.rows)) * body.spacing_m;

    bool dammed_ready = false;
    std::unordered_set<int32_t> lazy_dammed;
    std::unordered_map<int32_t, LiveReachTerminal> lazy_terminals;

    auto lookup_reach_terminal = [&](int32_t rid) -> const LiveReachTerminal * {
        if (rid < 0) return nullptr;
        if (opt_reach_terminals) {
            if (static_cast<size_t>(rid) < opt_reach_terminals->size()) {
                return &(*opt_reach_terminals)[static_cast<size_t>(rid)];
            }
            return nullptr;
        }
        auto it = lazy_terminals.find(rid);
        if (it != lazy_terminals.end()) {
            return &it->second;
        }
        LiveReachTerminal computed;
        if (static_cast<size_t>(rid) < reach_last_span_idx.size()) {
            const int32_t si = reach_last_span_idx[static_cast<size_t>(rid)];
            if (si >= 0) {
                if (!dammed_ready) {
                    lazy_dammed = collect_dammed_containers(registry);
                    dammed_ready = true;
                }
                computed = eval_reach_terminal_fast(
                        body, world, state, topo, lazy_dammed, static_cast<size_t>(si));
            }
        }
        return &lazy_terminals.emplace(rid, computed).first->second;
    };

    for (size_t e = 0; e < g.doors.size(); ++e) {
        const auto &dd = g.doors[e];
        if (!dd.feeds_waterfall || dd.retired) continue;

        const double q_now = std::max(0.0, world.door_flow_rate_m3s(state, static_cast<int32_t>(e)));
        const double inflight = (e < state.waterfall_inflight_m3.size()) ? state.waterfall_inflight_m3[e] : 0.0;
        if (!(q_now > 1e-4 || inflight > 1e-6)) continue;

        const double q_eff = std::max(q_now, inflight / std::max(1.0, dd.waterfall_delay_s));

        double lip_x = 0.0;
        double lip_y = 0.0;
        double lip_z = 0.0;
        double dir_x = 1.0;
        double dir_z = 0.0;
        double base_w = 4.0;
        double live_wet_w = 0.0;
        bool resolved_lip = false;
        const WaterfallLipCache *lip_cache = nullptr;

        if (e < topo.door_to_reach_id.size() && topo.door_to_reach_id[e] >= 0) {
            const int32_t rid = topo.door_to_reach_id[e];
            if (static_cast<size_t>(rid) < topo.reach_lips.size() &&
                    topo.reach_lips[static_cast<size_t>(rid)].valid) {
                lip_cache = &topo.reach_lips[static_cast<size_t>(rid)];
                lip_x = lip_cache->lip_x;
                lip_z = lip_cache->lip_z;
                dir_x = lip_cache->dir_x;
                dir_z = lip_cache->dir_z;
                base_w = lip_cache->base_w;
                lip_y = lip_cache->lip_bed_y + 0.15;
                resolved_lip = true;
            }
            const LiveReachTerminal *term_ptr = lookup_reach_terminal(rid);
            if (term_ptr && term_ptr->valid) {
                lip_x = term_ptr->lip_x;
                lip_y = term_ptr->lip_y; // 精确等于河道末站实际水面高程 y_surf（零缝隙）
                lip_z = term_ptr->lip_z;
                dir_x = term_ptr->dir_x;
                dir_z = term_ptr->dir_z;
                live_wet_w = term_ptr->wet_w;
                resolved_lip = true;
            } else if (!resolved_lip && static_cast<size_t>(rid) < body.reaches.size() &&
                    !body.reaches[static_cast<size_t>(rid)].stations.empty()) {
                const auto &rc = body.reaches[static_cast<size_t>(rid)];
                const int32_t last_idx = static_cast<int32_t>(rc.stations.size()) - 1;
                const auto &st = rc.stations.back();
                lip_x = st.x;
                lip_z = st.z;
                lip_y = st.z_thalweg + std::min(0.35, st.d_max_m);
                base_w = std::max(1.2, st.w_bf_m);
                station_unit_tangent(rc, last_idx, dir_x, dir_z);
                resolved_lip = true;
            }
        }

        if (!resolved_lip && dd.a >= 0 && static_cast<size_t>(dd.a) < model.container_geom.size()) {
            const auto &cg = model.container_geom[static_cast<size_t>(dd.a)];
            base_w = std::max(1.2, cg.width_m);
            const double c_bed = (static_cast<size_t>(dd.a) < g.containers.size() &&
                                  !g.containers[static_cast<size_t>(dd.a)].knots.empty())
                    ? g.containers[static_cast<size_t>(dd.a)].knots.front().head_m
                    : 0.0;
            lip_y = std::max(c_bed, world.head_m(state, dd.a));
            if (cg.has_segment) {
                lip_x = cg.x1_m;
                lip_z = cg.z1_m;
                const double dn = std::hypot(cg.x1_m - cg.x0_m, cg.z1_m - cg.z0_m);
                if (dn > 1e-6) {
                    dir_x = (cg.x1_m - cg.x0_m) / dn;
                    dir_z = (cg.z1_m - cg.z0_m) / dn;
                }
                resolved_lip = true;
            } else if (std::isfinite(cg.x_m) && std::isfinite(cg.z_m)) {
                lip_x = cg.x_m;
                lip_z = cg.z_m;
                const double rn = std::hypot(lip_x - island_cx, lip_z - island_cz);
                if (rn > 1e-6) {
                    dir_x = (lip_x - island_cx) / rn;
                    dir_z = (lip_z - island_cz) / rn;
                }
                resolved_lip = true;
            }
        }
        if (!resolved_lip) continue;

        const double max_drop_m = (lip_cache && lip_cache->valid)
                ? std::clamp(lip_cache->cliff_drop_m, 50.0, 260.0)
                : std::clamp(body.cliff_m * 1.15, 50.0, 260.0);
        const double t_total = std::sqrt(2.0 * max_drop_m / kGravity);
        const double v_horiz = std::clamp(1.65 + 0.72 * std::cbrt(q_eff), 1.65, 6.8);
        const double width_m = (live_wet_w > 0.25)
                ? live_wet_w
                : std::clamp(
                          base_w * (0.42 + 0.58 * std::tanh(q_eff / std::max(0.5, base_w))),
                          1.0, std::max(1.8, base_w * 1.30));
        const double base_half_thick = 0.5 * std::clamp(
                0.20 + 0.28 * std::cbrt(q_eff / std::max(0.5, width_m)),
                0.20, 1.60);

        auto query_fall_ground = [&](double horiz_d, double qx, double qz, bool &r_on_land) -> double {
            if (lip_cache && horiz_d >= 0.0 &&
                    horiz_d <= static_cast<double>(WaterfallLipCache::kRaySamples - 1) * WaterfallLipCache::kRayStepM) {
                const double f = horiz_d / WaterfallLipCache::kRayStepM;
                const int k0 = std::min(WaterfallLipCache::kRaySamples - 2, static_cast<int>(std::floor(f)));
                const int k1 = k0 + 1;
                const bool l0 = lip_cache->ray_land[static_cast<size_t>(k0)] != 0;
                const bool l1 = lip_cache->ray_land[static_cast<size_t>(k1)] != 0;
                if (!l0 && !l1) {
                    r_on_land = false;
                    return -1.0e9;
                }
                if (l0 && l1) {
                    r_on_land = true;
                    const double alpha = f - static_cast<double>(k0);
                    return (1.0 - alpha) * static_cast<double>(lip_cache->ray_ground_y[static_cast<size_t>(k0)]) +
                            alpha * static_cast<double>(lip_cache->ray_ground_y[static_cast<size_t>(k1)]);
                }
                r_on_land = l0 ? (f - static_cast<double>(k0) < 0.5) : (f - static_cast<double>(k0) >= 0.5);
                return r_on_land
                        ? static_cast<double>(lip_cache->ray_ground_y[static_cast<size_t>(l0 ? k0 : k1)])
                        : -1.0e9;
            }
            const auto surf = body.sample_collision_surface(qx, qz);
            r_on_land = surf.land && surf.coast_dist_m > 0.0 && std::isfinite(surf.ground_y);
            return r_on_land ? surf.ground_y : -1.0e9;
        };

        struct FallTrackPt {
            double x = 0.0;
            double y = 0.0;
            double z = 0.0;
            double vx_h = 1.0;
            double vy = 0.0;
            double arc_m = 0.0;
        };
        std::vector<FallTrackPt> track;
        track.reserve(static_cast<size_t>(kFallSteps + 2));

        // 前 4 步采用加密二次时间映射 + 翻唇水平圆弧推距，切向从纯水平 (dir_x, 0, dir_z) 圆顺过渡至自由抛物线
        constexpr double kLipPushM = 0.60;
        constexpr double kLipPushTauS = 0.22;
        bool hit_terrain = false;

        for (int s = 0; s <= kFallSteps; ++s) {
            const double u_raw = static_cast<double>(s) / static_cast<double>(kFallSteps);
            const double tau = 0.16 * u_raw + 0.84 * u_raw * u_raw;
            const double t = t_total * tau;
            const double exp_term = std::exp(-t / kLipPushTauS);
            const double horiz_d = v_horiz * t + kLipPushM * (1.0 - exp_term);
            const double cx = lip_x + dir_x * horiz_d;
            const double cz = lip_z + dir_z * horiz_d;
            // s == 0 严格锁定水平切向 vy == 0；前 4 步用平滑开启因子消除崖口折角
            const double roll_blend = (s <= 4)
                    ? ((static_cast<double>(s) / 4.0) * (static_cast<double>(s) / 4.0) *
                       (3.0 - 2.0 * (static_cast<double>(s) / 4.0)))
                    : 1.0;
            const double cy = lip_y - 0.5 * kGravity * t * t * (0.25 + 0.75 * roll_blend);
            const double vx_inst = v_horiz + (kLipPushM / kLipPushTauS) * exp_term;
            const double vy_inst = -kGravity * t * (0.25 + 0.75 * roll_blend);

            // 仅在彻底飞离悬崖崖唇 (horiz_d > 4.0 && u_raw > 0.14) 后再检测下方山阶撞击，避免在崖唇本身误截断
            if (s >= 2 && horiz_d > 4.0 && u_raw > 0.14) {
                bool on_land = false;
                const double gy = query_fall_ground(horiz_d, cx, cz, on_land);
                if (on_land && cy <= gy + 0.15) {
                    const auto &prev = track.back();
                    const double prev_hd = std::hypot(prev.x - lip_x, prev.z - lip_z);
                    bool prev_land = false;
                    const double prev_gy = query_fall_ground(prev_hd, prev.x, prev.z, prev_land);
                    const double clear_prev = prev_land ? std::max(0.0, prev.y - (prev_gy + 0.15)) : 0.25;
                    const double clear_cur = (gy + 0.15) - cy; // >= 0
                    const double denom = clear_prev + clear_cur;
                    const double alpha = (denom > 1e-6) ? std::clamp(clear_prev / denom, 0.05, 1.0) : 0.5;

                    FallTrackPt hit;
                    hit.x = prev.x + alpha * (cx - prev.x);
                    hit.y = prev.y + alpha * (cy - prev.y);
                    hit.z = prev.z + alpha * (cz - prev.z);
                    hit.vx_h = prev.vx_h + alpha * (vx_inst - prev.vx_h);
                    hit.vy = prev.vy + alpha * (vy_inst - prev.vy);
                    hit.arc_m = prev.arc_m + std::sqrt(
                            (hit.x - prev.x) * (hit.x - prev.x) +
                            (hit.y - prev.y) * (hit.y - prev.y) +
                            (hit.z - prev.z) * (hit.z - prev.z));
                    track.push_back(hit);

                    // 在撞击点前缘追加一段贴坡薄展的水雾羽化尾段（绝不穿入山坡）
                    const double flare_hd = std::hypot(hit.x - lip_x, hit.z - lip_z) + 0.45;
                    const double fx = lip_x + dir_x * flare_hd;
                    const double fz = lip_z + dir_z * flare_hd;
                    bool flare_land = false;
                    const double fgy = query_fall_ground(flare_hd, fx, fz, flare_land);
                    FallTrackPt feather;
                    feather.x = fx;
                    feather.z = fz;
                    feather.y = flare_land ? std::max(fgy + 0.12, hit.y - 0.30) : (hit.y - 0.25);
                    feather.vx_h = hit.vx_h * 0.85;
                    feather.vy = std::min(-0.35, feather.y - hit.y);
                    feather.arc_m = hit.arc_m + std::sqrt(
                            (feather.x - hit.x) * (feather.x - hit.x) +
                            (feather.y - hit.y) * (feather.y - hit.y) +
                            (feather.z - hit.z) * (feather.z - hit.z));
                    track.push_back(feather);

                    hit_terrain = true;
                    break;
                }
            }

            FallTrackPt pt;
            pt.x = cx;
            pt.y = cy;
            pt.z = cz;
            pt.vx_h = vx_inst;
            pt.vy = vy_inst;
            if (!track.empty()) {
                const auto &prev = track.back();
                pt.arc_m = prev.arc_m + std::sqrt(
                        (cx - prev.x) * (cx - prev.x) +
                        (cy - prev.y) * (cy - prev.y) +
                        (cz - prev.z) * (cz - prev.z));
            }
            track.push_back(pt);
        }

        if (track.size() < 2) continue;

        const double total_arc = std::max(0.25, track.back().arc_m);
        const double actual_drop_m = std::max(0.8, lip_y - track.back().y);
        const double lx = -dir_z;
        const double lz = dir_x;

        bool has_prev_fall = false;
        std::array<int32_t, kFallCrossCols> prev_front{};
        std::array<int32_t, kFallCrossCols> prev_back{};

        double bot_w = width_m;
        double bot_speed = v_horiz;

        for (size_t s = 0; s < track.size(); ++s) {
            const auto &pt = track[s];
            const double v_norm = (s + 1 == track.size())
                    ? 1.0
                    : std::clamp(pt.arc_m / total_arc, 0.0, 1.0);
            const double speed = std::hypot(pt.vx_h, pt.vy);
            const Vec3f n_front = normalize3(dir_x * (-pt.vy), pt.vx_h, dir_z * (-pt.vy));

            // 随下坠距离自然加宽散开；撞击山坡或坠入底部云雾区时柔顺展宽羽化
            const double spread = hit_terrain
                    ? (1.0 + 0.22 * v_norm + 0.45 * v_norm * v_norm * v_norm)
                    : (1.0 + 0.18 * v_norm + 0.36 * v_norm * v_norm);
            const double w_cur = width_m * spread;
            const double hw = 0.5 * w_cur;
            bot_w = w_cur;
            bot_speed = speed;

            // s == 0 严格贴平河道水面断面，随后圆顺鼓起成中间厚、两侧收薄的自然拱形水帘
            const double lip_ramp = std::clamp(v_norm / 0.14, 0.0, 1.0);
            const double smooth_ramp = lip_ramp * lip_ramp * (3.0 - 2.0 * lip_ramp);
            const double end_thin = hit_terrain ? (1.0 - 0.55 * v_norm * v_norm) : (1.0 - 0.22 * v_norm * v_norm * v_norm);
            const double arch_amp = std::min(0.62, 0.20 + 0.048 * width_m) * smooth_ramp * end_thin;
            const double half_thick = base_half_thick * (0.10 + 0.90 * smooth_ramp) * end_thin;

            const Vec4f c0{
                static_cast<float>(speed),
                static_cast<float>(q_eff),
                static_cast<float>(w_cur),
                static_cast<float>(actual_drop_m),
            };
            const float vf = static_cast<float>(v_norm);

            std::array<int32_t, kFallCrossCols> cur_front{};
            std::array<int32_t, kFallCrossCols> cur_back{};

            for (int c = 0; c < kFallCrossCols; ++c) {
                const double uc = static_cast<double>(c) / static_cast<double>(kFallCrossCols - 1);
                const double lat = 2.0 * uc - 1.0;      // [-1, +1]
                const double arch = 1.0 - lat * lat;    // 中心 1.0，两侧边缘 0.0（自然收薄）
                const double local_ht = half_thick * (0.06 + 0.94 * arch);
                const double local_bulge = arch_amp * arch;

                const double bx = pt.x + lx * (lat * hw);
                const double by = pt.y;
                const double bz = pt.z + lz * (lat * hw);

                const double f_shift = local_bulge + local_ht;
                const double b_shift = local_bulge - local_ht;

                const Vec3f n_f = normalize3(
                        n_front[0] + 0.36 * lat * lx * smooth_ramp,
                        n_front[1],
                        n_front[2] + 0.36 * lat * lz * smooth_ramp);
                const Vec3f n_b = {-n_f[0], -n_f[1], -n_f[2]};

                const Vec3f pf{
                    static_cast<float>(bx + n_front[0] * f_shift),
                    static_cast<float>(by + n_front[1] * f_shift),
                    static_cast<float>(bz + n_front[2] * f_shift),
                };
                const Vec3f pb{
                    static_cast<float>(bx + n_front[0] * b_shift),
                    static_cast<float>(by + n_front[1] * b_shift),
                    static_cast<float>(bz + n_front[2] * b_shift),
                };

                const float uf = static_cast<float>(uc);
                cur_front[static_cast<size_t>(c)] = add_fall_vert(r_falls, pf, n_f, {uf, vf}, c0);
                cur_back[static_cast<size_t>(c)] = add_fall_vert(r_falls, pb, n_b, {uf, vf}, c0);
            }

            if (has_prev_fall) {
                for (int c = 0; c + 1 < kFallCrossCols; ++c) {
                    const Vec3f nf_hint = r_falls.normals[static_cast<size_t>(cur_front[static_cast<size_t>(c)])];
                    const Vec3f nb_hint = r_falls.normals[static_cast<size_t>(cur_back[static_cast<size_t>(c)])];
                    emit_quad_facing(
                            r_falls.positions, r_falls.indices,
                            prev_front[static_cast<size_t>(c)],
                            prev_front[static_cast<size_t>(c + 1)],
                            cur_front[static_cast<size_t>(c + 1)],
                            cur_front[static_cast<size_t>(c)],
                            nf_hint);
                    emit_quad_facing(
                            r_falls.positions, r_falls.indices,
                            prev_back[static_cast<size_t>(c)],
                            prev_back[static_cast<size_t>(c + 1)],
                            cur_back[static_cast<size_t>(c + 1)],
                            cur_back[static_cast<size_t>(c)],
                            nb_hint);
                }
            }
            prev_front = cur_front;
            prev_back = cur_back;
            has_prev_fall = true;
        }

        // 瀑布落点溅雾带：追加以 UV=(0.5,0.5) 为圆心向 [0,1]^2 径向羽化的三维水雾冠片（custom0.w = -actual_drop_m 负值标记）
        {
            constexpr int kMistSlices = 12;
            const auto &bot = track.back();
            const double r_mid = std::max(1.10, 0.60 * bot_w + 0.38 * std::cbrt(q_eff));
            const double r_out = std::clamp(1.22 * bot_w + 0.92 * std::cbrt(q_eff), 2.2, std::max(5.2, bot_w * 2.4));
            const double crown_h = 0.62 + 0.40 * std::min(3.0, std::cbrt(q_eff));
            const double center_x = bot.x + dir_x * (0.12 * bot_w);
            const double center_z = bot.z + dir_z * (0.12 * bot_w);

            auto lift_above_ground = [&](double mx, double my, double mz, double min_clear_m) -> float {
                if (!hit_terrain) return static_cast<float>(my);
                const double hd = (mx - lip_x) * dir_x + (mz - lip_z) * dir_z;
                bool m_land = false;
                const double m_gy = query_fall_ground(hd, mx, mz, m_land);
                if (m_land && std::isfinite(m_gy)) {
                    my = std::max(my, m_gy + min_clear_m);
                }
                return static_cast<float>(my);
            };

            const Vec4f c0_mist{
                static_cast<float>(std::max(0.8, bot_speed * 0.45)),
                static_cast<float>(q_eff),
                static_cast<float>(bot_w * 1.50),
                static_cast<float>(-actual_drop_m),
            };

            const float center_y = lift_above_ground(center_x, bot.y + crown_h, center_z, 0.55);
            const int32_t v_center = add_fall_vert(
                    r_falls,
                    {static_cast<float>(center_x), center_y, static_cast<float>(center_z)},
                    kUpNormal,
                    {0.5f, 0.5f},
                    c0_mist);

            std::array<int32_t, kMistSlices> ring_mid{};
            std::array<int32_t, kMistSlices> ring_out{};

            for (int ms = 0; ms < kMistSlices; ++ms) {
                const double ang = (2.0 * kPi * static_cast<double>(ms)) / static_cast<double>(kMistSlices);
                const double ca = std::cos(ang);
                const double sa = std::sin(ang);
                // 朝瀑布前向略微拉长溅射椭圆包络
                const double fwd_bias = 1.0 + 0.25 * std::max(0.0, ca);
                const double rx = dir_x * ca + lx * sa;
                const double rz = dir_z * ca + lz * sa;

                const Vec3f n_mid = normalize3(rx * 0.42, 0.90, rz * 0.42);
                const Vec3f n_out = normalize3(rx * 0.65, 0.76, rz * 0.65);

                const double mx1 = center_x + rx * (r_mid * fwd_bias);
                const double mz1 = center_z + rz * (r_mid * fwd_bias);
                const float my1 = lift_above_ground(mx1, bot.y + crown_h * 0.62, mz1, 0.38);

                const double out_drop = hit_terrain ? 0.22 : -0.25;
                const double mx2 = center_x + rx * (r_out * fwd_bias);
                const double mz2 = center_z + rz * (r_out * fwd_bias);
                const float my2 = lift_above_ground(mx2, bot.y + out_drop, mz2, 0.24);

                const float u_mid = static_cast<float>(0.5 + 0.25 * ca);
                const float v_mid = static_cast<float>(0.5 + 0.25 * sa);
                const float u_out = static_cast<float>(0.5 + 0.48 * ca);
                const float v_out = static_cast<float>(0.5 + 0.48 * sa);

                ring_mid[static_cast<size_t>(ms)] = add_fall_vert(
                        r_falls,
                        {static_cast<float>(mx1), my1, static_cast<float>(mz1)},
                        n_mid,
                        {u_mid, v_mid},
                        c0_mist);
                ring_out[static_cast<size_t>(ms)] = add_fall_vert(
                        r_falls,
                        {static_cast<float>(mx2), my2, static_cast<float>(mz2)},
                        n_out,
                        {u_out, v_out},
                        c0_mist);
            }

            for (int ms = 0; ms < kMistSlices; ++ms) {
                const int ms_next = (ms + 1) % kMistSlices;
                const Vec3f n_hint = r_falls.normals[static_cast<size_t>(ring_mid[static_cast<size_t>(ms)])];
                emit_tri_facing(
                        r_falls.positions, r_falls.indices,
                        v_center,
                        ring_mid[static_cast<size_t>(ms)],
                        ring_mid[static_cast<size_t>(ms_next)],
                        kUpNormal);
                emit_quad_facing(
                        r_falls.positions, r_falls.indices,
                        ring_mid[static_cast<size_t>(ms)],
                        ring_out[static_cast<size_t>(ms)],
                        ring_out[static_cast<size_t>(ms_next)],
                        ring_mid[static_cast<size_t>(ms_next)],
                        n_hint);
            }
        }
    }

    // -----------------------------------------------------------------------
    // 5. 动态水工结构物（EarthDam 土褐色堤坝块 + WaterBarrel 木色桶身与实时升降蓝色内水面）
    // -----------------------------------------------------------------------
    const Vec4f kDamCrestColor{0.55f, 0.42f, 0.27f, 1.0f};
    const Vec4f kDamBaseColor{0.42f, 0.31f, 0.19f, 1.0f};
    const Vec4f kBarrelWoodTop{0.62f, 0.43f, 0.24f, 1.0f};
    const Vec4f kBarrelWoodBot{0.48f, 0.32f, 0.17f, 1.0f};
    const Vec4f kBarrelWaterColor{0.22f, 0.62f, 0.88f, 0.88f};

    for (const auto &tr : registry.transforms().dense()) {
        EntityKind kind = EntityKind::RiverSegment;
        if (!registry.try_get_kind(tr.entity_id, kind)) continue;

        if (kind == EntityKind::EarthDam) {
            const TerrainEditEntry *edit = registry.find_terrain_edit(tr.entity_id);
            const WaterBindingEntry *wb = registry.find_water_binding(tr.entity_id);

            double x0 = tr.x_m - 4.0;
            double z0 = tr.z_m;
            double x1 = tr.x_m + 4.0;
            double z1 = tr.z_m;
            double bed_y = tr.y_m;
            double crest_y = tr.y_m + 2.0;
            double thick_base = 5.0;

            double intact_01 = 1.0;
            double gate_sill_y = -std::numeric_limits<double>::infinity();
            if (wb && wb->primary_door_idx >= 0 &&
                    static_cast<size_t>(wb->primary_door_idx) < state.doors.size() &&
                    static_cast<size_t>(wb->primary_door_idx) < g.doors.size()) {
                const auto &ds = state.doors[static_cast<size_t>(wb->primary_door_idx)];
                const auto &dd = g.doors[static_cast<size_t>(wb->primary_door_idx)];
                gate_sill_y = ds.sill_m;
                if (ds.breached) {
                    intact_01 = 0.15;
                } else if (dd.erodible_boundary && ds.init_sill_m > dd.base_sill_m + 1e-4) {
                    intact_01 = std::clamp(
                            (ds.sill_m - dd.base_sill_m) / (ds.init_sill_m - dd.base_sill_m),
                            0.15,
                            1.0);
                }
            }

            if (edit) {
                x0 = edit->x0_m;
                z0 = edit->z0_m;
                x1 = edit->x1_m;
                z1 = edit->z1_m;
                bed_y = edit->bed_y_m;
                const double local_crest_y = bed_y +
                        (std::max(0.8, edit->depth_m) + std::max(0.35, edit->crest_raise_m)) * intact_01;
                crest_y = std::isfinite(gate_sill_y) ? std::max(local_crest_y, gate_sill_y) : local_crest_y;
                thick_base = std::max(2.4, edit->width_m);
            } else if (std::isfinite(gate_sill_y)) {
                crest_y = std::max(bed_y + 0.15, gate_sill_y);
            }

            double ax = x1 - x0;
            double az = z1 - z0;
            double alen = std::hypot(ax, az);
            if (alen <= 1e-3) {
                x0 = tr.x_m - 4.0;
                x1 = tr.x_m + 4.0;
                z0 = z1 = tr.z_m;
                ax = 8.0;
                az = 0.0;
                alen = 8.0;
            }
            ax /= alen;
            az /= alen;
            // 顺河向法线 (nx, nz)
            const double nx = -az;
            const double nz = ax;
            const double hb = 0.5 * thick_base;
            const double ht = 0.28 * thick_base;
            const float yb = static_cast<float>(bed_y - 0.55);
            const float yt = static_cast<float>(crest_y);

            // 底面四角与坝顶四角
            const Vec3f b00{static_cast<float>(x0 - nx * hb), yb, static_cast<float>(z0 - nz * hb)};
            const Vec3f b01{static_cast<float>(x0 + nx * hb), yb, static_cast<float>(z0 + nz * hb)};
            const Vec3f b11{static_cast<float>(x1 + nx * hb), yb, static_cast<float>(z1 + nz * hb)};
            const Vec3f b10{static_cast<float>(x1 - nx * hb), yb, static_cast<float>(z1 - nz * hb)};

            const Vec3f t00{static_cast<float>(x0 - nx * ht), yt, static_cast<float>(z0 - nz * ht)};
            const Vec3f t01{static_cast<float>(x0 + nx * ht), yt, static_cast<float>(z0 + nz * ht)};
            const Vec3f t11{static_cast<float>(x1 + nx * ht), yt, static_cast<float>(z1 + nz * ht)};
            const Vec3f t10{static_cast<float>(x1 - nx * ht), yt, static_cast<float>(z1 - nz * ht)};

            // 坝顶面、上下游迎水坡面、左右岸端封口面
            emit_struct_quad(r_structures, t00, t01, t11, t10, kUpNormal,
                    kDamCrestColor, kDamCrestColor, kDamCrestColor, kDamCrestColor);
            emit_struct_quad(r_structures, b00, b10, t10, t00,
                    normalize3(-nx, 0.35, -nz),
                    kDamBaseColor, kDamBaseColor, kDamCrestColor, kDamCrestColor);
            emit_struct_quad(r_structures, b01, b11, t11, t01,
                    normalize3(nx, 0.35, nz),
                    kDamBaseColor, kDamBaseColor, kDamCrestColor, kDamCrestColor);
            emit_struct_quad(r_structures, b00, b01, t01, t00,
                    normalize3(-ax, 0.0, -az),
                    kDamBaseColor, kDamBaseColor, kDamCrestColor, kDamCrestColor);
            emit_struct_quad(r_structures, b10, b11, t11, t10,
                    normalize3(ax, 0.0, az),
                    kDamBaseColor, kDamBaseColor, kDamCrestColor, kDamCrestColor);
        } else if (kind == EntityKind::WaterBarrel) {
            const PortableEntry *port = registry.find_portable(tr.entity_id);
            const WaterBindingEntry *wb = registry.find_water_binding(tr.entity_id);
            const RecipeDef &rec = RecipeCatalog::instance().by_kind(EntityKind::WaterBarrel);

            const double catch_area = (port && port->catch_area_m2 > 0.0) ? port->catch_area_m2 : rec.catch_area_m2;
            const double outer_r = std::sqrt(std::max(0.08, catch_area) / kPi);
            const double inner_r = outer_r * 0.86;
            const double height_m = std::max(0.3, rec.default_depth_m);
            const double y0 = tr.y_m;
            const double y1 = tr.y_m + height_m;

            constexpr int kBarrelSegs = 12;
            for (int s = 0; s < kBarrelSegs; ++s) {
                const double a0 = (2.0 * kPi * static_cast<double>(s)) / static_cast<double>(kBarrelSegs);
                const double a1 = (2.0 * kPi * static_cast<double>(s + 1)) / static_cast<double>(kBarrelSegs);
                const double c0 = std::cos(a0), s0 = std::sin(a0);
                const double c1 = std::cos(a1), s1 = std::sin(a1);
                const double cm = std::cos(0.5 * (a0 + a1)), sm = std::sin(0.5 * (a0 + a1));

                const Vec3f ob0{static_cast<float>(tr.x_m + outer_r * c0), static_cast<float>(y0), static_cast<float>(tr.z_m + outer_r * s0)};
                const Vec3f ob1{static_cast<float>(tr.x_m + outer_r * c1), static_cast<float>(y0), static_cast<float>(tr.z_m + outer_r * s1)};
                const Vec3f ot1{static_cast<float>(tr.x_m + outer_r * c1), static_cast<float>(y1), static_cast<float>(tr.z_m + outer_r * s1)};
                const Vec3f ot0{static_cast<float>(tr.x_m + outer_r * c0), static_cast<float>(y1), static_cast<float>(tr.z_m + outer_r * s0)};

                const Vec3f ib0{static_cast<float>(tr.x_m + inner_r * c0), static_cast<float>(y0 + 0.04), static_cast<float>(tr.z_m + inner_r * s0)};
                const Vec3f ib1{static_cast<float>(tr.x_m + inner_r * c1), static_cast<float>(y0 + 0.04), static_cast<float>(tr.z_m + inner_r * s1)};
                const Vec3f it1{static_cast<float>(tr.x_m + inner_r * c1), static_cast<float>(y1), static_cast<float>(tr.z_m + inner_r * s1)};
                const Vec3f it0{static_cast<float>(tr.x_m + inner_r * c0), static_cast<float>(y1), static_cast<float>(tr.z_m + inner_r * s0)};

                // 外壁、内壁、桶口顶环、桶底圆盘
                emit_struct_quad(r_structures, ob0, ob1, ot1, ot0,
                        normalize3(cm, 0.0, sm),
                        kBarrelWoodBot, kBarrelWoodBot, kBarrelWoodTop, kBarrelWoodTop);
                emit_struct_quad(r_structures, ib0, ib1, it1, it0,
                        normalize3(-cm, 0.0, -sm),
                        kBarrelWoodBot, kBarrelWoodBot, kBarrelWoodTop, kBarrelWoodTop);
                emit_struct_quad(r_structures, it0, it1, ot1, ot0,
                        kUpNormal,
                        kBarrelWoodTop, kBarrelWoodTop, kBarrelWoodTop, kBarrelWoodTop);

                const int32_t bc = add_struct_vert(r_structures,
                        {static_cast<float>(tr.x_m), static_cast<float>(y0 + 0.04), static_cast<float>(tr.z_m)},
                        kUpNormal, kBarrelWoodBot);
                const int32_t b0 = add_struct_vert(r_structures, ib0, kUpNormal, kBarrelWoodBot);
                const int32_t b1 = add_struct_vert(r_structures, ib1, kUpNormal, kBarrelWoodBot);
                emit_tri_facing(r_structures.positions, r_structures.indices, bc, b0, b1, kUpNormal);
            }

            // 桶内随实时水位升降的水面圆盘
            if (wb && wb->container_idx >= 0 &&
                    static_cast<size_t>(wb->container_idx) < g.containers.size() &&
                    !g.containers[static_cast<size_t>(wb->container_idx)].retired) {
                const double vol = state.volumes_m3[static_cast<size_t>(wb->container_idx)];
                if (vol > 1e-6) {
                    const double head_m = world.head_m(state, wb->container_idx);
                    const float wy = static_cast<float>(std::clamp(head_m, y0 + 0.045, y1 - 0.005));
                    const double wr = inner_r * 0.99;
                    const int32_t wc = add_struct_vert(r_structures,
                            {static_cast<float>(tr.x_m), wy, static_cast<float>(tr.z_m)},
                            kUpNormal, kBarrelWaterColor);
                    int32_t ring0 = static_cast<int32_t>(r_structures.positions.size());
                    for (int s = 0; s < kBarrelSegs; ++s) {
                        const double ang = (2.0 * kPi * static_cast<double>(s)) / static_cast<double>(kBarrelSegs);
                        add_struct_vert(r_structures,
                                {static_cast<float>(tr.x_m + wr * std::cos(ang)), wy,
                                 static_cast<float>(tr.z_m + wr * std::sin(ang))},
                                kUpNormal, kBarrelWaterColor);
                    }
                    for (int s = 0; s < kBarrelSegs; ++s) {
                        const int s_next = (s + 1) % kBarrelSegs;
                        emit_tri_facing(r_structures.positions, r_structures.indices,
                                wc, ring0 + s, ring0 + s_next, kUpNormal);
                    }
                }
            }
        }
    }
}

} // namespace

void build_static_water_surface_mesh(
        const isl::IslandBody3D &body,
        const cw::IslandContainerModel &model,
        const cw::ContainerWorld &world,
        const cw::WorldState &state,
        const EntityRegistry &registry,
        WaterSurfaceMeshData &r_static_surface,
        const MeshTopoBinding *topo_binding) {
    r_static_surface.clear();
    if (!valid_world_state_for_mesh(world, state)) {
        return;
    }
    MeshTopoBinding local_topo;
    const MeshTopoBinding &topo = topo_binding ? *topo_binding : (local_topo = build_mesh_topo_binding(body, model));
    append_static_water_surface(body, model, world, state, registry, topo, r_static_surface, nullptr);
}

void build_dynamic_overlay_meshes(
        const isl::IslandBody3D &body,
        const cw::IslandContainerModel &model,
        const cw::ContainerWorld &world,
        const cw::WorldState &state,
        const EntityRegistry &registry,
        WaterSurfaceMeshData &r_canal_surface,
        WaterfallMeshData &r_falls,
        StructureOverlayMeshData &r_structures,
        const MeshTopoBinding *topo_binding) {
    r_canal_surface.clear();
    r_falls.clear();
    r_structures.clear();
    if (!valid_world_state_for_mesh(world, state)) {
        return;
    }
    MeshTopoBinding local_topo;
    const MeshTopoBinding &topo = topo_binding ? *topo_binding : (local_topo = build_mesh_topo_binding(body, model));
    append_dynamic_overlays(body, model, world, state, registry, topo, nullptr, r_canal_surface, r_falls, r_structures);
}

void build_container_water_meshes(
        const isl::IslandBody3D &body,
        const cw::IslandContainerModel &model,
        const cw::ContainerWorld &world,
        const cw::WorldState &state,
        const EntityRegistry &registry,
        WaterSurfaceMeshData &r_surface,
        WaterfallMeshData &r_falls,
        StructureOverlayMeshData &r_structures,
        const MeshTopoBinding *topo_binding) {
    r_surface.clear();
    r_falls.clear();
    r_structures.clear();
    if (!valid_world_state_for_mesh(world, state)) {
        return;
    }
    MeshTopoBinding local_topo;
    const MeshTopoBinding &topo = topo_binding ? *topo_binding : (local_topo = build_mesh_topo_binding(body, model));

    std::vector<LiveReachTerminal> reach_terminals;
    append_static_water_surface(body, model, world, state, registry, topo, r_surface, &reach_terminals);
    append_dynamic_overlays(
            body, model, world, state, registry, topo, &reach_terminals, r_surface, r_falls, r_structures);
}

} // namespace zhouzhu::world_compose
