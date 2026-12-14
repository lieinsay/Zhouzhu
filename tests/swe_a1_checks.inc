// 解析床和手工栅格只在测试使用。所有读数来自真实 CFL 步进。
namespace swe_checks {
using swe::Grid;
using swe::Solver;
using swe::Source;
using swe::State;
using Sources = std::vector<Source>;

struct Bed : DynamicBedSampler {
    std::function<double(double, double)> height;
    explicit Bed(std::function<double(double, double)> fn) : height(std::move(fn)) {}
    uint64_t terrain_version() const override { return 17; }
    DynamicBedSample sample(double x, double z) const override {
        DynamicBedSample b;
        b.valid_land = true;
        b.bed_y = height(x, z);
        return b;
    }
};

struct Raster : DynamicBedSampler {
    int columns;
    std::vector<DynamicBedSample> data;
    explicit Raster(int cols, int rows) : columns(cols), data(cols * rows) {
        for (auto &b : data) b.valid_land = true;
    }
    uint64_t terrain_version() const override { return 23; }
    DynamicBedSample sample(double x, double z) const override {
        return data.at(int(z) * columns + int(x));
    }
};

double square(double x) { return x * x; }

struct Run {
    Solver &solver;
    double max_depth = 0.0, max_speed = 0.0;
    double worst_residual = 0.0, worst_relative = 0.0;
    explicit Run(Solver &s) : solver(s) { inspect(); }

    void inspect() {
        const auto &a = solver.audit();
        if (a.negative_depth_events || a.nan_inf_events || a.clamped_volume_m3 != 0.0)
            throw std::runtime_error("异常或水深裁零计数非零");
        double depth = 0.0;
        const auto *states = solver.cells().data();
        for (size_t i = 0; i < solver.cells().size(); ++i) {
            const auto &s = states[i];
            if (!(s.h >= 0.0) || !std::isfinite(s.h) || !std::isfinite(s.hu) || !std::isfinite(s.hv))
                throw std::runtime_error("逐格出现负水深或非有限量");
            if (s.h == 0.0 && (s.hu != 0.0 || s.hv != 0.0))
                throw std::runtime_error("干格残留动量");
            if (s.h > 0.0) {
                const double speed = std::sqrt(square(s.hu / s.h) + square(s.hv / s.h));
                if (!std::isfinite(speed)) throw std::runtime_error("速度非有限");
                max_speed = std::max(max_speed, speed);
            }
            max_depth = std::max(max_depth, s.h);
            depth += s.h;
        }
        const double measured = depth * square(solver.grid().cell_m);
        const double scale = std::max(1.0, a.initial_m3 + a.injected_m3 + a.out_m3());
        const double discrepancy = std::abs(measured - a.current_m3);
        const double residual = a.residual_m3();
        if (!(discrepancy <= 1.e-11 * scale && residual <= 1.e-8 * scale &&
              a.boundary_out_m3 >= 0.0 && a.pumped_m3 >= 0.0))
            throw std::runtime_error("独立水量或累计收支超出容差");
        worst_residual = std::max(worst_residual, residual);
        worst_relative = std::max(worst_relative, residual / scale);
    }

    void advance(double seconds, const Sources &sources = {}, const std::function<void()> &observe = {}) {
        const double until = solver.audit().elapsed_s + seconds;
        while (solver.audit().elapsed_s < until) {
            const double now = solver.audit().elapsed_s;
            const double limit = std::min(1.0, until - now);
            const double dt = solver.step(limit, sources);
            if (!(dt > 0.0 && dt <= limit && solver.audit().elapsed_s == now + dt &&
                    solver.audit().elapsed_s > now && solver.audit().steps < 1000000))
                throw std::runtime_error("CFL 未能正常推进");
            inspect();
            if (observe) observe();
        }
        check(solver.audit().elapsed_s == until, "完整推进至目标时刻");
    }

