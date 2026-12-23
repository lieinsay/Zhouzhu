#include "cluster_grower.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace human::cluster {

namespace {

uint64_t hash_mix64(uint64_t x) noexcept {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

struct Cell2 {
    int32_t gx = 0;
    int32_t gz = 0;
    bool operator==(const Cell2 &o) const noexcept { return gx == o.gx && gz == o.gz; }
    bool operator<(const Cell2 &o) const noexcept { return gz != o.gz ? gz < o.gz : gx < o.gx; }
};

void emit_box_walls(std::vector<building::BuildingCommand> &r_cmds,
        int32_t x0, int32_t z0, int32_t w, int32_t d, int16_t story,
        double base_y, building::WallKind wk, building::BuildMaterial mat, uint32_t owner_id = 0) {
    for (int32_t x = x0; x < x0 + w; ++x) {
        building::EdgeWallPiece wn;
        wn.key = { x, z0, story, building::WallAxis::NorthEdge };
        wn.base_y_m = base_y;
        wn.kind = wk;
        wn.material = mat;
        wn.owner_faction_or_household = owner_id;
        r_cmds.push_back(building::BuildingCommand::set_wall(wn));

        building::EdgeWallPiece ws = wn;
        ws.key = { x, z0 + d, story, building::WallAxis::NorthEdge };
        r_cmds.push_back(building::BuildingCommand::set_wall(ws));
    }
    for (int32_t z = z0; z < z0 + d; ++z) {
        building::EdgeWallPiece ww;
        ww.key = { x0, z, story, building::WallAxis::WestEdge };
        ww.base_y_m = base_y;
        ww.kind = wk;
        ww.material = mat;
        ww.owner_faction_or_household = owner_id;
        r_cmds.push_back(building::BuildingCommand::set_wall(ww));

        building::EdgeWallPiece we = ww;
        we.key = { x0 + w, z, story, building::WallAxis::WestEdge };
        r_cmds.push_back(building::BuildingCommand::set_wall(we));
    }
}

struct FrontageCandidate {
    int32_t road_gx = 0;
    int32_t road_gz = 0;
    building::CardinalDir grow_into = building::CardinalDir::North; // 从路边朝哪个方向退后建房
    double dist_from_hub_m = 0.0;
    double score = 0.0;
};

void dir_step(building::CardinalDir d, int32_t &dx, int32_t &dz) noexcept {
    dx = dz = 0;
    switch (d) {
        case building::CardinalDir::North: dz = -1; break;
        case building::CardinalDir::South: dz = 1;  break;
        case building::CardinalDir::East:  dx = 1;  break;
        case building::CardinalDir::West:  dx = -1; break;
    }
}

} // namespace

GrownClusterResult grow_building_cluster(const NaturalTerrainProbe &p_terrain,
        const ClusterDemandSpec &p_spec,
        surface::HumanSurface &r_surface,
        building::BuildingWorld &r_buildings) {
    using namespace human::building;
    GrownClusterResult out;
    out.cluster_id = p_spec.cluster_id;

    // 1. 先求地形自适应可达动线网（Tier0 纯自然无路 .. Tier3 街埠木桥）
    CirculationRequest creq;
    creq.seed = p_spec.seed;
    creq.mark_id_base = static_cast<uint64_t>(p_spec.cluster_id) * 100000ull + 100ull;
    creq.anchor_x = p_spec.anchor_x;
    creq.anchor_z = p_spec.anchor_z;
    creq.tier = p_spec.circulation_tier;
    creq.max_radius_m = std::clamp(p_spec.max_radius_m, 24.0, 72.0);
    creq.desired_spurs = std::clamp(static_cast<int>(p_spec.compounds.size() + p_spec.standalone_facilities.size()) / 2 + 2, 2, 6);
    creq.mandatory_targets = p_spec.mandatory_targets;

    out.circulation = plan_circulation_network(p_terrain, creq);
    out.hub_x = out.circulation.hub_x;
    out.hub_y = out.circulation.hub_y;
    out.hub_z = out.circulation.hub_z;
    if (!p_terrain.sample(out.hub_x, out.hub_z).land) {
        return out;
    }
    out.ok = true;

    for (const auto &sc : out.circulation.surface_commands) {
        out.surface_commands.push_back(sc);
    }
    for (const auto &bc : out.circulation.bridge_commands) {
        out.building_commands.push_back(bc);
    }

    // 2. 保护路芯通行走廊（reserved_walkways）与已建房屋占地（occupied_cells），确保每户门前都走得通！
    std::set<Cell2> reserved_walkways;
    std::set<Cell2> occupied_cells;
    std::vector<FrontageCandidate> candidates;

    const int32_t hub_gx = world_to_cell(out.hub_x);
    const int32_t hub_gz = world_to_cell(out.hub_z);
    reserved_walkways.insert(Cell2{ hub_gx, hub_gz });

    auto register_walk_point = [&](double wx, double wz) {
        const int32_t gx = world_to_cell(wx);
        const int32_t gz = world_to_cell(wz);
        reserved_walkways.insert(Cell2{ gx, gz });
        const double dist_hub = std::hypot(wx - out.hub_x, wz - out.hub_z);
        if (dist_hub > creq.max_radius_m) {
            return;
        }
        for (CardinalDir dir : { CardinalDir::North, CardinalDir::South, CardinalDir::East, CardinalDir::West }) {
            int32_t dx = 0, dz = 0;
            dir_step(dir, dx, dz);
            const double px = cell_center_x(gx + dx * 2);
            const double pz = cell_center_z(gz + dz * 2);
            const NaturalSiteSample s = p_terrain.sample(px, pz);
            if (!s.land || s.water || s.shore_dist_m < 10.0 || s.slope > 0.72) {
                continue;
            }
            FrontageCandidate fc;
            fc.road_gx = gx;
            fc.road_gz = gz;
            fc.grow_into = dir;
            fc.dist_from_hub_m = dist_hub;
            // 地形优先评分：近中心、缓坡与避洪高河阶优先，带微量确定性扰动防死板对齐
            const double jitter = static_cast<double>(hash_mix64(p_spec.seed ^ uint64_t(gx * 73856093 ^ gz * 19349663 ^ int(dir))) & 0xFFu) * 0.01;
            fc.score = dist_hub * 0.45 + s.slope * 28.0 + s.floodplain_risk_01 * 18.0 + jitter;
            candidates.push_back(fc);
        }
    };

    register_walk_point(out.hub_x, out.hub_z);
    for (const CirculationSegment &seg : out.circulation.segments) {
        for (size_t i = 0; i + 1 < seg.points.size(); ++i) {
            const auto &a = seg.points[i];
            const auto &b = seg.points[i + 1];
            for (int sub = 0; sub <= 2; ++sub) {
                const double t = sub * 0.5;
                register_walk_point(a.x + t * (b.x - a.x), a.z + t * (b.z - a.z));
            }
        }
    }
    // 若 Tier0 无支线或散居户数较多，补一圈顺坡自然漫步散点
    for (int ring = 1; ring <= 4; ++ring) {
        const double r = ring * 8.5;
        const int n = ring * 8;
        for (int k = 0; k < n; ++k) {
            const double ang = (6.283185307179586 * k) / n;
            const double wx = out.hub_x + r * std::cos(ang);
            const double wz = out.hub_z + r * std::sin(ang);
            const NaturalSiteSample s = p_terrain.sample(wx, wz);
            if (s.land && !s.water && s.shore_dist_m >= 10.0 && s.slope <= 0.55) {
                register_walk_point(wx, wz);
            }
        }
    }

    std::sort(candidates.begin(), candidates.end(), [](const FrontageCandidate &a, const FrontageCandidate &b) {
        return a.score < b.score;
    });

    uint64_t next_mark_id = static_cast<uint64_t>(p_spec.cluster_id) * 100000ull + 5000ull;
    FacilityId next_fac_id = static_cast<FacilityId>(p_spec.cluster_id) * 10000ull + 1ull;

    // 检查矩形占地 [x0..x0+w-1, z0..z0+d-1]（外扩 1 格巷道留白）是否全在干爽陆地且不撞路芯或邻屋
    auto check_plot_free = [&](int32_t x0, int32_t z0, int32_t w, int32_t d,
                                   double &r_min_y, double &r_max_y, double &r_front_y, double &r_back_y,
                                   CardinalDir into_dir) -> bool {
        r_min_y = 1e18;
        r_max_y = -1e18;
        r_front_y = 0.0;
        r_back_y = 0.0;
        int front_n = 0, back_n = 0;
        for (int32_t z = z0 - 1; z <= z0 + d; ++z) {
            for (int32_t x = x0 - 1; x <= x0 + w; ++x) {
                if (occupied_cells.count(Cell2{ x, z })) {
                    return false;
                }
                const bool inside = (x >= x0 && x < x0 + w && z >= z0 && z < z0 + d);
                if (inside && reserved_walkways.count(Cell2{ x, z })) {
                    return false;
                }
                if (inside) {
                    const double cx0 = static_cast<double>(x) * CELL_M;
                    const double cz0 = static_cast<double>(z) * CELL_M;
                    const double cx1 = static_cast<double>(x + 1) * CELL_M;
                    const double cz1 = static_cast<double>(z + 1) * CELL_M;
                    const double cxm = cell_center_x(x);
                    const double czm = cell_center_z(z);
                    // 逐格采样四角与格心实际地面高程，确保斜坡上任意角点不 buried/悬空
                    const std::pair<double, double> sample_pts[5] = {
                        { cxm, czm }, { cx0, cz0 }, { cx1, cz0 }, { cx0, cz1 }, { cx1, cz1 }
                    };
                    double cell_avg_y = 0.0;
                    for (int sp = 0; sp < 5; ++sp) {
                        const NaturalSiteSample s = p_terrain.sample(sample_pts[sp].first, sample_pts[sp].second);
                        if (!s.land || s.water || s.shore_dist_m < 8.0 || s.slope > 0.78) {
                            return false;
                        }
                        r_min_y = std::min(r_min_y, s.height_m);
                        r_max_y = std::max(r_max_y, s.height_m);
                        cell_avg_y += s.height_m;
                    }
                    cell_avg_y *= 0.2;
                    const bool is_back = (into_dir == CardinalDir::North && z == z0) ||
                            (into_dir == CardinalDir::South && z == z0 + d - 1) ||
                            (into_dir == CardinalDir::West && x == x0) ||
                            (into_dir == CardinalDir::East && x == x0 + w - 1);
                    if (is_back) {
                        r_back_y += cell_avg_y;
                        ++back_n;
                    } else {
                        r_front_y += cell_avg_y;
                        ++front_n;
                    }
                }
            }
        }
        if (front_n > 0) r_front_y /= front_n;
        else r_front_y = r_min_y;
        if (back_n > 0) r_back_y /= back_n;
        else r_back_y = r_max_y;
        return r_min_y <= r_max_y;
    };

    struct PendingCompoundVerify {
        uint32_t household_id = 0;
        GridCell3 door_out{};
        GridCell3 main_in{};
        bool split_level = false;
        bool zero_stilts = false;
    };
    std::vector<PendingCompoundVerify> pending_compounds;

    // 3. 逐户沿可达动线程序化生长宅院（支持平坡围院、陡坡吊脚与依山错层/阁楼）
    for (const CompoundDemand &cd : p_spec.compounds) {
        bool placed = false;
        // 决定宅院格尺寸（统一先算面阔×进深，大门朝向动线侧）
        const int32_t hall_w = (cd.indoor_rooms >= 2) ? 3 : 2;
        const int32_t hall_d = 2;

        for (const FrontageCandidate &fc : candidates) {
            int32_t dx = 0, dz = 0;
            dir_step(fc.grow_into, dx, dz);

            // 为实现极简稳健的四向开门，宅院沿路边留出门前步入格 (road_gx + dx, road_gz + dz)，紧接其后展开面阔×进深
            const int32_t step_gx = fc.road_gx + dx;
            const int32_t step_gz = fc.road_gz + dz;
            if (occupied_cells.count(Cell2{ step_gx, step_gz })) {
                continue;
            }
            const NaturalSiteSample step_s = p_terrain.sample(cell_center_x(step_gx), cell_center_z(step_gz));
            if (!step_s.land || step_s.water) {
                continue;
            }

            // 先试探该地块高差，以决定是否配篱笆小院及错层
            const bool probe_yard = cd.want_courtyard && step_s.slope <= 0.18 && p_spec.circulation_tier != CirculationTier::Tier0_Trackless;
            const int32_t yard_d = probe_yard ? 1 : 0;
            const int32_t porch_d = cd.want_porch ? 1 : 0;
            const int32_t total_depth = yard_d + porch_d + hall_d;

            // 将局部 (u ∈ [0..hall_w-1], v ∈ [0..total_depth-1]，v=0 紧贴门外步入格) 映射到世界 2 m 格
            int32_t x0 = 0, z0 = 0, box_w = 0, box_d = 0;
            auto uv_to_grid = [&](int32_t u, int32_t v) -> Cell2 {
                switch (fc.grow_into) {
                    case CardinalDir::North: return { step_gx - hall_w / 2 + u, step_gz - 1 - v };
                    case CardinalDir::South: return { step_gx - hall_w / 2 + u, step_gz + 1 + v };
                    case CardinalDir::East:  return { step_gx + 1 + v, step_gz - hall_w / 2 + u };
                    case CardinalDir::West:  return { step_gx - 1 - v, step_gz - hall_w / 2 + u };
                }
                return { step_gx, step_gz };
            };
            const Cell2 c_a = uv_to_grid(0, 0);
            const Cell2 c_b = uv_to_grid(hall_w - 1, total_depth - 1);
            x0 = std::min(c_a.gx, c_b.gx);
            z0 = std::min(c_a.gz, c_b.gz);
            box_w = std::abs(c_b.gx - c_a.gx) + 1;
            box_d = std::abs(c_b.gz - c_a.gz) + 1;

            double min_y = 0.0, max_y = 0.0, front_y = 0.0, back_y = 0.0;
            if (!check_plot_free(x0, z0, box_w, box_d, min_y, max_y, front_y, back_y, fc.grow_into)) {
                continue;
            }

            const double relief = max_y - min_y;
            const bool use_stilts = (p_spec.earthwork_policy == EarthworkPolicy::ZeroEarthworkStilts) || (relief > 0.75);
            const FoundationKind fnd = use_stilts ? FoundationKind::StiltPiers : FoundationKind::PlinthBase;
            // 山坡背山面路且高差明显，或户室需求 >= 3 间时，自动采用依山错层/二层阁楼！
            const bool use_split_upper = cd.allow_split_level && (cd.indoor_rooms >= 3 || (cd.indoor_rooms >= 2 && (back_y - front_y) > 0.85));
            // 严禁只取单点/前排高度定整栋楼地板高：story==0 一律高于整片占地最高地面 + 净空余量（台基 >= +0.18m，吊脚 >= +0.35m）
            const double floor_clearance_m = use_stilts ? building::FLOOR_CLEARANCE_STILTS_M : building::FLOOR_CLEARANCE_PLINTH_M;
            const double base_y = max_y + floor_clearance_m;

            // 标记占地与门前永远畅通的步入格
            reserved_walkways.insert(Cell2{ step_gx, step_gz });
            for (int32_t z = z0; z < z0 + box_d; ++z) {
                for (int32_t x = x0; x < x0 + box_w; ++x) {
                    occupied_cells.insert(Cell2{ x, z });
                }
            }

            // Tier1..Tier3 下按需添加 0 改地清树掩码（Tier0 纯林居连树都不大面积剃光，只清屋底）
            if (p_spec.circulation_tier != CirculationTier::Tier0_Trackless) {
                surface::SurfaceMark clear_trees;
                clear_trees.id = next_mark_id++;
                clear_trees.kind = surface::MarkKind::ClearMask;
                clear_trees.x = (x0 + 0.5 * box_w) * CELL_M;
                clear_trees.z = (z0 + 0.5 * box_d) * CELL_M;
                clear_trees.half_length_m = 0.5 * box_w * CELL_M + 1.2;
                clear_trees.half_width_m = 0.5 * box_d * CELL_M + 1.2;
                clear_trees.blend_m = 1.0;
                out.surface_commands.push_back(surface::SurfaceCommand::upsert(clear_trees));
            }

            const CardinalDir front_side = (fc.grow_into == CardinalDir::North) ? CardinalDir::South
                    : (fc.grow_into == CardinalDir::South)                      ? CardinalDir::North
                    : (fc.grow_into == CardinalDir::East)                       ? CardinalDir::West
                                                                                : CardinalDir::East;

            // 3a. 砌筑正房（0 层堂屋 + 侧卧房）
            const Cell2 hall_c0 = uv_to_grid(0, yard_d + porch_d);
            const Cell2 hall_c1 = uv_to_grid(hall_w - 1, total_depth - 1);
            const int32_t hx0 = std::min(hall_c0.gx, hall_c1.gx);
            const int32_t hz0 = std::min(hall_c0.gz, hall_c1.gz);
            const int32_t hw = std::abs(hall_c1.gx - hall_c0.gx) + 1;
            const int32_t hd = std::abs(hall_c1.gz - hall_c0.gz) + 1;

            const Cell2 door_in_c = uv_to_grid(hall_w / 2, yard_d + porch_d);
            const Cell2 stair_c = uv_to_grid(0, total_depth - 1);

            for (int32_t z = hz0; z < hz0 + hd; ++z) {
                for (int32_t x = hx0; x < hx0 + hw; ++x) {
                    CellPiece cp;
                    cp.cell = { x, z, 0 };
                    cp.base_y_m = base_y;
                    cp.foundation = fnd;
                    cp.material = cd.material;
                    cp.roof = (fc.grow_into == CardinalDir::North || fc.grow_into == CardinalDir::South)
                            ? RoofKind::GableNS
                            : RoofKind::GableEW;
                    if (use_split_upper && x == stair_c.gx && z == stair_c.gz) {
                        cp.stair = StairKind::Ladder;
                        cp.roof = RoofKind::None; // 正上方有二层阁楼遮顶
                    }
                    out.building_commands.push_back(BuildingCommand::set_cell(cp));
                }
            }
            emit_box_walls(out.building_commands, hx0, hz0, hw, hd, 0, base_y, WallKind::SolidWall, cd.material, cd.household_id);

            // 若 >= 2 间室内房且面阔 >= 3，在室内加一道带内门的隔墙分出堂屋与卧房！
            Cell2 side_room_c = door_in_c;
            if (cd.indoor_rooms >= 2 && hall_w >= 3) {
                for (int32_t v = yard_d + porch_d; v < total_depth; ++v) {
                    const Cell2 part_c = uv_to_grid(hall_w - 1, v);
                    const CardinalDir part_side = (fc.grow_into == CardinalDir::North || fc.grow_into == CardinalDir::South)
                            ? CardinalDir::West
                            : CardinalDir::North;
                    EdgeWallPiece pw;
                    pw.key = edge_of_cell_side({ part_c.gx, part_c.gz, 0 }, part_side);
                    pw.base_y_m = base_y;
                    pw.kind = (v == yard_d + porch_d) ? WallKind::Doorway : WallKind::SolidWall;
                    pw.material = cd.material;
                    pw.owner_faction_or_household = cd.household_id;
                    out.building_commands.push_back(BuildingCommand::set_wall(pw));
                }
                side_room_c = uv_to_grid(hall_w - 1, total_depth - 1);
            }

            // 正房大门与采光窗
            {
                EdgeWallPiece front_door;
                front_door.key = edge_of_cell_side({ door_in_c.gx, door_in_c.gz, 0 }, front_side);
                front_door.base_y_m = base_y;
                front_door.kind = WallKind::Doorway;
                front_door.material = cd.material;
                front_door.lock_mode = probe_yard ? DoorLockMode::ClosedUnlocked : DoorLockMode::NightCurfew;
                front_door.owner_faction_or_household = cd.household_id;
                out.building_commands.push_back(BuildingCommand::set_wall(front_door));

                const Cell2 win_c = uv_to_grid(0, yard_d + porch_d);
                if (!(win_c == door_in_c)) {
                    EdgeWallPiece win = front_door;
                    win.key = edge_of_cell_side({ win_c.gx, win_c.gz, 0 }, front_side);
                    win.kind = WallKind::Window;
                    out.building_commands.push_back(BuildingCommand::set_wall(win));
                }
            }

            // 3b. 依山错层二楼 / 阁楼（story = 1）
            if (use_split_upper) {
                const Cell2 up_b = uv_to_grid(std::min<int32_t>(1, hall_w - 1), total_depth - 1);
                const int32_t ux0 = std::min(stair_c.gx, up_b.gx), uz0 = std::min(stair_c.gz, up_b.gz);
                const int32_t uw = std::abs(up_b.gx - stair_c.gx) + 1;
                const int32_t ud = std::abs(up_b.gz - stair_c.gz) + 1;
                for (int32_t z = uz0; z < uz0 + ud; ++z) {
                    for (int32_t x = ux0; x < ux0 + uw; ++x) {
                        CellPiece ucp;
                        ucp.cell = { x, z, 1 };
                        ucp.base_y_m = base_y;
                        ucp.roof = RoofKind::GableNS;
                        ucp.material = cd.material;
                        out.building_commands.push_back(BuildingCommand::set_cell(ucp));
                    }
                }
                emit_box_walls(out.building_commands, ux0, uz0, uw, ud, 1, base_y, WallKind::SolidWall, cd.material, cd.household_id);
            }

            // 3c. 半敞前廊（CoveredPorch）
            if (porch_d > 0) {
                for (int32_t u = 0; u < hall_w; ++u) {
                    const Cell2 pc = uv_to_grid(u, yard_d);
                    CellPiece pcp;
                    pcp.cell = { pc.gx, pc.gz, 0 };
                    pcp.base_y_m = base_y;
                    pcp.foundation = fnd;
                    pcp.roof = RoofKind::ThatchShed;
                    pcp.material = cd.material;
                    out.building_commands.push_back(BuildingCommand::set_cell(pcp));
                }
            }

            // 3d. 篱笆前院（OpenCourtyard）
            if (yard_d > 0) {
                const Cell2 yc0 = uv_to_grid(0, 0);
                const Cell2 yc1 = uv_to_grid(hall_w - 1, yard_d - 1);
                const int32_t yx0 = std::min(yc0.gx, yc1.gx), yz0 = std::min(yc0.gz, yc1.gz);
                const int32_t yw = std::abs(yc1.gx - yc0.gx) + 1, yd = std::abs(yc1.gz - yc0.gz) + 1;
                emit_box_walls(out.building_commands, yx0, yz0, yw, yd, 0, base_y, WallKind::Fence, cd.material, cd.household_id);
                // 院子连廊棚那一侧敞开，朝路那一侧正中开院门
                for (int32_t u = 0; u < hall_w; ++u) {
                    const Cell2 yc = uv_to_grid(u, yard_d - 1);
                    const WallEdgeKey inner_open = edge_of_cell_side({ yc.gx, yc.gz, 0 }, fc.grow_into);
                    out.building_commands.push_back(BuildingCommand::remove_wall(inner_open));
                }
                const Cell2 gate_c = uv_to_grid(hall_w / 2, 0);
                EdgeWallPiece gate;
                gate.key = edge_of_cell_side({ gate_c.gx, gate_c.gz, 0 }, front_side);
                gate.base_y_m = base_y;
                gate.kind = WallKind::Doorway;
                gate.material = cd.material;
                gate.lock_mode = DoorLockMode::NightCurfew;
                gate.owner_faction_or_household = cd.household_id;
                out.building_commands.push_back(BuildingCommand::set_wall(gate));
            }

            // 3e. 室内设施摆放（火塘 / 床铺 / 储粮箱 / 铁砧等）
            for (size_t fi = 0; fi < cd.facilities.size(); ++fi) {
                const IndoorFacilityDemand &ifd = cd.facilities[fi];
                const Cell2 target_c = (fi % 2 == 0) ? door_in_c : side_room_c;
                Facility fac;
                fac.id = next_fac_id++;
                fac.kind_key = ifd.kind_key;
                fac.form = FacilityForm::IndoorPlaced;
                fac.anchor_cell = { target_c.gx, target_c.gz, 0 };
                fac.base_y_m = base_y;
                fac.material = cd.material;
                fac.base_capacity = ifd.capacity;
                fac.process.rain_spoilage_per_day = ifd.rain_spoilage_per_day;
                if (!ifd.initial_item.empty() && ifd.initial_stock > 0.0) {
                    fac.stocks[ifd.initial_item] = std::min(ifd.capacity, ifd.initial_stock);
                }
                out.facility_ids.push_back(fac.id);
                out.building_commands.push_back(BuildingCommand::upsert_facility(std::move(fac)));
            }

            pending_compounds.push_back(PendingCompoundVerify{
                    cd.household_id,
                    GridCell3{ step_gx, step_gz, 0 },
                    GridCell3{ door_in_c.gx, door_in_c.gz, 0 },
                    use_split_upper,
                    use_stilts,
            });
            placed = true;
            break;
        }
        if (!placed) {
            ++out.unplaced_compounds;
        }
    }

    // 4. 沿动线布置独立大型构筑物设施（高脚圆粮囤、大砖窑、水井）与体容积散装大粮仓
    for (const StandaloneFacilityDemand &sfd : p_spec.standalone_facilities) {
        bool placed = false;
        const int32_t sw = std::max<int32_t>(1, sfd.span_x);
        const int32_t sd = std::max<int32_t>(1, sfd.span_z);

        for (const FrontageCandidate &fc : candidates) {
            int32_t dx = 0, dz = 0;
            dir_step(fc.grow_into, dx, dz);
            const int32_t access_gx = fc.road_gx + dx;
            const int32_t access_gz = fc.road_gz + dz;
            if (occupied_cells.count(Cell2{ access_gx, access_gz })) continue;
            const NaturalSiteSample as = p_terrain.sample(cell_center_x(access_gx), cell_center_z(access_gz));
            if (!as.land || as.water) continue;

            int32_t x0 = (fc.grow_into == CardinalDir::East) ? (access_gx + 1)
                    : (fc.grow_into == CardinalDir::West)    ? (access_gx - sw)
                                                             : (access_gx - sw / 2);
            int32_t z0 = (fc.grow_into == CardinalDir::South) ? (access_gz + 1)
                    : (fc.grow_into == CardinalDir::North)    ? (access_gz - sd)
                                                              : (access_gz - sd / 2);

            double min_y = 0.0, max_y = 0.0, fy = 0.0, by = 0.0;
            if (!check_plot_free(x0, z0, sw, sd, min_y, max_y, fy, by, fc.grow_into)) {
                continue;
            }
            reserved_walkways.insert(Cell2{ access_gx, access_gz });
            for (int32_t z = z0; z < z0 + sd; ++z) {
                for (int32_t x = x0; x < x0 + sw; ++x) {
                    occupied_cells.insert(Cell2{ x, z });
                }
            }
            const bool use_stilts = (p_spec.earthwork_policy == EarthworkPolicy::ZeroEarthworkStilts) || (max_y - min_y > 0.7);
            const double base_y = max_y + (use_stilts ? building::FLOOR_CLEARANCE_STILTS_M : building::FLOOR_CLEARANCE_PLINTH_M);
            const FoundationKind fnd = use_stilts ? FoundationKind::StiltPiers : FoundationKind::PlinthBase;

            if (sfd.use_enclosed_volume_room) {
                for (int32_t z = z0; z < z0 + sd; ++z) {
                    for (int32_t x = x0; x < x0 + sw; ++x) {
                        CellPiece cp;
                        cp.cell = { x, z, 0 };
                        cp.base_y_m = base_y;
                        cp.foundation = fnd;
                        cp.roof = RoofKind::Flat;
                        cp.material = sfd.material;
                        out.building_commands.push_back(BuildingCommand::set_cell(cp));
                    }
                }
                emit_box_walls(out.building_commands, x0, z0, sw, sd, 0, base_y, WallKind::SolidWall, sfd.material);
                const CardinalDir front_side = (fc.grow_into == CardinalDir::North) ? CardinalDir::South
                        : (fc.grow_into == CardinalDir::South)                      ? CardinalDir::North
                        : (fc.grow_into == CardinalDir::East)                       ? CardinalDir::West
                                                                                    : CardinalDir::East;
                const int32_t gx_gate = std::clamp(access_gx, x0, x0 + sw - 1);
                const int32_t gz_gate = std::clamp(access_gz, z0, z0 + sd - 1);
                EdgeWallPiece gate_wall;
                gate_wall.key = edge_of_cell_side({ gx_gate, gz_gate, 0 }, front_side);
                gate_wall.base_y_m = base_y;
                gate_wall.kind = WallKind::FacilityPassThrough;
                gate_wall.pass_slot = PassThroughSlot::ChuteSlide;
                gate_wall.material = sfd.material;
                out.building_commands.push_back(BuildingCommand::set_wall(gate_wall));

                Facility bulk;
                bulk.id = next_fac_id++;
                bulk.kind_key = sfd.kind_key;
                bulk.form = FacilityForm::EnclosedVolume;
                bulk.anchor_cell = { access_gx, access_gz, 0 };
                bulk.gate_edge = gate_wall.key;
                bulk.base_y_m = base_y;
                bulk.material = sfd.material;
                if (!sfd.initial_item.empty() && sfd.initial_stock > 0.0) {
                    bulk.stocks[sfd.initial_item] = sfd.initial_stock;
                }
                bulk.ports.push_back(FacilityPort{ 0, FacilityPortKind::BulkSluice, bulk.anchor_cell, front_side });
                out.facility_ids.push_back(bulk.id);
                out.building_commands.push_back(BuildingCommand::upsert_facility(std::move(bulk)));
            } else {
                Facility fac;
                fac.id = next_fac_id++;
                fac.kind_key = sfd.kind_key;
                fac.form = FacilityForm::StandaloneStructure;
                fac.anchor_cell = { x0, z0, 0 };
                fac.span_x = static_cast<int16_t>(sw);
                fac.span_z = static_cast<int16_t>(sd);
                fac.base_y_m = base_y;
                fac.material = sfd.material;
                fac.base_capacity = sfd.capacity;
                fac.built_in_shield = { 1.0f, 0.88f, 0.92f };
                if (!sfd.initial_item.empty() && sfd.initial_stock > 0.0) {
                    fac.stocks[sfd.initial_item] = std::min(sfd.capacity, sfd.initial_stock);
                }
                fac.ports.push_back(FacilityPort{ 0, FacilityPortKind::HumanAccess, { access_gx, access_gz, 0 }, CardinalDir::South });
                out.facility_ids.push_back(fac.id);
                out.building_commands.push_back(BuildingCommand::upsert_facility(std::move(fac)));
            }
            placed = true;
            break;
        }
        if (!placed) {
            ++out.unplaced_facilities;
        }
    }

    // 5. 顺原始自然坡度布置 0 改地农田/梯田地皮留痕
    for (size_t pi = 0; pi < p_spec.cultivated_plots.size(); ++pi) {
        const CultivatedPlotDemand &cpd = p_spec.cultivated_plots[pi];
        for (int attempt = 0; attempt < 24; ++attempt) {
            const double ang = static_cast<double>(pi * 7 + attempt * 5) * 0.785398;
            const double r = 20.0 + 7.0 * (attempt / 4);
            if (r > creq.max_radius_m) break;
            const double fx = out.hub_x + r * std::cos(ang);
            const double fz = out.hub_z + r * std::sin(ang);
            const NaturalSiteSample fs = p_terrain.sample(fx, fz);
            if (!fs.land || fs.water || fs.shore_dist_m < 12.0 || fs.slope > 0.42) continue;
            const int32_t fgx = world_to_cell(fx), fgz = world_to_cell(fz);
            bool hit_building = false;
            for (int32_t dz = -3; dz <= 3 && !hit_building; ++dz) {
                for (int32_t dx = -3; dx <= 3 && !hit_building; ++dx) {
                    if (occupied_cells.count(Cell2{ fgx + dx, fgz + dz })) hit_building = true;
                }
            }
            if (hit_building) continue;
            surface::SurfaceMark field;
            field.id = next_mark_id++;
            field.kind = surface::MarkKind::CultivatedCover;
            field.x = fx;
            field.z = fz;
            field.half_length_m = cpd.half_length_m;
            field.half_width_m = cpd.half_width_m;
            field.blend_m = 2.5;
            field.terrace_cover = cpd.terrace_on_slope && fs.slope > 0.12;
            out.surface_commands.push_back(surface::SurfaceCommand::upsert(field));
            break;
        }
    }

    // 6. 废弃退化残垣态（RuinedWalls / Weathered）：确定性坍塌部分墙顶、激活荒废自然演替与废墟堆外泄
    if (p_spec.condition != ClusterCondition::Intact) {
        const bool full_ruin = (p_spec.condition == ClusterCondition::RuinedWalls);
        std::vector<BuildingCommand> decay_cmds;
        uint64_t idx = 0;
        for (const BuildingCommand &bc : out.building_commands) {
            ++idx;
            const uint64_t h = hash_mix64(p_spec.seed ^ (idx * 0x517CC1B727220A95ull));
            if (bc.kind == BuildingCommandKind::SetWallPiece && bc.wall_piece.kind == WallKind::SolidWall) {
                if (full_ruin && (h % 100u) < 42u) {
                    decay_cmds.push_back(BuildingCommand::damage_wall(bc.wall_piece.key, 1.5f));
                } else if (!full_ruin && (h % 100u) < 25u) {
                    decay_cmds.push_back(BuildingCommand::damage_wall(bc.wall_piece.key, 0.45f));
                }
            } else if (bc.kind == BuildingCommandKind::SetCellPiece && bc.cell_piece.roof != RoofKind::None) {
                if (full_ruin && (h % 100u) < 55u) {
                    decay_cmds.push_back(BuildingCommand::damage_cell(bc.cell_piece.cell, 1.0f, true));
                }
            }
        }
        out.building_commands.insert(out.building_commands.end(), decay_cmds.begin(), decay_cmds.end());

        if (full_ruin) {
            std::vector<surface::SurfaceCommand> abandon_cmds;
            for (const surface::SurfaceCommand &sc : out.surface_commands) {
                if (sc.kind == surface::SurfaceCommandKind::UpsertMark) {
                    abandon_cmds.push_back(surface::SurfaceCommand::set_abandoned(sc.mark.id, true, 220.0));
                }
            }
            out.surface_commands.insert(out.surface_commands.end(), abandon_cmds.begin(), abandon_cmds.end());
        }
    }

    // 7. 一次性应用到权威账本并收集每座宅院的真实房间、套间与步程可达证明
    if (!out.surface_commands.empty()) {
        r_surface.apply_batch(out.surface_commands);
    }
    if (!out.building_commands.empty()) {
        r_buildings.apply_batch(out.building_commands, true);
    }

    const GridCell3 hub_cell{ hub_gx, hub_gz, 0 };
    for (const PendingCompoundVerify &pc : pending_compounds) {
        PlacedCompoundRecord rec;
        rec.household_id = pc.household_id;
        rec.front_door_outside_cell = pc.door_out;
        rec.main_room_cell = pc.main_in;
        rec.split_level_used = pc.split_level;
        rec.zero_earthwork_stilts = pc.zero_stilts;

        const RoomId main_rid = r_buildings.room_at(pc.main_in);
        if (const RecognizedRoom *rm = r_buildings.find_room(main_rid)) {
            rec.suite_id = rm->suite_id;
            if (const RecognizedSuite *st = r_buildings.find_suite(rm->suite_id)) {
                rec.room_ids = st->room_ids;
            } else {
                rec.room_ids.push_back(main_rid);
            }
        }
        const PortalRouteResult walk = r_buildings.find_walk_route(pc.door_out, hub_cell, 140.0);
        rec.walk_dist_to_hub_m = walk.reachable
                ? walk.walk_distance_m
                : std::hypot(cell_center_x(pc.door_out.gx) - out.hub_x, cell_center_z(pc.door_out.gz) - out.hub_z);
        out.compounds.push_back(std::move(rec));
    }

    return out;
}

ClusterExteriorShellMesh build_batched_cluster_shell(const building::BuildingWorld &p_buildings,
        const building::TerrainHeightFn &p_terrain_height) {
    using namespace human::building;
    ClusterExteriorShellMesh merged;
    std::set<Chunk2> chunks;
    for (const auto &kv : p_buildings.cells()) {
        chunks.insert(chunk_of_cell(kv.first.gx, kv.first.gz));
    }
    for (const auto &kv : p_buildings.walls()) {
        chunks.insert(chunk_of_cell(kv.first.gx, kv.first.gz));
    }
    for (const auto &kv : p_buildings.facilities()) {
        chunks.insert(chunk_of_cell(kv.second.anchor_cell.gx, kv.second.anchor_cell.gz));
    }

    for (const Chunk2 &ch : chunks) {
        const ChunkBuildingMesh cm = build_chunk_building_mesh(p_buildings, ch, p_terrain_height);
        if (cm.shell_indices.empty()) continue;
        const int32_t v_offset = static_cast<int32_t>(merged.positions.size() / 3);
        merged.positions.insert(merged.positions.end(), cm.shell_positions.begin(), cm.shell_positions.end());
        merged.normals.insert(merged.normals.end(), cm.shell_normals.begin(), cm.shell_normals.end());
        merged.colors.insert(merged.colors.end(), cm.shell_colors.begin(), cm.shell_colors.end());
        merged.indices.reserve(merged.indices.size() + cm.shell_indices.size());
        for (int32_t idx : cm.shell_indices) {
            merged.indices.push_back(v_offset + idx);
        }
    }
    return merged;
}

} // namespace human::cluster
