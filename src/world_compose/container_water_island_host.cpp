#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "world_compose/container_water_island_host.h"

#include "liquid_water/container/live_observer_server.h"
#include "liquid_water/container/live_telemetry.h"
#include "liquid_water/container/state_codec.h"
#include "liquid_water/container/world_data_adapter.h"
#include "world_data/binary_codec.h"
#include "world_data/crypto_json.h"
#include "world_data/module_persistence.h"
#include "world_data/world_data_service.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <sstream>
#include <utility>

namespace zhouzhu::world_compose {
namespace {

namespace fs = std::filesystem;
namespace cw = zhouzhu::liquid_water::container;
namespace wd = zhouzhu::world_data;
namespace isl = skyisle::island;

constexpr double kPi = 3.14159265358979323846;
constexpr char kComposeMagic[4] = {'Z', 'Z', 'W', 'C'};
constexpr uint32_t kComposeFormatVersion = 1;
constexpr size_t kMaxTopoEntries = 500000u;

struct SegProjection {
    double closest_x = 0.0;
    double closest_z = 0.0;
    double dist_m = 0.0;
    double t_01 = 0.0;
};

SegProjection project_point_to_segment(
        double px, double pz,
        double x0, double z0,
        double x1, double z1) noexcept {
    const double dx = x1 - x0;
    const double dz = z1 - z0;
    const double len2 = dx * dx + dz * dz;
    double t = 0.0;
    if (len2 > 1e-12) {
        t = std::clamp(((px - x0) * dx + (pz - z0) * dz) / len2, 0.0, 1.0);
    }
    const double cx = x0 + dx * t;
    const double cz = z0 + dz * t;
    return {cx, cz, std::hypot(px - cx, pz - cz), t};
}

double container_area_at_volume(const cw::ContainerDef &cd, double vol_m3) {
    if (cd.knots.empty()) return 0.0;
    if (vol_m3 <= 0.0) return std::max(0.0, cd.knots.front().area_m2);
    const int32_t k = cw::find_knot_interval(cd, vol_m3);
    const cw::LinearProp p = cw::eval_linear_prop(cd, k);
    return std::max(0.0, p.a0 + p.da_dv * vol_m3);
}

using OverlayVec3f = std::array<float, 3>;
using OverlayVec4f = std::array<float, 4>;

OverlayVec3f overlay_cross3(const OverlayVec3f &a, const OverlayVec3f &b) noexcept {
    return {
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    };
}

OverlayVec3f overlay_sub3(const OverlayVec3f &a, const OverlayVec3f &b) noexcept {
    return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
}

float overlay_dot3(const OverlayVec3f &a, const OverlayVec3f &b) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

OverlayVec3f overlay_normalize3(double x, double y, double z) noexcept {
    const double n = std::sqrt(x * x + y * y + z * z);
    if (n <= 1e-9) return {0.0f, 1.0f, 0.0f};
    return {static_cast<float>(x / n), static_cast<float>(y / n), static_cast<float>(z / n)};
}

void overlay_emit_tri_facing(
        const std::vector<OverlayVec3f> &positions,
        std::vector<int32_t> &indices,
        int32_t i0, int32_t i1, int32_t i2,
        const OverlayVec3f &desired_normal) {
    const OverlayVec3f e1 = overlay_sub3(positions[static_cast<size_t>(i1)], positions[static_cast<size_t>(i0)]);
    const OverlayVec3f e2 = overlay_sub3(positions[static_cast<size_t>(i2)], positions[static_cast<size_t>(i0)]);
    const OverlayVec3f godot_face_n = overlay_cross3(e2, e1);
    if (overlay_dot3(godot_face_n, desired_normal) < 0.0f) {
        indices.push_back(i0);
        indices.push_back(i2);
        indices.push_back(i1);
    } else {
        indices.push_back(i0);
        indices.push_back(i1);
        indices.push_back(i2);
    }
}

void overlay_emit_quad_facing(
        const std::vector<OverlayVec3f> &positions,
        std::vector<int32_t> &indices,
        int32_t i0, int32_t i1, int32_t i2, int32_t i3,
        const OverlayVec3f &desired_normal) {
    overlay_emit_tri_facing(positions, indices, i0, i1, i2, desired_normal);
    overlay_emit_tri_facing(positions, indices, i0, i2, i3, desired_normal);
}

int32_t overlay_add_surface_vert(
        WaterSurfaceMeshData &m,
        const OverlayVec3f &pos,
        const OverlayVec3f &nrm,
        const OverlayVec4f &tan,
        const OverlayVec4f &c0) {
    const int32_t idx = static_cast<int32_t>(m.positions.size());
    m.positions.push_back(pos);
    m.normals.push_back(nrm);
    m.tangents.push_back(tan);
    m.custom0.push_back(c0);
    m.custom1.push_back({0.0f, 0.0f, 0.0f, 1.0f});
    return idx;
}

int32_t overlay_add_struct_vert(
        StructureOverlayMeshData &m,
        const OverlayVec3f &pos,
        const OverlayVec3f &nrm,
        const OverlayVec4f &col) {
    const int32_t idx = static_cast<int32_t>(m.positions.size());
    m.positions.push_back(pos);
    m.normals.push_back(nrm);
    m.colors.push_back(col);
    return idx;
}

void overlay_emit_struct_quad(
        StructureOverlayMeshData &m,
        const OverlayVec3f &p0, const OverlayVec3f &p1,
        const OverlayVec3f &p2, const OverlayVec3f &p3,
        const OverlayVec3f &outward_hint,
        const OverlayVec4f &c0, const OverlayVec4f &c1,
        const OverlayVec4f &c2, const OverlayVec4f &c3) {
    OverlayVec3f n = overlay_cross3(overlay_sub3(p2, p0), overlay_sub3(p1, p0));
    if (overlay_dot3(n, outward_hint) < 0.0f) {
        n = {-n[0], -n[1], -n[2]};
    }
    n = overlay_normalize3(n[0], n[1], n[2]);
    const int32_t i0 = overlay_add_struct_vert(m, p0, n, c0);
    const int32_t i1 = overlay_add_struct_vert(m, p1, n, c1);
    const int32_t i2 = overlay_add_struct_vert(m, p2, n, c2);
    const int32_t i3 = overlay_add_struct_vert(m, p3, n, c3);
    overlay_emit_quad_facing(m.positions, m.indices, i0, i1, i2, i3, n);
}

void build_canal_and_structure_overlays_only(
        const isl::IslandBody3D &body,
        const cw::IslandContainerModel &model,
        const cw::ContainerWorld &world,
        const cw::WorldState &state,
        const EntityRegistry &registry,
        const MeshTopoBinding &topo,
        const std::unordered_map<int32_t, size_t> &container_to_span_idx,
        WaterSurfaceMeshData &r_canal_surface,
        StructureOverlayMeshData &r_structures) {
    r_canal_surface.clear();
    r_structures.clear();
    const auto &g = world.graph();
    if (g.containers.empty() ||
            state.volumes_m3.size() != g.containers.size() ||
            state.doors.size() != g.doors.size()) {
        return;
    }

    constexpr int kCanalCrossCols = 5;
    const OverlayVec3f kUpNormal{0.0f, 1.0f, 0.0f};
    const OverlayVec4f kDamCrestColor{0.55f, 0.42f, 0.27f, 1.0f};
    const OverlayVec4f kDamBaseColor{0.42f, 0.31f, 0.19f, 1.0f};
    const OverlayVec4f kBarrelWoodTop{0.62f, 0.43f, 0.24f, 1.0f};
    const OverlayVec4f kBarrelWoodBot{0.48f, 0.32f, 0.17f, 1.0f};
    const OverlayVec4f kBarrelWaterColor{0.22f, 0.62f, 0.88f, 0.88f};

    for (const auto &tr : registry.transforms().dense()) {
        EntityKind kind = EntityKind::RiverSegment;
        if (!registry.try_get_kind(tr.entity_id, kind)) continue;

        if (kind == EntityKind::ExcavatedCanal) {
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

            const double tx = dx / len;
            const double tz = dz / len;

            int32_t src_cidx = -1;
            double q_signed = 0.0;
            if (wb->primary_door_idx >= 0 &&
                    static_cast<size_t>(wb->primary_door_idx) < g.doors.size() &&
                    !g.doors[static_cast<size_t>(wb->primary_door_idx)].retired) {
                const auto &pdoor = g.doors[static_cast<size_t>(wb->primary_door_idx)];
                q_signed = world.door_flow_rate_m3s(state, wb->primary_door_idx);
                src_cidx = (pdoor.a == wb->container_idx) ? pdoor.b : pdoor.a;
            }

            bool extend_at_start = true;
            if (src_cidx >= 0) {
                double d0 = std::numeric_limits<double>::infinity();
                double d1 = std::numeric_limits<double>::infinity();
                const auto spit = container_to_span_idx.find(src_cidx);
                if (spit != container_to_span_idx.end() && spit->second < topo.reach_spans.size()) {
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
                                    d0 = std::min(d0, project_point_to_segment(x0, z0, sa.x, sa.z, sb.x, sb.z).dist_m);
                                    d1 = std::min(d1, project_point_to_segment(x1, z1, sa.x, sa.z, sb.x, sb.z).dist_m);
                                }
                            }
                        }
                    }
                } else if (static_cast<size_t>(src_cidx) < model.container_geom.size()) {
                    const auto &cg = model.container_geom[static_cast<size_t>(src_cidx)];
                    if (cg.has_segment) {
                        d0 = project_point_to_segment(x0, z0, cg.x0_m, cg.z0_m, cg.x1_m, cg.z1_m).dist_m;
                        d1 = project_point_to_segment(x1, z1, cg.x0_m, cg.z0_m, cg.x1_m, cg.z1_m).dist_m;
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
            const OverlayVec4f tan{static_cast<float>(tx), 0.0f, static_cast<float>(tz), 1.0f};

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
                    const OverlayVec4f c0{
                        static_cast<float>(tx * speed * v_scale),
                        static_cast<float>(tz * speed * v_scale),
                        0.0f,
                        d_col,
                    };
                    cur_cols[static_cast<size_t>(c)] = overlay_add_surface_vert(
                            r_canal_surface,
                            {static_cast<float>(cx + lx * off), py, static_cast<float>(cz + lz * off)},
                            kUpNormal,
                            tan,
                            c0);
                }

                if (has_prev) {
                    for (int c = 0; c + 1 < kCanalCrossCols; ++c) {
                        overlay_emit_quad_facing(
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
        } else if (kind == EntityKind::EarthDam) {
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
            const double nx = -az;
            const double nz = ax;
            const double hb = 0.5 * thick_base;
            const double ht = 0.28 * thick_base;
            const float yb = static_cast<float>(bed_y - 0.55);
            const float yt = static_cast<float>(crest_y);

            const OverlayVec3f b00{static_cast<float>(x0 - nx * hb), yb, static_cast<float>(z0 - nz * hb)};
            const OverlayVec3f b01{static_cast<float>(x0 + nx * hb), yb, static_cast<float>(z0 + nz * hb)};
            const OverlayVec3f b11{static_cast<float>(x1 + nx * hb), yb, static_cast<float>(z1 + nz * hb)};
            const OverlayVec3f b10{static_cast<float>(x1 - nx * hb), yb, static_cast<float>(z1 - nz * hb)};

            const OverlayVec3f t00{static_cast<float>(x0 - nx * ht), yt, static_cast<float>(z0 - nz * ht)};
            const OverlayVec3f t01{static_cast<float>(x0 + nx * ht), yt, static_cast<float>(z0 + nz * ht)};
            const OverlayVec3f t11{static_cast<float>(x1 + nx * ht), yt, static_cast<float>(z1 + nz * ht)};
            const OverlayVec3f t10{static_cast<float>(x1 - nx * ht), yt, static_cast<float>(z1 - nz * ht)};

            overlay_emit_struct_quad(r_structures, t00, t01, t11, t10, kUpNormal,
                    kDamCrestColor, kDamCrestColor, kDamCrestColor, kDamCrestColor);
            overlay_emit_struct_quad(r_structures, b00, b10, t10, t00,
                    overlay_normalize3(-nx, 0.35, -nz),
                    kDamBaseColor, kDamBaseColor, kDamCrestColor, kDamCrestColor);
            overlay_emit_struct_quad(r_structures, b01, b11, t11, t01,
                    overlay_normalize3(nx, 0.35, nz),
                    kDamBaseColor, kDamBaseColor, kDamCrestColor, kDamCrestColor);
            overlay_emit_struct_quad(r_structures, b00, b01, t01, t00,
                    overlay_normalize3(-ax, 0.0, -az),
                    kDamBaseColor, kDamBaseColor, kDamCrestColor, kDamCrestColor);
            overlay_emit_struct_quad(r_structures, b10, b11, t11, t10,
                    overlay_normalize3(ax, 0.0, az),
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

                const OverlayVec3f ob0{static_cast<float>(tr.x_m + outer_r * c0), static_cast<float>(y0), static_cast<float>(tr.z_m + outer_r * s0)};
                const OverlayVec3f ob1{static_cast<float>(tr.x_m + outer_r * c1), static_cast<float>(y0), static_cast<float>(tr.z_m + outer_r * s1)};
                const OverlayVec3f ot1{static_cast<float>(tr.x_m + outer_r * c1), static_cast<float>(y1), static_cast<float>(tr.z_m + outer_r * s1)};
                const OverlayVec3f ot0{static_cast<float>(tr.x_m + outer_r * c0), static_cast<float>(y1), static_cast<float>(tr.z_m + outer_r * s0)};

                const OverlayVec3f ib0{static_cast<float>(tr.x_m + inner_r * c0), static_cast<float>(y0 + 0.04), static_cast<float>(tr.z_m + inner_r * s0)};
                const OverlayVec3f ib1{static_cast<float>(tr.x_m + inner_r * c1), static_cast<float>(y0 + 0.04), static_cast<float>(tr.z_m + inner_r * s1)};
                const OverlayVec3f it1{static_cast<float>(tr.x_m + inner_r * c1), static_cast<float>(y1), static_cast<float>(tr.z_m + inner_r * s1)};
                const OverlayVec3f it0{static_cast<float>(tr.x_m + inner_r * c0), static_cast<float>(y1), static_cast<float>(tr.z_m + inner_r * s0)};

                overlay_emit_struct_quad(r_structures, ob0, ob1, ot1, ot0,
                        overlay_normalize3(cm, 0.0, sm),
                        kBarrelWoodBot, kBarrelWoodBot, kBarrelWoodTop, kBarrelWoodTop);
                overlay_emit_struct_quad(r_structures, ib0, ib1, it1, it0,
                        overlay_normalize3(-cm, 0.0, -sm),
                        kBarrelWoodBot, kBarrelWoodBot, kBarrelWoodTop, kBarrelWoodTop);
                overlay_emit_struct_quad(r_structures, it0, it1, ot1, ot0,
                        kUpNormal,
                        kBarrelWoodTop, kBarrelWoodTop, kBarrelWoodTop, kBarrelWoodTop);

                const int32_t bc = overlay_add_struct_vert(r_structures,
                        {static_cast<float>(tr.x_m), static_cast<float>(y0 + 0.04), static_cast<float>(tr.z_m)},
                        kUpNormal, kBarrelWoodBot);
                const int32_t b0 = overlay_add_struct_vert(r_structures, ib0, kUpNormal, kBarrelWoodBot);
                const int32_t b1 = overlay_add_struct_vert(r_structures, ib1, kUpNormal, kBarrelWoodBot);
                overlay_emit_tri_facing(r_structures.positions, r_structures.indices, bc, b0, b1, kUpNormal);
            }

            if (wb && wb->container_idx >= 0 &&
                    static_cast<size_t>(wb->container_idx) < g.containers.size() &&
                    !g.containers[static_cast<size_t>(wb->container_idx)].retired) {
                const double vol = state.volumes_m3[static_cast<size_t>(wb->container_idx)];
                if (vol > 1e-6) {
                    const double head_m = world.head_m(state, wb->container_idx);
                    const float wy = static_cast<float>(std::clamp(head_m, y0 + 0.045, y1 - 0.005));
                    const double wr = inner_r * 0.99;
                    const int32_t wc_idx = overlay_add_struct_vert(r_structures,
                            {static_cast<float>(tr.x_m), wy, static_cast<float>(tr.z_m)},
                            kUpNormal, kBarrelWaterColor);
                    const int32_t ring0 = static_cast<int32_t>(r_structures.positions.size());
                    for (int s = 0; s < kBarrelSegs; ++s) {
                        const double ang = (2.0 * kPi * static_cast<double>(s)) / static_cast<double>(kBarrelSegs);
                        overlay_add_struct_vert(r_structures,
                                {static_cast<float>(tr.x_m + wr * std::cos(ang)), wy,
                                 static_cast<float>(tr.z_m + wr * std::sin(ang))},
                                kUpNormal, kBarrelWaterColor);
                    }
                    for (int s = 0; s < kBarrelSegs; ++s) {
                        const int s_next = (s + 1) % kBarrelSegs;
                        overlay_emit_tri_facing(r_structures.positions, r_structures.indices,
                                wc_idx, ring0 + s, ring0 + s_next, kUpNormal);
                    }
                }
            }
        }
    }
}

struct CachedRiverBedEval {
    bool on_land = true;
    double bed_floor_y = 0.0;
    double valley_rim_y = 1.0e9;
};

CachedRiverBedEval eval_cached_river_bed_at(
        const ReachSegMeshSpan &sp,
        double station_pos_f,
        double interp_thalweg,
        double interp_dmax) noexcept {
    CachedRiverBedEval res;
    res.bed_floor_y = interp_thalweg;
    res.valley_rim_y = interp_thalweg + std::max(2.0, interp_dmax * 4.0);
    if (sp.cross_sections.empty()) {
        return res;
    }

    auto section_metrics = [&](const ReachCrossSectionCache &cs, double &r_bed, double &r_rim, bool &r_land) noexcept {
        r_land = cs.center_land && (cs.center_coast_dist_m > 0.28f);
        double inner_min_gy = std::numeric_limits<double>::infinity();
        for (int col = 3; col <= 5; ++col) {
            if ((cs.land_mask & static_cast<uint16_t>(1u << col)) != 0 &&
                    cs.coast_dist_m[static_cast<size_t>(col)] > 0.0f) {
                inner_min_gy = std::min(inner_min_gy, static_cast<double>(cs.ground_y[static_cast<size_t>(col)]));
            }
        }
        r_bed = static_cast<double>(cs.center_bed_y);
        if (std::isfinite(inner_min_gy) && inner_min_gy > r_bed &&
                inner_min_gy <= interp_thalweg + std::max(0.60, interp_dmax * 1.25)) {
            r_bed = inner_min_gy;
        }
        double left_rim = r_bed;
        double right_rim = r_bed;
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
        r_rim = std::min(left_rim, right_rim);
    };

    const auto &arr = sp.cross_sections;
    auto it = std::lower_bound(arr.begin(), arr.end(), station_pos_f,
            [](const ReachCrossSectionCache &cs, double pos) {
                return static_cast<double>(cs.station_idx) < pos;
            });
    if (it == arr.begin()) {
        section_metrics(*it, res.bed_floor_y, res.valley_rim_y, res.on_land);
        return res;
    }
    if (it == arr.end()) {
        section_metrics(arr.back(), res.bed_floor_y, res.valley_rim_y, res.on_land);
        return res;
    }

    const auto &ca = *(it - 1);
    const auto &cb = *it;
    double ba = 0.0, ra = 0.0;
    double bb = 0.0, rb = 0.0;
    bool la = false, lb = false;
    section_metrics(ca, ba, ra, la);
    section_metrics(cb, bb, rb, lb);

    const double span = std::max(1.0, static_cast<double>(cb.station_idx - ca.station_idx));
    const double alpha = std::clamp((station_pos_f - static_cast<double>(ca.station_idx)) / span, 0.0, 1.0);
    if (!la && !lb) {
        res.on_land = false;
    } else if (la && lb) {
        res.on_land = true;
    } else {
        res.on_land = la ? (alpha < 0.5) : (alpha >= 0.5);
    }
    res.bed_floor_y = (1.0 - alpha) * ba + alpha * bb;
    res.valley_rim_y = (1.0 - alpha) * ra + alpha * rb;
    return res;
}

double eval_river_surface_y(
        double bed_floor_y,
        double valley_rim_y,
        double h_local,
        double head_m,
        double d_max_m,
        double slope,
        bool has_dam_or_closed_gate,
        bool is_lake_backwater_seg) noexcept {
    double y_surf = bed_floor_y + std::min(h_local, std::max(0.25, d_max_m));
    const bool allow_backwater = has_dam_or_closed_gate ||
            (h_local > d_max_m * 1.05 && slope < 0.025) ||
            (is_lake_backwater_seg && slope < 0.018);
    if (allow_backwater && head_m > y_surf) {
        const double max_backwater_y = bed_floor_y + std::max(d_max_m * 2.5, h_local);
        const double bank_cap_y = std::max(y_surf, valley_rim_y - 0.02);
        y_surf = std::max(y_surf, std::min({head_m, max_backwater_y, bank_cap_y}));
    }
    return y_surf;
}

void write_container_def(wd::BinaryWriter &w, const cw::ContainerDef &c) {
    w.str(c.name, 4096u);
    w.u32(static_cast<uint32_t>(c.knots.size()));
    for (const auto &kn : c.knots) {
        w.f64(kn.volume_m3);
        w.f64(kn.head_m);
        w.f64(kn.area_m2);
        w.f64(kn.seep_area_m2);
    }
    w.f64(c.rain_area_m2);
    w.f64(c.evap_factor);
    w.f64(c.seep_rate_ms);
    w.i32(c.seep_target);
    w.i32(c.rain_zone);
    w.b8(c.retired);
    w.u32(static_cast<uint32_t>(c.threshold_events.size()));
    for (const auto &ev : c.threshold_events) {
        w.str(ev.label, 4096u);
        w.i32(ev.knot_index);
        w.f64(ev.threshold_volume_m3);
        w.b8(ev.trigger_on_rising);
        w.b8(ev.trigger_on_falling);
    }
}

bool read_container_def(wd::BinaryReader &rd, cw::ContainerDef &r_out, std::string &r_error) {
    cw::ContainerDef c;
    uint32_t nk = 0;
    if (!rd.str(c.name, 4096u) || !rd.u32(nk) || nk < 2u || nk > 10000u) {
        r_error = "world_compose ContainerDef 折点数量非法";
        return false;
    }
    c.knots.resize(nk);
    for (uint32_t k = 0; k < nk; ++k) {
        auto &kn = c.knots[k];
        if (!rd.f64_finite(kn.volume_m3, r_error) ||
                !rd.f64_finite(kn.head_m, r_error) ||
                !rd.f64_finite(kn.area_m2, r_error) ||
                !rd.f64_finite(kn.seep_area_m2, r_error)) {
            return false;
        }
    }
    uint32_t nt = 0;
    if (!rd.f64_finite(c.rain_area_m2, r_error) ||
            !rd.f64_finite(c.evap_factor, r_error) ||
            !rd.f64_finite(c.seep_rate_ms, r_error) ||
            !rd.i32(c.seep_target) ||
            !rd.i32(c.rain_zone) ||
            !rd.b8(c.retired) ||
            !rd.u32(nt) || nt > 10000u) {
        if (r_error.empty()) r_error = "world_compose ContainerDef 字段截断";
        return false;
    }
    c.threshold_events.resize(nt);
    for (uint32_t t = 0; t < nt; ++t) {
        auto &ev = c.threshold_events[t];
        if (!rd.str(ev.label, 4096u) ||
                !rd.i32(ev.knot_index) ||
                !rd.f64_finite(ev.threshold_volume_m3, r_error) ||
                !rd.b8(ev.trigger_on_rising) ||
                !rd.b8(ev.trigger_on_falling)) {
            if (r_error.empty()) r_error = "world_compose ThresholdEventDef 损坏";
            return false;
        }
    }
    r_out = std::move(c);
    return true;
}

void write_container_geom(wd::BinaryWriter &w, const cw::ContainerGeomMeta &g) {
    w.f64(g.x_m);
    w.f64(g.z_m);
    w.b8(g.has_segment);
    w.f64(g.x0_m);
    w.f64(g.z0_m);
    w.f64(g.x1_m);
    w.f64(g.z1_m);
    w.f64(g.width_m);
}

bool read_container_geom(wd::BinaryReader &rd, cw::ContainerGeomMeta &r_out, std::string &r_error) {
    cw::ContainerGeomMeta g;
    // x_m / z_m 允许 quiet_NaN，因此使用原生 IEEE 754 读取并仅拒绝 Inf
    if (!rd.f64(g.x_m) || !rd.f64(g.z_m) || !rd.b8(g.has_segment) ||
            !rd.f64_finite(g.x0_m, r_error) ||
            !rd.f64_finite(g.z0_m, r_error) ||
            !rd.f64_finite(g.x1_m, r_error) ||
            !rd.f64_finite(g.z1_m, r_error) ||
            !rd.f64_finite(g.width_m, r_error)) {
        if (r_error.empty()) r_error = "world_compose ContainerGeomMeta 字段截断";
        return false;
    }
    if (std::isinf(g.x_m) || std::isinf(g.z_m)) {
        r_error = "world_compose ContainerGeomMeta 坐标不能为无穷大";
        return false;
    }
    r_out = g;
    return true;
}

void write_door_def(wd::BinaryWriter &w, const cw::DoorDef &d) {
    w.str(d.name, 4096u);
    w.i32(d.a);
    w.i32(d.b);
    w.f64(d.sill_m);
    w.f64(d.conductance);
    w.b8(d.two_way);
    w.b8(d.feeds_waterfall);
    w.f64(d.waterfall_delay_s);
    w.b8(d.erodible_boundary);
    w.f64(d.base_sill_m);
    w.f64(d.max_conductance);
    w.f64(d.pressure_limit_head_m);
    w.f64(d.erode_rate);
    w.f64(d.collapse_wear_frac);
    w.b8(d.retired);
}

bool read_door_def(wd::BinaryReader &rd, cw::DoorDef &r_out, std::string &r_error) {
    cw::DoorDef d;
    if (!rd.str(d.name, 4096u) ||
            !rd.i32(d.a) ||
            !rd.i32(d.b) ||
            !rd.f64_finite(d.sill_m, r_error) ||
            !rd.f64_finite(d.conductance, r_error) ||
            !rd.b8(d.two_way) ||
            !rd.b8(d.feeds_waterfall) ||
            !rd.f64_finite(d.waterfall_delay_s, r_error) ||
            !rd.b8(d.erodible_boundary) ||
            !rd.f64_finite(d.base_sill_m, r_error) ||
            !rd.f64_finite(d.max_conductance, r_error) ||
            !rd.f64(d.pressure_limit_head_m) ||
            !rd.f64_finite(d.erode_rate, r_error) ||
            !rd.f64_finite(d.collapse_wear_frac, r_error) ||
            !rd.b8(d.retired)) {
        if (r_error.empty()) r_error = "world_compose DoorDef 字段截断";
        return false;
    }
    if (std::isnan(d.pressure_limit_head_m)) {
        r_error = "world_compose DoorDef pressure_limit_head_m 不能为 NaN";
        return false;
    }
    r_out = std::move(d);
    return true;
}

wd::WorldManifest build_world_manifest(const cw::IslandPackageSpec &spec) {
    wd::NaturalBaselineSpec nspec;
    nspec.seed = spec.seed;
    nspec.generator_version = "absorbed-modular";
    nspec.layout_revision = 5;
    nspec.config_sha1 = spec.config_sha1;
    nspec.island_sha1 = spec.island_sha1;
    nspec.planet_digest = wd::sha256_hex(
            std::to_string(spec.seed) + ":" + std::to_string(spec.node) + ":" + std::to_string(spec.island));

    wd::WorldManifest m;
    m.genesis = wd::GenesisId::from_spec(nspec);
    m.world.id = wd::generate_world_instance_id("island_compose");
    m.world.display_name = "纯容器水系与世界组合层存档 (" +
            std::to_string(spec.node) + "-" + std::to_string(spec.island) + ")";
    return m;
}

// 仅在保存阶段使用的零拷贝液态水参与者（载荷与元数据与 ContainerWaterSaveAdapter 100% 同构，避免移动宿主活跃求解器）
class BorrowingContainerWaterSaveModule final : public wd::IModuleSaveParticipant {
public:
    BorrowingContainerWaterSaveModule(
            wd::SaveScope scope,
            const cw::ContainerWorld &world,
            const cw::WorldState &state)
        : scope_(std::move(scope)), world_(world), state_(state) {}

    std::string module_id() const override { return "liquid_water"; }
    std::string codec_id() const override { return "zzcw"; }
    uint32_t current_schema_version() const override { return cw::kStateFormatVersion; }

    bool collect_save_records(
            const wd::SaveContext &,
            std::vector<wd::ModuleRecordWrite> &r_writes,
            std::vector<wd::SaveScope> &,
            std::string &r_error) const override {
        wd::ModuleRecordWrite w;
        w.meta.module_id = module_id();
        w.meta.scope = scope_;
        w.meta.codec_id = codec_id();
        w.meta.schema_version = current_schema_version();
        w.meta.dependency_digest = cw::format_graph_dependency_digest(world_.base_graph_schema_hash());
        w.meta.settled_at_us = static_cast<wd::WorldTimeUs>(std::llround(state_.t_s * 1.0e6));
        w.meta.disposition = wd::ModuleRecordDisposition::AuthoritativeSnapshot;
        w.raw_bytes = world_.save_state(state_);
        if (w.raw_bytes.empty()) {
            r_error = "液态水快照序列化结果为空";
            return false;
        }
        r_writes.push_back(std::move(w));
        return true;
    }

    bool prepare_load(const wd::LoadContext &, const std::vector<wd::ModuleRecordView> &, std::string &r_error) override {
        r_error = "只写保存适配器不支持加载";
        return false;
    }
    void commit_loaded() noexcept override {}
    void abort_load() noexcept override {}

private:
    wd::SaveScope scope_;
    const cw::ContainerWorld &world_;
    const cw::WorldState &state_;
};

} // namespace

struct ContainerWaterIslandHost::LiveServerImpl {
    cw::LiveObserverServer server;
};

ContainerWaterIslandHost::ContainerWaterIslandHost()
    : live_server_(std::make_unique<LiveServerImpl>()) {}

ContainerWaterIslandHost::~ContainerWaterIslandHost() {
    stop_live_observer();
}

void ContainerWaterIslandHost::stop_live_observer() noexcept {
    // 必须在未持有 state_mutex_ 时调用 stop()，防止工作线程等待 state_mutex_ 时发生锁反转死锁
    if (live_server_) {
        live_server_->server.stop();
    }
}

uint16_t ContainerWaterIslandHost::live_observer_port() const noexcept {
    if (!live_server_ || !live_server_->server.is_running()) return 0;
    return live_server_->server.port();
}

bool ContainerWaterIslandHost::is_live_observer_running() const noexcept {
    return live_server_ && live_server_->server.is_running();
}

bool ContainerWaterIslandHost::is_loaded() const noexcept {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return loaded_;
}

bool ContainerWaterIslandHost::start_live_observer(uint16_t live_port, std::string &r_error) {
    stop_live_observer();
    if (live_port == 0) return true;

    const std::string live_scope_id = [&]() {
        std::lock_guard<std::mutex> lock(state_mutex_);
        return "island:" + std::to_string(spec_.node) + ":" + std::to_string(spec_.island);
    }();

    cw::LiveObserverCallbacks cbs;
    cbs.status_json = [this, live_scope_id]() -> std::string {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!loaded_ || !world_) {
            return "{\"service\":\"zhouzhu.liquid_water.live.v1\",\"readonly\":true,\"loaded\":false}";
        }
        std::ostringstream out;
        out << "{\"service\":\"zhouzhu.liquid_water.live.v1\",\"readonly\":true,\"loaded\":true";
        out << ",\"sim_time_s\":";
        cw::detail_telemetry::write_json_num(out, state_.t_s);
        out << ",\"active_scopes\":[{\"scope_id\":";
        cw::detail_telemetry::write_json_str(out, live_scope_id);
        out << ",\"preset_id\":\"island-" << spec_.node << "-" << spec_.island << "\"";
        out << ",\"title\":";
        cw::detail_telemetry::write_json_str(out, "实岛容器水系 " + std::to_string(spec_.node) + "-" + std::to_string(spec_.island));
        out << ",\"dormant_clean\":false,\"t_s\":";
        cw::detail_telemetry::write_json_num(out, state_.t_s);
        out << ",\"entity_count\":" << registry_.entity_count();
        out << ",\"fold_summary\":" << cw::serialize_fold_summary_json(*world_, state_) << "}]";
        out << ",\"dormant_scopes\":[]}";
        return out.str();
    };

