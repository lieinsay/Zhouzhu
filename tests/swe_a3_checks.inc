// 所有时序读数均来自实际接受步。独立从细格断面、分区库存和外部收支复核。
namespace swe_a3_checks {
using namespace swe;
constexpr int N = HydraulicTable::ratio;
constexpr double dx = HydraulicTable::fine_m;

struct Terrain : DynamicBedSampler {
    uint64_t terrain_version() const override { return 37; }
    DynamicBedSample sample(double x, double z) const override { return sample_cell(x,z,dx); }
    static DynamicBedSample land(double y) {
        DynamicBedSample b;
        b.valid_land = true;
        b.bed_y = y;
        b.manning_n = 0.035;
        return b;
    }
};

struct Valley : Terrain {
    DynamicBedSample sample_cell(double x, double z, double span) const override {
        const double bottom = -0.001*x;
        const double d = std::abs(z-15.0);
        auto b = land(bottom + 0.15 + 0.055*std::max(0.0, d-5.0));
        if (2*d < span+1.0) {
            b.bed_y = bottom;
            b.channel = BedChannel{BedChannel::Axis::x,15.0,1.0,0.15};
        }
        return b;
    }
};

struct Basin : Terrain {
    DynamicBedSample sample_cell(double x, double z, double span) const override {
        const double offset = z - (48.0 + 8.0*std::sin(0.055*x));
        auto b = land(30.0 + 0.0032*offset*offset + 0.09*std::cos(0.12*x));
        if (2*std::abs(z-47.0) < span+1.0) {
            b.bed_y -= 0.28;
            b.channel = BedChannel{BedChannel::Axis::x,47.0,1.0,0.28};
        }
        return b;
    }
};

double stored(const DynamicBedSample &b, double x, double z, double h) {
    if (!b.channel) return dx*dx*h;
    const auto &channel = *b.channel;
    const double center = channel.axis == BedChannel::Axis::x ? z : x;
    const double width = std::min(center + dx/2, channel.center_m + channel.width_m/2) -
                         std::max(center - dx/2, channel.center_m - channel.width_m/2);
    return dx * (width*std::min(h,channel.bank_height_m) + dx*std::max(0.0,h-channel.bank_height_m));
}

struct Inventory {
    double macro = 0.0, owned = 0.0, fine = 0.0;
    double total() const { return macro + fine; }
};

struct Monitor {
    MacroWater &m;
    double max_absolute = 0.0, max_relative = 0.0, max_owned = 0.0, handoff = 0.0;
    double max_fine_speed = 0.0, max_edge = 0.0, max_scan_error = 0.0;
    int activations = 0, sleeps = 0;

