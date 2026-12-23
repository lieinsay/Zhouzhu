#include "human/building/building_mesh_gen.h"
#include "human/building/building_world.h"

void test_human_building() {
    std::printf("[human_building]\n");
    using namespace human::building;

    auto make_box_walls = [](std::vector<BuildingCommand> &cmds, int32_t x0, int32_t z0, int32_t w, int32_t d,
                                  int16_t story, double base_y, WallKind wk, BuildMaterial mat) {
        for (int32_t x = x0; x < x0 + w; ++x) {
            EdgeWallPiece wn;
            wn.key = { x, z0, story, WallAxis::NorthEdge };
            wn.base_y_m = base_y;
            wn.kind = wk;
            wn.material = mat;
            cmds.push_back(BuildingCommand::set_wall(wn));

            EdgeWallPiece ws = wn;
            ws.key = { x, z0 + d, story, WallAxis::NorthEdge };
            cmds.push_back(BuildingCommand::set_wall(ws));
        }
        for (int32_t z = z0; z < z0 + d; ++z) {
            EdgeWallPiece ww;
            ww.key = { x0, z, story, WallAxis::WestEdge };
            ww.base_y_m = base_y;
            ww.kind = wk;
            ww.material = mat;
            cmds.push_back(BuildingCommand::set_wall(ww));

            EdgeWallPiece we = ww;
            we.key = { x0 + w, z, story, WallAxis::WestEdge };
            cmds.push_back(BuildingCommand::set_wall(we));
        }
    };

    // 1. 山坡 0 改地吊脚木屋宅院：堂屋(3x2) + 卧房(2x2) + 阁楼(2x2 二层) + 敞口前廊(3x1) + 篱笆前院(3x2)
    BuildingWorld world;
    std::vector<BuildingCommand> cmds;
    const double base_y = 120.0;

    // 堂屋 [0..2, 0..1] + 卧房 [3..4, 0..1]（0 层，吊脚木桩架空 StiltPiers）
    for (int32_t z = 0; z < 2; ++z) {
        for (int32_t x = 0; x < 5; ++x) {
            CellPiece cp;
            cp.cell = { x, z, 0 };
            cp.base_y_m = base_y;
            cp.foundation = FoundationKind::StiltPiers;
            cp.roof = (x < 2) ? RoofKind::None : RoofKind::GableNS; // [0..1, 0..1] 上方有二层阁楼楼板遮顶
            cp.stair = (x == 1 && z == 0) ? StairKind::StairN : StairKind::None;
            cp.material = BuildMaterial::Timber;
            cmds.push_back(BuildingCommand::set_cell(cp));
        }
    }
    make_box_walls(cmds, 0, 0, 3, 2, 0, base_y, WallKind::SolidWall, BuildMaterial::Timber);
    make_box_walls(cmds, 3, 0, 2, 2, 0, base_y, WallKind::SolidWall, BuildMaterial::Timber);

    // 堂屋与卧房之间的内门 (x=3, z=0, WestEdge)，堂屋南墙窗户与入户内门，卧房东墙预留水轮传动轴穿墙孔
    {
        EdgeWallPiece inner_door;
        inner_door.key = { 3, 0, 0, WallAxis::WestEdge };
        inner_door.base_y_m = base_y;
        inner_door.kind = WallKind::Doorway;
        cmds.push_back(BuildingCommand::set_wall(inner_door));

        EdgeWallPiece hall_door = inner_door;
        hall_door.key = { 1, 2, 0, WallAxis::NorthEdge };
        cmds.push_back(BuildingCommand::set_wall(hall_door));

        EdgeWallPiece hall_win = inner_door;
        hall_win.key = { 0, 2, 0, WallAxis::NorthEdge };
        hall_win.kind = WallKind::Window;
        cmds.push_back(BuildingCommand::set_wall(hall_win));

        EdgeWallPiece shaft_hole = inner_door;
        shaft_hole.key = { 5, 1, 0, WallAxis::WestEdge };
        shaft_hole.kind = WallKind::FacilityPassThrough;
        shaft_hole.pass_slot = PassThroughSlot::WaterwheelShaft;
        cmds.push_back(BuildingCommand::set_wall(shaft_hole));
    }

    // 二层阁楼 [0..1, 0..1, story=1]
    for (int32_t z = 0; z < 2; ++z) {
        for (int32_t x = 0; x < 2; ++x) {
            CellPiece cp;
            cp.cell = { x, z, 1 };
            cp.base_y_m = base_y;
            cp.roof = RoofKind::GableNS;
            cp.material = BuildMaterial::Timber;
            cmds.push_back(BuildingCommand::set_cell(cp));
        }
    }
    make_box_walls(cmds, 0, 0, 2, 2, 1, base_y, WallKind::SolidWall, BuildMaterial::Timber);

    // 堂屋门外半敞前廊 [0..2, z=2]（有披水顶，南侧无墙向院子敞开 -> CoveredPorch）
    for (int32_t x = 0; x < 3; ++x) {
        CellPiece cp;
        cp.cell = { x, 2, 0 };
        cp.base_y_m = base_y;
        cp.foundation = FoundationKind::StiltPiers;
        cp.roof = RoofKind::LeanToS;
        cp.material = BuildMaterial::ThatchWood;
        cmds.push_back(BuildingCommand::set_cell(cp));
    }
    {
        EdgeWallPiece pw;
        pw.key = { 0, 2, 0, WallAxis::WestEdge };
        pw.base_y_m = base_y;
        pw.kind = WallKind::SolidWall;
        cmds.push_back(BuildingCommand::set_wall(pw));
        pw.key = { 3, 2, 0, WallAxis::WestEdge };
        cmds.push_back(BuildingCommand::set_wall(pw));
    }

    // 前院 [0..2, z=3..4]：东西南三面矮篱笆 Fence，南面正中设院门 Doorway（夜间门禁 NightCurfew）
    for (int32_t z = 3; z <= 4; ++z) {
        EdgeWallPiece fw;
        fw.key = { 0, z, 0, WallAxis::WestEdge };
        fw.base_y_m = base_y;
        fw.kind = WallKind::Fence;
        cmds.push_back(BuildingCommand::set_wall(fw));
        fw.key = { 3, z, 0, WallAxis::WestEdge };
        cmds.push_back(BuildingCommand::set_wall(fw));
    }
    for (int32_t x = 0; x < 3; ++x) {
        EdgeWallPiece fs;
        fs.key = { x, 5, 0, WallAxis::NorthEdge };
        fs.base_y_m = base_y;
        fs.kind = (x == 1) ? WallKind::Doorway : WallKind::Fence;
        fs.lock_mode = DoorLockMode::NightCurfew;
        cmds.push_back(BuildingCommand::set_wall(fs));
    }

    // 另建一间四面实墙封死的孤立密室 [10, 10, 0]（验证 O(1) 物理死路排除）
    {
        CellPiece secret;
        secret.cell = { 10, 10, 0 };
        secret.base_y_m = base_y;
        secret.roof = RoofKind::Flat;
        secret.material = BuildMaterial::BrickStone;
        cmds.push_back(BuildingCommand::set_cell(secret));
        make_box_walls(cmds, 10, 10, 1, 1, 0, base_y, WallKind::SolidWall, BuildMaterial::BrickStone);
    }

    // 防抖测试：先不 flush 提交全部构件，确认仅标脏区块，帧末一次 flush_dirty 合并重判
    const BuildingFlushReport pre_rep = world.apply_batch(cmds, /*p_flush_now=*/false);
    check(pre_rep.dirty_chunks_flushed == 0 && world.has_dirty_topology(), "p_flush_now=false 仅标脏 32 m 区块，不中途重复重判");
    const BuildingFlushReport flush_rep = world.flush_dirty();
    check(flush_rep.dirty_chunks_flushed >= 1 && !world.has_dirty_topology(), "flush_dirty 帧末一次性合并完成局部房间重判");

    const RoomId hall_rm = world.room_at({ 1, 1, 0 });
    const RoomId bed_rm = world.room_at({ 4, 1, 0 });
    const RoomId attic_rm = world.room_at({ 0, 0, 1 });
    const RoomId porch_rm = world.room_at({ 1, 2, 0 });
    const RoomId yard_rm = world.room_at({ 1, 3, 0 });
    const RoomId secret_rm = world.room_at({ 10, 10, 0 });

    check(hall_rm != 0 && bed_rm != 0 && attic_rm != 0 && porch_rm != 0 && yard_rm != 0 && secret_rm != 0,
            "堂屋、卧房、二层阁楼、前廊、篱笆院坪与孤立密室全部被准确识别");
    check(world.find_room(hall_rm)->kind == RoomKind::EnclosedIndoor &&
                    world.find_room(bed_rm)->kind == RoomKind::EnclosedIndoor &&
                    world.find_room(attic_rm)->kind == RoomKind::EnclosedIndoor,
            "实墙+门窗+穿墙传动轴孔+屋顶/上层楼板正确识别为 EnclosedIndoor");
    check(world.find_room(porch_rm)->kind == RoomKind::CoveredPorch, "有顶且向院内敞开的前廊识别为 CoveredPorch");
    check(world.find_room(yard_rm)->kind == RoomKind::OpenCourtyard, "无顶篱笆围合前院识别为 OpenCourtyard");
    check(world.find_room(hall_rm)->shield.rain_shield == 1.0f &&
                    world.find_room(porch_rm)->shield.rain_shield >= 0.8f &&
                    world.find_room(yard_rm)->shield.rain_shield == 0.0f,
            "三类空间的遮雨保温护盾分级符合物理规律");

    // 套间（Suite）自动归组：堂屋+卧房+阁楼+前廊+前院共用院门，必须自动归为同一个 Suite！
    const SuiteId home_suite = world.find_room(hall_rm)->suite_id;
    check(home_suite != 0 &&
                    world.find_room(bed_rm)->suite_id == home_suite &&
                    world.find_room(attic_rm)->suite_id == home_suite &&
                    world.find_room(porch_rm)->suite_id == home_suite &&
                    world.find_room(yard_rm)->suite_id == home_suite &&
                    world.find_room(secret_rm)->suite_id != home_suite,
            "内部通过门/廊/院/楼梯连通的一家人 5 处空间自动归组为同一宅院套间（Suite）");
    const RecognizedSuite *suite_obj = world.find_suite(home_suite);
    check(suite_obj && suite_obj->room_ids.size() == 5 && suite_obj->exterior_entry_portals.size() == 1,
            "宅院套间准确识别出唯一对外入户院门");

    // 2. 物理连通分量 vs 动态门锁严格分家（锁门 0 刷图）
    check(world.portal_graph().are_physically_connected(hall_rm, world.region_at({ 1, 7, 0 })) &&
                    world.portal_graph().are_physically_connected(attic_rm, bed_rm) &&
                    !world.portal_graph().are_physically_connected(hall_rm, secret_rm),
            "物理死路（实墙密室）通过 connected_component_id O(1) 直接排除，跨层阁楼物理连通");

    const uint64_t gen_before_lock = world.topology_generation();
    const PortalId gate_portal = suite_obj->exterior_entry_portals.front();
    VisitorContext outsider{ 10, /*home_suite_id=*/0, 0, false };
    VisitorContext resident{ 11, /*home_suite_id=*/home_suite, 0, false };
    check(world.can_pass_portal(outsider, gate_portal, 12.0) && !world.can_pass_portal(outsider, gate_portal, 23.0) &&
                    world.can_pass_portal(resident, gate_portal, 23.0),
            "夜间打烊门禁（NightCurfew）：白天对外人开放，深夜拒外人但放行本套间住户");

    const BuildingFlushReport lock_rep = world.apply(
            BuildingCommand::set_door_lock({ 1, 5, 0, WallAxis::NorthEdge }, DoorLockMode::HardLocked), true);
    check(world.topology_generation() == gen_before_lock && lock_rep.dirty_chunks_flushed == 0 &&
                    lock_rep.lock_changed_portals.size() == 1 && lock_rep.lock_changed_portals[0] == gate_portal,
            "切换 HardLocked 硬锁死绝不重建门户连通图（topology_generation 不变、0 脏块重扫）");
    check(world.portal_graph().are_physically_connected(hall_rm, world.region_at({ 1, 7, 0 })) &&
                    !world.can_pass_portal(resident, gate_portal, 12.0),
            "硬锁门不改变物理连通分量号，仅在 can_pass 动态拦截");
    world.apply(BuildingCommand::set_door_lock({ 1, 5, 0, WallAxis::NorthEdge }, DoorLockMode::Open), true);

    // 迷宫真实步程搜索：卧房 (4,0,0) 与其墙外紧邻格 (5,0,0) 直线仅隔 2m，但隔着实墙必须绕堂屋->前廊->前院->院门出去！
    const PortalRouteResult route = world.find_walk_route({ 4, 0, 0 }, { 5, 0, 0 }, 80.0, &outsider, 12.0);
    check(route.reachable && route.walk_distance_m > 10.0 && route.portal_path.size() >= 3,
            "真实步程寻路不穿墙画假圆，沿卧房门->堂屋门->前廊->院门绕行累加真实距离");
    const PortalRouteResult cut_route = world.find_walk_route({ 4, 0, 0 }, { 5, 0, 0 }, 6.0, &outsider, 12.0);
    check(!cut_route.reachable, "超出人力搬运步程上限时在门户图上提前截断");

    // 3. 三种统一设施形态（室内摆件 / 独立大构筑物 / 封闭体容积散装仓）与破墙外泄 DebrisPile
    // 形态 1：卧房内木箱
    Facility chest;
    chest.id = 1;
    chest.kind_key = "wooden_chest";
    chest.form = FacilityForm::IndoorPlaced;
    chest.anchor_cell = { 4, 1, 0 };
    chest.base_y_m = base_y;
    chest.base_capacity = 50.0;
    chest.stocks["dried_grain"] = 30.0;

    // 形态 2：院外荒野独立高脚圆粮囤（自带防雨外壳，无需外包房间）
    Facility outdoor_silo;
    outdoor_silo.id = 2;
    outdoor_silo.kind_key = "granary_silo";
    outdoor_silo.form = FacilityForm::StandaloneStructure;
    outdoor_silo.anchor_cell = { -5, 2, 0 };
    outdoor_silo.span_x = 2;
    outdoor_silo.span_z = 2;
    outdoor_silo.base_y_m = base_y;
    outdoor_silo.base_capacity = 240.0;
    outdoor_silo.built_in_shield = { 1.0f, 0.85f, 0.90f };

    // 形态 3：砌一间 2x2 砖石密封粮仓 [8..9, 0..1, 0] 并装上溜粮闸口（激活三维体容积）
    std::vector<BuildingCommand> fac_cmds = {
        BuildingCommand::upsert_facility(chest),
        BuildingCommand::upsert_facility(outdoor_silo),
    };
    for (int32_t z = 0; z < 2; ++z) {
        for (int32_t x = 8; x < 10; ++x) {
            CellPiece cp;
            cp.cell = { x, z, 0 };
            cp.base_y_m = base_y;
            cp.foundation = FoundationKind::PlinthBase;
            cp.roof = RoofKind::Flat;
            cp.material = BuildMaterial::BrickStone;
            fac_cmds.push_back(BuildingCommand::set_cell(cp));
        }
    }
    make_box_walls(fac_cmds, 8, 0, 2, 2, 0, base_y, WallKind::SolidWall, BuildMaterial::BrickStone);
    {
        EdgeWallPiece sluice_wall;
        sluice_wall.key = { 8, 0, 0, WallAxis::NorthEdge };
        sluice_wall.base_y_m = base_y;
        sluice_wall.kind = WallKind::FacilityPassThrough;
        sluice_wall.pass_slot = PassThroughSlot::ChuteSlide;
        sluice_wall.material = BuildMaterial::BrickStone;
        fac_cmds.push_back(BuildingCommand::set_wall(sluice_wall));

        Facility bulk_gate;
        bulk_gate.id = 3;
        bulk_gate.kind_key = "bulk_sluice_gate";
        bulk_gate.form = FacilityForm::EnclosedVolume;
        bulk_gate.anchor_cell = { 8, -1, 0 }; // 站在仓外北侧接粮
        bulk_gate.gate_edge = sluice_wall.key;
        bulk_gate.base_y_m = base_y;
        fac_cmds.push_back(BuildingCommand::upsert_facility(bulk_gate));
    }
    world.apply_batch(fac_cmds, true);

    check(world.find_facility(1)->bound_room_id != 0 && world.find_facility(1)->effective_shield.rain_shield == 1.0f,
            "室内木箱自动借用所在卧房的满额防雨护盾");
    check(world.find_facility(2)->bound_room_id == 0 && world.find_facility(2)->effective_shield.rain_shield == 1.0f,
            "露天独立高脚圆粮囤无需外包房间，自身具备防风雨护盾");
    const double expected_bulk_cap = 4.0 * (CELL_M * CELL_M) * STORY_H_M * BuildingWorld::BULK_PACKING_UNITS_PER_M3;
    check(world.find_facility(3)->volume_containment_intact &&
                    std::abs(world.find_facility(3)->effective_capacity() - expected_bulk_cap) < 1e-6,
            "封闭体容积粮仓按房间真实三维净空体积自动激活巨型储量上限");

    // 往体容积粮仓灌入 300 单位粟米，然后砸破粮仓东墙 -> 验证护盾降级、容量失效与质量守恒外泄为 DebrisPile！
    world.apply(BuildingCommand::adjust_stock(3, "millet", 300.0), true);
    check(std::abs(world.find_facility(3)->stock_of("millet") - 300.0) < 1e-6, "体容积粮仓成功存入 300 单位散装粟米");
    const BuildingFlushReport breach_rep = world.apply(
            BuildingCommand::damage_wall({ 10, 0, 0, WallAxis::WestEdge }, 1.5f), true);
    check(breach_rep.spilled_debris_piles == 1 && !world.find_facility(3)->volume_containment_intact,
            "粮仓墙体被砸出 BreachHole 后密封失效并生成 DebrisPile 废墟粮堆");
    double debris_millet = 0.0;
    for (const auto &kv : world.debris_piles()) {
        const auto it = kv.second.items.find("millet");
        if (it != kv.second.items.end()) {
            debris_millet += it->second;
        }
    }
    const double residual_millet = world.find_facility(3)->stock_of("millet");
    check(debris_millet > 200.0 && std::abs((residual_millet + debris_millet) - 300.0) < 1e-6,
            "体容积仓破壁外泄严格遵守物质质量守恒（仓内墙角残堆 + 门外废墟堆 == 300.0）");

    // 掀掉卧房一格屋顶：木箱防雨护盾降级，但木箱与存粮本身不被强制锁死或清空
    world.apply(BuildingCommand::damage_cell({ 4, 1, 0 }, 1.0f, /*p_roof=*/true), true);
    check(world.find_facility(1)->effective_shield.rain_shield < 1.0f &&
                    std::abs(world.find_facility(1)->stock_of("dried_grain") - 300.0 * 0.1) < 1e-6,
            "屋顶破损仅导致房间护盾降级，室内木箱本身不锁死、存货不丢");

    // 4. 三维可进入网格与山坡吊脚桩接地几何检验
    const auto slope_terrain = [&](double x, double z) -> double {
        return base_y - 0.5 - 0.35 * x - 0.20 * z; // 陡坡地形，0 改地！
    };
    const ChunkBuildingMesh mesh = build_chunk_building_mesh(world, Chunk2{ 0, 0 }, slope_terrain);
    check(!mesh.empty() && !mesh.collision_faces.empty() && !mesh.shell_indices.empty() &&
                    mesh.shell_indices.size() < mesh.indices.size(),
            "生成带碰撞的近景可进入三维网格及更精简的远景合批外观壳");
    float min_mesh_y = 1e9f;
    for (size_t i = 1; i < mesh.positions.size(); i += 3) {
        min_mesh_y = std::min(min_mesh_y, mesh.positions[i]);
    }
    check(min_mesh_y <= static_cast<float>(slope_terrain(9.5, 3.5)),
            "0 改地吊脚木桩自动伸长插到陡坡最低处真实自然地面以下，无悬空断腿");

    // 检验院门 (x=1, z=5, NorthEdge -> 世界 x ∈ [2.6, 3.4], z = 10.0, y ∈ [120.2, 122.0]) 无碰撞三角阻挡，人可真实走入！
    bool doorway_blocked = false;
    for (size_t i = 0; i + 8 < mesh.collision_faces.size(); i += 9) {
        const float z_a = mesh.collision_faces[i + 2];
        const float z_b = mesh.collision_faces[i + 5];
        const float z_c = mesh.collision_faces[i + 8];
        if (std::min({ z_a, z_b, z_c }) <= 10.0f && std::max({ z_a, z_b, z_c }) >= 10.0f) {
            const float x_lo = std::min({ mesh.collision_faces[i], mesh.collision_faces[i + 3], mesh.collision_faces[i + 6] });
            const float x_hi = std::max({ mesh.collision_faces[i], mesh.collision_faces[i + 3], mesh.collision_faces[i + 6] });
            const float y_lo = std::min({ mesh.collision_faces[i + 1], mesh.collision_faces[i + 4], mesh.collision_faces[i + 7] });
            const float y_hi = std::max({ mesh.collision_faces[i + 1], mesh.collision_faces[i + 4], mesh.collision_faces[i + 7] });
            if (x_hi > 2.60f && x_lo < 3.40f && y_hi > float(base_y + 0.15) && y_lo < float(base_y + 2.05)) {
                doorway_blocked = true;
                break;
            }
        }
    }
    check(!doorway_blocked, "敞开门洞中央 0.8m × 1.9m 人体通行净空内无任何阻挡碰撞面");

    // 5. 增量指令流重放与紧凑二进制落盘（派生房间/套间/门户图 0 字节落盘）
    std::string error;
    const std::vector<uint8_t> ledger = world.encode_ledger();
    BuildingWorld restored;
    check(BuildingWorld::decode_ledger(ledger.data(), ledger.size(), restored, error) &&
                    restored.rooms().size() == world.rooms().size() &&
                    restored.suites().size() == world.suites().size() &&
                    restored.debris_piles().size() == world.debris_piles().size(),
            "紧凑构件账本落盘重读后即时派生还原全部房间、套间与废墟堆（" + error + "）");

    // 6. 单岛 1,000 室规模下单个 32 m 脏块增量重判性能基准（目标 < 0.2 ms，Debug /RTC1 下放宽安全断言但打印实测值）
    BuildingWorld town;
    std::vector<BuildingCommand> town_cmds;
    town_cmds.reserve(1000 * 6);
    // 铺设 20 × 10 = 200 个 32 m 区块，每块 5 间独立封闭房 = 1,000 间房！
    for (int32_t cz = 0; cz < 10; ++cz) {
        for (int32_t cx = 0; cx < 20; ++cx) {
            for (int r = 0; r < 5; ++r) {
                const int32_t gx = cx * CHUNK_CELLS + r * 3 + 1;
                const int32_t gz = cz * CHUNK_CELLS + 2;
                CellPiece cp;
                cp.cell = { gx, gz, 0 };
                cp.roof = RoofKind::GableNS;
                town_cmds.push_back(BuildingCommand::set_cell(cp));
                make_box_walls(town_cmds, gx, gz, 1, 1, 0, 0.0, WallKind::SolidWall, BuildMaterial::Timber);
                EdgeWallPiece door;
                door.key = { gx, gz + 1, 0, WallAxis::NorthEdge };
                door.kind = WallKind::Doorway;
                town_cmds.push_back(BuildingCommand::set_wall(door));
            }
        }
    }
    town.apply_batch(town_cmds, true);
    check(town.rooms().size() == 1000, "成功构建 1,000 间封闭房规模城镇基准场");

    constexpr int BENCH_ITERS = 20;
    const auto t0 = std::chrono::steady_clock::now();
    for (int iter = 0; iter < BENCH_ITERS; ++iter) {
        // 在中心区块 (cx=10, cz=5) 砸墙再修墙，每次仅触发单个 32 m 脏块增量重判
        const WallEdgeKey target_edge{ 10 * CHUNK_CELLS + 2, 5 * CHUNK_CELLS + 2, 0, WallAxis::WestEdge };
        EdgeWallPiece w;
        w.key = target_edge;
        w.kind = (iter % 2 == 0) ? WallKind::BreachHole : WallKind::SolidWall;
        town.apply(BuildingCommand::set_wall(w), true);
    }
    const double total_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const double avg_ms = total_ms / BENCH_ITERS;
    std::printf("  1000 室城镇单个 32 m 脏块增量重判平均耗时：%.3f ms（Debug 构建）\n", avg_ms);
    check(avg_ms < 2.0 && town.rooms().size() == 1000, "1000 室规模下单个 32 m 脏块增量重判满足毫秒级以下实时响应且不破坏远方房间");
}