    void report(const char *name) const {
        const auto &a = solver.audit();
        std::printf("  %s t=%.10g steps=%llu hmax=%.12g vmax=%.12g V0=%.14g in=%.14g pump=%.14g open=%.14g V1=%.14g "
                    "end_err=%.12g max_err=%.12g max_rel=%.12g negative=%llu nonfinite=%llu clamped_m3=%.12g\n",
                name, a.elapsed_s, (unsigned long long)a.steps, max_depth, max_speed, a.initial_m3, a.injected_m3,
                a.pumped_m3, a.boundary_out_m3, a.current_m3, a.residual_m3(), worst_residual, worst_relative,
                (unsigned long long)a.negative_depth_events, (unsigned long long)a.nan_inf_events, a.clamped_volume_m3);
        check(a.steps > 0 && worst_relative <= 1.e-8 && a.clamped_volume_m3 == 0.0 &&
              !a.negative_depth_events && !a.nan_inf_events, std::string(name) + " 全程正性、有限与守恒");
    }
};

void lake() {
    constexpr double level = 1018.70;
    const Grid grid{27, 21, 2.0};
    Bed bed([](double x, double z) {
        const double r2 = square((x - 27.0) / 24.0) + square((z - 21.0) / 18.0);
        return 1017.35 + 1.45 * r2 + 2.1 * std::exp(-31.0 * r2) + 0.13 * std::sin(0.5 * x) * std::cos(z);
    });
    Solver s(grid, bed, [=](double, double, const DynamicBedSample &b) {
        return State{std::max(0.0, level - b.bed_y)};
    });
    Run run(s);
    size_t wet = 0, shallow = 0;
    for (auto &q : s.cells()) {
        wet += q.h > 0.0;
        shallow += q.h > 0.0 && q.h < 0.1;
    }
    check(wet > 0 && shallow > 0 && s.cells()[10 * 27 + 13].h == 0.0 && s.cells().front().h == 0.0,
          "静湖初始有干礁、高岸与十厘米内的浅水");
    double drift = 0.0, dry_volume = 0.0;
    run.advance(3600.0, {}, [&] {
        double dry = 0.0;
        const auto *q = s.cells().data();
        const auto *b = s.bed().data();
        for (size_t k = 0; k < s.cells().size(); ++k) {
            if (b[k].bed_y < level) drift = std::max(drift, std::abs(q[k].h + b[k].bed_y - level));
            else dry += q[k].h;
        }
        dry_volume = std::max(dry_volume, dry * square(grid.cell_m));
    });
    std::printf("  wet=%zu shallow=%zu dry=%zu max_dH_m=%.12g dry_added_m3=%.12g\n",
                wet, shallow, s.cells().size() - wet, drift, dry_volume);
    check(drift <= 1.e-5 && run.max_speed <= 1.e-5 && dry_volume == 0.0, "静湖一小时水位、流速及干岸不漂移");
    run.report("1 lake");
}

void dry_bed() {
    Bed bed([](double x, double z) {
        return 8.0 * std::sin(x) * std::cos(z) + 16.0 * std::exp(-square(x - 8.5)) - 0.4 * x;
    });
    Grid grid{22, 15, 1.0};
    grid.south = swe::Boundary::open;
    Solver s(grid, bed);
    Run run(s);
    run.advance(600.0);
    check(run.max_depth == 0.0 && run.max_speed == 0.0 && s.audit().current_m3 == 0.0 && s.audit().out_m3() == 0.0,
          "起伏干床无源时无水无动量");
    run.report("2 dry");
}

void wet_front() {
    // 西侧水库释放，绕过中部凸丘。下游横脊只有正中 5 格为低鞍。
    Grid grid{36, 19, 1.0};
    Bed bed([](double x, double z) {
        const double hill = 5.0 * std::exp(-square((x - 12.5) / 2.5) - square((z - 9.5) / 3.2));
        const double slope = 0.04 * std::max(0.0, 17.0 - x) + 0.12 * std::sin(0.72 * x) * std::cos(0.5 * z);
        const double pit = 0.38 * std::exp(-square((x - 29.5) / 4.0) - square((z - 9.5) / 5.0));
        if (int(x) == 21) return std::abs(z - 9.5) <= 2.0 ? 0.48 : 4.8;
        return hill + slope - pit;
    });
    Solver s(grid, bed, [](double x, double, const DynamicBedSample &b) {
        return State{x < 7.0 ? 3.2 - b.bed_y : 0.0};
    });
    Run run(s);
    double north = 0.0, south = 0.0, summit = 0.0, saddle = 0.0, far = 0.0;
    double crossed = 0.0, reached = 0.0;
    run.advance(25.0, {}, [&] {
        const auto *q = s.cells().data();
        north = std::max(north, q[4 * 36 + 12].h);
        south = std::max(south, q[14 * 36 + 12].h);
        summit = std::max(summit, q[9 * 36 + 12].h);
        for (int j = 7; j <= 11; ++j) saddle = std::max(saddle, q[j * 36 + 21].h);
        far = std::max(far, q[9 * 36 + 29].h);
        if (!crossed && saddle > 0.01) crossed = s.audit().elapsed_s;
        if (!reached && far > 0.01) reached = s.audit().elapsed_s;
    });
    std::printf("  north_h=%.9g south_h=%.9g summit_h=%.9g saddle_h=%.9g basin_h=%.9g t_saddle=%.9g t_basin=%.9g\n",
                north, south, summit, saddle, far, crossed, reached);
    check(north > 0.01 && south > 0.01 && summit == 0.0 && crossed > 0.0 && reached > crossed,
          "绕丘两侧均过水，先越鞍后进入次级洼地");
    run.report("3a wet-front");
}

void drain_rewet() {
    // 一条贯穿槽收走向东流动的水，槽东侧另有干地。保留退水尾迹的实际体积。
    Grid grid{12, 4, 1.0};
    grid.west = swe::Boundary::open;
    Raster bed(12, 4);
    for (int z = 0; z < 4; ++z) bed.data[12 * z + 10].through_void = true;
    Solver s(grid, bed, [](double x, double, const DynamicBedSample &) {
        return x < 10.0 ? State{0.04, 0.12, 0.0} : State{};
    });
    Run run(s);
    double beyond = 0.0;
    auto observe = [&] {
        for (int j = 0; j < 4; ++j) {
            beyond = std::max(beyond, s.cells()[12 * j + 10].h);
            beyond = std::max(beyond, s.cells()[12 * j + 11].h);
        }
    };
    run.advance(22.0, {}, observe);
    const double trace = s.audit().current_m3, first_out = s.audit().boundary_out_m3;
    check(trace < 1.e-9 && std::abs(first_out - s.audit().initial_m3) < 1.e-9, "自由跌水外排到薄膜尾量，无删除");
    run.advance(5.0, {{0.4, {{0, 0}, {0, 1}, {0, 2}, {0, 3}}, 3.0, 0.0}}, observe);
    std::printf("  drain_trace_m3=%.12g first_out=%.12g rewetted_m3=%.12g beyond_h=%.12g\n",
                trace, first_out, s.audit().current_m3, beyond);
    check(s.audit().current_m3 > 0.1 && s.audit().boundary_out_m3 > first_out && beyond == 0.0,
          "再注水后重新外排，贯穿槽不蓄水、不向对岸传水");
    run.report("3b drain-rewet");
}

void slosh() {
    Grid grid{23, 17, 1.25};
    Bed bed([](double x, double z) {
        return 0.008 * square(x - 14.5) + 0.014 * square(z - 10.5) + 0.09 * std::sin(x + 0.2 * z);
    });
    Solver s(grid, bed, [](double x, double, const DynamicBedSample &b) {
        return State{std::max(0.0, 0.88 + 0.06 * (14.5 - x) - b.bed_y)};
    });
    Run run(s);
    std::vector<bool> started_dry, inundated(s.cells().size());
    for (const auto &q : s.cells()) started_dry.push_back(q.h == 0.0);
    size_t rises = 0, falls = 0;
    run.advance(35.0, {}, [&] {
        for (size_t k = 0; k < started_dry.size(); ++k) {
            if (!started_dry[k]) continue;
            if (!inundated[k] && s.cells()[k].h > 0.02) { inundated[k] = true; ++rises; }
            if (inundated[k] && s.cells()[k].h < 0.01) { started_dry[k] = false; ++falls; }
        }
    });
    std::printf("  shoreline_advance=%zu recession=%zu\n", rises, falls);
    check(rises > 0 && falls > 0 && s.audit().out_m3() == 0.0 && s.audit().injected_m3 == 0.0,
          "封闭盆地无外部来水，实测岸线爬升后回落");
    run.report("4a slosh");
}

void injection() {
    Grid grid{20, 14, 1.5};
    Bed bed([](double, double) { return 0.0; });
    Solver s(grid, bed);
    Run run(s);
    const Sources jets{{1.6, {{4, 5, 1.0}, {5, 5, 3.0}, {4, 6, 2.0}, {5, 6, 4.0}}, 1.75, -0.45}};
    double initial_error = 0.0;
    run.advance(24.0, jets, [&] {
        if (s.audit().steps != 1) return;
        for (const auto &c : jets[0].cells) {
            const auto q = s.cells()[c.row * grid.columns + c.column];
            const double h = 1.6 * s.audit().elapsed_s * c.weight / (10.0 * square(grid.cell_m));
            initial_error = std::max({initial_error, std::abs(q.h - h),
                                      std::abs(q.hu - 1.75 * h), std::abs(q.hv + 0.45 * h)});
        }
    });
    std::printf("  first_weight_momentum_err=%.12g requested=%.12g\n", initial_error, 1.6 * 24.0);
    check(initial_error < 1.e-14 && std::abs(s.audit().injected_m3 - 38.4) < 1.e-10 &&
          s.audit().out_m3() == 0.0 && run.max_speed > 1.0, "多格定向注水的分配、动量和总量");
    run.report("4b directed");
}

void mixed() {
    Grid grid{20, 10, 1.25};
    grid.east = swe::Boundary::open;
    Bed bed([](double x, double z) { return 0.01 * (25.0 - x) + 0.01 * std::cos(z); });
    Solver s(grid, bed);
    Run run(s);
    const Sources sources{{1.3, {{0, 3}, {0, 4}, {0, 5}, {0, 6}, {1, 3}, {1, 4}, {1, 5}, {1, 6}}, 1.5, 0.0},
                          {-0.17, {{12, 4}, {12, 5}}}};
    bool simultaneous = false;
    double previous_out = 0.0, previous_pump = 0.0;
    run.advance(40.0, sources, [&] {
        const auto &a = s.audit();
        if (a.pumped_m3 > previous_pump && a.boundary_out_m3 > previous_out) simultaneous = true;
        previous_out = a.boundary_out_m3;
        previous_pump = a.pumped_m3;
    });
    check(std::abs(s.audit().injected_m3 - 52.0) < 1.e-10 && s.audit().pumped_m3 < 0.17 * 40.0 &&
          simultaneous, "注水、抽水与边界外排同一步发生，抽排不预支干格水量");
    run.report("4c mixed");
}

void pump(bool single) {
    const Grid grid{single ? 1 : 7, single ? 1 : 5, 1.5};
    Bed bed([](double x, double z) { return 0.012 * (square(x - 5.25) + square(z - 3.75)); });
    Solver s(grid, bed, [=](double, double, const DynamicBedSample &b) {
        const double h = single ? 0.0003 : 0.65 - b.bed_y;
        return State{h, 0.25 * h, -0.1 * h};
    });
    Run run(s);
    Source pump{-1000.0, {}};
    for (int j = 0; j < grid.rows; ++j)
        for (int i = 0; i < grid.columns; ++i) pump.cells.push_back({i, j});
    const double ideal = s.audit().initial_m3 / -pump.flow_m3s;
    double emptied = 0.0, at_empty = 0.0;
    run.advance(10.0, {pump}, [&] {
        if (!emptied && s.audit().current_m3 == 0.0) {
            emptied = s.audit().elapsed_s;
            at_empty = s.audit().pumped_m3;
        }
    });
    const auto &a = s.audit();
    const double error = std::abs(a.pumped_m3 - a.initial_m3);
    std::printf("  theoretical_s=%.12g first_empty_s=%.12g pump_error_m3=%.12g\n", ideal, emptied, error);
    check(emptied > 0.0 && a.elapsed_s > 100.0 * ideal && a.current_m3 == 0.0 && a.pumped_m3 == at_empty &&
          a.boundary_out_m3 == 0.0 && error <= 1.e-8 * std::max(1.0, a.initial_m3), "有限库存抽干后停止扣水");
    run.report(single ? "5a single-pump" : "5b basin-pump");
}

void ridge(int thickness) {
    constexpr int left = 12, rows = 10;
    constexpr double crest = 1.5;
    const Grid grid{left + thickness + 12, rows, 1.0};
    Bed bed([=](double x, double z) {
        if (x >= left && x < left + thickness) return crest;
        return 0.006 * square(z - 5.0) + 0.02 * std::sin(x);
    });
    Solver s(grid, bed);
    Run run(s);
    const Sources jet{{3.0, {{1, 3}, {1, 4}, {1, 5}, {1, 6}, {2, 3}, {2, 4}, {2, 5}, {2, 6}}, 1.2, 0.0}};
    double high = -1.0, right = 0.0, barrier = 0.0, max_right = 0.0, max_barrier = 0.0;
    double head_above_crest = 0.0, crest_wet = 0.0, arrival = 0.0;
    auto observe = [&] {
        right = barrier = 0.0;
        const auto *q = s.cells().data();
        const auto *b = s.bed().data();
        for (int k = 0; k < rows * grid.columns; ++k) {
            if (k % grid.columns < left) {
                const double stage = q[k].h + b[k].bed_y;
                if (q[k].h > 0.0) high = std::max(high, stage);
                if (!head_above_crest && k % grid.columns == left - 1 && stage > crest)
                    head_above_crest = s.audit().elapsed_s;
            } else if (k % grid.columns < left + thickness) barrier += q[k].h;
            else right += q[k].h;
        }
        max_barrier = std::max(max_barrier, barrier);
        max_right = std::max(max_right, right);
        if (!crest_wet && barrier > 0.0) crest_wet = s.audit().elapsed_s;
        if (!arrival && right > 0.0) arrival = s.audit().elapsed_s;
    };
    run.advance(25.0, jet, observe);
    std::printf("  ridge=%d pre_steps=%llu Hmax=%.12g freeboard=%.12g left_m3=%.12g ridge_max_m3=%.12g right_max_m3=%.12g\n",
                thickness, (unsigned long long)s.audit().steps, high, crest - high, s.audit().current_m3 - right - barrier,
                max_barrier, max_right);
    check(crest - high >= 0.2 && max_right == 0.0 && max_barrier == 0.0 && run.max_speed > 1.0 &&
          std::abs(s.audit().current_m3 - 75.0) < 1.e-9, "动量冲击下未越脊，脊上和对岸始终无新增水");
    run.advance(65.0, jet, observe);
    std::printf("  ridge=%d adjacent_head_s=%.12g crest_wet_s=%.12g arrival_s=%.12g Hmax=%.12g "
                "left_m3=%.12g ridge_m3=%.12g right_m3=%.12g\n", thickness, head_above_crest, crest_wet, arrival,
                high, s.audit().current_m3 - right - barrier, barrier, right);
    check(head_above_crest > 25.0 && crest_wet > head_above_crest && arrival > crest_wet && right > 1.0 &&
          std::abs(s.audit().current_m3 - 270.0) < 1.e-8, "持续供水后先越脊后到达对岸");
    run.report(thickness == 1 ? "6a ridge-1" : "6b ridge-3");
}

void contract() {
    Raster bed(3, 1);
    bed.data[0].blocked.east = true;
    bed.data[0].surface_mat = 4;
    bed.data[0].manning_n = 0.035;
    bed.data[0].infiltration_m_s = 1.e-6;
    bed.data[2].valid_land = false;
    Solver s({3, 1, 1.0}, bed, [](double x, double, const DynamicBedSample &) {
        return State{x < 1.0 ? 1.2 : 0.0};
    });
    bed.data[0].blocked.east = false;
    Run run(s);
    run.advance(2.0);
    check(s.terrain_version() == 23 && s.bed()[0].surface_mat == 4 && s.bed()[0].manning_n == 0.035 &&
          s.bed()[0].infiltration_m_s == 1.e-6 && s.cells()[0].h == 1.2 && s.cells()[1].h == 0.0 &&
          s.audit().out_m3() == 0.0, "固定版本床面快照及单侧阻水提示");
    auto reject = [&](const Source &src) {
        try { s.step(0.1, {src}); }
        catch (const std::invalid_argument &) { return true; }
        return false;
    };
    const auto before = s.audit();
    check(reject({1.0, {}}) && reject({1.0, {{2, 0}}}) && reject({1.0, {{1, 0, -1.0}}}) &&
          reject({std::numeric_limits<double>::quiet_NaN(), {{0, 0}}}) && s.audit().steps == before.steps &&
          s.audit().current_m3 == before.current_m3, "非法覆盖、无效陆地或非法源不改变水场和水账");
}
} // namespace swe_checks

void test_swe_a1() {
    using namespace swe_checks;
    const auto test = [](const char *name, void (*fn)()) {
        try { fn(); }
        catch (const std::exception &e) { check(false, std::string(name) + " " + e.what()); }
    };
    test("bed", contract);
    test("lake", lake);
    test("dry", dry_bed);
    test("front", wet_front);
    test("retreat", drain_rewet);
    test("slosh", slosh);
    test("injection", injection);
    test("mixed", mixed);
    test("single", [] { pump(true); });
    test("basin", [] { pump(false); });
    test("ridge-1", [] { ridge(1); });
    test("ridge-3", [] { ridge(3); });
}
