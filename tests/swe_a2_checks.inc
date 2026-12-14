// A2 使用解析床和实际数值通量，无实岛或引擎依赖。
namespace swe_a2_checks {
using namespace swe_checks;

struct Errors {
    double l1, l2;
};

Errors ritter(int dx) {
    constexpr double g = 9.81, t = 20.0, h0 = 1.0, threshold = 0.01;
    const double c = std::sqrt(g * h0);
    const double exact = t * (2.0 * c - 3.0 * std::sqrt(g * threshold));
    const Grid grid{360 / dx, 8 / dx, double(dx), -160.0};
    Bed flat([](double, double) { return 0.0; });
    Solver s(grid, flat, [=](double x, double, const DynamicBedSample &) { return State{x < 0.0 ? h0 : 0.0}; });
    Run run(s);
    run.advance(t);

    // 精确积分稀疏波扇内的二次水深，按有限体积格均值比较，不裁剪干区。
    auto reference = [&](double x) {
        const double l = std::clamp(x, -c * t, 2.0 * c * t);
        const double r = std::clamp(x + dx, -c * t, 2.0 * c * t);
        const double a = 2.0 * c - l / t, b = 2.0 * c - r / t;
        return (h0 * std::clamp(-c * t - x, 0.0, double(dx)) +
                (r - l) * (a * a + a * b + b * b) / (27.0 * g)) / dx;
    };
    double l1 = 0.0, l2 = 0.0, front = 0.0, worst = 0.0;
    for (int j = 0; j < grid.rows; ++j) {
        const auto *row = s.cells().data() + j * grid.columns;
        check(std::abs(row[0].h - h0) < 1.e-12 && row[grid.columns-1].h < 1.e-12, "稀疏波未受左右边界影响");
        int crossings = 0;
        for (int i = 0; i < grid.columns; ++i) {
            const double x = grid.west_m + i * dx;
            const double error = row[i].h - reference(x);
            l1 += std::abs(error);
            l2 += error * error;
            if (i + 1 < grid.columns && row[i].h >= threshold && row[i+1].h < threshold) {
                const double position = x + dx * (0.5 + (row[i].h - threshold) / (row[i].h - row[i+1].h));
                front += position;
                worst = std::max(worst, std::abs(position - exact));
                ++crossings;
            }
        }
        check(crossings == 1, "每条纵剖面有且只有一个 1 cm 水头");
    }
    l1 /= s.cells().size();
    l2 = std::sqrt(l2 / s.cells().size());
    front /= grid.rows;
    std::printf("  Ritter dx=%d exact=%.12g front=%.12g error_m=%.12g cells=%.12g L1=%.12g L2=%.12g\n",
                dx, exact, front, worst, worst / dx, l1, l2);
    check(worst <= 2.0 * dx, "每条纵剖面 1 cm 前锋误差在两格内");
    run.report("2 Ritter");
    return {l1, l2};
}

void convergence() {
    const auto coarse = ritter(2);
    const auto fine = ritter(1);
    std::printf("  Ritter order L1=%.10g L2=%.10g\n", std::log2(coarse.l1 / fine.l1), std::log2(coarse.l2 / fine.l2));
    check(fine.l1 < coarse.l1 && fine.l2 < coarse.l2, "Ritter 全域平均绝对误差和均方根误差严格下降");
}


// 从静止出发，周期边界只接续床面落差，不规定流速或每秒水量。
// 沿 X、Z 各跑一个断面，末段同时测真实东面/南面通量及水柱速度。
void uniform_flow(double h, double slope, double n, bool along_x) {
    Grid g{along_x ? 18 : 3, along_x ? 3 : 18, 2.0};
    if (along_x) {
        g.west = g.east = swe::Boundary::periodic;
        g.period_drop_x_m = g.columns * g.cell_m * slope;
    } else {
        g.north = g.south = swe::Boundary::periodic;
        g.period_drop_z_m = g.rows * g.cell_m * slope;
    }
    struct Incline : Bed {
        double roughness;
        Incline(double n, double slope, bool x_axis)
            : Bed([=](double x, double z) { return -slope * (x_axis ? x : z); }), roughness(n) {}
        DynamicBedSample sample(double x, double z) const override {
            auto b = Bed::sample(x, z);
            b.manning_n = roughness;
            return b;
        }
    } bed(n, slope, along_x);
    Solver s(g, bed, [=](double, double, const DynamicBedSample &) { return State{h}; });
    Run run(s);
    const double exact = std::pow(h, 2.0 / 3.0) * std::sqrt(slope) / n;
    const double tau = exact / (g.gravity_m_s2 * slope);
    run.advance(7.0 * tau);
    double start = 0.0;
    for (const auto &q : s.cells()) start += along_x ? q.hu / q.h : q.hv / q.h;
    start /= s.cells().size();
    run.advance(tau);
    double velocity = 0.0, flux = 0.0, worst_v = 0.0, worst_q = 0.0;
    for (size_t k = 0; k < s.cells().size(); ++k) {
        const auto &q = s.cells()[k];
        const auto &f = s.discharges()[k];
        const double v = (along_x ? q.hu : q.hv) / q.h;
        const double actual_q = (along_x ? f.east : f.south) / g.cell_m;
        velocity += v;
        flux += actual_q;
        worst_v = std::max(worst_v, std::abs(v / exact - 1.0));
        worst_q = std::max(worst_q, std::abs(actual_q / (h * exact) - 1.0));
    }
    velocity /= s.cells().size();
    flux /= s.cells().size();
    const double drift = std::abs(velocity - start) / exact;
    std::printf("  slope=%g h=%g n=%g v_ref=%.12g v=%.12g q_ref=%.12g q=%.12g max_v_rel=%.12g "
                "max_q_rel=%.12g last_tau_rel=%.12g\n", slope,h,n,exact,velocity,h*exact,flux,worst_v,worst_q,drift);
    check(drift < 1.e-4 && worst_v <= 0.03 && worst_q <= 0.01 && s.audit().out_m3() == 0.0 &&
          s.audit().injected_m3 == 0.0, "均匀斜坡由静止趋于稳态，逐格速度和面通量满足误差限制");
    run.report(along_x ? "1a slope-X" : "1b slope-Z");
}

void friction() {
    double thin_speed = 0.0;
    for (double h : {1.0, 0.4, 1.e-12, 1.e-24}) {
        const State initial{h, -3.0 * h, 4.0 * h};
        auto q = initial;
        swe::apply_manning(q, h, 0.0, 9.81, 1.e6);
        check(q.hu == initial.hu && q.hv == initial.hv && q.h == h, "n=0 精确保持状态");
        constexpr double n = 0.035, dt = 1000.0;
        swe::apply_manning(q, h, n, 9.81, dt);
        const double speed = std::hypot(q.hu, q.hv) / h;
        const double balance = speed + dt * 9.81 * n * n * speed * speed / std::pow(h, 4.0/3.0);
        check(q.h == h && q.hu < 0.0 && q.hv > 0.0 && std::abs(q.hu / q.hv + 0.75) < 1.e-14 &&
              speed > 0.0 && speed < 5.0 && std::abs(balance - 5.0) < 1.e-12, "隐式摩阻正根、方向与质量");
        thin_speed = speed;
    }
    std::printf("  thin-film h=1e-24 dt=1000 speed=5 -> %.12g m/s\n", thin_speed);
    // 周期等状态消去面通量，独立核对整步只扣一次摩阻，薄膜体积不变。
    Grid grid{1, 1, 1.0};
    grid.west = grid.east = grid.north = grid.south = swe::Boundary::periodic;
    Raster film(1, 1);
    film.data.front().manning_n = 0.035;
    Solver s(grid, film, [](double, double, const DynamicBedSample &) { return State{1.e-24,-3.e-24,4.e-24}; });
    Run run(s);
    const double dt = s.step(1.0);
    run.inspect();
    const auto &water = s.cells().front();
    const double v = std::hypot(water.hu,water.hv) / water.h;
    check(water.h == 1.e-24 && water.hu < 0.0 && water.hv > 0.0 &&
          std::abs(v + dt * 9.81 * square(0.035 * v) / 1.e-32 - 5.0) < 1.e-12,
          "完整步进的极薄水膜不丢质量、不翻向、摩阻不重复扣除");
    run.report("1c film");
    uniform_flow(1.0, 0.0009, 0.03, true);
    uniform_flow(0.4, 0.0025, 0.04, false);
}

// 倾斜矩形河槽，中间四个断面构成一处有下游控制槛的洼地。
// 格外为同坡高岸。用足迹求覆盖，避免靠格心命中一米宽的槽。
struct ChannelBed : DynamicBedSampler {
    double width, center, bank, slope, n;
    bool along_x;
    ChannelBed(double w, double c, double d, double grade, double roughness, bool x_axis = true)
        : width(w), center(c), bank(d), slope(grade), n(roughness), along_x(x_axis) {}
    uint64_t terrain_version() const override { return 12; }
    double bottom(double distance) const {
        const double r = (distance - 22.0) / 4.0;
        return -slope * distance - 0.32 * std::max(0.0, 1.0 - r * r);
    }
    double overlap(double transverse, double dx) const {
        return std::max(0.0, std::min(transverse + dx/2, center + width/2) -
                             std::max(transverse - dx/2, center - width/2));
    }
    DynamicBedSample sample(double x, double z) const override { return sample_cell(x, z, 0.0); }
    DynamicBedSample sample_cell(double x, double z, double dx) const override {
        const double along = along_x ? x : z, across = along_x ? z : x;
        DynamicBedSample b;
        b.bed_y = bottom(along);
        b.valid_land = true;
        b.manning_n = n;
        if (dx > 0.0 ? overlap(across, dx) > 0.0 : std::abs(across - center) < width/2) {
            b.channel = BedChannel{along_x ? BedChannel::Axis::x : BedChannel::Axis::z, center, width, bank};
        } else {
            b.bed_y += bank;
        }
        return b;
    }
};

// 独立按测槽横向覆盖和实际水深积分，逐步核对水账、有限性和正性。
struct ChannelRun {
    Solver &s;
    const ChannelBed &bed;
    double worst = 0.0, relative = 0.0, vmax = 0.0;