    cbs.scene_json = [this, live_scope_id, live_port](const std::string &req_scope) -> cw::LiveHttpResponse {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!loaded_ || !world_) {
            return {404, "{\"error\":\"实岛水系尚未加载\"}"};
        }
        if (!req_scope.empty() && req_scope != live_scope_id && req_scope != scope_key_) {
            return {404, "{\"error\":\"未找到指定实时作用域\"}"};
        }
        cw::LiveTelemetrySource src;
        src.scope_id = live_scope_id;
        src.preset_id = "island-" + std::to_string(spec_.node) + "-" + std::to_string(spec_.island);
        src.title = "实岛容器水系 · " + std::to_string(spec_.node) + "-" + std::to_string(spec_.island);
        src.subtitle = std::to_string(world_->graph().containers.size()) + " 容器 / " +
                std::to_string(world_->graph().doors.size()) + " 接触边界 / " +
                std::to_string(registry_.entity_count()) + " 组合实体";
        src.origin_label = "游戏宿主实时观察 127.0.0.1:" + std::to_string(live_port) + "（严格只读）";
        src.observation_mode = "live";
        src.calendar_year_days = model_.calendar_year_days;
        src.opening_day = model_.opening_day;
        src.opening_seconds = model_.opening_seconds;
        src.world = world_.get();
        src.state = &state_;
        src.initial_volume_m3 = initial_volume_m3_;
        src.initial_energy_mj = initial_energy_mj_;
        src.container_geom = &model_.container_geom;
        src.door_geom = &model_.door_geom;
        src.init_volumes_m3 = &model_.init_volumes_m3;
        src.data_note = model_.data_note;
        src.portable_container_idx = latest_barrel_container_idx_;
        src.settled_at_us = static_cast<int64_t>(std::llround(state_.t_s * 1.0e6));
        return {200, cw::serialize_live_scene_json(src)};
    };

    cbs.snapshot_json = [this, live_scope_id](const std::string &req_scope) -> cw::LiveHttpResponse {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!loaded_ || !world_) {
            return {404, "{\"error\":\"实岛水系尚未加载\"}"};
        }
        if (!req_scope.empty() && req_scope != live_scope_id && req_scope != scope_key_) {
            return {404, "{\"error\":\"未找到指定实时作用域\"}"};
        }
        const std::string zzcw = world_->save_state(state_);
        std::ostringstream out;
        out << "{\"ok\":true,\"scope_id\":";
        cw::detail_telemetry::write_json_str(out, live_scope_id);
        out << ",\"preset_id\":";
        cw::detail_telemetry::write_json_str(out, "island-" + std::to_string(spec_.node) + "-" + std::to_string(spec_.island));
        out << ",\"t_s\":";
        cw::detail_telemetry::write_json_num(out, state_.t_s);
        out << ",\"base_schema_hash\":";
        cw::detail_telemetry::write_json_str(out, std::to_string(world_->base_graph_schema_hash()));
        out << ",\"zzcw_b64\":";
        cw::detail_telemetry::write_json_str(out, cw::encode_base64(zzcw));
        out << '}';
        return {200, out.str()};
    };

    return live_server_->server.start(live_port, std::move(cbs), r_error);
}

bool ContainerWaterIslandHost::load_island(
        const cw::IslandPackageSpec &spec,
        const cw::IslandAdapterOptions &opts,
        uint16_t live_port,
        std::string &r_error) {
    cw::IslandPackageSpec fixed_spec = spec;
    const cw::IslandPackageSpec defaults{};
    if (fixed_spec.config_sha1.empty()) fixed_spec.config_sha1 = defaults.config_sha1;
    if (fixed_spec.island_sha1.empty()) fixed_spec.island_sha1 = defaults.island_sha1;

    island_data::IslandPackage cand_pkg;
    if (!cw::load_island_package_from_dir(fixed_spec, cand_pkg, r_error)) {
        return false;
    }

    cw::IslandContainerModel cand_model;
    if (!cw::build_island_container_model(cand_pkg, opts, cand_model, r_error)) {
        return false;
    }

    auto cand_world = cw::ContainerWorld::try_create(cand_model.graph, cand_model.weather, {}, r_error);
    if (!cand_world) {
        return false;
    }

    cw::WorldState cand_state;
    if (!cand_world->make_initial_state(cand_model.init_volumes_m3, cand_state, r_error)) {
        return false;
    }

    MeshTopoBinding cand_topo = build_mesh_topo_binding(*cand_pkg.body, cand_model, opts);
    const std::string cand_scope = wd::SaveScope::island(
            static_cast<int32_t>(fixed_spec.node), fixed_spec.island).canonical_key();

    EntityRegistry cand_registry;
    const auto &body = *cand_pkg.body;

    // 1. 登记全部天然湖泊实体
    for (size_t l = 0; l < body.lakes.size() && l < cand_topo.lake_containers.size(); ++l) {
        const int32_t cidx = cand_topo.lake_containers[l];
        if (cidx < 0) continue;
        const auto &lk = body.lakes[l];
        const double area_r = std::sqrt(std::max(1.0, lk.max_area_m2) / kPi);
        const double corner_r = std::max({
            std::hypot(lk.west - lk.cx, lk.north - lk.cz),
            std::hypot(lk.east - lk.cx, lk.north - lk.cz),
            std::hypot(lk.west - lk.cx, lk.south - lk.cz),
            std::hypot(lk.east - lk.cx, lk.south - lk.cz),
        }) + 18.0;
        const double radius = std::max({8.0, area_r, corner_r});

        int32_t primary_door = -1;
        for (size_t e = 0; e < cand_model.graph.doors.size(); ++e) {
            const auto &dd = cand_model.graph.doors[e];
            if (!dd.retired && dd.a == cidx) {
                primary_door = static_cast<int32_t>(e);
                break;
            }
        }

        const EntityId eid = cand_registry.create_entity(
                kRecipeLakeBasin, cand_scope, lk.cx, lk.spill_m, lk.cz, radius);
        cand_registry.set_water_binding({eid, cidx, primary_door});
    }

    // 2. 登记全部天然河段子容器实体（包围圆严格覆盖该段全部断面站 + 漫滩半宽，确保 SpatialGrid2D O(1) 不漏检弯道）
    for (const auto &sp : cand_topo.reach_spans) {
        if (sp.container_idx < 0 || sp.record_id < 0 ||
                static_cast<size_t>(sp.record_id) >= body.reaches.size()) {
            continue;
        }
        const auto &rc = body.reaches[static_cast<size_t>(sp.record_id)];
        if (rc.stations.empty()) continue;
        const int32_t i0 = std::clamp<int32_t>(sp.st_lo, 0, static_cast<int32_t>(rc.stations.size()) - 1);
        const int32_t i1 = std::clamp<int32_t>(sp.st_hi, i0, static_cast<int32_t>(rc.stations.size()) - 1);

        double min_x = rc.stations[static_cast<size_t>(i0)].x;
        double max_x = min_x;
        double min_z = rc.stations[static_cast<size_t>(i0)].z;
        double max_z = min_z;
        for (int32_t j = i0; j <= i1; ++j) {
            const auto &st = rc.stations[static_cast<size_t>(j)];
            min_x = std::min(min_x, st.x);
            max_x = std::max(max_x, st.x);
            min_z = std::min(min_z, st.z);
            max_z = std::max(max_z, st.z);
        }
        const double cx = 0.5 * (min_x + max_x);
        const double cz = 0.5 * (min_z + max_z);
        double max_r = 4.0;
        for (int32_t j = i0; j <= i1; ++j) {
            const auto &st = rc.stations[static_cast<size_t>(j)];
            const double d = std::hypot(st.x - cx, st.z - cz) + 0.5 * std::max(st.w_bf_m, st.w_fp_m) + 4.0;
            max_r = std::max(max_r, d);
        }
        const double bed_y = cand_model.graph.containers[static_cast<size_t>(sp.container_idx)].knots.front().head_m;

        const EntityId eid = cand_registry.create_entity(
                kRecipeRiverSegment, cand_scope, cx, bed_y, cz, max_r);
        cand_registry.set_water_binding({eid, sp.container_idx, sp.downstream_door_idx});
    }

    // 若需要重新绑定观察端口，先在锁外停掉旧服务
    stop_live_observer();

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        spec_ = std::move(fixed_spec);
        opts_ = opts;
        pkg_ = std::move(cand_pkg);
        model_ = std::move(cand_model);
        world_ = std::move(cand_world);
        state_ = std::move(cand_state);
        registry_ = std::move(cand_registry);
        topo_binding_ = std::move(cand_topo);
        topo_log_.clear();
        scope_key_ = cand_scope;
        initial_volume_m3_ = cw::compute_total_stored_volume(state_);
        initial_energy_mj_ = world_->total_potential_energy_j(state_) * 1e-6;
        latest_barrel_container_idx_ = -1;
        canal_seq_ = 0;
        dam_seq_ = 0;
        barrel_seq_ = 0;
        loaded_ = true;
        ++surface_topo_ver_;
        ++canal_topo_ver_;
        ++struct_topo_ver_;
        reset_mesh_sync_cache_locked();

        rebuild_fast_lookup_locked();
        select_sample_station_locked();
    }

    if (live_port > 0) {
        if (!start_live_observer(live_port, r_error)) {
            return false;
        }
    }
    return true;
}

