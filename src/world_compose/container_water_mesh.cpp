#include "world_compose/container_water_mesh.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace zhouzhu::world_compose {
namespace {

namespace cw = zhouzhu::liquid_water::container;
namespace isl = skyisle::island;

constexpr double kPi = 3.14159265358979323846;
constexpr double kGravity = 9.81;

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

double sum_container_outflow_m3s(const cw::ContainerWorld &world,
        const cw::WorldState &state,
        const cw::IslandContainerModel &model,
        int32_t container_idx,
        int32_t primary_door_idx) {
    const auto &g = world.graph();
    double q_sum = 0.0;
    bool found_any = false;
    for (size_t e = 0; e < g.doors.size(); ++e) {
        const auto &dd = g.doors[e];
        if (dd.retired) continue;
        if (e < model.door_geom.size() && model.door_geom[e].is_bypass) continue;
        if (dd.a == container_idx) {
            const double q = world.door_flow_rate_m3s(state, static_cast<int32_t>(e));
            if (q > 0.0) q_sum += q;
            found_any = true;
        } else if (dd.two_way && dd.b == container_idx) {
            const double q = -world.door_flow_rate_m3s(state, static_cast<int32_t>(e));
            if (q > 0.0) q_sum += q;
            found_any = true;
        }
    }
    if (!found_any && primary_door_idx >= 0 &&
            static_cast<size_t>(primary_door_idx) < g.doors.size() &&
            !g.doors[static_cast<size_t>(primary_door_idx)].retired) {
        q_sum = std::abs(world.door_flow_rate_m3s(state, primary_door_idx));
    }
    return q_sum;
}

} // namespace

