#include "human/surface/human_surface.h"

void test_human_surface() {
    std::printf("[human_surface]\n");
    using namespace human;
    using namespace human::surface;

    // 1. 真实开局岛群（#6068）纯净自然基线恢复：不改磁盘原文件，内存中清除烘死的可耕地(7)/梯田(8)且无旧码头/船坞变形
    const std::string dir = group_dir(START);
    WorldGrid natural_grid;
    std::string error;
    const std::string raw_terrain = read_bytes(dir + "/terrain.bin");
    check(!raw_terrain.empty() && parse_world_grid(reinterpret_cast<const uint8_t *>(raw_terrain.data()), raw_terrain.size(), natural_grid, error),
            "读开局岛群 terrain.bin（" + error + "）");
    int baked_cultivated = 0;
    for (uint8_t lc : natural_grid.landcover) {
        if (lc == 7 || lc == 8) {
            ++baked_cultivated;
        }
    }
    check(baked_cultivated > 0, "仓库原始 terrain.bin 含历史烘焙的可耕地/梯田格");
    restore_natural_landcover(natural_grid);
    int left_cultivated = 0;
    for (uint8_t lc : natural_grid.landcover) {
        if (lc == 7 || lc == 8) {
            ++left_cultivated;
        }
    }
    check(left_cultivated == 0, "restore_natural_landcover 将内存中全部烘焙农田还原为原始自然植被");

    const std::vector<WorldIsland> islands = { { 0, 260.0, 24.0, 120.0, 2000.0 }, { 1, 240.0, 22.0, 110.0, 1800.0 } };
    WorldTerrain terrain(natural_grid, islands, uint64_t(START));
    check(terrain.get_surface_overlay() == nullptr, "默认新建 WorldTerrain 不挂任何人类地表叠层（100% 纯自然）");

    // 在主岛找一处长树的纯自然陆地点做留痕叠加与撤账可逆性验证
    double probe_x = 0.0, probe_z = 0.0, raw_y = 0.0;
    bool found_forest = false;
    for (int i = 8; i + 8 < natural_grid.rows && !found_forest; i += 4) {
        for (int j = 8; j + 8 < natural_grid.cols && !found_forest; j += 4) {
            const size_t k = size_t(i) * size_t(natural_grid.cols) + size_t(j);
            if (natural_grid.island[k] == 0 && natural_grid.shore[k] > 80.0f && natural_grid.landcover[k] == 4) {
                const double x = natural_grid.x0 + (double(j) + 0.5) * natural_grid.res;
                const double z = natural_grid.z0 + (double(i) + 0.5) * natural_grid.res;
                double y = 0.0;
                if (terrain.surface(x, z, y) && terrain.cover(x, z).dominant() == 4) {
                    probe_x = x;
                    probe_z = z;
                    raw_y = y;
                    found_forest = true;
                }
            }
        }
    }
    check(found_forest, "在开局岛群找到纯自然原生林地采样点");
    const CoverMix raw_cover = terrain.cover(probe_x, probe_z);

    ResourceData empty_res;
    ResourcePlan empty_plan;
    WorldSites empty_sites;
    ResourceScatter scatter(terrain, empty_sites, empty_res, empty_plan, uint64_t(START));
    const ScatterChunkKey probe_sc = scatter.chunk_at(probe_x, probe_z);
    const size_t raw_trees = scatter.chunk(probe_sc).size();
    check(raw_trees > 0, "纯自然林地采样块内存在原生树木/灌木散布");

    // 2. 0 改地清树掩码（ClearMask）：高程与地皮 0 变化，仅抑制散布；撤账后 100% 恢复
    HumanSurface surface;
    check(surface.empty() && surface.snapshot() == nullptr && surface.fold_state() == sim::FoldState::Dormant,
            "空 HumanSurface 处于 Dormant 零开销态且快照为空");

    SurfaceMark clear_mark;
    clear_mark.id = 101;
    clear_mark.kind = MarkKind::ClearMask;
    clear_mark.x = probe_x;
    clear_mark.z = probe_z;
    clear_mark.half_length_m = 40.0;
    clear_mark.half_width_m = 40.0;
    clear_mark.blend_m = 2.0;
    const ApplyReport rep_clear = surface.apply(SurfaceCommand::upsert(clear_mark));
    check(rep_clear.changed && rep_clear.revision == 1 && !rep_clear.dirty_chunks_32m.empty(),
            "提交 ClearMask 递增版本号并输出 32 m 脏块");

    terrain.set_surface_overlay(surface.snapshot());
    double clear_y = 0.0;
    check(terrain.surface(probe_x, probe_z, clear_y) && std::abs(clear_y - raw_y) < 1e-9,
            "0 改地 ClearMask 严格不改变原始地形高程");
    const CoverMix clear_cover = terrain.cover(probe_x, probe_z);
    check(std::abs(clear_cover.w[4] - raw_cover.w[4]) < 1e-6f, "ClearMask 不染色原始林地地皮");
    check(terrain.clears_scatter(probe_x, probe_z, 1.0) && scatter.chunk(probe_sc).size() < raw_trees,
            "ClearMask 抑制覆盖范围内的天然乔木散布");

    // 3. 踩踏小径（PathTrace）、顺坡开垦地皮（CultivatedCover）与可选台基土方（PlatformGrading）
    SurfaceMark path_mark;
    path_mark.id = 102;
    path_mark.kind = MarkKind::PathTrace;
    path_mark.half_width_m = 2.5;
    path_mark.blend_m = 2.0;
    path_mark.paving_grade = 0.7f;
    path_mark.polyline = { { probe_x - 25.0, probe_z }, { probe_x + 25.0, probe_z } };

    SurfaceMark field_mark;
    field_mark.id = 103;
    field_mark.kind = MarkKind::CultivatedCover;
    field_mark.x = probe_x;
    field_mark.z = probe_z + 24.0;
    field_mark.half_length_m = 12.0;
    field_mark.half_width_m = 12.0;
    field_mark.blend_m = 3.0;
    field_mark.terrace_cover = true;

    SurfaceMark pad_mark;
    pad_mark.id = 104;
    pad_mark.kind = MarkKind::PlatformGrading;
    pad_mark.x = probe_x + 48.0;
    pad_mark.z = probe_z;
    pad_mark.half_length_m = 10.0;
    pad_mark.half_width_m = 8.0;
    pad_mark.target_y = raw_y + 3.5;
    pad_mark.slope_grade = 0.5;
    pad_mark.blend_m = 4.0;
    pad_mark.exclude_water = true;
    pad_mark.zone_flags = TerrainSurfaceOverlay::ZONE_APRON;

    const ApplyReport rep_batch = surface.apply_batch({
            SurfaceCommand::upsert(path_mark),
            SurfaceCommand::upsert(field_mark),
            SurfaceCommand::upsert(pad_mark),
    });
    check(rep_batch.changed && surface.mark_count() == 4 && surface.revision() == 4, "批量写入小径、顺坡梯田与台基土方");
    terrain.set_surface_overlay(surface.snapshot());

    const TerrainSample field_raw = terrain.sample_raw(probe_x, probe_z + 24.0);
    double field_now_y = 0.0;
    check(field_raw.land &&
                    terrain.surface(probe_x, probe_z + 24.0, field_now_y) &&
                    std::abs(field_now_y - field_raw.top) < 1e-9,
            "顺坡 CultivatedCover 0 改地依附原始坡面");
    check(terrain.cover(probe_x, probe_z + 24.0).dominant() == 8, "顺坡梯田留痕将地表材质混合切为梯田(8)");
    check(terrain.cover(probe_x, probe_z).w[4] < raw_cover.w[4], "踩踏小径降低路心林地权重并混入裸岩/碎石路基");

    double pad_y = 0.0;
    check(terrain.surface(pad_mark.x, pad_mark.z, pad_y) && std::abs(pad_y - pad_mark.target_y) < 1e-4,
            "可选 PlatformGrading 精确整平台基高程");
    check(terrain.excludes_water(pad_mark.x, pad_mark.z) &&
                    (terrain.surface_zones(pad_mark.x, pad_mark.z, 1.0) & TerrainSurfaceOverlay::ZONE_APRON) != 0,
            "台基支持排斥水面与坪区碰撞标记");

    // 4. 增量指令重放（Delta Replay）与紧凑二进制持久化（0 派生缓存落盘）
    const SurfaceDeltaBatch deltas = surface.take_pending_deltas();
    const std::vector<uint8_t> delta_bytes = encode_surface_delta_batch(deltas);
    SurfaceDeltaBatch decoded_deltas;
    check(decode_surface_delta_batch(delta_bytes.data(), delta_bytes.size(), decoded_deltas, error),
            "增量指令流编解码无损（" + error + "）");
    HumanSurface replica;
    ApplyReport replica_rep;
    check(replica.apply_delta_batch(decoded_deltas, replica_rep, error) &&
                    replica.revision() == surface.revision() && replica.mark_count() == surface.mark_count(),
            "从增量指令流事务重放后副本状态与主账完全一致");

    const std::vector<uint8_t> ledger_bytes = surface.encode_ledger();
    check(ledger_bytes.size() < 640, "4 笔留痕紧凑二进制落盘小于 640 字节（32 m 派生桶 0 字节落盘）");
    HumanSurface loaded;
    check(HumanSurface::decode_ledger(ledger_bytes.data(), ledger_bytes.size(), loaded, error) &&
                    loaded.mark_count() == 4 &&
                    !loaded.marks_in_chunk(HumanSurface::chunk_of(probe_x, probe_z).cx, HumanSurface::chunk_of(probe_x, probe_z).cz).empty(),
            "紧凑存档读回后在内存即时派生重建 32 m 空间加速桶");

    // 5. 多焦点观察窗（FocusWindows）、飞掠门控与荒废自然演替恢复（Active -> EarlyHerb -> MidShrub -> RestoredForest）
    surface.apply(SurfaceCommand::set_abandoned(103, true, 0.0));
    FocusWindow flyby_focus;
    flyby_focus.x = field_mark.x;
    flyby_focus.z = field_mark.z;
    flyby_focus.y = raw_y + 70.0;
    flyby_focus.ground_y = raw_y;
    flyby_focus.grounded = false;
    flyby_focus.horizontal_speed_mps = 24.0; // 高速飞掠不触发近景展开
    surface.advance(1.0, { flyby_focus }, 100.0);
    check(!surface.is_unfolded() && surface.fold_state() == sim::FoldState::Periodic,
            "空艇高速飞掠不误触近景展开，维持 Periodic 折叠演替态");
    check(std::isfinite(surface.next_guards().threshold),
            "荒废演替期通过 sim::GuardSet::threshold 登记下一演替阶段精确守卫时间");

    FocusWindow foot_focus;
    foot_focus.x = field_mark.x + 10.0;
    foot_focus.z = field_mark.z;
    foot_focus.y = raw_y + 1.7;
    foot_focus.ground_y = raw_y;
    foot_focus.grounded = true;
    foot_focus.horizontal_speed_mps = 2.0;
    surface.advance(1.0, { foot_focus }, 100.0);
    check(surface.is_unfolded() && surface.fold_state() == sim::FoldState::Unfolded,
            "多焦点之一步行进入 60 m 内展开为 Unfolded");

    // 远离至 90 m 外，验证 15 s 冷却门控与 720 天彻底演替回原始森林
    FocusWindow far_focus = foot_focus;
    far_focus.x = field_mark.x + 500.0;
    surface.advance(5.0, { far_focus }, 100.0);
    check(surface.is_unfolded(), "离开 90 m 外但未满 15 s 冷却期时不抖动折叠");
    surface.advance(12.0, { far_focus }, 100.0);
    check(!surface.is_unfolded() && surface.fold_state() == sim::FoldState::Periodic, "满 15 s 冷却期后平稳切回折叠态");

    // 快进 35 天 -> EarlyHerb，200 天 -> MidShrub，750 天 -> RestoredForest
    surface.advance(35.0 * 100.0, {}, 100.0);
    check(surface.find_mark(103)->stage() == SuccessionStage::EarlyHerb, "荒废满 30 天进入草本回侵期（EarlyHerb）");
    surface.advance(170.0 * 100.0, {}, 100.0);
    check(surface.find_mark(103)->stage() == SuccessionStage::MidShrub, "荒废满 180 天进入灌丛回侵期（MidShrub）");
    surface.advance(550.0 * 100.0, {}, 100.0);
    check(surface.find_mark(103)->stage() == SuccessionStage::RestoredForest &&
                    surface.find_mark(103)->effective_intensity() == 0.0f &&
                    surface.fold_state() == sim::FoldState::Steady &&
                    !std::isfinite(surface.next_guards().threshold),
            "荒废满 720 天彻底演替回原始山林并停止周期推进（Steady 零演替开销）");
    terrain.set_surface_overlay(surface.snapshot());
    check(terrain.cover(field_mark.x, field_mark.z).dominant() != 8, "彻底演替恢复后梯田地皮完全消退回原生植被");

    // 6. 撤账即 100% 恢复原始自然地貌与原生树木散布
    surface.apply(SurfaceCommand::clear_all());
    check(surface.empty() && surface.snapshot() == nullptr, "clear_all 撤空账本后快照归空");
    terrain.set_surface_overlay(surface.snapshot());
    const TerrainSample restored_pad_raw = terrain.sample_raw(pad_mark.x, pad_mark.z);
    double restored_y = 0.0, restored_pad_now = 0.0;
    check(terrain.surface(probe_x, probe_z, restored_y) && std::abs(restored_y - raw_y) < 1e-12 &&
                    restored_pad_raw.land &&
                    terrain.surface(pad_mark.x, pad_mark.z, restored_pad_now) &&
                    std::abs(restored_pad_now - restored_pad_raw.top) < 1e-12,
            "撤账后台基与采样点高程 100% 逐位恢复原始自然地形");
    const CoverMix restored_cover = terrain.cover(probe_x, probe_z);
    for (int c = 0; c < COVER_CLASSES; ++c) {
        check(std::abs(restored_cover.w[c] - raw_cover.w[c]) < 1e-7f, "撤账后地表材质权重逐通道 100% 恢复");
    }
    check(scatter.chunk(probe_sc).size() == raw_trees, "撤账后天然树木/灌木散布数量 100% 恢复");

    // 7. 进程内生成默认纯自然校验：planet_state(cfg, 42) 默认不跑政治诸邦与旧聚落开垦
    GenConfig cfg;
    check(parse_gen_config(read_bytes(std::string(ZHOUZHU_SOURCE_DIR) + "/game/planet/seed42/config.tsv"), cfg, error),
            "读 config.tsv（" + error + "）");
    cfg.island.num["watershed.group_refinement"] = 0.0; // 单测快速验证纯自然 ①–④ 与无聚落岛群导出，不跑多年流域床面预热
    cfg.sha1 += ":no-watershed"; // 区分原地改写后的配置，避免命中前面测试缓存的原始 watershed 配置
    const auto natural_ps = gen_core::planet_state(cfg, 42);
    check(!natural_ps->legacy_society && natural_ps->society.polity.states.empty() && natural_ps->society.polity.pop.empty(),
            "默认 planet_state(cfg, 42) 不生成任何政治诸邦与预设人口");
    const auto natural_group = gen_core::generate_group(*natural_ps, NEIGHBOR);
    check(!natural_group.has_settle, "纯自然模式生成的岛群不跑旧步骤⑤ build_settlements");
    int gen_cultivated = 0;
    for (size_t k = 0; k < natural_group.landcover.size(); ++k) {
        if (natural_group.landcover.v[k] == 7 || natural_group.landcover.v[k] == 8) {
            ++gen_cultivated;
        }
    }
    check(gen_cultivated == 0, "纯自然模式生成的岛群含 0 格可耕地/梯田人文染色");
    gen_export::GroupMeta gm;
    gm.node = NEIGHBOR;
    gm.seed = 42;
    gm.run = "seed42";
    gm.cls = int(natural_ps->world.islands.cls[size_t(NEIGHBOR)]);
    gm.tilt_deg = natural_ps->world.planet.axial_tilt_deg;
    const auto exported = gen_export::group_files(natural_group, gm);
    check(exported.sites_tsv.find("\ndock\t") == std::string::npos &&
                    exported.sites_tsv.find("\nvillage\t") == std::string::npos &&
                    exported.sites_tsv.find("\nhamlet\t") == std::string::npos,
            "纯自然导出的 sites.tsv 不含任何码头、村落或散户");
}