void ContainerWaterIslandHost::rebuild_fast_lookup_locked() {
    container_to_reach_span_.clear();
    for (size_t i = 0; i < topo_binding_.reach_spans.size(); ++i) {
        const int32_t cid = topo_binding_.reach_spans[i].container_idx;
        if (cid >= 0) {
            container_to_reach_span_[cid] = i;
        }
    }
    container_to_lake_id_.clear();
    for (size_t l = 0; l < topo_binding_.lake_containers.size(); ++l) {
        const int32_t cid = topo_binding_.lake_containers[l];
        if (cid >= 0) {
            container_to_lake_id_[cid] = static_cast<int32_t>(l);
        }
    }

    latest_barrel_container_idx_ = -1;
    uint32_t c_cnt = 0, d_cnt = 0, b_cnt = 0;
    for (const auto &tr : registry_.transforms().dense()) {
        EntityKind k = EntityKind::RiverSegment;
        if (!registry_.try_get_kind(tr.entity_id, k)) continue;
        if (k == EntityKind::ExcavatedCanal) ++c_cnt;
        else if (k == EntityKind::EarthDam) ++d_cnt;
        else if (k == EntityKind::WaterBarrel) {
            ++b_cnt;
            if (const auto *wb = registry_.find_water_binding(tr.entity_id)) {
                latest_barrel_container_idx_ = wb->container_idx;
            }
        }
    }
    canal_seq_ = std::max(canal_seq_, c_cnt);
    dam_seq_ = std::max(dam_seq_, d_cnt);
    barrel_seq_ = std::max(barrel_seq_, b_cnt);
}

void ContainerWaterIslandHost::select_sample_station_locked() {
    sample_station_x_ = 0.0;
    sample_station_z_ = 0.0;
    sample_station_bed_y_ = 0.0;
    if (!pkg_.body || !world_) return;

    const auto &body = *pkg_.body;
    double best_score = -1.0;
    for (const auto &sp : topo_binding_.reach_spans) {
        if (sp.container_idx < 0 || static_cast<size_t>(sp.container_idx) >= state_.volumes_m3.size()) continue;
        const double vol = state_.volumes_m3[static_cast<size_t>(sp.container_idx)];
        const double head = world_->head_m(state_, sp.container_idx);
        const double bed = world_->graph().containers[static_cast<size_t>(sp.container_idx)].knots.front().head_m;
        if (vol <= 1.0 || head <= bed + 0.15) continue;

        const auto &rc = body.reaches[static_cast<size_t>(sp.record_id)];
        if (rc.stations.empty()) continue;
        const int32_t mid = std::clamp<int32_t>((sp.st_lo + sp.st_hi) / 2, 0, static_cast<int32_t>(rc.stations.size()) - 1);
        const auto &st = rc.stations[static_cast<size_t>(mid)];
        const CachedRiverBedEval bed_ev = eval_cached_river_bed_at(
                sp, static_cast<double>(mid), st.z_thalweg, st.d_max_m);
        if (!bed_ev.on_land) continue;
        double score = std::max(0.1, st.q_mean_m3s) * (rc.is_main_stem ? 10.0 : 1.0);
        if (st.z_thalweg > 5.0) score *= 1.5; // 优先避开贴海悬崖口末站，便于挖渠/筑坝交互测试
        if (score > best_score) {
            best_score = score;
            sample_station_x_ = st.x;
            sample_station_z_ = st.z;
            sample_station_bed_y_ = bed_ev.bed_floor_y;
        }
    }
}

bool ContainerWaterIslandHost::advance(double dt_s, std::string &r_error) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!loaded_ || !world_) {
        r_error = "实岛容器水系尚未加载，无法推进时钟";
        return false;
    }
    if (!std::isfinite(dt_s) || dt_s < 0.0) {
        r_error = "推进步长 dt_s 非法（要求有限非负值）";
        return false;
    }
    if (dt_s <= 1e-12) {
        return true;
    }

    cw::AdvanceOptions adv_opts;
    adv_opts.folded = true;

    const double target_s = state_.t_s + dt_s;
    const double horizon_s = (!model_.weather.empty()) ? model_.weather.back().t1_s : 0.0;

    if (horizon_s <= 0.0) {
        return world_->advance_to(state_, target_s, cw::WeatherSpan{}, adv_opts, r_error);
    }

    // 1. 先在原始天气表覆盖区间 [0, horizon_s] 内精确推进
    if (state_.t_s < horizon_s - 1e-9) {
        const double step_to = std::min(target_s, horizon_s);
        if (!world_->advance_to(state_, step_to, adv_opts, r_error)) {
            return false;
        }
    }

    // 2. 若超出预构建 10 历年 horizon_s，按周期无缝环绕平移天气切片推进，保持任意长时季节循环
    while (state_.t_s < target_s - 1e-7) {
        const double cycle_idx = std::floor(state_.t_s / horizon_s);
        const double cycle_base = cycle_idx * horizon_s;
        const double cycle_end = cycle_base + horizon_s;
        const double seg_target = std::min(target_s, cycle_end);
        const double local_t0 = std::max(0.0, state_.t_s - cycle_base);
        const double local_t1 = std::min(horizon_s, seg_target - cycle_base);

        auto it_lo = std::upper_bound(model_.weather.begin(), model_.weather.end(), local_t0,
                [](double probe, const cw::WeatherSegment &seg) { return probe < seg.t1_s - 1e-9; });
        std::vector<cw::WeatherSegment> wrapped;
        for (auto it = it_lo; it != model_.weather.end() && it->t0_s < local_t1 - 1e-9; ++it) {
            cw::WeatherSegment ws = *it;
            ws.t0_s += cycle_base;
            ws.t1_s += cycle_base;
            if (ws.t1_s > ws.t0_s + 1e-9) {
                wrapped.push_back(std::move(ws));
            }
        }
        const cw::WeatherSpan span{wrapped.empty() ? nullptr : wrapped.data(), wrapped.size()};
        if (!world_->advance_to(state_, seg_target, span, adv_opts, r_error)) {
            return false;
        }
    }
    return true;
}

bool ContainerWaterIslandHost::find_nearest_channel_internal_locked(
        double x_m, double z_m,
        double radius_m,
        bool require_wet,
        bool include_lakes,
        ChannelLookupHit &r_hit) const {
    r_hit = ChannelLookupHit{};
    if (!loaded_ || !world_ || !pkg_.body ||
            !std::isfinite(x_m) || !std::isfinite(z_m) ||
            !std::isfinite(radius_m) || radius_m < 0.0) {
        return false;
    }

    std::vector<EntityId> candidates;
    registry_.query_radius(x_m, z_m, radius_m, candidates);
    if (candidates.empty()) return false;

    const auto &g = world_->graph();
    const auto &body = *pkg_.body;

    auto is_door_dam_or_closed = [&](int32_t door_idx) noexcept -> bool {
        if (door_idx < 0 || static_cast<size_t>(door_idx) >= g.doors.size() ||
                static_cast<size_t>(door_idx) >= state_.doors.size()) {
            return false;
        }
        return g.doors[static_cast<size_t>(door_idx)].erodible_boundary ||
                (state_.doors[static_cast<size_t>(door_idx)].conductance <= 1e-3);
    };

    for (const EntityId eid : candidates) {
        EntityKind kind = EntityKind::RiverSegment;
        if (!registry_.try_get_kind(eid, kind)) continue;
        if (kind == EntityKind::EarthDam || kind == EntityKind::WaterBarrel) continue;
        if (kind == EntityKind::LakeBasin && !include_lakes) continue;

        const WaterBindingEntry *wb = registry_.find_water_binding(eid);
        if (!wb || wb->container_idx < 0 || static_cast<size_t>(wb->container_idx) >= g.containers.size()) continue;
        const int32_t cidx = wb->container_idx;
        const auto &cdef = g.containers[static_cast<size_t>(cidx)];
        if (cdef.retired || cdef.knots.empty()) continue;

        const double vol = state_.volumes_m3[static_cast<size_t>(cidx)];
        const double head_m = world_->head_m(state_, cidx);
        const double c_bed_m = cdef.knots.front().head_m;
        const double h_local = std::max(0.0, head_m - c_bed_m);
        const bool is_wet = (vol > 1e-6 && h_local > 1e-4);
        if (require_wet && !is_wet) continue;

        if (kind == EntityKind::RiverSegment) {
            const auto spit = container_to_reach_span_.find(cidx);
            if (spit == container_to_reach_span_.end()) continue;
            const auto &sp = topo_binding_.reach_spans[spit->second];
            const auto &rc = body.reaches[static_cast<size_t>(sp.record_id)];
            if (rc.stations.empty()) continue;
            const int32_t i0 = std::clamp<int32_t>(sp.st_lo, 0, static_cast<int32_t>(rc.stations.size()) - 1);
            const int32_t i1 = std::clamp<int32_t>(sp.st_hi, i0, static_cast<int32_t>(rc.stations.size()) - 1);

            double best_d = std::numeric_limits<double>::infinity();
            double best_cx = 0.0, best_cz = 0.0;
            double best_bed = c_bed_m, best_w = 4.0, best_dmax = 0.8, best_slope = 0.002;
            double best_tx = 1.0, best_tz = 0.0;
            double best_st_pos = static_cast<double>(i0);

            if (i0 == i1) {
                const auto &st = rc.stations[static_cast<size_t>(i0)];
                best_cx = st.x;
                best_cz = st.z;
                best_d = std::hypot(x_m - st.x, z_m - st.z);
                best_bed = st.z_thalweg;
                best_w = st.w_bf_m;
                best_dmax = st.d_max_m;
                best_slope = st.slope;
                best_tx = st.tx;
                best_tz = st.tz;
                best_st_pos = static_cast<double>(i0);
            } else {
                for (int32_t j = i0; j < i1; ++j) {
                    const auto &sa = rc.stations[static_cast<size_t>(j)];
                    const auto &sb = rc.stations[static_cast<size_t>(j + 1)];
                    const auto pj = project_point_to_segment(x_m, z_m, sa.x, sa.z, sb.x, sb.z);
                    if (pj.dist_m < best_d) {
                        best_d = pj.dist_m;
                        best_cx = pj.closest_x;
                        best_cz = pj.closest_z;
                        best_bed = sa.z_thalweg + (sb.z_thalweg - sa.z_thalweg) * pj.t_01;
                        best_w = sa.w_bf_m + (sb.w_bf_m - sa.w_bf_m) * pj.t_01;
                        best_dmax = sa.d_max_m + (sb.d_max_m - sa.d_max_m) * pj.t_01;
                        best_slope = sa.slope + (sb.slope - sa.slope) * pj.t_01;
                        best_st_pos = static_cast<double>(j) + pj.t_01;
                        double tx = sb.x - sa.x;
                        double tz = sb.z - sa.z;
                        const double tn = std::hypot(tx, tz);
                        if (tn > 1e-6) {
                            best_tx = tx / tn;
                            best_tz = tz / tn;
                        } else {
                            best_tx = sa.tx;
                            best_tz = sa.tz;
                        }
                    }
                }
            }

            if (best_d > radius_m || best_d >= r_hit.distance_m) continue;

            const CachedRiverBedEval bed_ev = eval_cached_river_bed_at(sp, best_st_pos, best_bed, best_dmax);
            if (!bed_ev.on_land) continue;
            best_bed = bed_ev.bed_floor_y;

            const bool lake_bw = (sp.seg_idx == sp.seg_count - 1 && rc.into_lake >= 0);
            const double surf_y = is_wet
                    ? eval_river_surface_y(
                              best_bed,
                              bed_ev.valley_rim_y,
                              h_local,
                              head_m,
                              best_dmax,
                              best_slope,
                              is_door_dam_or_closed(wb->primary_door_idx),
                              lake_bw)
                    : best_bed;
            const double depth = is_wet ? std::max(0.0, surf_y - best_bed) : 0.0;
            const double q = is_wet
                    ? compute_container_effective_flow_m3s(*world_, state_, model_, cidx, wb->primary_door_idx)
                    : 0.0;
            const double speed = is_wet
                    ? std::clamp(q / std::max(0.25, best_w * depth), 0.0, 12.0)
                    : 0.0;
            const double span_len = std::max(10.0,
                    rc.stations[static_cast<size_t>(i1)].s_m - rc.stations[static_cast<size_t>(i0)].s_m);
            const double head_drop = std::max(depth, std::clamp(best_slope, 1e-4, 0.25) * std::min(span_len, 120.0));
            const double power_kw = is_wet ? ((cw::kWaterRhoG * 1e-3) * q * head_drop) : 0.0;

            r_hit.found = true;
            r_hit.entity_id = eid;
            r_hit.kind = kind;
            r_hit.container_idx = cidx;
            r_hit.primary_door_idx = wb->primary_door_idx;
            r_hit.closest_x_m = best_cx;
            r_hit.closest_z_m = best_cz;
            r_hit.distance_m = best_d;
            r_hit.bed_y_m = best_bed;
            r_hit.surface_y_m = surf_y;
            r_hit.depth_m = depth;
            r_hit.width_m = best_w;
            r_hit.tx = best_tx;
            r_hit.tz = best_tz;
            r_hit.flow_speed_mps = speed;
            r_hit.stream_power_kw = power_kw;
        } else if (kind == EntityKind::ExcavatedCanal) {
            const TerrainEditEntry *te = registry_.find_terrain_edit(eid);
            if (!te) continue;
            const auto pj = project_point_to_segment(x_m, z_m, te->x0_m, te->z0_m, te->x1_m, te->z1_m);
            if (pj.dist_m > radius_m || pj.dist_m >= r_hit.distance_m) continue;

            double tx = te->x1_m - te->x0_m;
            double tz = te->z1_m - te->z0_m;
            const double tn = std::hypot(tx, tz);
            if (tn > 1e-6) {
                tx /= tn;
                tz /= tn;
            } else {
                tx = 1.0;
                tz = 0.0;
            }
            const double depth = is_wet ? std::max(0.0, head_m - te->bed_y_m) : 0.0;
            double q = 0.0;
            if (is_wet && wb->primary_door_idx >= 0 &&
                    static_cast<size_t>(wb->primary_door_idx) < g.doors.size() &&
                    !g.doors[static_cast<size_t>(wb->primary_door_idx)].retired) {
                q = std::abs(world_->door_flow_rate_m3s(state_, wb->primary_door_idx));
            }
            const double trench_d = std::max(0.2, te->depth_m);
            const double eff_w = std::max(0.4, te->width_m) + 1.5 * std::clamp(depth / trench_d, 0.0, 1.05);
            const double speed = is_wet ? std::clamp(q / std::max(0.10, eff_w * depth), 0.0, 8.0) : 0.0;
            const double power_kw = is_wet ? ((cw::kWaterRhoG * 1e-3) * q * depth) : 0.0;

            r_hit.found = true;
            r_hit.entity_id = eid;
            r_hit.kind = kind;
            r_hit.container_idx = cidx;
            r_hit.primary_door_idx = wb->primary_door_idx;
            r_hit.closest_x_m = pj.closest_x;
            r_hit.closest_z_m = pj.closest_z;
            r_hit.distance_m = pj.dist_m;
            r_hit.bed_y_m = te->bed_y_m;
            r_hit.surface_y_m = is_wet ? head_m : te->bed_y_m;
            r_hit.depth_m = depth;
            r_hit.width_m = te->width_m;
            r_hit.tx = tx;
            r_hit.tz = tz;
            r_hit.flow_speed_mps = speed;
            r_hit.stream_power_kw = power_kw;
        } else if (kind == EntityKind::LakeBasin) {
            if (!is_wet) continue;
            const auto lkit = container_to_lake_id_.find(cidx);
            if (lkit == container_to_lake_id_.end()) continue;
            const int32_t lid = lkit->second;
            const auto &lk = body.lakes[static_cast<size_t>(lid)];
            const double area_m2 = container_area_at_volume(cdef, vol);
            const double eff_r = std::sqrt(std::max(1.0, area_m2) / kPi);

            double shore_d = std::numeric_limits<double>::infinity();
            double cx = x_m;
            double cz = z_m;
            double hit_depth = h_local;

            bool used_grid = false;
            if (lid >= 0 && static_cast<size_t>(lid) < topo_binding_.lake_grids.size()) {
                const auto &lg = topo_binding_.lake_grids[static_cast<size_t>(lid)];
                const size_t grid_total = static_cast<size_t>(lg.rows) * static_cast<size_t>(lg.cols);
                if (lg.cols >= 2 && lg.rows >= 2 && lg.ground_y.size() == grid_total && lg.land.size() == grid_total) {
                    used_grid = true;
                    const bool has_barrier = (lg.barrier_y.size() == grid_total);
                    // 若查询点已在真实湖盆门槛以内 (head_m > barrier_y) 则距离为 0；否则在湖盆格网中定位最近湿润岸线格点
                    if (x_m >= lg.west_m && x_m <= lg.east_m && z_m >= lg.north_m && z_m <= lg.south_m) {
                        const double fx = std::clamp((x_m - lg.west_m) / lg.step_x_m, 0.0, static_cast<double>(lg.cols - 1));
                        const double fz = std::clamp((z_m - lg.north_m) / lg.step_z_m, 0.0, static_cast<double>(lg.rows - 1));
                        const int32_t c0 = std::min(lg.cols - 2, static_cast<int32_t>(std::floor(fx)));
                        const int32_t r0 = std::min(lg.rows - 2, static_cast<int32_t>(std::floor(fz)));
                        const double ax = fx - static_cast<double>(c0);
                        const double az = fz - static_cast<double>(r0);
                        auto corner_barrier_d = [&](int32_t cc, int32_t rr) noexcept -> double {
                            const size_t gi = static_cast<size_t>(rr) * static_cast<size_t>(lg.cols) + static_cast<size_t>(cc);
                            if (!lg.land[gi]) return -1.0;
                            const double by = has_barrier ? static_cast<double>(lg.barrier_y[gi]) : static_cast<double>(lg.ground_y[gi]);
                            return head_m - by;
                        };
                        auto corner_ground_d = [&](int32_t cc, int32_t rr) noexcept -> double {
                            const size_t gi = static_cast<size_t>(rr) * static_cast<size_t>(lg.cols) + static_cast<size_t>(cc);
                            return lg.land[gi] ? (head_m - static_cast<double>(lg.ground_y[gi])) : -1.0;
                        };
                        const double b_bi = (1.0 - az) * ((1.0 - ax) * corner_barrier_d(c0, r0) + ax * corner_barrier_d(c0 + 1, r0)) +
                                az * ((1.0 - ax) * corner_barrier_d(c0, r0 + 1) + ax * corner_barrier_d(c0 + 1, r0 + 1));
                        if (b_bi > 1e-3) {
                            const double g_bi = (1.0 - az) * ((1.0 - ax) * corner_ground_d(c0, r0) + ax * corner_ground_d(c0 + 1, r0)) +
                                    az * ((1.0 - ax) * corner_ground_d(c0, r0 + 1) + ax * corner_ground_d(c0 + 1, r0 + 1));
                            shore_d = 0.0;
                            cx = x_m;
                            cz = z_m;
                            hit_depth = std::max(b_bi, g_bi);
                        }
                    }
                    if (shore_d > 0.0) {
                        for (int32_t rr = 0; rr < lg.rows; ++rr) {
                            const double gz = lg.north_m + static_cast<double>(rr) * lg.step_z_m;
                            for (int32_t cc = 0; cc < lg.cols; ++cc) {
                                const size_t gi = static_cast<size_t>(rr) * static_cast<size_t>(lg.cols) + static_cast<size_t>(cc);
                                if (!lg.land[gi]) continue;
                                const double gy = static_cast<double>(lg.ground_y[gi]);
                                const double by = has_barrier ? static_cast<double>(lg.barrier_y[gi]) : gy;
                                const double d_bar = head_m - by;
                                if (d_bar <= 1e-3) continue;
                                const double gx = lg.west_m + static_cast<double>(cc) * lg.step_x_m;
                                const double dist = std::hypot(x_m - gx, z_m - gz);
                                if (dist < shore_d) {
                                    shore_d = dist;
                                    cx = gx;
                                    cz = gz;
                                    hit_depth = std::max(d_bar, head_m - gy);
                                }
                            }
                        }
                    }
                }
            }

            if (!used_grid || !std::isfinite(shore_d)) {
                const double dc = std::hypot(x_m - lk.cx, z_m - lk.cz);
                shore_d = std::max(0.0, dc - eff_r);
                if (dc > eff_r && dc > 1e-6) {
                    cx = lk.cx + (x_m - lk.cx) * (eff_r / dc);
                    cz = lk.cz + (z_m - lk.cz) * (eff_r / dc);
                }
            }

            if (shore_d > radius_m || shore_d >= r_hit.distance_m) continue;

            r_hit.found = true;
            r_hit.entity_id = eid;
            r_hit.kind = kind;
            r_hit.container_idx = cidx;
            r_hit.primary_door_idx = wb->primary_door_idx;
            r_hit.closest_x_m = cx;
            r_hit.closest_z_m = cz;
            r_hit.distance_m = shore_d;
            r_hit.bed_y_m = c_bed_m;
            r_hit.surface_y_m = head_m;
            r_hit.depth_m = hit_depth;
            r_hit.width_m = 2.0 * eff_r;
            r_hit.tx = 0.0;
            r_hit.tz = 0.0;
            r_hit.flow_speed_mps = 0.0;
            r_hit.stream_power_kw = 0.0;
        }
    }

    return r_hit.found;
}