    Inventory inspect() {
        const auto &t = m.table();
        Inventory scan;
        for (size_t i = 0; i < t.zones().size(); ++i) {
            const double v = m.volumes()[i];
            if (!(std::isfinite(v) && v >= 0.0)) throw std::runtime_error("非法宏观库存");
            if (m.owned_by_fine(t.zones()[i].cell)) scan.owned += v;
            else scan.macro += v;
        }
        max_owned = std::max(max_owned,scan.owned);
        if (scan.owned != 0.0) throw std::runtime_error("被精细接管的区域仍持有宏观库存");
        for (double q : m.flows()) if (!std::isfinite(q)) throw std::runtime_error("非有限宏观通量");
        for (auto &r : m.interfaces()) max_edge = std::max({max_edge,r.peak_abs_m3s,r.peak_fine_face_m3s});
        if (const auto *f = m.fine()) {
            const auto &a = f->audit();
            if (a.negative_depth_events || a.nan_inf_events || a.clamped_volume_m3 != 0.0 ||
                    !(a.residual_m3() <= 1.e-8*std::max(1.0,a.initial_m3+a.injected_m3+a.out_m3()+std::abs(a.exchange_m3))))
                throw std::runtime_error("精细区异常计数或局部水账失败");
            for (int i = 0; i < int(f->cells().size()); ++i) {
                const auto &s = f->cells()[i];
                const auto &g = f->grid();
                if (!(s.h >= 0 && std::isfinite(s.h) && std::isfinite(s.hu) && std::isfinite(s.hv)))
                    throw std::runtime_error("精细区出现负水柱或非有限量");
                scan.fine += stored(f->bed()[i], g.west_m + (i%g.columns+0.5)*dx,
                                    g.north_m + (i/g.columns+0.5)*dx,s.h);
                if (s.h > 0.0) max_fine_speed = std::max(max_fine_speed,std::hypot(s.hu/s.h,s.hv/s.h));
            }
        }
        const auto &a = m.audit();
        const double scale = std::max(1.0,a.initial_m3+a.injected_m3+a.out_m3());
        const double residual = std::abs(scan.total()-a.initial_m3-a.injected_m3+a.out_m3());
        max_scan_error = std::max(max_scan_error,std::abs(a.current_m3-scan.total()));
        max_absolute = std::max(max_absolute,a.residual_m3());
        max_relative = std::max(max_relative,std::max(residual,a.residual_m3())/scale);
        if (!(residual <= 1.e-8*scale && a.residual_m3() <= 1.e-8*scale &&
                std::abs(a.current_m3-scan.total()) <= 1.e-11*scale) ||
                a.negative_depth_events || a.nan_inf_events || a.clamped_volume_m3 != 0.0)
            throw std::runtime_error("全域库存与累计进出水未闭合");
        return scan;
    }

    void transfer(MacroRect r, bool activate) {
        const auto before = inspect();
        if (activate) { m.activate(r); ++activations; }
        else { m.sleep(); ++sleeps; }
        const auto after = inspect();
        handoff = std::max(handoff,std::abs(before.total() - after.total()));
        if (std::abs(before.total() - after.total()) > 1.e-11 * std::max(1.0,before.total()) ||
                (m.fine() != nullptr) != activate)
            throw std::runtime_error("交接误差或所有权异常");
    }

    double step(double limit, const std::vector<swe::WaterPoint> &points = {}) {
        const auto before = m.audit().elapsed_s;
        const double dt = m.step(limit,points);
        if (!(dt > 0 && dt <= limit && m.audit().elapsed_s > before && m.audit().steps < 1000000))
            throw std::runtime_error("宏观步未能按时推进");
        inspect();
        return dt;
    }

