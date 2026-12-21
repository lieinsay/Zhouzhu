namespace water_v2_5 {
using namespace swe;
using sim::FoldState;
using Clock=std::chrono::steady_clock;
using water_r1_checks::budget;
using water_r1_checks::origin;
using Field=hydro_recalc_checks::Field;

double seconds(Clock::time_point a) {
    return std::chrono::duration<double>(Clock::now()-a).count();
}

struct Basin final : DynamicBedSampler {
    bool cells=false;
    uint64_t terrain_version() const override {return 508;}
    DynamicBedSample sample(double x,double z) const override {
        auto b=swe_a3_checks::Terrain::land(0.);
        const double span=cells?32.:1024.;
        auto offset=[&](double p) {return p-span*std::floor(p/span);};
        b.blocked={offset(x)<2,offset(x)>span-2,offset(z)<2,offset(z)>span-2};
        return b;
    }
};

void still(JobPool &pool) {
    const auto bed=std::make_shared<Basin>();
    TiledMacroWater m({bed,{},[](double,double,const auto &){return 13.7;}},pool,budget,0.);
    m.activate(256,256);
    const auto before=m.fine()->cells();
    const auto advance=[&](double end) {
        while (m.audit().elapsed_s<end) {
            auto step=m.advance_time(end-m.audit().elapsed_s);
            if (!step.dt) throw std::runtime_error("closed lake stalled");
        }
    };
    advance(1.);
    const auto state=m.fold_report().state;
    check(state==FoldState::Dormant && m.fine()->audit().steps==0,"W5 平湖不启动 CFL");
    sim::FoldRegistry registry;
    auto registration=registry.register_provider(DynamicWaterRuntime::observe_domain(m,6068,1));
    const auto wake=m.wake_count();
    for (int i=0;i<64;++i) {
        const auto unit=registry.find_unit("planet/g6068/i1/water/l1_swe/win");
        if (!unit || unit->fold_state!=FoldState::Dormant || unit->substeps_last_frame ||
                registry.summarize().state_unit_counts[0]<1)
            throw std::runtime_error("unexpected dormant state");
    }
    advance(600.);
    double drift=0.;
    for (size_t k=0;k<before.size();++k) drift=std::max(drift,std::abs(m.fine()->cells()[k].h-before[k].h));
    const auto steps=m.fine()->audit().steps;
    check(!steps && wake==m.wake_count() && m.fold_report().state==state &&
          drift<=1.e-9 && m.fine()->audit().elapsed_s==600.,"W5 六百秒零子步，读探针不唤醒");
    const double old=m.audit().current_m3;
    const auto step=m.step(.01,{{512.,512.,50.}});
    check(m.fine()->audit().steps>0 && m.fold_report().state==FoldState::Unfolded &&
        std::abs(m.audit().current_m3-old-50.*step.dt)<1.e-7,"W5 新来水立刻唤醒且按接受量入账");
    // 独立 SSP-RK2 参考轨。均一平湖可由最小封闭子域严格表示。
    Solver shadow(Grid{4,4,2.},*bed,[](double,double,const auto &){return State{13.7};});
    while (shadow.audit().elapsed_s<600.) shadow.step(600.-shadow.audit().elapsed_s);
    double error=0.;
    for (auto q:shadow.cells())
        error=std::max({error,std::abs(q.h-before.front().h),std::abs(q.hu),std::abs(q.hv)});
    error=std::max(error,drift);
    check(error==0. && shadow.audit().steps>1000,"W5 静止精细轨与无损折叠轨严格零误差");
    std::printf("W5 still exact=%.17g drift_m=%.17g substeps=%llu fine_reference=%llu queries=128\n",
                error,drift,steps,shadow.audit().steps);
}

void storage(JobPool &pool) {
    StorageLaw tank{100.,500.};
    const auto overflow=tank.integrate(100.,{0,9.,1.},200.);
    sim::GuardSet guards;
    guards.input=8.125;guards.error=13.;guards.collision=24.;
    const auto opened=tank.integrate(100.,{0,9.,1.},200.,guards);
    check(overflow.hit && overflow.dt==50. && opened.hit && opened.dt==8.125 &&
          guards.span(2.)==2.,"W5 守卫按满溢、控制事件和请求端点截停");
    const auto constant=opened.in_m3-opened.out_m3;
    double filled=0.;
    for (int i=0;i<8125;++i) filled+=.001*(9.-1.);
    const double e0=std::abs(constant-filled)/constant;
    tank.orifice_m2=.5;
    const auto empty=tank.integrate(400.,{},10000.);
    const auto half=tank.integrate(400.,{},empty.dt*.5);
    const double expected=400./(.62*.5*std::sqrt(2.*9.81));
    double v=400.;
    const double dt=empty.dt/200000.;
    for (int i=0;i<100000;++i) v-=dt*.62*.5*std::sqrt(2.*9.81*v/100.);
    const double e1=std::abs(400.-half.out_m3-v)/v;
    check(e0<=.001 && e1<=.001 && empty.hit && std::abs(empty.dt-expected)<1.e-10 &&
          empty.out_m3==400.,"W5 恒流与非线性底孔独立细步对拍，精确排空");
    std::printf("W5 storage constant_rel=%.14g orifice_rel=%.14g overflow_s=%.12g empty_s=%.12g input_s=%.9g\n",
        e0,e1,overflow.dt,empty.dt,opened.dt);
    // 真正的 V2-3 底孔、库容反解和在途接收链。显式参考轨独立按 20 ms 步进。
    auto floor=std::make_shared<water_v2_3::Lake>();floor->side=4;
    MacroTerrain lake{floor,{},[](double,double,const auto &){return 14.;}};
    TiledMacroWater fast(lake,pool,budget,0.),explicit_model(lake,pool,budget,0.);
    for (auto *domain:{&fast,&explicit_model}) {domain->activate(256.,256.);domain->sleep();}
    fast.catchup_macro(6.);
    double worst=0.;
    water_r1_checks::advance(explicit_model,6.,worst,.02);
    const auto &a=fast.audit();
    const double outlet_error=std::abs(a.emitted_m3()/explicit_model.audit().emitted_m3()-1.);
    std::printf("W5 orifice jumps=%llu steps=%llu emitted=%.12g rel=%.12g mass=%.12g\n",
        fast.fold_report().jumps,a.steps,a.emitted_m3(),outlet_error,a.residual_m3()/a.initial_m3);
    check(fast.fold_report().jumps && a.steps<explicit_model.audit().steps &&
          outlet_error<=.001 && a.residual_m3()/a.initial_m3<=1.e-10,"W5 库容底孔跃迁交给在途库存");
    const std::vector<WaterPhase> schedule{{2.,6.,0.,100.},{4.,0.,3.,20.}};
    PeriodicPort port(schedule),shadow(schedule);
    StorageLaw reservoir{1024.,500.};
    const auto first=port.advance(reservoir,128.,6.);
    check(port.report().state!=FoldState::Periodic && !port.report().cycles &&
        first.in_m3==first.out_m3,"W5 未观察两个完整周期不得锁定");
    const auto second=port.advance(reservoir,128.,6.);
    check(port.report().state==FoldState::Periodic && port.cycle().seconds==6. &&
          port.cycle().low==128. && port.cycle().high==140. && port.cycle().work==280.,
          "W5 锁定实测重复相位、水位极值与累计功");
    const auto jumped=port.advance(reservoir,128.,6001.25);
    double ref=128.,out=0.,work=0.;
    for (int i=0;i<48106;++i) {
        const auto portion=shadow.advance(reservoir,ref,.125,{},false);
        ref+=portion.in_m3-portion.out_m3;
        out+=portion.out_m3;work+=portion.work_j;
    }
    const double dv=std::abs(128.+jumped.in_m3-jumped.out_m3-ref);
    const double dq=std::abs(first.out_m3+second.out_m3+jumped.out_m3-out);
    check(port.report().cycles==1000 && port.phase_s()==1.25 && dv==0 && dq==0 &&
          first.work_j+second.work_j+jumped.work_j==work,"W5 跳整周期和剩余相位对照精细轨");
    const auto cycles=port.report().cycles;
    guards.input=14.75;
    guards.error=sim::GuardSet::never;
    const auto interrupted=port.advance(reservoir,ref,1000.,guards);
    check(interrupted.hit && interrupted.dt==14.75 && port.report().state==FoldState::Unfolded &&
          port.report().cooldown>0,"W5 突发改变立即解除周期锁并进入冷却");
    PeriodicPort high(schedule);
    high.advance(reservoir,128.,12.);
    const auto stop=high.advance({1024.,137.},128.,2000.);
    check(stop.hit && stop.dt==1.5 && high.report().state==FoldState::Unfolded,"W5 不能跨越周期内峰值满溢");
    PeriodicPort valve({{100.,4.,0.,0.,136.},{100.,0.,2.,0.,128.}});
    const auto float_result=valve.advance(reservoir,128.,61.);
    check(valve.report().cycles==8 && float_result.in_m3-float_result.out_m3==4.,"W5 浮球高低位滞回相位");
    auto b=std::make_shared<Basin>();b->cells=true;
    TiledMacroWater periodic({b,{},[](double x,double z,const auto &){return x<32 && z<32?.125:0.;}},pool,budget,0.);
    periodic.set_periodic_port(16,16,schedule);
    periodic.catchup_macro(6013.25);
    sim::FoldRegistry registry;
    auto registration=registry.register_provider(DynamicWaterRuntime::observe_domain(periodic,6068,1));
    check(registry.summarize().state_unit_counts[2]>0 && periodic.fold_report().state==FoldState::Periodic && periodic.fold_report().cycles==1000 &&
          periodic.audit().current_m3==ref && periodic.audit().pumped_m3==out &&
          !periodic.audit().residual_m3(),"W5 离岛周期端口和地表共用一本账");
    std::printf("W5 periodic cycles=%llu dv_m3=%.12g dout_m3=%.12g work_j=%.12g guard_s=%.12g\n",
        cycles,dv,dq,work,interrupted.dt);
}

void absence(JobPool &pool,const Field &island) {
    constexpr double year=336.*86400.;
    const auto b=std::make_shared<Basin>();b->cells=true;
    TiledMacroWater empty({b},pool,budget,0.);
    empty.load({0,0});
    empty.catchup_macro(year);
    check(empty.fold_report().state==FoldState::Dormant && empty.audit().catchup_jumps==1 &&
        empty.audit().current_m3==0.,"W5 无来水干区离岛一年无逐秒空转");
    TiledMacroWater m({b,island.input,[](double,double,const auto &){return .5;}},pool,budget,0.);
    const auto key=swe::TileKey::at(45042.,-19488.);
    m.load(key);
    double land=0,lake=0;
    for (const auto &zone:m.tile(key)->zones()) {land+=zone.effective_m2;lake+=zone.lake_m2;}
    const double initial=m.audit().current_m3;
    const double event=149.*86400.+19.25;
    WaterWorks works;
    works.revision=1;works.next_id=2;
    works.sources.emplace(1,WaterWorkSource{45042.,-19488.,0.,8.,8.,.001});
    m.schedule_works(event,works);
    const auto start=Clock::now();
    m.catchup_macro(year);
    const double ms=seconds(start)*1000.;
    double reference=initial;
    for (int i=0;i<336*24;++i) {
        const double t=island.start+i*3600.;
        const auto q=island.input->integrate(t,t+3600.);
        reference+=land*q.runoff_m3()/island.input->area().effective_m2+lake*q.rain_mm*.001;
    }
    reference+=(year-event)*.001;
    const auto &a=m.audit();
    const double rel=std::abs(a.current_m3/reference-1.);
    std::printf("W5 absence seconds=%.0f jumps=%llu ms=%.9g rel=%.12g hydro=%.14g input=%.14g reference=%.14g actual=%.14g\n",
        a.elapsed_s,a.catchup_jumps,ms,rel,a.hydro_supply_m3,a.artificial_in_m3,reference,a.current_m3);
    check(a.elapsed_s==year && a.catchup_jumps<5000 && ms<1000. && a.hydro_supply_m3>0 &&
          std::abs(a.artificial_in_m3-.001*(year-event))<1.e-7 && rel<=.001 &&
          a.residual_m3()/reference<1.e-10,"W5 实岛 ZHY1 日切、途中开闸和离岛一年库存对拍");
}

void flight(JobPool &pool,const Field &island) {
    TiledMacroWater m(island.bed(),pool,budget,0.);
    m.activate(origin(45042.),origin(-19488.));
    WaterfallFlow falls;
    falls.add_island(*island.opening);
    m.prime_falls(falls);
    const auto reach=std::find_if(falls.falls.begin(),falls.falls.end(),[](const auto &f){return f.reach==0;});
    if (reach==falls.falls.end()) throw std::runtime_error("missing natural reach");
    const double duration=flight_time(reach->y);
    double worst=0.;
    size_t peak=0;
    const auto advance=[&](double t) {
        while (m.audit().elapsed_s<t) {
            const auto part=m.advance_time(std::min(5.,t-m.audit().elapsed_s));
            if (part.waiting_for_tiles) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            worst=std::max(worst,m.audit().residual_m3()/std::max(1.,m.audit().initial_m3));
            peak=std::max(peak,m.flight().packets.size());
        }
    };
    advance(30.);
    auto before=m.snapshot();
    const auto take=m.flight().volume();
    m.activate(origin(reach->x),origin(reach->z));
    double begin=30.,end=0.,front=0.,volume=0.;
    for (const auto &p:m.flight().packets) if (p.source.natural() && uint32_t(p.source.id)==0) {
        begin=std::min(begin,p.begin);
        end=std::max(end,p.end);
        front=std::max(front,p.source.point.y-p.groups[0].point.y);
        volume+=p.water.volume_m3;
    }
    worst=std::max(worst,m.audit().residual_m3()/m.audit().initial_m3);
    check(m.audit().elapsed_s==30. && std::abs(begin-30.+duration)<1.e-9 && end==30. &&
          std::abs(volume-duration*reach->flow)<1.e-8 && std::abs(front-reach->y)<.001 &&
          std::abs(m.flight().volume()-take)<1.e-8 && worst<=1.e-10 && m.audit().remote_through_m3>0,
          "W5 瞬移首帧在途相位完整，稳态库存只交接一次");
    std::printf("W5 mouth start=%.13g end=%.13g drop=%.13g expected=%.13g volume=%.13g rel=%.12g\n",
                begin,end,front,reach->y,volume,worst);
    m.restore(before);
    advance(180.);
    check(peak<=falls.falls.size() && m.audit().remote_through_m3>take && worst<=1.e-10 &&
          m.fold_report().jumps>0,"W5 实岛一百八十秒稳态每口一段，持续外排");
    const double x=45042.,z=-19488.;
    const auto edits=std::make_shared<const MacroTerrainEdits>(MacroTerrainEdits{}.punch(*island.body,
        {x-2,z-2,x+2,z+2}));
    auto cut=m.with_bed(island.bed(edits),{swe::TileKey::at(x,z)});
    const auto &packets=cut->flight().packets;
    check(cut->flight().vertical_volume()>0. &&
          std::none_of(packets.begin(),packets.end(),[](auto &p){return p.source.shaft;}),
          "W5 新穿孔只转移原柱，零历史射流");
    const double end_time=cut->audit().elapsed_s+.05;
    while (cut->audit().elapsed_s<end_time) {
        if (cut->advance_time(end_time-cut->audit().elapsed_s).waiting_for_tiles)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    double fall=0.;
    for (const auto &p:packets) if (p.source.shaft) fall=std::max(fall,p.source.point.y-p.groups[0].point.y);
    check(fall>0 && fall<.1 && cut->audit().residual_m3()<1.e-10*cut->audit().initial_m3,
          "W5 新孔前锋由事件时刻开始重力加速");
    FlightWater stream;
    FlightScene scene;
    scene.cloud_y=-10000.;
    FlightSource source{42,{0.,100.,0.},{2.,0.,0.},4.};
    for (int j=0;j<300;++j) {
        stream.emit(source,.02*j,.02*(j+1),sim::WaterParcel::from_volume(.08));
        stream.advance(.02*j,.02,scene);
    }
    const auto compressed=stream.packets.size();
    scene.wind=[](FlightVector,double){return FlightVector{2.,0.,0.};};
    stream.emit(source,6.,6.02,sim::WaterParcel::from_volume(.08));
    stream.advance(6.,.02,scene);
    source.velocity.x=4.;
    stream.emit(source,6.02,6.04,sim::WaterParcel::from_volume(.12));
    stream.advance(6.02,.02,scene);
    check(compressed<=10 && stream.packets.size()==compressed+2 &&
          std::abs(stream.volume()-24.2)<1.e-10,"W5 稳态流束压缩，风速和流量突变立即分段");
    std::printf("W5 flight real_peak=%zu emit=300 compressed=%zu new_drop=%.12g rel=%.12g\n",peak,compressed,fall,worst);
}

void transfer(const Field &island,const skyisle::island::LocalWaterForcing &weather,bool pulse) {
    sim::FoldRegistry registry;
    DynamicWaterRuntime rt(island.opening,island.input,weather,island.version,8,island.calendar);
    rt.bind_fold_registry(&registry);
    double residual=0.;
    size_t alerts=0;
    const auto audit=[&](DynamicWaterRuntime::Snapshot s) {
        if (!s || !s->error.empty()) throw std::runtime_error(s?s->error:"missing transfer frame");
        residual=std::max(residual,std::abs(s->island.residual_m3())/s->island.initial_m3);
        const auto summary=registry.summarize(4);
        if (!alerts && !summary.thrashing_alerts.empty()) {
            const auto &path=summary.thrashing_alerts.front().scope_path;
            std::printf("W5 transfer alert %s t=%.9g\n",path.c_str(),s->sim_time_s);
            for (const auto &e:registry.events_since(0,512)) if (e.scope_path==path)
                std::printf("  t=%.9g %s -> %s %s\n",e.sim_time_s,sim::fold_state_name(e.from_state),
                    sim::fold_state_name(e.to_state),sim::fold_reason_name(e.reason));
        }
        alerts=std::max(alerts,summary.thrashing_alerts.size());
        return s;
    };
    const auto advance=[&](double dt){return audit(rt.advance_sync_for_test(dt));};
    constexpr double x=23207.,z=-34777.;
    rt.set_center(x,z);
    rt.set_target_rate(10.);
    auto river=advance(10.);
    check(river->fold_state==FoldState::Steady,"W5 移窗前主河已稳态");
    uint64_t source=0;
    if (pulse) {
        source=rt.add_source({x,z,0.,8.,8.,120.,3.,.1},river);
        river=advance(.4);
        check(source && river->fold_state==FoldState::Unfolded && river->island.artificial_in_m3>0.,
              "W5 主河脉冲真实入账并展开");
    } else {
        // 刻意留下后台超前帧，切窗必须按宿主已接收帧的稳态和库存交接。
        advance(.1);
    }
    rt.set_target_rate(0.);
    rt.set_center(45042.,-19488.,river);
    auto lake=advance(0.);
    const auto guards=lake->river_audit.guarded_zones;
    const auto before=lake->macro.read(x,z).value();
    const auto k=river->index_at(x,z);
    if (k<0) throw std::runtime_error("missing river station");
    check(lake->sim_time_s==river->sim_time_s && lake->window_id!=river->window_id &&
          lake->transfer.refused==pulse && (guards>0)==pulse &&
          before.depth_m==river->depth_m[k] && before.vx_m_s==river->vx_m_s[k] && before.vz_m_s==river->vz_m_s[k],
          "W5 同刻移窗保留实柱，只有真实扰动进入保护区");
    rt.set_target_rate(100.);
    if (pulse) {
        rt.request_advance_wall_dt(.005);
        const auto start=Clock::now();
        auto first=rt.poll_physics();
        while (first && first->sim_time_s<=lake->sim_time_s && seconds(start)<10.) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            first=rt.poll_physics();
        }
        audit(first);
        const auto dt=first->sim_time_s-lake->sim_time_s;
        std::printf("W5 guard owners=%zu dt=%.8g pending=%.8g actual=%.8g\n",guards,dt,first->pending_s,first->actual_rate);
        check(first->river_audit.guarded_zones==guards && first->fold_state==FoldState::Steady &&
              first->fine_substeps_last_step==0 &&
              dt>0 && dt<.5 && std::abs(first->pending_s+dt-.5)<1.e-9 && first->actual_rate<95. &&
              first->island.artificial_in_m3>river->island.artificial_in_m3 &&
              first->macro.read(x,z)->depth_m!=before.depth_m &&
              registry.summarize(2).rate_bottleneck!=sim::RateBottleneckKind::None,
              "W5 离窗脉冲继续精算，预算降速保留待解时长");
        while (rt.poll_physics()->pending_s>1.e-8 && seconds(start)<15.)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        auto last=advance(0.);
        rt.set_target_rate(0.);
        if (last->pending_s>1.e-8 || !rt.remove_source(source,last)) throw std::runtime_error("guard pulse timeout");
        lake=advance(0.);
        rt.set_target_rate(100.);
        lake=advance(1.);
        check(lake->river_audit.guarded_zones==guards && !lake->source_count,
              "W5 停泵后仍保护传播中的余波");
    }
    const auto injected=lake->island.artificial_in_m3;
    while ((lake->river_audit.guarded_zones || lake->fold_state!=FoldState::Steady) &&
            lake->sim_time_s-river->sim_time_s<(pulse?200.:10.)) lake=advance(2.);
    check(!lake->river_audit.guarded_zones && lake->fold_state==FoldState::Steady &&
          lake->island.artificial_in_m3==injected,"W5 旧窗自动释放，深湖恢复稳态且无重复注水");
    const auto start=Clock::now();
    double sent=0.;
    // 与同世界无头路径一样连续测满八秒，覆盖完整告警窗后再热返。
    for (int i=1;i<=8*60;++i) {
        std::this_thread::sleep_until(start+std::chrono::duration<double>(i/60.));
        const double wall=seconds(start);
        rt.request_advance_wall_dt(wall-sent);
        sent=wall;
        if (i%15==0) audit(rt.poll_physics());
    }
    const double wall=seconds(start);
    const auto solved=audit(rt.poll_physics());
    const auto rate=(solved->sim_time_s-lake->sim_time_s)/wall;
    rt.set_target_rate(0.);
    const auto shown=audit(rt.poll_snapshot());
    rt.set_center(x,z,shown);
    const auto back=advance(0.);
    double dh=0.,dv=0.;
    int wet=0;
    for (int j=-16;j<=16;++j) for (int i=-16;i<=16;++i) {
        const double px=x+2*i,pz=z+2*j;
        const auto a=shown->macro.read(px,pz);
        if (!a) continue;
        const auto site=back->index_at(px,pz);
        if (site<0) throw std::runtime_error("missing hot return site");
        dh=std::max(dh,std::abs(a->depth_m-back->depth_m[site]));
        if (a->depth_m>.02) {
            ++wet;
            dv=std::max(dv,std::hypot(a->vx_m_s-back->vx_m_s[site],a->vz_m_s-back->vz_m_s[site]));
        }
    }
    std::printf("W5 transfer pulse=%d owners=%zu steady_s=%.8g actual=%.8g pending=%.8g alerts=%zu residual=%.12g hot=%d exact=%d wet=%d dh=%.9g dv=%.9g\n",
        pulse,guards,lake->sim_time_s-river->sim_time_s,rate,solved->pending_s,alerts,residual,
        back->transfer.cached_zones,back->transfer.exact_zones,wet,dh,dv);
    std::fflush(stdout);
    check(rate>=95. && rate<=100.1 && solved->fold_state==FoldState::Steady &&
          solved->island.hydro_supply_m3>lake->island.hydro_supply_m3 && residual<1.e-10 && !alerts,
          "W5 跨窗持续百倍速、全岛守恒且无乒乓");
    check(back->sim_time_s==shown->sim_time_s && back->transfer.cached_zones && back->transfer.exact_zones &&
          wet>0 && dh<1.e-10 && dv<1.e-10 && back->depth_m[k]!=river->depth_m[k],
          "W5 热返交接继承当前库存、形貌和速度，不回放离窗旧水柱");
    rt.stop();
}

void throughput(const Field &island) {
    const auto root=std::string(ZHOUZHU_SOURCE_DIR)+"/build/island-body-6068-hydro2/game/groups/6068/watershed/";
    GenConfig config;
    std::string error;
    if (!parse_gen_config(read_bytes(root+"config.tsv"),config,error)) throw std::runtime_error(error);
    const auto wx=read_bytes(root+"weather.bin");
    const auto weather=gen_export::read_watershed_weather(reinterpret_cast<const uint8_t*>(wx.data()),wx.size(),6068,config);
    for (bool pulse:{false,true}) transfer(island,weather,pulse);
    struct Render final : WaterRenderPayload {uint64_t revision;};
    for (double target:{10.,100.}) {
        std::atomic<int> builds{0};
        auto render=[&](const DynamicWaterSnapshot &s,const WaterRenderPayload *) {
            ++builds;
            auto out=std::make_shared<Render>();
            out->revision=s.revision;
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
            return out;
        };
        sim::FoldRegistry registry;
        DynamicWaterRuntime rt(island.opening,island.input,weather,island.version,8,island.calendar,render);
        rt.bind_fold_registry(&registry);
        const bool active=target==10.;
        rt.set_center(active?23207.:45042.,active?-34777.:-19488.);
        rt.set_target_rate(target);
        const auto base=rt.advance_sync_for_test(active?6.:2.);
        if (!base || !base->error.empty()) throw std::runtime_error(base?base->error:"missing frame");
        const auto count=builds.load();
        const auto start=Clock::now();
        double sent=0.;
        for (int i=1;i<=300;++i) {
            std::this_thread::sleep_until(start+std::chrono::duration<double>(i/60.));
            const double wall=seconds(start);
            rt.request_advance_wall_dt(wall-sent);
            sent=wall;
        }
        const double wall=seconds(start);
        const auto solved=rt.poll_physics(),shown=rt.poll_snapshot();
        if (!solved || !solved->error.empty()) throw std::runtime_error(solved?solved->error:"no progress");
        const double rate=(solved->sim_time_s-base->sim_time_s)/wall;
        const auto summary=registry.summarize(4);
        const auto frames=solved->revision-base->revision;
        const auto rendered=builds.load()-count;
        const auto residual=solved->island.residual_m3()/solved->island.initial_m3;
        std::printf("W5 rate target=%.0f wall_s=%.8g actual=%.9g simulated=%.9g frames=%llu render=%d pending=%.6g jumps=%llu residual=%.12g alerts=%zu\n",
            target,wall,rate,solved->sim_time_s-base->sim_time_s,frames,rendered,solved->pending_s,solved->fold.jumps,
            residual,summary.thrashing_alerts.size());
        for (size_t i=0;i<std::min<size_t>(3,summary.thrashing_alerts.size());++i) {
            const auto &path=summary.thrashing_alerts[i].scope_path;
            std::printf("W5 alert %s\n",registry.unit_json(path).c_str());
            for (const auto &e:registry.events_since(0,512)) if (e.scope_path==path)
                std::printf("  t=%.8g %s -> %s %s\n",e.sim_time_s,sim::fold_state_name(e.from_state),
                    sim::fold_state_name(e.to_state),sim::fold_reason_name(e.reason));
        }
        std::fflush(stdout);
        check(rate>=target*.95 && rate<=target*1.001 && residual<1.e-10 &&
              solved->island.hydro_supply_m3>base->island.hydro_supply_m3 &&
              solved->island.current_m3!=base->island.current_m3 && rendered>1 && frames>uint64_t(rendered) &&
              shown && shown->render && static_cast<const Render &>(*shown->render).revision==shown->revision,
              "W5 实岛持续倍率、水账与异步旧帧安全");
        check(summary.thrashing_alerts.empty(),"W5 常规扰动后无重折乒乓");
        if (!active) {
            rt.set_target_rate(0.);
            auto accepted=rt.poll_snapshot();
            const auto id=rt.add_source({45042.,-19488.,0.,8.,8.,240.,5.,.25},accepted);
            const auto edit=rt.advance_sync_for_test(0.);
            rt.set_target_rate(100.);
            rt.request_advance_wall_dt(.02);
            const auto wait=Clock::now();
            auto pulse=rt.poll_physics();
            while (pulse && pulse->sim_time_s<=edit->sim_time_s && seconds(wait)<10.) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                pulse=rt.poll_physics();
            }
            if (!pulse || !pulse->error.empty()) throw std::runtime_error("failed pulse");
            const double advanced=pulse->sim_time_s-edit->sim_time_s;
            const auto bottleneck=registry.summarize(2).rate_bottleneck;
            std::printf("W5 pulse dt=%.12g pending=%.12g rate=%.9g reason=%s\n",advanced,pulse->pending_s,
                pulse->actual_rate,sim::rate_bottleneck_name(bottleneck));
            check(id && advanced>0 && advanced<2. && pulse->pending_s+advanced>=2.-1.e-9 &&
                pulse->actual_rate<95. && pulse->fine_substeps_last_step && pulse->island.artificial_in_m3>0 &&
                pulse->island.residual_m3()<1.e-10*pulse->island.initial_m3 &&
                bottleneck!=sim::RateBottleneckKind::None,"W5 强瞬态受预算降速，未解时间保留且不丢账");
            rt.set_target_rate(0.);
            if (!rt.remove_source(id,pulse)) throw std::runtime_error("failed to retire pulse");
            const auto closed=rt.advance_sync_for_test(0.);
            rt.set_target_rate(1.);
            const auto recovered=rt.advance_sync_for_test(10.);
            const auto stats=registry.summarize(4);
            std::printf("W5 recovery cooldown=%.9g state=%d alerts=%zu transitions=%llu\n",
                closed->fold.cooldown,int(recovered->fold_state),stats.thrashing_alerts.size(),stats.total_transitions);
            check(closed->fold.cooldown>0 && recovered->fold.cooldown==0. &&
                recovered->fold_state==FoldState::Steady && stats.total_transitions>0 &&
                stats.thrashing_alerts.empty(),"W5 真实水源扰动后冷却、重新收敛且无乒乓");
        }
        rt.stop();
    }
}
} // namespace water_v2_5

void test_water_v2_5_time_folding() {
    using namespace water_v2_5;
    JobPool pool;
    pool.start(4);
    try {
        still(pool);
        storage(pool);
        const Field island;
        absence(pool,island);
        flight(pool,island);
        throughput(island);
    } catch (const std::exception &e) {check(false,std::string("W5 ")+e.what());}
}