kernel::WaterPointSample ContainerWaterIslandHost::sample_water(double x_m, double z_m) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    kernel::WaterPointSample out;
    if (!loaded_ || !world_ || !pkg_.body || !std::isfinite(x_m) || !std::isfinite(z_m)) {
        return out;
    }

    std::vector<EntityId> candidates;
    registry_.query_radius(x_m, z_m, 16.0, candidates);
    if (candidates.empty()) return out;

    const auto &g = world_->graph();
    const auto &body = *pkg_.body;

    auto is_door_dam_or_closed = [&](int32_t door_idx) noexcept -> bool {
        if (door_idx < 0 || static_cast<size_t>(door_idx) >= g.doors.size() ||
                static_cast<size_t>(door_idx) >= state_.doors.size()) {
            return false;
        }
        return g.doors[static_cast<size_t>(door_idx)].erodible_boundary ||
                (state_.doors[static_cast<size_t>(door_idx)].conductance <= 1e-3);
    };

    for (const EntityId eid : candidates) {
        EntityKind kind = EntityKind::RiverSegment;
        if (!registry_.try_get_kind(eid, kind) || kind == EntityKind::EarthDam) continue;
        const WaterBindingEntry *wb = registry_.find_water_binding(eid);
        if (!wb || wb->container_idx < 0 || static_cast<size_t>(wb->container_idx) >= g.containers.size()) continue;
        const int32_t cidx = wb->container_idx;
        const auto &cdef = g.containers[static_cast<size_t>(cidx)];
        if (cdef.retired || cdef.knots.empty()) continue;

        const double vol = state_.volumes_m3[static_cast<size_t>(cidx)];
        const double head_m = world_->head_m(state_, cidx);
        const double c_bed_m = cdef.knots.front().head_m;
        const double h_local = std::max(0.0, head_m - c_bed_m);

        if (kind == EntityKind::RiverSegment) {
            const auto spit = container_to_reach_span_.find(cidx);
            if (spit == container_to_reach_span_.end()) continue;
            const auto &sp = topo_binding_.reach_spans[spit->second];
            const auto &rc = body.reaches[static_cast<size_t>(sp.record_id)];
            if (rc.stations.empty()) continue;
            const int32_t i0 = std::clamp<int32_t>(sp.st_lo, 0, static_cast<int32_t>(rc.stations.size()) - 1);
            const int32_t i1 = std::clamp<int32_t>(sp.st_hi, i0, static_cast<int32_t>(rc.stations.size()) - 1);

            double best_d = std::numeric_limits<double>::infinity();
            double best_bed = c_bed_m, best_w_bf = 4.0, best_w_fp = 12.0, best_dmax = 0.8, best_slope = 0.002;
            double best_tx = 1.0, best_tz = 0.0;
            double best_st_pos = static_cast<double>(i0);

            if (i0 == i1) {
                const auto &st = rc.stations[static_cast<size_t>(i0)];
                best_d = std::hypot(x_m - st.x, z_m - st.z);
                best_bed = st.z_thalweg;
                best_w_bf = st.w_bf_m;
                best_w_fp = st.w_fp_m;
                best_dmax = st.d_max_m;
                best_slope = st.slope;
                best_tx = st.tx;
                best_tz = st.tz;
                best_st_pos = static_cast<double>(i0);
            } else {
                for (int32_t j = i0; j < i1; ++j) {
                    const auto &sa = rc.stations[static_cast<size_t>(j)];
                    const auto &sb = rc.stations[static_cast<size_t>(j + 1)];
                    const auto pj = project_point_to_segment(x_m, z_m, sa.x, sa.z, sb.x, sb.z);
                    if (pj.dist_m < best_d) {
                        best_d = pj.dist_m;
                        best_bed = sa.z_thalweg + (sb.z_thalweg - sa.z_thalweg) * pj.t_01;
                        best_w_bf = sa.w_bf_m + (sb.w_bf_m - sa.w_bf_m) * pj.t_01;
                        best_w_fp = sa.w_fp_m + (sb.w_fp_m - sa.w_fp_m) * pj.t_01;
                        best_dmax = sa.d_max_m + (sb.d_max_m - sa.d_max_m) * pj.t_01;
                        best_slope = sa.slope + (sb.slope - sa.slope) * pj.t_01;
                        best_st_pos = static_cast<double>(j) + pj.t_01;
                        const double dx = sb.x - sa.x;
                        const double dz = sb.z - sa.z;
                        const double dn = std::hypot(dx, dz);
                        if (dn > 1e-6) {
                            best_tx = dx / dn;
                            best_tz = dz / dn;
                        } else {
                            best_tx = sa.tx;
                            best_tz = sa.tz;
                        }
                    }
                }
            }

            const CachedRiverBedEval bed_ev = eval_cached_river_bed_at(sp, best_st_pos, best_bed, best_dmax);
            if (!bed_ev.on_land) continue;
            best_bed = bed_ev.bed_floor_y;

            // 行洪/漫滩风险系数（河槽内最高，漫滩外递减至 0）
            const double half_bf = 0.5 * std::max(1.2, best_w_bf);
            const double half_fp = std::max(half_bf + 1.0, 0.5 * best_w_fp);
            if (best_d <= half_bf) {
                out.floodplain_risk_01 = std::max(out.floodplain_risk_01, 1.0);
            } else if (best_d < half_fp) {
                const double f = 1.0 - (best_d - half_bf) / (half_fp - half_bf);
                out.floodplain_risk_01 = std::max(out.floodplain_risk_01, std::clamp(0.85 * f, 0.0, 1.0));
            }

            if (vol <= 1e-6 || h_local <= 1e-4) continue;

            const bool lake_bw = (sp.seg_idx == sp.seg_count - 1 && rc.into_lake >= 0);
            const double surf_y = eval_river_surface_y(
                    best_bed,
                    bed_ev.valley_rim_y,
                    h_local,
                    head_m,
                    best_dmax,
                    best_slope,
                    is_door_dam_or_closed(wb->primary_door_idx),
                    lake_bw);
            const double center_depth = std::max(0.0, surf_y - best_bed);
            if (center_depth <= 1e-4) continue;

            const double d_ref = std::max(0.20, best_dmax);
            const double w_scale = (center_depth <= d_ref)
                    ? (0.40 + 0.60 * (center_depth / d_ref))
                    : std::min(1.8, 1.0 + 0.35 * ((center_depth - d_ref) / d_ref));
            const double wet_w = std::clamp(best_w_bf * w_scale, 0.8,
                    std::max(1.2, std::max(best_w_bf * 1.25, best_w_fp))) + 0.4;
            const double wet_half_w = 0.5 * wet_w;
            if (best_d > wet_half_w) continue;

            const double lat_frac = best_d / std::max(0.2, wet_half_w);
            const double local_depth = center_depth * std::max(0.05, 1.0 - 0.65 * lat_frac * lat_frac);
            if (!out.has_water || surf_y > out.water_surface_y_m) {
                const double q_eff = compute_container_effective_flow_m3s(
                        *world_, state_, model_, cidx, wb->primary_door_idx);
                const double speed = std::clamp(q_eff / std::max(0.25, wet_w * center_depth), 0.0, 12.0);
                const double span_len = std::max(10.0,
                        rc.stations[static_cast<size_t>(i1)].s_m - rc.stations[static_cast<size_t>(i0)].s_m);
                const double head_drop = std::max(center_depth, std::clamp(best_slope, 1e-4, 0.25) * std::min(span_len, 120.0));

                out.has_water = true;
                out.water_surface_y_m = surf_y;
                out.water_depth_m = local_depth;
                out.flow_speed_mps = speed;
                out.flow_dir_x = best_tx;
                out.flow_dir_z = best_tz;
                out.available_stream_power_kw = (cw::kWaterRhoG * 1e-3) * q_eff * head_drop;
            }
        } else if (kind == EntityKind::ExcavatedCanal) {
            const TerrainEditEntry *te = registry_.find_terrain_edit(eid);
            if (!te || vol <= 1e-6) continue;
            const double depth = head_m - te->bed_y_m;
            if (depth <= 1e-4) continue;

            const double bed_w = std::max(0.4, te->width_m);
            const double half_bed_w = 0.5 * bed_w;
            const double trench_d = std::max(0.2, te->depth_m);
            const double bank_fill_01 = std::clamp(depth / trench_d, 0.0, 1.05);
            const double half_wet_w = half_bed_w + 1.5 * bank_fill_01;

            const auto pj = project_point_to_segment(x_m, z_m, te->x0_m, te->z0_m, te->x1_m, te->z1_m);
            if (pj.dist_m > half_wet_w) continue;

            double local_depth = depth;
            if (pj.dist_m > half_bed_w && half_wet_w > half_bed_w + 1e-6) {
                const double bank_u = std::clamp((pj.dist_m - half_bed_w) / (half_wet_w - half_bed_w), 0.0, 1.0);
                local_depth = depth * (1.0 - bank_u);
                if (local_depth <= 1e-4) continue;
            }

            double tx = te->x1_m - te->x0_m;
            double tz = te->z1_m - te->z0_m;
            const double tn = std::hypot(tx, tz);
            if (tn > 1e-6) {
                tx /= tn;
                tz /= tn;
            } else {
                tx = 1.0;
                tz = 0.0;
            }
            double q_signed = 0.0;
            if (wb->primary_door_idx >= 0 &&
                    static_cast<size_t>(wb->primary_door_idx) < g.doors.size() &&
                    !g.doors[static_cast<size_t>(wb->primary_door_idx)].retired) {
                q_signed = world_->door_flow_rate_m3s(state_, wb->primary_door_idx);
            }
            if (q_signed < 0.0) {
                tx = -tx;
                tz = -tz;
            }
            const double q_abs = std::abs(q_signed);
            const double wet_area = std::max(0.10, (bed_w + 1.5 * bank_fill_01) * depth);
            const double speed = std::clamp(q_abs / wet_area, 0.0, 8.0);

            if (!out.has_water || head_m > out.water_surface_y_m) {
                out.has_water = true;
                out.water_surface_y_m = head_m;
                out.water_depth_m = local_depth;
                out.flow_speed_mps = speed;
                out.flow_dir_x = tx;
                out.flow_dir_z = tz;
                out.floodplain_risk_01 = std::max(out.floodplain_risk_01, 0.5);
                out.available_stream_power_kw = (cw::kWaterRhoG * 1e-3) * q_abs * depth;
            }
        } else if (kind == EntityKind::LakeBasin) {
            if (vol <= 1e-6 || h_local <= 1e-4) continue;
            const auto lkit = container_to_lake_id_.find(cidx);
            if (lkit == container_to_lake_id_.end()) continue;
            const int32_t lid = lkit->second;
            const auto &lk = body.lakes[static_cast<size_t>(lid)];

            double local_depth = -1.0;
            bool used_grid = false;
            if (lid >= 0 && static_cast<size_t>(lid) < topo_binding_.lake_grids.size()) {
                const auto &lg = topo_binding_.lake_grids[static_cast<size_t>(lid)];
                const size_t grid_total = static_cast<size_t>(lg.rows) * static_cast<size_t>(lg.cols);
                if (lg.cols >= 2 && lg.rows >= 2 && lg.ground_y.size() == grid_total && lg.land.size() == grid_total) {
                    used_grid = true;
                    const bool has_barrier = (lg.barrier_y.size() == grid_total);
                    if (x_m >= lg.west_m && x_m <= lg.east_m && z_m >= lg.north_m && z_m <= lg.south_m) {
                        const double fx = std::clamp((x_m - lg.west_m) / lg.step_x_m, 0.0, static_cast<double>(lg.cols - 1));
                        const double fz = std::clamp((z_m - lg.north_m) / lg.step_z_m, 0.0, static_cast<double>(lg.rows - 1));
                        const int32_t c0 = std::min(lg.cols - 2, static_cast<int32_t>(std::floor(fx)));
                        const int32_t r0 = std::min(lg.rows - 2, static_cast<int32_t>(std::floor(fz)));
                        const double ax = fx - static_cast<double>(c0);
                        const double az = fz - static_cast<double>(r0);
                        auto corner_barrier_d = [&](int32_t cc, int32_t rr) noexcept -> double {
                            const size_t gi = static_cast<size_t>(rr) * static_cast<size_t>(lg.cols) + static_cast<size_t>(cc);
                            if (!lg.land[gi]) return -1.0;
                            const double by = has_barrier ? static_cast<double>(lg.barrier_y[gi]) : static_cast<double>(lg.ground_y[gi]);
                            return head_m - by;
                        };
                        auto corner_ground_d = [&](int32_t cc, int32_t rr) noexcept -> double {
                            const size_t gi = static_cast<size_t>(rr) * static_cast<size_t>(lg.cols) + static_cast<size_t>(cc);
                            return lg.land[gi] ? (head_m - static_cast<double>(lg.ground_y[gi])) : -1.0;
                        };
                        const double barrier_d = (1.0 - az) * ((1.0 - ax) * corner_barrier_d(c0, r0) + ax * corner_barrier_d(c0 + 1, r0)) +
                                az * ((1.0 - ax) * corner_barrier_d(c0, r0 + 1) + ax * corner_barrier_d(c0 + 1, r0 + 1));
                        if (barrier_d > 1e-3) {
                            const double ground_d = (1.0 - az) * ((1.0 - ax) * corner_ground_d(c0, r0) + ax * corner_ground_d(c0 + 1, r0)) +
                                    az * ((1.0 - ax) * corner_ground_d(c0, r0 + 1) + ax * corner_ground_d(c0 + 1, r0 + 1));
                            local_depth = std::max(barrier_d, ground_d);
                        }
                    }
                }
            }

            if (!used_grid) {
                const double area_m2 = container_area_at_volume(cdef, vol);
                const double eff_r = std::sqrt(std::max(1.0, area_m2) / kPi);
                const double dc = std::hypot(x_m - lk.cx, z_m - lk.cz);
                if (dc <= eff_r) {
                    const double frac = dc / std::max(0.5, eff_r);
                    local_depth = std::max(0.01, h_local * (1.0 - 0.82 * frac * frac));
                }
            }
            if (local_depth <= 1e-3) continue;

            if (!out.has_water || head_m > out.water_surface_y_m) {
                out.has_water = true;
                out.water_surface_y_m = head_m;
                out.water_depth_m = local_depth;
                out.flow_speed_mps = 0.0;
                out.flow_dir_x = 0.0;
                out.flow_dir_z = 0.0;
                out.floodplain_risk_01 = std::max(out.floodplain_risk_01, 0.6);
                out.available_stream_power_kw = 0.0; // 静水湖为 0
            }
        } else if (kind == EntityKind::WaterBarrel) {
            if (vol <= 1e-6 || h_local <= 1e-4) continue;
            const TransformEntry *tr = registry_.find_transform(eid);
            const PortableEntry *pe = registry_.find_portable(eid);
            if (!tr) continue;
            const double area = (pe && pe->catch_area_m2 > 0.0) ? pe->catch_area_m2 : 0.5;
            const double r_b = std::sqrt(area / kPi);
            if (std::hypot(x_m - tr->x_m, z_m - tr->z_m) <= r_b) {
                if (!out.has_water || head_m > out.water_surface_y_m) {
                    out.has_water = true;
                    out.water_surface_y_m = head_m;
                    out.water_depth_m = h_local;
                    out.flow_speed_mps = 0.0;
                    out.flow_dir_x = 0.0;
                    out.flow_dir_z = 0.0;
                    out.available_stream_power_kw = 0.0;
                }
            }
        }
    }

    return out;
}

bool ContainerWaterIslandHost::find_nearest_channel(
        double x_m, double z_m,
        double radius_m,
        kernel::NearestChannelHit &r_out) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    r_out = kernel::NearestChannelHit{};

    ChannelLookupHit hit;
    if (!find_nearest_channel_internal_locked(x_m, z_m, radius_m, true, true, hit)) {
        if (!find_nearest_channel_internal_locked(x_m, z_m, radius_m, false, false, hit)) {
            return false;
        }
    }

    r_out.found = true;
    r_out.channel_x_m = hit.closest_x_m;
    r_out.channel_z_m = hit.closest_z_m;
    r_out.distance_m = hit.distance_m;
    r_out.water_surface_y_m = hit.surface_y_m;
    r_out.water_depth_m = hit.depth_m;
    r_out.width_m = hit.width_m;
    r_out.flow_speed_mps = hit.flow_speed_mps;
    r_out.available_stream_power_kw = hit.stream_power_kw;
    r_out.is_lake = (hit.kind == EntityKind::LakeBasin);
    return true;
}

double ContainerWaterIslandHost::eval_ground_height_locked(
        double x_m, double z_m,
        const std::function<double(double, double)> &ground_height_fn) const {
    if (ground_height_fn) {
        const double y = ground_height_fn(x_m, z_m);
        if (std::isfinite(y)) return y;
    }
    if (pkg_.body) {
        return pkg_.body->sample_surface(x_m, z_m).ground_y;
    }
    return 0.0;
}