    double inspect() {
        const auto &g = s.grid();
        const auto &a = s.audit();
        const double dx = g.cell_m;
        double volume = 0.0;
        for (size_t k = 0; k < s.cells().size(); ++k) {
            const State &q = s.cells()[k];
            const double trans = (bed.along_x ? k / g.columns : k % g.columns) * dx + dx / 2;
            const double w = bed.overlap(trans, dx);
            const double water = w > 0.0 ? w * std::min(bed.bank, q.h) + dx * std::max(0.0, q.h - bed.bank) : dx * q.h;
            volume += water * dx;
            if (!(q.h >= 0.0) || !std::isfinite(q.h) || !std::isfinite(q.hu) || !std::isfinite(q.hv) ||
                (q.h == 0.0 && (q.hu || q.hv))) throw std::runtime_error("河槽水柱或动量非法");
            if (q.h > 0.0) {
                const double speed = std::hypot(q.hu/q.h, q.hv/q.h);
                if (!std::isfinite(speed)) throw std::runtime_error("河槽速度非有限");
                vmax = std::max(vmax, speed);
            }
        }
        const double scale = std::max(1.0, a.initial_m3 + a.injected_m3 + a.out_m3());
        const double error = a.residual_m3();
        if (a.negative_depth_events || a.nan_inf_events || a.clamped_volume_m3 != 0.0 ||
            !(std::abs(volume - a.current_m3) <= 1.e-11 * scale && error <= 1.e-8 * scale))
            throw std::runtime_error("河槽实际体积、水账或正性不满足门禁");
        worst = std::max(worst, error);
        relative = std::max(relative, error / scale);
        return volume;
    }

