namespace water_v2_6a {
using namespace swe;
using hydro_recalc_checks::Field;
using water_r1_checks::origin;
using water_r1_checks::budget;
const std::string dir=std::string(ZHOUZHU_SOURCE_DIR)+"/build/water-v2-6a-verification/";


using Rates=std::array<double,4>;

double advance(TiledMacroWater &m,double span) {
    for (int i=0;i<30000;++i) {
        const auto r=m.advance_time(span);
        if (r.waiting_for_tiles) {std::this_thread::sleep_for(std::chrono::milliseconds(2));continue;}
        const auto &a=m.audit();
        if (!(r.dt>0. && a.relative_mass(m.hydro_columns().audit)<mass_tolerance))
            throw std::domain_error("6A 接受区间守恒失败"+a.inventory(m.hydro_columns().audit));
        return r.dt;
    }
    throw std::runtime_error("6A 等待地形超时");
}


struct Spillway final:DynamicBedSampler {
    uint64_t terrain_version() const override {return 605;}
    DynamicBedSample sample(double x,double z) const override {
        DynamicBedSample s;
        s.valid_land=x>=512. && x<576. && z>=512. && z<544.;
        s.blocked={x<514.,x>=574.,z<514.,z>=542.};
        s.bed_y=x>=544.?100.:0.;
        return s;
    }
};

void awaken(JobPool &pool) {
    MacroTerrain t{std::make_shared<Spillway>()};
    t.initial_depth=[](double x,double,const DynamicBedSample &s){return s.holds_water() && x<544.?99.:0.;};
    TiledMacroWater w(t,pool,budget,0.);
    w.activate(256.,256.);
    w.set_periodic_port(528.,528.,{{3.,1024.,0.,0.}});
    const auto left=advance(w,1.);
    const auto before=w.read(559.,529.).value().depth_m;
    const auto right=advance(w,1.);
    const auto after=w.read(559.,529.).value().depth_m;
    std::printf("6A sentry t=%.8g dt=%.8g/%.8g crest=100 before=%.12g after=%.12g rel=%.12g\n",
        w.audit().elapsed_s,left,right,before,after,w.audit().relative_mass(w.hydro_columns().audit));
    check(left==1. && right==1. && before==0. && after>0. &&
        w.audit().relative_mass(w.hydro_columns().audit)<mass_tolerance,
        "6A 生产编译图先守干面，到达 100 m 后下一接受步越槛通水");
}

struct Flume final:DynamicBedSampler {
    int hole;
    explicit Flume(int x):hole(x) {}
    uint64_t terrain_version() const override {return 603+hole;}
    DynamicBedSample sample(double x,double z) const override {
        DynamicBedSample s;
        s.valid_land=x>=0 && x<1024 && z>=496 && z<528;
        s.blocked={x<2.,false,z<498,z>526};
        s.through_void=s.valid_land && hole && std::abs(x-hole)<8. && std::abs(z-512.)<8.;
        return s;
    }
};

MacroTerrain flume(int x) {
    MacroTerrain t{std::make_shared<Flume>(x)};
    t.initial_depth=[](double,double,const auto &b){return b.holds_water()?1.:0.;};
    t.initial_column=[](double,double,const auto &b,double *){return b.holds_water()?State{1.,1.,0.}:State{};};
    t.river_site=[](double x,double){return RiverSite{0,x,1.,0.};};
    return t;
}

double section(const Solver &s,bool along_x,double at,double first,double end) {
    const auto &g=s.grid();
    const int k=int((at-(along_x?g.west_m:g.north_m))/2.)-1;
    if (k<0 || k>=255) throw std::runtime_error("6A 断面出窗");
    double q=0.;
    for (int i=0;i<256;++i) {
        const double p=(along_x?g.north_m:g.west_m)+2*i+1;
        if (p>=first && p<end) q+=along_x?s.discharges()[i*256+k].east:s.discharges()[k*256+i].south;
    }
    return q;
}

void record(std::ostream &out,const char *site,int phase,const TiledMacroWater &m,double dt,const Rates &q) {
    const auto &a=m.audit();
    out<<site<<','<<phase<<','<<a.elapsed_s<<','<<dt;
    for (auto x:q) out<<','<<x;
    out<<','<<a.relative_mass(m.hydro_columns().audit)<<','<<m.fine()->audit().steps<<'\n';
}

void straight(JobPool &pool,std::ostream &out) {
    TiledMacroWater flow(flume(0),pool,budget,0.);
    flow.activate(256.,256.);
    double head=0.,first=0.,motion=0.;
    for (int i=0;i<12;++i) {
        advance(flow,.02);
        const auto &s=*flow.fine();
        for (size_t k=0;k<s.cells().size();++k) if (s.bed()[k].holds_water()) {
            head=std::max(head,std::abs(s.cells()[k].h-1.));
            motion=std::max(motion,std::abs(s.cells()[k].hu-1.)+std::abs(s.cells()[k].hv));
        }
        if (!i) first=head;
    }
    std::printf("6A uniform first=%.12g dh=%.12g dmomentum=%.12g\n",first,head,motion);
    check(first<1.e-12 && head<1.e-12 && motion<1.e-12 && flow.fine()->audit().steps,
        "6A 生产整窗 h=u=1 非零均匀流");
    std::vector<Rates> reference;
    double deviation=0.;
    for (int phase:{0,2,6,14,30}) {
        const int x=512+phase;
        TiledMacroWater m(flume(x),pool,budget,0.);
        m.activate(256.,256.);
        std::vector<Rates> trace;
        for (int j=0;j<120;++j) {
            const auto dt=advance(m,.1);
            const auto face=[&](int d){return section(*m.fine(),true,x+d,496.,528.);};
            const auto &drain=m.fine()->drain_shafts().at(0).state;
            Rates q{face(-64),face(-16),drain.flow_m3s,face(16)};
            trace.push_back(q);
            record(out,"flume",phase,m,dt,q);
            if (phase) for (size_t i=0;i<q.size();++i)
                deviation=std::max(deviation,std::abs(q[i]-reference[j][i]));
        }
        if (!phase) reference=trace;
        const auto &q=trace.back();
        std::printf("6A flume phase=%d A=%.10g B=%.10g hole=%.10g C=%.10g diff=%.10g\n",
            phase,q[0],q[1],q[2],q[3],deviation);
        check(q[0]>0. && q[1]>0. && q[2]>0. && q[3]<q[0] && deviation<1.e-9,
            "6A 逐接受步平移不改变上下游与孔口通量");
        std::fflush(stdout);
    }
}

void ports(JobPool &pool) {
    HydraulicGraph g;
    g.nodes.resize(3);
    for (auto &n:g.nodes) {n.storage.add(0.,{},100.);n.storage.finish();n.volume=100.;}
    HydraulicPort ab,bc,out,pump;
    ab.to=1;ab.flow=1.;ab.gain=1.;ab.reference=ab.tail=1.;ab.characteristic=true;
    bc=ab;bc.from=1;bc.to=2;
    out=ab;out.from=2;out.to=HydraulicPort::outside;
    pump.from=1;pump.flow=.3;pump.kind=HydraulicPort::Pump;
    g.ports={ab,bc,out,pump};
    g.compile();
    HydraulicGraph::Result r;
    g.nodes[0].input=3000.;
    if (!g.solve(3000.,r)) throw std::runtime_error("6A 截流对拍失败");
    const auto &a=r.transfers;
    std::printf("6A graph in=%.9g through=%.9g out=%.9g pump=%.9g eh=%.8g eq=%.8g\n",
        a[0].volume/3000.,a[1].volume/3000.,a[2].volume/3000.,a[3].volume/3000.,r.head_error,r.flow_error);
    check(a[0].volume>=3000. && a[2].volume<.8*3000. && std::abs(a[3].volume-900.)<1.e-9 &&
        std::abs(r.volume[0]+r.volume[1]+r.volume[2]+a[2].volume+a[3].volume-3300.)<3.e-9,
        "6A 1 m³/s 活河截流三成");
    HydraulicPort dry;
    dry.kind=HydraulicPort::Bank;dry.to=1;dry.width=2.;dry.sill=100.;dry.characteristic=true;
    g.ports={dry};
    g.nodes[0].volume=9900.;g.nodes[0].input=200.;
    g.compile();
    if (!g.solve(1.,r)) throw std::runtime_error("6A 干支路越槛失败");
    check(!dry.evaluate(99.,0.,1.).q && r.volume[1]>100. && r.transfers[0].volume>0. &&
        r.retries && r.head_error<=.002 && r.flow_error<=.003,"6A 干支路越过 100 m 自动通水且有半步误差控制");
    std::printf("6A dry overflow=%.12g steps_rejected=%u\n",r.transfers[0].volume,r.retries);
    // 原本独立的多段水道，接通两条支路再接到第三条。对拍重新编排的
    // 串行整图与保留未变分量的并行求解，核对每笔交割及节点动量。
    HydraulicGraph network;
    network.nodes.resize(8192);
    for (auto &node:network.nodes) {
        node.storage.add(0.,{},100.);node.storage.finish();node.volume=100.;
    }
    for (size_t i=0;i<network.nodes.size();i+=2) {
        auto p=ab;p.from=i;p.to=i+1;
        network.ports.push_back(p);
    }
    network.compile();
    for (size_t j:{1,3}) {
        auto p=ab;p.from=j;p.to=j+1;
        network.ports.push_back(p);
        network.compile_appended();
    }
    const auto transport=[&](HydraulicGraph::Result &result,JobPool *jobs) {
        if (!network.solve(.25,result,jobs)) throw std::runtime_error("6A 支路水量对拍失败");
        std::vector<HydraulicGraph::Motion> v(network.nodes.size());
        for (size_t i=0;i<v.size();++i) {v[i].weight=100.;v[i].x=double(i%3)*100.;}
        if (!network.mix(result,v,jobs)) throw std::runtime_error("6A 支路动量对拍失败");
        return v;
    };
    HydraulicGraph::Result joined,rebuilt;
    const auto parallel=transport(joined,&pool);
    network.compile();
    const auto serial=transport(rebuilt,nullptr);
    bool same=joined.volume==rebuilt.volume && joined.transfers.size()==rebuilt.transfers.size();
    for (size_t i=0;same && i<joined.transfers.size();++i)
        same=joined.transfers[i].volume==rebuilt.transfers[i].volume;
    for (size_t i=0;same && i<serial.size();++i)
        same=serial[i].u==parallel[i].u && serial[i].w==parallel[i].w;
    check(same,"6A 两次支路唤醒后并行与串行整图水量、交割和动量逐位一致");
    const auto bed=std::make_shared<water_v2_5::Basin>();bed->cells=true;
    MacroTerrain t{bed,{},[](double,double,const auto &){return 1.;}};
    t.initial_column=[](double,double,const auto &,double*){return State{1.,2.,0.};};
    TiledMacroWater m(t,pool,budget,0.);
    m.activate(256.,256.);
    m.set_periodic_port(528.,528.,{{2.,1024.,0.,0.}});
    const double dt=advance(m,1.);
    const auto q=m.read(528.,528.).value();
    const double energy=.5*q.depth_m*q.vx_m_s*q.vx_m_s-2.;
    std::printf("6A mix dt=%.9g h=%.12g u=%.12g kinetic_delta=%.12g\n",dt,q.depth_m,q.vx_m_s,energy);
    check(dt==1. && q.depth_m==2. && std::abs(q.vx_m_s-1.)<1.e-12 && energy<=0.,"6A 等量静水混入守动量不增能");
}

std::unique_ptr<TiledMacroWater> punch(TiledMacroWater &w,const Field &field,double x,double z) {
    const auto edits=std::make_shared<const MacroTerrainEdits>(MacroTerrainEdits{}.punch(*field.body,{x-8,z-8,x+8,z+8}));
    std::set<swe::TileKey> keys;
    for (double px:{x-8,x+8}) for (double pz:{z-8,z+8}) keys.insert(swe::TileKey::at(px,pz));
    return w.with_bed(field.bed(edits),keys);
}

void river(const Field &field,JobPool &pool,std::ostream &out,double x,double z,const char *label) {
    TiledMacroWater base(field.bed(),pool,budget,0.);
    base.activate(origin(x),origin(z));
    const auto opening=base.read(x,z).value();
    auto m=punch(base,field,x,z);
    std::printf("6A %s wet=%.7g vx=%.7g vz=%.7g plug=%.8g\n",label,opening.depth_m,opening.vx_m_s,opening.vz_m_s,m->flight().vertical_volume());
    const auto start=std::chrono::steady_clock::now();
    double peak=0.,min_in=1.e10,worst=0.,mean_in=0.,mean_out=0.,discharged=0.;
    int samples=0;
    double next=0.;
    while (m->audit().elapsed_s<40.) {
        const double dt=advance(*m,std::min(.1,40.-m->audit().elapsed_s));
        const double t=m->audit().elapsed_s;
        const auto &s=*m->fine();
        const auto &d=s.drain_shafts().at(0).state;
        const auto q=[&](double offset) {
            return std::abs(opening.vx_m_s)>std::abs(opening.vz_m_s)?
                -section(s,true,x+offset,z-72.,z+72.):-section(s,false,z+offset,x-64.,x+96.);
        };
        const Rates rates{q(48),q(16),d.flow_m3s,q(-32)};
        record(out,label,0,*m,dt,rates);
        worst=std::max(worst,m->audit().relative_mass(m->hydro_columns().audit));
        peak=std::max(peak,d.flow_m3s);
        discharged+=dt*d.flow_m3s;
        ++samples;
        if (t>=20.) {
            mean_in+=dt*rates[0];mean_out+=dt*rates[3];
            min_in=std::min(min_in,rates[0]);
        }
        if (t>=next) {
            std::printf("6A %s t=%.7g A=%.7g B=%.7g hole=%.7g C=%.7g mass=%.8g steps=%llu\n",label,t,
                rates[0],rates[1],rates[2],rates[3],worst,s.audit().steps);
            out.flush();std::fflush(stdout);next+=5.;
        }
    }
    std::printf("6A %s n=%d ms_per_interval=%.9g hole_peak=%.8g volume=%.8g low_in=%.8g mean_in=%.8g mean_out=%.8g r=%.9g\n",
        label,samples,1000.*water_v2_5::seconds(start)/samples,peak,discharged,min_in,mean_in/20.,mean_out/20.,worst);
    check(peak>0. && discharged>0. && mean_in>0. && mean_out<mean_in && worst<mass_tolerance,"6A 实岛供水及下泄");
}

void mouths(const Field &field,JobPool &pool) {
    WaterfallFlow falls;
    falls.add_island(*field.opening);
    double diff=0.;
    std::ofstream csv(dir+"mouths.csv");
    csv.precision(17);csv<<"reach,q_expected,q_actual,relative\n";
    for (const auto &f:falls.falls) {
        const auto &stations=field.body->reaches.at(f.reach).stations;
        const auto &flow=field.opening->water.reach_flow_m3s.at(f.reach);
        auto i=stations.size()-1;
        const auto distance=[&](double x,double z){return field.body->sample_hydraulic_surface(x,z).coast_dist_m;};
        while (i && distance(stations[i].x,stations[i].z)<=0.) --i;
        double q=flow[i];
        if (i+1<stations.size()) {
            const auto &a=stations[i],&b=stations[i+1];
            double l=0.,h=1.;
            for (int k=0;k<18;++k) {
                const double t=(l+h)*.5;
                if (distance(a.x+t*(b.x-a.x),a.z+t*(b.z-a.z))>0.) l=t; else h=t;
            }
            q+=l*(flow[i+1]-flow[i]);
        }
        diff=std::max(diff,std::abs(f.flow/q-1.));
        csv<<f.reach<<','<<q<<','<<f.flow<<','<<std::abs(f.flow/q-1.)<<'\n';
    }
    check(falls.falls.size()==14 && !diff,"6A 全部天然口与标定口径一致");
    constexpr double x=45241.8,z=-17285.8;
    TiledMacroWater base(field.bed(),pool,budget,0.);
    base.activate(origin(x),origin(z));
    base.prime_falls(falls);
    auto m=punch(base,field,x,z);
    const auto frame=m->snapshot();
    const auto &d=frame.drain_shafts().at(0);
    bool coast=false;
    for (const auto &p:m->fine()->drain_shafts()[0].holes) for (auto [di,dj]:{std::pair{0,1},{0,-1},{1,0},{-1,0}})
        coast|=!field.body->sample_hydraulic_surface(2.*(p.first+di)+1.,2.*(p.second+dj)+1.).land;
    int orphans=0;
    double worst=m->audit().relative_mass(m->hydro_columns().audit);
    size_t count=0;
    for (int i=0;i<=20;++i) {
        if (i) advance(*m,.05);
        for (auto &stock:m->flight().columns) orphans+=stock.source.id!=d.id;
        for (auto &p:m->flight().packets) if (p.source.shaft) orphans+=p.source.id!=d.id;
        count=std::max(count,m->flight().columns.size());
        worst=std::max(worst,m->audit().relative_mass(m->hydro_columns().audit));
    }
    std::printf("6A mouths=%zu dev=%.12g coast=%d shafts=%zu stocks=%zu orphan=%d moved=%.8g r=%.10g\n",
        falls.falls.size(),diff,int(coast),frame.drain_shafts().size(),count,orphans,m->audit().dislodged_m3,worst);
    check(coast && m->fine()->drain_shafts().at(0).open_width_m>0. && frame.drain_shafts().size()==1 && count==1 && orphans==0 &&
        m->audit().dislodged_m3>0. && worst<mass_tolerance,"6A 临岸孔只有一个控制体");
    const auto it=std::find_if(falls.falls.begin(),falls.falls.end(),[](const auto &a){return a.reach==4;});
    if (it==falls.falls.end()) throw std::runtime_error("6A 缺少东岸 4 号口");
    const auto &f=*it;
    const auto volume=[&](bool remote){
        double v=0.;
        for (const auto &p:base.flight().packets) if (p.source.natural() && uint32_t(p.source.id)==4 &&
                (!remote || p.source.folded_mouth())) v+=p.water.volume_m3;
        return v;
    };
    const double before=volume(true);
    WaterWorks works;
    works.revision=1;works.bed_version=2;works.next_id=2;
    works.dams[1]={f.x,f.z,std::atan2(f.nx,-f.nz),48.,16.,f.y+8.};
    base.install(works);
    advance(base,.05);
    const double remote=volume(true),tail=volume(false);
    while (base.audit().elapsed_s<25.) advance(base,std::min(.125,25.-base.audit().elapsed_s));
    double q=0.;
    for (const auto &o:base.outlets()) if (std::hypot(o.x-f.x,o.z-f.z)<=.65*f.width+2.) q+=o.flow_m3s;
    std::printf("6A dam x=%.6f z=%.6f nx=%.7f nz=%.7f y=%.7f before=%.9g remote=%.9g tail=%.9g end=%.9g q=%.9g\n",
        f.x,f.z,f.nx,f.nz,f.y,before,remote,tail,volume(false),q);
    falls.track_flight(1,base.flight(),base.audit().elapsed_s);
    const auto &closed=*std::find_if(falls.falls.begin(),falls.falls.end(),[](const auto &a){return a.reach==4;});
    check(before>0. && remote==0. && tail>0. && volume(false)<tail && !q && !closed.flow && !volume(true),"6A 未接管口筑坝停发且尾水保留并衰减");
}

void transactions(const Field &field,JobPool &pool) {
    constexpr double x=45241.,z=-17289.;
    TiledMacroWater initial(field.bed(),pool,budget,0.);
    initial.activate(origin(x),origin(z));
    advance(initial,.05);
    WaterWorks works;
    works.revision=1;works.next_id=2;
    works.sources[1]={x,z,0.,4.,4.,1.,0.,0.};
    initial.install(works);
    advance(initial,.05);
    const auto edits=std::make_shared<const MacroTerrainEdits>(MacroTerrainEdits{}.cut_bowl(*field.body,x-128,z,6.,1.));
    const auto transfer=field.bed(edits);
    auto m=initial.with_bed(transfer,{swe::TileKey::at(x-128,z)});
    const auto start=m->audit();
    double worst=0.,emitted=0.;
    for (int i=0;i<20;++i) {
        const double dt=advance(*m,.05);
        double out=0.;
        for (const auto &o:m->outlets()) out+=dt*o.flow_m3s;
        emitted+=out;
        worst=std::max(worst,m->audit().relative_mass(m->hydro_columns().audit));
    }
    const double dt=m->audit().elapsed_s-start.elapsed_s;
    const double actual=m->audit().artificial_in_m3-start.artificial_in_m3;
    const double delivered=m->audit().emitted_m3()-start.emitted_m3();
    std::printf("6A transaction distance=128 dt=%.10g injected=%.12g out=%.12g flight=%.12g residual=%.12g\n",
        dt,actual,emitted,delivered,worst);
    check(std::abs(actual-dt)<1.e-12 && std::abs(delivered-emitted)<1.e-12*std::max(1.,emitted) &&
          delivered>0. && worst<mass_tolerance,"6A 跨 128 m 人工源和崖口真实交割一次");
    const auto last=m->snapshot();
    const auto before=m->audit();
    m->inject_inventory_fault_for_test();
    bool caught=false;
    try {advance(*m,.05);} catch (const std::domain_error &e) {
        caught=std::string(e.what()).find("global inventory balance failed")!=std::string::npos;
        std::printf("6A injected %s\n",e.what());
        m->restore(last);
        m->discard_prediction();
    }
    check(caught && before.current_m3==m->audit().current_m3 && before.elapsed_s==m->audit().elapsed_s &&
          before.flight_m3==m->flight().volume() && m->hydro_columns().audit.current_m3==last.hydro_columns().audit.current_m3 &&
          m->snapshot().works()->revision==last.works()->revision,"6A 拒绝不平衡帧，恢复时延线、控制列、水工");
    advance(*m,.025);
    check(m->audit().elapsed_s>before.elapsed_s && m->audit().relative_mass(m->hydro_columns().audit)<mass_tolerance,
        "6A 回滚后半步继续");
    water_v2_5c1::isolation(field);
}

void lake_account(const Field &field,JobPool &pool) {
    constexpr double x=45042.,z=-19488.;
    TiledMacroWater initial(field.bed(),pool,budget,0.);
    initial.activate(origin(x),origin(z));
    const auto edit=std::make_shared<const MacroTerrainEdits>(
        MacroTerrainEdits{}.punch(*field.body,{x-16,z-16,x+16,z+16}));
    std::set<swe::TileKey> changed;
    for (double a:{x-16,x+16}) for (double b:{z-16,z+16}) changed.insert(swe::TileKey::at(a,b));
    auto m=initial.with_bed(field.bed(edit),changed);
    advance(*m,.05);
    m->sleep();
    m->catchup_macro(600.);
    const auto id=field.identity(*m);
    const auto saved=encode_water_state(m->snapshot().export_state(id,false));
    TiledMacroWater copy(m->cache().terrain(),pool,budget,0.);
    copy.import_state(decode_water_state(saved,id),id,false);
    const auto before=m->audit().lake_stock.at(0);
    const auto loaded=copy.audit().lake_stock.at(0);
    // 从同一湖体向西接管一页。未接管区曾参与放水，新页应取得现存水量。
    const auto key=swe::TileKey::at(43776.,-19712.);
    copy.load(key);
    const auto after=copy.audit().lake_stock.at(0);
    const double nominal=after.claimed-before.claimed;
    double actual=0.,expected=0.;
    const auto &zone=copy.tile(key)->zones();
    for (int i=0;i<int(zone.size());++i) if (zone[i].lake==0 && zone[i].initial_m3>0.) {
        actual+=copy.volume(key,i);
        expected+=zone[i].storage.volume(before.stage);
    }
    const double relative=std::max(m->audit().relative_mass(m->hydro_columns().audit),
        copy.audit().relative_mass(copy.hydro_columns().audit));
    std::printf("6A stock delta=%.13g H=%.13g nominal=%.13g actual=%.13g expected=%.13g rel=%.12g\n",
        before.exchange,before.stage,nominal,actual,expected,relative);
    check(before.exchange>0. && before.exchange<field.opening->water.lake_volume_m3.at(0)-before.claimed &&
        before.stage==loaded.stage && before.exchange==loaded.exchange && actual>0. && actual<nominal &&
        std::abs(actual-expected)<mass_tolerance*nominal &&
        std::abs(after.exchange-before.exchange+nominal-actual)<mass_tolerance*nominal &&
        relative<mass_tolerance,"6A 连通湖余库按实际水位交接，存档与加载新页不重领");
}

void revisit(JobPool &pool) {
    for (bool bend:{false,true}) {
        const auto t=water_v2_2::channel(bend,.32);
        TiledMacroWater m(t,pool,budget,0.),ref(t,pool,budget,0.);
        for (auto *w:{&m,&ref}) {
            w->activate(0.,0.);
            while (w->audit().elapsed_s<5.) advance(*w,std::min(.1,5.-w->audit().elapsed_s));
        }
        m.sleep();
        if (m.fine() || m.river_audit().guarded_zones) throw std::logic_error("6A 撤窗后存在保护区");
        while (m.audit().elapsed_s<10.) {
            const auto r=m.advance_time(10.-m.audit().elapsed_s,true);
            if (r.waiting_for_tiles) {std::this_thread::sleep_for(std::chrono::milliseconds(2));continue;}
            if (!r.dt || m.fine() || m.river_audit().guarded_zones || m.audit().relative_mass(m.hydro_columns().audit)>=mass_tolerance)
                throw std::runtime_error("6A 无窗追算失败");
        }
        while (ref.audit().elapsed_s<10.) {
            const auto step=ref.step(std::min(.1,10.-ref.audit().elapsed_s));
            if (step.waiting_for_tiles) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        m.activate(0.,0.);
        const auto measure=[](TiledMacroWater &w) {
            double h=0.,q=0.;
            for (int z=33;z<128;z+=2) if (auto r=w.read(255.,z)) {
                q+=2.*r->depth_m*r->vx_m_s;
                if (r->depth_m>0.) h=std::max(h,r->stage_m);
            }
            return std::pair{h,q};
        };
        const auto [h,q]=measure(m);
        const auto [hr,qr]=measure(ref);
        const double dq=std::abs(q/qr-1.),dh=std::abs(h-hr);
        std::printf("6A revisit bend=%d guards=%zu q=%.12g ref=%.12g dq=%.12g dh=%.12g\n",
            int(bend),m.river_audit().guarded_zones,q,qr,dq,dh);
        check(!m.river_audit().guarded_zones && qr>0. && dq<=.05 && dh<=.02 &&
            m.audit().relative_mass(m.hydro_columns().audit)<mass_tolerance,"6A 无保护窗回访流量与水头");
    }
}

void census(const Field &field) {
    const auto terrain=field.bed();
    const auto &o=*terrain.opening;
    struct Gauge {int reach,station;double x,z,q,axis,initial,after;bool land;};
    std::vector<Gauge> gauges;
    std::map<swe::TileKey,std::vector<size_t>> windows;
    for (const auto &r:o.body->reaches) for (size_t i=0;i<r.stations.size();++i) {
        const auto &s=r.stations[i];
        const auto a=skyisle::island::sample_river_axis(r,s.s_m);
        const auto sf=o.body->sample_surface(a.x,a.z);
        const auto id=gauges.size();
        gauges.push_back({r.id,int(i),a.x,a.z,o.water.reach_flow_m3s[r.id][i],0.,0.,0.,sf.land});
        if (sf.land) windows[swe::TileKey::at(a.x,a.z)].push_back(id);
    }
    std::ofstream out(dir+"reaches_76.csv");
    out.precision(17);
    out<<"reach,station,ephemeral,x,z,land,q_m3s,axis_cell_h,wet_max_0,wet_max_180\n";
    const auto emit=[&](const Gauge &a){
        out<<a.reach<<','<<a.station<<','<<int(o.body->reaches[a.reach].is_ephemeral)<<','<<a.x<<','<<a.z<<','
            <<a.land<<','<<a.q<<','<<a.axis<<','<<a.initial<<','<<a.after<<'\n';
    };
    for (const auto &a:gauges) if (!a.land) emit(a);
    size_t count=0;
    double worst=0.;
    std::mutex sync;
    auto next=windows.begin();
    std::vector<std::thread> tasks;
    std::vector<std::string> errors;
    bool connected=false;
    for (int k=0;k<4;++k) tasks.emplace_back([&] {
        JobPool pool;pool.start(3);
        for (;;) {
            std::unique_lock<std::mutex> lock(sync);
            if (next==windows.end()) return;
            auto &[key,ids]=*next++;
            lock.unlock();
            double error=0.;
            try {
                TiledMacroWater water(terrain,pool,budget,0.);
                water.activate(key.west(),key.north());
                auto sample=[&](bool after) {
                    for (const size_t id:ids) {
                        auto &a=gauges[id];
                        const auto &s=o.body->reaches[a.reach].stations[a.station];
                        const int strips=std::max(1,int(std::ceil(s.w_bf_m)));
                        const auto depth=[&](double x,double z) {
                            const auto col=water.read(2.*std::floor(x/2.)+1.,2.*std::floor(z/2.)+1.);
                            return col?col->depth_m:0.;
                        };
                        double high=depth(a.x,a.z);
                        if (!after) a.axis=high;
                        for (int k=0;k<strips;++k) {
                            const double d=s.w_bf_m*((k+.5)/strips-.5);
                            high=std::max(high,depth(s.x-d*s.tz,s.z+d*s.tx));
                        }
                        if (after) a.after=high;
                        else a.initial=high;
                    }
                };
                sample(false);
                // 在实测 508—510 站的包围盒内走四邻接湿面，斜角接触不能跨干格。
                if (std::any_of(ids.begin(),ids.end(),[&](size_t id){return gauges[id].reach==30 && gauges[id].station==509;})) {
                    const auto &s=*water.fine();
                    const auto &r=o.body->reaches[30];
                    const auto cell=[&](int j) {
                        const auto a=skyisle::island::sample_river_axis(r,r.stations[j].s_m);
                        return int((a.z-key.north())/2.)*256+int((a.x-key.west())/2.);
                    };
                    std::vector<int> queue{cell(509)};
                    std::set<int> wet{cell(509)};
                    for (size_t i=0;i<queue.size();++i) for (int d:{-1,1,-256,256}) {
                        const int a=queue[i],b=a+d;
                        if (b<0 || b>=65536 || std::abs(b%256-cell(509)%256)>12 ||
                                std::abs(b/256-cell(509)/256)>12 || wet.count(b)) continue;
                        if (!s.cells()[b].h || !s.cells()[a].h) continue;
                        const auto ca=s.bed()[a].bed_y,cb=s.bed()[b].bed_y;
                        if (std::max(ca+s.cells()[a].h,cb+s.cells()[b].h)<=std::max(ca,cb)) continue;
                        wet.insert(b);queue.push_back(b);
                    }
                    connected=wet.count(cell(508)) && wet.count(cell(510));
                }
                while (water.audit().elapsed_s<180.) {
                    advance(water,180.-water.audit().elapsed_s);
                    error=std::max(error,water.audit().relative_mass(water.hydro_columns().audit));
                }
                sample(true);
            } catch (const std::exception &e) {
                lock.lock();
                errors.push_back(std::to_string(key.tx)+","+std::to_string(key.tz)+" "+e.what());
                for (auto i:ids) gauges[i].after=std::numeric_limits<double>::quiet_NaN();
                lock.unlock();
            }
            lock.lock();
            worst=std::max(worst,error);
            for (auto i:ids) emit(gauges[i]);
            out.flush();
            if (++count%10==0) {
                std::printf("6A survey windows=%zu/%zu worst=%.10g\n",count,windows.size(),worst);
                std::fflush(stdout);
            }
        }
    });
    for (auto &task:tasks) task.join();
    for (auto &error:errors) std::printf("6A survey error %s\n",error.c_str());
    check(connected && errors.empty(),"6A 河段 30 四邻湿面与全部实岛窗追算");
    int dry=0,after=0,affected=0,permanent=0,focus=0;
    for (const auto &r:o.body->reaches) {
        int n=0,a=0,b=0;
        for (const auto &g:gauges) if (g.reach==r.id && g.land && g.q>0.) {
            ++n;a+=g.initial>0.;b+=g.after>0.;
            if (g.reach==30 && g.station>=508 && g.station<=510) {
                focus+=g.axis>0. && g.after>0.;
                std::printf("6A r30 i=%d axis=%.12g start=%.12g end=%.12g\n",g.station,g.axis,g.initial,g.after);
            }
        }
        if (!r.is_ephemeral) {++permanent;dry+=n-a;after+=n-b;affected+=a<n;}
        std::printf("6A census reach=%d n=%d initial=%d after=%d\n",r.id,n,a,b);
    }
    std::printf("6A count=%zu permanent=%d dry_reaches=%d dry=%d dry180=%d mass=%.10g\n",
        gauges.size(),permanent,affected,dry,after,worst);
    check(o.body->reaches.size()==76 && permanent==57 && gauges.size()==28464 && !dry && focus==3 &&
          worst<mass_tolerance,"6A 76 河开局正流量常流河干断面清零及河段 30 复测");
}

}
void test_water_v2_6a_core() try {
    using namespace water_v2_6a;
    JobPool pool;pool.start(8);
    Field field;
    field.opening=field.bed().opening;
    std::filesystem::create_directories(dir);
    std::ofstream out(dir+"live_river_hole.csv");
    out.exceptions(std::ios::badbit|std::ios::failbit);
    out.precision(17);
    out<<"site,phase_m,time_s,dt_s,Q_A,Q_B,Q_hole,Q_C,relative_mass,fine_steps\n";
    ports(pool);
    awaken(pool);
    straight(pool,out);
    transactions(field,pool);
    lake_account(field,pool);
    revisit(pool);
    mouths(field,pool);
    river(field,pool,out,23390.,-34580.,"field");
    river(field,pool,out,23204.,-34778.,"main");
    out.close();
    census(field);
} catch(const std::exception &e) {check(false,std::string("6A ")+e.what());}