CanalPreview ContainerWaterIslandHost::preview_dig_canal_locked(
        double x0_m, double z0_m,
        double x1_m, double z1_m,
        double width_m, double depth_m,
        const std::function<double(double, double)> &ground_height_fn) const {
    CanalPreview p;
    p.x0_m = x0_m;
    p.z0_m = z0_m;
    p.x1_m = x1_m;
    p.z1_m = z1_m;
    p.width_m = width_m;
    p.depth_m = depth_m;

    if (!loaded_ || !world_) {
        p.reject_reason = "实岛容器水系尚未加载";
        return p;
    }
    if (!std::isfinite(x0_m) || !std::isfinite(z0_m) ||
            !std::isfinite(x1_m) || !std::isfinite(z1_m) ||
            !std::isfinite(width_m) || !std::isfinite(depth_m)) {
        p.reject_reason = "开挖水渠坐标或几何尺寸包含非有限值";
        return p;
    }
    p.length_m = std::hypot(x1_m - x0_m, z1_m - z0_m);
    if (p.length_m < 1.0 || p.length_m > 10000.0) {
        p.reject_reason = "水渠长度须在 [1.0, 10000.0] 米范围内";
        return p;
    }
    if (width_m < 0.4 || width_m > 120.0) {
        p.reject_reason = "水渠宽度须在 [0.4, 120.0] 米范围内";
        return p;
    }
    if (depth_m < 0.2 || depth_m > 40.0) {
        p.reject_reason = "水渠挖深须在 [0.2, 40.0] 米范围内";
        return p;
    }

    const int n_samples = std::clamp(static_cast<int>(std::ceil(p.length_m / 2.0)) + 1, 3, 256);
    double min_g = std::numeric_limits<double>::infinity();
    double max_g = -std::numeric_limits<double>::infinity();
    double sum_g = 0.0;
    std::vector<double> g_samples(static_cast<size_t>(n_samples), 0.0);

    for (int i = 0; i < n_samples; ++i) {
        const double u = static_cast<double>(i) / static_cast<double>(n_samples - 1);
        const double sx = x0_m + (x1_m - x0_m) * u;
        const double sz = z0_m + (z1_m - z0_m) * u;
        const double gy = eval_ground_height_locked(sx, sz, ground_height_fn);
        if (!std::isfinite(gy)) {
            p.reject_reason = "采样地面高程失败";
            return p;
        }
        g_samples[static_cast<size_t>(i)] = gy;
        min_g = std::min(min_g, gy);
        max_g = std::max(max_g, gy);
        sum_g += gy;
    }

    p.min_ground_y_m = min_g;
    p.max_ground_y_m = max_g;
    p.mean_ground_y_m = sum_g / static_cast<double>(n_samples);
    p.bed_y_m = min_g - depth_m;
    p.bank_top_y_m = min_g;

    const double ds = p.length_m / static_cast<double>(n_samples - 1);
    double excav_m3 = 0.0;
    for (int i = 0; i + 1 < n_samples; ++i) {
        const double cut_a = std::max(0.0, g_samples[static_cast<size_t>(i)] - p.bed_y_m);
        const double cut_b = std::max(0.0, g_samples[static_cast<size_t>(i + 1)] - p.bed_y_m);
        excav_m3 += 0.5 * (cut_a + cut_b) * width_m * ds;
    }
    p.excavated_volume_m3 = excav_m3;
    p.capacity_m3 = p.length_m * width_m * depth_m;

    // 优先在两端点附近经 SpatialGrid2D 寻找最近有水河道/水渠，必要时扩展至全岛
    ChannelLookupHit h0, h1;
    for (const double rad : {128.0, 512.0, 4096.0, 32768.0}) {
        const bool f0 = find_nearest_channel_internal_locked(x0_m, z0_m, rad, true, true, h0);
        const bool f1 = find_nearest_channel_internal_locked(x1_m, z1_m, rad, true, true, h1);
        if (f0 || f1) break;
    }
    if (!h0.found && !h1.found) {
        find_nearest_channel_internal_locked(x0_m, z0_m, 32768.0, false, true, h0);
        find_nearest_channel_internal_locked(x1_m, z1_m, 32768.0, false, true, h1);
    }
    const ChannelLookupHit &best = (!h1.found || (h0.found && h0.distance_m <= h1.distance_m)) ? h0 : h1;
    if (!best.found || best.container_idx < 0) {
        p.reject_reason = "未找到可连通的河道或水体容器";
        return p;
    }

    const auto &src_c = world_->graph().containers[static_cast<size_t>(best.container_idx)];
    const double src_bed = src_c.knots.front().head_m;
    const double src_head = world_->head_m(state_, best.container_idx);

    p.source_entity_id = best.entity_id;
    p.source_container_idx = best.container_idx;
    p.source_distance_m = best.distance_m;
    p.source_head_m = src_head;
    p.sill_m = std::max(src_bed, p.bed_y_m);
    p.will_receive_water_immediately =
            (state_.volumes_m3[static_cast<size_t>(best.container_idx)] > 1e-6) &&
            (src_head > p.sill_m + 1e-4);
    p.valid = true;
    return p;
}

CanalPreview ContainerWaterIslandHost::preview_dig_canal(
        double x0_m, double z0_m,
        double x1_m, double z1_m,
        double width_m, double depth_m,
        const std::function<double(double, double)> &ground_height_fn) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return preview_dig_canal_locked(x0_m, z0_m, x1_m, z1_m, width_m, depth_m, ground_height_fn);
}

bool ContainerWaterIslandHost::execute_dig_canal(
        double x0_m, double z0_m,
        double x1_m, double z1_m,
        double width_m, double depth_m,
        const std::function<double(double, double)> &ground_height_fn,
        EntityId &r_entity_id,
        std::string &r_error) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    r_entity_id = kInvalidEntityId;

    const CanalPreview prev = preview_dig_canal_locked(
            x0_m, z0_m, x1_m, z1_m, width_m, depth_m, ground_height_fn);
    if (!prev.valid) {
        r_error = prev.reject_reason;
        return false;
    }

    const int32_t new_cidx = static_cast<int32_t>(world_->graph().containers.size());
    const int32_t new_didx = static_cast<int32_t>(world_->graph().doors.size());
    const uint32_t seq = canal_seq_ + 1;

    const double area_floor = prev.length_m * width_m;
    const double dh1 = std::min(0.05, 0.25 * depth_m);
    const double a1 = 0.65 * area_floor;
    const double v1 = 0.5 * a1 * dh1;
    const double a2 = area_floor;
    const double v2 = v1 + 0.5 * (a1 + a2) * (depth_m - dh1);
    const double a3 = 1.40 * area_floor;
    const double v3 = v2 + 0.5 * (a2 + a3) * 6.0;

    cw::ContainerDef canal_def;
    canal_def.name = "C" + std::to_string(seq);
    canal_def.knots = {
        {0.0, prev.bed_y_m, 0.0, 0.0},
        {v1, prev.bed_y_m + dh1, a1, 0.0},
        {v2, prev.bed_y_m + depth_m, a2, 0.0},
        {v3, prev.bed_y_m + depth_m + 6.0, a3, 0.0},
    };
    canal_def.rain_area_m2 = area_floor;
    canal_def.evap_factor = 1.0;
    canal_def.seep_rate_ms = 0.0;
    canal_def.seep_target = -1;
    canal_def.rain_zone = 0;

    cw::DoorDef door_def;
    door_def.name = world_->graph().containers[static_cast<size_t>(prev.source_container_idx)].name +
            "↔" + canal_def.name;
    door_def.a = prev.source_container_idx;
    door_def.b = new_cidx;
    door_def.sill_m = prev.sill_m;
    door_def.conductance = std::clamp(1.7 * width_m * std::sqrt(std::max(0.25, depth_m)), 0.5, 120.0);
    door_def.two_way = true;

    auto mut = std::make_shared<cw::TopologyMutation>();
    mut->reuse_retired_slots = false;
    mut->add_containers.push_back(canal_def);
    mut->add_doors.push_back(door_def);

    cw::ActionDef act;
    act.t_s = state_.t_s;
    act.kind = cw::ActionKind::AddTopology;
    act.label = "开挖引水渠 " + canal_def.name;
    act.mutation = mut;

    if (!world_->apply_event_now(state_, act, r_error)) {
        return false;
    }

    ++canal_seq_;
    cw::ContainerGeomMeta geom;
    geom.x_m = 0.5 * (x0_m + x1_m);
    geom.z_m = 0.5 * (z0_m + z1_m);
    geom.has_segment = true;
    geom.x0_m = x0_m;
    geom.z0_m = z0_m;
    geom.x1_m = x1_m;
    geom.z1_m = z1_m;
    geom.width_m = width_m;

    model_.graph.containers.push_back(canal_def);
    model_.container_geom.push_back(geom);
    model_.init_volumes_m3.push_back(0.0);
    model_.graph.doors.push_back(door_def);
    model_.door_geom.push_back({false});
    topo_binding_.door_to_reach_id.push_back(-1);

    topo_log_.added_containers.push_back({canal_def, geom});
    topo_log_.added_doors.push_back({door_def, {false}, -1, -1});

    const EntityId eid = registry_.create_entity(
            kRecipeExcavatedCanal,
            scope_key_,
            geom.x_m,
            prev.bed_y_m,
            geom.z_m,
            0.5 * prev.length_m + width_m);
    registry_.set_water_binding({eid, new_cidx, new_didx});
    registry_.set_terrain_edit({eid, x0_m, z0_m, x1_m, z1_m, prev.bed_y_m, width_m, depth_m, false, 0.0});
    ++canal_topo_ver_;

    r_entity_id = eid;
    return true;
}

bool ContainerWaterIslandHost::execute_place_earth_dam(
        double x_m, double z_m,
        double crest_raise_m,
        EntityId &r_entity_id,
        std::string &r_error) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    r_entity_id = kInvalidEntityId;

    if (!loaded_ || !world_) {
        r_error = "实岛容器水系尚未加载";
        return false;
    }
    if (!std::isfinite(x_m) || !std::isfinite(z_m) ||
            !std::isfinite(crest_raise_m) || crest_raise_m <= 0.05 || crest_raise_m > 60.0) {
        r_error = "筑坝坐标非法或抬高高度超出 [0.05, 60.0] 米合法范围";
        return false;
    }

    ChannelLookupHit hit;
    for (const double rad : {128.0, 512.0, 4096.0, 32768.0}) {
        if (find_nearest_channel_internal_locked(x_m, z_m, rad, true, false, hit)) break;
    }
    if (!hit.found) {
        find_nearest_channel_internal_locked(x_m, z_m, 32768.0, false, false, hit);
    }
    if (!hit.found || hit.container_idx < 0) {
        r_error = "附近未找到可筑坝拦截的河道或水渠容器";
        return false;
    }

    const auto &g = world_->graph();
    int32_t target_door = hit.primary_door_idx;
    if (target_door < 0 || static_cast<size_t>(target_door) >= g.doors.size() ||
            g.doors[static_cast<size_t>(target_door)].retired) {
        target_door = -1;
        for (size_t e = 0; e < g.doors.size(); ++e) {
            const auto &dd = g.doors[e];
            if (!dd.retired && dd.a == hit.container_idx &&
                    !(e < model_.door_geom.size() && model_.door_geom[e].is_bypass)) {
                target_door = static_cast<int32_t>(e);
                break;
            }
        }
    }
    if (target_door < 0) {
        r_error = "目标河道容器不存在可用的下游主接触门";
        return false;
    }

    const cw::DoorDef orig_def = g.doors[static_cast<size_t>(target_door)];
    const cw::DoorState orig_st = state_.doors[static_cast<size_t>(target_door)];
    int32_t active_dam_door_idx = target_door;

    if (orig_def.erodible_boundary) {
        const double next_sill = orig_st.sill_m + crest_raise_m;
        cw::ActionDef act;
        act.t_s = state_.t_s;
        act.kind = cw::ActionKind::SetDoorSill;
        act.idx1 = target_door;
        act.value = next_sill;
        act.label = "加高夯土拦河坝 " + orig_def.name;
        if (!world_->apply_event_now(state_, act, r_error)) {
            return false;
        }
        model_.graph.doors[static_cast<size_t>(target_door)].sill_m = next_sill;
        topo_log_.updated_doors.push_back({target_door, false, 0.0, true, next_sill});
    } else {
        // 天然刚性河道门：先关断原门导水率（保留任何已在途瀑布水），再以 AddTopology 挂载可变门槛冲刷坝门
        double min_sill = g.containers[static_cast<size_t>(orig_def.a)].knots.front().head_m;
        if (orig_def.two_way && orig_def.b >= 0) {
            min_sill = std::max(min_sill, g.containers[static_cast<size_t>(orig_def.b)].knots.front().head_m);
        }
        const double base_sill = std::max(orig_st.sill_m, min_sill);
        const double ref_y = std::max(base_sill, world_->head_m(state_, orig_def.a));
        const double next_sill = ref_y + crest_raise_m;
        const double base_cond = std::max(0.5, orig_st.conductance);

        cw::DoorDef dam_door;
        dam_door.name = g.containers[static_cast<size_t>(orig_def.a)].name + "→D" + std::to_string(dam_seq_ + 1);
        dam_door.a = orig_def.a;
        dam_door.b = orig_def.b;
        dam_door.sill_m = next_sill;
        dam_door.conductance = base_cond;
        dam_door.two_way = orig_def.two_way;
        dam_door.feeds_waterfall = orig_def.feeds_waterfall;
        dam_door.waterfall_delay_s = orig_def.waterfall_delay_s;
        dam_door.erodible_boundary = true;
        dam_door.base_sill_m = base_sill;
        dam_door.max_conductance = std::max(base_cond * 3.0, base_cond + 25.0);
        dam_door.pressure_limit_head_m = next_sill + std::max(1.5, 0.85 * crest_raise_m);
        dam_door.erode_rate = 0.004;
        dam_door.collapse_wear_frac = 0.30;

        cw::ActionDef close_act;
        close_act.t_s = state_.t_s;
        close_act.kind = cw::ActionKind::SetDoorConductance;
        close_act.idx1 = target_door;
        close_act.value = 0.0;
        close_act.label = "土坝截流原断面 " + orig_def.name;
        if (!world_->apply_event_now(state_, close_act, r_error)) {
            return false;
        }

        const int32_t new_didx = static_cast<int32_t>(world_->graph().doors.size());
        auto mut = std::make_shared<cw::TopologyMutation>();
        mut->reuse_retired_slots = false;
        mut->add_doors.push_back(dam_door);

        cw::ActionDef add_act;
        add_act.t_s = state_.t_s;
        add_act.kind = cw::ActionKind::AddTopology;
        add_act.label = "筑造可冲刷土坝 " + dam_door.name;
        add_act.mutation = mut;
        if (!world_->apply_event_now(state_, add_act, r_error)) {
            // 理论上已通过参数构造保证成功；防御性恢复原导水率
            std::string rollback_err;
            cw::ActionDef reopen_act = close_act;
            reopen_act.value = orig_st.conductance;
            world_->apply_event_now(state_, reopen_act, rollback_err);
            return false;
        }

        active_dam_door_idx = new_didx;
        const int32_t wf_reach = (static_cast<size_t>(target_door) < topo_binding_.door_to_reach_id.size())
                ? topo_binding_.door_to_reach_id[static_cast<size_t>(target_door)]
                : -1;

        model_.graph.doors[static_cast<size_t>(target_door)].conductance = 0.0;
        model_.graph.doors.push_back(dam_door);
        model_.door_geom.push_back({false});
        topo_binding_.door_to_reach_id.push_back(wf_reach);

        if (auto spit = container_to_reach_span_.find(hit.container_idx);
                spit != container_to_reach_span_.end()) {
            topo_binding_.reach_spans[spit->second].downstream_door_idx = new_didx;
        }
        if (WaterBindingEntry *chan_wb = registry_.find_water_binding_mut(hit.entity_id)) {
            chan_wb->primary_door_idx = new_didx;
        }

        topo_log_.updated_doors.push_back({target_door, true, 0.0, false, 0.0});
        topo_log_.added_doors.push_back({dam_door, {false}, wf_reach, hit.container_idx});
    }

    ++dam_seq_;
    // 坝轴横向跨越河槽断面
    const double lx = -hit.tz;
    const double lz = hit.tx;
    const double half_span = std::max(3.0, 0.75 * hit.width_m);
    const double dam_thick = std::max(2.6, 0.45 * hit.width_m + crest_raise_m);

    const EntityId eid = registry_.create_entity(
            kRecipeEarthDam,
            scope_key_,
            hit.closest_x_m,
            hit.bed_y_m,
            hit.closest_z_m,
            half_span + dam_thick);
    registry_.set_water_binding({eid, hit.container_idx, active_dam_door_idx});
    registry_.set_terrain_edit({
        eid,
        hit.closest_x_m - lx * half_span,
        hit.closest_z_m - lz * half_span,
        hit.closest_x_m + lx * half_span,
        hit.closest_z_m + lz * half_span,
        hit.bed_y_m,
        dam_thick,
        std::max(0.8, hit.depth_m),
        true,
        crest_raise_m,
    });
    ++surface_topo_ver_;
    ++struct_topo_ver_;

    r_entity_id = eid;
    return true;
}

bool ContainerWaterIslandHost::execute_place_water_barrel(
        double x_m, double z_m,
        double ground_y_m,
        EntityId &r_entity_id,
        std::string &r_error) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    r_entity_id = kInvalidEntityId;

    if (!loaded_ || !world_) {
        r_error = "实岛容器水系尚未加载";
        return false;
    }
    if (!std::isfinite(x_m) || !std::isfinite(z_m) || !std::isfinite(ground_y_m)) {
        r_error = "放置木桶坐标包含非有限值";
        return false;
    }

    const RecipeDef &recipe = RecipeCatalog::instance().by_kind(EntityKind::WaterBarrel);
    const double cap_m3 = recipe.default_capacity_m3; // 0.25 m^3
    const double height_m = recipe.default_depth_m;   // 1.0 m
    const double catch_m2 = recipe.catch_area_m2;     // 0.5 m^2
    const double cross_area_m2 = cap_m3 / height_m;   // 0.25 m^2

    const int32_t new_cidx = static_cast<int32_t>(world_->graph().containers.size());
    cw::ContainerDef barrel_def;
    barrel_def.name = "B" + std::to_string(barrel_seq_ + 1);
    barrel_def.knots = {
        {0.0, ground_y_m, cross_area_m2, 0.0},
        {0.5 * cap_m3, ground_y_m + 0.5 * height_m, cross_area_m2, 0.0},
        {cap_m3, ground_y_m + height_m, cross_area_m2, 0.0},
    };
    barrel_def.rain_area_m2 = catch_m2;
    barrel_def.evap_factor = 1.0;
    barrel_def.seep_rate_ms = 0.0;
    barrel_def.seep_target = -1;
    barrel_def.rain_zone = 0;

    auto mut = std::make_shared<cw::TopologyMutation>();
    mut->reuse_retired_slots = false;
    mut->add_containers.push_back(barrel_def);

    cw::ActionDef act;
    act.t_s = state_.t_s;
    act.kind = cw::ActionKind::AddTopology;
    act.label = "放置露天接雨木桶 " + barrel_def.name;
    act.mutation = mut;

    if (!world_->apply_event_now(state_, act, r_error)) {
        return false;
    }

    ++barrel_seq_;
    const double outer_r = std::sqrt(catch_m2 / kPi);
    cw::ContainerGeomMeta geom;
    geom.x_m = x_m;
    geom.z_m = z_m;
    geom.has_segment = false;
    geom.x0_m = x_m;
    geom.z0_m = z_m;
    geom.x1_m = x_m;
    geom.z1_m = z_m;
    geom.width_m = 2.0 * outer_r;

    model_.graph.containers.push_back(barrel_def);
    model_.container_geom.push_back(geom);
    model_.init_volumes_m3.push_back(0.0);
    topo_log_.added_containers.push_back({barrel_def, geom});
    latest_barrel_container_idx_ = new_cidx;

    const EntityId eid = registry_.create_entity(
            kRecipeWaterBarrel, scope_key_, x_m, ground_y_m, z_m, std::max(0.5, outer_r));
    registry_.set_water_binding({eid, new_cidx, -1});
    registry_.set_portable({eid, false, catch_m2});
    ++struct_topo_ver_;

    r_entity_id = eid;
    return true;
}

bool ContainerWaterIslandHost::execute_tip_water_barrel(
        EntityId barrel_id,
        double &r_transferred_m3,
        std::string &r_error) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    r_transferred_m3 = 0.0;

    if (!loaded_ || !world_) {
        r_error = "实岛容器水系尚未加载";
        return false;
    }
    EntityKind kind = EntityKind::RiverSegment;
    if (!registry_.try_get_kind(barrel_id, kind) || kind != EntityKind::WaterBarrel) {
        r_error = "指定实体不是有效的露天接雨木桶: " + std::to_string(barrel_id);
        return false;
    }
    const TransformEntry *tr = registry_.find_transform(barrel_id);
    const WaterBindingEntry *wb = registry_.find_water_binding(barrel_id);
    if (!tr || !wb || wb->container_idx < 0 ||
            static_cast<size_t>(wb->container_idx) >= state_.volumes_m3.size()) {
        r_error = "木桶实体未绑定有效的容器槽位";
        return false;
    }

    const int32_t barrel_cidx = wb->container_idx;
    if (world_->graph().containers[static_cast<size_t>(barrel_cidx)].retired) {
        r_error = "木桶绑定容器已归档";
        return false;
    }

    const double total_before = cw::compute_total_stored_volume(state_) + state_.total_island_export_m3;
    const double res_before = cw::compute_mass_residual(state_, initial_volume_m3_);
    const double barrel_vol = state_.volumes_m3[static_cast<size_t>(barrel_cidx)];

    if (barrel_vol <= 0.0) {
        ++struct_topo_ver_;
        r_transferred_m3 = 0.0;
        return true;
    }

    // 检索最近河道或水渠容器（优先 256m 内，再扩展至全岛；若全岛无任何河渠则记入离岛外排总账）
    ChannelLookupHit hit;
    for (const double rad : {256.0, 2048.0, 32768.0}) {
        if (find_nearest_channel_internal_locked(tr->x_m, tr->z_m, rad, true, false, hit)) break;
    }
    if (!hit.found) {
        find_nearest_channel_internal_locked(tr->x_m, tr->z_m, 32768.0, false, false, hit);
    }

    cw::WorldState backup_state = state_;
    if (hit.found && hit.container_idx >= 0 && hit.container_idx != barrel_cidx) {
        cw::ActionDef act;
        act.t_s = state_.t_s;
        act.kind = cw::ActionKind::TransferVolume;
        act.idx1 = barrel_cidx;
        act.idx2 = hit.container_idx;
        act.value = barrel_vol;
        act.label = "倾倒木桶入 " + world_->graph().containers[static_cast<size_t>(hit.container_idx)].name;
        if (!world_->apply_event_now(state_, act, r_error)) {
            state_ = std::move(backup_state);
            return false;
        }
    } else {
        state_.volumes_m3[static_cast<size_t>(barrel_cidx)] = 0.0;
        state_.total_island_export_m3 += barrel_vol;
        state_.events.push_back({state_.t_s, cw::EventKind::ActionApplied, barrel_cidx, -1, barrel_vol, "倾倒木桶外排"});
    }

    const double total_after = cw::compute_total_stored_volume(state_) + state_.total_island_export_m3;
    const double res_after = cw::compute_mass_residual(state_, initial_volume_m3_);
    const double global_tol = std::max(1e-9, 1e-12 * std::max(std::abs(total_before), std::abs(total_after)));
    double local_err = 0.0;
    if (hit.found && hit.container_idx >= 0 && hit.container_idx != barrel_cidx) {
        const double pair_before = backup_state.volumes_m3[static_cast<size_t>(barrel_cidx)] +
                backup_state.volumes_m3[static_cast<size_t>(hit.container_idx)];
        const double pair_after = state_.volumes_m3[static_cast<size_t>(barrel_cidx)] +
                state_.volumes_m3[static_cast<size_t>(hit.container_idx)];
        local_err = std::abs(pair_after - pair_before);
        const double pair_tol = std::max(1e-9, 1e-12 * std::max(pair_before, pair_after));
        if (local_err > pair_tol) {
            state_ = std::move(backup_state);
            r_error = "倾倒木桶局部守恒复核失败";
            return false;
        }
    }
    if (std::abs(total_after - total_before) > global_tol || std::abs(res_after - res_before) > global_tol) {
        state_ = std::move(backup_state);
        r_error = "倾倒木桶全岛守恒复核失败";
        return false;
    }

    r_transferred_m3 = barrel_vol - state_.volumes_m3[static_cast<size_t>(barrel_cidx)];
    ++struct_topo_ver_;
    return true;
}

