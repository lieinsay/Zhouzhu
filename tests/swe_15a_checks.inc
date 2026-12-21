// 不改既有 opening 入口，两个对照均从相同的分区接管状态、相同的开局历日开始。
namespace swe_15a_checks {
using namespace swe;
using Island=swe_c1_checks::Island;
using Clock=std::chrono::steady_clock;
constexpr size_t MiB=1024*1024;
constexpr size_t budget=384*MiB;

struct Basin final : DynamicBedSampler {
    uint64_t version=1;
    uint64_t terrain_version() const override {return version;}
    DynamicBedSample sample(double x,double z) const override {
        // 两个浅盆之间有一条仅 2 m 宽、横穿缓岸的阻水脊。
        const double r=std::hypot(std::abs(x-512)-24,z-496);
        const double y=std::min(3.0,0.025*r);
        return swe_a3_checks::Terrain::land(x==511 ? 3.0 : y);
    }
};

struct Differences {
    double level=0,depth=0,velocity=0,volume=0;
    void compare(const TiledMacroWater &a,const TiledMacroWater &b) {
        const auto &l=*a.fine(), &r=*b.fine();
        for (size_t i=0;i<l.cells().size();++i) {
            const auto &u=l.cells()[i], &v=r.cells()[i];
            level=std::max(level,std::abs((l.bed()[i].bed_y+u.h)-(r.bed()[i].bed_y+v.h)));
            depth=std::max(depth,std::abs(u.h-v.h));
            velocity=std::max(velocity,std::hypot((u.h?u.hu/u.h:0)-(v.h?v.hu/v.h:0),
                                                  (u.h?u.hv/u.h:0)-(v.h?v.hv/v.h:0)));
        }
        volume=std::max(volume,std::abs(a.audit().current_m3-b.audit().current_m3));
    }
    bool exact() const { return level==0 && depth==0 && velocity==0 && volume==0; }
};

struct Drift {
    std::vector<State> start,previous;
    std::vector<double> peak_by_site;
    double x,z,first,minimum,maximum;
    double peak=0,nearby=0,rate=0,near_rate=0;
    swe_c2_checks::Check check;
    Drift(const TiledMacroWater &m,double px,double pz) :
        start(m.fine()->cells()),previous(start),peak_by_site(start.size()),x(px),z(pz),first(m.audit().fine_current_m3),minimum(first),maximum(first) {}
    void step(const TiledMacroWater &m,double dt) {
        check.scan(m);
        if (!dt) return;
        minimum=std::min(minimum,m.audit().fine_current_m3);
        maximum=std::max(maximum,m.audit().fine_current_m3);
        const auto &g=m.fine()->grid();
        const auto *v=m.fine()->cells().data(),*initial=start.data();
        auto *prior=previous.data();
        auto *local=peak_by_site.data();
        for (int k=0;k<256*256;++k) {
            const double dh=std::abs(v[k].h-initial[k].h);
            const double r=std::abs(v[k].h-prior[k].h)/dt;
            prior[k].h=v[k].h;
            const double rx=g.west_m+2*(k%256)+1-x, rz=g.north_m+2*(k/256)+1-z;
            if (dh>local[k]) local[k]=dh;
            if (dh>peak) peak=dh;
            if (r>rate) rate=r;
            if (rx*rx+rz*rz<=80*80) {
                if (dh>nearby) nearby=dh;
                if (r>near_rate) near_rate=r;
            }
        }
    }
    void run(TiledMacroWater &m,double duration,const std::vector<swe::WaterPoint> &sources={}) {
        const double end=m.audit().elapsed_s+duration;
        while (m.audit().elapsed_s<end) {
            const auto r=m.step(std::min(0.125,end-m.audit().elapsed_s),sources);
            step(m,r.dt);
            if (r.waiting_for_tiles) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        check.ownership(m);
    }
    void log(const char *kind,int id,const TiledMacroWater &m) const {
        const auto &a=m.audit();
        std::printf("drift %s site=%d t=%.3f Hmax=%.12g H80=%.12g rate=%.12g rate80=%.12g V0=%.10f "
                    "V1=%.10f retained=%.10f min=%.10f max=%.10f A0=%.12g rim=%.12g rel=%.12g neg=%llu nan=%llu clamp=%.5g\n",
                    kind,id,a.elapsed_s,peak,nearby,rate,near_rate,first,a.fine_current_m3,a.fine_current_m3/first,
                    minimum/first,maximum/first,a.hydro_supply_m3,a.rim_outflow_m3,check.worst,
                    a.negative_volume_events,a.nan_inf_events,a.clamped_volume_m3);
        std::fflush(stdout);
    }
};

void metrics(int id,const SteadyStats &stats) {
    const auto &r=stats.last;
    std::printf("steady site=%d cold_ms=%.4f hot_ms=%.4f bytes=%zu hits=%llu misses=%llu converged=%d "
                "seconds=%.7f steps=%llu substeps=%llu quiet=%zu drift=%.12g flux_change=%.12g dVdt=%.12g "
                "V0=%.9f V1=%.9f A0=%.10g rel=%.12g\n",id,stats.last_build_ms,stats.last_hit_ms,r.bytes,
                stats.hits,stats.misses,r.converged,r.seconds,r.steps,r.fine_steps,r.quiet_cells,r.max_drift_m_s,
                r.flux_change_m2_s2,r.relative_volume_rate,r.initial_fine_m3,r.final_fine_m3,r.hydro_supply_m3,r.max_residual);
    std::fflush(stdout);
}
void synthetic() {
    JobPool pool,single;
    pool.start(4);
    single.start(1);
    auto bed=std::make_shared<Basin>();
    MacroTerrain t{bed,{},[](double x,double z,const DynamicBedSample &b) {
        const double level=x<512 ? (x<480?0.94:0.8) : 0.0;
        return std::max(0.,level-b.bed_y);
    }};
    WaterIdentity id{1,2,3,1,4,5};
    // 封闭盆内反射只能靠床面天然摩阻衰减。给它更长的弛豫时间，判据维持一致。
    SteadyOptions cfg;
    cfg.max_seconds=1800;
    cfg.max_steps=16000;
    SteadyWaterCache cache(128*MiB,cfg),serial(128*MiB,cfg);
    auto m=cache.prepare(t,id,256,256,pool,budget);
    auto hot=cache.prepare(t,id,256,256,pool,budget);
    metrics(0,cache.stats());
    auto one=serial.prepare(t,id,256,256,single,budget);
    Differences delta;
    delta.compare(*m,*hot);
    delta.compare(*m,*one);
    check(delta.exact() && serial.stats().last.steps==cache.stats().last.steps &&
          m->snapshot().columns().size()==65536,"冷热和单/多线程水柱、速度、库存完全一致");
    check(cache.stats().hits==1 && cache.stats().misses==1 && cache.stats().last.converged && m->dormant(),
          "非平衡浅盆达到物理判据后才可休眠");
    const auto steps=m->audit().steps,sub=m->fine()->audit().steps;
    int idle=0;
    for (int i=0;i<60;++i) idle+=m->step(1).dormant;
    delta.compare(*m,*hot);
    check(idle==60 && steps==m->audit().steps && sub==m->fine()->audit().steps && delta.exact(),"封闭休眠零活跃步");
    check(!m->notify_boundary(0,0) && m->wake() && !m->dormant() && !m->wake(),"显式唤醒仅一次");
    delta.compare(*m,*hot);
    check(delta.exact(),"原地唤醒前后全部细格零跳变");
    std::printf("wake idle=%d macro=%llu fine=%llu H=%.12g h=%.12g v=%.12g volume=%.12g\n",
                idle,steps,sub,delta.level,delta.depth,delta.velocity,delta.volume);
    Drift natural(*m,488,496);
    natural.run(*m,60.0);
    natural.log("synthetic",0,*m);
    check(natural.peak<0.01 && natural.check.worst<1.e-8 && m->read(529,497)->depth_m==0,
          "无源续跑 60 s 低漂移且不穿薄脊");
    check(one->notify_boundary(0.002,0) && one->wake_count()==1,"邻块水头扰动立即唤醒");
    WaterWorks works;
    works.next_id=2; works.revision=1; works.bed_version=2;
    works.dams.emplace(1,TemporaryDam{480,496,1.5707963267948966,112,4,4.0,0,8,{}});
    hot->install(works);
    check(!hot->dormant() && hot->wake_count()==1 && hot->read(481,497)->bed_m==4.0,"筑坝唤醒且按真实坝顶挡水");
    // 抬床时坝顶原有水柱会按重力流向两侧。用同一坝体、无洪峰的对照隔离该瞬态。
    auto closed=cache.prepare(t,id,256,256,pool,budget);
    closed->install(works);
    Drift control(*closed,488,496);
    control.run(*closed,25.0);
    const double dam_side=closed->read(501,497)->depth_m;
    Drift held(*hot,488,496);
    held.run(*hot,25.0,{{463,497,32.}});
    const double blocked=hot->read(501,497)->depth_m-dam_side;
    check(hot->read(473,497)->stage_m>hot->read(501,497)->stage_m && std::abs(blocked)<0.01,
          "休眠区筑坝后同量洪峰留在上游");
    auto forced=cache.prepare(t,id,256,256,pool,budget);
    WaterWorks source;
    source.next_id=2; source.revision=1;
    source.sources.emplace(1,WaterWorkSource{463,497,0,8,8,32,1});
    forced->install(source);
    check(!forced->dormant() && forced->wake_count()==1,"人工源唤醒");
    const double before=forced->read(501,497)->depth_m;
    Drift flood(*forced,488,496);
    flood.run(*forced,25.0);
    const double rise=forced->read(501,497)->depth_m-before;
    check(rise>0.01 && forced->read(529,497)->depth_m==0 && std::abs(forced->audit().artificial_in_m3-800)<1.e-8,
          "洪峰越过格间面到达下游，背谷仍干");
    std::printf("flood rise=%.9g input=%.9f back=%.9g rel=%.12g\n",rise,forced->audit().artificial_in_m3,
                forced->read(529,497)->depth_m,flood.check.worst);
    std::printf("barrier downstream_delta=%.12g upstream=%.12g tail=%.12g rel=%.12g\n",blocked,
                hot->read(473,497)->stage_m,hot->read(501,497)->stage_m,held.check.worst);
    const size_t cost=cache.stats().last.bytes;
    cache.prepare(t,id,1024,1024,pool,budget);
    const size_t cap=std::max(cost,cache.stats().last.bytes);
    cache.set_budget(cap);
    check(cache.stats().bytes<=cap && cache.stats().evictions==1 && cache.stats().entries==1,"预算只淘汰独立天然参考");
    auto alternate=id;
    alternate.opening_day+=1;
    cache.prepare(t,alternate,1024,1024,pool,budget);
    check(!cache.stats().last_hit,"参考历日变化失效");
    ++alternate.hydro_version;
    cache.prepare(t,alternate,1024,1024,pool,budget);
    check(!cache.stats().last_hit && cache.stats().invalidations>0,"水文指纹变化严格失效");
    ++alternate.terrain_version;
    ++bed->version;
    cache.prepare(t,alternate,1024,1024,pool,budget);
    check(!cache.stats().last_hit && cache.stats().invalidations>=2,"地形版本变化失效");
    auto pressure=cache.prepare(t,alternate,1024,1024,pool,budget);
    const auto external=pressure->step(0.125,{{1009,1265,8}});
    check(external.dt>0 && !pressure->dormant() && pressure->wake_count()==1 &&
          pressure->audit().artificial_in_m3==1,"窗外宏观源在接收第一步即唤醒休眠域");
    cache.set_budget(0);
    check(cache.stats().bytes==0 && !cache.stats().entries,"零预算清空缓存");
    std::printf("budget evictions=%llu invalidations=%llu bytes=%zu\n",cache.stats().evictions,
                cache.stats().invalidations,cache.stats().bytes);
    std::fflush(stdout);
}

// 以现场点所在的 2 m 格心为锚，向西 80 m、向东 160 m 作等间距横剖面。
// 无源哨兵只记录在 signed 一栏，绝不用作水面高程或水深。
void transect(const Island &a,double x,double z,const TiledMacroWater &m,const Drift &raw,const Drift &warm) {
    const auto &f=*m.fine();
    const auto &g=f.grid();
    const double z0=2*std::floor(z/2)+1, x0=2*std::ceil(x/2)-1;
    std::printf("profile_columns x z bed slope_deg has_source signed raw_h direct_h settled_h resumed_h settled_y resumed_y\n");
    double previous=0,prior=0,prev_stage=0,prev_h=0;
    double anchor_slope=0,mask_jump=0,max_change=0,max_wet_jump=0;
    double h_raw=0,h_pre=0,h_live=0,last_raw=0,last_pre=0,last_live=0;
    int paired=0,missing=0,wet=0;
    for (int i=-40;i<=80;++i) {
        const double px=x0+2*i;
        const int k=int((z0-g.north_m)/2)*256+int((px-g.west_m)/2);
        const auto sf=a.body->sample_surface(px,z0);
        const auto q=island_body_water_at(*a.opening,px,z0,sf,sf.ground_y);
        const double signed_depth=q.has_source?q.signed_depth:-25.0;
        const double init=raw.start[k].h, pre=warm.start[k].h, live=f.cells()[k].h;
        const double stage=sf.ground_y+pre;
        if (i==0) anchor_slope=sf.slope_deg;
        if (i>-40) {
            if (q.has_source && previous!=-25 && sf.slope_deg<=1.5 && prior<=1.5) mask_jump=std::max(mask_jump,std::abs(signed_depth-previous));
            if (pre>=0.08 && prev_h>=0.08) {
                ++paired;
                max_wet_jump=std::max(max_wet_jump,std::abs(stage-prev_stage));
            }
            // 仅比较台地范围的相邻格。河槽自身床阶单列在剖面里。
            if (sf.slope_deg<=1.5 && prior<=1.5) {
                h_raw=std::max(h_raw,std::abs(q.depth-last_raw));
                h_pre=std::max(h_pre,std::abs(pre-last_pre));
                h_live=std::max(h_live,std::abs(live-last_live));
            }
        }
        if (sf.slope_deg<=1.5) max_change=std::max(max_change,warm.peak_by_site[k]);
        wet+=pre>=0.08;
        missing+=!q.has_source;
        previous=signed_depth; prior=sf.slope_deg; prev_stage=stage; prev_h=pre;
        last_raw=q.depth;last_pre=pre;last_live=live;
        std::printf("profile %.0f %.0f %.9f %.6f %d %.9f %.9f %.9f %.9f %.9f %.9f %.9f\n",px,z0,
                    sf.ground_y,sf.slope_deg,q.has_source,signed_depth,q.depth,init,pre,live,stage,sf.ground_y+live);
    }
    std::printf("transect x=%.0f z=%.0f slope=%.6f signed_jump=%.9g missing=%d wet=%d pairs=%d "
                "raw_step=%.9g pre_step=%.9g live_step=%.9g wet_dH=%.9g plateau_drift=%.9g\n",
                x0,z0,anchor_slope,mask_jump,missing,wet,paired,h_raw,h_pre,h_live,max_wet_jump,max_change);
    // 从玩家点所在的台地另沿真实溢口断面向下切到湿水体。
    const auto &lake=a.body->lakes.at(18);
    const auto &basin=lake.basin;
    const double section_x=2*std::floor(lake.outlet_x/2)+1;
    double mask_peak=0,raw_peak=0,wet_span=0,prior_wet=0,prior_y=0;
    int crossings=0,wet_pairs=0;
    double prior_source_h=0,last_bed=0;
    int last_exterior=-1,changes=0,source_pairs=0,live_pairs=0;
    double calibrated_error=0.;
    double source_jump=0,opening_jump=0,c2_jump=0,last_c2=0,pre_jump=0,end_jump=0;
    double cut_static=0,cut_pre=0,cut_live=0;
    bool continuous=true;
    for (int j=-40;j<=40;++j) {
        const double pz=z0+2*j;
        const auto sf=a.body->sample_surface(section_x,pz);
        const auto q=island_body_water_at(*a.opening,section_x,pz,sf,sf.ground_y);
        // 保留 1.5A 的 C2 对照。用同一张初始库容表重放旧水平投影；
        // 新直启另与全部天然水柱逐点核对，不再把二者当成同一基线。
        const auto *tile=m.tile(swe::TileKey::at(section_x,pz));
        const auto &zone=tile->zones().at(tile->zone_at(section_x,pz));
        const double c2=std::max(0.,zone.storage.level(zone.initial_m3).stage_m-sf.ground_y);
        const int k=int((pz-g.north_m)/2)*256+int((section_x-g.west_m)/2);
        const auto &terrain=m.cache().terrain();
        const double calibrated=terrain.initial_depth(section_x,pz,f.bed()[k]);
        calibrated_error=std::max(calibrated_error,std::abs(raw.start[k].h-calibrated));
        const auto row=std::lround((pz-basin.north)/basin.step);
        const auto col=std::lround((section_x-basin.west)/basin.step);
        const int outside=row>=0 && row<basin.rows && col>=0 && col<basin.cols ?
                basin.exterior.at(size_t(row)*basin.cols+col) : 1;
        const double h=warm.start[k].h,level=sf.ground_y+h;
        if (j>-40 && std::lround((pz-2-basin.north)/basin.step)!=row) {
            ++crossings;
            raw_peak=std::max(raw_peak,std::max(raw.peak_by_site[k],raw.peak_by_site[k-256]));
            mask_peak=std::max(mask_peak,std::max(warm.peak_by_site[k],warm.peak_by_site[k-256]));
        }
        if (h>=0.08 && prior_wet>=0.08) {
            ++wet_pairs;
            wet_span=std::max(wet_span,std::abs(level-prior_y));
        }
        if (j>-40) {
            // 空间样本在弛豫前固定。8 cm 只作原始湿段及绘制覆盖率统计，
            // 对固定湿段的每个相邻面都要求两侧物理水深为正，干断不能被筛走。
            const double dy=sf.ground_y-last_bed;
            const double source=std::abs(dy+q.depth-prior_source_h);
            const double direct=std::abs(dy+raw.start[k].h-raw.start[k-256].h);
            const double pre=std::abs(level-prior_y);
            const double live=std::abs(dy+f.cells()[k].h-f.cells()[k-256].h);
            if (q.depth>=0.08 && prior_source_h>=0.08) {
                ++source_pairs;
                continuous &= h>0 && prior_wet>0 && f.cells()[k].h>0 && f.cells()[k-256].h>0;
                source_jump=std::max(source_jump,source);
                opening_jump=std::max(opening_jump,direct);
                c2_jump=std::max(c2_jump,std::abs(dy+c2-last_c2));
                pre_jump=std::max(pre_jump,pre);
                end_jump=std::max(end_jump,live);
            }
            if (f.cells()[k].h>=0.08 && f.cells()[k-256].h>=0.08) ++live_pairs;
            if (outside!=last_exterior) {
                ++changes;
                cut_static=std::max(cut_static,source);
                cut_pre=std::max(cut_pre,pre);
                cut_live=std::max(cut_live,live);
            }
        }
        last_bed=sf.ground_y;
        last_c2=c2;
        prior_source_h=q.depth;
        last_exterior=outside;
        prior_wet=h;
        prior_y=level;
        std::printf("outlet %.0f %.0f %.9f %.6f %d %.9f %.9f %.9f %.9f %.9f %.9f %.9f %d %ld %.9g %.9g\n",
                    section_x,pz,sf.ground_y,sf.slope_deg,q.has_source,q.has_source?q.signed_depth:-25.,
                    q.depth,raw.start[k].h,h,f.cells()[k].h,level,sf.ground_y+f.cells()[k].h,
                    outside,row,raw.peak_by_site[k],warm.peak_by_site[k]);
    }
    std::printf("edges x=%.0f step=%.3f count=%d raw_peak=%.9g warm_peak=%.9g wet_pairs=%d wet_dH=%.9g\n",
                section_x,basin.step,crossings,raw_peak,mask_peak,wet_pairs,wet_span);
    std::printf("mask changes=%d static=%.10g prepared=%.10g resumed=%.10g source_pairs=%d draw_pairs=%d "
                "resumed_pairs=%d continuous=%d raw=%.10g direct=%.10g pre=%.10g end=%.10g\n",
                changes,cut_static,cut_pre,cut_live,source_pairs,wet_pairs,live_pairs,continuous,
                source_jump,opening_jump,pre_jump,end_jump);
    check(basin.step==16 && crossings>0 && mask_peak<raw_peak && changes>0 &&
          cut_pre<cut_static && cut_live<cut_static,"16 m 网格边和真实掩膜换侧处的瞬态与水位阶差减小");
    std::printf("C2 horizontal projection dH=%.12g natural opening dH=%.12g\n",c2_jump,opening_jump);
    check(calibrated_error==0. && opening_jump<c2_jump && source_jump<c2_jump,"逐柱恢复标定初场，原生与标定水面阶差均小于水平投影");
    check(source_pairs>0 && continuous && pre_jump<c2_jump && end_jump<c2_jump,
          "固定湿段全部相邻格有水，预热后和续跑后最大水位差均低于 C2 直启");
    std::fflush(stdout);
    check(anchor_slope>0.8 && anchor_slope<1.0 && missing>0 && max_change<0.01 && h_pre<0.01 && h_live<0.01,
          "原位缓坡 2 m 台地续跑不出现湿面阈值量级的突降");
}

void real() {
    Island a;
    JobPool pool;
    pool.start(8);
    const auto t=MacroTerrain::island(a.opening,a.input,a.bed->terrain_version());
    const auto &h=a.input->identity();
    const auto bytes=a.input->encode();
    const WaterIdentity id{h.seed,h.node,h.island,a.bed->terrain_version(),
        IslandBedSampler::archive_version({reinterpret_cast<const char*>(bytes.data()),bytes.size()}),a.opening->calendar_day};
    SteadyWaterCache cache(192*MiB);
    for (int site:{18,1,2}) {
        const auto [x,z]=site==18 ? std::pair<double,double>{25960,-21040} : swe_c2_checks::station(site);
        const double west=std::round(x/32)*32-256,north=std::round(z/32)*32-256;
        std::printf("station site=%d x=%.6f z=%.6f west=%.0f north=%.0f day=%.8f\n",site,x,z,west,north,id.opening_day);
        TiledMacroWater direct(t,pool,budget);
        direct.activate(west,north);
        Drift raw(direct,x,z);
        raw.run(direct,60.0);
        raw.log("direct",site,direct);
        auto cold=cache.prepare(t,id,west,north,pool,budget);
        auto hot=cache.prepare(t,id,west,north,pool,budget);
        metrics(site,cache.stats());
        check(cache.stats().last_hit && cache.stats().bytes<=cache.stats().budget_bytes && hot->audit().elapsed_s==0 &&
              hot->fine()->audit().elapsed_s==0 && cold->dormant()==cache.stats().last.converged,
              "实岛热命中不拨钟，有界弛豫没有误判休眠");
        Differences jump;
        const bool wake=hot->wake();
        jump.compare(*cold,*hot);
        check(wake==cache.stats().last.converged && jump.exact(),"实岛冷热帧、原地唤醒水柱动量与库存逐项相等");
        std::printf("handoff site=%d dormant=%d H=%.12g h=%.12g v=%.12g volume=%.12g cached=%zu\n",
                    site,wake,jump.level,jump.depth,jump.velocity,jump.volume,cache.stats().bytes);
        Drift warm(*hot,x,z);
        const double supply=hot->fine_hydro_supply();
        warm.run(*hot,60.0);
        warm.log("resumed",site,*hot);
        check(hot->fine_hydro_supply()>supply && std::abs(hot->fine_hydro_supply()-supply-direct.fine_hydro_supply())<1.e-8 &&
              !hot->audit().artificial_in_m3 && warm.minimum/warm.first>0.90,"同钟同一份天然输入且库存无虚假流空");
        check(warm.peak<raw.peak && warm.rate<raw.rate,"三站无人工源续跑的整窗漂移与峰值变化率均较直启下降");
        if (site==18) {
            transect(a,x,z,*hot,raw,warm);
            check(warm.nearby<raw.nearby && warm.near_rate<raw.near_rate,"溢口 80 m 内水位与峰值变化率同步降低");
        }
    }
}
} // namespace swe_15a_checks

void test_swe_15a() {
    try {
        bool documented=false;
        for (const auto &entry:dev_manual()) for (const auto &line:entry.lines)
            documented|=line.find("--hydro-steady")!=std::string::npos;
        check(documented,"说明天然稳态缓存的显式启用方式");
        swe_15a_checks::synthetic();
        swe_15a_checks::real();
    } catch (const std::exception &e) {check(false,std::string("swe_15a: ")+e.what());}
}
