namespace water_v2_2 {
using namespace swe;
using Field=hydro_recalc_checks::Field;
const auto output=std::filesystem::path(ZHOUZHU_SOURCE_DIR)/"build/water-v2-2-verification";

using Station=water_v2_1::Station;
using Probes=std::vector<water_v2_1::Probe>;

struct Totals {
    double volume=0,mx=0,mz=0,energy=0;
};

Totals totals(const Solver &solver) {
    Totals t;
    for (size_t k=0;k<solver.cells().size();++k) {
        const auto &q=solver.cells()[k];
        if (!q.h) continue;
        const auto &section=solver.sections()[k];
        const double v=4*section.stored_depth(q.h),u=q.hu/q.h,w=q.hv/q.h;
        const double above=std::max(0.,q.h-section.bank_m),width=section.hi-section.lo;
        t.volume+=v;
        t.mx+=v*u; t.mz+=v*w;
        t.energy+=1000*(.5*v*(u*u+w*w)+9.81*(v*(solver.bed()[k].bed_y+q.h)
                      -2*(width*q.h*q.h+(1-width)*above*above)));
    }
    return t;
}

void energy() {
    struct Two final : DynamicBedSampler {
        uint64_t terrain_version() const override {return 1;}
        DynamicBedSample sample(double x,double z) const override {
            if (x<0 || x>=4 || z<0 || z>=2) return {};
            auto s=swe_a3_checks::Terrain::land(x<2?1.:0.);
            s.blocked={x<2,x>=2,true,true};
            s.river_tx=32767;
            return s;
        }
    };
    JobPool pool; pool.start(2);
    MacroTerrain terrain{std::make_shared<Two>()};
    terrain.initial_depth=[](double,double,const auto &b){return 2.-b.bed_y;};
    terrain.initial_column=[](double,double,const auto &b,double *) {
        const double h=2.-b.bed_y;
        return State{h,h,0};
    };
    TiledMacroWater m(terrain,pool,water_r1_checks::budget,0.);
    m.activate(0,0);
    const auto start=totals(*m.fine());
    const double weight=std::cbrt(4.),scale=3./(1.+2.*weight);
    const double gain=(1.+2.*weight*weight)*scale*scale/3.-1.;
    check(gain>.0395 && gain<.0397,"W2 原两柱公式的动能反例");
    std::ofstream trace(output/"energy.csv");
    trace<<"trip,old_gain,V0,V1,px0,px1,pz0,pz1,E0,E1\n";
    trace.precision(17);
    double dv=0,dp=0,de=0;
    for (int i=0;i<10;++i) {
        m.sleep();
        const auto &a=m.audit();
        dv=std::max(dv,std::abs(a.macro_current_m3-start.volume));
        m.set_window_memory_slots(0);
        m.activate(0,0);
        const auto end=totals(*m.fine());
        dv=std::max(dv,std::abs(end.volume-start.volume));
        dp=std::max(dp,std::hypot(end.mx-start.mx,end.mz-start.mz));
        de=std::max(de,end.energy-start.energy);
        trace<<i+1<<','<<gain<<','<<start.volume<<','<<end.volume<<','<<start.mx<<','<<end.mx<<','
             <<start.mz<<','<<end.mz<<','<<start.energy<<','<<end.energy<<'\n';
    }
    check(dv<=1.e-10*start.volume && dp<=1.e-12 && de<=32*std::numeric_limits<double>::epsilon()*start.energy,
          "W2 两柱无外力冷折叠往返不增能且保持两向动量");
    std::printf("W2 energy old=%.8g dV=%.9g dP=%.9g dE=%.9g\n",gain,dv,dp,de);
}

struct Channel : DynamicBedSampler {
    bool bend=false;
    double axis(double x) const {return bend ? 79.+4.*std::sin(x*.035) : 79.;}
    bool river(double x,double z) const {return std::abs(z-axis(x))<3.;}
    uint64_t terrain_version() const override {return 21;}
    DynamicBedSample sample(double x,double z) const override {
        if (x<0 || x>=1024 || z<32 || z>=128) return {};
        auto s=swe_a3_checks::Terrain::land(.01*(1024-x)+(river(x,z)?0.:.8));
        s.blocked={x<2,false,z<34,z>=126};
        return s;
    }
};

MacroTerrain channel(bool bend,double depth) {
    auto bed=std::make_shared<Channel>(); bed->bend=bend;
    MacroTerrain t{bed};
    t.river_site=[bed](double x,double z) {
        return bed->river(x,z)?RiverSite{0,x,1.,bed->bend?.14*std::cos(x*.035):0.}:RiverSite{};
    };
    t.initial_depth=[=](double x,double z,const auto &){return bed->river(x,z)?depth:0.;};
    t.initial_column=[=](double x,double z,const auto &,double *) {
        const double h=bed->river(x,z)?depth:0.;
        return State{h,h*std::pow(h,2./3.)*.1/.035,0.};
    };
    return t;
}

void evolve(TiledMacroWater &m,double target,const std::vector<WaterRegion> &regions={},double limit=.1) {
    while (m.audit().elapsed_s<target) {
        const auto r=m.step(std::min(limit,target-m.audit().elapsed_s),{},regions);
        if (r.waiting_for_tiles) {std::this_thread::sleep_for(std::chrono::milliseconds(2));continue;}
        if (!(r.dt>0)) throw std::runtime_error("no progress");
        swe_c2_checks::Check{}.scan(m);
    }
}

void hydraulics() {
    const auto rapid=saint_venant(2,2,8.,0.,.1,0.,3.,3.,0.);
    const auto free=saint_venant(2,0,8.,0.,.1,0.,3.,0.,-9.);
    const auto back=saint_venant(1,2,0.,0.,0.,0.,3.,4.,14.);
    const auto jump=saint_venant(1,5,6.,.3,0.,0.,3.,7.,117.72);
    const auto thin=saint_venant(.19,2.59e-5,.2,0.,0.,0.,.965,.011,-.0885);
    check(thin.area>0 && std::abs(thin.discharge/thin.area)<=thin.wave &&
          rapid.area==2. && free.area==2.,"W2 漫滩退水的 HLL 速度满足特征界，禁止沿用干侧过水面积");
    check(rapid.discharge==16. && rapid.discharge==free.discharge && rapid.left==128. &&
          back.discharge<0 && jump.discharge<6. && jump.left>0,"W2 超临界单向特征、回水与水跃两侧压力");
    JobPool pool;pool.start(6);
    TiledMacroWater flood(channel(false,1.15),pool,water_r1_checks::budget,0.);
    flood.load({0,0});flood.load({1,0});
    evolve(flood,3.);
    const auto f=flood.river_audit();
    const double h=flood.read(255,71)->depth_m;
    check(f.bank_ports && f.bank_out_m3[0]>0 && f.bank_out_m3[1]>0 && h>0 &&
          flood.audit().residual_m3()<1.e-8,"W2 实床洪水越过两侧满岸，漫滩得水且全域闭合");
    evolve(flood,5.,{{240,70,272,74,80.}});
    const auto reverse=flood.river_audit();
    check(reverse.bank_in_m3[0]+reverse.bank_in_m3[1]>0,"W2 漫滩反向回灌主槽");
    auto t=channel(false,.3);
    TiledMacroWater dam(t,pool,water_r1_checks::budget,0.);
    dam.load({0,0}); dam.load({1,0});
    const auto count=dam.river_audit().segments;
    WaterWorks w;
    w.dams.emplace(1,TemporaryDam{512,79,1.5707963267948966,92,4,7.,0,4,{}});
    w.revision=1; w.next_id=2; w.bed_version=2;
    dam.install(w);
    const double start=dam.read(509,79)->depth_m;
    double leakage=0;
    for (int i=1;i<=250;++i) {
        evolve(dam,i*.1);
        leakage=std::max(leakage,std::abs(dam.macro_discharge(512,true)));
    }
    const auto a=dam.read(509,79).value();
    const auto after=dam.river_audit().segments;
    check(count>after && after>0 && !dam.tile(a.tile)->zones()[a.zone].river &&
          a.depth_m>start && !leakage && dam.audit().residual_m3()<1.e-8,
          "W2 在河槽跨页筑坝，真实移交自由水面、上游蓄水、坝下零穿漏");
    std::printf("W2 bank ports=%zu left=%.9g right=%.9g back=%.9g flood_h=%.9g dam=%zu/%zu h=%.9g/%.9g leak=%.9g\n",
        f.bank_ports,f.bank_out_m3[0],f.bank_out_m3[1],reverse.bank_in_m3[0]+reverse.bank_in_m3[1],h,count,after,start,a.depth_m,leakage);
}

void lake() {
    JobPool pool;pool.start(6);
    auto b=std::make_shared<swe_c2_checks::Terrain>(swe_c2_checks::Terrain::lake);
    TiledMacroWater m({b,{},[](double,double,const auto &bed){return std::max(0.,.06-bed.bed_y);}},
                      pool,water_r1_checks::budget,0.);
    m.activate(256,256);
    double error=0,speed=0;
    for (int j=1;j<=10;++j) {
        evolve(m,j*60.,{},2.);
        m.activate(j%2?480.:32.,256.);
        for (int z=1;z<672;z+=16) for(int x=177;x<1024;x+=16) {
            const auto a=m.read(x,z).value();
            error=std::max(error,std::abs(a.stage_m-.06));
            speed=std::max(speed,std::hypot(a.vx_m_s,a.vz_m_s));
        }
    }
    m.sleep();
    evolve(m,601.,{{210,20,220,30,20.}});
    const auto r=m.river_audit();
    const auto p=m.read(215,21).value(),q=m.read(921,611).value();
    check(error<=1.e-9 && speed<=1.e-9 && m.loaded().size()==4,"W2 多页静湖 600 s 十次换窗水头与速度");
    check(r.basins.size()==1 && p.stage_m>.06 && std::abs(p.stage_m-q.stage_m)<=1.e-12 &&
          r.basins[0].decoupled(1.,.02) && !r.basins[0].decoupled(1.e7,.02) && m.audit().residual_m3()<1.e-8,
          "W2 统一湖库局地注入、等势远岸、库容缓冲守卫与水账");
    std::printf("W2 lake drift=%.12g speed=%.12g basins=%zu near=%.14g far=%.14g\n",
                error,speed,r.basins.size(),p.stage_m,q.stage_m);
}

struct Sample {
    double h,discharge,speed;
};

struct Track {
    std::ofstream file,cycles;
    Probes probes;
    std::vector<WaterRegion> feed;
    double worst_volume=0,worst_energy=0,worst_momentum=0;
    explicit Track(const std::string &name):file(output/(name+".csv")),cycles(output/(name+"-cycles.csv")) {
        file.precision(17); cycles.precision(17);
        file<<"track,t,reach,station,h,Q,V,E,relative\n";
        cycles<<"trip,t,reach,station,h,Q,h_ref,Q_ref,h_error,Q_error,volume_error,guard\n";
    }
    std::vector<Sample> take(TiledMacroWater &m,const char *name) {
        std::vector<Sample> samples;
        for (auto &p:probes) {
            // 相机外的守卫区和 L0 分区均从正式物理读口取值。
            const auto a=p.read(m);
            const double e=a.potential+a.kinetic;
            const auto &b=m.audit();
            const double rel=b.residual_m3()/std::max(1.,b.initial_m3+b.hydro_supply_m3+b.artificial_in_m3);
            file<<name<<','<<b.elapsed_s<<','<<p.site.reach<<','<<p.site.index<<','<<a.h<<','
                <<a.section<<','<<a.volume<<','<<e<<','<<rel<<'\n';
            samples.push_back({a.h,a.section,a.speed});
        }
        return samples;
    }
    void move(TiledMacroWater &m,double x,double z) {
        const auto before=m.audit();
        m.activate(x,z);
        const auto &b=m.audit();
        const double dv=b.macro_current_m3+b.fine_current_m3-before.current_m3-(b.initial_m3-before.initial_m3);
        worst_volume=std::max(worst_volume,std::abs(dv)/std::max(1.,b.current_m3));
        if (b.elapsed_s!=before.elapsed_s) throw std::runtime_error("window changed clock");
    }
    void zero_time(TiledMacroWater &m) {
        const auto a=totals(*m.fine());
        const auto g=m.fine()->grid();
        const double volume=m.audit().current_m3;
        m.sleep();
        worst_volume=std::max(worst_volume,std::abs(m.audit().macro_current_m3-volume)/std::max(1.,volume));
        m.set_window_memory_slots(0);
        move(m,g.west_m,g.north_m);
        const auto b=totals(*m.fine());
        worst_volume=std::max(worst_volume,std::abs(a.volume-b.volume)/std::max(1.,a.volume));
        worst_momentum=std::max(worst_momentum,std::hypot(a.mx-b.mx,a.mz-b.mz));
        worst_energy=std::max(worst_energy,(b.energy-a.energy)/std::max(1.,std::abs(a.energy)));
    }
};

void compare(const Field &field,const MacroTerrain &terrain,const std::string &name,
             const std::vector<Station> &sites,bool synthetic,bool stress) {
    JobPool pool; pool.start(8);
    Track track(name);
    for (auto p:sites) track.probes.emplace_back(field,terrain,p);
    const bool lake=!synthetic && sites.front().reach<0;
    const double west=synthetic?0.:water_r1_checks::origin(sites[0].x);
    const double north=synthetic?0.:water_r1_checks::origin(sites[0].z);
    const double other=west+(synthetic?608.:-608.);
    if (synthetic) track.feed.push_back({0,70,2,90,6.*.32*std::pow(.32,2./3.)*.1/.035});
    TiledMacroWater fine(terrain,pool,water_r1_checks::budget,0.);
    fine.activate(west,north);
    if (synthetic) evolve(fine,180.,track.feed,.5);
    const double start=fine.audit().elapsed_s;
    const auto advance=[&](TiledMacroWater &m,int tick) {evolve(m,start+tick/10.,track.feed);};
    std::vector<std::vector<Sample>> reference;
    for (int tick=0;tick<=600;++tick) {
        advance(fine,tick);
        reference.push_back(track.take(fine,"fine"));
    }
    const auto leave=fine.snapshot();
    for (int tick=601;tick<=1000;++tick) {
        advance(fine,tick);
        reference.push_back(track.take(fine,"fine"));
    }
    TiledMacroWater trip(terrain,pool,water_r1_checks::budget,0.);
    trip.restore(leave);
    track.move(trip,other,north);
    const bool protected_area=trip.transfer().refused && trip.river_audit().guarded_zones>0;
    if (stress) check(protected_area,"W2 超出水头或通量容差时实际拒绝低精度投影");
    for (int tick=600;tick<=750;++tick) {
        advance(trip,tick);
        track.take(trip,"away");
    }
    const auto away=trip.snapshot();
    double dq=0,dh=0,dcold=0,cycle_q=0,cycle_h=0;
    int dry=0;
    double calm_error=0.;
    std::vector<std::vector<Sample>> hot;
    for (bool cold:{false,true}) {
        if (cold) {trip.restore(away);trip.set_window_memory_slots(0);}
        track.move(trip,west,north);
        check((trip.transfer().cached_zones>0)!=cold,"W2 热返命中床面索引、冷返无缓存");
        for (int tick=750;tick<=1000;++tick) {
            advance(trip,tick);
            const auto now=track.take(trip,cold?"cold":"hot");
            if (!cold) hot.push_back(now);
            for (size_t i=0;i<now.size();++i) {
                const auto &a=reference[tick][i],&b=now[i],&c=hot[tick-750][i];
                if (!std::isfinite(b.discharge+b.h)) throw std::runtime_error("nonfinite reading");
                if (!lake) {
                    if (!(a.discharge>0)) throw std::runtime_error("no reference discharge");
                    dq=std::max(dq,std::abs(b.discharge/a.discharge-1.));
                }
                dh=std::max(dh,std::abs(a.h-b.h));
                if (lake || a.speed<=std::sqrt(9.81*a.h))
                    calm_error=std::max(calm_error,std::abs(a.h-b.h));
                dcold=std::max({dcold,std::abs(b.discharge-c.discharge),std::abs(b.h-c.h)});
                dry+=a.h>.02 && b.h<=.02;
            }
        }
    }
    track.zero_time(trip);
    if (stress) {
        trip.restore(leave);
        for (int j=0;j<10;++j) {
            track.move(trip,other,north);
            const bool active=trip.transfer().refused;
            const int end=600+(j+1)*20;
            for (int i=end-19;i<=end-10;++i) advance(trip,i);
            track.move(trip,west,north);
            for (int i=end-10;i<=end;++i) {
                advance(trip,i);
                const auto now=track.take(trip,"stress");
                for (size_t k=0;k<now.size();++k) {
                    const auto &b=now[k],&a=reference[i][k];
                    const double q=std::abs(b.discharge/a.discharge-1.),h=std::abs(a.h-b.h);
                    cycle_q=std::max(cycle_q,q);
                    cycle_h=std::max(cycle_h,h);
                    dry+=a.h>.02 && b.h<=.02;
                    if (i==end) track.cycles<<j+1<<','<<trip.audit().elapsed_s<<','<<sites[k].reach<<','
                        <<sites[k].index<<','<<b.h<<','<<b.discharge<<','<<a.h<<','<<a.discharge<<','
                        <<h<<','<<q<<','<<track.worst_volume<<','<<active<<'\n';
                }
            }
        }
        check(cycle_q<=.05 && cycle_h<=.05 && !dry,"W2 十次移动逐帧流量、水位与湿干连续");
    }
    std::printf("W2 %s guard=%d dQ=%.9g dH=%.9g hot_cold=%.9g cycleQ=%.9g cycleH=%.9g dry=%d dV=%.9g dP=%.9g dE=%.9g\n",
        name.c_str(),protected_area,dq,dh,dcold,cycle_q,cycle_h,dry,track.worst_volume,track.worst_momentum,track.worst_energy);
    std::fflush(stdout);
    check(dq<=.05 && dh<=.05 && calm_error<=.02 && !dry,"W2 10 Hz 全时段回访水位和河流断面误差");
    check(dcold<=1.e-9,"W2 热返、冷返同拓扑同外力无记忆分歧");
    check(track.worst_volume<=1.e-10 && track.worst_momentum<=1.e-9 &&
          track.worst_energy<=32.*std::numeric_limits<double>::epsilon(),"W2 同刻交接水量、矢量动量与能量上界");
}

void tracks(const Field &f) {
    for (bool bend:{false,true}) compare(f,channel(bend,.32),bend?"bend":"slope",{{-1,0,255.,79.}},true,true);
    auto terrain=f.bed();
    terrain.reference_s=0.;
    compare(f,terrain,"east",{{4,224,45310,-17446},{4,227,45290,-17430},{4,250,45241,-17277}},false,true);
    for (int r:{0,10}) {
        const auto &reach=f.body->reaches.at(r);
        const int i=int(reach.stations.size())*2/3;
        const auto &s=reach.stations[i];
        compare(f,terrain,"reach"+std::to_string(r),{{r,i,s.x,s.z}},false,false);
    }
    compare(f,terrain,"lake",{{-1,0,44830,-19030}},false,false);
}

void inlet(const Field &f) {
    JobPool pool;pool.start(8);
    auto t=f.bed();
    const auto [x,z]=swe_c2_checks::station(2);
    const double west=water_r1_checks::origin(x),north=water_r1_checks::origin(z);
    TiledMacroWater m(t,pool,water_r1_checks::budget,0.);
    m.activate(west,north);
    WaterWorks w;
    w.sources.emplace(1,WaterWorkSource{x,z,0,8,8,240,5,.25});
    w.next_id=2; w.revision=1;
    m.install(w);
    evolve(m,2.08);
    TiledMacroWater control(t,pool,water_r1_checks::budget,0.);
    control.restore(m.snapshot());
    evolve(control,2.6);
    m.activate(water_r1_checks::origin(23207),water_r1_checks::origin(-34777));
    m.install(w);
    evolve(m,2.6);
    const auto r=m.river_audit();
    std::printf("guard owners=%zu lakes=%zu\n",r.guarded_zones,r.basins.size());
    const auto id=f.identity(m);
    const auto bytes=encode_water_state(m.snapshot().export_state(id,false));
    TiledMacroWater copy(t,pool,water_r1_checks::budget,0.);
    copy.import_state(decode_water_state(bytes,id),id,true);
    const auto &a=m.fine()->cells(),&b=copy.fine()->cells();
    double error=0;
    for (size_t j=0;j<a.size();++j)
        error=std::max({error,std::abs(a[j].h-b[j].h),std::abs(a[j].hu-b[j].hu),std::abs(a[j].hv-b[j].hv)});
    std::printf("W2 archive bytes=%zu state=%.12g dV=%.12g\n",bytes.size(),error,m.audit().current_m3-copy.audit().current_m3);
    check(!error && m.audit().current_m3==copy.audit().current_m3 && copy.read(x,z)->depth_m==m.read(x,z)->depth_m,
        "W2 同刻热区和保护区存读档水柱、动量与水账逐位一致");
    m.activate(west,north);
    double dh=0,dv=0;
    for (int i=-3;i<=3;++i) {
        const auto p=m.read(x+2*i,z).value(),q=control.read(x+2*i,z).value();
        dh=std::max(dh,std::abs(p.stage_m-q.stage_m));
        dv=std::max(dv,std::hypot(p.vx_m_s-q.vx_m_s,p.vz_m_s-q.vz_m_s));
    }
    std::printf("W2 pulse t=%.6f head=%.12g velocity=%.12g\n",m.audit().elapsed_s,dh,dv);
    check(dh<.001 && dv<.001,"W2 持续注水同刻精细对照");
    std::fflush(stdout);
}

void smooth() {
    JobPool pool; pool.start(6);
    const auto t=channel(false,.32);
    TiledMacroWater f(t,pool,water_r1_checks::budget,0.);
    f.activate(0.,0.);
    const auto initial=f.snapshot();
    TiledMacroWater trip(t,pool,water_r1_checks::budget,0.);
    trip.restore(initial);
    trip.sleep();
    const double flow=6.*.32*std::pow(.32,2./3.)*.1/.035;
    double dq=0,dh=0;
    std::ofstream line(output/"smooth.csv");
    line.precision(17);
    line<<"t,active,h_ref,h,Q_ref,Q\n";
    check(!trip.fine() && trip.river_audit().segments>0 && !trip.river_audit().guarded_zones,
          "W2 直槽撤窗后完全由 1D 河网接管");
    for (int i=1;i<=250;++i) {
        for (auto *m:{&f,&trip}) evolve(*m,.1*i,{{0,76,2,82,flow}});
        if (i==150) trip.activate(0.,0.);
        const auto a=f.read(257.,79.).value(),b=trip.read(257.,79.).value();
        dq=std::max(dq,std::abs(b.depth_m*b.vx_m_s/(a.depth_m*a.vx_m_s)-1.));
        dh=std::max(dh,std::abs(a.depth_m-b.depth_m));
        line<<i*.1<<','<<bool(trip.fine())<<','<<a.depth_m<<','<<b.depth_m<<','
            <<6*a.depth_m*a.vx_m_s<<','<<6*b.depth_m*b.vx_m_s<<'\n';
        if (i%50==0) std::printf("W2 smooth t=%.1f ref=%.9g h=%.9g v=%.9g q=%.9g dq=%.9g dh=%.9g\n",
            i*.1,a.vx_m_s,b.depth_m,b.vx_m_s,6*b.depth_m*b.vx_m_s,dq,dh);
    }
    check(dq<=.05 && dh<=.02,"W2 平稳斜槽真实折回河网十五秒再接管，断面流量和水位连续");
}

void grade(const Field &f) {
    const auto [x,z]=swe_c2_checks::station(1);
    const auto [lake_x,lake_z]=swe_c2_checks::station(2);
    const auto origin=water_r1_checks::origin;
    JobPool pool;pool.start(8);
    const auto t=f.bed();
    TiledMacroWater m(t,pool,water_r1_checks::budget,0.);
    m.activate(origin(x),origin(z));
    TiledMacroWater control(t,pool,water_r1_checks::budget,0.);
    control.restore(m.snapshot());
    m.activate(origin(lake_x),origin(lake_z));
    WaterWorks w;
    w.sources.emplace(1,WaterWorkSource{lake_x,lake_z,0,8,8,240,5,.25});
    w.next_id=2; w.revision=1;
    m.install(w);
    evolve(m,2.1);
    m.activate(origin(x),origin(z));
    evolve(m,2.6);
    m.activate(origin(lake_x),origin(lake_z));
    m.activate(origin(x),origin(z));
    m.activate(origin(22904),origin(-36573));
    const auto owners=m.river_audit().guarded_zones;
    w.dams.emplace(2,TemporaryDam{22907,-36559,0,32,4,1078.,0,8,{}});
    w.next_id=3; ++w.revision; ++w.bed_version;
    m.install(w);
    check(owners>0 && owners==m.river_audit().guarded_zones,"W2 异地筑坝保留未触及的高误差河段和湖区");
    const auto id=f.identity(m);
    const auto bytes=encode_water_state(m.snapshot().export_state(id,false));
    const auto saved=decode_water_state(bytes,id);
    TiledMacroWater copy(t,pool,water_r1_checks::budget,0.);
    copy.import_state(saved,id,true);
    check(saved.protected_windows.size()==2 && copy.river_audit().guarded_zones==owners &&
          m.read(x,z)->depth_m==copy.read(x,z)->depth_m && m.read(lake_x,lake_z)->depth_m==copy.read(lake_x,lake_z)->depth_m,
          "W2 两个保护区独立存读档，真实水柱一致");
    evolve(m,37.);
    evolve(control,37.);
    m.set_window_memory_slots(0);
    m.activate(origin(x),origin(z));
    double minimum=1.e30,dh=0;
    for (auto [px,pz]:std::vector<std::pair<double,double>>{
        {23231,-34751},{23231,-34749},{23231,-34747},{23231,-34745},{23233,-34743},{23233,-34741},
        {23235,-34739},{23235,-34737},{23237,-34735}}) {
        const auto a=m.read(px,pz).value(),b=control.read(px,pz).value();
        minimum=std::min(minimum,a.depth_m);
        dh=std::max(dh,std::abs(a.depth_m-b.depth_m));
    }
    std::printf("W2 grade owners=%zu min_h=%.9g head_error=%.9g\n",owners,minimum,dh);
    check(minimum>0 && dh<=.05,"W2 实岛陡坡三站移窗冷返不人为干断");
}

void scan(const Field &f) {
    JobPool pool; pool.start(8);
    auto terrain=f.bed();
    TiledMacroWater m(terrain,pool,5ull<<30,0.);
    struct Point { int reach; double x,z; };
    std::vector<Point> sites;
    std::set<swe::TileKey> keys;
    for (const auto &r:f.body->reaches) for (double s=0;s<r.length_m;s+=8.) {
        const auto a=skyisle::island::sample_river_axis(r,s);
        const auto sf=f.body->sample_surface(a.x,a.z);
        if (!sf.land || island_body_water_at(*f.opening,a.x,a.z,sf,sf.ground_y).depth<=.02) continue;
        keys.insert(swe::TileKey::at(a.x,a.z));
        if (!r.is_ephemeral) sites.push_back({r.id,a.x,a.z});
    }
    WaterfallFlow falls;
    falls.add_island(*f.opening);
    for (const auto &a:falls.falls) keys.insert(swe::TileKey::at(a.x-2.*a.nx,a.z-2.*a.nz));
    std::ofstream trace(output/"island.csv");
    trace.precision(16);
    trace<<"t,reach,flow,head,depth,total,wet,relative\n";
    int count=0;
    for (auto key:keys) {
        m.load(key);
        if (!(++count%50)) {std::printf("W2 tiles %d/%zu\n",count,keys.size());std::fflush(stdout);}
    }
    const auto supply=opening_discharges(*f.body,*f.input);
    double error=0,tail=0;
    for (int t=0;t<=180;t+=10) {
        if (t) water_r1_checks::advance(m,10.,error,.5);
        std::map<int,std::pair<int,int>> stats;
        if (!t || t==180) for (const auto &p:sites) {
            auto &s=stats[p.reach];
            ++s.first;
            const auto a=m.read(p.x,p.z);
            if (a && a->depth_m>.02) ++s.second;
        }
        std::map<int,double> q;
        for (const auto &a:falls.falls) {
            for (const auto &o:m.outlets()) if (std::hypot(o.x-a.x,o.z-a.z)<std::max(8.,a.width))
                q[a.reach]+=o.flow_m3s;
        }
        std::printf("W2 t=%d steps=%llu tiles=%zu r35=%.9g residual=%.4g\n",t,m.audit().steps,m.loaded().size(),q[35],error);
        std::fflush(stdout);
        int wet=0;
        for (const auto &r:f.body->reaches) if (!r.is_ephemeral && (stats.count(r.id) || q.count(r.id))) {
            const auto &s=stats[r.id];
            wet+=s.second;
            const auto last=std::find_if(r.stations.rbegin(),r.stations.rend(),[&](const auto &p){
                return f.body->sample_surface(p.x,p.z).land;
            });
            if (last==r.stations.rend()) throw std::runtime_error("no land station");
            const auto p=m.read(last->x,last->z);
            trace<<t<<','<<r.id<<','<<(q.count(r.id)?q[r.id]:0.)<<','<<(p?p->stage_m:0.)<<','
                 <<(p?p->depth_m:0.)<<','<<s.first<<','<<s.second<<','<<error<<'\n';
        }
        trace.flush();
        if (!t || t==180) {
            std::printf("W2 continuity %d/%zu reaches=%zu\n",wet,sites.size(),stats.size());
            check(stats.size()==57 && sites.size()==24257 && wet>.9*sites.size(),"W2 全岛原常流测点、连续率超过九成");
        }
        if (t>=150) tail+=q[35]/4;
        if (t==180) {
            const double ref=supply.at(35).at(155);
            check(q[35]>.25*ref && q[35]<3.*ref && tail>.25*ref && tail<3.*ref,
                  "W2 小河口末值和末四次采样均值维持实际供水量级");
            check(error<=1.e-8 && m.river_audit().segments>0,"W2 全岛宏观推进真实河网守恒");
        }
    }
}
}
void test_water_v2_2_folding() {
    try {
        std::filesystem::create_directories(water_v2_2::output);
        using namespace water_v2_2;
        energy();
        hydraulics();
        smooth();
        lake();
        const Field f;
        inlet(f);
        grade(f);
        scan(f);
        tracks(f);
    } catch(const std::exception &e) {check(false,std::string("W2: ")+e.what());}
}