    void report(const char *name) {
        const auto &a = m.audit();
        std::printf("  %s t=%.12g macro_steps=%llu fine_steps=%llu V0=%.15g in=%.15g pump=%.15g open=%.15g V1=%.15g "
                    "max_err=%.12g max_rel=%.12g max_scan_err=%.12g max_owned=%.12g max_handoff=%.12g "
                    "negative=%llu nonfinite=%llu clamped_m3=%.12g\n",name,a.elapsed_s,
                    (unsigned long long)a.steps,(unsigned long long)m.fine_substeps(),a.initial_m3,a.injected_m3,
                    a.pumped_m3,a.boundary_out_m3,a.current_m3,max_absolute,max_relative,max_scan_error,max_owned,
                    handoff,(unsigned long long)a.negative_depth_events,(unsigned long long)a.nan_inf_events,a.clamped_volume_m3);
        check(max_relative <= 1.e-8 && max_owned == 0.0 && a.steps > 0, std::string(name)+" 全程水账守恒");
    }
};

struct Gauge {
    double first = -1.0, time = 0.0, peak = 0.0;
    void record(double t,double q) {
        if (first < 0.0 && q > 0.01) first = t;
        if (q > peak) { peak = q; time = t; }
    }
};

void pulse(bool reverse) {
    Grid grid{7,1,32.0};
    if (!reverse) grid.east = Boundary::open;
    Valley bed;
    MacroWater m(HydraulicTable(bed,grid), reverse ? std::optional<double>(0.28) : std::nullopt);
    Monitor monitor{m};
    const MacroRect window{2,0,2,1};
    monitor.transfer(window,true);
    const double start_fine = monitor.inspect().fine;
    auto first_half = [&] {
        const auto &f = *m.fine();
        double v = 0.0;
        for (int j = 0; j < N; ++j) for (int i = 0; i < N; ++i) {
            const int k = j*2*N+i;
            v += stored(f.bed()[k],f.grid().west_m + (i+0.5)*dx,(j+0.5)*dx,f.cells()[k].h);
        }
        return v;
    };
    const double start_half = first_half();
    auto stocks = [&] {
        std::array<double,2> v{};
        for (size_t i = 0; i < m.volumes().size(); ++i) {
            const int cell = m.table().zones()[i].cell;
            if (cell < 2) v[0] += m.volumes()[i];
            if (cell >= 4) v[1] += m.volumes()[i];
        }
        return v;
    };
    const auto start = stocks();
    std::array<Gauge,5> gauges{};
    double left = 0.0, right = 0.0, min_right = 0.0, max_error = 0.0, rise = 0.0, max_jump = 0.0;
    double center = 0.0, half_error = 0.0;
    double back_start = -1.0, up_start = -1.0, previous_out = 0.0, outlet_peak = 0.0;
    const double end = reverse ? 140.0 : 300.0;
    while (m.audit().elapsed_s < end) {
        const double t0 = m.audit().elapsed_s;
        const double duration = reverse ? 40.0 : 80.0;
        const double limit = std::min(1.0,end-t0);
        const double q = t0 < duration ? (reverse ? 28.0 : 48.0*(1.0 - std::abs(t0-40.0)/40.0)) : 0.0;
        const double dt = monitor.step(limit,{{reverse ? 210.0 : 14.0,15.0,q}});
        const auto &a = m.audit();
        const double t = a.elapsed_s;
        double entry = 0.0, exit = 0.0;
        for (const auto &r : m.interfaces()) {
            if (r.fine_on_positive_side) entry += r.step_m3;
            else exit += r.step_m3;
        }
        left += entry;
        right += exit;
        min_right = std::min(min_right,exit/dt);
        const auto v = stocks();
        const auto *f = m.fine();
        const double vf = f->audit().current_m3;
        const double upstream = v[0]-start[0]-(reverse ? 0.0 : a.injected_m3)+left;
        const double fine = vf-start_fine-left+right;
        const double downstream = v[1]-start[1]-(reverse ? a.injected_m3 : 0.0)-right+a.boundary_out_m3;
        max_error = std::max({max_error,std::abs(upstream),std::abs(fine),std::abs(downstream),
                              std::abs(left-right-f->audit().exchange_m3)});
        double middle = 0.0, first = 0.0, last = 0.0;
        for (size_t i = 0; i < m.table().links().size(); ++i) {
            const auto &link = m.table().links()[i];
            if (link.a < 0 || link.b < 0 || !link.along_x) continue;
            const int from = m.table().zones()[link.a].cell, to = m.table().zones()[link.b].cell;
            if (from == 0 && to == 1) first += m.flows()[i];
            if (from == 2 && to == 3) middle += m.flows()[i];
            if (from == 4 && to == 5) last += m.flows()[i];
        }
        center += middle*dt;
        const double half_change = first_half()-start_half;
        half_error = std::max({half_error,std::abs(half_change-left+center),
                              std::abs(vf-start_fine-half_change-center+right)});
        gauges[0].record(t,first);
        gauges[1].record(t,entry/dt);
        gauges[2].record(t,middle);
        gauges[3].record(t,exit/dt);
        gauges[4].record(t,last);
        outlet_peak = std::max(outlet_peak,(a.boundary_out_m3-previous_out)/dt);
        previous_out = a.boundary_out_m3;
        for (int side : {0,1}) {
            const int k = 7*2*N + side*(2*N-1);
            const double stage = f->cells()[k].h + f->bed()[k].bed_y;
            const int zone = m.table().sites()[m.table().site_at(side ? 129.0 : 63.0,15.0)].zone;
            const double remote = m.table().zones()[zone].storage.stage(m.volumes()[zone]);
            if (f->cells()[k].h > 0.0 && m.volumes()[zone] > 0.0)
                max_jump = std::max(max_jump,std::abs(stage-remote));
            if (reverse && stage > 0.29) {
                if (side && back_start < 0) back_start = t;
                if (!side && up_start < 0) up_start = t;
            }
            if (side) rise = std::max(rise,stage-0.28);
        }
    }
    std::printf("  %s left_net=%.12g right_net=%.12g min_right_Q=%.12g max_three_region_err=%.12g "
                "max_wet_jump=%.12g outlet_peak=%.12g\n",reverse?"return":"flood",left,right,min_right,max_error,
                max_jump,outlet_peak);
    check(max_error <= 1.e-9*std::max(1.0,m.audit().initial_m3+m.audit().injected_m3) &&
          m.fine_substeps() > m.audit().steps, "实际子步积分与上游、精细、下游三份独立库存一致");
    double sum_left = 0.0, sum_right = 0.0;
    for (const auto &r : m.interfaces()) (r.fine_on_positive_side ? sum_left : sum_right) += r.net_m3();
    std::printf("  center_net=%.12g max_half_err=%.12g register_err=%.12g\n",
                center,half_error,std::max(std::abs(sum_left-left),std::abs(sum_right-right)));
    check(half_error < 1.e-8 && std::abs(sum_left-left) < 1.e-8 && std::abs(sum_right-right) < 1.e-8,
          "中部实际面流量与精细两半库存、双向累计寄存量一致");
    if (!reverse) {
        for (size_t i = 0; i < gauges.size(); ++i) {
            const auto &p = gauges[i];
            std::printf("  gauge=%zu first_s=%.9g peak_s=%.9g Q=%.12g\n",i,p.first,p.time,p.peak);
            check(p.first >= 0.0 && p.peak > 1.0 && (!i || (p.first > gauges[i-1].first && p.time > gauges[i-1].time)),
                  "洪峰依次通过宏观上游、左界、精细中部、右界和宏观下游");
        }
        check(left > 0.0 && right > 0.0 && outlet_peak > 1.0 && m.audit().boundary_out_m3 > 0.0,
              "双界均有净过流，继续传向岛缘");
    } else {
        std::printf("  backwater right_rise=%.12g arrival_right=%.9g arrival_left=%.9g upstream_gain=%.12g\n",
                    rise,back_start,up_start,stocks()[0]-start[0]);
        check(right < 0.0 && min_right < -0.01 && rise > 0.01 && back_start >= 0 && up_start > back_start &&
              left < 0.0 && stocks()[0] > start[0],"下游抬水后净倒灌，水头反向贯穿精细区");
    }
    monitor.transfer(window,false);
    monitor.report(reverse ? "2 reverse" : "1 flood");
}

// 证明确实无需细查的区域可一次返回。其余包含特征的格子必须继续下分。
struct Ridge : Terrain {
    double x0;
    explicit Ridge(double start) : x0(start) {}
    DynamicBedSample sample_cell(double x, double, double) const override {
        return land(x >= x0 && x < x0+2.0 ? 1.5 : 0.0);
    }
    bool uniform_patch(double x, double, double span, DynamicBedSample &b) const override {
        if (x+span/2 > x0 && x-span/2 < x0+2.0) return false;
        b = land(0.0);
        return true;
    }
};

void tables() {
    // 只构建一张均匀 512 m 表，不实例化全块精细求解器。
    const HydraulicTable block(Ridge(1024.0));
    check(block.cells().size()==256 && block.stats().uniform_patches==256 &&
          block.stats().sampled_sites==0 && block.terrain_version()==37, "16×16 宏观格整块按需构建");
    struct Changing : Terrain {
        mutable uint64_t version = 1;
        uint64_t terrain_version() const override { return version; }
        DynamicBedSample sample_cell(double, double, double) const override {
            ++version;
            return land(0.0);
        }
    } changing;
    bool rejected = false;
    try { (void)HydraulicTable(changing,Grid{1,1,32.0}); }
    catch (const std::runtime_error &) { rejected = true; }
    check(rejected, "建表中途版本改变时拒绝发布混合快照");
    const HydraulicTable t(Valley{}, Grid{3,2,32.0});
    double error = 0.0, inverse = 0.0, area_error = 0.0;
    for (int cell = 0; cell < int(t.cells().size()); ++cell) {
        const auto &curve = t.cells()[cell].storage;
        double last = 0.0;
        for (double relative : {0.0,0.001,0.075,0.149,0.22,0.5,1.0,3.0}) {
            const double h = curve.floor()+relative;
            double v = 0.0, a = 0.0;
            for (int j = 0; j < N; ++j) for (int i = 0; i < N; ++i) {
                const int x = cell%3*N+i, z = cell/3*N+j;
                const auto &b = t.sites()[z*t.width()+x].bed;
                const double depth = std::max(0.0,h-b.bed_y);
                v += stored(b,(x+0.5)*dx,(z+0.5)*dx,depth);
                if (h >= b.bed_y) a += b.channel && h < b.bed_y+b.channel->bank_height_m ? 2.0 : 4.0;
            }
            const double tabulated = curve.volume(h);
            if (tabulated < last) throw std::runtime_error("库容曲线非单调");
            last = tabulated;
            error = std::max(error,std::abs(tabulated-v));
            inverse = std::max(inverse,std::abs(curve.stage(v)-h));
            area_error = std::max(area_error,std::abs(curve.surface(h)-a));
        }
    }
    const auto &edge = t.cells()[0].east;
    const auto low = edge.at(edge.sill()+0.1);
    std::printf("  V(H)_error=%.12g H(V)_error=%.12g As_error=%.12g channel sill=%.12g A=%.12g R=%.12g n=%.12g\n",
                error,inverse,area_error,edge.sill(),low.area_m2,low.radius_m,low.manning_n);
    check(error < 1.e-10 && inverse < 1.e-12 && area_error == 0.0,"实测格内库容、面积与反解一致");
    check(edge.at(edge.sill()).area_m2 == 0.0 && std::abs(low.area_m2-0.1)<1.e-12 &&
          std::abs(low.radius_m-0.1/1.2)<1.e-12 && std::abs(low.manning_n-0.035)<1.e-12,
          "一米窄槽过流、湿周与糙率按两侧真实断面计算");
}

void ridge(double start) {
    Ridge bed(start);
    MacroWater m(HydraulicTable(bed,Grid{3,1,32.0}));
    const auto &t = m.table();
    const bool interior = start < 62.0;
    const auto &mid = t.cells()[1];
    const double crest = 1.5;
    check(t.stats().uniform_patches > 0 && t.stats().sampled_sites > 0 && t.stats().refined_cells == 1,
          "均匀区稀采，窄脊所在格加密到 2 m");
    if (interior) check(mid.end_zone - mid.first_zone == 2,"同一宏观格内分出两个独立洼地");
    else check(mid.east.sill() == crest && mid.east.at(crest).area_m2 == 0.0 &&
               std::abs(mid.east.at(crest+0.25).area_m2-8.0)<1.e-12,"整条共享面低于脊顶无通路");
    Monitor monitor{m};
    const int left = t.sites()[t.site_at(start-1,15)].zone;
    const int right = t.sites()[t.site_at(start+3,15)].zone;
    double pre = 0.0, high = 0.0, overtopped = -1.0, crossed = -1.0, pre_flow = 0.0;
    auto observe = [&] {
        const double head = t.zones()[left].storage.stage(m.volumes()[left]);
        if (head > crest && overtopped < 0.0) overtopped = m.audit().elapsed_s;
        const double other = m.volumes()[right];
        if (other > 0.0 && crossed < 0.0) crossed = m.audit().elapsed_s;
        if (overtopped < 0.0) {
            pre = std::max(pre,other);
            for (size_t k = 0; k < t.links().size(); ++k) {
                const auto &e = t.links()[k];
                if (e.a==left && e.b==right) pre_flow = std::max(pre_flow,std::abs(m.flows()[k]));
            }
        }
        if (m.audit().elapsed_s <= 60.0) high = std::max(high,head);
    };
    auto inject = [&](double stop) {
        while (m.audit().elapsed_s < stop) {
            monitor.step(std::min(0.5,stop-m.audit().elapsed_s),{{12,15,15.0}});
            observe();
        }
    };
    inject(60.0);
    const MacroRect patch{1,0,1,1};
    monitor.transfer(patch,true);
    double leaked = 0.0;
    for (int k = 0; k < N*N; ++k)
        if (32+(k%N+0.5)*dx >= start) leaked += m.fine()->cells()[k].h*dx*dx;
    monitor.transfer(patch,false);
    inject(220.0);
    std::printf("  ridge_x=%g coarse_patches=%zu fine_samples=%zu pre_H=%.12g pre_right=%.12g pre_Q=%.12g "
                "active_leak=%.12g over_s=%.12g right_s=%.12g right_m3=%.12g\n",start,t.stats().uniform_patches,
                t.stats().sampled_sites,high,pre,pre_flow,leaked,overtopped,crossed,m.volumes()[right]);
    check(high > 0 && high < crest && pre == 0.0 && pre_flow == 0.0 && leaked == 0.0,"薄脊未越顶时宏观与接管均不串水");
    check(overtopped > 60 && crossed > overtopped && m.volumes()[right] > 1.0,"自然越脊，洪水进入背面洼地");
    monitor.report(interior ? "3a internal ridge" : "3b face ridge");
}


// 连续过流的独立检查：无突变的等宽斜坡，比较接缝相邻水位、整格落差和末段平均流量。
void through_flow() {
    struct Slope : Terrain {
        DynamicBedSample sample_cell(double x, double, double) const override { return land(-0.001*x); }
    } slope;
    Grid g{5,1,32.0};
    g.east = Boundary::open;
    MacroWater m(HydraulicTable(slope,g),0.40);
    Monitor monitor{m};
    monitor.transfer({2,0,1,1},true);
    const double q = 32.0*std::pow(0.5,5.0/3.0)*std::sqrt(0.001)/0.035;
    double in = 0.0, out = 0.0, tail = 0.0, max_step = 0.0, head_scale = 0.0;
    while (m.audit().elapsed_s < 900.0) {
        const double stop = m.audit().elapsed_s < 800.0 ? 800.0 : 900.0;
        const double before = m.audit().boundary_out_m3;
        monitor.step(std::min(1.0,stop-m.audit().elapsed_s),{{8,15,q}});
        if (stop == 800.0) continue;
        for (const auto &r : m.interfaces()) (r.fine_on_positive_side ? in : out) += r.step_m3;
        tail += m.audit().boundary_out_m3 - before;
        auto stage = [&](int cell) {
            const int z = m.table().cells()[cell].first_zone;
            return m.table().zones()[z].storage.stage(m.volumes()[z]);
        };
        const auto &s = *m.fine();
        const double west = s.bed().front().bed_y + s.cells().front().h;
        const double east = s.bed().back().bed_y + s.cells().back().h;
        max_step = std::max({max_step,std::abs(west-stage(1)),std::abs(east-stage(3))});
        head_scale = std::max({head_scale,std::abs(stage(0)-stage(1)),std::abs(stage(3)-stage(4))});
    }
    const double worst = std::max({std::abs(in/(100*q)-1),std::abs(out/(100*q)-1),std::abs(tail/(100*q)-1)});
    std::printf("  steady Qin=%.12g left=%.12g right=%.12g outlet=%.12g rel=%.12g "
                "interface_dH=%.12g full_cell_dH=%.12g\n",q,in/100,out/100,tail/100,worst,max_step,head_scale);
    check(worst < 0.01 && max_step < head_scale,"连续过流两界与外排一致，接缝水位差小于相邻整格落差");
    monitor.report("1b steady");
}

void barriers() {
    struct Cut : Terrain {
        DynamicBedSample sample_cell(double x, double, double) const override {
            auto b = land(0.0);
            b.blocked.east = x == 15.0;
            b.through_void = x == 49.0;
            return b;
        }
    } bed;
    MacroWater m(HydraulicTable(bed,Grid{3,1,32.0}));
    Monitor monitor{m};
    for (int j = 0; j < 20; ++j) monitor.step(0.5,{{5,15,3.0}});
    const auto &t = m.table();
    const int left = t.sites()[t.site_at(5,15)].zone;
    const int behind = t.sites()[t.site_at(17,15)].zone;
    check(behind != left && m.volumes()[behind] == 0.0 && m.audit().boundary_out_m3 == 0.0,
          "单侧 blocked 在格内截断平床，水不跨越阻水面");
    monitor.step(0.5,{{5,15,-1000.0}});
    check(m.audit().pumped_m3 == 30.0 && m.volumes()[left] == 0.0, "宏观抽排以可用库存封顶");
    for (int j = 0; j < 20; ++j) monitor.step(0.5,{{41,15,5.0}});
    const double coarse_out = m.audit().boundary_out_m3;
    monitor.transfer({1,0,1,1},true);
    for (int j = 0; j < 40; ++j) monitor.step(0.5,{{41,15,5.0}});
    monitor.transfer({1,0,1,1},false);
    const double far = m.volumes()[t.sites()[t.site_at(55,15)].zone];
    std::printf("  void macro_out=%.12g coupled_out=%.12g far=%.12g\n",
                coarse_out,m.audit().boundary_out_m3-coarse_out,far);
    check(coarse_out > 0.0 && m.audit().boundary_out_m3 > coarse_out && far == 0.0,
          "贯穿洞在两种所有权下均按开放边界外排，干侧无穿透");
    monitor.report("3c void");
}

void cycles() {
    const Basin bed;
    const MacroRect r{2,1,2,1};
    MacroWater m(HydraulicTable(bed,Grid{6,3,32.0}),30.55);
    Monitor monitor{m};
    const double initial = monitor.inspect().total();
    double cumulative = 0.0, largest = 0.0, peak_fine = 0.0;
    int gains = 0, losses = 0;
    auto note = [&](double delta) {
        cumulative += delta;
        gains += delta > 0.0;
        losses += delta < 0.0;
    };
    for (int i = 0; i < 100; ++i) {
        const double start = monitor.inspect().total();
        monitor.transfer(r,true);
        const auto acquired = monitor.inspect();
        if (acquired.fine <= 0 || acquired.macro <= 0) throw std::runtime_error("交接没有实际水量");
        peak_fine = std::max(peak_fine,acquired.fine);
        note(acquired.total()-start);
        for (int j = 0; j < 3; ++j) monitor.step(0.4,{{73,47,0.7},{141,47,-0.2}});
        const auto before = monitor.inspect();
        monitor.transfer(r,false);
        note(monitor.inspect().total() - before.total());
        for (int j = 0; j < 3; ++j) monitor.step(0.4,{{73,47,0.7},{141,47,-0.2}});
        largest = std::max(largest,m.audit().residual_m3());
    }
    const auto &a = m.audit();
    std::printf("  cycles=%d/%d peak_fine=%.15g start=%.15g end=%.15g sum_handoffs=%.15g drift=%.15g "
                "max_cycle_err=%.12g\n",monitor.activations,monitor.sleeps,peak_fine,initial,a.current_m3,cumulative,
                a.current_m3-initial-a.injected_m3+a.out_m3(),largest);
    std::printf("  signed_handoffs +%d -%d exact=%d\n",gains,losses,200-gains-losses);
    check(monitor.activations == 100 && monitor.sleeps == 100 && !m.fine() && m.fine_substeps() > 300 &&
          std::abs(a.injected_m3-0.7*a.elapsed_s) < 1.e-9 && std::abs(a.pumped_m3-0.2*a.elapsed_s) < 1.e-9 &&
          std::abs(cumulative) <= 1.e-10*initial &&
          largest <= 1.e-8*initial,"100 次带源汇、带子步的交接和休眠没有持续体积漂移");
    monitor.report("4 cycles");
}

void lake() {
    const Basin bed;
    constexpr double level = 30.55;
    const MacroRect r{2,1,2,1};
    MacroWater m(HydraulicTable(bed,Grid{6,3,32.0}),level);
    Monitor monitor{m};
    const auto before = monitor.inspect();
    monitor.transfer(r,true);
    const auto acquired = monitor.inspect();
    double coarse_error = 0.0, fine_error = 0.0, dry_added = 0.0, max_face_q = 0.0;
    int wet[2]{}, dry[2]{};
    const auto &t = m.table();
    for (int side : {0,1}) for (int j = 0; j < N; ++j) {
        const int k = j*N*2 + (side ? N*2-1 : 0);
        if (m.fine()->cells()[k].h > 0.0) ++wet[side];
        else ++dry[side];
    }
    while (m.audit().elapsed_s < 600.0) {
        const double dt = monitor.step(std::min(1.0,600.0-m.audit().elapsed_s));
        const auto &fine = *m.fine();
        double dry_volume = 0.0;
        for (size_t i = 0; i < fine.cells().size(); ++i) {
            const double h = fine.cells()[i].h;
            const auto &b = fine.bed()[i];
            if (b.bed_y < level) fine_error = std::max(fine_error,std::abs(h+b.bed_y-level));
            else dry_volume += fine.sections()[i].stored_depth(h)*dx*dx;
        }
        std::vector<double> heads(t.zones().size());
        for (size_t i = 0; i < t.zones().size(); ++i) {
            const auto &z = t.zones()[i];
            if (m.owned_by_fine(z.cell)) continue;
            heads[i] = z.storage.stage(m.volumes()[i]);
            if (z.storage.floor() < level) coarse_error = std::max(coarse_error,std::abs(heads[i]-level));
        }
        for (const auto &site : t.sites()) {
            if (site.zone < 0 || m.owned_by_fine(t.zones()[site.zone].cell)) continue;
            if (site.bed.bed_y >= level && heads[site.zone] > site.bed.bed_y)
                dry_volume += site.section.stored_depth(heads[site.zone]-site.bed.bed_y)*dx*dx;
        }
        for (const auto &face : m.interfaces())
            max_face_q = std::max(max_face_q,std::abs(face.step_m3)/dt);
        dry_added = std::max(dry_added,dry_volume);
    }
    monitor.transfer(r,false);
    const auto after = monitor.inspect();
    std::printf("  static wet=%d/%d dry=%d/%d macro_dH=%.12g fine_dH=%.12g speed=%.12g substep_Q=%.12g "
                "macro_Q=%.12g dry_m3=%.12g before=%.15g active=%.15g+%.15g after=%.15g\n",wet[0],wet[1],dry[0],dry[1],
                coarse_error,fine_error,monitor.max_fine_speed,monitor.max_edge,max_face_q,dry_added,
                before.macro,acquired.macro,acquired.fine,after.macro);
    check(wet[0] && wet[1] && dry[0] && dry[1] && acquired.macro > 0.0 && acquired.fine > 0.0,
          "两侧接缝均横跨干湿岸线且有水交接");
    check(std::max(coarse_error,fine_error) <= 1.e-5 && monitor.max_fine_speed <= 1.e-5 &&
          monitor.max_edge <= 1.e-9 && max_face_q <= 1.e-9 && dry_added == 0.0,"600 秒跨界静湖保持");
    monitor.report("5 still");
}

} // namespace swe_a3_checks

void test_swe_a3() {
    namespace a3 = swe_a3_checks;
    auto test = [](const char *name, void (*fn)()) {
        try { fn(); }
        catch (const std::exception &e) { check(false,std::string(name)+" "+e.what()); }
    };
    test("flood",[] { a3::pulse(false); });
    test("steady",a3::through_flow);
    test("return",[] { a3::pulse(true); });
    test("table",a3::tables);
    test("internal ridge",[] { a3::ridge(46.0); });
    test("face ridge",[] { a3::ridge(62.0); });
    test("barriers",a3::barriers);
    test("cycles",a3::cycles);
    test("lake",a3::lake);
}
