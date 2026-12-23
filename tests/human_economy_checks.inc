#include "human/economy/settlement_economy.h"

void test_human_economy() {
    std::printf("[human_economy]\n");
    using namespace human;
    using namespace human::surface;
    using namespace human::building;
    using namespace human::economy;

    // 辅助：搭建一座含封闭车间、封闭仓库（带门）和露天粮箱的测试工坊聚落
    auto setup_workshop = [](HumanSurface &r_surf, BuildingWorld &r_bld, SettlementEconomy &r_econ) {
        std::vector<BuildingCommand> cmds;
        // 仓库房 [0, 0, 0]（南侧 x=0, z=1 开门）
        CellPiece c0;
        c0.cell = { 0, 0, 0 };
        c0.roof = RoofKind::GableNS;
        cmds.push_back(BuildingCommand::set_cell(c0));
        for (CardinalDir s : { CardinalDir::North, CardinalDir::East, CardinalDir::South, CardinalDir::West }) {
            EdgeWallPiece w;
            w.key = edge_of_cell_side(c0.cell, s);
            w.kind = (s == CardinalDir::South) ? WallKind::Doorway : WallKind::SolidWall;
            cmds.push_back(BuildingCommand::set_wall(w));
        }

        // 冶炼工坊房 [3, 0, 0]（南侧开门）
        CellPiece c1;
        c1.cell = { 3, 0, 0 };
        c1.roof = RoofKind::GableNS;
        cmds.push_back(BuildingCommand::set_cell(c1));
        for (CardinalDir s : { CardinalDir::North, CardinalDir::East, CardinalDir::South, CardinalDir::West }) {
            EdgeWallPiece w;
            w.key = edge_of_cell_side(c1.cell, s);
            w.kind = (s == CardinalDir::South) ? WallKind::Doorway : WallKind::SolidWall;
            cmds.push_back(BuildingCommand::set_wall(w));
        }

        // 设施 1：仓库内原料箱（40 铁矿 + 40 木柴）
        Facility raw_box;
        raw_box.id = 1;
        raw_box.kind_key = "raw_chest";
        raw_box.form = FacilityForm::IndoorPlaced;
        raw_box.anchor_cell = { 0, 0, 0 };
        raw_box.base_capacity = 200.0;
        raw_box.stocks["iron_ore"] = 40.0;
        raw_box.stocks["firewood"] = 40.0;
        cmds.push_back(BuildingCommand::upsert_facility(raw_box));

        // 设施 2：工坊内熔炉（2 iron_ore + 2 firewood -> 1 iron_ingot，共够跑 20 炉即断料 Dormant！）
        Facility furnace;
        furnace.id = 2;
        furnace.kind_key = "blast_furnace";
        furnace.form = FacilityForm::IndoorPlaced;
        furnace.anchor_cell = { 3, 0, 0 };
        furnace.base_capacity = 50.0;
        furnace.process.recipe_tag = "smelt_iron";
        furnace.process.inputs = { { "iron_ore", 2.0 }, { "firewood", 2.0 } };
        furnace.process.outputs = { { "iron_ingot", 1.0 } };
        furnace.process.cycle_seconds = 30.0;
        furnace.process.requires_operator = true;
        cmds.push_back(BuildingCommand::upsert_facility(furnace));

        // 设施 3：工坊同屋成品箱（优先协同作用域归仓）
        Facility out_box;
        out_box.id = 3;
        out_box.kind_key = "ingot_chest";
        out_box.form = FacilityForm::IndoorPlaced;
        out_box.anchor_cell = { 3, 0, 0 };
        out_box.base_capacity = 100.0;
        cmds.push_back(BuildingCommand::upsert_facility(out_box));

        // 设施 4：露天无遮蔽粮箱（测试暴雨护盾失效霉变守恒：干粮 -> spoiled_organic）
        Facility exposed_grain;
        exposed_grain.id = 4;
        exposed_grain.kind_key = "open_grain_bin";
        exposed_grain.form = FacilityForm::IndoorPlaced;
        exposed_grain.anchor_cell = { 6, 3, 0 }; // 室外无顶格！
        exposed_grain.base_capacity = 120.0;
        exposed_grain.stocks["dried_grain"] = 50.0;
        exposed_grain.process.rain_spoilage_per_day = 0.24;
        exposed_grain.process.spoiled_item = "spoiled_organic";
        cmds.push_back(BuildingCommand::upsert_facility(exposed_grain));

        r_bld.apply_batch(cmds, true);

        EconomyRules rules;
        rules.day_seconds = 3600.0;
        rules.food_per_agent_per_day = 0.0; // 对拍单测第一段单独锁定生产与霉变守恒
        r_econ.set_rules(rules);
        r_econ.set_bounds(4.0, 2.0, 25.0);

        AgentRecord smith;
        smith.id = 1;
        smith.role_tag = "smith";
        smith.home_cell = { 3, 0, 0 };
        smith.home_suite_id = r_bld.find_room(r_bld.room_at({ 3, 0, 0 }))->suite_id;
        smith.assigned_facility_id = 2;
        r_econ.upsert_agent(smith);
        (void)r_surf;
    };

    // 1. 双轨对拍单测（设计文档 六.4）：逐帧精细展开态（0.5s × 4000 步）vs 远方守卫事件折叠态（2000s 一步跳跃）
    {
        HumanSurface surf_fine, surf_fold;
        BuildingWorld bld_fine, bld_fold;
        SettlementEconomy econ_fine(101), econ_fold(101);
        setup_workshop(surf_fine, bld_fine, econ_fine);
        setup_workshop(surf_fold, bld_fold, econ_fold);

        FocusWindow near_player;
        near_player.viewer_id = 1;
        near_player.x = 4.0;
        near_player.z = 2.0;
        near_player.grounded = true;
        const WeatherForcing rain_wx{ /*is_raining=*/true, 16.0 };

        uint32_t fine_cycles = 0;
        for (int step = 0; step < 4000; ++step) {
            const EconomyStepReport r = econ_fine.advance(0.5, { near_player }, rain_wx, surf_fine, bld_fine);
            fine_cycles += r.cycles_completed;
        }
        const EconomyStepReport fold_rep = econ_fold.advance(2000.0, {}, rain_wx, surf_fold, bld_fold);

        check(econ_fine.is_unfolded() && !econ_fold.is_unfolded(), "双轨分别运行在 Unfolded 逐帧态与远方 Folded 折叠态");
        check(fine_cycles == 20 && fold_rep.cycles_completed == 20, "双轨均精确完成 20 炉冶炼并在耗尽 40 份矿石后自动停机");
        check(econ_fine.find_facility_state(2)->fold_state == sim::FoldState::Dormant &&
                        econ_fold.find_facility_state(2)->fold_state == sim::FoldState::Dormant,
                "耗尽原料后熔炉在双轨下均精确切入 Dormant 贴条休眠态（0 轮询）");

        // 逐项核对控制体物质守恒与淋雨霉变解析一致性
        const double fine_ingot = bld_fine.find_facility(3)->stock_of("iron_ingot") + bld_fine.find_facility(2)->stock_of("iron_ingot");
        const double fold_ingot = bld_fold.find_facility(3)->stock_of("iron_ingot") + bld_fold.find_facility(2)->stock_of("iron_ingot");
        check(std::abs(fine_ingot - 20.0) < 1e-9 && std::abs(fine_ingot - fold_ingot) < 1e-9,
                "双轨对拍：20 份铁锭全部优先归入同房间成品箱且双轨库存逐位一致");

        const double fine_dry = bld_fine.find_facility(4)->stock_of("dried_grain");
        const double fine_spoil = bld_fine.find_facility(4)->stock_of("spoiled_organic");
        const double fold_dry = bld_fold.find_facility(4)->stock_of("dried_grain");
        const double fold_spoil = bld_fold.find_facility(4)->stock_of("spoiled_organic");
        check(fine_spoil > 5.0 && std::abs((fine_dry + fine_spoil) - 50.0) < 1e-9 &&
                        std::abs(fine_dry - fold_dry) < 1e-9 && std::abs(fine_spoil - fold_spoil) < 1e-9,
                "双轨对拍：露天粮箱淋雨霉变质量严格守恒（干粮 + 霉粮 == 50.0）且展开逐帧与折叠一步误差 < 1e-9");

        // 2. 折叠态远程硬锁门原地代数重绑（铁律 3.2.2：锁门绝不触发展开！）
        econ_fold.inject_stock_and_wake(bld_fold, 1, "iron_ore", 20.0);
        econ_fold.inject_stock_and_wake(bld_fold, 1, "firewood", 20.0);
        check(econ_fold.find_facility_state(2)->fold_state == sim::FoldState::Periodic,
                "向 32 m 区块补货后通过订阅贴条即时将 Dormant 熔炉唤醒回 Periodic");

        const BuildingFlushReport lock_rep = bld_fold.apply(
                BuildingCommand::set_door_lock({ 0, 1, 0, WallAxis::NorthEdge }, DoorLockMode::HardLocked), true);
        econ_fold.on_portal_locks_changed(bld_fold, lock_rep.lock_changed_portals);
        check(!econ_fold.is_unfolded() && econ_fold.find_facility_state(2)->fold_state == sim::FoldState::Dormant,
                "远方仓库门 HardLocked 时在折叠态原地微秒级代数断绑并挂门锁唤醒签，绝不展开 3D 场景");

        const BuildingFlushReport unlock_rep = bld_fold.apply(
                BuildingCommand::set_door_lock({ 0, 1, 0, WallAxis::NorthEdge }, DoorLockMode::Open), true);
        econ_fold.on_portal_locks_changed(bld_fold, unlock_rep.lock_changed_portals);
        check(!econ_fold.is_unfolded() && econ_fold.find_facility_state(2)->fold_state == sim::FoldState::Periodic,
                "远方仓库门解锁瞬间通过门锁贴条在折叠态直接唤醒熔炉");

        // 3. O(1) 情境 NPC 相位直投与空艇高速飞掠门限 + IFoldProvider 只读快照
        FocusWindow flyby;
        flyby.viewer_id = 2;
        flyby.x = 4.0;
        flyby.z = 2.0;
        flyby.y = 65.0;
        flyby.ground_y = 0.0;
        flyby.grounded = false;
        flyby.horizontal_speed_mps = 22.0;
        econ_fold.advance(1.0, { flyby }, WeatherForcing{}, surf_fold, bld_fold);
        check(!econ_fold.is_unfolded() && econ_fold.active_npc_poses().empty(),
                "空艇高速高空掠过聚落头顶时不触发逻辑或 NPC 展开");

        econ_fold.advance(1.0, { near_player }, WeatherForcing{ false, 20.0 }, surf_fold, bld_fold);
        check(econ_fold.is_unfolded() && econ_fold.active_npc_poses().size() == 1,
                "玩家落地进入 60 m 内环瞬间通过 O(1) 相位直投生成活跃情境 NPC");

        const sim::ProviderFoldSnapshot fsnap = econ_fold.collect_fold_snapshot();
        check(fsnap.system == "human_economy" && fsnap.units.size() == 1 &&
                        fsnap.units[0].fold_state == sim::FoldState::Unfolded,
                "IFoldProvider 只读上报聚落折叠状态与指标");
    }

    // 4. 砍光林木 -> 伐木设施真实断料休眠 -> 居民自动转职 -> 余粮木料盈余扩建新房 -> 口粮耗尽弃屋荒废全闭环
    {
        HumanSurface surf;
        BuildingWorld bld;
        EconomyRules rules;
        rules.day_seconds = 100.0;
        rules.food_per_agent_per_day = 2.0;
        rules.expand_food_threshold = 80.0;
        rules.expand_timber_threshold = 20.0;
        rules.expand_food_cost = 30.0;
        rules.expand_timber_cost = 10.0;
        rules.abandon_starve_days = 3.0;
        SettlementEconomy econ(202, rules);

        SurfaceMark path;
        path.id = 1;
        path.kind = MarkKind::PathTrace;
        path.polyline = { { 0.0, 0.0 }, { 12.0, 0.0 } };
        surf.apply(SurfaceCommand::upsert(path));

        CellPiece home;
        home.cell = { 0, 0, 0 };
        home.roof = RoofKind::GableNS;
        std::vector<BuildingCommand> cmds = { BuildingCommand::set_cell(home) };
        for (CardinalDir s : { CardinalDir::North, CardinalDir::East, CardinalDir::South, CardinalDir::West }) {
            EdgeWallPiece w;
            w.key = edge_of_cell_side(home.cell, s);
            w.kind = (s == CardinalDir::South) ? WallKind::Doorway : WallKind::SolidWall;
            cmds.push_back(BuildingCommand::set_wall(w));
        }

        // 伐木工棚（从周边自然林班 LocalResourcePool 伐木）
        Facility lumber_camp;
        lumber_camp.id = 10;
        lumber_camp.kind_key = "lumber_camp";
        lumber_camp.form = FacilityForm::StandaloneStructure;
        lumber_camp.anchor_cell = { 3, 2, 0 };
        lumber_camp.base_capacity = 100.0;
        lumber_camp.process.recipe_tag = "cut_timber";
        lumber_camp.process.inputs = { { "standing_tree", 2.0 } };
        lumber_camp.process.outputs = { { "timber", 2.0 } };
        lumber_camp.process.cycle_seconds = 10.0;
        lumber_camp.process.requires_operator = true;
        cmds.push_back(BuildingCommand::upsert_facility(lumber_camp));

        // 备用砖窑（已有黏土，缺人值守）
        Facility brick_kiln;
        brick_kiln.id = 11;
        brick_kiln.kind_key = "brick_kiln";
        brick_kiln.form = FacilityForm::StandaloneStructure;
        brick_kiln.anchor_cell = { -3, 2, 0 };
        brick_kiln.base_capacity = 100.0;
        brick_kiln.stocks["clay"] = 20.0;
        brick_kiln.process.recipe_tag = "bake_brick";
        brick_kiln.process.inputs = { { "clay", 2.0 } };
        brick_kiln.process.outputs = { { "brick", 2.0 } };
        brick_kiln.process.cycle_seconds = 15.0;
        brick_kiln.process.requires_operator = true;
        cmds.push_back(BuildingCommand::upsert_facility(brick_kiln));

        // 储粮木箱（先装满 110 粟米 + 26 木材以触发余粮扩建！）
        Facility granary;
        granary.id = 12;
        granary.kind_key = "granary_chest";
        granary.form = FacilityForm::IndoorPlaced;
        granary.anchor_cell = { 0, 0, 0 };
        granary.base_capacity = 300.0;
        granary.stocks["millet"] = 110.0;
        granary.stocks["timber"] = 26.0;
        cmds.push_back(BuildingCommand::upsert_facility(granary));
        bld.apply_batch(cmds, true);

        LocalResourcePool forest;
        forest.id = 1;
        forest.item = "standing_tree";
        forest.x = 8.0;
        forest.z = 4.0;
        forest.current_stock = 10.0;
        forest.max_stock = 50.0;
        forest.regrowth_per_day = 0.0; // 先关再生，测试玩家砍光树林导致断供转职
        econ.upsert_resource_pool(forest);

        AgentRecord worker;
        worker.id = 1;
        worker.role_tag = "woodcutter";
        worker.home_cell = { 0, 0, 0 };
        worker.assigned_facility_id = 10;
        econ.upsert_agent(worker);

        // 先推进半日：余粮与木材充沛 -> 自动有机扩建一间新房！
        const size_t rooms_before = bld.rooms().size();
        econ.advance(60.0, {}, WeatherForcing{}, surf, bld);
        check(econ.total_expansions() >= 1 && bld.rooms().size() > rooms_before,
                "余粮与木料盈余驱动聚落真实扣减库存并有机扩建新房间与储物箱");

        // 玩家砍光周边剩余树林 -> 推进后伐木场断料休眠，伐木工自动转职去闲置砖窑烧砖！
        econ.deplete_resource_pool(1, 100.0);
        econ.advance(80.0, {}, WeatherForcing{}, surf, bld);
        check(econ.find_facility_state(10)->fold_state == sim::FoldState::Dormant &&
                        econ.total_job_shifts() >= 1 &&
                        econ.agents().at(1).assigned_facility_id == 11,
                "周边林木被砍光后伐木设施真实断料休眠，闲置工人自动转职至砖窑生产");

        // 抽空全部余粮并连续断粮满 3 天 -> 触发弃屋荒废与地表自然演替恢复！
        for (const auto &fkv : bld.facilities()) {
            const double m = fkv.second.stock_of("millet");
            if (m > 0.0) {
                bld.apply(BuildingCommand::adjust_stock(fkv.first, "millet", -m), false);
            }
        }
        econ.advance(400.0, {}, WeatherForcing{}, surf, bld);
        check(econ.total_abandonments() >= 1 && econ.agents().empty() && surf.find_mark(1)->abandoned,
                "口粮耗尽连续饥荒后触发真实弃屋荒废，地表路迹自动切入自然演替恢复山林");

        // 紧凑状态序列化校验（派生 32 m 摘要与绑定边 0 字节落盘）
        const std::vector<uint8_t> saved = econ.encode_state();
        SettlementEconomy loaded(202, rules);
        std::string err;
        check(saved.size() < 256 && loaded.decode_state(saved.data(), saved.size(), err) &&
                        loaded.total_expansions() == econ.total_expansions() &&
                        loaded.total_abandonments() == econ.total_abandonments(),
                "经济折叠器紧凑二进制落盘小于 256 字节且无损恢复（" + err + "）");
    }
}
