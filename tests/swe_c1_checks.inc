namespace swe_c1_checks {
namespace isl = skyisle::island;
using namespace swe;

struct Island {
    std::string zib;
    std::shared_ptr<const isl::IslandBody3D> body;
    std::shared_ptr<const isl::HydroInput> input;
    std::shared_ptr<const IslandBodySnapshot> opening;
    std::shared_ptr<const IslandBedSampler> bed;

    explicit Island(const char *package="hydro1") {
        const std::string path=std::string(ZHOUZHU_SOURCE_DIR)+"/build/island-body-6068-"+package+"/game/groups/6068/watershed/";
        zib=read_bytes(path+"island-1.zib");
        const auto wx=read_bytes(path+"weather.bin"), raw=read_bytes(path+"island-1.hydro");
        GenConfig cfg;
        std::string error;
        if (!parse_gen_config(read_bytes(path+"config.tsv"),cfg,error)) throw std::runtime_error(error);
        const isl::HydroIdentity id{42,6068,1,cfg.island_sha1,85,27000.0};
        input=std::make_shared<const isl::HydroInput>(gen_export::read_island_hydro(id,zib,wx,raw,&body));
        const auto weather=gen_export::read_watershed_weather(reinterpret_cast<const uint8_t*>(wx.data()),wx.size(),id.node,cfg);
        opening=solve_island_body_snapshot(body,weather,id.start_day+id.start_seconds/input->day_seconds);
        bed=std::make_shared<const IslandBedSampler>(body,IslandBedSampler::archive_version(zib));
    }
};

using Key = swe::TileKey;
constexpr double span = 512.0, dx = 2.0;
const auto sides = {Side::west,Side::east,Side::north,Side::south};

struct Selection {
    const isl::ContinuousReach *inlet = nullptr, *rim = nullptr;
    const isl::ContinuousLake *outlet = nullptr;
    std::map<std::string,Grid> samples;
    size_t touching = 0;

    explicit Selection(const isl::IslandBody3D &b) {
        // 与 swe_bench 的 mouth/select_blocks 同口径，探针只用于选块和外推。
        for (auto &r : b.reaches) if (!r.stations.empty()) {
            const auto stronger = [&](const auto *p) {
                return !p || r.stations.back().q_mean_m3s > p->stations.back().q_mean_m3s;
            };
            if (r.into_lake >= 0 && stronger(inlet)) inlet = &r;
            if (r.is_main_stem && r.down_reach < 0 && r.into_lake < 0 && r.into_cavity < 0 && stronger(rim)) rim=&r;
        }
        for (const auto &l : b.lakes) if (l.out_reach >= 0 && (!outlet || l.mean_inflow_m3s > outlet->mean_inflow_m3s))
            outlet = &l;
        if (!inlet || !rim || !outlet) throw std::runtime_error("missing channel topology");
        auto center = [](double x, double z) {
            return Grid{16,16,32.0,dx*std::floor(x/dx)-span/2,dx*std::floor(z/dx)-span/2};
        };
        const auto &mouth=inlet->stations.back();
        samples["inlet"]=center(mouth.x,mouth.z);
        samples["outlet"]=center(outlet->outlet_x,outlet->outlet_z);
        double low=std::numeric_limits<double>::infinity();
        int imbalance=65;
        const auto first=Key::at(b.x0_m,b.z0_m);
        const double east=b.x0_m+(b.cols-1)*b.spacing_m,south=b.z0_m+(b.rows-1)*b.spacing_m;
        for (int j=first.tz; j*span<south; ++j) for (int i=first.tx; i*span<east; ++i) {
            int count=0;
            bool feature=false;
            double slopes=0.0;
            for (int r=0; r<8; ++r) for (int c=0; c<8; ++c) {
                const auto sf=b.sample_surface(i*span+(c+0.5)*64,j*span+(r+0.5)*64);
                if (!sf.land) continue;
                ++count;
                slopes+=sf.slope_deg*sf.slope_deg;
                feature |= sf.reach_id>=0 || sf.lake_id>=0 || sf.zone!=0;
            }
            if (!count) continue;
            ++touching;
            if (count==64 && !feature && slopes<low) {
                low=slopes;
                samples["upland"]={16,16,32.0,i*span,j*span};
            }
            if (count<64 && std::abs(count-32)<imbalance) {
                imbalance=std::abs(count-32);
                samples["coast"]={16,16,32.0,i*span,j*span};
            }
        }
        std::printf("selection 64m probes land_tiles=%zu upland_min_rms=%.6f coast_imbalance=%d "
                    "strongest_into_lake=%d Qmean=%.4f lake=%d greatest_lake_inflow=%d strongest_rim=%d\n",
                    touching,std::sqrt(low/64),imbalance,inlet->id,mouth.q_mean_m3s,inlet->into_lake,outlet->id,rim->id);
        check(touching==2823 && samples.size()==4,"同 A4 的全岛有陆探针块及四类样本");
    }
};


// 反过来遍历 2 m 有效足迹，将面积寄存到对应的 A0 母格，再逐格调用 integrate_cell。
// 与生产路径按分区累计当量面积、整段只调用一次 integrate 相互独立。
struct AreaAudit {
    const isl::HydroInput &input;
    std::map<uint32_t,double> coverage;
    double area=0.0;
    void add(const MacroTile &tile) {
        const auto &g=input.grid();
        const double d=g.spacing_m;
        for (int j=0; j<256; ++j) for (int i=0; i<256; ++i) {
            const double x=tile.grid().west_m+2*i,z=tile.grid().north_m+2*j;
            if (tile.zone_at(x+1,z+1)<0) continue;
            const int iz=int(std::floor((z-g.z0_m)/d+0.5)),ix=int(std::floor((x-g.x0_m)/d+0.5));
            for (int r=iz; r<=iz+1; ++r) for (int c=ix; c<=ix+1; ++c) {
                if (c<0 || r<0 || c>=g.cols || r>=g.rows) continue;
                const double x0=g.x0_m+(c-0.5)*d,z0=g.z0_m+(r-0.5)*d;
                const double w=std::min(x+2,x0+d)-std::max(x,x0),h=std::min(z+2,z0+d)-std::max(z,z0);
                if (w>0 && h>0) coverage[r*g.cols+c]+=w*h;
            }
        }
        area+=tile.supply_area_m2();
    }
    double supply(double duration) const {
        const auto &id=input.identity();
        const double t0=id.start_day*input.day_seconds+id.start_seconds;
        double total=0.0,covered=0.0;
        for (size_t i=0;i<input.cells().size();++i) {
            const auto &cell=input.cells()[i];
            auto it=coverage.find(cell.grid);
            if (it==coverage.end()) continue;
            if (it->second>cell.area_m2+1.e-6) throw std::runtime_error("overlapping A0 footprint");
            covered+=it->second;
            total+=input.integrate_cell(i,t0,t0+duration).supply_m3()*(it->second/cell.area_m2);
        }
        check(covered>0 && std::abs(covered-area)<1.e-6,"独立逐格复核有效面积，控制格无重叠");
        return total;
    }
};
void memory(const Island &a,const Selection &selection) {
    for (const auto &sample : selection.samples) {
        const auto &g=sample.second;
        MacroTerrain cold{std::make_shared<IslandBedSampler>(a.zib,6068,1)};
        const MacroTile tile(cold,g);
        const HydraulicTable reference(*a.bed,g);
        const TileMemory m=tile.memory();
        const auto key=Key::at(g.west_m+span/2,g.north_m+span/2);
        const auto aligned=MacroTile(MacroTerrain::island(a.opening,a.input,a.bed->terrain_version()),key);
        AreaAudit coverage{*a.input};
        coverage.add(aligned);
        const auto t0=a.opening->calendar_day*a.input->day_seconds;
        const auto q=a.input->integrate(t0,t0+60.0);
        const double actual=coverage.supply(60.0);
        double integrated=0.0;
        for (const auto &zone:aligned.zones()) integrated+=zone.effective_m2*q.runoff_m3()/a.input->area().effective_m2+
            zone.lake_m2*q.rain_mm*0.001;
        check(actual>0 && std::abs(actual-integrated)<1.e-9,"分区产流权重与控制格交集一致，海岸无回灌");
        bool identical=reference.zones().size()==tile.zones().size();
        for (size_t i=0; i<reference.zones().size() && identical; ++i) {
            const auto &old=reference.zones()[i].storage;
            const auto &curve=tile.zones()[i].storage;
            for (const auto &p:old.levels()) {
                const auto h=curve.level(p.volume);
                identical &= h.stage_m==p.y && h.surface_m2==p.area && curve.volume(p.y)==p.volume;
            }
        }
        for (int i=0; i<256*256; ++i) {
            const int zone=tile.zone_at(g.west_m+2*(i%256)+1,g.north_m+2*(i/256)+1);
            identical &= zone==reference.sites()[i].zone;
        }
        std::printf("memory %s at=(%.0f,%.0f) A4_B=%zu C1_B=%zu curves=%zu links=%zu edges=%zu index=%zu "
                    "island_GiB=%.6f aligned=(%d,%d) aligned_B=%zu initial_m3=%.9f sites=%zu zones=%zu\n",
                    sample.first.c_str(),g.west_m,g.north_m,reference.resident_bytes(),tile.resident_bytes(),
                    m.curves,m.links,m.edges,m.index,m.total()*selection.touching/1073741824.0,
                    key.tx,key.tz,aligned.resident_bytes(),aligned.initial_m3(),tile.stats().sampled_sites,tile.zones().size());
        check(identical && tile.stats().sampled_sites==65536,"实床全部格心分区和双精度库容拐点同整表");
        check(std::max(tile.resident_bytes(),aligned.resident_bytes())<=1572864,"同窗冷表和对齐后含天然库存的分块均不超过 1.5 MiB");
    }
    std::fflush(stdout);
}

constexpr size_t budget = 128ull<<20;

struct AuditScan {
    double worst = 0.0, worst_abs = 0.0;
    uint64_t steps = 0;

    void inspect(const TiledMacroWater &m) {
        const auto &a=m.audit();
        const double scale=std::max(1.0,a.initial_m3+a.hydro_supply_m3+a.artificial_in_m3+a.pumped_m3+a.rim_outflow_m3);
        worst=std::max(worst,a.residual_m3()/scale);
        worst_abs=std::max(worst_abs,a.residual_m3());
        if (a.negative_volume_events || a.nan_inf_events || a.clamped_volume_m3!=0 || !(a.current_m3>=0.0) ||
                !std::isfinite(a.current_m3) || !(a.residual_m3()<=scale*1.e-8)) throw std::runtime_error("C1 audit failure");
        steps=a.steps;
    }
    void report(const char *name,const TiledMacroWater &m) {
        inspect(m);
        const auto &a=m.audit();
        double inventory=0.0, error=0.0, initial=0.0, init_error=0.0;
        for (auto k : m.loaded()) {
            const auto &tile=*m.tile(k);
            accumulate_volume(initial,init_error,tile.initial_m3());
            for (int j=0; j<int(tile.zones().size()); ++j) {
                const double volume=m.volume(k,j);
                if (!(std::isfinite(volume) && volume>=0)) throw std::runtime_error("invalid zone");
                accumulate_volume(inventory,error,volume);
            }
        }
        check(std::abs(inventory-a.current_m3)<=1.e-12*std::max(1.0,inventory) &&
              std::abs(initial-a.initial_m3)<=1.e-12*std::max(1.0,initial) && a.initial_m3==a.loaded_initial_m3,
              "独立重扫全部已载块的初始与演化库存");
        std::printf("audit %s steps=%llu waits=%llu tiles=%zu t=%.8f loaded_initial=%.12f hydro=%.12f "
                    "artificial=%.12f pumped=%.12f rim=%.12f current=%.12f max_abs=%.9g rel=%.9g neg=%llu nan=%llu clamp=%.9g\n",
                    name,a.steps,a.waiting_steps,m.loaded().size(),a.elapsed_s,a.initial_m3,a.hydro_supply_m3,
                    a.artificial_in_m3,a.pumped_m3,a.rim_outflow_m3,a.current_m3,worst_abs,worst,
                    a.negative_volume_events,a.nan_inf_events,a.clamped_volume_m3);
        std::fflush(stdout);
    }
};

struct Box : DynamicBedSampler {
    uint64_t terrain_version() const override { return 7; }
    DynamicBedSample sample(double x,double z) const override { return sample_cell(x,z,dx); }
    virtual double height(double x,double z) const { return 0.1*std::sin(x/37.0)*std::cos(z/23.0); }
    DynamicBedSample sample_cell(double x,double z,double) const override {
        auto b=swe_a3_checks::Terrain::land(height(x,z));
        b.blocked={x<=1.0,x>=1023.0,z<=1.0,z>=1023.0};
        return b;
    }
};

void still_lake() {
    auto bed=std::make_shared<Box>();
    auto initial=[](double,double,const DynamicBedSample &b) { return 2.0-b.bed_y; };
    JobPool pool;
    pool.start(2);
    TiledMacroWater m({bed,{},initial},pool,budget);
    for (Key k : {Key{1,1},Key{0,1},Key{0,0},Key{1,0}}) m.load(k);
    MacroWater single(HydraulicTable(*bed,Grid{32,32,32.0}),2.0);
    const auto &t=single.table();
    bool equal=true;
    size_t shared=0, bands=0;
    for (bool x : {false,true}) for (int i=0; i<2; ++i) {
        const auto &l=*m.tile(x ? Key{0,i} : Key{i,0}), &r=*m.tile(x ? Key{1,i} : Key{i,1});
        for (const auto &e : l.stitch(r,x)) {
            const auto &band=e.profile.bands().front();
            const int a=t.site_at(l.grid().west_m+2*(band.a%256)+1,l.grid().north_m+2*(band.a/256)+1);
            const int b=a+(x ? 1 : t.width());
            const auto it=std::find_if(t.links().begin(),t.links().end(),[&](const HydraulicLink &other) {
                return other.a==t.sites()[a].zone && other.b==t.sites()[b].zone && other.along_x==x;
            });
            if (it==t.links().end() || it->profile.bands().size()!=e.profile.bands().size())
                throw std::runtime_error("lost shared face");
            ++shared;
            for (size_t j=0; j<it->profile.bands().size(); ++j) {
                const auto &u=it->profile.bands()[j], &v=e.profile.bands()[j];
                equal &= u.sill_m==v.sill_m && u.width_m==v.width_m && u.step_m==v.step_m && u.n_squared==v.n_squared;
                ++bands;
            }
        }
    }
    check(equal && bands==4*256,"四条共享边逐条带控制槛、底质、床阶和宽度精确等价");
    double drift=0.0,speed=0.0,difference=0.0;
    AuditScan audit;
    while (m.audit().elapsed_s<600.0) {
        const double target=600.0-m.audit().elapsed_s;
        const double dt=single.step(target);
        auto step=m.step(dt);
        if (step.waiting_for_tiles) throw std::runtime_error("closed lake requested outside blocks");
        if (std::abs(dt-step.dt)>1.e-9) throw std::runtime_error("inconsistent CFL");
        audit.inspect(m);
        for (int j=0; j<32; ++j) for (int i=0; i<32; ++i) {
            const double x=i*32+16,z=j*32+16;
            const auto v=m.read(x,z).value();
            const int zone=t.sites()[t.site_at(x,z)].zone;
            const double reference=t.zones()[zone].storage.stage(single.volumes()[zone]);
            drift=std::max(drift,std::abs(v.stage_m-2.0));
            difference=std::max(difference,std::abs(v.stage_m-reference));
            speed=std::max(speed,std::hypot(v.vx_m_s,v.vz_m_s));
        }
    }
    std::printf("lake600 shared=%zu bands=%zu drift_mm=%.12g vmax=%.12g difference_m=%.12g\n",shared,bands,drift*1000,speed,difference);
    check(drift<=1.e-5 && difference<=1.e-10 && speed<=1.e-5 && m.interfaces().empty() &&
            !m.owned_by_fine({0,0},0),"起伏静湖 600 s 全部宏观格逐步对照、精细所有权为空");
    audit.report("lake600",m);
    // 在四块交点一侧施加点源，验证非静止时共享面不会重复分水。
    double moving=0.0;
    for (int pass=0;pass<60;++pass) {
        const std::vector<swe::WaterPoint> src{{511,511,pass<20 ? 50.0 : 0.0}};
        const double dt=m.step(0.1,src).dt;
        const double other=single.step(0.1,src);
        if (std::abs(dt-other)>1.e-10) throw std::runtime_error("cross-tile CFL mismatch");
        audit.inspect(m);
        // 对照大表保留显式传播，V2 的连通库取整个湿盆的唯一等势根。
        // 全部柱保持淹没，库容导数恒为实际湖面积。
        const auto &vs=single.volumes();
        double total=0.,err=0.;
        for (auto v:vs) accumulate_volume(total,err,v);
        const double expected=2.+(total-m.audit().initial_m3)/(1024.*1024.);
        for (int z=433;z<600;z+=32) for (int x=433;x<600;x+=32) {
            moving=std::max(moving,std::abs(m.read(x,z)->stage_m-expected));
        }
    }
    std::printf("moving_max_difference_m=%.12g\n",moving);
    check(moving<1.e-9 && m.read(529,529)->stage_m>2.0,"四块交点非稳态过流与大表对照");
    audit.report("moving",m);
}

struct Divide : Box {
    double ridge;
    explicit Divide(double x) : ridge(x) {}
    double height(double x,double z) const override {
        if (z>=128 || x<384 || x>=640) return 12;
        if (std::abs(x-ridge)<1) return z>=60 && z<68 ? 2 : 8;
        if (std::abs(x-607)<1) return -0.5;
        return 0.0;
    }
    DynamicBedSample sample_cell(double x,double z,double d) const override {
        auto b=Box::sample_cell(x,z,d);
        b.blocked.south=z>=511;
        if (x==607 && z<128) b.channel=BedChannel{BedChannel::Axis::z,607.0,1.0,0.5};
        return b;
    }
    bool uniform_patch(double x,double z,double d,DynamicBedSample &b) const override {
        // 只在整个足迹远离试验场边界、两侧坡脚、薄脊和 1 m 槽时给出证明。
        const double half=d/2;
        if (x-half<=0 || x+half>=1024 || z-half<=0 || z+half>=512 ||
            std::abs(z-128)<=half || std::abs(x-ridge)<half+1 || std::abs(x-607)<half+1 ||
            std::abs(x-384)<=half || std::abs(x-640)<=half) return false;
        b=sample_cell(x,z,d);
        return true;
    }
};

void divide(double ridge) {
    JobPool pool;
    pool.start(2);
    auto bed=std::make_shared<Divide>(ridge);
    TiledMacroWater m({bed,{},[ridge](double x,double,const DynamicBedSample &b) {
        return x<ridge ? std::max(0.0,1.0-b.bed_y) : 0.0;
    }},pool,budget);
    m.load({0,0});
    m.load({1,0});
    const auto &b=*m.tile({1,0});
    const auto &l=*m.tile({0,0});
    const auto sampled=b.stats().sampled_sites+l.stats().sampled_sites;
    const auto sparse=b.stats().uniform_patches+l.stats().uniform_patches;
    const auto slot=m.read(607,65).value();
    check(sparse>0 && sampled>0 && sampled<2*65536 && slot.bed_m==-0.5 &&
          m.read(ridge,65)->bed_m==2.0 && m.read(ridge,39)->bed_m==8.0 &&
          b.zones()[slot.zone].storage.level(0.0).surface_m2==32.0,"均匀斑块稀采，薄脊、新鞍和 1 m 窄槽均保真");
    std::set<int> behind;
    for (double z=1; z<128; z+=dx) for (double x=ridge+dx; x<640; x+=dx) behind.insert(b.zone_at(x,z));
    auto back=[&] {
        double v=0.0;
        for (int i:behind) v+=m.volume({1,0},i);
        return v;
    };
    AuditScan audit;
    double before=0.0, overtopped=0.0, first=0.0, head=0.0, maximum=0.0;
    while (m.audit().elapsed_s<180.0) {
        const double h=std::max(m.read(ridge-2,63)->stage_m,m.read(ridge-2,65)->stage_m);
        maximum=std::max(maximum,h);
        const auto r=m.step(std::min(0.5,180.0-m.audit().elapsed_s),{},{{384,0,480,128,256}});
        if (r.waiting_for_tiles) throw std::runtime_error("unexpected divide escape");
        audit.inspect(m);
        if (!overtopped && h>2.0) overtopped=m.audit().elapsed_s-r.dt;
        if (!overtopped) before=std::max(before,back());
        if (!first && back()>0) { first=m.audit().elapsed_s; head=h; }
    }
    std::printf("saddle x=%.1f samples=%zu sparse=%zu before=%.15g crest=2.0 over=%.8f first=%.8f "
                "upstream_stage=%.8f max_stage=%.8f back=%.8f\n",ridge,sampled,sparse,before,overtopped,first,head,maximum,back());
    check(before==0.0 && overtopped>0 && first>overtopped && head>2.0 && maximum<8.0 && back()>0.0,
          "薄脊越顶前后谷增量严格为零，越过唯一低鞍后形成新分流");
    audit.report(ridge<512 ? "seam_saddle" : "internal_saddle",m);
}

struct Delayed : Box {
    mutable std::atomic_int entered{0}, running{0}, peak{0}, sites{0};
    mutable std::atomic_bool release{false};
    double height(double,double) const override { return 0.0; }
    bool uniform_patch(double x,double z,double d,DynamicBedSample &) const override {
        if (x>512 && d==32 && std::fmod(x,512)==16 && z==16) {
            int count=++running;
            int seen=peak.load();
            while (seen<count && !peak.compare_exchange_weak(seen,count)) {}
            ++entered;
            const auto end=std::chrono::steady_clock::now()+std::chrono::milliseconds(300);
            while (!release && std::chrono::steady_clock::now()<end)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            --running;
        }
        return false;
    }
    DynamicBedSample sample_cell(double x,double z,double d) const override {
        if (x>513) ++sites;
        auto b=Box::sample_cell(x,z,d);
        b.blocked.south=z>=511;
        return b;
    }
};

template<class Ready>
void wait_until(Ready ready) {
    const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while (!ready()) {
        if (std::chrono::steady_clock::now()>end) throw std::runtime_error("C1 preparation timeout");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void schedule() {
    JobPool jobs;
    jobs.start(4);
    auto bed=std::make_shared<Delayed>();
    {
        MacroTileCache cache({bed},jobs,budget);
        check(cache.request({1,0}) && cache.request({2,0}) && !cache.request({3,0}),"第三个异步建块不入池");
        wait_until([&]{return bed->entered==2;});
        cache.cancel_pending();
        const auto &s=cache.stats();
        std::printf("cancel peak=%d pending_peak=%zu submitted=%llu cancelled=%llu sampled=%d running=%zu\n",
                    bed->peak.load(),s.peak_pending,s.submitted,s.cancelled,bed->sites.load(),jobs.running_count());
        check(bed->peak==2 && s.cancelled==2 && s.peak_pending==2 && cache.pending()==0 && cache.size()==0 &&
              bed->sites<=2*256 && !jobs.running_count() && !jobs.queued_count(JobKind::MACRO_TILE),
              "两个在途建表任务在首个 32 m 区段后协作退出并清空结果");
    }
    bed=std::make_shared<Delayed>();
    auto initial=[](double x,double z,const DynamicBedSample &) {
        return x>=448 && x<480 && z>=224 && z<256 ? 1.0 : 0.0;
    };
    TiledMacroWater m({bed,{},initial},jobs,budget,20.0,1);
    m.load({0,0});
    AuditScan audit;
    const auto start=m.read(464,240).value();
    check(start.vx_m_s==0 && start.vz_m_s==0 && m.read(496,240)->depth_m==0.0,"初始零流速、相邻块边尚干");
    const auto pre=m.step(0.25);
    audit.inspect(m);
    check(pre.dt==0.25 && !pre.waiting_for_tiles && m.cache().stats().submitted==1 && m.cache().pending()==1,
          "静止 1 m 水柱的重力波前瞻覆盖 48 m，触边前提交下游块");
    wait_until([&]{return bed->entered==1;});
    const auto before=m.audit();
    const auto stopped=m.step(10.0,{{464,240,20.0}});
    audit.inspect(m);
    check(stopped.waiting_for_tiles && stopped.dt==0.0 && stopped.missing==std::vector<Key>{{1,0}} &&
          m.audit().current_m3==before.current_m3 && m.audit().elapsed_s==before.elapsed_s &&
          m.audit().artificial_in_m3==0.0 && m.audit().rim_outflow_m3==0.0 && !m.read(520,240),
          "未就绪陆地暂停且点源不结算，不作空气墙或开放边");
    bed->release=true;
    wait_until([&] {
        auto step=m.step(0.25);
        audit.inspect(m);
        return step.dt>0.0;
    });
    const auto h=m.read(528,240)->depth_m;
    check(h>0 && m.audit().elapsed_s==0.5 && m.audit().rim_outflow_m3==0 && m.cache().stats().completed==1,
          "拼接后首步自动跨界且没有外排");
    const double resumed=m.audit().elapsed_s;
    while (m.audit().elapsed_s<12.0) {
        if (m.step(0.25).waiting_for_tiles) throw std::runtime_error("repeated wait after stitch");
        audit.inspect(m);
    }
    const double later=m.read(528,240)->depth_m;
    check(later>h && later>0.001,"跨界流动持续进入下游，水量增长超过毫米水柱");
    const auto stored=m.audit().current_m3;
    m.set_budget(1);
    m.load({1,0});
    check(m.cache().stats().pressure && m.cache().stats().evictions==0 && m.audit().current_m3==stored &&
            m.read(528,240)->depth_m==later,"含水演化块超过预算仍完整保留并明确报告");
    std::printf("prefetch v=0 wave_range=%.6f distance=48 submitted=%llu missing=(%d,%d) stopped_dt=%.4f "
                "resumed_t=%.4f next_depth=%.12g after12=%.12g budget=1 pressure=%d resident=%zu\n",
                20*std::sqrt(9.81),m.cache().stats().submitted,stopped.missing.at(0).tx,stopped.missing.at(0).tz,
                stopped.dt,resumed,h,later,m.cache().stats().pressure,m.cache().stats().resident_bytes);
    audit.report("delayed",m);

    MacroTileCache cache({bed,{},initial},jobs,budget);
    cache.request({0,0});
    cache.request({1,0});
    wait_until([&]{cache.poll(); return !cache.pending();});
    const auto wet=cache.find({0,0})->resident_bytes();
    cache.set_budget(wet);
    check(cache.find({0,0}) && !cache.find({1,0}) && cache.stats().evictions==1 &&
          cache.stats().resident_bytes==wet,"在相同预算下只淘汰无水预备表");
    cache.set_budget(0);
    check(cache.stats().pressure && cache.find({0,0})->initial_m3()==1024.0,"无干净块可淘汰时保留天然初态");
    std::printf("cache wet_B=%zu evictions=%llu pressure=%d pressure_events=%llu wet_m3=%.4f\n",wet,
                cache.stats().evictions,cache.stats().pressure,cache.stats().pressure_events,cache.find({0,0})->initial_m3());
}

void pump() {
    JobPool pool;
    pool.start(2);
    auto bed=std::make_shared<Delayed>();
    bed->release=true;
    TiledMacroWater m({bed},pool,budget);
    m.load({0,0});
    m.load({1,0});
    AuditScan audit;
    const auto r=m.step(0.5,{{511,121,-1000.0},{514,121,-75.0}},{{511,120,515,122,100}});
    audit.inspect(m);
    // 在同一接受步先按 1:3 面积分水，再由两个超额点泵按实有量抽干。
    check(r.dt==0.5 && m.audit().pumped_m3==50 && m.audit().artificial_in_m3==50 && m.audit().current_m3==0,
          "跨块非对齐区域源按真实交集分配，抽排按库存封顶");
    m.set_budget(0);
    check(m.cache().stats().pressure && m.cache().stats().evictions==0 && m.loaded().size()==2,
          "干涸后不淘汰已受干预的块");
    audit.report("pump",m);
}

struct EdgeBed : Box {
    bool hole;
    explicit EdgeBed(bool gap) : hole(gap) {}
    DynamicBedSample sample_cell(double x,double z,double) const override {
        auto b=swe_a3_checks::Terrain::land(x>=512 ? 4.0 : 0.0);
        b.through_void=hole && x==513 && z>=224 && z<256;
        return b;
    }
};

void edges() {
    JobPool pool;
    pool.start(2);
    for (bool hole:{false,true}) {
        auto initial=[](double x,double z,const DynamicBedSample &) {
            return x>=480 && x<512 && z>=224 && z<256 ? 1.0 : 0.0;
        };
        TiledMacroWater m({std::make_shared<EdgeBed>(hole),{},initial},pool,budget,0.0);
        m.load({0,0});
        AuditScan scan;
        const auto step=m.step(0.1);
        scan.inspect(m);
        check(!step.waiting_for_tiles && m.cache().pending()==0 && m.loaded().size()==1,
              "已知陆地高槛未越顶可安全前进，贯穿洞不等待邻块");
        double sum=0;
        for (const auto &o:m.outlets()) sum+=o.volume_m3;
        check((hole ? sum>0 && m.outlets().size()==16 : sum==0) && std::abs(sum-m.audit().emitted_m3())<1.e-10,
              "接缝只有真实贯穿洞向外排水");
        scan.report(hole?"void":"dry_sill",m);
    }
}

struct LakeReading {
    double volume=0.0, stage=0.0, area=0.0, wet_area=0.0;
    int wet=0, positive=0;
};

// 在拓扑湖盆内独立扫描 2 m 实床。逐分区先排序，按实际水位截取已淹部分，
// 同时报正水深和项目的 8 cm 湿面口径，避免把微量产流误读为湖面扩张。
struct LakeGauge {
    using Id=std::pair<Key,int>;
    std::map<Id,std::vector<double>> beds;
    Id deepest{};
    double floor=std::numeric_limits<double>::infinity(), x=0.0, z=0.0;
    LakeGauge(const TiledMacroWater &m,const Island &a,const isl::ContinuousLake &lake) {
        for (double p=dx*std::floor(lake.west/dx)+1; p<lake.east; p+=dx)
            for (double q=dx*std::floor(lake.north/dx)+1; q<lake.south; q+=dx) {
                const auto sf=a.body->sample_surface(p,q);
                if (!sf.land || sf.lake_id!=lake.id) continue;
                const auto k=Key::at(p,q);
                if (!m.tile(k)) throw std::runtime_error("unloaded lake gauge");
                const Id id{k,m.tile(k)->zone_at(p,q)};
                beds[id].push_back(sf.ground_y);
                if (sf.ground_y<floor) { deepest=id; floor=sf.ground_y; x=p; z=q; }
            }
        if (beds.empty()) throw std::runtime_error("empty lake mask");
        for (auto &entry : beds) std::sort(entry.second.begin(),entry.second.end());
    }

    LakeReading read(const TiledMacroWater &m) const {
        LakeReading r;
        for (const auto &[id,v] : beds) {
            const auto &curve=m.tile(id.first)->zones()[id.second].storage;
            const double h=curve.level(m.volume(id.first,id.second)).stage_m;
            if (id==deepest) r.stage=h;
            if (h<=v.front()) continue;
            ++r.positive;
            if (h-v.front()>ISLAND_BODY_WET_DEPTH_M) ++r.wet;
            for (double y : v) {
                if (h<=y) break;
                r.area+=4.0;
                if (h-y>ISLAND_BODY_WET_DEPTH_M) r.wet_area+=4.0;
                r.volume+=4.0*(h-y);
            }
        }
        return r;
    }
};

struct RiverTrial {
    std::vector<isl::RiverStation> gauges;
    isl::RiverStation source;
    std::set<Key> supply, start;
    explicit RiverTrial(const Island &a,const Selection &s) {
        const auto &reach=*s.inlet;
        const auto &lake=a.body->lakes.at(reach.into_lake);
        const auto &v=reach.stations;
        // 出湖过渡带会回灌上游库区。用 ZIB 溢槛下游至少一个宏观格的首个非湖断面注水。
        // 源所在块用于施加扰动，其后每个连续跨块河段均取中间站。
        const double crest=a.body->lakes.at(reach.from_lake).outlet_crest_s_m;
        const auto it=std::find_if(v.begin(),v.end(),[&](const auto &p) {
            const auto sf=a.body->sample_surface(p.x,p.z);
            const auto w=island_body_water_at(*a.opening,p.x,p.z,sf,sf.ground_y);
            return p.s_m>=crest+32 && w.depth>0 && w.lake<0;
        });
        if (it==v.end()) throw std::runtime_error("no upstream river section");
        source=*it;
        auto key=[](const auto &p) {return Key::at(p.x,p.z);};
        for (size_t i=0,j; i<v.size(); i=j) {
            j=i+1;
            while (j<v.size() && key(v[j])==key(v[i])) ++j;
            supply.insert(key(v[i]));
            const auto &p=v[(i+j)/2];
            if (v[i].s_m>source.s_m) gauges.push_back(p);
        }
        start=supply;
        const auto lo=Key::at(lake.west,lake.north), hi=Key::at(lake.east,lake.south);
        for (int j=lo.tz; j<=hi.tz; ++j) for (int i=lo.tx; i<=hi.tx; ++i) start.insert({i,j});
        for (const auto &p : s.rim->stations) start.insert(key(p));
        std::printf("river main=%d upstream_lake=%d downstream_lake=%d length=%.3f crest_s=%.2f source=(%.2f,%.2f) s=%.3f "
                    "A0_footprint=%zu tiles; pulse=2000m3/s 40x24m 120s; first=stage_delta>=1cm\n",
                    reach.is_main_stem,reach.from_lake,reach.into_lake,reach.length_m,crest,source.x,source.z,source.s_m,supply.size());
        for (auto k : supply) std::printf("A0 tile=(%d,%d)\n",k.tx,k.tz);
        for (auto &p : gauges) std::printf("gauge s=%.2f tile=(%d,%d) xy=(%.2f,%.2f)\n",p.s_m,key(p).tx,key(p).tz,p.x,p.z);
        std::fflush(stdout);
    }
};

struct Observation {
    LakeReading lake;
    std::vector<double> stages;
};

void lake_log(const char *name,int t,const LakeReading &r) {
    std::printf("lake %s t=%d volume=%.6f stage=%.9f positive=%d area=%.2f wet=%d wet_area=%.2f\n",
                name,t,r.volume,r.stage,r.positive,r.area,r.wet,r.wet_area);
}

constexpr int duration=480;
std::vector<Observation> measure(const Island &a,const Selection &s,const RiverTrial &trial,bool pulse) {
    JobPool pool;
    pool.start(4);
    auto terrain=MacroTerrain::island(a.opening,a.input,a.bed->terrain_version());
    terrain.supply_tiles=trial.supply;
    TiledMacroWater m(terrain,pool,budget);
    AuditScan audit;
    for (auto k : trial.start) m.load(k);
    audit.inspect(m);
    const double original=m.audit().initial_m3;
    const auto &p=trial.source;
    const std::vector<WaterRegion> source{{p.x-20,p.z-12,p.x+20,p.z+12,2000.0}}, off;
    const LakeGauge gauge(m,a,a.body->lakes.at(s.inlet->into_lake));
    std::printf("basin gridmask groups=%zu deepest=(%.1f,%.1f) y=%.6f start_tiles=%zu original=%.9f\n",
                gauge.beds.size(),gauge.x,gauge.z,gauge.floor,trial.start.size(),original);
    const auto &end=s.rim->stations.back();
    const auto rim=Key::at(end.x,end.z);
    double maximum=0.0, peak_time=0.0, peak_sum=0.0, max_discrepancy=0.0;
    RimOutlet best{};
    std::vector<Observation> series;
    auto progress=std::chrono::steady_clock::now();
    uint64_t completed=0;
    for (int second=0; second<=duration; ++second) {
        while (m.audit().elapsed_s<second) {
            const auto before=m.audit();
            auto r=m.step(second-before.elapsed_s,{},pulse && second<=120 ? source : off);
            audit.inspect(m);
            if (r.waiting_for_tiles) {
                if (r.missing.empty() || r.dt!=0 || m.audit().elapsed_s!=before.elapsed_s ||
                    m.audit().hydro_supply_m3!=before.hydro_supply_m3 || m.audit().artificial_in_m3!=before.artificial_in_m3)
                    throw std::runtime_error("waiting consumed water/time");
                if (completed!=m.cache().stats().completed) {
                    completed=m.cache().stats().completed;
                    progress=std::chrono::steady_clock::now();
                }
                if (std::chrono::steady_clock::now()-progress>std::chrono::seconds(30))
                    throw std::runtime_error("no tile or time progress");
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            progress=std::chrono::steady_clock::now();
            double sum=0.0, mouth=0.0;
            for (const auto &o:m.outlets()) {
                sum+=o.volume_m3;
                if (!(Key::at(o.x,o.z)==rim)) continue;
                mouth+=o.flow_m3s;
                if (o.flow_m3s>maximum) { maximum=o.flow_m3s; best=o; peak_time=m.audit().elapsed_s; }
            }
            peak_sum=std::max(peak_sum,mouth);
            max_discrepancy=std::max(max_discrepancy,std::abs(sum-m.audit().emitted_m3()));
        }
        Observation o{gauge.read(m)};
        for (const auto &station:trial.gauges) o.stages.push_back(m.read(station.x,station.z).value().stage_m);
        series.push_back(o);
        if (second%15==0) {
            std::printf("trace %s t=%d tiles=%zu steps=%llu rim=%.4f",pulse?"pulse":"reference",second,
                        m.loaded().size(),m.audit().steps,m.audit().rim_outflow_m3);
            for (double h:o.stages) std::printf(" %.4f",h);
            std::printf("\n");
            lake_log(pulse?"pulse":"reference",second,o.lake);
            std::fflush(stdout);
        }
    }
    AreaAudit coverage{*a.input};
    for (auto key:trial.supply) coverage.add(*m.tile(key));
    const double expected=coverage.supply(m.audit().elapsed_s);
    std::printf("A0 area=%.4f cells=%zu integral=%.12f error=%.12g\n",coverage.area,coverage.coverage.size(),
                expected,std::abs(expected-m.audit().hydro_supply_m3));
    check(expected>0 && std::abs(expected-m.audit().hydro_supply_m3)<1.e-8,"A0 独立逐控制格积分同实收量相符");
    const double volume=m.audit().current_m3;
    for (auto k:m.loaded()) m.load(k);
    check(m.audit().initial_m3>original && m.audit().current_m3==volume &&
            std::abs(m.audit().artificial_in_m3-(pulse ? 240000.0 : 0.0))<1.e-8,"懒载初态只记一次，重入不重置，人工源定时总量独立");
    std::printf("rim tile=(%d,%d) t=%.5f outlet=(%.2f,%.2f) sill=%.8f peak_Q=%.8f tile_peak_Q=%.8f "
                "cumulative_error=%.10g\n",rim.tx,rim.tz,peak_time,best.x,best.z,best.sill_m,maximum,peak_sum,max_discrepancy);
    const bool shore=a.bed->sample(best.x-1,best.z).holds_water()!=a.bed->sample(best.x+1,best.z).holds_water() ||
                     a.bed->sample(best.x,best.z-1).holds_water()!=a.bed->sample(best.x,best.z+1).holds_water();
    check(shore && maximum>0.0 && m.audit().rim_outflow_m3>0.0 && max_discrepancy<1.e-8*std::max(1.0,m.audit().emitted_m3()),
          "实岛主河末段所在块有真实岛缘外排，逐条带累计体积与总账闭合");
    audit.report(pulse?"pulse":"reference",m);
    return series;
}

void river(const Island &a,const Selection &s) {
    const RiverTrial trial(a,s);
    auto result=measure(a,s,trial,true);
    auto ref=measure(a,s,trial,false);
    int prev_first=0, prev_peak=0;
    for (size_t j=0; j<trial.gauges.size(); ++j) {
        int first=0, peak=0;
        double delta=0.0;
        for (int t=1; t<=duration; ++t) {
            const double h=result[t].stages[j]-ref[t].stages[j];
            if (first==0 && h>=0.01) first=t;
            if (h>delta) { peak=t; delta=h; }
        }
        std::printf("station s=%.4f first=%d peak=%d delta=%.6f\n",trial.gauges[j].s_m,first,peak,delta);
        check(first>prev_first && peak>prev_peak && peak<duration,"沿程洪峰首达及峰时严格递增且观测到退水");
        prev_first=first;
        prev_peak=peak;
    }
    int t=0;
    for (int i=1; i<=duration; ++i) if (result[i].lake.volume>result[t].lake.volume) t=i;
    auto &v=result[t].lake, &base=result[0].lake, &control=ref[t].lake;
    lake_log("start",0,base);
    lake_log("max",t,v);
    lake_log("counterfactual",t,control);
    check(s.inlet->is_main_stem && trial.gauges.size()>=3 && trial.supply.size()>=4,"实岛至少三站、四个主河分块");
    check(v.volume>base.volume*1.05 && v.volume>control.volume && v.stage>base.stage && v.stage>control.stage &&
          v.area>base.area && v.wet>base.wet && v.wet_area>base.wet_area && v.wet_area>control.wet_area,
          "天然湖盆独立积分涨蓄超过 5%，水位、淹没面积与湿润分区数真实增加");
}
void run() {
    Island a("hydro2"); // 同一主河、湖盆及洪峰工况，使用已切穿岛缘的实床版本。
    Selection selection(*a.body);
    still_lake();
    divide(511);
    divide(527);
    schedule();
    pump();
    edges();
    memory(a,selection);
    river(a,selection);
}
} // namespace swe_c1_checks

void test_swe_c1() {
    try { swe_c1_checks::run(); }
    catch (const std::exception &e) { check(false,std::string("swe_c1: ")+e.what()); }
}