std::string ContainerWaterIslandHost::serialize_compose_payload_locked() const {
    wd::BinaryWriter w;
    w.reserve(512u + registry_.entity_count() * 96u);
    w.write_header(kComposeMagic, kComposeFormatVersion, 0u);

    w.str(spec_.dir_path, 4096u);
    w.u64(spec_.seed);
    w.i64(spec_.node);
    w.i32(spec_.island);
    w.i32(spec_.start_day);
    w.f64(spec_.start_seconds);
    w.str(spec_.config_sha1, 256u);
    w.str(spec_.island_sha1, 256u);

    w.f64(opts_.max_reach_segment_m);
    w.i32(opts_.min_cut_spacing_stations);
    w.i32(opts_.max_side_parcel_containers);
    w.f64(opts_.min_side_parcel_area_m2);
    w.i32(opts_.sim_years);
    w.f64(opts_.weather_seg_s);

    w.f64(state_.t_s);
    w.u64(cw::graph_schema_hash(world_->graph()));

    w.u32(static_cast<uint32_t>(topo_log_.added_containers.size()));
    for (const auto &ac : topo_log_.added_containers) {
        write_container_def(w, ac.def);
        write_container_geom(w, ac.geom);
    }

    w.u32(static_cast<uint32_t>(topo_log_.added_doors.size()));
    for (const auto &ad : topo_log_.added_doors) {
        write_door_def(w, ad.def);
        w.b8(ad.geom.is_bypass);
        w.i32(ad.waterfall_reach_id);
        w.i32(ad.replace_span_container_idx);
    }

    w.u32(static_cast<uint32_t>(topo_log_.updated_doors.size()));
    for (const auto &ud : topo_log_.updated_doors) {
        w.i32(ud.door_idx);
        w.b8(ud.update_conductance);
        w.f64(ud.conductance);
        w.b8(ud.update_sill);
        w.f64(ud.sill_m);
    }

    const std::string reg_bytes = registry_.serialize_bytes();
    w.bytes(reg_bytes);
    w.append_crc32();
    return w.take();
}

bool ContainerWaterIslandHost::replay_topology_log_on_model(
        const DynamicTopologyLog &log,
        cw::IslandContainerModel &r_model,
        MeshTopoBinding &r_topo,
        std::string &r_error) {
    for (const auto &ac : log.added_containers) {
        r_model.graph.containers.push_back(ac.def);
        r_model.container_geom.push_back(ac.geom);
        r_model.init_volumes_m3.push_back(0.0);
    }
    for (const auto &ad : log.added_doors) {
        const int32_t new_didx = static_cast<int32_t>(r_model.graph.doors.size());
        r_model.graph.doors.push_back(ad.def);
        r_model.door_geom.push_back(ad.geom);
        r_topo.door_to_reach_id.push_back(ad.waterfall_reach_id);
        if (ad.replace_span_container_idx >= 0) {
            for (auto &sp : r_topo.reach_spans) {
                if (sp.container_idx == ad.replace_span_container_idx) {
                    sp.downstream_door_idx = new_didx;
                    break;
                }
            }
        }
    }
    for (const auto &ud : log.updated_doors) {
        if (ud.door_idx < 0 || static_cast<size_t>(ud.door_idx) >= r_model.graph.doors.size()) {
            r_error = "world_compose 动态拓扑日志门索引越界";
            return false;
        }
        auto &dd = r_model.graph.doors[static_cast<size_t>(ud.door_idx)];
        if (ud.update_conductance) dd.conductance = ud.conductance;
        if (ud.update_sill) dd.sill_m = ud.sill_m;
    }
    if (!cw::validate_graph(r_model.graph, r_error)) {
        r_error = "重放 world_compose 动态拓扑后图校验失败: " + r_error;
        return false;
    }
    return true;
}

bool ContainerWaterIslandHost::save_snapshot_to_dir(const std::string &save_dir, std::string &r_error) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!loaded_ || !world_) {
        r_error = "实岛容器水系尚未加载，无法保存快照";
        return false;
    }
    if (save_dir.empty()) {
        r_error = "存档目录路径不能为空";
        return false;
    }

    const fs::path dir = fs::u8path(save_dir);
    std::unique_ptr<wd::WorldDataService> svc;
    std::error_code ec;
    if (fs::exists(dir / "manifest.json", ec)) {
        wd::OpenRecoveryReport rec;
        if (!wd::WorldDataService::open_world(dir, svc, rec, r_error)) {
            return false;
        }
    } else {
        if (!wd::WorldDataService::create_world(dir, build_world_manifest(spec_), svc, r_error)) {
            return false;
        }
    }

    const wd::SaveScope scope = wd::SaveScope::island(static_cast<int32_t>(spec_.node), spec_.island);
    const std::string compose_bytes = serialize_compose_payload_locked();
    const std::string dep_digest = cw::format_graph_dependency_digest(world_->base_graph_schema_hash());
    const auto settled_us = static_cast<wd::WorldTimeUs>(std::llround(state_.t_s * 1.0e6));

    class WorldComposeSaveOnlyModule final : public wd::IModuleSaveParticipant {
    public:
        WorldComposeSaveOnlyModule(wd::SaveScope s, std::string dep, wd::WorldTimeUs us, std::string bytes)
            : scope_(std::move(s)), dep_(std::move(dep)), us_(us), bytes_(std::move(bytes)) {}

        std::string module_id() const override { return "world_compose"; }
        std::string codec_id() const override { return "zzwc"; }
        uint32_t current_schema_version() const override { return kComposeFormatVersion; }

        bool collect_save_records(
                const wd::SaveContext &,
                std::vector<wd::ModuleRecordWrite> &r_writes,
                std::vector<wd::SaveScope> &,
                std::string &err) const override {
            if (bytes_.empty()) {
                err = "world_compose 快照载荷为空";
                return false;
            }
            wd::ModuleRecordWrite w;
            w.meta.module_id = module_id();
            w.meta.scope = scope_;
            w.meta.codec_id = codec_id();
            w.meta.schema_version = current_schema_version();
            w.meta.dependency_digest = dep_;
            w.meta.settled_at_us = us_;
            w.meta.disposition = wd::ModuleRecordDisposition::AuthoritativeSnapshot;
            w.raw_bytes = bytes_;
            r_writes.push_back(std::move(w));
            return true;
        }

        bool prepare_load(const wd::LoadContext &, const std::vector<wd::ModuleRecordView> &, std::string &err) override {
            err = "只写保存参与者不支持加载";
            return false;
        }
        void commit_loaded() noexcept override {}
        void abort_load() noexcept override {}

    private:
        wd::SaveScope scope_;
        std::string dep_;
        wd::WorldTimeUs us_ = 0;
        std::string bytes_;
    };

    BorrowingContainerWaterSaveModule water_mod(scope, *world_, state_);
    WorldComposeSaveOnlyModule compose_mod(scope, dep_digest, settled_us, compose_bytes);

    wd::WorldSaveCoordinator coord;
    if (!coord.register_participant(&water_mod, r_error) ||
            !coord.register_participant(&compose_mod, r_error)) {
        return false;
    }

    uint64_t new_rev = 0;
    return coord.save_all(*svc, "save_island_compose_snapshot", new_rev, r_error);
}

bool ContainerWaterIslandHost::load_snapshot_from_dir(const std::string &save_dir, std::string &r_error) {
    if (save_dir.empty()) {
        r_error = "读档目录路径不能为空";
        return false;
    }

    std::unique_ptr<wd::WorldDataService> svc;
    wd::OpenRecoveryReport rec;
    if (!wd::WorldDataService::open_world(fs::u8path(save_dir), svc, rec, r_error)) {
        return false;
    }

    struct StagedComposeData {
        bool valid = false;
        wd::SaveScope scope;
        cw::IslandPackageSpec spec;
        cw::IslandAdapterOptions opts;
        island_data::IslandPackage pkg;
        cw::IslandContainerModel base_model;
        cw::IslandContainerModel active_model;
        MeshTopoBinding topo_binding;
        DynamicTopologyLog topo_log;
        EntityRegistry registry;
        double sim_time_s = 0.0;
        uint64_t active_graph_hash = 0;
    };

    class WorldComposeWorldDataModule final : public wd::IModuleSaveParticipant {
    public:
        WorldComposeWorldDataModule(
                bool host_has_pkg,
                cw::IslandPackageSpec host_spec,
                island_data::IslandPackage host_pkg)
            : host_has_pkg_(host_has_pkg),
              host_spec_(std::move(host_spec)),
              host_pkg_(std::move(host_pkg)) {}

        std::string module_id() const override { return "world_compose"; }
        std::string codec_id() const override { return "zzwc"; }
        uint32_t current_schema_version() const override { return kComposeFormatVersion; }

        bool collect_save_records(
                const wd::SaveContext &,
                std::vector<wd::ModuleRecordWrite> &,
                std::vector<wd::SaveScope> &,
                std::string &) const override {
            return true;
        }

        bool prepare_load(
                const wd::LoadContext &,
                const std::vector<wd::ModuleRecordView> &p_records,
                std::string &err) override {
            abort_load();
            if (p_records.empty()) {
                err = "存档缺少 world_compose 模块记录";
                return false;
            }
            if (p_records.size() > 1u) {
                err = "单岛宿主暂不支持在同一存档内加载多个 world_compose 岛作用域";
                return false;
            }
            const auto &rv = p_records.front();

            wd::BinaryReader rd(rv.raw_bytes);
            if (!rd.verify_trailing_crc32(err)) {
                err = "world_compose 存档 CRC32 校验失败: " + err;
                return false;
            }
            wd::BinaryHeader hdr;
            if (!rd.read_header(kComposeMagic, hdr, err)) {
                err = "world_compose 存档魔数校验失败: " + err;
                return false;
            }
            if (hdr.format_version != kComposeFormatVersion) {
                err = "world_compose 存档格式版本不兼容: " + std::to_string(hdr.format_version);
                return false;
            }

            StagedComposeData cand;
            cand.scope = rv.meta.scope;
            if (!rd.str(cand.spec.dir_path, 4096u) ||
                    !rd.u64(cand.spec.seed) ||
                    !rd.i64(cand.spec.node) ||
                    !rd.i32(cand.spec.island) ||
                    !rd.i32(cand.spec.start_day) ||
                    !rd.f64_finite(cand.spec.start_seconds, err) ||
                    !rd.str(cand.spec.config_sha1, 256u) ||
                    !rd.str(cand.spec.island_sha1, 256u)) {
                if (err.empty()) err = "world_compose IslandPackageSpec 字段损坏";
                return false;
            }
            if (!rd.f64_finite(cand.opts.max_reach_segment_m, err) ||
                    !rd.i32(cand.opts.min_cut_spacing_stations) ||
                    !rd.i32(cand.opts.max_side_parcel_containers) ||
                    !rd.f64_finite(cand.opts.min_side_parcel_area_m2, err) ||
                    !rd.i32(cand.opts.sim_years) ||
                    !rd.f64_finite(cand.opts.weather_seg_s, err)) {
                if (err.empty()) err = "world_compose IslandAdapterOptions 字段损坏";
                return false;
            }
            if (!rd.f64_finite(cand.sim_time_s, err) || cand.sim_time_s < 0.0 ||
                    !rd.u64(cand.active_graph_hash)) {
                if (err.empty()) err = "world_compose 时间戳或拓扑指纹损坏";
                return false;
            }

            uint32_t n_ac = 0;
            if (!rd.u32(n_ac) || n_ac > kMaxTopoEntries) {
                err = "world_compose 新增容器日志数量非法";
                return false;
            }
            cand.topo_log.added_containers.resize(n_ac);
            for (uint32_t i = 0; i < n_ac; ++i) {
                if (!read_container_def(rd, cand.topo_log.added_containers[i].def, err) ||
                        !read_container_geom(rd, cand.topo_log.added_containers[i].geom, err)) {
                    return false;
                }
            }

            uint32_t n_ad = 0;
            if (!rd.u32(n_ad) || n_ad > kMaxTopoEntries) {
                err = "world_compose 新增门日志数量非法";
                return false;
            }
            cand.topo_log.added_doors.resize(n_ad);
            for (uint32_t i = 0; i < n_ad; ++i) {
                auto &ad = cand.topo_log.added_doors[i];
                if (!read_door_def(rd, ad.def, err) ||
                        !rd.b8(ad.geom.is_bypass) ||
                        !rd.i32(ad.waterfall_reach_id) ||
                        !rd.i32(ad.replace_span_container_idx)) {
                    if (err.empty()) err = "world_compose 新增门几何字段损坏";
                    return false;
                }
            }

            uint32_t n_ud = 0;
            if (!rd.u32(n_ud) || n_ud > kMaxTopoEntries) {
                err = "world_compose 更新门日志数量非法";
                return false;
            }
            cand.topo_log.updated_doors.resize(n_ud);
            for (uint32_t i = 0; i < n_ud; ++i) {
                auto &ud = cand.topo_log.updated_doors[i];
                if (!rd.i32(ud.door_idx) ||
                        !rd.b8(ud.update_conductance) ||
                        !rd.f64_finite(ud.conductance, err) ||
                        !rd.b8(ud.update_sill) ||
                        !rd.f64_finite(ud.sill_m, err)) {
                    if (err.empty()) err = "world_compose 更新门日志损坏";
                    return false;
                }
            }

            std::string reg_bytes;
            if (!rd.bytes(reg_bytes) || !rd.expect_eof(err)) {
                if (err.empty()) err = "world_compose EntityRegistry 字节块损坏";
                return false;
            }
            if (!cand.registry.deserialize_bytes(reg_bytes, err)) {
                return false;
            }

            // 优先复用宿主内存中已校验的同一实岛天然底片，否则按存档 spec 只读重建
            if (host_has_pkg_ &&
                    host_spec_.seed == cand.spec.seed &&
                    host_spec_.node == cand.spec.node &&
                    host_spec_.island == cand.spec.island &&
                    host_spec_.config_sha1 == cand.spec.config_sha1 &&
                    host_spec_.island_sha1 == cand.spec.island_sha1 &&
                    host_spec_.start_day == cand.spec.start_day &&
                    std::abs(host_spec_.start_seconds - cand.spec.start_seconds) <= 1e-9) {
                cand.pkg = host_pkg_;
            } else {
                if (cand.spec.dir_path.empty() && host_has_pkg_) {
                    cand.spec.dir_path = host_spec_.dir_path;
                }
                if (!cw::load_island_package_from_dir(cand.spec, cand.pkg, err)) {
                    return false;
                }
            }

            if (!cw::build_island_container_model(cand.pkg, cand.opts, cand.base_model, err)) {
                return false;
            }
            const std::string expected_dep = cw::format_graph_dependency_digest(
                    cw::graph_schema_hash(cand.base_model.graph));
            if (!rv.meta.dependency_digest.empty() && rv.meta.dependency_digest != expected_dep) {
                err = "world_compose 基准拓扑指纹与天然底片不匹配";
                return false;
            }

            cand.active_model = cand.base_model;
            cand.topo_binding = build_mesh_topo_binding(*cand.pkg.body, cand.base_model, cand.opts);
            if (!replay_topology_log_on_model(cand.topo_log, cand.active_model, cand.topo_binding, err)) {
                return false;
            }

            cand.valid = true;
            staging_ = std::move(cand);
            return true;
        }

        void commit_loaded() noexcept override {
            committed_ = std::move(staging_);
            staging_ = StagedComposeData{};
        }

        void abort_load() noexcept override {
            staging_ = StagedComposeData{};
        }

        const StagedComposeData &staged() const noexcept { return staging_; }
        StagedComposeData &committed() noexcept { return committed_; }

    private:
        bool host_has_pkg_ = false;
        cw::IslandPackageSpec host_spec_;
        island_data::IslandPackage host_pkg_;
        StagedComposeData staging_;
        StagedComposeData committed_;
    };

    bool snap_has_pkg = false;
    cw::IslandPackageSpec snap_spec;
    island_data::IslandPackage snap_pkg;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        snap_has_pkg = loaded_ && pkg_.body && pkg_.hydro;
        if (snap_has_pkg) {
            snap_spec = spec_;
            snap_pkg = pkg_;
        }
    }

    WorldComposeWorldDataModule compose_mod(snap_has_pkg, snap_spec, snap_pkg);
    cw::ContainerWaterSaveAdapter water_mod;
    water_mod.set_scope_factory([&compose_mod](
            const wd::SaveScope &scope,
            cw::GraphDef &r_base_graph,
            std::vector<double> &r_baseline_vols,
            std::string &err) {
        const auto &st = compose_mod.staged();
        if (!st.valid || !(st.scope == scope)) {
            err = "liquid_water 与 world_compose 作用域不一致";
            return false;
        }
        r_base_graph = st.base_model.graph;
        r_baseline_vols = st.base_model.init_volumes_m3;
        return true;
    });

    wd::WorldSaveCoordinator coord;
    if (!coord.register_participant(&compose_mod, r_error) ||
            !coord.register_participant(&water_mod, r_error)) {
        return false;
    }

    if (!coord.load_all(*svc, r_error)) {
        return false;
    }

    auto &cm = compose_mod.committed();
    if (!cm.valid) {
        r_error = "world_compose 未提交有效恢复数据";
        return false;
    }
    auto *wslot = water_mod.find_slot(cm.scope);
    if (!wslot || !wslot->world || !wslot->has_loaded_meta) {
        r_error = "存档缺少匹配的 liquid_water 模块记录";
        return false;
    }

    // 跨模块一致性最终核验（在改写宿主任何成员前完成，不满足则原子放弃）
    if (std::abs(wslot->live_state.t_s - cm.sim_time_s) > 1e-6) {
        r_error = "world_compose 与 liquid_water 存档模拟时刻不一致";
        return false;
    }
    const uint64_t water_active_hash = cw::graph_schema_hash(wslot->world->graph());
    const uint64_t replayed_hash = cw::graph_schema_hash(cm.active_model.graph);
    if (water_active_hash != replayed_hash || water_active_hash != cm.active_graph_hash) {
        r_error = "world_compose 重放拓扑指纹与 liquid_water 活动图不一致";
        return false;
    }

    for (const auto &wb : cm.registry.water_bindings().dense()) {
        if (wb.container_idx < -1 ||
                wb.container_idx >= static_cast<int32_t>(cm.active_model.graph.containers.size())) {
            r_error = "EntityRegistry WaterBindingEntry 容器下标超出活动图范围";
            return false;
        }
        if (wb.primary_door_idx < -1 ||
                wb.primary_door_idx >= static_cast<int32_t>(cm.active_model.graph.doors.size())) {
            r_error = "EntityRegistry WaterBindingEntry 门下标超出活动图范围";
            return false;
        }
    }

    // 将预构建天气序列重新注入恢复后的 ContainerWorld（保持后续 advance 天气供给完全等价）
    const std::string zzcw_bytes = wslot->world->save_state(wslot->live_state);
    auto full_world = cw::ContainerWorld::try_create(cm.base_model.graph, cm.base_model.weather, {}, r_error);
    if (!full_world) {
        return false;
    }
    cw::WorldState full_state;
    if (!full_world->load_snapshot(zzcw_bytes, full_state, r_error)) {
        return false;
    }

    double base_init_vol = 0.0;
    for (double v : cm.base_model.init_volumes_m3) base_init_vol += v;
    cw::WorldState base_init_state;
    double base_init_energy_mj = 0.0;
    {
        std::string tmp_err;
        auto base_w = cw::ContainerWorld::try_create(cm.base_model.graph, tmp_err);
        if (base_w && base_w->make_initial_state(cm.base_model.init_volumes_m3, base_init_state, tmp_err)) {
            base_init_energy_mj = base_w->total_potential_energy_j(base_init_state) * 1e-6;
        }
    }

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        spec_ = std::move(cm.spec);
        opts_ = cm.opts;
        pkg_ = std::move(cm.pkg);
        model_ = std::move(cm.active_model);
        world_ = std::move(full_world);
        state_ = std::move(full_state);
        registry_ = std::move(cm.registry);
        topo_binding_ = std::move(cm.topo_binding);
        topo_log_ = std::move(cm.topo_log);
        scope_key_ = cm.scope.canonical_key();
        initial_volume_m3_ = base_init_vol;
        initial_energy_mj_ = base_init_energy_mj;
        canal_seq_ = 0;
        dam_seq_ = 0;
        barrel_seq_ = 0;
        loaded_ = true;
        ++surface_topo_ver_;
        ++canal_topo_ver_;
        ++struct_topo_ver_;
        reset_mesh_sync_cache_locked();

        rebuild_fast_lookup_locked();
        select_sample_station_locked();
    }
    return true;
}

