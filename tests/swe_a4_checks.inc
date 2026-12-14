// 只测物理量、确定性和失败原子性。性能记录统一由 zhouzhu_swe_bench 产生。
namespace swe_a4_checks {
using namespace swe;

// 逐字段保留原始 double 位，包括零的符号。比较数组本身，哈希只作日志摘要。
struct Snapshot {
    std::vector<uint64_t> words;
    uint64_t hash = 14695981039346656037ULL;
    void word(uint64_t w) {
        words.push_back(w);
        hash = (hash ^ w) * 1099511628211ULL;
    }
    void real(double v) {
        if (!std::isfinite(v)) throw std::domain_error("nonfinite snapshot");
        uint64_t bits;
        std::memcpy(&bits,&v,sizeof(bits));
        word(bits);
    }
    void audit(const Audit &a) {
        for (double x : {a.initial_m3,a.current_m3,a.injected_m3,a.pumped_m3,a.boundary_out_m3,
                         a.exchange_m3,a.clamped_volume_m3,a.elapsed_s}) real(x);
        word(a.steps);
        word(a.negative_depth_events);
        word(a.nan_inf_events);
    }
    void curve(const StorageCurve &c) {
        word(c.levels().size());
        for (auto &level : c.levels()) { real(level.y); real(level.area); real(level.volume); }
    }
    void profile(const FaceProfile &p) {
        word(p.bands().size());
        if (!p.bands().empty()) real(p.sill());
        for (auto &b : p.bands()) {
            word(b.a); word(b.b); real(b.width_m); real(b.step_m); real(b.n_squared); real(b.sill_m);
        }
    }
    void table(const HydraulicTable &t) {
        word(t.terrain_version());
        word(t.stats().uniform_patches); word(t.stats().refined_cells); word(t.stats().sampled_sites);
        word(t.zones().size()); word(t.links().size());
        for (const auto &s : t.sites()) {
            const auto &b = s.bed;
            word(s.zone); real(b.bed_y); word(b.surface_mat); word(b.valid_land); word(b.through_void);
            real(b.manning_n); real(b.infiltration_m_s);
            word(b.blocked.west); word(b.blocked.east); word(b.blocked.north); word(b.blocked.south);
            real(s.section.lo); real(s.section.hi); real(s.section.bank_m); real(s.section.full_width_m);
            word(s.section.along_x); word(s.section.crosses_low); word(s.section.crosses_high);
        }
        for (const auto &cell : t.cells()) {
            word(cell.first_zone); word(cell.end_zone);
            curve(cell.storage); profile(cell.east); profile(cell.south);
        }
        for (const auto &z : t.zones()) { word(z.cell); curve(z.storage); }
        for (const auto &e : t.links()) {
            word(e.a); word(e.b); word(e.along_x); real(e.distance_m); profile(e.profile);
        }
    }
    void solver(const Solver &s) {
        audit(s.audit());
        for (const auto &q : s.cells()) { real(q.h); real(q.hu); real(q.hv); }
        for (const auto &f : s.discharges()) { real(f.east); real(f.south); }
    }
    void macro(const MacroWater &m, uint64_t expected_rejections = 0) {
        Audit accepted = m.audit();
        if (accepted.nan_inf_events != expected_rejections)
            throw std::runtime_error("unexpected nonfinite count");
        accepted.nan_inf_events -= expected_rejections;
        audit(accepted);
        word(m.fine_substeps());
        for (auto x : m.volumes()) real(x);
        for (auto x : m.flows()) real(x);
        for (auto &r : m.interfaces()) {
            word(r.link); word(r.fine_on_positive_side); real(r.step_m3); real(r.positive_m3);
            real(r.negative_m3); real(r.peak_abs_m3s); real(r.peak_fine_face_m3s);
        }
        if (m.fine()) solver(*m.fine());
    }
};

struct Bed : DynamicBedSampler {
    uint64_t terrain_version() const override { return 14; }
    DynamicBedSample sample(double x, double z) const override {
        DynamicBedSample b;
        b.valid_land = true;
        b.bed_y = 0.05*std::cos(x*0.25) + 0.0016*(z-29)*(z-29) - x*0.001;
        b.manning_n = z < 30 ? 0.035 : 0.045;
        if (z == 29.0) {
            b.channel = BedChannel{BedChannel::Axis::x,29.0,1.0,0.25};
            b.bed_y -= 0.25;
        }
        b.through_void = x==59 && (z==25 || z==33);
        b.blocked.east = x==51 && z<17;
        return b;
    }
};

double water_error(const Audit &a) {
    const double rel = a.residual_m3()/std::max(1.0,a.initial_m3+a.injected_m3+a.out_m3()+std::abs(a.exchange_m3));
    if (!(rel <= 1.e-8) || a.nan_inf_events || a.negative_depth_events || a.clamped_volume_m3 != 0.0)
        throw std::runtime_error("SWE A4 water audit");
    return rel;
}

Snapshot exercise(JobPool *pool, double &worst) {
    Snapshot result;
    Bed bed;
    Grid g{48,32,2.0};
    g.east=Boundary::open;
    Solver s(g,bed,[](double x,double,const DynamicBedSample &b) {
        return State{std::max(0.0,(x<36 ? 0.52 : 0.17)-b.bed_y)};
    });
    const std::vector<Source> feed{{2.75,{{3,14,1.0},{4,14,2.0},{3,15,3.0}},1.1,-0.25},
                                   {-0.065,{{32,14},{32,15}}}};
    for (int i=0; i<48; ++i) {
        result.real(s.step(0.3,feed,nullptr,pool));
        worst=std::max(worst,water_error(s.audit()));
        if (i%8==7) result.solver(s);
    }
    check(s.audit().injected_m3>0 && s.audit().pumped_m3>0 && s.audit().boundary_out_m3>0,
          "确定性对照实际涉及注水、抽排与外排");
    Grid domain{5,2,32.0};
    domain.east=Boundary::open;
    MacroWater m(HydraulicTable(bed,domain,pool),0.35);
    result.table(m.table());
    m.activate({1,0,3,2});
    result.macro(m);
    const std::vector<swe::WaterPoint> sources{{5,29,5.0},{41,29,2.0},{85,27,-0.1},{151,31,0.8}};
    for (int i=0; i<20; ++i) {
        result.real(m.step(0.4,sources,pool));
        worst=std::max({worst,water_error(m.audit()),water_error(m.fine()->audit())});
        if (i%4==3) result.macro(m);
    }
    check(m.fine_substeps()>20 && !m.interfaces().empty(),"实际推进多子步并记录粗细界");
    m.sleep();
    result.macro(m);
    worst=std::max(worst,water_error(m.audit()));
    return result;
}

void repeat() {
    double worst=0.0;
    Snapshot reference;
    for (int threads : {1,2,4}) {
        JobPool jobs;
        if (threads>1) jobs.start(threads);
        for (int iteration=0; iteration<3; ++iteration) {
            const auto snapshot=exercise(threads>1 ? &jobs : nullptr,worst);
            if (reference.words.empty()) reference=snapshot;
            const bool same = snapshot.words==reference.words;
            check(same && reference.hash==snapshot.hash,"全量逐字段位模式及状态哈希一致");
            std::printf("  workers=%d run=%d words=%zu hash=%016llx max_diff=%s\n",
                threads,iteration+1,snapshot.words.size(),(unsigned long long)snapshot.hash,same?"0":"MISMATCH");
        }
        check(threads==1 || (jobs.get_ran()>0 && !jobs.busy(JobPool::key(JobKind::SWE,0)) && jobs.lane_idle(0)),
              "任务池实际执行并收齐条带");
    }
    std::printf("  max_relative=%.15g negative=0 nonfinite=0 clamped_m3=0\n",worst);
}

void real_island() {
    const auto bytes=read_bytes(std::string(ZHOUZHU_SOURCE_DIR)+
            "/build/island-body-6068-hydro1/game/groups/6068/watershed/island-1.zib");
    if (bytes.empty()) { check(false,"A4 缺少封存实岛"); return; }
    const IslandBedSampler terrain(bytes,6068,1);
    const auto &st=terrain.body().reaches.at(0).stations.at(0);
    const auto b=terrain.sample(st.x,st.z);
    const auto original=terrain.body().sample_surface(st.x,st.z);
    check(b.valid_land && b.bed_y==original.ground_y && b.surface_mat==original.surface_mat &&
          b.infiltration_m_s==skyisle::island::subsurface_mat_ksat_m_day(b.surface_mat)/86400.0 &&
          b.manning_n>0,"实岛床高、地貌、导水率与真实档案一致");
    Grid g{3,2,32.0,st.x-48.0,st.z-32.0};
    Snapshot expected;
    expected.table(HydraulicTable(terrain,g));
    for (int count : {2,4}) {
        JobPool jobs;
        jobs.start(count);
        IslandBedSampler fresh(bytes,6068,1);
        HydraulicTable table(fresh,g,&jobs);
        Snapshot got;
        got.table(table);
        check(got.words==expected.words && table.stats().sampled_sites==table.sites().size() &&
              !table.stats().uniform_patches,"实岛未热身的分页建表与单线程逐位一致，全格采样");
    }
}

void rollback() {
    JobPool jobs;
    jobs.start(4);
    struct FailBed : Bed {
        DynamicBedSample sample(double x,double z) const override {
            if (x>95.0) throw std::runtime_error("sample failed");
            return Bed::sample(x,z);
        }
    };
    bool failed=false;
    try { (void)HydraulicTable(FailBed{},Grid{5,1,32.0},&jobs); }
    catch (const std::runtime_error &) { failed=true; }
    check(failed && jobs.lane_idle(0),"条带异常回到主调线程，所有借用输入已释放");

    // 两端各有有限注入、合计溢出，故意在子步全部完成后的全域核账处拒绝提交。
    // 异常诊断应保留，水柱、面流量、时间、交换和其余已提交账本必须完全回滚。
    swe_checks::Bed flat([](double,double){return 0.0;});
    auto setup = [&] { return HydraulicTable(flat,Grid{5,1,32.0}); };
    MacroWater m(setup(),0.4), control(setup(),0.4);
    const std::vector<swe::WaterPoint> inflow{{79,15,3.0}};
    for (auto *ptr : {&m,&control}) {
        ptr->activate({2,0,1,1});
        ptr->step(0.5,inflow,&jobs);
    }
    const double huge=std::numeric_limits<double>::max()*0.75;
    failed=false;
    try { m.step(1.0,{{5,15,huge},{150,15,huge},{79,15,2.0}},&jobs); }
    catch (const std::domain_error &) { failed=true; }
    auto compare = [&] {
        Snapshot a,b;
        a.macro(m,1);
        b.macro(control);
        return a.words==b.words;
    };
    check(failed && compare(),"末端核账拒绝后原细场、粗场与交换账逐位恢复");
    for (auto *ptr : {&m,&control}) ptr->step(0.5,inflow,&jobs);
    check(compare(),"回滚后再推进与未失败的对照逐位相同");
    std::puts("  worker exception drained; rejected overflow count=1 (fault injection only)");
}
} // namespace swe_a4_checks

void test_swe_a4() {
    try {
        swe_a4_checks::repeat();
        swe_a4_checks::real_island();
        swe_a4_checks::rollback();
    } catch (const std::exception &e) {
        check(false,std::string("SWE A4: ")+e.what());
    }
}