    template <typename Observe>
    void advance(double duration, const Sources &sources, Observe observe) {
        inspect();
        const double stop = s.audit().elapsed_s + duration;
        while (s.audit().elapsed_s < stop) {
            const double before = s.audit().elapsed_s;
            const double dt = s.step(std::min(1.0, stop - before), sources);
            if (s.audit().elapsed_s <= before || s.audit().elapsed_s > stop || s.audit().steps > 1000000)
                throw std::runtime_error("河槽时间推进失败");
            inspect();
            observe(dt);
        }
    }

    void report(const char *name) const {
        const auto &a = s.audit();
        std::printf("  %s width=%g time=%.12g steps=%llu V0=%.12g in=%.12g out=%.12g V1=%.12g vmax=%.12g "
                    "max_err=%.12g max_rel=%.12g negative=%llu nonfinite=%llu clamped_m3=%.12g\n",
                    name,bed.width,a.elapsed_s,(unsigned long long)a.steps,a.initial_m3,a.injected_m3,a.out_m3(),
                    a.current_m3,vmax,worst,relative,(unsigned long long)a.negative_depth_events,
                    (unsigned long long)a.nan_inf_events,a.clamped_volume_m3);
        check(!a.negative_depth_events && !a.nan_inf_events && a.clamped_volume_m3 == 0.0 &&
              relative <= 1.e-8, "亚格槽全程守恒且无负值、非有限值或裁零");
    }
};

void low_flow(int width) {
    constexpr int nx = 24;
    constexpr double dx = 2.0;
    const int lanes = width == 4 ? 2 : 1;
    Grid grid{nx, lanes + 2, dx};
    grid.east = swe::Boundary::open;
    const ChannelBed bed(width, dx + lanes * dx / 2.0, 1.0, 0.004, 0.035);
    Solver s(grid, bed);
    ChannelRun run{s, bed};
    const double radius = width * 0.2 / (width + 2.0 * 0.2);
    check(std::abs(s.sections()[nx].hydraulic_radius(0.2, dx) - radius) < 1.e-14,
          "按完整槽宽分摊两侧湿周，跨格不增加内墙");
    // 各槽采用相同的单位底宽来水。初始全干，入口不预设流速或水深。
    const double input = 0.15 * width;
    Source inlet{input, {}};
    for (int j = 1; j <= lanes; ++j) inlet.cells.push_back({0, j});
    const Sources feed{inlet};
    const auto ignore = [](double) {};
    // 先让充满洼地后的余波衰减，再测最后 120 s，避免把未到达的停水波
    // 前方仍在发生的初始蓄水误算成退水回升。
    constexpr double charging = 1080.0;
    run.advance(charging, feed, ignore);
    const double before = s.audit().boundary_out_m3;
    constexpr double window = 120.0;
    double min_depth = 1.e9, min_flux = 1.e9, max_flux = -1.e9, max_flood = 0.0;
    run.advance(window, feed, [&](double) {
        for (int i = 0; i < nx; ++i) {
            double q = 0.0;
            for (int j = 1; j <= lanes; ++j) {
                min_depth = std::min(min_depth, s.cells()[j * nx + i].h);
                q += s.discharges()[j * nx + i].east;
            }
            min_flux = std::min(min_flux, q);
            max_flux = std::max(max_flux, q);
            max_flood = std::max({max_flood, s.cells()[i].h, s.cells()[(lanes + 1) * nx + i].h});
        }
    });
    const double outlet = (s.audit().boundary_out_m3 - before) / window;
    const double relative = std::abs(outlet / input - 1.0);
    std::printf("  steady width=%d Qin=%.12g Qout=%.15g rel=%.12g all_face_Q=[%.15g,%.15g] "
                "hmin=%.12g flood_h=%.12g\n", width,input,outlet,relative,min_flux,max_flux,min_depth,max_flood);
    check(min_depth > 0.0 && min_flux > 0.0 && max_flood == 0.0 && relative <= 0.01 &&
          std::max(input - min_flux, max_flux - input) <= 0.01 * input, "枯水稳态所有河段逐步过流且进出量一致");
    check(std::abs(s.audit().injected_m3 - input * (charging + window)) < 1.e-8, "实际注入体积与恒定来水一致");
    run.report("3a perennial");

    // 止水后观测无洼上段逐步退水，同时核对下游控制槛所围的几何库容。
    const double sill = bed.bottom(27.0);
    double expected = 0.0;
    for (int i = 9; i <= 12; ++i)
        expected += width * dx * (sill - bed.bottom((i + 0.5) * dx));
    double rebound = 0.0;
    const double start = s.cells()[nx].h;
    std::vector<double> previous;
    for (const auto &q : s.cells()) previous.push_back(q.h);
    run.advance(4.0 * 3600.0, {}, [&](double) {
        for (int j = 1; j <= lanes; ++j) for (int i = 0; i < 9; ++i) {
            const int k = j * nx + i;
            rebound = std::max(rebound, s.cells()[k].h - previous[k]);
            previous[k] = s.cells()[k].h;
        }
    });
    double tail = 0.0, retained = 0.0, stage_error = 0.0;
    for (int j = 1; j <= lanes; ++j) for (int i = 0; i < nx; ++i) {
        const double h = s.cells()[j * nx + i].h;
        if (i >= 9 && i <= 12) {
            retained += dx * (double(width) / lanes) * h;
            stage_error = std::max(stage_error, std::abs(h + bed.bottom((i + 0.5) * dx) - sill));
        } else tail = std::max(tail, h);
    }
    std::printf("  recession width=%d upstream_h=%.12g -> %.12g max_rebound=%.12g slope_max_h=%.12g "
                "pool_m3=%.12g sill_capacity=%.12g max_stage_error_m=%.12g\n",
                width,start,s.cells()[nx].h,rebound,tail,retained,expected,stage_error);
    check(start > 0.0 && rebound <= 1.e-12 && tail < 1.e-5, "无洼上段单调退干，所有非洼地断面仅剩极小尾迹");
    check(retained > 0.0 && std::abs(retained / expected - 1.0) < 0.001 && stage_error < 1.e-4,
          "停水后实际潭水位和体积收敛到天然门槛");
    run.report("3b recession");
}

void channel_lake() {
    // 沿 Z 的一米宽槽恰跨网格边线，两边格心都落在槽外。湖水同时跨越槽内、漫肩和干岸。
    const ChannelBed bed(1.0, 4.0, 0.35, 0.004, 0.035, false);
    const Grid grid{4, 24, 2.0};
    constexpr double level = 0.23;
    Solver s(grid, bed, [=](double, double, const DynamicBedSample &b) {
        return State{std::max(0.0, level - b.bed_y)};
    });
    ChannelRun run{s, bed};
    double drift = 0.0;
    run.advance(120.0, {}, [&](double) {
        for (size_t i = 0; i < s.cells().size(); ++i)
            drift = std::max(drift, std::abs(s.cells()[i].h - std::max(0.0, level - s.bed()[i].bed_y)));
    });
    std::printf("  channel lake drift_m=%.12g vmax=%.12g\n", drift, run.vmax);
    check(s.bed()[1].channel && s.bed()[2].channel && s.sections()[1].stored_depth(0.20) == 0.05 &&
          s.sections()[2].stored_depth(0.20) == 0.05, "足迹覆盖窄槽，中心未命中时两侧各分半米槽宽");
    check(drift <= 1.e-5 && run.vmax <= 1.e-5, "起伏亚格床与漫肩岸线保持水平静湖");
    run.report("3c lake");
}

void channel_section() {
    // 两格共享偏离格心的 1 m 主槽。匀速流依次取肩下、肩上和临界水深，
    // 直接用 A*u 核对实际面通量，并按 A*长度独立核对总体积。
    const ChannelBed bed(1.0, 2.0, 0.35, 0.0, 0.0);
    Grid grid{6, 2, 2.0};
    grid.west = grid.east = swe::Boundary::periodic;
    double max_q_error = 0.0, max_v_error = 0.0;
    for (double h : {0.20, 0.349999, 0.35, 0.350001, 0.60}) {
        constexpr double velocity = 1.25;
        Solver s(grid, bed, [=](double, double, const DynamicBedSample &) { return State{h,velocity*h,0.0}; });
        ChannelRun run{s, bed};
        const double area = std::min(h, 0.35) + 4.0 * std::max(0.0, h - 0.35);
        run.advance(1.0, {}, [&](double) {
            for (int i = 0; i < grid.columns; ++i) {
                const double q = s.discharges()[i].east + s.discharges()[grid.columns+i].east;
                max_q_error = std::max(max_q_error, std::abs(q - area * velocity));
            }
            max_v_error = std::max(max_v_error, std::abs(s.audit().current_m3 - 12.0 * area));
        });
        check(run.relative <= 1.e-8 && max_q_error < 1.e-12 && max_v_error < 1.e-12,
              "偏心槽跨格过流与蓄水在岸肩两侧连续");
    }
    std::printf("  shoulder h=0.20..0.60 max_Q_error_m3s=%.12g max_volume_error_m3=%.12g\n",
                max_q_error,max_v_error);
}

} // namespace swe_a2_checks

void test_swe_a2() {
    using namespace swe_a2_checks;
    auto test = [](const char *name, void (*fn)()) {
        try { fn(); }
        catch (const std::exception &e) { check(false, std::string(name) + " " + e.what()); }
    };
    test("friction", friction);
    test("Ritter", convergence);
    for (int width : {1, 2, 4}) {
        try { low_flow(width); }
        catch (const std::exception &e) { check(false, "width=" + std::to_string(width) + " " + e.what()); }
    }
    test("channel lake", channel_lake);
    test("channel section", channel_section);
}