void ContainerWaterIslandHost::reset_mesh_sync_cache_locked() noexcept {
    synced_surface_topo_ver_ = 0;
    synced_canal_topo_ver_ = 0;
    synced_struct_topo_ver_ = 0;
    synced_surface_heads_m_.clear();
    synced_canal_vols_m3_.clear();
    synced_fall_flows_m3s_.clear();
    synced_struct_sig_.clear();
}

void ContainerWaterIslandHost::collect_surface_heads_locked(std::vector<double> &r_heads) const {
    r_heads.clear();
    if (!loaded_ || !world_) return;
    const auto &g = world_->graph();
    r_heads.reserve(topo_binding_.reach_spans.size() + topo_binding_.lake_containers.size());

    auto eval_cid_head = [&](int32_t cid) -> double {
        if (cid < 0 || static_cast<size_t>(cid) >= g.containers.size() ||
                static_cast<size_t>(cid) >= state_.volumes_m3.size()) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        const auto &cd = g.containers[static_cast<size_t>(cid)];
        if (cd.retired || cd.knots.empty()) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        const double vol = state_.volumes_m3[static_cast<size_t>(cid)];
        const double head = world_->head_m(state_, cid);
        const double bed = cd.knots.front().head_m;
        if (vol <= 1e-6 || (head - bed) <= 1e-4) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        return head;
    };

    for (const auto &sp : topo_binding_.reach_spans) {
        r_heads.push_back(eval_cid_head(sp.container_idx));
    }
    for (int32_t lcid : topo_binding_.lake_containers) {
        r_heads.push_back(eval_cid_head(lcid));
    }
}

void ContainerWaterIslandHost::collect_canal_vols_locked(std::vector<double> &r_vols) const {
    r_vols.clear();
    if (!loaded_ || !world_) return;
    const auto &g = world_->graph();
    for (const auto &tr : registry_.transforms().dense()) {
        EntityKind kind = EntityKind::RiverSegment;
        if (!registry_.try_get_kind(tr.entity_id, kind) || kind != EntityKind::ExcavatedCanal) continue;
        const WaterBindingEntry *wb = registry_.find_water_binding(tr.entity_id);
        double vol = 0.0;
        if (wb && wb->container_idx >= 0 &&
                static_cast<size_t>(wb->container_idx) < g.containers.size() &&
                static_cast<size_t>(wb->container_idx) < state_.volumes_m3.size() &&
                !g.containers[static_cast<size_t>(wb->container_idx)].retired) {
            vol = state_.volumes_m3[static_cast<size_t>(wb->container_idx)];
        }
        r_vols.push_back(vol);
    }
}

void ContainerWaterIslandHost::collect_fall_flows_locked(std::vector<SyncedFallFlow> &r_falls) const {
    r_falls.clear();
    if (!loaded_ || !world_) return;
    const auto &g = world_->graph();
    for (size_t e = 0; e < g.doors.size(); ++e) {
        const auto &dd = g.doors[e];
        if (!dd.feeds_waterfall || dd.retired) continue;
        const double q_now = std::max(0.0, world_->door_flow_rate_m3s(state_, static_cast<int32_t>(e)));
        const double inflight = (e < state_.waterfall_inflight_m3.size()) ? state_.waterfall_inflight_m3[e] : 0.0;
        if (!(q_now > 1e-4 || inflight > 1e-6)) continue;
        const double q_eff = std::max(q_now, inflight / std::max(1.0, dd.waterfall_delay_s));
        r_falls.push_back({static_cast<int32_t>(e), q_eff, inflight});
    }
}

void ContainerWaterIslandHost::collect_struct_sig_locked(std::vector<SyncedStructureSig> &r_sigs) const {
    r_sigs.clear();
    if (!loaded_ || !world_) return;
    const auto &g = world_->graph();
    for (const auto &tr : registry_.transforms().dense()) {
        EntityKind kind = EntityKind::RiverSegment;
        if (!registry_.try_get_kind(tr.entity_id, kind)) continue;
        if (kind == EntityKind::EarthDam) {
            const WaterBindingEntry *wb = registry_.find_water_binding(tr.entity_id);
            double sill_m = tr.y_m;
            double breached = 0.0;
            if (wb && wb->primary_door_idx >= 0 &&
                    static_cast<size_t>(wb->primary_door_idx) < state_.doors.size()) {
                const auto &ds = state_.doors[static_cast<size_t>(wb->primary_door_idx)];
                sill_m = ds.sill_m;
                breached = ds.breached ? 1.0 : 0.0;
            }
            r_sigs.push_back({tr.entity_id, kind, sill_m, breached});
        } else if (kind == EntityKind::WaterBarrel) {
            const WaterBindingEntry *wb = registry_.find_water_binding(tr.entity_id);
            double vol = 0.0;
            double head = tr.y_m;
            if (wb && wb->container_idx >= 0 &&
                    static_cast<size_t>(wb->container_idx) < g.containers.size() &&
                    static_cast<size_t>(wb->container_idx) < state_.volumes_m3.size() &&
                    !g.containers[static_cast<size_t>(wb->container_idx)].retired) {
                vol = state_.volumes_m3[static_cast<size_t>(wb->container_idx)];
                head = world_->head_m(state_, wb->container_idx);
            }
            r_sigs.push_back({tr.entity_id, kind, vol, head});
        }
    }
}

void ContainerWaterIslandHost::sync_static_surface_cache_locked() const {
    collect_surface_heads_locked(synced_surface_heads_m_);
    synced_surface_topo_ver_ = surface_topo_ver_;
}

void ContainerWaterIslandHost::sync_dynamic_overlay_cache_locked() const {
    collect_canal_vols_locked(synced_canal_vols_m3_);
    collect_fall_flows_locked(synced_fall_flows_m3s_);
    collect_struct_sig_locked(synced_struct_sig_);
    synced_canal_topo_ver_ = canal_topo_ver_;
    synced_struct_topo_ver_ = struct_topo_ver_;
}

MeshDirtyFlags ContainerWaterIslandHost::check_mesh_dirty(
        double surface_head_tol_m,
        double fall_rel_tol,
        double dyn_vol_tol_m3) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    MeshDirtyFlags flags;
    if (!loaded_ || !world_ || !pkg_.body) {
        return flags;
    }

    const double head_tol = std::max(0.0, std::isfinite(surface_head_tol_m) ? surface_head_tol_m : 0.02);
    const double rel_tol = std::max(0.0, std::isfinite(fall_rel_tol) ? fall_rel_tol : 0.08);
    const double vol_tol = std::max(0.0, std::isfinite(dyn_vol_tol_m3) ? dyn_vol_tol_m3 : 0.001);

    // 1. 静态河湖大水面水位与拓扑检查
    std::vector<double> cur_heads;
    collect_surface_heads_locked(cur_heads);
    if (synced_surface_topo_ver_ != surface_topo_ver_ ||
            cur_heads.size() != synced_surface_heads_m_.size()) {
        flags.surface_changed = true;
    }
    const size_t common_heads = std::min(cur_heads.size(), synced_surface_heads_m_.size());
    const auto &g = world_->graph();
    for (size_t i = 0; i < common_heads; ++i) {
        const double cur_h = cur_heads[i];
        const double prev_h = synced_surface_heads_m_[i];
        const bool cur_dry = std::isnan(cur_h);
        const bool prev_dry = std::isnan(prev_h);
        if (cur_dry && prev_dry) {
            continue;
        }
        if (cur_dry != prev_dry) {
            flags.surface_changed = true;
            int32_t cid = -1;
            if (i < topo_binding_.reach_spans.size()) {
                cid = topo_binding_.reach_spans[i].container_idx;
            } else {
                const size_t li = i - topo_binding_.reach_spans.size();
                if (li < topo_binding_.lake_containers.size()) {
                    cid = topo_binding_.lake_containers[li];
                }
            }
            double bed = 0.0;
            if (cid >= 0 && static_cast<size_t>(cid) < g.containers.size() &&
                    !g.containers[static_cast<size_t>(cid)].knots.empty()) {
                bed = g.containers[static_cast<size_t>(cid)].knots.front().head_m;
            }
            const double wet_h = cur_dry ? prev_h : cur_h;
            flags.max_head_delta_m = std::max(flags.max_head_delta_m, std::max(0.0, wet_h - bed));
        } else {
            const double dh = std::abs(cur_h - prev_h);
            flags.max_head_delta_m = std::max(flags.max_head_delta_m, dh);
            if (dh >= head_tol) {
                flags.surface_changed = true;
            }
        }
    }

    // 2. 动态水渠检查
    std::vector<double> cur_canals;
    collect_canal_vols_locked(cur_canals);
    if (synced_canal_topo_ver_ != canal_topo_ver_ ||
            cur_canals.size() != synced_canal_vols_m3_.size()) {
        flags.dynamic_changed = true;
    } else {
        for (size_t i = 0; i < cur_canals.size(); ++i) {
            const bool cur_wet = (cur_canals[i] > 1e-6);
            const bool prev_wet = (synced_canal_vols_m3_[i] > 1e-6);
            if (cur_wet != prev_wet ||
                    std::abs(cur_canals[i] - synced_canal_vols_m3_[i]) >= vol_tol) {
                flags.dynamic_changed = true;
                break;
            }
        }
    }

    // 3. 活跃悬崖瀑布检查
    std::vector<SyncedFallFlow> cur_falls;
    collect_fall_flows_locked(cur_falls);
    if (cur_falls.size() != synced_fall_flows_m3s_.size()) {
        flags.waterfall_changed = true;
    } else {
        for (size_t i = 0; i < cur_falls.size(); ++i) {
            if (cur_falls[i].door_idx != synced_fall_flows_m3s_[i].door_idx) {
                flags.waterfall_changed = true;
                break;
            }
            const double max_q = std::max({
                1e-4,
                cur_falls[i].eff_flow_m3s,
                synced_fall_flows_m3s_[i].eff_flow_m3s,
            });
            const double rel_q = std::abs(cur_falls[i].eff_flow_m3s - synced_fall_flows_m3s_[i].eff_flow_m3s) / max_q;
            const double max_inf = std::max(cur_falls[i].inflight_m3, synced_fall_flows_m3s_[i].inflight_m3);
            const double rel_inf = (max_inf > 1e-3)
                    ? (std::abs(cur_falls[i].inflight_m3 - synced_fall_flows_m3s_[i].inflight_m3) / max_inf)
                    : 0.0;
            if (rel_q >= rel_tol || rel_inf >= rel_tol) {
                flags.waterfall_changed = true;
                break;
            }
        }
    }

    // 4. 土坝与露天接雨木桶状态检查
    std::vector<SyncedStructureSig> cur_structs;
    collect_struct_sig_locked(cur_structs);
    if (synced_struct_topo_ver_ != struct_topo_ver_ ||
            cur_structs.size() != synced_struct_sig_.size()) {
        flags.structures_changed = true;
    } else {
        const double barrel_vol_tol = std::min(vol_tol, 1e-4);
        for (size_t i = 0; i < cur_structs.size(); ++i) {
            const auto &cs = cur_structs[i];
            const auto &ps = synced_struct_sig_[i];
            if (cs.entity_id != ps.entity_id || cs.kind != ps.kind) {
                flags.structures_changed = true;
                break;
            }
            if (cs.kind == EntityKind::EarthDam) {
                if (std::abs(cs.value_a - ps.value_a) >= 0.005 || cs.value_b != ps.value_b) {
                    flags.structures_changed = true;
                    break;
                }
            } else if (cs.kind == EntityKind::WaterBarrel) {
                const bool cur_wet = (cs.value_a > 1e-6);
                const bool prev_wet = (ps.value_a > 1e-6);
                if (cur_wet != prev_wet ||
                        std::abs(cs.value_a - ps.value_a) >= barrel_vol_tol ||
                        std::abs(cs.value_b - ps.value_b) >= 0.002) {
                    flags.structures_changed = true;
                    break;
                }
            }
        }
    }

    return flags;
}

