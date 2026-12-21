namespace water_v2_5c1 {
using namespace swe;
using water_r1_checks::budget;
using water_r1_checks::origin;
using water_v2_5::seconds;
using water_v2_5::Clock;
using water_v2_5::Field;

double residual(const TiledMacroWater &m) {
    const auto &a=m.audit();
    return std::max(a.relative_mass(m.hydro_columns().audit),
        a.residual_m3()/std::max(1.,a.initial_m3+a.hydro_supply_m3+a.artificial_in_m3));
}

void reservoir() {
    ControlStorage c;
    c.add(0.,{},1.);c.add(9.,{},1.);c.finish();
    const double h=c.level(.5*c.stored(10.)).stage_m;
    check(std::abs(h-5.5)<1.e-12 && std::max(0.,h-9.)==0. && c.stored(h)==5.5,
        "5C1 双柱半库存等势面反解");
}

void coupled() {
    constexpr double pi=3.141592653589793;
    DrainShaftState shaft;
    shaft.area_m2=16.;
    shaft.equiv_diameter_m=std::sqrt(64./pi);
    shaft.mean_depth_m=5.;
    shaft.jet(9.81);
    auto spin=shaft;
    spin.circulation=2.*pi*spin.core_radius*std::sqrt(.45*9.81);
    spin.jet(9.81);
    HydraulicGraph graph;
    graph.nodes.resize(3);
    for (auto &node:graph.nodes) {
        node.storage.add(0.,{},1000.);
        node.storage.finish();
    }
    graph.nodes[0].volume=5000.;
    graph.nodes[1].volume=6000.;
    HydraulicPort a,b,gate,in;
    a.kind=HydraulicPort::Shaft;a.width=16.;a.shaft=&shaft;
    b=a;b.shaft=&spin;
    gate.kind=HydraulicPort::Gate;gate.to=2;gate.width=4.;gate.sill=3.;gate.opening=.5;
    in.from=1;in.to=0;in.flow=.2;in.reference=6.;in.tail=5.;in.gain=.02;
    graph.ports={a,b,gate,in};
    graph.compile();
    HydraulicGraph::Result x,y;
    if (!graph.solve(80.,x)) throw std::runtime_error("multi-port trial failed");
    std::reverse(graph.ports.begin(),graph.ports.end());
    graph.compile();
    if (!graph.solve(80.,y)) throw std::runtime_error("reverse trial failed");
    const double inventory=x.volume[0]+x.volume[1]+x.volume[2]+x.transfers[0].volume+x.transfers[1].volume;
    double order=0.;
    for (size_t i=0;i<3;++i) order=std::max(order,std::abs(x.volume[i]-y.volume[i]));
    std::printf("5C1 coupled order=%.11g mass=%.11g events=%u g1=%.9g g2=%.9g g3=%.9g EH=%.9g EQ=%.9g\n",
        order,std::abs(inventory/11000.-1.),x.events,x.crossing[0],x.crossing[1],x.crossing[2],
        x.head_error,x.flow_error);
    check(order<1.e-12 && std::abs(inventory/11000.-1.)<1.e-12 && x.volume[0]>=0 &&
        x.volume[2]>0 && x.volume[1]<6000. && x.transfers[0].volume>0. && x.transfers[1].volume>0.,
        "5C1 双孔、闸门、入流共库端口顺序无关");
    check((x.events&7)==7 && x.crossing[1]<x.crossing[0] && x.crossing[0]<x.crossing[2] &&
        x.head_error<=.002 && x.flow_error<=.003,"5C1 定位供流、淹没和气核哨兵并控制步长误差");
    const auto v=b.evaluate(.3,0.,100.);
    const auto diff=(b.evaluate(.300001,0.,100.).q-b.evaluate(.299999,0.,100.).q)/.000002;
    check(std::abs(v.du-diff)<1.e-7 && !b.evaluate(0.,0.,0.).q,"5C1 零水头活动集与流量导数");
    auto air=b;
    air.width=1600.;
    const auto core=air.evaluate(.3,0.,100.);
    const double dc=(air.evaluate(.300001,0.,100.).q-air.evaluate(.299999,0.,100.).q)/.000002;
    check(core.guard[1]>0. && core.guard[2]>0. && std::abs(core.du-dc)<1.e-7,
        "5C1 孔口容量受限时计入气核面积导数");
    HydraulicGraph pump;
    pump.nodes.push_back(graph.nodes[0]);
    HydraulicPort demand;
    demand.kind=HydraulicPort::Pump;
    demand.flow=1.e5;
    pump.ports={a,demand};
    pump.compile();
    HydraulicGraph::Result draw;
    check(pump.solve(1.,draw) && draw.volume[0]==0. &&
        draw.transfers[0].volume+draw.transfers[1].volume==5000.,"5C1 孔口与超额抽水共同排空，无超取");
    struct Pair final : DynamicBedSampler {
        uint64_t terrain_version() const override {return 51;}
        DynamicBedSample sample(double x,double z) const override {
            auto s=swe_a3_checks::Terrain::land(0.);
            s.through_void=std::abs(z-16.)<2. && std::abs(std::abs(x-16.)-8.)<2.;
            return s;
        }
    } bed;
    Solver reference({16,16,2.},bed,[](double,double,const auto &b){return State{b.holds_water()?5.:0.};});
    const auto dt=reference.step(.02);
    HydraulicGraph::Result initial;
    if (!graph.solve(dt,initial)) throw std::runtime_error("reference trial failed");
    const auto discharged=initial.transfers[2].volume+initial.transfers[3].volume;
    const double rel=std::abs(discharged/reference.audit().boundary_out_m3-1.);
    std::printf("5C1 dual shaft SWE dt=%.6g emitted=%.8g reference=%.8g rel=%.9g\n",
        dt,discharged,reference.audit().boundary_out_m3,rel);
    check(rel<.03 && reference.drain_shafts().size()==2,"5C1 双孔对拍 2 m HLL + SSP-RK2");
}

void clocks() {
    for (int delay:{1,3,30}) for (int mode=0;mode<4;++mode) {
        WaterPace p;
        double complete=0.,peak=0.;
        bool valid=true;
        std::deque<double> outstanding;
        for (int i=0;i<480;++i) {
            const double target=mode==0?10.:mode==1 && i>=80 && i<150?0.:
                mode==2 && i<80?100.:mode==2 && i<180?1.:10.;
            const double dt=i%5?.016:.019;
            if (mode==3 && i==120) {
                p.cancel();outstanding.clear();complete=p.accepted;
            }
            const auto before=p;
            if (int(outstanding.size())>=delay) {
                complete=outstanding.front();outstanding.pop_front();
            }
            const auto d=p.advance(dt,target,complete);
            p.grant(dt);
            outstanding.push_back(p.requested-p.cancelled);
            p.displayed=before.accepted;
            valid&=p.accepted<=p.requested+1.e-12 && p.accepted<=p.solved+1.e-12 &&
                p.accepted>=before.accepted && p.displayed<=p.accepted && p.solved>=before.solved &&
                p.requested>=before.requested && p.actual<=target*1.02 && d<=dt*target+1.e-12 &&
                p.debt()<=12.+1.e-10;
            if (target==10.) peak=std::max(peak,d/dt);
        }
        check(valid && peak>=9.5 && peak<=10.2,"5C1 虚拟墙钟延迟、变速、暂停与换窗");
        std::printf("5C1 clock delay=%d case=%d peak10=%.12g debt=%.8g accepted=%.8g\n",
            delay,mode,peak,p.peak_debt,p.accepted);
    }
}

void isolation(const Field &island) {
    const auto path=std::string(ZHOUZHU_SOURCE_DIR)+"/build/island-body-6068-hydro2/game/groups/6068/watershed/";
    GenConfig cfg;
    std::string error;
    if (!parse_gen_config(read_bytes(path+"config.tsv"),cfg,error)) throw std::runtime_error(error);
    const auto bytes=read_bytes(path+"weather.bin");
    const auto wx=gen_export::read_watershed_weather(reinterpret_cast<const uint8_t*>(bytes.data()),
        bytes.size(),6068,cfg);
    std::atomic<bool> reject_render{false};
    auto prepare=[&](const DynamicWaterSnapshot &,const WaterRenderPayload *) {
        if (reject_render) throw std::length_error("water mesh budget");
        return std::make_shared<WaterRenderPayload>();
    };
    DynamicWaterRuntime rt(island.opening,island.input,wx,island.version,4,island.calendar,prepare);
    rt.set_center(45042.,-19488.);
    auto initial=rt.advance_sync_for_test(0.);
    reject_render=true;
    rt.inject_for_test(false,true);
    auto displayed=rt.advance_sync_for_test(.1);
    const auto first=rt.poll_physics();
    const auto diag=rt.diagnostics();
    reject_render=false;
    PhysicalPace pace;
    double clock=27000.;
    rt.accept_wall(.1,1.,0.,false);
    const auto dt=rt.accept_wall(.1,1.,0.,false);
    pace.accept(clock,dt,rt.diagnostics().clock.actual);
    const auto resumed=rt.advance_sync_for_test(.1);
    check(initial && first && resumed && !diag.failed && diag.render_errors>0 &&
        diag.render_error=="water mesh budget" && diag.rejected==1 && displayed==initial &&
        first->sim_time_s>0. && clock>27000. && resumed->sim_time_s>first->sim_time_s && resumed->render &&
        resumed->island.residual_m3()/resumed->island.initial_m3<1.e-12,
        "5C1 真实备料超限保留显示，拒绝步回滚且物理授时继续");
    std::printf("5C1 isolation render=%llu reject=%llu failed=%d clock=%.10g\n",
        diag.render_errors,diag.rejected,int(diag.failed),clock);
    rt.stop();
}

void overlay(JobPool &pool,const Field &field) {
    constexpr double x=23208.,z=-34776.;
    auto edits=std::make_shared<const MacroTerrainEdits>(MacroTerrainEdits{}.cut_bowl(*field.body,x,z,18.,3.));
    TiledMacroWater water(field.bed(),pool,budget,0.);
    water.activate(origin(x),origin(z));
    auto m=water.with_bed(field.bed(edits),{swe::TileKey::at(x,z)});
    WaterWorks w;
    w.revision=2;w.bed_version=m->snapshot().works()->bed_version;w.next_id=2;
    w.sources[1]={x,z,0.,8.,8.,12.,1.,.5};
    m->install(w);
    double worst=0.;
    bool protected_window=false;
    for (double step:{0.,1.,2.,1.,0.}) {
        if (m->fine()->grid().west_m!=origin(x)+512.*step) m->activate(origin(x)+512.*step,origin(z));
        protected_window|=m->river_audit().guarded_zones>0;
        const double stop=m->audit().elapsed_s+.25;
        while (m->audit().elapsed_s<stop) {
            const auto r=m->advance_time(stop-m->audit().elapsed_s);
            if (r.waiting_for_tiles) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            worst=std::max(worst,residual(*m));
        }
    }
    const auto &q=m->hydro_columns();
    std::printf("5C1 overlay columns=%zu protected=%d rain=%.11g supplied=%.11g ramp=%.10g r=%.9g\n",
        q.entries.size(),int(protected_window),q.audit.rain_m3,q.audit.supplied_m3,m->audit().artificial_in_m3,worst);
    check(protected_window && !q.entries.empty() && q.audit.supplied_m3>0 && q.audit.rain_m3>0 &&
        worst<1.e-12 && std::abs(m->audit().artificial_in_m3-12.)<1.e-10,"5C1 改地逐列及斜坡跨保护窗核销");
}

void island(JobPool &pool,const Field &field) {
    constexpr double x=45042.,z=-19488.;
    auto edit=std::make_shared<const MacroTerrainEdits>(
        MacroTerrainEdits{}.punch(*field.body,{x-16,z-16,x+16,z+16}));
    TiledMacroWater base(field.bed(),pool,budget,0.);
    base.activate(origin(23208.),origin(-34776.));
    base.activate(origin(x),origin(z));
    WaterfallFlow falls;
    falls.add_island(*field.opening);
    base.prime_falls(falls);
    std::set<swe::TileKey> changed;
    for (double i:{x-16,x+16}) for (double j:{z-16,z+16}) changed.insert(swe::TileKey::at(i,j));
    auto m=base.with_bed(field.bed(edit),changed);
    const auto start=Clock::now();
    double worst=0.,trace=0.;
    int first=-1;
    while (m->audit().elapsed_s<180. && m->fold_report().state==sim::FoldState::Unfolded) {
        const auto step=m->advance_time(.125);
        if (step.waiting_for_tiles) {std::this_thread::sleep_for(std::chrono::milliseconds(2));continue;}
        worst=std::max(worst,residual(*m));
        if (first<0) {
            first=0;
            for (int i=0;i<256;++i) first+=m->partition_state(i)==sim::FoldState::Unfolded;
        }
        if (m->audit().elapsed_s>=trace) {
            const auto &a=m->audit();
            const auto frame=m->snapshot();
            const auto &d=frame.drain_shafts().at(0);
            std::printf("5C1 drain t=%.8g wall=%.7g active=%d dt=%.5g Q=%.8g H=%.8g stock=%.8g dh=%.6g dq=%.6g r=%.10g\n",
                a.elapsed_s,seconds(start),first,step.dt,d.flow_m3s,d.head_m,d.stock_m3,m->fold_report().stage_error,
                m->fold_report().flux_error,worst);
            trace+=5.;
        }
    }
    check(first>0 && first<64,"5C1 单孔波前没有解码全湖");
    const auto before=m->fine()->audit().steps;
    const double stop=m->audit().elapsed_s+20.;
    while (m->audit().elapsed_s<stop) m->advance_time(std::min(1.666,stop-m->audit().elapsed_s));
    const auto frame=m->snapshot();
    std::printf("5C1 steady t=%.9g steps=%llu Q=%.9g stock=%.8g retries=%llu r=%.10g\n",
        stop,m->fine()->audit().steps-before,frame.drain_shafts().at(0).flow_m3s,
        m->flight().vertical_volume(),m->fold_report().retries,residual(*m));
    check(m->fold_report().state==sim::FoldState::Steady && before==m->fine()->audit().steps &&
        frame.drain_shafts().at(0).flow_m3s>0. && worst<1.e-12,"5C1 32 m 孔保持放水且自动回折");
    const auto id=field.identity(*m);
    const auto bytes=encode_water_state(frame.export_state(id,true));
    TiledMacroWater copy(m->cache().terrain(),pool,budget,0.);
    copy.import_state(decode_water_state(bytes,id),id,false);
    m->sleep();
    for (double dt:{60.,86400.,336.*86400.}) {
        const auto t=Clock::now();
        m->catchup_macro(dt);
        const auto ms=seconds(t)*1000.;
        copy.catchup_macro(dt);
        const auto &a=m->audit();
        std::printf("5C1 original tiles=%zu init=%.15g current=%.15g Q=%.12g copy tiles=%zu init=%.15g current=%.15g Q=%.12g\n",
            m->loaded().size(),a.initial_m3,a.current_m3,m->snapshot().drain_shafts().at(0).flow_m3s,
            copy.loaded().size(),copy.audit().initial_m3,copy.audit().current_m3,copy.snapshot().drain_shafts().at(0).flow_m3s);
        const double diff=std::abs(a.current_m3-copy.audit().current_m3)/std::max(1.,a.current_m3);
        std::printf("5C1 catchup span=%.0f ms=%.8g jumps=%llu r=%.10g diff=%.10g rain=%.9g emitted=%.9g\n",
            dt,ms,a.catchup_jumps,residual(*m),diff,m->hydro_columns().audit.rain_m3,a.emitted_m3());
        check(ms<1000. && residual(*m)<1.e-12 && diff<1.e-12 && residual(copy)<1.e-12,
            "5C1 带洞改地追算与读档参考轨");
    }
}
} // namespace water_v2_5c1

void test_water_v2_5c1_core() {
    using namespace water_v2_5c1;
    JobPool pool;
    pool.start(8);
    try {
        reservoir();
        coupled();
        clocks();
        const Field field;
        isolation(field);
        overlay(pool,field);
        island(pool,field);
    } catch (const std::exception &e) {check(false,std::string("5C1 ")+e.what());}
}
