// 只用已封存的真实输入。按日历完整区间独立积分并扫描发布的水柱。
namespace swe_b1_checks {
using Runtime = swe::DynamicWaterRuntime;
namespace isl = skyisle::island;

double inspect(const Runtime::Snapshot &s) {
    if (!s || !s->error.empty()) throw std::runtime_error(s ? s->error : "missing B1 snapshot");
    const auto &a = s->audit;
    if (s->grid.columns != 256 || s->grid.rows != 256 || s->grid.cell_m != 2.0 ||
        s->depth_m.size()!=65536 || s->land.size()!=65536 || s->bed_y.size()!=65536 ||
        s->vx_m_s.size()!=65536 || s->vz_m_s.size()!=65536)
        throw std::runtime_error("invalid B1 grid");
    double volume=0.0;
    for (size_t k=0; k<s->depth_m.size(); ++k) {
        if (!(s->depth_m[k]>=0.0) || !std::isfinite(s->depth_m[k]) || !std::isfinite(s->bed_y[k]) ||
            !std::isfinite(s->vx_m_s[k]) || !std::isfinite(s->vz_m_s[k]) || (!s->land[k] && s->depth_m[k]!=0.0))
            throw std::runtime_error("invalid B1 water column");
        volume+=4.0*s->depth_m[k];
    }
    const double scale=std::max(1.0,a.initial_m3+a.injected_m3+a.out_m3());
    if (std::abs(volume-a.current_m3)>1.e-10*scale || a.residual_m3()>1.e-8*scale ||
            a.negative_depth_events || a.nan_inf_events || a.clamped_volume_m3!=0.0 ||
            std::abs(s->hydro_supply_m3-a.injected_m3)>1.e-9*std::max(1.0,a.injected_m3) ||
            std::abs(a.exchange_m3-s->window_exchange_m3)>1.e-9 || a.pumped_m3!=0.0 ||
            !s->macro_coupled || s->island.residual_m3()>1.e-8*std::max(1.0,s->island.initial_m3+s->island.hydro_supply_m3) ||
            std::abs(s->window_start_s+a.elapsed_s-s->sim_time_s)>1.e-9)
        throw std::runtime_error("B1 volume, forcing or timeline failure");
    return a.residual_m3()/scale;
}

void test_clock() {
    DayRules old;
    check(old.day_seconds==2400.0 && clock_at(0,7.5,old)==750.0,"旧剧情默认日长与开局不变");
    DayRules physical;
    physical.day_seconds=PhysicalPace::day_seconds;
    double seconds=clock_at(0,7.5,physical);
    check(seconds==27000.0 && seconds/physical.day_seconds+85.0==85.3125,"物理钟 07:30 开局");
    PhysicalPace pace;
    for (double rate : {0.0,1.0,5.0,10.0,36.0,100.0}) {
        check(PhysicalPace::supported(rate),"标准物理挡位可用");
        pace.target=rate;
        const double before=seconds;
        const bool accepted=pace.accept(seconds,0.25,0.75);
        check(accepted==(rate!=0) && seconds-before==(rate ? 0.25 : 0.0),"只接受实际模拟秒数，暂停不走");
    }
    check(!PhysicalPace::supported(2.0) && !pace.accept(seconds,-1.0,1.0) &&
          !pace.accept(seconds,std::numeric_limits<double>::infinity(),1.0),"拒绝非法物理时间");
}

void run() {
    test_clock();
    const std::string path=std::string(ZHOUZHU_SOURCE_DIR)+"/build/island-body-6068-hydro1/game/groups/6068/watershed/";
    const auto zib=read_bytes(path+"island-1.zib"), wx=read_bytes(path+"weather.bin"), raw=read_bytes(path+"island-1.hydro");
    GenConfig cfg;
    std::string error;
    if (raw.empty() || !parse_gen_config(read_bytes(path+"config.tsv"),cfg,error))
        throw std::runtime_error("missing B1 package or configuration "+error);
    const isl::HydroIdentity id{42,6068,1,cfg.island_sha1,85,27000.0};
    std::shared_ptr<const isl::IslandBody3D> body;
    auto input=std::make_shared<const isl::HydroInput>(gen_export::read_island_hydro(id,zib,wx,raw,&body));
    const auto weather=gen_export::read_watershed_weather(reinterpret_cast<const uint8_t*>(wx.data()),wx.size(),id.node,cfg);
    const auto natural=solve_island_body_snapshot(body,weather,85.3125);
    const uint64_t version=swe::IslandBedSampler::archive_version(zib);
    check(&swe::IslandBedSampler(body,version).body()==body.get(),"复用已验签的只读岛体");
    auto bad=raw;
    bad.back()^=1;
    const auto saved=body;
    bool rejected=false;
    try { (void)gen_export::read_island_hydro(id,zib,wx,bad,&body); }
    catch (const std::invalid_argument &e) { rejected=std::string(e.what()).find("CRC")!=std::string::npos; }
    check(rejected && saved==body,"篡改伴生档明确拒绝且保留原岛体");

    const isl::ContinuousReach *reach=nullptr;
    for (const auto &r:body->reaches) if (r.into_lake>=0 && !r.stations.empty() &&
            (!reach || r.stations.back().q_mean_m3s>reach->stations.back().q_mean_m3s)) reach=&r;
    if (!reach) throw std::runtime_error("no natural inlet");
    const double x=reach->stations.back().x, z=reach->stations.back().z;
    Runtime runtime(natural,input,weather,version);
    const auto generation=runtime.set_center(x,z);
    const auto start=runtime.advance_sync_for_test(0.0);
    double worst=inspect(start);
    check(start->window_id==generation && start->sim_time_s==0 && start->calendar_day==85.3125 &&
          start->audit.initial_m3>0.0 && start->audit.initial_m3==start->audit.current_m3 &&
          start->supply_area_m2==512.0*512.0,"开局控制区完整覆盖内陆河口");
    check(start->index_at(start->grid.west_m+512,z)==-1 && start->index_at(x,start->grid.north_m-1)<0,
          "窗口边界采用半开区间");
    // 原生参考和标定后开局逐柱独立核对。坡河干湿交线的开局水柱包含格内求积。
    const swe::HydraulicTable table(swe::IslandBedSampler(body,version),
                                   swe::Grid{16,16,32.0,start->grid.west_m,start->grid.north_m});
    const auto terrain=swe::MacroTerrain::island(natural,input,version);
    std::vector<double> volume(table.zones().size()),roundoff(volume.size());
    std::vector<double> actual(volume.size()),errors(volume.size());
    double source_error=0.0,max_error=0.0;
    for (int k=0;k<256*256;++k) {
        const int zone=table.sites()[k].zone;
        if (zone<0) continue;
        const double px=start->grid.west_m+2*(k%256)+1, pz=start->grid.north_m+2*(k/256)+1;
        const auto sf=body->sample_surface(px,pz);
        const auto water=island_body_water_at(*natural,px,pz,sf,sf.ground_y);
        double original=-1.;
        const auto calibrated=terrain.initial_column(px,pz,table.sites()[k].bed,&original);
        source_error=std::max(source_error,std::abs(original-water.depth));
        swe::accumulate_volume(volume[zone],roundoff[zone],4*calibrated.h);
        swe::accumulate_volume(actual[zone],errors[zone],4*start->depth_m[k]);
        max_error=std::max(max_error,std::abs(start->depth_m[k]-calibrated.h));
    }
    check(source_error==0.0,"开局天然输入逐细格水深与原生源完全一致");
    check(max_error==0.0 && actual==volume &&
          std::abs(std::accumulate(volume.begin(),volume.end(),0.0)-start->audit.current_m3)<1.e-8,
          "首窗全部格心水深、各分区库存与接管总量均同源");
    const auto retained=start->depth_m;
    const auto advanced=runtime.advance_sync_for_test(3.0);
    worst=std::max(worst,inspect(advanced));
    const double t0=85.3125*86400.0;
    double area=0.0,land_supply=0.0,lake_supply=0.0;
    const auto &g=input->grid();
    for (size_t i=0;i<input->cells().size();++i) {
        const auto &c=input->cells()[i];
        const double cx=g.x0_m+(c.grid%g.cols)*g.spacing_m, cz=g.z0_m+(c.grid/g.cols)*g.spacing_m;
        const auto length=[&](double center,double origin) {
            return std::max(0.0,std::min(center+0.5*g.spacing_m,origin+512.0)-std::max(center-0.5*g.spacing_m,origin));
        };
        const double a=length(cx,start->grid.west_m)*length(cz,start->grid.north_m);
        if (!a) continue;
        const auto q=input->integrate_cell(i,t0,t0+3.0);
        area+=a;
        land_supply+=q.runoff_m3()*a/c.area_m2;
        lake_supply+=q.lake_rain_m3*a/c.area_m2;
    }
    // 编译基流两端等量平衡，正负回流由同一地形的展开轨单独检查。
    JobPool pool;
    pool.start(4);
    swe::TiledMacroWater explicit_water(terrain,pool,384ull<<20,0.);
    explicit_water.activate(start->grid.west_m,start->grid.north_m);
    while (explicit_water.audit().elapsed_s<.125) {
        const auto part=explicit_water.step(.125-explicit_water.audit().elapsed_s);
        if (part.waiting_for_tiles) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const auto &a=advanced->audit;
    check(area==start->supply_area_m2 && land_supply>0 && lake_supply>0 && input->days()[85].rain_mm>0 &&
          std::abs(a.injected_m3-land_supply-lake_supply)<1.e-9 && a.boundary_out_m3==0.0 &&
          explicit_water.audit().reflux_out_m3>0.0 && explicit_water.audit().reflux_in_m3>0.0 &&
          std::abs(explicit_water.fine()->audit().exchange_m3-explicit_water.audit().reflux_net_m3)<1.e-9 &&
          advanced->sim_time_s==3.0,"暴雨期间精细区独立面积积分与实收一致，内陆四边双向交换");
    check(start->revision<advanced->revision && start->depth_m==retained && start->audit.steps==0,
          "旧快照在后续多次发布后仍只读");
    std::printf("  B1 day=%.12f grid=%dx%d area=%.12g threads=%u steps=%llu init=%.15g land=%.15g lake=%.15g "
                "A0=%.15g injected=%.15g out=%.15g current=%.15g residual=%.12g init_max_delta=%.12g\n",
                advanced->calendar_day,start->grid.columns,start->grid.rows,area,runtime.threads(),
                (unsigned long long)a.steps,a.initial_m3,land_supply,lake_supply,advanced->hydro_supply_m3,
                a.injected_m3,a.boundary_out_m3,a.current_m3,a.residual_m3(),max_error);

    check(!runtime.set_target_rate(7.0),"运行时拒绝未定义挡位");
    for (double rate : {1.0,5.0,100.0}) {
        runtime.set_target_rate(0.0);
        auto frozen=runtime.poll_snapshot();
        runtime.request_advance_wall_dt(2.0);
        check(runtime.advance_sync_for_test(1.0)==frozen,"0 倍下所有推进请求无效");
        runtime.set_target_rate(rate);
        double clock=27000.0+frozen->sim_time_s;
        PhysicalPace pace{rate};
        auto prior=frozen;
        for (int i=0;i<3;++i) {
            runtime.request_advance_wall_dt(0.025);
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
            Runtime::Snapshot current;
            do {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                current=runtime.poll_snapshot();
            } while (current==prior && std::chrono::steady_clock::now()<deadline);
            worst=std::max(worst,inspect(current));
            check(current->revision>prior->revision && current->sim_time_s>prior->sim_time_s &&
                  current->actual_rate>0.0 && current->target_rate==rate,"后台发布真实已完成物理时间");
            pace.accept(clock,current->sim_time_s-prior->sim_time_s,current->actual_rate);
            check(std::abs(clock-27000.0-current->sim_time_s)<1.e-9,"独立时钟与实际快照同步");
            prior=current;
        }
        runtime.set_paused(true);
        const auto paused=runtime.poll_snapshot();
        runtime.request_advance_wall_dt(0.05);
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        check(runtime.poll_snapshot()==paused,"有在途请求的停钟不允许迟到发布");
        runtime.set_paused(false);
        std::printf("  target=%g accepted_s=%.12g revision=%llu\n",rate,paused->sim_time_s-frozen->sim_time_s,
                    (unsigned long long)paused->revision);
    }
    runtime.stop();
    runtime.stop();

    for (int i=0;i<5;++i) {
        Runtime moving(natural,input,weather,version,4);
        moving.set_center(x,z);
        moving.advance_sync_for_test(0.0);
        const auto first=moving.advance_sync_for_test(0.04);
        // 最后一轮让后台先多算一帧，模拟刚停钟、宿主尚未接收就切站。
        if (i==4) {
            auto ahead=moving.advance_sync_for_test(0.04);
            check(ahead->sim_time_s>first->sim_time_s,"重定位前后台有尚未被宿主接收的进度");
            moving.set_paused(true);
        }
        const auto id2=moving.set_center(x+32.0,z,i==4 ? first : nullptr);
        const auto second=moving.advance_sync_for_test(0.0);
        worst=std::max({worst,inspect(first),inspect(second)});
        check(second->window_id==id2 && second->revision>first->revision &&
              second->sim_time_s==first->sim_time_s && second->grid.west_m-first->grid.west_m==32.0 &&
              first->depth_m[first->index_at(x,z)]==second->depth_m[second->index_at(x,z)],
              "重定位不拨钟，重叠格的动态状态不被天然场覆盖");
        moving.set_paused(false);
        moving.request_advance_wall_dt(0.25);
        if (i%2==0) moving.stop(); // 另两轮由析构直接接手
    }
    std::printf("  relocate_stop=5 max_relative=%.12g negative=0 nonfinite=0 clamped_m3=0\n",worst);
}
} // namespace swe_b1_checks

void test_swe_b1() {
    try { swe_b1_checks::run(); }
    catch (const std::exception &e) { check(false,std::string("swe_b1: ")+e.what()); }
}