MeshTopoBinding build_mesh_topo_binding(
        const isl::IslandBody3D &body,
        const cw::IslandContainerModel &model,
        const cw::IslandAdapterOptions &opts) {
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
                // 端点最近站精确对齐回退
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

            out.reach_spans.push_back(sp);
        }
    }

    return out;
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

    const auto &g = world.graph();
    if (g.containers.empty() || state.volumes_m3.size() != g.containers.size() ||
            state.doors.size() != g.doors.size()) {
        return;
    }

    MeshTopoBinding local_topo;
    const MeshTopoBinding &topo = topo_binding ? *topo_binding : (local_topo = build_mesh_topo_binding(body, model));

    const Vec3f kUpNormal{0.0f, 1.0f, 0.0f};

    // -----------------------------------------------------------------------
    // 1. 天然河道（R*）：沿 body.reaches[r].stations 真实三维河床与 w_bf_m 生成连续水面带
    // -----------------------------------------------------------------------
    for (size_t si = 0; si < topo.reach_spans.size(); ++si) {
        const auto &sp = topo.reach_spans[si];
        if (sp.record_id < 0 || static_cast<size_t>(sp.record_id) >= body.reaches.size()) continue;
        if (sp.container_idx < 0 || static_cast<size_t>(sp.container_idx) >= g.containers.size()) continue;
        const auto &cdef = g.containers[static_cast<size_t>(sp.container_idx)];
        if (cdef.retired || cdef.knots.empty()) continue;

        const double vol = state.volumes_m3[static_cast<size_t>(sp.container_idx)];
        const double head_m = world.head_m(state, sp.container_idx);
        const double c_bed_m = cdef.knots.front().head_m;
        const double h_local = head_m - c_bed_m;
        if (vol <= 1e-6 || h_local <= 1e-4) {
            continue; // 干段跳过
        }

        const auto &rc = body.reaches[static_cast<size_t>(sp.record_id)];
        if (rc.stations.size() < 2) continue;
        const int32_t st_lo = std::clamp<int32_t>(sp.st_lo, 0, static_cast<int32_t>(rc.stations.size()) - 1);
        const int32_t st_hi = std::clamp<int32_t>(sp.st_hi, st_lo, static_cast<int32_t>(rc.stations.size()) - 1);
        if (st_hi <= st_lo) continue;

        // 若同一条河存在相邻上游子容器且有水，在交界断面平滑衔接水深，避免分段接缝跳阶
        double h_up = h_local;
        if (si > 0 && topo.reach_spans[si - 1].record_id == sp.record_id &&
                topo.reach_spans[si - 1].st_hi == st_lo) {
            const int32_t prev_cid = topo.reach_spans[si - 1].container_idx;
            if (prev_cid >= 0 && static_cast<size_t>(prev_cid) < g.containers.size() &&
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

        const double q_m3s = sum_container_outflow_m3s(world, state, model, sp.container_idx, sp.downstream_door_idx);
        const double s_start = rc.stations[static_cast<size_t>(st_lo)].s_m;
        const double s_span = std::max(1e-3, rc.stations[static_cast<size_t>(st_hi)].s_m - s_start);

        int32_t prev_left = -1;
        int32_t prev_right = -1;

        for (int32_t j = st_lo; j <= st_hi; ++j) {
            const auto &st = rc.stations[static_cast<size_t>(j)];
            const double u = std::clamp((st.s_m - s_start) / s_span, 0.0, 1.0);
            const double h_slope = h_up + (h_local - h_up) * u;
            // 平坦段/库区雍水取水平水位 head_m；顺坡流动段沿真实三维深泓线铺设水深，确保不钻入山体地下
            const double y_surf = std::max(head_m, st.z_thalweg + std::min(h_slope, std::max(0.25, st.d_max_m)));
            const double depth_m = std::max(0.0, y_surf - st.z_thalweg);
            if (depth_m <= 1e-4) {
                prev_left = -1;
                prev_right = -1;
                continue;
            }

            double tx = st.tx;
            double tz = st.tz;
            double tnorm = std::hypot(tx, tz);
            if (tnorm <= 1e-6) {
                const int32_t ja = std::max<int32_t>(0, j - 1);
                const int32_t jb = std::min<int32_t>(static_cast<int32_t>(rc.stations.size()) - 1, j + 1);
                tx = rc.stations[static_cast<size_t>(jb)].x - rc.stations[static_cast<size_t>(ja)].x;
                tz = rc.stations[static_cast<size_t>(jb)].z - rc.stations[static_cast<size_t>(ja)].z;
                tnorm = std::hypot(tx, tz);
            }
            if (tnorm > 1e-6) {
                tx /= tnorm;
                tz /= tnorm;
            } else {
                tx = 1.0;
                tz = 0.0;
            }

            const double lx = -tz;
            const double lz = tx;
            const double d_ref = std::max(0.20, st.d_max_m);
            const double w_scale = (depth_m <= d_ref)
                    ? (0.40 + 0.60 * (depth_m / d_ref))
                    : std::min(1.8, 1.0 + 0.35 * ((depth_m - d_ref) / d_ref));
            const double max_w = std::max(st.w_bf_m * 1.25, st.w_fp_m);
            const double wet_w = std::clamp(st.w_bf_m * w_scale, 0.8, std::max(1.2, max_w)) + 0.4;
            const double half_w = 0.5 * wet_w;

            const double area_cross = std::max(0.05, wet_w * depth_m);
            const double speed = std::clamp(q_m3s / area_cross, 0.0, 12.0);
            const float vx = static_cast<float>(tx * speed);
            const float vz = static_cast<float>(tz * speed);
            const Vec4f tan{static_cast<float>(tx), 0.0f, static_cast<float>(tz), 1.0f};
            const Vec4f c0_center{vx, vz, 0.0f, static_cast<float>(depth_m)};

            const Vec3f p_left{
                static_cast<float>(st.x - lx * half_w),
                static_cast<float>(y_surf),
                static_cast<float>(st.z - lz * half_w),
            };
            const Vec3f p_right{
                static_cast<float>(st.x + lx * half_w),
                static_cast<float>(y_surf),
                static_cast<float>(st.z + lz * half_w),
            };

            const int32_t cur_left = add_surface_vert(r_surface, p_left, kUpNormal, tan, c0_center);
            const int32_t cur_right = add_surface_vert(r_surface, p_right, kUpNormal, tan, c0_center);
            if (prev_left >= 0 && prev_right >= 0) {
                emit_quad_facing(r_surface.positions, r_surface.indices,
                        prev_left, prev_right, cur_right, cur_left, kUpNormal);
            }
            prev_left = cur_left;
            prev_right = cur_right;
        }
    }

    // -----------------------------------------------------------------------
    // 2. 天然湖泊（L*）：按实时面积折线插值半径与实时水位 head_m 生成多环圆盘水面
    // -----------------------------------------------------------------------
    constexpr int kLakeRings = 4;
    constexpr int kLakeSlices = 32;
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

        const double area_m2 = container_surface_area_m2(cdef, vol);
        const double radius_m = std::sqrt(std::max(1.0, area_m2) / kPi);
        const auto &lk = body.lakes[l];
        const float y_f = static_cast<float>(head_m);

        const int32_t center_v = add_surface_vert(
                r_surface,
                {static_cast<float>(lk.cx), y_f, static_cast<float>(lk.cz)},
                kUpNormal,
                kLakeTangent,
                {0.0f, 0.0f, 1.0f, static_cast<float>(depth_m)});

        std::vector<int32_t> ring_base(static_cast<size_t>(kLakeRings), 0);
        for (int ring = 1; ring <= kLakeRings; ++ring) {
            const double frac = static_cast<double>(ring) / static_cast<double>(kLakeRings);
            const double r_cur = radius_m * frac;
            const double d_cur = std::max(0.02, depth_m * (1.0 - 0.82 * frac * frac));
            ring_base[static_cast<size_t>(ring - 1)] = static_cast<int32_t>(r_surface.positions.size());
            for (int s = 0; s < kLakeSlices; ++s) {
                const double ang = (2.0 * kPi * static_cast<double>(s)) / static_cast<double>(kLakeSlices);
                const float px = static_cast<float>(lk.cx + r_cur * std::cos(ang));
                const float pz = static_cast<float>(lk.cz + r_cur * std::sin(ang));
                add_surface_vert(
                        r_surface,
                        {px, y_f, pz},
                        kUpNormal,
                        kLakeTangent,
                        {0.0f, 0.0f, 1.0f, static_cast<float>(d_cur)});
            }
        }

        // 内圈扇形
        const int32_t r0 = ring_base[0];
        for (int s = 0; s < kLakeSlices; ++s) {
            const int s_next = (s + 1) % kLakeSlices;
            emit_tri_facing(r_surface.positions, r_surface.indices,
                    center_v, r0 + s, r0 + s_next, kUpNormal);
        }
        // 外圈环带
        for (int ring = 1; ring < kLakeRings; ++ring) {
            const int32_t inner = ring_base[static_cast<size_t>(ring - 1)];
            const int32_t outer = ring_base[static_cast<size_t>(ring)];
            for (int s = 0; s < kLakeSlices; ++s) {
                const int s_next = (s + 1) % kLakeSlices;
                emit_quad_facing(r_surface.positions, r_surface.indices,
                        inner + s, outer + s, outer + s_next, inner + s_next, kUpNormal);
            }
        }
    }

    // -----------------------------------------------------------------------
    // 3. 动态开挖水渠（ExcavatedCanal）水面带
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

        const double dx = edit->x1_m - edit->x0_m;
        const double dz = edit->z1_m - edit->z0_m;
        const double len = std::hypot(dx, dz);
        if (len <= 1e-3) continue;

        const double tx = dx / len;
        const double tz = dz / len;
        const double lx = -tz;
        const double lz = tx;
        const double half_w = 0.5 * std::max(0.4, edit->width_m);

        double q_signed = 0.0;
        if (wb->primary_door_idx >= 0 &&
                static_cast<size_t>(wb->primary_door_idx) < g.doors.size() &&
                !g.doors[static_cast<size_t>(wb->primary_door_idx)].retired) {
            q_signed = world.door_flow_rate_m3s(state, wb->primary_door_idx);
        }
        const double speed = std::clamp(q_signed / std::max(0.05, edit->width_m * depth_m), -8.0, 8.0);
        const Vec4f tan{static_cast<float>(tx), 0.0f, static_cast<float>(tz), 1.0f};
        const Vec4f c0{
            static_cast<float>(tx * speed),
            static_cast<float>(tz * speed),
            0.0f,
            static_cast<float>(depth_m),
        };

        const int steps = std::clamp(static_cast<int>(std::ceil(len / 4.0)), 1, 128);
        int32_t prev_l = -1;
        int32_t prev_r = -1;
        for (int s = 0; s <= steps; ++s) {
            const double u = static_cast<double>(s) / static_cast<double>(steps);
            const double cx = edit->x0_m + dx * u;
            const double cz = edit->z0_m + dz * u;
            const int32_t cl = add_surface_vert(
                    r_surface,
                    {static_cast<float>(cx - lx * half_w), static_cast<float>(head_m), static_cast<float>(cz - lz * half_w)},
                    kUpNormal, tan, c0);
            const int32_t cr = add_surface_vert(
                    r_surface,
                    {static_cast<float>(cx + lx * half_w), static_cast<float>(head_m), static_cast<float>(cz + lz * half_w)},
                    kUpNormal, tan, c0);
            if (prev_l >= 0 && prev_r >= 0) {
                emit_quad_facing(r_surface.positions, r_surface.indices,
                        prev_l, prev_r, cr, cl, kUpNormal);
            }
            prev_l = cl;
            prev_r = cr;
        }
    }

    // -----------------------------------------------------------------------
    // 4. 悬崖外流瀑布水帘（feeds_waterfall && !retired 且实时流量 > 1e-4 或在途水 > 1e-6）
    // -----------------------------------------------------------------------
    constexpr int kFallSteps = 14;
    const double island_cx = body.x0_m + 0.5 * static_cast<double>(std::max(1, body.cols)) * body.spacing_m;
    const double island_cz = body.z0_m + 0.5 * static_cast<double>(std::max(1, body.rows)) * body.spacing_m;

    for (size_t e = 0; e < g.doors.size(); ++e) {
        const auto &dd = g.doors[e];
        if (!dd.feeds_waterfall || dd.retired) continue;

        const double q_now = std::max(0.0, world.door_flow_rate_m3s(state, static_cast<int32_t>(e)));
        const double inflight = (e < state.waterfall_inflight_m3.size()) ? state.waterfall_inflight_m3[e] : 0.0;
        if (!(q_now > 1e-4 || inflight > 1e-6)) continue;

        double lip_x = 0.0;
        double lip_z = 0.0;
        double dir_x = 1.0;
        double dir_z = 0.0;
        double base_w = 4.0;
        bool resolved_lip = false;

        if (e < topo.door_to_reach_id.size() && topo.door_to_reach_id[e] >= 0 &&
                static_cast<size_t>(topo.door_to_reach_id[e]) < body.reaches.size()) {
            const auto &rc = body.reaches[static_cast<size_t>(topo.door_to_reach_id[e])];
            if (!rc.stations.empty()) {
                const auto &st = rc.stations.back();
                lip_x = st.x;
                lip_z = st.z;
                base_w = std::max(1.2, st.w_bf_m);
                const double tn = std::hypot(st.tx, st.tz);
                if (tn > 1e-6) {
                    dir_x = st.tx / tn;
                    dir_z = st.tz / tn;
                } else if (rc.stations.size() >= 2) {
                    const auto &prev = rc.stations[rc.stations.size() - 2];
                    const double dn = std::hypot(st.x - prev.x, st.z - prev.z);
                    if (dn > 1e-6) {
                        dir_x = (st.x - prev.x) / dn;
                        dir_z = (st.z - prev.z) / dn;
                    }
                }
                resolved_lip = true;
            }
        }

        if (!resolved_lip && dd.a >= 0 && static_cast<size_t>(dd.a) < model.container_geom.size()) {
            const auto &cg = model.container_geom[static_cast<size_t>(dd.a)];
            base_w = std::max(1.2, cg.width_m);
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

        const double lip_y = std::max(state.doors[e].sill_m, world.head_m(state, dd.a));
        const double q_eff = std::max(q_now, inflight / std::max(1.0, dd.waterfall_delay_s));
        const double drop_m = std::max(10.0, body.cliff_m);
        const double t_total = std::sqrt(2.0 * drop_m / kGravity);
        const double v_horiz = std::clamp(1.25 + 0.65 * std::cbrt(q_eff), 1.25, 6.5);
        const double width_m = std::clamp(
                base_w * (0.38 + 0.62 * std::tanh(q_eff / std::max(0.5, base_w))),
                0.8, std::max(1.6, base_w * 1.30));
        const double half_thick = 0.5 * std::clamp(
                0.14 + 0.24 * std::cbrt(q_eff / std::max(0.5, width_m)),
                0.14, 1.60);

        const double lx = -dir_z;
        const double lz = dir_x;

        int32_t prev_fl = -1, prev_fr = -1, prev_bl = -1, prev_br = -1;
        for (int s = 0; s <= kFallSteps; ++s) {
            const double u = static_cast<double>(s) / static_cast<double>(kFallSteps);
            const double t = t_total * u;
            const double cx = lip_x + dir_x * (v_horiz * t);
            const double cz = lip_z + dir_z * (v_horiz * t);
            const double cy = lip_y - 0.5 * kGravity * t * t;

            const double vy = -kGravity * t;
            const double speed = std::hypot(v_horiz, vy);
            // 沿抛物线切向 (dir_x * v_horiz, vy, dir_z * v_horiz) 的外侧法线（朝崖外上方）
            const Vec3f n_front = normalize3(dir_x * (-vy), v_horiz, dir_z * (-vy));
            const Vec3f n_back = {-n_front[0], -n_front[1], -n_front[2]};

            const double w_cur = width_m * (1.0 + 0.16 * u);
            const double hw = 0.5 * w_cur;
            const Vec4f c0{
                static_cast<float>(speed),
                static_cast<float>(q_eff),
                static_cast<float>(w_cur),
                static_cast<float>(drop_m),
            };

            const Vec3f p_fl{
                static_cast<float>(cx - lx * hw + n_front[0] * half_thick),
                static_cast<float>(cy + n_front[1] * half_thick),
                static_cast<float>(cz - lz * hw + n_front[2] * half_thick),
            };
            const Vec3f p_fr{
                static_cast<float>(cx + lx * hw + n_front[0] * half_thick),
                static_cast<float>(cy + n_front[1] * half_thick),
                static_cast<float>(cz + lz * hw + n_front[2] * half_thick),
            };
            const Vec3f p_bl{
                static_cast<float>(cx - lx * hw - n_front[0] * half_thick),
                static_cast<float>(cy - n_front[1] * half_thick),
                static_cast<float>(cz - lz * hw - n_front[2] * half_thick),
            };
            const Vec3f p_br{
                static_cast<float>(cx + lx * hw - n_front[0] * half_thick),
                static_cast<float>(cy - n_front[1] * half_thick),
                static_cast<float>(cz + lz * hw - n_front[2] * half_thick),
            };

            const float vf = static_cast<float>(u);
            const int32_t fl = add_fall_vert(r_falls, p_fl, n_front, {0.0f, vf}, c0);
            const int32_t fr = add_fall_vert(r_falls, p_fr, n_front, {1.0f, vf}, c0);
            const int32_t bl = add_fall_vert(r_falls, p_bl, n_back, {0.0f, vf}, c0);
            const int32_t br = add_fall_vert(r_falls, p_br, n_back, {1.0f, vf}, c0);

            if (prev_fl >= 0) {
                emit_quad_facing(r_falls.positions, r_falls.indices, prev_fl, prev_fr, fr, fl, n_front);
                emit_quad_facing(r_falls.positions, r_falls.indices, prev_bl, prev_br, br, bl, n_back);
                const Vec3f n_left = normalize3(-lx, 0.0, -lz);
                const Vec3f n_right = normalize3(lx, 0.0, lz);
                emit_quad_facing(r_falls.positions, r_falls.indices, prev_bl, prev_fl, fl, bl, n_left);
                emit_quad_facing(r_falls.positions, r_falls.indices, prev_fr, prev_br, br, fr, n_right);
            }
            prev_fl = fl;
            prev_fr = fr;
            prev_bl = bl;
            prev_br = br;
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

            if (edit) {
                x0 = edit->x0_m;
                z0 = edit->z0_m;
                x1 = edit->x1_m;
                z1 = edit->z1_m;
                bed_y = edit->bed_y_m;
                crest_y = edit->bed_y_m + std::max(0.35, edit->crest_raise_m);
                thick_base = std::max(2.4, edit->width_m);
            }
            if (wb && wb->primary_door_idx >= 0 &&
                    static_cast<size_t>(wb->primary_door_idx) < state.doors.size()) {
                crest_y = std::max(bed_y + 0.15, state.doors[static_cast<size_t>(wb->primary_door_idx)].sill_m);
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
            const float yb = static_cast<float>(bed_y - 0.35);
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

} // namespace zhouzhu::world_compose
