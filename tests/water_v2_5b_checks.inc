namespace water_v2_5b {
using namespace swe;
using sim::FoldState;
using hydro_recalc_checks::Field;
using water_r1_checks::budget;
using water_r1_checks::origin;

void partitions(JobPool &pool) {
    const auto bed=std::make_shared<water_v2_5::Basin>();
    bed->cells=true;
    MacroTerrain terrain{bed,{},[](double x,double z,const auto &){
        if (x>=512 && x<544 && z>=512 && z<544) return 8.;
        if (x>=352 && x<384 && z>=352 && z<384) return 13.;
        return 0.;
    }};
    TiledMacroWater fast(terrain,pool,budget,0.),shadow(terrain,pool,budget,0.);
    WaterWorks input;
    input.revision=1; input.next_id=2;
    input.sources.emplace(1,WaterWorkSource{528.,528.,0.,8.,8.,2.,.5,.1});
    for (auto *m:{&fast,&shadow}) {
        m->activate(256.,256.);
        m->install(input);
    }
    const auto pulse=fast.advance_time(.025);
    const auto exact=shadow.step(.025);
    const auto local=fast.read(528.,528.).value(),other=fast.read(368.,368.).value();
    check(pulse.dt==exact.dt && local.depth_m==shadow.read(528.,528.)->depth_m &&
          local.vx_m_s==shadow.read(528.,528.)->vx_m_s && other.depth_m==13. &&
          fast.partition_state(136)==FoldState::Unfolded && fast.partition_state(51)==FoldState::Unfolded,
          "V2-5B 整窗展开与参考轨一致，隔离深湖无扰动");
    input.sources.clear(); input.revision++;
    fast.install(input);
    const double end=fast.audit().elapsed_s+15.;
    while (fast.audit().elapsed_s<end) fast.advance_time(end-fast.audit().elapsed_s);
    const auto steps=fast.fine()->audit().steps;
    fast.advance_time(10.);
    check(fast.fold_report().state==FoldState::Steady && steps==fast.fine()->audit().steps &&
            fast.read(368.,368.)->depth_m==13. && fast.audit().relative_mass(fast.hydro_columns().audit)<1.e-12 && fast.audit().residual_m3()/fast.audit().initial_m3<1.e-12,
          "V2-5B 收敛后复用实测剖面");
}

void profiles(const Field &island,JobPool &pool) {
    const WaterProfileKey river{1,-1,3,13114.},branch{1,-1,5,12.},lake{1,0,-1,0.};
    const auto shore=river.interpolate({1,-1,3,0.},true,false,.99);
    const auto fork=river.interpolate(branch,true,true,.7);
    const auto end=lake.interpolate(river,true,true,.8);
    check(shore.station==13114. && fork.reach==5 && fork.station==12. &&
          end.reach==3 && end.station==13114. &&
          river.interpolate({1,-1,3,13118.},true,true,.25).station==13115.,"V2-5B 岸、交汇、入湖按水体归属裁剪");
    WaterAtlas slope;
    slope.build({{-1,3,8.,1103.,1.,0.,1.,true,1103.},{-1,3,24.,1041.,1.,0.,1.,true,1041.}});
    check(slope.sample(-1,3,16.)[0]==0.,"V2-5B 陡坡粗剖面不能替换岸顶点高程");
    slope.build({{-1,3,8.,1103.25,1.,0.,1.,true,1103.},{-1,3,24.,1041.5,1.,0.,1.,true,1041.}});
    check(slope.sample(-1,3,16.)[0]==.375f,"V2-5B 同断面真实涨水线性插值");
    const auto bytes=read_bytes(std::string(ZHOUZHU_SOURCE_DIR)+"/build/water-s1b-verification/inputs/hydro2/game/groups/6068/terrain.bin");
    WorldGrid grid;
    std::string err;
    if (!parse_world_grid(reinterpret_cast<const uint8_t*>(bytes.data()),bytes.size(),grid,err))
        throw std::runtime_error(err);
    WorldTerrain terrain(grid,{{0},{1}},42);
    terrain.set_island_body(1,island.opening);
    TiledMacroWater w(island.bed(),pool,budget,0.);
    w.activate(origin(23207.),origin(-34777.));
    WaterAtlas atlas;
    atlas.build(w.snapshot().render_profiles());
    size_t jumps=0,warp=0,bank=0,tris=0;
    enable_island_body_mesh_workers();
    start_island_body_mesh_workers();
    for (RiverChunkKey key:std::vector<RiverChunkKey>{{46,-63},{49,-62},{46,-62},{54,-54},{84,-39},{49,-58}}) {
        for (int lod=0;lod<3;++lod) {
            RiverMeshRules rules;
            rules.body_lod=lod;
            const auto mesh=build_island_body_water_mesh(terrain,*terrain.island_body_sources(),key,rules);
            check(!mesh.indices.empty(),"V2-5B 必查水块有实际三角形");
            for (size_t i=0;i<mesh.indices.size();i+=3) {
                ++tris;
                bool jump=false;
                for (int j=0;j<3;++j) {
                    const auto &a=mesh.vertices[mesh.indices[i+j]],&b=mesh.vertices[mesh.indices[i+(j+1)%3]];
                    if (a.lake<0 && b.lake<0 && a.reach>=0 && a.reach==b.reach)
                        jump|=std::abs(a.station-b.station)>std::max(30.,3.*std::hypot(a.x-b.x,a.z-b.z)+10.);
                    if (a.depth<=1.e-4f) {
                        ++bank;
                        auto q=atlas.sample(a.lake,a.reach,a.station);
                        warp+=q[3]>0.f && q[0]!=0.f;
                    }
                }
                jumps+=jump;
            }
        }
    }
    stop_island_body_mesh_workers();
    std::printf("5B static tris=%zu shore=%zu station_jump_tris=%zu shore_warp=%zu\n",tris,bank,jumps,warp);
    check(tris && bank && !jumps && !warp,"V2-5B 实岛六热点三级 LOD 无桩号跳变与错抬");
}

void inspect(const DynamicWaterSnapshot &s,const char *name,int kind) {
    auto mesh=build_water_field_mesh(s,0,s.grid.west_m+256.,s.grid.north_m+256.,21600,7000);
    int dry=0,inverted=0,steep=0,over=0;
    for (size_t i=0;i<mesh.indices.size();i+=3) {
        const auto &a=mesh.vertices[mesh.indices[i]],&b=mesh.vertices[mesh.indices[i+1]],&c=mesh.vertices[mesh.indices[i+2]];
        dry+=std::max({a.depth,b.depth,c.depth})<.02f;
        inverted+=!((b.x-a.x)*(c.z-a.z)>(c.x-a.x)*(b.z-a.z));
        const auto span=[](auto &p,auto &q){return std::hypot(p.x-q.x,p.z-q.z);};
        const double dy=std::max({a.y,b.y,c.y})-std::min({a.y,b.y,c.y});
        if (dy>std::max(1.2,.5*std::max({span(a,b),span(a,c),span(b,c)}))) {
            if (!steep) std::printf("5B steep (%.3f %.3f %.3f d%.4g) (%.3f %.3f %.3f d%.4g) (%.3f %.3f %.3f d%.4g)\n",
                a.x,a.y,a.z,a.depth,b.x,b.y,b.z,b.depth,c.x,c.y,c.z,c.depth);
            ++steep;
        }
        if ((a.depth+b.depth+c.depth)/3.<.08) {
            const int k=s.index_at(mesh.west_m+(a.x+b.x+c.x)/3.,mesh.north_m+(a.z+b.z+c.z)/3.);
            if (k>=0 && s.land[k] && mesh.base_y+(a.y+b.y+c.y)/3.-s.bed_y[k]>.5) ++over;
        }
    }
    std::printf("5B %s scenario=%d faces=%zu all_dry=%d inverted=%d steep=%d float=%d\n",
        name,kind,mesh.indices.size()/3,dry,inverted,steep,over);
    check(!mesh.indices.empty() && !(dry+inverted+steep+over),"V2-5B 改地水面无干片、反面、陡墙或爬坝");
}

void hold(TiledMacroWater &water,const char *name) {
    const auto before=water.fine()->audit().steps;
    const auto stop=water.audit().elapsed_s+600.;
    const auto start=water.audit().elapsed_s;
    double worst=0.;
    size_t peak=0;
    for (int i=0;i<1000 && water.audit().elapsed_s<stop;++i) {
        const auto part=water.advance_time(std::min(100./60.,stop-water.audit().elapsed_s));
        if (part.waiting_for_tiles) {std::this_thread::sleep_for(std::chrono::milliseconds(2));continue;}
        const auto &a=water.audit();
        worst=std::max(worst,a.residual_m3()/a.initial_m3);
        peak=std::max(peak,water.flight().packets.size());
        if (water.fine()->audit().steps!=before) break;
    }
    std::printf("5B %s hold=%.8g fine=%llu peak=%zu residual=%.12g\n",name,
        water.audit().elapsed_s-start,water.fine()->audit().steps-before,peak,worst);
    check(water.audit().elapsed_s==stop && water.fold_report().state==FoldState::Steady &&
          before==water.fine()->audit().steps && peak<=256 && worst<=1.e-12,"V2-5B 改地后持续倍速无重启");
}

void drain_recovery(const Field &island,JobPool &pool) {
    constexpr double x=45042,z=-19488;
    WaterfallFlow falls;
    falls.add_island(*island.opening);
    TiledMacroWater open(island.bed(),pool,budget,0.);
    open.activate(origin(23208.),origin(-34776.));
    open.prime_falls(falls);
    for (const auto &f:falls.falls) if (f.reach==0 || f.reach==4) {
        open.activate(origin(f.x),origin(f.z));
        open.advance_time(10.);
    }
    open.activate(origin(x),origin(z));
    while (open.audit().elapsed_s<1200.) open.advance_time(std::min(1.667,1200.-open.audit().elapsed_s));
    const auto edits=std::make_shared<const MacroTerrainEdits>(MacroTerrainEdits{}.punch(*island.body,
        {x-6,z-6,x+6,z+6}));
    const std::set<swe::TileKey> keys{swe::TileKey::at(x,z)};
    auto cut=open.with_bed(island.bed(edits),keys);
    while (cut->audit().elapsed_s<1200.25) cut->advance_time(1200.25-cut->audit().elapsed_s);
    auto restored=cut->with_bed(island.bed(),keys);
    const auto start=restored->audit().elapsed_s;
    const auto &before=cut->flight();
    const auto &after=restored->flight();
    check(before.vertical_volume()>0 && !after.vertical_volume() &&
          std::abs(after.volume()-(before.volume()-before.vertical_volume()))<1.e-9 &&
          std::abs(restored->audit().current_m3-cut->audit().current_m3-before.vertical_volume())<1.e-7,
          "V2-5B 封孔只承接孔底以上原柱，不回收已离床射流");
    double next=1.;
    bool continuous=true;
    size_t peak=0;
    while (restored->fold_report().state==FoldState::Unfolded && restored->audit().elapsed_s-start<360.) {
        const auto before=restored->fine()->cells();
        const auto step=restored->advance_time(1.);
        if (step.waiting_for_tiles) {std::this_thread::sleep_for(std::chrono::milliseconds(2));continue;}
        const auto &a=restored->audit();
        const auto report=restored->fold_report();
        const auto &packets=restored->flight().packets;
        peak=std::max(peak,packets.size());
        if (continuous && std::count_if(packets.begin(),packets.end(),[](const auto &p) {
                return p.source.folded_mouth();
            })!=int(falls.falls.size())) {
            continuous=false;
            for (const auto &p:packets) if (!p.source.folded_mouth() && !p.source.shaft)
                std::printf("5B unexpected source %llu at %.6g (%.6g %.6g) rate=%.8g\n",
                    p.source.id,a.elapsed_s,p.source.point.x,p.source.point.z,p.rate);
        }
        if (a.elapsed_s-start>=next) {
            const auto &after=restored->fine()->cells();
            int worst=0;
            for (int k=0;k<int(after.size());++k)
                if (std::abs(after[k].h-before[k].h)>std::abs(after[worst].h-before[worst].h)) worst=k;
            std::printf("5B recovery t=%.6g dt=%.6g dh=%.6g dq=%.6g state=%d worst=%d,%d h=%.7g prev=%.7g n=%zu\n",
                a.elapsed_s-start,step.dt,report.stage_error,report.flux_error,int(report.state),worst%256,worst/256,
                after[worst].h,before[worst].h,restored->flight().packets.size());
            next+=10.;
        }
    }
    const auto &a=restored->audit();
    check(continuous && peak<=256,"V2-5B 深湖波前不能打断远处天然口的延迟流束");
    std::printf("5B deep refold seconds=%.9g residual=%.10g\n",a.elapsed_s-start,a.residual_m3()/a.initial_m3);
    check(restored->fold_report().state==FoldState::Steady && a.residual_m3()/a.initial_m3<=1.e-12,
        "V2-5B 深孔关闭后库容和回波收敛");
    hold(*restored,"deep");
}

void gate_recovery(const Field &island,JobPool &pool) {
    constexpr double x=23208.,z=-34776.;
    WaterfallFlow falls;
    falls.add_island(*island.opening);
    TiledMacroWater open(island.bed(),pool,budget,0.);
    open.activate(origin(x),origin(z));
    open.prime_falls(falls);
    const auto y=open.read(x,z)->stage_m;
    WaterWorks works;
    works.revision=1;works.next_id=2;works.bed_version=2;
    works.dams[1]={x,z,0.,80.,4.,y+6.,0.,12.,y-2.};
    open.install(works);
    for (int n=0;n<200 && open.audit().elapsed_s<.25;++n) open.advance_time(.25-open.audit().elapsed_s);
    works.revision++;works.bed_version++;
    works.dams.clear();
    open.install(works);
    const auto start=open.audit().elapsed_s;
    double next=1.;
    for (int n=0;n<10000 && open.fold_report().state==FoldState::Unfolded && open.audit().elapsed_s-start<360.;++n) {
        const auto step=open.advance_time(1.);
        if (step.waiting_for_tiles) {std::this_thread::sleep_for(std::chrono::milliseconds(2));continue;}
        const auto &a=open.audit();
        const auto report=open.fold_report();
        if (a.elapsed_s-start>=next || !n) {
            std::printf("5B gate t=%.6g dt=%.6g dh=%.6g dq=%.6g state=%d segments=%zu\n",
                a.elapsed_s-start,step.dt,report.stage_error,report.flux_error,int(report.state),open.flight().packets.size());
            if (n) next+=10.;
        }
        if (step.dt<1.e-7) break;
    }
    const auto &a=open.audit();
    std::printf("5B gate refold seconds=%.9g residual=%.10g\n",a.elapsed_s-start,a.residual_m3()/a.initial_m3);
    check(start>=.25 && open.fold_report().state==FoldState::Steady && a.residual_m3()/a.initial_m3<=1.e-12,
          "V2-5B 撤坝后自动回折");
    hold(open,"gate");
}

void terrain(const Field &island,JobPool &pool) {
    for (int type=0;type<5;++type) {
        auto synthetic=water_r2_checks::lake(type==3?12:type==4?16:0,type==3?14.:1.);
        if (type<3) for (int j=96;j<160;++j) for (int i=127;i<(type==1?141:130);++i) {
            const int k=j*256+i;
            synthetic.bed_y[k]+=type==2?80.:-4.;
            synthetic.depth_m[k]=0.;
        }
        inspect(synthetic,"synthetic",type);
        const double x=type==3?45042.:type==4?45202.:23208.,z=type==3?-19488.:type==4?-19786.:-34776.;
        TiledMacroWater open(island.bed(),pool,budget,0.);
        open.activate(origin(x),origin(z));
        std::unique_ptr<TiledMacroWater> edited;
        auto *w=&open;
        const auto y=open.read(x,z)->stage_m;
        if (type==2) {
            WaterWorks works;
            works.revision=1;works.next_id=2;works.bed_version=2;
            works.dams[1]={x,z,0.,80.,4.,y+6.,0.,12.,y-2.};
            open.install(works);
        } else {
            MacroTerrainEdits edit;
            const double r=type==3?6.:8.;
            if (type==0) edit=edit.cut_top(*island.body,{x-4,z-2,x+42,z+2},y-3.);
            if (type==1) edit=edit.cut_bowl(*island.body,x+8.,z,14.,4.);
            if (type>=3) edit=edit.punch(*island.body,{x-r,z-r,x+r,z+r});
            std::set<swe::TileKey> keys;
            for (int i:{-1,1}) for (int j:{-1,1}) keys.insert(swe::TileKey::at(x+64*i,z+64*j));
            edited=open.with_bed(island.bed(std::make_shared<const MacroTerrainEdits>(edit)),keys);
            w=edited.get();
        }
        check(w->fold_report().state==FoldState::Unfolded,"V2-5B 编辑同刻展开");
        inspect(water_v2_4::snapshot(*w,1),"island",type);
        double worst=0.;
        water_r1_checks::advance(*w,.25,worst,.05);
        inspect(water_v2_4::snapshot(*w,2),"advanced",type);
        check(worst<=1.e-12 && w->flight().packets.size()<=256,"V2-5B 实岛突发水账与流束上限");
    }
}

void flight(const Field &island,JobPool &pool) {
    WaterfallFlow falls;
    falls.add_island(*island.opening);
    TiledMacroWater w(island.bed(),pool,budget,0.);
    w.activate(origin(23207.),origin(-34777.));
    w.prime_falls(falls);
    size_t peak=0;
    double worst=0.,drop=0.;
    for (int i=0;i<8;++i) {
        w.activate(origin(25106.+183.*i),origin(-34656.+158.*i));
        const double end=w.audit().elapsed_s+3.;
        while (w.audit().elapsed_s<end) {
            const auto step=w.advance_time(std::min(.167,end-w.audit().elapsed_s));
            if (step.waiting_for_tiles) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        check(w.audit().residual_m3()/w.audit().initial_m3<=1.e-12,"V2-5B 连续移窗回流守恒");
    }
    for (int reach:{0,4,31}) {
        const auto &f=*std::find_if(falls.falls.begin(),falls.falls.end(),[&](const auto &q){return q.reach==reach;});
        for (int i=3;i>=0;--i) {
            w.activate(origin(f.x-184*i*f.nx),origin(f.z-184*i*f.nz));
            const auto before=w.fine()->audit().steps;
            const auto initial=w.fold_report();
            const double end=w.audit().elapsed_s+2.;
            while (w.audit().elapsed_s<end) w.advance_time(end-w.audit().elapsed_s);
            std::printf("5B station=%d/%d state=%d->%d steps=%llu active_conduits=%zu outlets=%zu segments=%zu guards=%zu\n",
                reach,i,int(initial.state),int(w.fold_report().state),w.fine()->audit().steps-before,
                w.conduits().active.size(),w.outlets().size(),w.flight().packets.size(),w.river_audit().guarded_zones);
            auto view=falls;
            view.track_flight(1,w.flight(),end);
            const auto &a=*std::find_if(view.falls.begin(),view.falls.end(),[&](const auto &q){return q.reach==reach;});
            peak=std::max(peak,w.flight().packets.size());
            worst=std::max(worst,w.audit().residual_m3()/w.audit().initial_m3);
            drop=std::max(drop,std::abs(a.flight.front-f.y));
            check(a.flight.top==0. && a.flight.volume>0 && w.fold_report().state==FoldState::Steady &&
                w.fine()->audit().steps==before,"V2-5B 观察窗不重启瀑布与 2D");
            if (!i) {
                int wet=0;
                for (const auto &o:w.outlets()) if (std::hypot(f.x-o.x,f.z-o.z)<.65*f.width+2.) {
                    const auto k=w.read(o.x-o.nx,o.z-o.nz);
                    if (k && k->depth_m>=.02) ++wet;
                }
                std::printf("5B reach=%d wet_rim=%d front=%.8g dt=%.8g\n",reach,wet,a.flight.front,end);
            }
        }
    }
    std::printf("5B flight peak=%zu drop_error=%.12g mass_rel=%.12g\n",peak,drop,worst);
    check(peak==falls.falls.size() && peak<=256 && drop<=.001 && worst<=1.e-12,"V2-5B 每个天然口满落差一段");
    w.activate(origin(45042.),origin(-19488.));
    const auto base=w.fine()->audit().steps;
    const double stop=w.audit().elapsed_s+900.;
    while (w.audit().elapsed_s<stop) {
        const auto step=w.advance_time(std::min(1.667,stop-w.audit().elapsed_s));
        if (step.waiting_for_tiles) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        worst=std::max(worst,w.audit().residual_m3()/w.audit().initial_m3);
        peak=std::max(peak,w.flight().packets.size());
    }
    std::printf("5B visit lake steps=%llu jumps=%llu peak=%zu mass=%.10g\n",w.fine()->audit().steps-base,
        w.fold_report().jumps,peak,worst);
    check(base==w.fine()->audit().steps && w.fold_report().state==FoldState::Steady && peak<=256 &&
          worst<=1.e-12,"V2-5B 远端河段与洞口触发时深湖保持稳态");
    w.activate(origin(34595.),origin(-12350.));
    hold(w,"cliff");
    auto cliff=falls;
    cliff.track_flight(1,w.flight(),w.audit().elapsed_s);
    for (const auto &f:cliff.falls) if (f.reach==31)
        check(f.flight.volume>0. && f.flight.top==0. && std::abs(f.flight.front-f.y)<=.001,
              "V2-5B 降雨漫过浅岸不打断高崖主流");
    FlightWater jet;
    FlightScene cloud;
    double out=0.,first=-1.,sent=0.,clock=0.;
    FlightSource hole{23,{0.,100.,0.},{},0.,.05,0.,true};
    size_t max_segments=0;
    for (int i=0;i<800;++i) {
        if (i<40 || (i>=70 && i<90)) {
            jet.emit(hole,clock,clock+.05,sim::WaterParcel::from_volume(.1));
            sent+=.1;
        }
        jet.advance(clock,.05,cloud);
        clock+=.05;
        if (!i) check(std::abs(water_v2_3::front(jet)-4.905*.05*.05)<1.e-10,"V2-5B 新孔前锋无预填");
        if (i==70) check(jet.packets.size()>=2 && !out,"V2-5B 重开水舌与闭闸尾水分离");
        for (const auto &hit:jet.impacts) out+=hit.water.volume_m3;
        for (const auto &p:jet.packets) if (first<0 && p.groups[0].contact==ImpactKind::Cloud) first=p.groups[0].arrival;
        max_segments=std::max(max_segments,jet.packets.size());
        worst=std::max(worst,std::abs(jet.volume()+out-sent)/sent);
    }
    std::printf("5B shaft arrival=%.10g sent=%.8g out=%.8g in_flight=%.8g segments=%zu rel=%.10g\n",
        first,sent,out,jet.volume(),max_segments,worst);
    check(std::abs(first/4.515-1.)<=.01 && max_segments<=2 && worst<=1.e-12 && jet.packets.empty(),"V2-5B 百米落体与关闸交割守恒");
}
} // namespace water_v2_5b

void test_water_v2_5b() {
    JobPool pool;
    pool.start(4);
    try {
        const hydro_recalc_checks::Field island;
        water_v2_5b::drain_recovery(island,pool);
        water_v2_5b::gate_recovery(island,pool);
        water_v2_5b::partitions(pool);
        water_v2_5b::flight(island,pool);
        water_v2_5b::profiles(island,pool);
        water_v2_5b::terrain(island,pool);
    } catch (const std::exception &e) {check(false,std::string("V2-5B ")+e.what());}
}
