namespace swe_15b_checks {
using namespace swe;
constexpr int side=WetShore::side, count=side*side;
constexpr size_t budget=384ull<<20;

void synthetic() {
    DynamicWaterSnapshot s;
    s.grid={side,side,2.,0.,0.};
    s.bed_y.resize(count);
    s.depth_m.resize(count);
    s.land.assign(count,1);
    std::vector<DynamicBedSample> sites(count);
    for (int i=0;i<count;++i) {
        s.bed_y[i]=.02*(i%side-100);
        if (i%side<=100) s.depth_m[i]=.1-s.bed_y[i];
    }
    const auto h=s.depth_m;
    WetShore slope,barrier,back,paused,dry,next,moved;
    slope.update(s,nullptr,0,sites);
    constexpr int a=128*side+100;
    constexpr int span=int(WetShore::reach_m/WetShore::cell_m);
    double gradient=0;
    bool falling=true;
    for (int i=a;i<a+span;++i) {
        const double change=slope.moisture[i]-slope.moisture[i+1];
        falling &= change>0;
        gradient=std::max(gradient,change);
    }
    check(falling && gradient<.50 && slope.rg[2*(a+span)]==0,"缓坡沿程连续单调衰减并受水平范围限制");
    check(s.depth_m==h && slope.sample(201,257)==1 && slope.sample(203,257)==slope.rg[2*(a+1)]/255. &&
          std::abs(slope.sample(202,257)-.5*(1+slope.sample(203,257)))<1.e-12,"格心及双线性纹理采样，水柱未改");
    // 2 m 脊后是低于水面的干洼。分别用床高、单侧闭面、非陆地截断。
    for (int j=0;j<side;++j) {
        s.bed_y[j*side+102]=.56;
        s.bed_y[j*side+103]=-.5;
    }
    barrier.update(s,nullptr,0,sites);
    check(barrier.moisture[a+1]>0 && barrier.moisture[a+2]==0 && barrier.moisture[a+3]==0,"薄脊背面无串湿");
    for (int j=0;j<side;++j) {
        s.bed_y[j*side+102]=0;
        sites[j*side+102].blocked.west=true;
    }
    barrier.update(s,nullptr,0,sites);
    check(barrier.moisture[a+3]==0,"任一侧封闭共享面均截断");
    for (int j=0;j<side;++j) {
        s.land[j*side+102]=0;
        sites[j*side+102].blocked.west=false;
    }
    barrier.update(s,nullptr,0,sites);
    check(barrier.moisture[a+2]==0 && barrier.moisture[a+3]==0,"空洞不传播");
    std::fill(s.land.begin(),s.land.end(),1);
    std::fill(s.depth_m.begin(),s.depth_m.end(),0.);
    back.update(s,&slope,0,sites);
    paused.update(s,&back,0,sites);
    check(back.receding_cells>0 && paused.moisture==slope.moisture && paused.rg==back.rg &&
          paused.rg[2*a]==slope.rg[2*a] && paused.rg[2*a+1]==0,"退水停钟不风干，雨洼遮罩跟随实时水深");
    dry.update(s,&paused,60,sites);
    next.update(s,&dry,240,sites);
    check(dry.moisture[a]<1 && dry.moisture[a]>next.moisture[a] &&
          std::abs(next.moisture[a]-std::exp(-1.))<1.e-12,"指数风干使用累计物理时间");
    s.grid.west_m=32; s.grid.north_m=-32;
    s.depth_m[side-1]=.004;
    moved.update(s,&next,0,sites);
    check(moved.moisture[a+16*side-16]==next.moisture[a] && moved.moisture[side-1]>0 &&
          moved.moisture[side-1]<1 && moved.moisture[0]==0,"世界坐标继承湿痕，新区薄水即时浸湿");
    s.depth_m.assign(count,0.);
    s.bed_y.assign(count,0.);
    s.depth_m[a]=.08-1.e-6;
    s.depth_m[a+16]=.08+1.e-6;
    barrier.update(s,nullptr,0,sites);
    check(barrier.target[a]==1 && barrier.target[a+16]==1 && barrier.rg[2*a+1]==255 &&
          barrier.moisture[a+span-1]>0 && barrier.moisture[a+span]==0 && barrier.moisture[side-1]==0,"80 mm 无跳变，重建无旧痕");
    std::printf("shore_slope peak=%.8g back=%.12g pause=%.12g t60=%.12g t300=%.12g film=%.9g\n",
                gradient,back.moisture[a],paused.moisture[a],dry.moisture[a],next.moisture[a],moved.moisture[side-1]);

    struct Flat final : DynamicBedSampler {
        uint64_t terrain_version() const override {return 1;}
        DynamicBedSample sample(double,double) const override {return swe_a3_checks::Terrain::land(0.);}
    } flat;
    WaterWorks works;
    works.revision=1; works.bed_version=2; works.next_id=2;
    works.dams.emplace(1,TemporaryDam{205,257,1.5707963267948966,80,2,1,0,8,{}});
    DamBedSampler dam(flat,works);
    s.grid.west_m=s.grid.north_m=0;
    s.natural_bed_y.assign(count,0.);
    WetShore before_dam;
    std::vector<DynamicBedSample> open_sites(count);
    s.bed_y.assign(count,0.);
    s.depth_m.assign(count,0.);
    for (int i=0;i<count;++i) {
        open_sites[i]=flat.sample(2*(i%side)+1,2*(i/side)+1);
        s.depth_m[i]=i%side<=101 ? .1 : 0.;
    }
    before_dam.update(s,nullptr,0,open_sites);
    for (int i=0;i<count;++i) {
        sites[i]=dam.sample(2*(i%side)+1,2*(i/side)+1);
        s.bed_y[i]=sites[i].bed_y;
        s.depth_m[i]=i%side<=101 ? .1 : 0.;
    }
    barrier.update(s,nullptr,0,sites);
    check(s.bed_y[a+2]==1 && barrier.moisture[a+3]==0,"实际临时坝闭闸挡住毛细传播");
    barrier.update(s,&before_dam,0,sites);
    check(barrier.target[a+3]==0 && barrier.moisture[a+3]>0,"闭闸退干保留原有湿痕");
    dry.update(s,&barrier,300,sites);
    check(dry.moisture[a+3]>0 && dry.moisture[a+3]<barrier.moisture[a+3],"闭闸干床湿痕衰减");
    std::printf("shore_dam bed=%.5g downstream=%.5g receding=%.9g t300=%.9g\n",
                s.bed_y[a+2],barrier.target[a+3],barrier.moisture[a+3],dry.moisture[a+3]);
    std::fflush(stdout);
}

// 静态对照通过当前地皮顶点所用的雨湿刷新入口。按相同 2 m 格心比较，
// 使用远观已滤掉高频接触噪声的权重，单列无源哨兵和真实湖盆索引变化。
struct Pixel {
    double x,z,slope,bed,depth,raw,dynamic;
    int row,col,exterior;
    bool missing;
};
struct Pairs {
    int count=0,static_jumps=0,wet_jumps=0;
    double raw=0,wet=0,sum_raw=0,sum_wet=0;
    void add(const Pixel &a,const Pixel &b) {
        ++count;
        const double u=std::abs(a.raw-b.raw),v=std::abs(a.dynamic-b.dynamic);
        raw=std::max(raw,u); wet=std::max(wet,v);
        sum_raw+=u;sum_wet+=v;
        static_jumps+=u>.5;
        wet_jumps+=v>.5;
    }
    void log(const char *mode,const char *kind) const {
        std::printf("pairs %s %s n=%d static_max=%.10g wet_max=%.10g static_mean=%.10g wet_mean=%.10g static_jumps=%d wet_jumps=%d\n",
                    mode,kind,count,raw,wet,sum_raw/std::max(1,count),sum_wet/std::max(1,count),static_jumps,wet_jumps);
    }
};

void scan(const swe_c1_checks::Island &isle,const TiledMacroWater &m,const char *mode) {
    const auto &f=*m.fine();
    const auto &basin=isle.body->lakes.at(18).basin;
    DynamicWaterSnapshot s;
    s.grid=f.grid();
    for (int k=0;k<count;++k) {
        s.depth_m.push_back(f.cells()[k].h);
        s.bed_y.push_back(f.bed()[k].bed_y);
        s.land.push_back(f.bed()[k].holds_water());
    }
    s.natural_bed_y=s.bed_y;
    const auto volume=m.audit().current_m3;
    const auto before=f.cells();
    s.shore.update(s,nullptr,0,f.bed());
    bool same=m.audit().current_m3==volume;
    for (int k=0;k<count;++k) {
        const auto &v=f.cells()[k];
        same &= v.h==before[k].h && v.hu==before[k].hu && v.hv==before[k].hv;
    }
    swe_c2_checks::Check audit;
    audit.scan(m);audit.ownership(m);
    check(same && audit.worst<=1.e-8,"真实 SWE 水柱、动量与全账保持不变");
    constexpr int n=81;
    std::vector<Pixel> pixels(n*n);
    Pairs all,flat,grid,other,edge,missing,east,south,flat_grid,flat_other,flat_east;
    int dry_ridge=0,thin_ridge=0,leaks=0;
    const double section=2*std::floor(isle.body->lakes.at(18).outlet_x/2)+1;
    std::string pixels_log;
    const bool dump=std::getenv("ZHOUZHU_SHORE_PROFILE")!=nullptr;
    for (int j=0;j<n;++j) for (int i=0;i<n;++i) {
        auto &p=pixels[j*n+i];
        p.x=25959.+2*(i-40);p.z=-21039.+2*(j-40);
        const int k=s.index_at(p.x,p.z);
        const auto sf=isle.body->sample_surface(p.x,p.z);
        p.slope=sf.slope_deg;
        p.bed=s.bed_y[k];p.depth=s.depth_m[k];
        p.dynamic=s.shore.sample(p.x,p.z);
        p.missing=!island_body_water_at(*isle.opening,p.x,p.z,sf,sf.ground_y).has_source;
        TerrainRainSite site{1.f,0.f,float(sf.reach_n_m),float(sf.reach_s_m),1,sf.reach_id,sf.ground_y};
        float wetness,puddle,shore;
        island_body_refresh_rain(*isle.opening,site,p.x,p.z,wetness,puddle,shore);
        const double t=std::clamp((double(shore)+.45)/.30,0.,1.);
        p.raw=t*t*(3.-2.*t);
        p.row=std::lround((p.z-basin.north)/basin.step);
        p.col=std::lround((p.x-basin.west)/basin.step);
        p.exterior=p.row>=0 && p.row<basin.rows && p.col>=0 && p.col<basin.cols ?
            basin.exterior.at(size_t(p.row)*basin.cols+p.col) : 1;
        const auto compare=[&](const Pixel &q) {
            all.add(q,p);
            if (j==40 && q.z==p.z) east.add(q,p);
            if (p.x==section && q.x==p.x) south.add(q,p);
            if (p.row!=q.row || p.col!=q.col) grid.add(q,p);
            else other.add(q,p);
            if (p.missing!=q.missing) missing.add(q,p);
            if (p.exterior!=q.exterior) edge.add(q,p);
            // 沿用 1.5A 的台地定义。陡壁处必须允许阻水截断，另保留全域原始统计。
            if (p.slope<=1.5 && q.slope<=1.5) {
                flat.add(q,p);
                if (p.row!=q.row || p.col!=q.col) flat_grid.add(q,p);
                else flat_other.add(q,p);
                if (j==40 && q.z==p.z) flat_east.add(q,p);
            }
        };
        if (i) compare(pixels[j*n+i-1]);
        if (j) compare(pixels[(j-1)*n+i]);
        if (dump) {
            char line[256];
            std::snprintf(line,sizeof(line),"pixel %s %.0f %.0f %.6g %.9f %.10g %d %d %d %d %.9g %.9g %.9g\n",
                          mode,p.x,p.z,p.slope,p.bed,p.depth,p.row,p.col,p.exterior,p.missing,shore,p.raw,p.dynamic);
            pixels_log+=line;
        }
    }
    if (dump) std::fwrite(pixels_log.data(),1,pixels_log.size(),stdout);
    // 对整窗干坡额外查证：在传播半径内即使取最高源水面，也无法润湿的坡面。
    constexpr int radius=int(WetShore::reach_m/WetShore::cell_m);
    for (int j=radius;j<side-radius;++j) for (int i=radius;i<side-radius;++i) {
        const int k=j*side+i;
        // 弛豫后 A0 微量降雨可遍布全域。单列仅自身薄膜、无可传播水源的干坡。
        constexpr double supply=WetShore::film_m*WetShore::cell_m/WetShore::reach_m;
        if (!s.land[k] || s.depth_m[k]>supply) continue;
        double highest=-1.e9;
        for (int dz=-radius;dz<=radius;++dz) for (int dx=-radius;dx<=radius;++dx) {
            const int q=k+dz*side+dx;
            if (dx*dx+dz*dz<=radius*radius && s.depth_m[q]>supply && s.land[q])
                highest=std::max(highest,s.bed_y[q]+s.depth_m[q]);
        }
        if (highest>-1.e9 && s.bed_y[k]>highest+WetShore::lift_m) {
            if (s.depth_m[k]==0) ++dry_ridge;
            else ++thin_ridge;
            const double u=s.depth_m[k]/WetShore::film_m;
            leaks+=std::abs(s.shore.moisture[k]-u*u*(3.-2.*u))>1.e-7 ||
                   (s.depth_m[k]==0 && s.shore.moisture[k]!=0);
        }
    }
    all.log(mode,"all"); flat.log(mode,"flat"); grid.log(mode,"grid"); other.log(mode,"off_grid");
    edge.log(mode,"exterior");missing.log(mode,"sentinel");east.log(mode,"east");south.log(mode,"south");
    flat_grid.log(mode,"flat_grid");flat_other.log(mode,"flat_other");flat_east.log(mode,"flat_east");
    std::printf("shore %s slope=%.6f center=%.9g wet=%d dry_ridge=%d thin_ridge=%d leaks=%d rel=%.12g cpu_ms=%.5f\n",
                mode,pixels[n*n/2].slope,pixels[n*n/2].dynamic,s.shore.wet_cells,dry_ridge,thin_ridge,leaks,audit.worst,s.shore.compute_ms);
    check(leaks==0 && dry_ridge+thin_ridge>0,"超过连通上限的实岛干坡无串湿");
    // 光滑阶跃最大导数 1.5，加一个 R8 量化单位。格线和非格线采用同一平岸上界。
    constexpr double bound=1.5*WetShore::cell_m/WetShore::reach_m+1./255.;
    check(basin.step==16 && flat_grid.static_jumps>0 && flat.static_jumps>0 && flat.wet_jumps==0 &&
          flat_grid.wet<=bound && flat_other.wet<=bound && flat.wet<flat.raw*.5,"台地格界和格内均无陡跳");
    // ZHY1 瞬时湖位与 ZIB1 历日岸线不同，固定掩膜两侧未必都穿过同一条湿带。
    // 仍逐对约束掩膜跳变和最大梯度，平均梯度在覆盖两条岸线的完整平岸上比较。
    check(edge.count>0 && edge.wet<=bound && edge.wet_jumps==0 && flat.sum_wet<flat.sum_raw && missing.static_jumps>0 &&
          missing.wet<=bound && south.wet<=bound && flat_east.wet<=bound &&
          south.wet<south.raw*.5 && flat_east.wet<flat_east.raw*.5,"掩膜换侧、无源边与两个剖面均连续");
    std::fflush(stdout);
}

void bay(const swe_c1_checks::Island &a,const WaterIdentity &id) {
    // 检查包含真正半湿岸带的全窗。停钟休眠、唤醒交接与随后有 A0 输入的活跃期分开计量。
    const std::string path=std::string(ZHOUZHU_SOURCE_DIR)+"/build/island-body-6068-hydro1/game/groups/6068/watershed/";
    GenConfig cfg;
    std::string error;
    if (!parse_gen_config(read_bytes(path+"config.tsv"),cfg,error)) throw std::runtime_error(error);
    const auto wx=read_bytes(path+"weather.bin");
    const auto weather=gen_export::read_watershed_weather(reinterpret_cast<const uint8_t*>(wx.data()),wx.size(),id.node,cfg);
    DynamicWaterRuntime runtime(a.opening,a.input,weather,id.terrain_version);
    runtime.set_steady_cache(true,id.hydro_version);
    const auto [x,z]=swe_c2_checks::station(2);
    runtime.set_center(x,z);
    const auto start=runtime.advance_sync_for_test(0.);
    if (!start || !start->error.empty() || !start->steady_dormant) throw std::runtime_error("bay not dormant");
    WetShore held;
    const auto &s=start->shore;
    std::vector<DynamicBedSample> bed(count);
    for (int i=0;i<count;++i)
        bed[i]=a.bed->sample_cell(s.west+2*(i%side)+1,s.north+2*(i/side)+1,2.);
    held.update(*start,&s,60.,bed);
    check(held.moisture==s.moisture && held.rg==s.rg,"大湖湾恒定水柱的全窗湿岸无自发漂移");
    runtime.wake_steady();
    const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(30);
    auto awake=runtime.poll_snapshot();
    while (awake==start && std::chrono::steady_clock::now()<end) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        awake=runtime.poll_snapshot();
    }
    check(awake && !awake->steady_dormant && awake->sim_time_s==0 && awake->shore.rg==s.rg &&
          awake->shore.moisture==s.moisture,"大湖湾原地唤醒逐格湿痕与淹没通道完全不变");
    const auto live=runtime.advance_sync_for_test(60.);
    if (!live || !live->error.empty() || live->sim_time_s!=60.) throw std::runtime_error("bay advance failed");
    int mixed=0,changed=0,peak=0,near_peak=0;
    double sum=0,dh=0;
    for (int i=0;i<count;++i) {
        const int d=std::abs(int(s.rg[2*i])-live->shore.rg[2*i]);
        mixed+=s.rg[2*i]>0 && s.rg[2*i]<255;
        changed+=d!=0;
        peak=std::max(peak,d);
        sum+=d/255.;
        if (std::hypot(s.west+2*(i%side)+1-x,s.north+2*(i/side)+1-z)<=80.)
            near_peak=std::max(near_peak,d);
        dh=std::max(dh,std::abs(live->depth_m[i]-start->depth_m[i]));
    }
    const auto &b=live->island;
    const double rel=b.residual_m3()/std::max(1.,b.initial_m3+b.hydro_supply_m3+b.rim_outflow_m3);
    std::printf("bay t=%.3f mixed=%d changed=%d peak_r8=%d near_r8=%d mean=%.12g dh=%.12g rel=%.12g\n",
                live->sim_time_s,mixed,changed,peak,near_peak,sum/count,dh,rel);
    check(mixed>0 && dh<.01 && sum/count<1./255. && b.artificial_in_m3==0 && rel<=1.e-8,
          "湖湾真实 A0 续跑一分钟，平均湿润变化不足一个纹理量级");
    runtime.stop();
    const auto bytes=encode_water_state(live->macro.export_state(id,false));
    const auto reload=[&](bool same_session) {
        DynamicWaterRuntime reader(a.opening,a.input,weather,id.terrain_version);
        if (!reader.resume_macro(decode_water_state(bytes,id),id,0.,live->window_id,live->revision,
                                 same_session ? live : nullptr))
            throw std::runtime_error(reader.last_work_error());
        const auto restored=reader.advance_sync_for_test(0.);
        if (!restored || !restored->error.empty()) throw std::runtime_error("bay reload failed");
        return restored;
    };
    const auto same=reload(true),fresh=reload(false);
    check(same->shore.rg==live->shore.rg && same->island.current_m3==live->island.current_m3,
          "同刻原地重载逐格保留湿痕及即时淹没量");
    check(fresh->shore.receding_cells==0 && fresh->shore.target==same->shore.target &&
          fresh->island.current_m3==live->island.current_m3,"新进程无旧痕时从同一恢复水柱直接重建");
}

void real() {
    swe_c1_checks::Island a;
    JobPool pool;
    pool.start(8);
    const auto t=MacroTerrain::island(a.opening,a.input,a.bed->terrain_version());
    TiledMacroWater direct(t,pool,budget);
    direct.activate(25696,-21312);
    scan(a,direct,"direct");
    const auto &h=a.input->identity();
    const auto bytes=a.input->encode();
    const WaterIdentity id{h.seed,h.node,h.island,a.bed->terrain_version(),
        IslandBedSampler::archive_version({reinterpret_cast<const char*>(bytes.data()),bytes.size()}),a.opening->calendar_day};
    SteadyWaterCache cache(192ull<<20);
    auto warm=cache.prepare(t,id,25696,-21312,pool,budget);
    scan(a,*warm,"steady");
    bay(a,id);
}
} // namespace swe_15b_checks

void test_swe_15b() {
    try {
        swe_15b_checks::synthetic();
        swe_15b_checks::real();
    } catch (const std::exception &e) {check(false,std::string("swe_15b: ")+e.what());}
}