bool ContainerWaterIslandHost::export_water_moment_state(
        isl::WaterMomentState &r_out,
        double &r_calendar_day) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!loaded_ || !world_ || !pkg_.body) {
        return false;
    }

    const auto &g = world_->graph();
    const auto &body = *pkg_.body;
    const size_t n_cont = g.containers.size();
    const size_t n_doors = g.doors.size();
    if (state_.volumes_m3.size() != n_cont || state_.doors.size() != n_doors) {
        return false;
    }

    r_calendar_day = static_cast<double>(model_.opening_day) +
            (model_.opening_seconds + state_.t_s) / 86400.0;
    const int day = static_cast<int>(std::floor(r_calendar_day));
    const double sec = (r_calendar_day - static_cast<double>(day)) * 86400.0;

    // 1. O(E) 一次性汇总全部非退休、非旁路、非侧向干滩接触门的实时入流/出流
    std::vector<double> door_q(n_doors, 0.0);
    std::vector<double> c_q_in(n_cont, 0.0);
    std::vector<double> c_q_out(n_cont, 0.0);
    std::vector<uint8_t> c_has_out_door(n_cont, 0u);

    auto is_side_parcel_cid = [&](int32_t cid) noexcept -> bool {
        return cid >= 0 && static_cast<size_t>(cid) < n_cont &&
                g.containers[static_cast<size_t>(cid)].name.rfind("P-", 0) == 0;
    };

    for (size_t e = 0; e < n_doors; ++e) {
        const auto &dd = g.doors[e];
        if (dd.retired) continue;
        if (e < model_.door_geom.size() && model_.door_geom[e].is_bypass) continue;

        const double q = world_->door_flow_rate_m3s(state_, static_cast<int32_t>(e));
        door_q[e] = std::isfinite(q) ? q : 0.0;

        if (dd.a >= 0 && static_cast<size_t>(dd.a) < n_cont && !is_side_parcel_cid(dd.b)) {
            c_has_out_door[static_cast<size_t>(dd.a)] = 1u;
            if (door_q[e] > 0.0) {
                c_q_out[static_cast<size_t>(dd.a)] += door_q[e];
            } else if (dd.two_way && door_q[e] < 0.0) {
                c_q_in[static_cast<size_t>(dd.a)] += (-door_q[e]);
            }
        }
        if (dd.b >= 0 && static_cast<size_t>(dd.b) < n_cont && !is_side_parcel_cid(dd.a)) {
            if (door_q[e] > 0.0) {
                c_q_in[static_cast<size_t>(dd.b)] += door_q[e];
            } else if (dd.two_way && door_q[e] < 0.0) {
                c_has_out_door[static_cast<size_t>(dd.b)] = 1u;
                c_q_out[static_cast<size_t>(dd.b)] += (-door_q[e]);
            }
        }
    }

    auto eval_q_eff = [&](int32_t cidx, int32_t primary_door_idx) noexcept -> double {
        if (cidx < 0 || static_cast<size_t>(cidx) >= n_cont ||
                g.containers[static_cast<size_t>(cidx)].retired) {
            return 0.0;
        }
        const double q_in = c_q_in[static_cast<size_t>(cidx)];
        const double q_out = c_q_out[static_cast<size_t>(cidx)];
        const bool has_out = c_has_out_door[static_cast<size_t>(cidx)] != 0u;
        if (primary_door_idx >= 0 && static_cast<size_t>(primary_door_idx) < n_doors) {
            const auto &pd_def = g.doors[static_cast<size_t>(primary_door_idx)];
            const auto &pd_st = state_.doors[static_cast<size_t>(primary_door_idx)];
            const bool door_blocked = pd_def.retired ||
                    (pd_st.conductance <= 1e-3) ||
                    (pd_def.erodible_boundary && q_out <= 1e-4);
            if (door_blocked && q_out <= 1e-4) {
                return std::max(0.0, q_out);
            }
        } else if (!has_out && q_out <= 1e-4) {
            return std::max(0.0, q_out);
        }
        if (q_out > 1e-4 && q_in > 1e-4) {
            return 0.5 * (q_in + q_out);
        }
        return std::max(q_in, q_out);
    };

    // 2. 查询当前时刻天气切片（支持超过 10 历年 horizon_s 的周期无缝环绕）并映射表土饱和度 [0.28, 0.72]
    std::vector<double> cur_rain_rates_ms;
    if (!model_.weather.empty()) {
        const double horizon_s = model_.weather.back().t1_s;
        double probe_t = std::max(0.0, state_.t_s);
        if (horizon_s > 0.0 && probe_t >= horizon_s) {
            probe_t = std::fmod(probe_t, horizon_s);
        }
        auto it = std::upper_bound(model_.weather.begin(), model_.weather.end(), probe_t,
                [](double t, const cw::WeatherSegment &seg) { return t < seg.t1_s; });
        if (it == model_.weather.end()) {
            it = model_.weather.end() - 1;
        }
        if (probe_t >= it->t0_s - 1e-9 && probe_t <= it->t1_s + 1e-9) {
            cur_rain_rates_ms = it->rain_rates_ms;
        }
    }
    const double rain_ms = (!cur_rain_rates_ms.empty() && std::isfinite(cur_rain_rates_ms[0]))
            ? std::max(0.0, cur_rain_rates_ms[0])
            : 0.0;
    const double yield_ms = (cur_rain_rates_ms.size() > 1u && std::isfinite(cur_rain_rates_ms[1]))
            ? std::max(0.0, cur_rain_rates_ms[1])
            : rain_ms;
    const double rain_mm_day = rain_ms * 86400.0 * 1000.0;
    const double yield_mm_day = yield_ms * 86400.0 * 1000.0;
    const double rain_norm = 1.0 - std::exp(-rain_mm_day / 18.0);
    const double yield_norm = std::clamp(yield_mm_day / 12.0, 0.0, 1.0);
    const double topsoil_sat = std::clamp(0.28 + 0.34 * rain_norm + 0.10 * yield_norm, 0.28, 0.72);

    // 3. 湖泊数组 (L0..L{L-1})：水位与纯容器 head_m 严格相等
    const size_t n_lakes = body.lakes.size();
    std::vector<double> lake_stage_m(n_lakes, 0.0);
    std::vector<double> lake_volume_m3(n_lakes, 0.0);
    std::vector<double> lake_area_m2(n_lakes, 0.0);
    std::vector<double> lake_outflow_m3s(n_lakes, 0.0);

    for (size_t l = 0; l < n_lakes; ++l) {
        const int32_t cidx = (l < topo_binding_.lake_containers.size())
                ? topo_binding_.lake_containers[l]
                : -1;
        if (cidx < 0 || static_cast<size_t>(cidx) >= n_cont ||
                g.containers[static_cast<size_t>(cidx)].retired) {
            lake_stage_m[l] = body.lakes[l].floor_m;
            continue;
        }
        const auto &cdef = g.containers[static_cast<size_t>(cidx)];
        const double vol = std::max(0.0, state_.volumes_m3[static_cast<size_t>(cidx)]);
        lake_stage_m[l] = world_->head_m(state_, cidx);
        lake_volume_m3[l] = vol;
        lake_area_m2[l] = (vol > 1e-6) ? container_area_at_volume(cdef, vol) : 0.0;
        lake_outflow_m3s[l] = std::max(0.0, c_q_out[static_cast<size_t>(cidx)]);
    }

    // 4. 收集活跃夯土拦河坝（EarthDam）所在的 (reach_id, station_idx) 与完好度
    struct ActiveDamInfo {
        int32_t reach_id = -1;
        int32_t station_idx = -1;
        int32_t container_idx = -1;
        double intact_01 = 1.0;
        double gate_sill_m = -1.0e9;
        double crest_raise_m = 0.0;
        double edit_bed_y_m = 0.0;
        double edit_depth_m = 0.0;
        bool has_edit = false;
    };
    std::vector<ActiveDamInfo> active_dams;
    std::unordered_map<int32_t, int32_t> dam_station_by_container;

    for (const auto &tr : registry_.transforms().dense()) {
        EntityKind kind = EntityKind::RiverSegment;
        if (!registry_.try_get_kind(tr.entity_id, kind) || kind != EntityKind::EarthDam) continue;
        const WaterBindingEntry *wb = registry_.find_water_binding(tr.entity_id);
        const TerrainEditEntry *edit = registry_.find_terrain_edit(tr.entity_id);
        if (!wb || wb->container_idx < 0 || static_cast<size_t>(wb->container_idx) >= n_cont) continue;
        if (wb->primary_door_idx < 0 || static_cast<size_t>(wb->primary_door_idx) >= n_doors) continue;

        const auto &dd = g.doors[static_cast<size_t>(wb->primary_door_idx)];
        const auto &ds = state_.doors[static_cast<size_t>(wb->primary_door_idx)];
        if (dd.retired || ds.breached) continue;

        double intact_01 = 1.0;
        if (dd.erodible_boundary && ds.init_sill_m > dd.base_sill_m + 1e-4) {
            intact_01 = std::clamp(
                    (ds.sill_m - dd.base_sill_m) / (ds.init_sill_m - dd.base_sill_m),
                    0.0,
                    1.0);
        }
        if (intact_01 <= 1e-3) continue;

        const auto spit = container_to_reach_span_.find(wb->container_idx);
        if (spit == container_to_reach_span_.end() || spit->second >= topo_binding_.reach_spans.size()) {
            continue;
        }
        const auto &sp = topo_binding_.reach_spans[spit->second];
        if (sp.record_id < 0 || static_cast<size_t>(sp.record_id) >= body.reaches.size()) continue;
        const auto &rc = body.reaches[static_cast<size_t>(sp.record_id)];
        if (rc.stations.empty()) continue;

        const int32_t ns = static_cast<int32_t>(rc.stations.size());
        const int32_t i0 = std::clamp<int32_t>(sp.st_lo, 0, ns - 1);
        const int32_t i1 = std::clamp<int32_t>(sp.st_hi, i0, ns - 1);
        const double dam_x = edit ? (0.5 * (edit->x0_m + edit->x1_m)) : tr.x_m;
        const double dam_z = edit ? (0.5 * (edit->z0_m + edit->z1_m)) : tr.z_m;

        int32_t best_st = i0;
        double best_d2 = std::numeric_limits<double>::infinity();
        for (int32_t j = i0; j <= i1; ++j) {
            const double dx = rc.stations[static_cast<size_t>(j)].x - dam_x;
            const double dz = rc.stations[static_cast<size_t>(j)].z - dam_z;
            const double d2 = dx * dx + dz * dz;
            if (d2 < best_d2) {
                best_d2 = d2;
                best_st = j;
            }
        }

        ActiveDamInfo info;
        info.reach_id = sp.record_id;
        info.station_idx = best_st;
        info.container_idx = wb->container_idx;
        info.intact_01 = intact_01;
        info.gate_sill_m = ds.sill_m;
        info.crest_raise_m = (edit && edit->crest_raise_m > 0.0)
                ? edit->crest_raise_m
                : std::max(0.35, ds.init_sill_m - dd.base_sill_m);
        if (edit) {
            info.has_edit = true;
            info.edit_bed_y_m = edit->bed_y_m;
            info.edit_depth_m = std::max(0.0, edit->depth_m);
        }
        active_dams.push_back(info);

        auto dit = dam_station_by_container.find(wb->container_idx);
        if (dit == dam_station_by_container.end() || best_st < dit->second) {
            dam_station_by_container[wb->container_idx] = best_st;
        }
    }

    // 5. 河道流量数组 (reach_flow_m3s[r][i])：按 seg_idx 升序沿弧长平滑插值，末段外流门与 natural_falls 精确对齐
    const size_t n_reaches = body.reaches.size();
    std::vector<std::vector<double>> reach_flow_m3s(n_reaches);
    std::vector<std::vector<size_t>> spans_by_reach(n_reaches);

    for (size_t si = 0; si < topo_binding_.reach_spans.size(); ++si) {
        const int32_t rid = topo_binding_.reach_spans[si].record_id;
        if (rid >= 0 && static_cast<size_t>(rid) < n_reaches) {
            spans_by_reach[static_cast<size_t>(rid)].push_back(si);
        }
    }

    for (size_t r = 0; r < n_reaches; ++r) {
        const auto &rc = body.reaches[r];
        const size_t ns = rc.stations.size();
        reach_flow_m3s[r].assign(ns, 0.0);
        if (ns == 0) continue;

        auto &sp_indices = spans_by_reach[r];
        if (sp_indices.size() > 1u) {
            std::sort(sp_indices.begin(), sp_indices.end(), [&](size_t a, size_t b) {
                return topo_binding_.reach_spans[a].seg_idx < topo_binding_.reach_spans[b].seg_idx;
            });
        }

        double prev_q_out = 0.0;
        int32_t max_covered_hi = -1;

        for (size_t si : sp_indices) {
            const auto &sp = topo_binding_.reach_spans[si];
            const int32_t i0 = std::clamp<int32_t>(sp.st_lo, 0, static_cast<int32_t>(ns) - 1);
            const int32_t i1 = std::clamp<int32_t>(sp.st_hi, i0, static_cast<int32_t>(ns) - 1);
            max_covered_hi = std::max(max_covered_hi, i1);

            const int32_t cidx = sp.container_idx;
            if (cidx < 0 || static_cast<size_t>(cidx) >= n_cont ||
                    g.containers[static_cast<size_t>(cidx)].retired) {
                for (int32_t j = i0; j <= i1; ++j) {
                    reach_flow_m3s[r][static_cast<size_t>(j)] = 0.0;
                }
                prev_q_out = 0.0;
                continue;
            }

            const double vol = state_.volumes_m3[static_cast<size_t>(cidx)];
            if (vol <= 1e-6) {
                for (int32_t j = i0; j <= i1; ++j) {
                    reach_flow_m3s[r][static_cast<size_t>(j)] = 0.0;
                }
                prev_q_out = 0.0;
                continue;
            }

            const double q_in = c_q_in[static_cast<size_t>(cidx)];
            double q_out = c_q_out[static_cast<size_t>(cidx)];
            const int32_t pdoor = sp.downstream_door_idx;

            bool door_blocked = false;
            if (pdoor >= 0 && static_cast<size_t>(pdoor) < n_doors) {
                const auto &pd_def = g.doors[static_cast<size_t>(pdoor)];
                const auto &pd_st = state_.doors[static_cast<size_t>(pdoor)];
                door_blocked = pd_def.retired ||
                        (pd_st.conductance <= 1e-3) ||
                        (pd_def.erodible_boundary && q_out <= 1e-4);
            }
            if (door_blocked && q_out <= 1e-4) {
                q_out = 0.0;
            }

            const double q_eff = eval_q_eff(cidx, pdoor);
            double q_start = (sp.seg_idx == 0) ? q_in : (0.5 * (prev_q_out + q_in));
            if (q_in <= 1e-4) {
                q_start = q_eff;
                if (door_blocked && q_start <= 1e-4) {
                    const auto &cd = g.containers[static_cast<size_t>(cidx)];
                    const double r_zone = (cd.rain_zone >= 0 &&
                            static_cast<size_t>(cd.rain_zone) < cur_rain_rates_ms.size())
                            ? cur_rain_rates_ms[static_cast<size_t>(cd.rain_zone)]
                            : 0.0;
                    const double q_supply = std::max(0.0, r_zone * cd.rain_area_m2 +
                            world_->point_source_m3s(state_, cidx));
                    const double head_now = world_->head_m(state_, cidx);
                    const double bed_now = cd.knots.empty() ? head_now : cd.knots.front().head_m;
                    if (q_supply > 1e-4) {
                        q_start = q_supply;
                    } else if (head_now > bed_now + 1e-3) {
                        q_start = 1e-3;
                    }
                }
            }

            double q_end = 0.0;
            if (rc.exits_island() && sp.seg_idx == sp.seg_count - 1) {
                if (pdoor >= 0 && static_cast<size_t>(pdoor) < n_doors &&
                        !g.doors[static_cast<size_t>(pdoor)].retired) {
                    q_end = std::max(0.0, door_q[static_cast<size_t>(pdoor)]);
                } else {
                    q_end = std::max(0.0, q_out);
                }
            } else if (door_blocked && q_out <= 1e-4) {
                q_end = 0.0;
            } else {
                q_end = (q_out > 1e-4) ? q_out : q_eff;
            }

            const auto dit = dam_station_by_container.find(cidx);
            if (door_blocked && q_out <= 1e-4 && dit != dam_station_by_container.end() &&
                    dit->second >= i0 && dit->second <= i1) {
                const int32_t dam_st = dit->second;
                const double clean_up_q = (std::isfinite(q_start) && q_start > 0.0) ? q_start : 0.0;
                for (int32_t j = i0; j <= dam_st; ++j) {
                    reach_flow_m3s[r][static_cast<size_t>(j)] = clean_up_q;
                }
                for (int32_t j = dam_st + 1; j <= i1; ++j) {
                    reach_flow_m3s[r][static_cast<size_t>(j)] = 0.0;
                }
            } else {
                const double s0 = rc.stations[static_cast<size_t>(i0)].s_m;
                const double s_span = rc.stations[static_cast<size_t>(i1)].s_m - s0;
                for (int32_t j = i0; j <= i1; ++j) {
                    const double u = (s_span > 1e-6)
                            ? std::clamp((rc.stations[static_cast<size_t>(j)].s_m - s0) / s_span, 0.0, 1.0)
                            : 1.0;
                    const double q_interp = (1.0 - u) * q_start + u * q_end;
                    reach_flow_m3s[r][static_cast<size_t>(j)] =
                            (std::isfinite(q_interp) && q_interp > 0.0) ? q_interp : 0.0;
                }
            }

            prev_q_out = q_out;
        }

        if (max_covered_hi >= 0 && static_cast<size_t>(max_covered_hi + 1) < ns) {
            const double tail_q = reach_flow_m3s[r][static_cast<size_t>(max_covered_hi)];
            for (size_t j = static_cast<size_t>(max_covered_hi + 1); j < ns; ++j) {
                reach_flow_m3s[r][j] = tail_q;
            }
        }
    }

    // 6. 将活跃土坝映射为 HydraulicNodeOverride（结合当地河床/水深与完好度 intact_01 计算控制槛高程）
    std::vector<isl::HydraulicNodeOverride> overrides;
    overrides.reserve(active_dams.size());
    for (const auto &dam : active_dams) {
        const auto &rc = body.reaches[static_cast<size_t>(dam.reach_id)];
        const auto &st = rc.stations[static_cast<size_t>(dam.station_idx)];
        const double q_st = reach_flow_m3s[static_cast<size_t>(dam.reach_id)][static_cast<size_t>(dam.station_idx)];

        const double local_bed_y = dam.has_edit ? std::max(st.z_thalweg, dam.edit_bed_y_m) : st.z_thalweg;
        const double q_bf = std::max(0.05, st.q_bf_m3s);
        const double q_ratio = std::max(0.0, q_st) / q_bf;
        const double pool_excess = std::max(0.0, st.d_max_m - st.d_bf_m);
        const double d_norm = (q_ratio <= 1.0)
                ? (st.d_bf_m * std::pow(q_ratio, 0.432) + pool_excess)
                : (st.d_max_m + 0.52 * st.d_bf_m * (std::pow(q_ratio, 0.60) - 1.0));
        const double sill_b = std::max(1.25, 0.60 * st.w_bf_m);
        const double h_over_sill = (q_st > 1e-4) ? std::pow(q_st / (1.55 * sill_b), 2.0 / 3.0) : 0.0;
        const double base_stage_y = std::max({
            local_bed_y + dam.edit_depth_m,
            st.z_thalweg + d_norm,
            st.z_sill + h_over_sill,
        });

        double crest_elev_m = base_stage_y + dam.crest_raise_m * dam.intact_01;
        if (std::isfinite(dam.gate_sill_m)) {
            crest_elev_m = std::max(crest_elev_m, dam.gate_sill_m);
        }

        isl::HydraulicNodeOverride ov;
        ov.reach_id = dam.reach_id;
        ov.station_id = dam.station_idx;
        ov.crest_elev_m = crest_elev_m;
        overrides.push_back(ov);
    }

    // 7. 复用 IslandBody3D 纯函数水情合成核心输出无缝连续 WaterMomentState
    r_out = body.synthesize_water_moment_from_flows(
            day,
            sec,
            lake_stage_m,
            lake_volume_m3,
            lake_area_m2,
            lake_outflow_m3s,
            reach_flow_m3s,
            topsoil_sat,
            overrides.empty() ? nullptr : &overrides);
    sync_static_surface_cache_locked();
    collect_fall_flows_locked(synced_fall_flows_m3s_);
    return true;
}

void ContainerWaterIslandHost::build_static_water_surface_mesh(WaterSurfaceMeshData &r_surface) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!loaded_ || !world_ || !pkg_.body) {
        r_surface.clear();
        return;
    }
    zhouzhu::world_compose::build_static_water_surface_mesh(
            *pkg_.body, model_, *world_, state_, registry_, r_surface, &topo_binding_);
    sync_static_surface_cache_locked();
}

void ContainerWaterIslandHost::build_canal_and_structure_meshes(
        WaterSurfaceMeshData &r_canal_surface,
        StructureOverlayMeshData &r_structures) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!loaded_ || !world_ || !pkg_.body) {
        r_canal_surface.clear();
        r_structures.clear();
        return;
    }
    build_canal_and_structure_overlays_only(
            *pkg_.body, model_, *world_, state_, registry_,
            topo_binding_, container_to_reach_span_,
            r_canal_surface, r_structures);
    collect_canal_vols_locked(synced_canal_vols_m3_);
    collect_struct_sig_locked(synced_struct_sig_);
    synced_canal_topo_ver_ = canal_topo_ver_;
    synced_struct_topo_ver_ = struct_topo_ver_;
}

void ContainerWaterIslandHost::build_dynamic_overlay_meshes(
        WaterSurfaceMeshData &r_canal_surface,
        WaterfallMeshData &r_falls,
        StructureOverlayMeshData &r_structures) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!loaded_ || !world_ || !pkg_.body) {
        r_canal_surface.clear();
        r_falls.clear();
        r_structures.clear();
        return;
    }
    zhouzhu::world_compose::build_dynamic_overlay_meshes(
            *pkg_.body, model_, *world_, state_, registry_,
            r_canal_surface, r_falls, r_structures, &topo_binding_);
    sync_dynamic_overlay_cache_locked();
}

void ContainerWaterIslandHost::build_meshes(
        WaterSurfaceMeshData &r_surface,
        WaterfallMeshData &r_falls,
        StructureOverlayMeshData &r_structures) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!loaded_ || !world_ || !pkg_.body) {
        r_surface.clear();
        r_falls.clear();
        r_structures.clear();
        return;
    }
    build_container_water_meshes(
            *pkg_.body, model_, *world_, state_, registry_,
            r_surface, r_falls, r_structures, &topo_binding_);
    sync_static_surface_cache_locked();
    sync_dynamic_overlay_cache_locked();
}

HostStats ContainerWaterIslandHost::get_stats() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    HostStats st;
    st.loaded = loaded_;
    st.recipe_count = static_cast<uint32_t>(RecipeCatalog::instance().count());
    st.live_running = is_live_observer_running();
    st.live_port = live_observer_port();
    if (!loaded_ || !world_) {
        return st;
    }

    const auto &g = world_->graph();
    st.sim_time_s = state_.t_s;
    st.initial_volume_m3 = initial_volume_m3_;

    double vol_c = 0.0;
    for (double v : state_.volumes_m3) vol_c += v;
    double vol_wf = 0.0;
    for (double w : state_.waterfall_inflight_m3) vol_wf += w;

    st.containers_volume_m3 = vol_c;
    st.inflight_volume_m3 = vol_wf;
    st.total_volume_m3 = vol_c + vol_wf;
    st.total_export_m3 = state_.total_island_export_m3;
    st.mass_residual_m3 = cw::compute_mass_residual(state_, initial_volume_m3_);

    st.container_count = static_cast<uint32_t>(g.containers.size());
    st.door_count = static_cast<uint32_t>(g.doors.size());
    st.component_count = static_cast<uint32_t>(world_->component_count());
    st.entity_count = static_cast<uint32_t>(registry_.entity_count());

    const cw::WeatherSample ws = world_->query_weather_at(state_.t_s);
    for (size_t i = 0; i < g.containers.size(); ++i) {
        const auto &cd = g.containers[i];
        if (cd.retired) {
            ++st.retired_containers;
            continue;
        }
        const double vol = state_.volumes_m3[i];
        const double r_zone = (cd.rain_zone >= 0 && static_cast<size_t>(cd.rain_zone) < ws.rain_rates_ms.size())
                ? ws.rain_rates_ms[static_cast<size_t>(cd.rain_zone)]
                : 0.0;
        const double ps = world_->point_source_m3s(state_, static_cast<int32_t>(i));
        const bool dormant = (vol <= 1e-9) && (r_zone * cd.rain_area_m2 <= 1e-12) && (ps <= 1e-12);
        if (dormant) ++st.dormant_containers;
        else ++st.active_containers;
    }

    for (size_t e = 0; e < g.doors.size(); ++e) {
        const auto &dd = g.doors[e];
        if (!dd.feeds_waterfall || dd.retired) continue;
        const double q = world_->door_flow_rate_m3s(state_, static_cast<int32_t>(e));
        const double wf = (e < state_.waterfall_inflight_m3.size()) ? state_.waterfall_inflight_m3[e] : 0.0;
        if (q > 1e-4 || wf > 1e-6) {
            ++st.active_waterfall_doors;
        }
    }

    st.river_segment_count = static_cast<uint32_t>(registry_.count_by_kind(EntityKind::RiverSegment));
    st.lake_count = static_cast<uint32_t>(registry_.count_by_kind(EntityKind::LakeBasin));
    st.canal_count = static_cast<uint32_t>(registry_.count_by_kind(EntityKind::ExcavatedCanal));
    st.dam_count = static_cast<uint32_t>(registry_.count_by_kind(EntityKind::EarthDam));
    st.barrel_count = static_cast<uint32_t>(registry_.count_by_kind(EntityKind::WaterBarrel));

    st.scope_key = scope_key_;
    st.data_note = model_.data_note;
    st.sample_station_x = sample_station_x_;
    st.sample_station_z = sample_station_z_;
    st.sample_station_bed_y = sample_station_bed_y_;
    return st;
}

double ContainerWaterIslandHost::sample_ground_height(double x_m, double z_m) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!loaded_ || !pkg_.body || !std::isfinite(x_m) || !std::isfinite(z_m)) return 0.0;
    return pkg_.body->sample_surface(x_m, z_m).ground_y;
}

bool ContainerWaterIslandHost::query_entity_water(
        EntityId entity_id,
        double &r_volume_m3,
        double &r_head_m) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    r_volume_m3 = 0.0;
    r_head_m = 0.0;
    if (!loaded_ || !world_) return false;
    const WaterBindingEntry *wb = registry_.find_water_binding(entity_id);
    if (!wb || wb->container_idx < 0 ||
            static_cast<size_t>(wb->container_idx) >= state_.volumes_m3.size()) {
        return false;
    }
    r_volume_m3 = state_.volumes_m3[static_cast<size_t>(wb->container_idx)];
    r_head_m = world_->head_m(state_, wb->container_idx);
    return true;
}

EntityRegistry ContainerWaterIslandHost::snapshot_registry() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return registry_;
}

std::shared_ptr<const isl::IslandBody3D> ContainerWaterIslandHost::island_body_ptr() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return pkg_.body;
}

cw::IslandPackageSpec ContainerWaterIslandHost::package_spec() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return spec_;
}

cw::IslandAdapterOptions ContainerWaterIslandHost::adapter_options() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return opts_;
}

} // namespace zhouzhu::world_compose
