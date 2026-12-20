namespace water_v2_3 {
using namespace swe;
using water_r1_checks::budget;
constexpr double pi=3.141592653589793;

double front(const FlightWater &field) {
    double y=0.;
    for (auto &p:field.packets) for (auto &g:p.groups) if (g.volume>0)
        y=std::max(y,p.source.point.y-g.point.y);
    return y;
}

void fall() {
    FlightWater f;
    FlightScene scene;
    scene.cloud_y=-503.;
    scene.wind=[](FlightVector,double){return FlightVector{4.,0.,-3.};};
    FlightSource lip{7,{0,0,0},{4,0,1},20};
    WaterfallFlow flow;
    flow.falls.push_back({1,7,0.,0.,0.,1.,0.,20.,80.,80.,1.});
    const double start=1200.,gate=10.;
    // 让独立的 100 m 工况在步内命中接收平面，记录解析交点的时刻，不用帧末代替。
    FlightWater hundred;
    hundred.emit(lip,0.,.2,sim::WaterParcel::from_volume(16.));
    FlightScene stop_at_100;
    stop_at_100.cloud_y=-100.;
    double first=0.,now=0.,out=0.,worst=0.,peak=0.;
    for (int i=0;i<100 && !first;++i) {
        hundred.advance(.05*i,.05,stop_at_100);
        const auto &q=hundred.packets.front().groups[0];
        if (q.contact==ImpactKind::Cloud) first=q.arrival;
    }
    bool groups=true,wind=false;
    for (double t:{.05,.5,1.,2.,4.515,10.,10.5,11.,12.,14.,20.,40.,80.,160.,300.}) {
        while (now<t) {
            const double stop=std::min(t,now+.05);
            if (now<gate) f.emit(lip,now,stop,sim::WaterParcel::from_volume(80.*(stop-now)));
            f.advance(now,stop-now,scene);
            now=stop;
            for (auto &hit:f.impacts) if (hit.kind==ImpactKind::Cloud) out+=hit.water.volume_m3;
            for (auto &p:f.packets) {
                double sum=0.;
                for (const auto &g:p.groups) {sum+=g.volume;groups&=g.volume>=0;}
                groups&=std::abs(sum-p.water.volume_m3)<1.e-12;
                if (p.groups[2].volume>0 && p.groups[2].velocity.z<0.) wind=true;
            }
            worst=std::max(worst,std::abs(start-80.*std::min(now,gate)+f.volume()+out-start)/start);
        }
        flow.track_flight(1,f,now);
        WaterfallMesh mesh;
        mesh.build(flow.falls);
        const auto &r=flow.falls.front().flight;
        const double y=front(f);
        std::printf("W3 fall t=%.9g front=%.12g top=%.12g volume=%.17g out=%.17g core=%.12g drops=%.12g mist=%.12g rel=%.12g\n",
            t,y,r.top,f.volume(),out,r.core,r.drops,r.mist,worst);
        if (t<=10.) {
            check(std::abs(y-4.905*t*t)<1.e-8 && !mesh.positions.empty() &&
                std::abs(mesh.positions.back()[1]+y)<1.e-4,"W3 水段和液柱前锋服从同一重力时钟");
        }
        if (t==10.) {
            peak=f.volume();
            check(y>148.5 && r.core>0 && r.drops>0 && r.mist>0 && wind &&
                std::abs(r.core+r.drops+r.mist-1.)<1.e-12,"W3 高崖液核连续破碎，粒径分量守恒并响应横风");
        }
        if (t==10.5) check(r.top>1. && std::abs(peak-f.volume()-out)<1.e-8 &&
            !mesh.positions.empty() && mesh.positions.front()[1]<-1.,"W3 停发后尾水脱唇，全部原水继续飞行");
    }
    check(std::abs(first/4.515-1.)<=.01 && groups && worst<=1.e-10 && f.packets.empty() &&
            std::abs(out-800.)<1.e-8,"W3 百米到达时间、关闸后完整离岛和全程库存闭合");
    std::printf("W3 gravity t100=%.12g rel=%.12g\n",first,worst);
}

struct Lake : DynamicBedSampler {
    int side=0;
    uint64_t terrain_version() const override {return 543;}
    DynamicBedSample sample(double x,double z) const override {
        auto b=swe_a3_checks::Terrain::land(100.);
        b.valid_land=x>=0 && z>=0 && x<1024 && z<1024;
        b.blocked={x<2,x>1022,z<2,z>1022};
        b.through_void=std::max(std::abs(x-512.),std::abs(z-512.))<side*.5;
        return b;
    }
};

void drains(JobPool &pool) {
    for (int side:{4,12,16}) {
        auto bed=std::make_shared<Lake>();bed->side=side;
        const double h=side==16?1.:14.;
        MacroTerrain t{bed,{},[=](double,double,const auto &){return h;}};
        const double cap=.62*side*side*std::sqrt(2.*9.81*h);
        const double reference=side==16?(2./3.)*4.*side*h*std::sqrt(9.81*h):cap;
        double lo=1.e30,hi=0.;
        for (int owner:{0,1,2}) {
            TiledMacroWater m(t,pool,budget,0.);
            m.activate(owner==2?512.:256.,256.);
            if (owner==0) m.sleep();
            double err=0.;
            water_r1_checks::advance(m,.001,err,.001);
            auto frame=m.snapshot();
            const auto &s=frame.drain_shafts().at(0);
            const double q=m.flight().volume()/.001;
            const double area=pi*s.jet_radius_m*s.jet_radius_m;
            std::printf("W3 drain side=%d owner=%d Q=%.15g ref=%.15g head=%.15g area=%.15g gamma=%.15g air=%.10g rel=%.12g\n",
                side,owner,q,reference,s.head_m,area,s.circulation,s.air_core,err);
            check(s.area_m2==side*side && s.polygon.size()==size_t(2*side) &&
                  std::abs(q/reference-1.)<.03 && std::abs(q-s.flow_m3s)<1.e-8 &&
                  area<=side*side && std::abs(q-area*s.jet_speed_m_s)<1.e-8 && err<=1.e-10 &&
                  !s.air_core && std::abs(s.circulation)<1.e-6,"W3 孔径、实测离床量、独立理论值、截面与静水环量");
            lo=std::min(lo,q);hi=std::max(hi,q);
        }
        check(hi/lo-1.<=.03,"W3 同孔同头三种所有者流量一致");
    }
}

void spin_archive(JobPool &pool) {
    auto bed=std::make_shared<Lake>();bed->side=12;
    MacroTerrain t{bed,{},[](double,double,const auto &){return 14.;}};
    t.initial_column=[](double x,double z,const auto &,double *original) {
        if (original) *original=14.;
        const double scale=14./std::max(6.,std::hypot(x-512.,z-512.));
        return State{14.,(512.-z)*scale,(x-512.)*scale};
    };
    TiledMacroWater m(t,pool,budget,0.);
    m.activate(256.,256.);
    double error=0.;
    water_r1_checks::advance(m,.1,error,.025);
    const WaterIdentity id{42,6068,1,bed->terrain_version(),1,85.3125};
    const auto state=m.snapshot();
    const auto gamma=state.drain_shafts().at(0).circulation;
    const auto bytes=encode_water_state(state.export_state(id,true));
    TiledMacroWater copy(t,pool,budget,0.);
    copy.import_state(decode_water_state(bytes,id),id,true);
    const double delta=copy.snapshot().drain_shafts().at(0).circulation-gamma;
    m.activate(512.,256.);
    check(gamma>0 && !delta && gamma==m.snapshot().drain_shafts().at(0).circulation &&
        front(m.flight())==front(copy.flight()) && m.flight().volume()==copy.flight().volume(),
        "W3 有切向来流的非零环量在存档和跨窗时精确保留");
    std::printf("W3 spin_archive gamma=%.15g diff=%.15g volume=%.15g front=%.15g rel=%.12g\n",
        gamma,delta,m.flight().volume(),front(m.flight()),error);
}

void vortex() {
    for (double sign:{0.,1.,-1.}) {
        DrainShaftState d;
        d.area_m2=16.;d.equiv_diameter_m=std::sqrt(64./pi);
        for (int i:{-1,1}) {
            d.wet_rim.push_back({i*3.,0.,0.,4.,-i,0,25.,-i*1.,sign*i*.8});
            d.wet_rim.push_back({0.,i*3.,0.,4.,0,-i,25.,-sign*i*.8,-i*1.});
        }
        for (int i=0;i<100;++i) {d.limit(100.,9.81);d.integrate(.05,9.81);}
        const double u=d.swirl(1.);
        const double slope=(d.drawdown(.99999,9.81)-d.drawdown(1.00001,9.81))/.00002;
        std::printf("W3 vortex spin=%g gamma=%.14g depression=%.14g air=%.14g speed=%.14g\n",
                sign,d.circulation,d.depression,d.air_core,u);
        check(!d.air_core && std::abs(slope-u*u/9.81)<1.e-7 &&
            (sign==0 ? d.circulation==0. && d.depression>0. && d.depression<.3 :
             sign*d.circulation>1 && sign*u>0 && d.depression>.5),"W3 孔周力矩定旋向，有限核径向平衡无假气眼");
        for (auto &p:d.wet_rim) {p.vx*=5.;p.vz*=5.;}
        for (int i=0;i<100;++i) d.integrate(.05,9.81);
        check((sign==0)==(d.air_core==0.) && std::isfinite(d.swirl(0.)),"W3 达到通气条件才产生气眼");
    }
}

void punch(JobPool &pool) {
    const hydro_recalc_checks::Field f;
    constexpr double x=44720.,z=-19390.;
    TiledMacroWater initial(f.bed(),pool,budget,0.);
    initial.activate(water_r1_checks::origin(x),water_r1_checks::origin(z));
    for (int side:{4,12}) {
        double expected=0.;
        for (int i=1;i<side;i+=2) for (int j=1;j<side;j+=2)
            expected+=4.*initial.read(x-side/2+i,z-side/2+j)->depth_m;
        const auto edits=std::make_shared<const MacroTerrainEdits>(MacroTerrainEdits{}.punch(*f.body,
            {x-side*.5,z-side*.5,x+side*.5,z+side*.5}));
        std::set<swe::TileKey> keys;
        for (int i:{-1,1}) for (int j:{-1,1}) keys.insert(swe::TileKey::at(x+i*side*.5,z+j*side*.5));
        auto m=initial.with_bed(f.bed(edits),keys);
        const auto &a=m->audit();
        const auto v=m->flight().vertical_volume();
        check(expected>0 && std::abs(v-expected)<1.e-8 && a.terrain_removed_m3==0 &&
            std::abs(a.current_m3+v-initial.audit().current_m3)<=1.e-10*a.initial_m3 &&
            a.residual_m3()<=1.e-10*a.initial_m3 && m->flight().packets.empty(),"W3 穿孔瞬间整柱转给竖向库存");
        double worst=0.;
        water_r1_checks::advance(*m,.2,worst,.05);
        const auto id=f.identity(*m);
        const auto bytes=encode_water_state(m->snapshot().export_state(id,false));
        TiledMacroWater restored(m->cache().terrain(),pool,budget,0.);
        restored.import_state(decode_water_state(bytes,id),id,true);
        const double dv=restored.flight().volume()-m->flight().volume();
        const double df=front(restored.flight())-front(m->flight());
        const double dg=restored.snapshot().drain_shafts().at(0).circulation-m->snapshot().drain_shafts().at(0).circulation;
        check(front(m->flight())>0 && !dv && !df && !dg && m->flight().vertical_volume()>0 &&
            restored.flight().vertical_volume()==m->flight().vertical_volume(),"W3 存档整柱、在途量、前锋和环量无损恢复");
        m->sleep();
        water_r1_checks::advance(*m,3.,worst,.1);
        double original=0.;
        for (const auto &c:m->flight().columns) original+=c.original;
        std::printf("W3 punch side=%d expected=%.15g transferred=%.15g removed=%.15g original=%.15g front=%.15g dv=%.15g df=%.15g dg=%.15g bytes=%zu rel=%.15g\n",
            side,expected,v,a.terrain_removed_m3,original,front(m->flight()),dv,df,dg,bytes.size(),worst);
        check(!original && front(m->flight())>35. && worst<=1.e-10 && !a.terrain_removed_m3,"W3 退窗后原柱全部离床，前锋继续加速");
    }
}

void impacts() {
    for (auto kind:{ImpactKind::Water,ImpactKind::Ground,ImpactKind::Wall,ImpactKind::Cloud}) {
        FlightScene scene;
        scene.cloud_y=0.;
        scene.site=[=](int i,int) {
            if (kind==ImpactKind::Cloud || (kind==ImpactKind::Wall && i!=1)) return FlightSite{};
            return FlightSite{true,kind==ImpactKind::Wall?15.:4.,kind==ImpactKind::Water?1.:0.,-10.,{1.,0,0},{0,1,0},12};
        };
        FlightWater f;
        f.emit({1,{0.,10.,1.},{4.,-3.,1.},3.},0.,.1,sim::WaterParcel::from_volume(2.));
        double volume=0.,load=0.,power=0.,shear=0.,rel=0.,turn=0.,tangent=0.,impulse=0.,work=0.;
        bool momentum=true;
        for (int j=0;j<500;++j) {
            f.advance(.02*j,.02,scene);
            for (const auto &hit:f.impacts) {
                if (hit.kind!=ImpactKind::Wall) volume+=hit.water.volume_m3;
                if (hit.kind!=kind) continue;
                power=std::max(power,hit.power_w);
                load=std::max(load,hit.load.dynamic_pressure_pa);
                shear=std::max(shear,hit.load.bed_shear_pa);
                const FlightVector reaction{hit.load.impulse_x_ns,hit.load.impulse_y_ns,hit.load.impulse_z_ns};
                impulse+=reaction.norm();work+=hit.work_j;
                if (kind!=ImpactKind::Cloud) {
                    const auto u=hit.velocity-FlightVector{1.,0.,0.};
                    momentum&=(reaction-(hit.velocity-hit.outgoing)*(1000.*hit.water.volume_m3)).norm()<1.e-8 &&
                        std::abs(hit.power_w*hit.load.contact_s-500.*hit.water.volume_m3*u.dot(u))<1.e-8;
                }
                if (kind==ImpactKind::Wall) turn=std::max(turn,-hit.outgoing.x);
                tangent=std::max(tangent,std::abs(hit.outgoing.z));
            }
            rel=std::max(rel,std::abs(f.volume()+volume-2.)/2.);
        }
        std::printf("W3 impact kind=%d volume=%.14g peak_pa=%.12g peak_shear_pa=%.12g peak_w=%.12g turn=%.12g rel=%.12g impulse_ns=%.12g work_j=%.12g\n",
            int(kind),volume,load,shear,power,turn,rel,impulse,work);
        check(rel<=1.e-10 && std::abs(volume-2.)<1.e-9 && f.packets.empty() &&
            (kind==ImpactKind::Cloud ? !load && !power && !impulse : momentum && impulse>0 && load>0 && shear>0 && power>0) &&
            (kind!=ImpactKind::Wall || (turn>0 && !f.wet_wall.empty())) &&
            (kind!=ImpactKind::Ground || tangent>0),"W3 轨迹求交、法切分解、冲击载荷和最终唯一归属");
    }
}

struct Ledge : DynamicBedSampler {
    uint64_t terrain_version() const override {return 744;}
    DynamicBedSample sample(double x,double z) const override {
        const bool source=x>=200 && x<256;
        auto b=swe_a3_checks::Terrain::land(source?10.:0.);
        b.valid_land=(source || (x>=258 && x<384)) && z>=240 && z<272;
        b.blocked={x<202 || (x>=258 && x<260),x>382,z<242,z>270};
        return b;
    }
};

void landings(JobPool &pool) {
    for (int fine:{0,1}) for (int wet:{0,1}) {
        MacroTerrain terrain{std::make_shared<Ledge>(),{},[=](double x,double,const auto &){return x<256?1.:double(wet);}};
        TiledMacroWater m(terrain,pool,budget,0.);
        m.activate(0,0);
        if (!fine) m.sleep();
        double worst=0.;
        water_r1_checks::advance(m,1.7,worst,.05);
        const auto &f=m.flight();
        double mx=0.,k=0.,air=0.;
        for (auto &[cell,q]:f.foam) {
            k+=q.energy;air+=q.air;
            const auto s=m.read(2.*cell.first+1,2.*cell.second+1);
            if (s) mx=std::max(mx,s->vx_m_s);
        }
        std::printf("W3 landing fine=%d wet=%d landed=%.14g momentum_speed=%.12g energy=%.12g air=%.12g rel=%.12g\n",
            fine,wet,m.audit().landed_m3,mx,k,air,worst);
        check(m.audit().landed_m3>0 && mx>0 && k>0 && air>0 && worst<=1.e-10,
            "W3 实际跌坎撞击回到唯一贴床所有者并带入动量、湍能、卷气");
        if (f.foam.empty()) continue;
        FlightWater tracer;
        tracer.foam=f.foam;
        FlightScene scene;
        scene.site=[](int,int){return FlightSite{true,0,1,-10,{2,0,0}};};
        double center=0.;
        for (auto &[cell,q]:tracer.foam) center+=q.air*cell.first/air;
        tracer.transport(1.,scene);
        double total=0.,moment=0.;
        for (auto &[cell,q]:tracer.foam) {total+=q.air;moment+=cell.first*q.air;}
        std::printf("W3 tracer fine=%d wet=%d shift=%.12g decay=%.12g\n",fine,wet,2.*(moment/total-center),total/air);
        check(std::abs(moment/total-center-1.)<1.e-8 && std::abs(total/air-std::exp(-.2))<1.e-10,
            "W3 撞击卷气沿真实速度场平流并按逸气时间衰减");
    }
}
} // namespace water_v2_3

void test_water_v2_3_flight_drains() {
    using namespace water_v2_3;
    JobPool pool;pool.start(8);
    try {
        fall();impacts();vortex();drains(pool);landings(pool);spin_archive(pool);punch(pool);
    } catch (const std::exception &e) {check(false,std::string("W3: ")+e.what());}
}
