#include "human/cluster/cluster_grower.h"

void test_human_cluster() {
    std::printf("[human_cluster]\n");
    using namespace human;
    using namespace human::surface;
    using namespace human::building;
    using namespace human::cluster;

    // 载入真实开局岛群（#6068）并恢复纯自然基线
    const std::string dir = group_dir(START);
    WorldGrid grid;
    std::string error;
    const std::string raw_terrain = read_bytes(dir + "/terrain.bin");
    check(!raw_terrain.empty() && parse_world_grid(reinterpret_cast<const uint8_t *>(raw_terrain.data()), raw_terrain.size(), grid, error),
            "读 #6068 terrain.bin（" + error + "）");
    restore_natural_landcover(grid);
    const std::string raw_rivers = read_bytes(dir + "/rivers.tsv");
    if (!raw_rivers.empty()) {
        parse_source_rivers(raw_rivers, grid, error);
    }
    WorldSites sites;
    parse_world_sites(read_bytes(dir + "/sites.tsv"), sites, error);
    WorldTerrain terrain(grid, sites.terrain_islands(), uint64_t(START));
    WorldTerrainProbe real_probe(terrain);

    // 1. 在 #6068 真实森林山坡上寻找一处坡地，验证 0 级纯自然无路（Tier0_Trackless）+ 0 改地全吊脚林居散落生长
    double hill_x = 0.0, hill_z = 0.0;
    bool found_hill = false;
    for (int i = 16; i + 16 < grid.rows && !found_hill; i += 6) {
        for (int j = 16; j + 16 < grid.cols && !found_hill; j += 6) {
            const size_t k = size_t(i) * size_t(grid.cols) + size_t(j);
            if (grid.island[k] != 0 || grid.shore[k] < 120.0f || grid.landcover[k] != 4) continue;
            const double x = grid.x0 + (j + 0.5) * grid.res;
            const double z = grid.z0 + (i + 0.5) * grid.res;
            const NaturalSiteSample s = real_probe.sample(x, z);
            if (s.land && !s.water && s.slope >= 0.14 && s.slope <= 0.34) {
                hill_x = x;
                hill_z = z;
                found_hill = true;
            }
        }
    }
    check(found_hill, "在 #6068 找到真实森林山坡落点");

    {
        HumanSurface surf;
        BuildingWorld bld;
        ClusterDemandSpec spec;
        spec.cluster_id = 10;
        spec.seed = 20261222;
        spec.anchor_x = hill_x;
        spec.anchor_z = hill_z;
        spec.circulation_tier = CirculationTier::Tier0_Trackless;
        spec.earthwork_policy = EarthworkPolicy::ZeroEarthworkStilts;
        for (uint32_t h = 1; h <= 4; ++h) {
            CompoundDemand cd;
            cd.household_id = h;
            cd.indoor_rooms = (h == 1) ? 3 : 2;
            cd.want_porch = true;
            cd.want_courtyard = false;
            cd.allow_split_level = true;
            cd.facilities.push_back({ "hearth", 12.0, "firewood", 5.0, 0.0 });
            cd.facilities.push_back({ "bed", 2.0, "", 0.0, 0.0 });
            spec.compounds.push_back(std::move(cd));
        }

        const GrownClusterResult res = grow_building_cluster(real_probe, spec, surf, bld);
        check(res.ok && res.compounds.size() == 4 && res.unplaced_compounds == 0,
                "Tier0 无路森林山坡成功生长 4 户散居吊脚木屋");
        check(surf.empty() && res.surface_commands.empty(),
                "Tier0_Trackless + ZeroEarthworkStilts 对地表保持 100% 零留痕、零土方、零路迹染色");

        bool all_stilts = true;
        bool all_doors_enterable = true;
        bool any_split = false;
        for (const PlacedCompoundRecord &c : res.compounds) {
            all_stilts = all_stilts && c.zero_earthwork_stilts;
            any_split = any_split || c.split_level_used;
            const PortalRouteResult enter = bld.find_walk_route(c.front_door_outside_cell, c.main_room_cell, 25.0);
            all_doors_enterable = all_doors_enterable && enter.reachable && c.suite_id != 0 && c.walk_dist_to_hub_m <= 85.0;
        }
        check(all_stilts && any_split, "山坡散居木屋全部采用 0 改地吊脚木桩架空并包含依山错层/阁楼");
        check(all_doors_enterable, "每户门前均畅通无阻、人能从门外真实步入堂屋且距中心不超过人力步程");
    }

    // 2. 在 #6068 真实河湾平缓台地生长街巷院落聚落（Tier2_GradedStreet + 院落 + 高脚粮囤 + 体容积大仓 + 顺坡农田 + 合批壳）
    double valley_x = 0.0, valley_z = 0.0;
    bool found_valley = false;
    for (int i = 20; i + 20 < grid.rows && !found_valley; i += 4) {
        for (int j = 20; j + 20 < grid.cols && !found_valley; j += 4) {
            const size_t k = size_t(i) * size_t(grid.cols) + size_t(j);
            if (grid.island[k] != 0 || grid.shore[k] < 140.0f) continue;
            const double x = grid.x0 + (j + 0.5) * grid.res;
            const double z = grid.z0 + (i + 0.5) * grid.res;
            const NaturalSiteSample s = real_probe.sample(x, z);
            if (!s.land || s.water || s.slope > 0.11) continue;
            // 确保周边 45 m 内都是平缓干爽台地
            bool flat_around = true;
            for (double a = 0.0; a < 6.28; a += 1.047) {
                const NaturalSiteSample ns = real_probe.sample(x + 36.0 * std::cos(a), z + 36.0 * std::sin(a));
                if (!ns.land || ns.water || ns.slope > 0.22) flat_around = false;
            }
            if (flat_around) {
                valley_x = x;
                valley_z = z;
                found_valley = true;
            }
        }
    }
    check(found_valley, "在 #6068 找到真实平缓台地聚落落点");

    {
        HumanSurface surf;
        BuildingWorld bld;
        ClusterDemandSpec spec;
        spec.cluster_id = 20;
        spec.seed = 9001;
        spec.anchor_x = valley_x;
        spec.anchor_z = valley_z;
        spec.circulation_tier = CirculationTier::Tier2_GradedStreet;
        spec.earthwork_policy = EarthworkPolicy::AdaptiveTerrace;
        for (uint32_t h = 1; h <= 6; ++h) {
            CompoundDemand cd;
            cd.household_id = h;
            cd.indoor_rooms = 2;
            cd.want_porch = true;
            cd.want_courtyard = (h <= 3);
            cd.material = BuildMaterial::RammedEarth;
            cd.facilities.push_back({ "hearth", 15.0, "firewood", 8.0, 0.0 });
            cd.facilities.push_back({ "wooden_chest", 50.0, "millet", 25.0, 0.08 });
            spec.compounds.push_back(std::move(cd));
        }
        spec.standalone_facilities.push_back({ "granary_silo", false, 2, 2, 220.0, "millet", 140.0, BuildMaterial::Timber });
        spec.standalone_facilities.push_back({ "bulk_granary", true, 2, 2, 320.0, "millet", 200.0, BuildMaterial::BrickStone });
        spec.standalone_facilities.push_back({ "stone_well", false, 1, 1, 80.0, "water", 60.0, BuildMaterial::BrickStone });
        spec.cultivated_plots.push_back({ 10.0, 8.0, true });
        spec.cultivated_plots.push_back({ 9.0, 7.0, true });

        const GrownClusterResult res = grow_building_cluster(real_probe, spec, surf, bld);
        check(res.ok && res.compounds.size() == 6 && res.unplaced_facilities == 0,
                "平缓台地成功沿街巷生长 6 座宅院及粮囤、体容积大仓与水井");
        check(!res.circulation.segments.empty() && !surf.empty(),
                "Tier2_GradedStreet 生成街巷动线并在 HumanSurface 留下硬化路迹与农田地皮");

        bool slopes_gentle = true;
        for (const CirculationSegment &seg : res.circulation.segments) {
            slopes_gentle = slopes_gentle && (seg.max_slope <= 0.45 + 1e-6);
        }
        check(slopes_gentle, "所有动线折线坡度严格受控于徒步可通行上限内");

        bool has_courtyard = false;
        for (const auto &kv : bld.rooms()) {
            if (kv.second.kind == RoomKind::OpenCourtyard) has_courtyard = true;
        }
        check(has_courtyard && bld.suites().size() >= 6, "街巷聚落正确围合并识别出院坪与各户独立套间");

        const ClusterExteriorShellMesh shell = build_batched_cluster_shell(
                bld, [&](double x, double z) { return real_probe.height_or_nan(x, z); });
        check(!shell.empty() && shell.triangle_count() > 50,
                "整村建筑成功合批为单次 DrawCall 静态远景外观壳");
    }

    // 3. 跨浅溪 Tier3 木栈桥（0 阻水）+ 陡坡错层 + 废弃残垣断壁态（RuinedWalls）验证
    struct CreekValleyProbe final : NaturalTerrainProbe {
        NaturalSiteSample sample(double p_x, double p_z) const override {
            NaturalSiteSample s;
            s.land = true;
            s.shore_dist_m = 200.0;
            // x ∈ [10, 18] 为一条南北向 8 m 宽浅溪；x > 20 往东抬升山坡
            const bool in_creek = (p_x >= 10.0 && p_x <= 18.0);
            s.water = in_creek;
            s.water_depth_m = in_creek ? 1.1 : 0.0;
            s.height_m = in_creek ? 98.8 : (100.0 + std::max(0.0, p_x - 20.0) * 0.26 + 0.04 * p_z);
            s.grad_x = (p_x > 20.0) ? 0.26 : 0.0;
            s.grad_z = 0.04;
            s.slope = std::hypot(s.grad_x, s.grad_z);
            s.dominant_cover = 4;
            return s;
        }
    } creek_probe;

    {
        HumanSurface surf;
        BuildingWorld bld;
        ClusterDemandSpec spec;
        spec.cluster_id = 30;
        spec.seed = 777;
        spec.anchor_x = 0.0;
        spec.anchor_z = 0.0;
        spec.circulation_tier = CirculationTier::Tier3_PierAndBridge;
        spec.condition = ClusterCondition::RuinedWalls;
        spec.mandatory_targets.push_back({ 30.0, 0.0 }); // 溪东岸山脚必连点，迫使 Tier3 架设跨溪木栈桥！
        for (uint32_t h = 1; h <= 3; ++h) {
            CompoundDemand cd;
            cd.household_id = h;
            cd.indoor_rooms = 2;
            cd.facilities.push_back({ "wooden_chest", 40.0, "millet", 25.0, 0.1 });
            spec.compounds.push_back(std::move(cd));
        }
        spec.standalone_facilities.push_back({ "bulk_granary", true, 2, 2, 300.0, "millet", 260.0, BuildMaterial::BrickStone });

        const GrownClusterResult res = grow_building_cluster(creek_probe, spec, surf, bld);
        bool bridged = false;
        for (const CirculationSegment &seg : res.circulation.segments) {
            if (seg.has_wooden_bridge) bridged = true;
        }
        check(bridged && !res.circulation.bridge_commands.empty(),
                "Tier3_PierAndBridge 遇浅溪自动架设 0 截断河槽的 StiltPiers 木栈桥连通两岸");

        int breach_walls = 0;
        for (const auto &kv : bld.walls()) {
            if (kv.second.effective_kind() == WallKind::BreachHole) ++breach_walls;
        }
        bool any_abandoned_mark = false;
        for (const auto &kv : surf.marks()) {
            if (kv.second.abandoned && kv.second.stage() >= SuccessionStage::MidShrub) {
                any_abandoned_mark = true;
            }
        }
        check(breach_walls > 0 && any_abandoned_mark && !bld.debris_piles().empty(),
                "RuinedWalls 废弃态生成残垣破口、路迹灌丛回侵演替与散装粮仓破壁废墟堆");
    }
}
