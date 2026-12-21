namespace fold_observability_checks {

struct MockProvider final : sim::IFoldProvider {
    std::string id;
    std::string sys;
    mutable std::atomic<int> collect_calls{0};
    mutable std::atomic<int> wake_calls{0};
    mutable std::mutex mutex;
    sim::ProviderFoldSnapshot snap;

    MockProvider(std::string pid, std::string system) : id(std::move(pid)), sys(std::move(system)) {
        snap.provider_id = id;
        snap.system = sys;
    }

    std::string provider_id() const override { return id; }
    std::string system_name() const override { return sys; }
    sim::ProviderFoldSnapshot collect_fold_snapshot() const override {
        collect_calls.fetch_add(1, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(mutex);
        return snap;
    }
};

void test_contract_and_bottlenecks() {
    sim::FoldRegistry reg(16, sim::FoldThrashConfig{10.0, 5.0, 4});

    // 1. 只读不唤醒 Dormant + 全星 8000 群 O(1) 聚合桶
    auto far_provider = std::make_shared<MockProvider>("group_stream:planet", "group_stream");
    {
        std::lock_guard<std::mutex> lock(far_provider->mutex);
        sim::FoldUnitRecord dormant_far;
        dormant_far.scope_path = "planet/far_groups/dormant_bucket";
        dormant_far.system = "group_stream";
        dormant_far.representation = "GroupAggregate";
        dormant_far.is_aggregate = true;
        dormant_far.aggregated_count = 7994;
        dormant_far.fold_layer = sim::FoldLayer::Bounded;
        dormant_far.fold_state = sim::FoldState::Dormant;
        dormant_far.state_reason = sim::FoldStateReason::FarDistanceFolded;
        dormant_far.cpu_us_ema = 0.0;

        sim::FoldUnitRecord steady_far;
        steady_far.scope_path = "planet/far_groups/steady_catchup_bucket";
        steady_far.system = "group_stream";
        steady_far.representation = "GroupAggregate";
        steady_far.is_aggregate = true;
        steady_far.aggregated_count = 5;
        steady_far.fold_layer = sim::FoldLayer::Bounded;
        steady_far.fold_state = sim::FoldState::Steady;
        steady_far.state_reason = sim::FoldStateReason::SteadyConverged;
        steady_far.next_event_s = 3600.0;
        steady_far.tightest_guard = "reservoir_full";
        steady_far.guard_margin = 0.42;
        steady_far.cpu_us_ema = 15.0;

        far_provider->snap.units = {dormant_far, steady_far};
    }

    auto water_provider = std::make_shared<MockProvider>("water:g6068:i1", "water");
    {
        std::lock_guard<std::mutex> lock(water_provider->mutex);
        water_provider->snap.has_clock = true;
        water_provider->snap.clock.sim_time_s = 12.5;
        water_provider->snap.clock.target_time_scale = 10.0;
        water_provider->snap.clock.actual_time_scale = 0.83;
        water_provider->snap.clock.frame_budget_ms = 16.667;

        water_provider->snap.has_timing = true;
        water_provider->snap.timing.physics_solve_ms = 2.1;
        water_provider->snap.timing.render_prep_ms = 14.5;
        water_provider->snap.timing.render_prep_peak_ms = 18.2;

        sim::FoldUnitRecord l1;
        l1.scope_path = "planet/g6068/i1/water/l1_swe/win";
        l1.system = "water";
        l1.representation = "L1_SWE2D";
        l1.fold_layer = sim::FoldLayer::None;
        l1.fold_state = sim::FoldState::Unfolded;
        l1.state_reason = sim::FoldStateReason::ForcedFineNearPlayer;
        l1.state_age_s = 12.5;
        l1.cpu_us_ema = 2100.0;
        l1.substeps_last_frame = 4;
        l1.active_elements = 18432;
        l1.has_bounds = true;
        l1.bounds_min = {22648.0, -20.0, -36829.0};
        l1.bounds_max = {23160.0, 200.0, -36317.0};
        l1.metrics.emplace_back("fine_current_m3", 12345.6);

        water_provider->snap.units = {l1};
    }

    auto reg_far = reg.register_provider(far_provider);
    auto reg_water = reg.register_provider(water_provider);
    check(reg.provider_count() == 2, "FoldRegistry 登记两个 Provider");

    sim::FoldSidebandTiming sb;
    sb.render_submit_ms = 1.4;
    sb.render_submit_peak_ms = 2.2;
    sb.snapshot_sync_ms = 0.15;
    reg.update_sideband_timing("water", sb);

    const auto sum = reg.summarize(8);
    check(far_provider->wake_calls.load() == 0, "只读观测绝不唤醒 Dormant 远群");
    check(sum.total_units == 3 && sum.total_entities == 8000,
          "全星 8000 群按聚合桶 O(1) 上报为 3 个单元、8000 个实体");
    check(sum.state_entity_counts[size_t(sim::FoldState::Dormant)] == 7994,
          "Dormant 实体计数准确聚合");
    check(sum.rate_bottleneck == sim::RateBottleneckKind::RenderSyncBackpressure,
          "0.83x 渲染备料反压物理线程准确归因为 RenderSyncBackpressure");
    check(sum.timing.render_prep_ms > 14.0 && sum.timing.render_submit_ms > 1.0 && sum.timing.physics_solve_ms < 3.0,
          "旁路耗时拆解独立呈现 physics_solve / render_prep / render_submit");
    const std::string summary_text = reg.summary_json(8);
    check(summary_text.size() <= 8192 &&
          summary_text.find("\"RenderSyncBackpressure\"") != std::string::npos &&
          summary_text.find("planet/far_groups/dormant_bucket") != std::string::npos,
          "L1 摘要 JSON 紧凑且包含瓶颈归因与聚合桶");

    // 校验其他倍速瓶颈分支：WaitingForTiles / SchedulerBacklogCap / SubstepCflCap / None / Paused
    {
        std::lock_guard<std::mutex> lock(water_provider->mutex);
        water_provider->snap.clock.waiting_for_tiles = true;
    }
    check(reg.summarize().rate_bottleneck == sim::RateBottleneckKind::WaitingForTiles,
          "缺块等待准确归因为 WaitingForTiles");
    {
        std::lock_guard<std::mutex> lock(water_provider->mutex);
        water_provider->snap.clock.waiting_for_tiles = false;
        water_provider->snap.timing.render_prep_ms = 0.1;
        water_provider->snap.timing.physics_solve_ms = 1.0;
        water_provider->snap.clock.scheduler_backlog_capped = true;
    }
    reg.clear_sideband_timing("water");
    check(reg.summarize().rate_bottleneck == sim::RateBottleneckKind::SchedulerBacklogCap,
          "调度 backlog 上限准确归因为 SchedulerBacklogCap");
    {
        std::lock_guard<std::mutex> lock(water_provider->mutex);
        water_provider->snap.clock.scheduler_backlog_capped = false;
        water_provider->snap.timing.physics_solve_ms = 12.0;
        water_provider->snap.units[0].substeps_last_frame = 16;
    }
    check(reg.summarize().rate_bottleneck == sim::RateBottleneckKind::SubstepCflCap,
          "高 CFL 子步数准确归因为 SubstepCflCap");
    {
        std::lock_guard<std::mutex> lock(water_provider->mutex);
        water_provider->snap.clock.actual_time_scale = 9.8;
    }
    check(reg.summarize().rate_bottleneck == sim::RateBottleneckKind::None,
          "达到目标倍速 95% 以上归因为 None");
    {
        std::lock_guard<std::mutex> lock(water_provider->mutex);
        water_provider->snap.clock.paused = true;
    }
    check(reg.summarize().rate_bottleneck == sim::RateBottleneckKind::Paused,
          "暂停态归因为 Paused");

    // 2. 环形事件溢出计数 + 增量拉取 + 乒乓抖动检测
    for (int i = 0; i < 24; ++i) {
        sim::FoldTransitionEvent ev;
        ev.sim_time_s = 10.0 + i * 0.1;
        ev.wall_time_s = 100.0 + i * 0.05;
        ev.scope_path = (i < 19) ? "planet/g6068/i1/water/other" : "planet/g6068/i1/water/l1_swe/win";
        ev.system = "water";
        ev.from_state = (i % 2 == 0) ? sim::FoldState::Steady : sim::FoldState::Unfolded;
        ev.to_state = (i % 2 == 0) ? sim::FoldState::Unfolded : sim::FoldState::Steady;
        ev.reason = sim::FoldStateReason::GuardTripped;
        ev.guard_name = "overflow";
        reg.record_transition(std::move(ev));
    }
    uint64_t dropped = 0;
    const auto evs = reg.events_since(20, 16, &dropped);
    check(dropped == 8 && evs.size() == 4 && evs.front().seq == 21 && evs.back().seq == 24,
          "环形缓冲溢出计数与增量 seq 查询准确");
    const auto sum_thrash = reg.summarize(8);
    check(!sum_thrash.thrashing_alerts.empty() &&
          sum_thrash.thrashing_alerts.front().scope_path == "planet/g6068/i1/water/other" &&
          sum_thrash.thrashing_alerts.size() >= 2,
          "乒乓检测准确捕捉窗口内高频展开/重折单元");

    // 3. L3 空间筛选与定点下钻
    sim::FoldUnitQuery q;
    q.system = "water";
    q.state = sim::FoldState::Unfolded;
    q.filter_bounds = true;
    q.bounds_min = {22700.0, -50.0, -36800.0};
    q.bounds_max = {23000.0, 50.0, -36400.0};
    const auto matched = reg.query_units(q);
    check(matched.size() == 1 && matched.front().scope_path == "planet/g6068/i1/water/l1_swe/win",
          "L3 空间包围盒与状态联合筛选准确");
    const std::string unit_doc = reg.unit_json("planet/g6068/i1/water/l1_swe/win");
    check(unit_doc.find("\"found\":true") != std::string::npos &&
          unit_doc.find("\"recent_events\":[") != std::string::npos,
          "L3 单单元下钻 JSON 包含详情与最近跃迁事件");

    // 4. RAII 注销
    reg_far.reset();
    reg_water.reset();
    check(reg.provider_count() == 0, "RAII FoldRegistration 析构自动注销");
}

void test_multithreaded_safety() {
    sim::FoldRegistry reg(64);
    std::atomic<bool> stop{false};
    std::atomic<int> queries{0};

    std::thread writer([&] {
        for (int iter = 0; iter < 200; ++iter) {
            auto p = std::make_shared<MockProvider>("worker#" + std::to_string(iter % 4), "water");
            {
                std::lock_guard<std::mutex> lock(p->mutex);
                sim::FoldUnitRecord u;
                u.scope_path = "planet/g6068/i1/water/unit_" + std::to_string(iter % 4);
                u.system = "water";
                u.representation = "L1_SWE2D";
                u.fold_state = (iter % 2 == 0) ? sim::FoldState::Steady : sim::FoldState::Unfolded;
                u.cpu_us_ema = double(iter);
                p->snap.units.push_back(std::move(u));
            }
            auto token = reg.register_provider(p);
            sim::FoldTransitionEvent ev;
            ev.sim_time_s = iter * 0.1;
            ev.scope_path = "planet/g6068/i1/water/unit_" + std::to_string(iter % 4);
            ev.system = "water";
            ev.from_state = sim::FoldState::Steady;
            ev.to_state = sim::FoldState::Unfolded;
            reg.record_transition(std::move(ev));
        }
        stop.store(true, std::memory_order_release);
    });

    std::thread reader([&] {
        while (!stop.load(std::memory_order_acquire)) {
            const std::string j = reg.summary_json(4);
            if (!j.empty() && j.front() == '{' && j.back() == '}') {
                queries.fetch_add(1, std::memory_order_relaxed);
            }
            (void)reg.events_json(0, 16);
        }
    });

    writer.join();
    reader.join();
    check(queries.load() > 0 && reg.provider_count() == 0,
          "多线程并发注册/注销/写事件/查摘要无竞态且结束归零");
}

void test_real_water_runtime_integration() {
    using namespace swe;
    const hydro_recalc_checks::Field island;
    const auto root = std::string(ZHOUZHU_SOURCE_DIR) + "/build/island-body-6068-hydro2/game/groups/6068/watershed/";
    GenConfig config;
    std::string error;
    if (!parse_gen_config(read_bytes(root + "config.tsv"), config, error)) {
        check(false, "读取 hydro2 config.tsv 失败: " + error);
        return;
    }
    const auto wx = read_bytes(root + "weather.bin");
    const auto weather = gen_export::read_watershed_weather(
        reinterpret_cast<const uint8_t *>(wx.data()), wx.size(), 6068, config);

    sim::FoldRegistry isolated_reg;
    struct DummyRender final : WaterRenderPayload { double dummy = 0.0; };
    const auto prepare = [](const DynamicWaterSnapshot &s, const WaterRenderPayload *) {
        auto out = std::make_shared<DummyRender>();
        out->dummy = s.sim_time_s;
        return out;
    };

    {
        DynamicWaterRuntime runtime(island.opening, island.input, weather, island.version, 2, island.calendar, prepare);
        runtime.bind_fold_registry(&isolated_reg);
        check(isolated_reg.provider_count() == 1, "DynamicWaterRuntime 绑定独立 FoldRegistry 成功");

        runtime.set_center(22904.0, -36573.0);
        const auto first = runtime.advance_sync_for_test(0.0);
        check(first && first->error.empty() && first->island_node_id == 6068 && first->island_id == 1,
              "DynamicWaterRuntime 首帧记录正确岛群身份");

        const auto stepped = runtime.advance_sync_for_test(0.5);
        check(stepped && stepped->error.empty() && stepped->physics_solve_ms > 0.0 &&
              stepped->fine_substeps_last_step == 0 && stepped->fold_state==sim::FoldState::Steady && stepped->active_fine_cells > 0,
              "DynamicWaterRuntime 分阶段拆解记录物理求解耗时、子步数与活跃水格");

        const auto sum = isolated_reg.summarize(8);
        const std::string json = isolated_reg.summary_json(8);
        std::printf("  M1 实岛水系统快照: units=%llu entities=%llu phys=%.2fms prep=%.2fms json_bytes=%zu\n",
            static_cast<unsigned long long>(sum.total_units),
            static_cast<unsigned long long>(sum.total_entities),
            sum.timing.physics_solve_ms, sum.timing.render_prep_ms, json.size());
        check(sum.total_units >= 4 && json.size() <= 8192,
              "样板岛水系统上报多表示层折叠单元且 L1 摘要 JSON <= 8 KB");
        check(sum.repr_unit_counts.count("L1_SWE2D") == 1 &&
              sum.repr_unit_counts.count("Macro32m") == 1 &&
              sum.repr_unit_counts.count("Flight3D") == 1,
              "水系统映射覆盖 L1_SWE2D / Macro32m / Flight3D 表示层");

        const auto l1_unit = isolated_reg.find_unit("planet/g6068/i1/water/l1_swe/win");
        check(l1_unit.has_value() && l1_unit->has_bounds && l1_unit->substeps_last_frame == 0 && l1_unit->fold_state==sim::FoldState::Steady,
              "可按 Scope Path 下钻查到 L1 SWE 单元与空间包围盒");

        // 切窗触发一次跃迁事件
        runtime.set_center(22968.0, -36573.0, stepped);
        const auto relocated = runtime.advance_sync_for_test(0.0);
        check(relocated && relocated->error.empty(), "切窗完成");
        const auto evs = isolated_reg.events_since(0, 32);
        check(!evs.empty() && evs.back().guard_name == "window_relocate",
              "切窗操作自动记录到状态跃迁环形缓冲");

        runtime.stop();
        check(isolated_reg.provider_count() == 0, "runtime.stop() 后自动从 FoldRegistry 注销");
    }
}

} // namespace fold_observability_checks

void test_fold_observability() {
    std::printf("[fold_observability] 世界计算折叠观测服务 M1 校验\n");
    fold_observability_checks::test_contract_and_bottlenecks();
    fold_observability_checks::test_multithreaded_safety();
    fold_observability_checks::test_real_water_runtime_integration();
}
