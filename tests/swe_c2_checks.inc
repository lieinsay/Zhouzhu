namespace swe_c2_checks {
using namespace swe;
using Key = swe::TileKey;
using Island = swe_c1_checks::Island;
using Clock = std::chrono::steady_clock;
constexpr size_t budget = 384ull<<20;

double elapsed(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now()-start).count();
}

// 只读取封存样板 points 数组中按键顺序排列的测站，不从洪峰结果反选点位。
std::pair<double,double> station(int alt) {
    const auto file=read_bytes(std::string(ZHOUZHU_SOURCE_DIR)+"/build/island-body-6068-hydro1/game/groups/6068/terrain_review.json");
    auto pos=file.find("\"points\"");
    const auto number=[&](const char *name) {
        pos=file.find(name,pos);
        if (pos==std::string::npos) throw std::runtime_error("missing sample station");
        pos=file.find(':',pos)+1;
        return std::stod(file.substr(pos,40));
    };
    std::pair<double,double> p;
    for (int i=0;i<alt;++i) p={number("\"x\""),number("\"z\"")};
    return p;
}

struct Check {
    double worst=0.0, max_owned=0.0;
    void scan(const TiledMacroWater &m) {
        const auto &a=m.audit();
        const double relative=a.residual_m3()/std::max(1.0,a.initial_m3+a.hydro_supply_m3+a.artificial_in_m3+
                                                       a.pumped_m3+a.rim_outflow_m3);
        if (a.negative_volume_events || a.nan_inf_events || a.clamped_volume_m3!=0 || !(relative<=1.e-8) ||
            std::abs(a.current_m3-a.fine_current_m3-a.macro_current_m3)>1.e-10*std::max(1.0,a.current_m3))
            throw std::runtime_error("C2 global conservation");
        worst=std::max(relative,worst);
        if (auto f=m.fine()) {
            const auto &b=f->audit();
            if (b.negative_depth_events || b.nan_inf_events || b.clamped_volume_m3!=0 || b.current_m3!=a.fine_current_m3 ||
                !(b.residual_m3()<=1.e-8*std::max(1.0,b.initial_m3+b.injected_m3+b.out_m3()+std::abs(b.exchange_m3))))
                throw std::runtime_error("C2 fine conservation");
        }
    }
    void ownership(const TiledMacroWater &m) {
        int owned=0;
        double volume=0.0,err=0.0;
        for (const auto &k:m.loaded()) {
            for (int c=0;c<256;++c) owned+=m.owned_by_fine(k,c);
            const auto &zones=m.tile(k)->zones();
            for (int i=0;i<int(zones.size());++i) {
                const double v=m.volume(k,i);
                if (!(v>=0 && std::isfinite(v))) throw std::runtime_error("invalid volume");
                if (m.owned_by_fine(k,zones[i].cell)) max_owned=std::max(max_owned,v);
                accumulate_volume(volume,err,v);
            }
        }
        if (owned!=(m.fine()?256:0) || max_owned!=0.0 ||
            std::abs(volume-m.audit().macro_current_m3)>1.e-10*std::max(1.0,volume))
            throw std::runtime_error("C2 single ownership");
    }
};

struct Terrain : DynamicBedSampler {
    enum Shape { lake, valley, ridge } shape;
    explicit Terrain(Shape value) : shape(value) {}
    uint64_t terrain_version() const override { return 1; }
    DynamicBedSample sample(double x,double z) const override {
        double y=0.0;
        if (shape==lake) {
            y=0.012*std::sin(x/43.0)*std::cos(z/37.0);
            if (x<176 || z>672) y=1.0;
        } else if (shape==valley) {
            y=z>=480 && z<512 ? 0.0 : 12.0;
        } else {
            y=0.0005*(1024-x);
            if (z>=494 && z<496) y+=8.0; // 同一宏观格内隔开的两条谷
        }
        auto b=swe_a3_checks::Terrain::land(y);
        b.blocked={x<=1,x>=1023,z<=1,z>=1023};
        return b;
    }
};

double still() {
    JobPool pool;
    pool.start(8);
    constexpr double stage=0.06;
    auto bed=std::make_shared<Terrain>(Terrain::lake);
    TiledMacroWater m({bed,{},[](double,double,const DynamicBedSample &b){
        return std::max(0.0,0.06-b.bed_y);
    }},pool,budget);
    m.activate(256,256);
    Check audit;
    audit.ownership(m);
    double drift=0.0,speed=0.0,dry=0.0,flux=0.0;
    while (m.audit().elapsed_s<600) {
        const auto step=m.step(std::min(2.0,600-m.audit().elapsed_s));
        if (step.waiting_for_tiles) throw std::runtime_error("sealed basin requested outside block");
        audit.scan(m);
        const auto &f=*m.fine();
        for (size_t i=0;i<f.cells().size();++i) {
            const auto &p=f.cells()[i];
            if (f.bed()[i].bed_y>=stage) dry+=4*p.h;
            else {
                drift=std::max(drift,std::abs(f.bed()[i].bed_y+p.h-stage));
                if (p.h>0) speed=std::max(speed,std::hypot(p.hu,p.hv)/p.h);
            }
        }
        for (const auto &k:m.loaded()) {
            auto &zones=m.tile(k)->zones();
            for (int i=0;i<int(zones.size());++i) {
                const auto &z=zones[i];
                const double v=m.volume(k,i);
                if (m.owned_by_fine(k,z.cell)) {
                    if (v!=0) throw std::runtime_error("duplicate ownership in still lake");
                    continue;
                }
                if (z.storage.floor()>=stage) dry+=v;
                else drift=std::max(drift,std::abs(z.storage.level(v).stage_m-stage));
            }
        }
        for (int j=16;j<1024;j+=32) for (int i=16;i<1024;i+=32) {
            const auto r=m.read(i,j).value();
            speed=std::max(speed,std::hypot(r.vx_m_s,r.vz_m_s));
        }
        for (const auto &i:m.interfaces())
            flux=std::max({flux,i.exchange.peak_abs_m3s,i.exchange.peak_fine_face_m3s});
    }
    audit.ownership(m);
    std::printf("still t=%.3f tiles=%zu interfaces=%zu steps=%llu fine_steps=%llu drift_mm=%.12g "
                "vmax=%.12g flux_m3s=%.12g dry=%.12g owned=%.12g rel=%.12g\n",m.audit().elapsed_s,m.loaded().size(),
                m.interfaces().size(),m.audit().steps,m.fine()->audit().steps,drift*1000,speed,flux,dry,audit.max_owned,audit.worst);
    std::fflush(stdout);
    check(m.loaded().size()==4 && m.interfaces().size()>=64 && drift<=1.e-5 && speed<=1.e-5 &&
          flux<=1.e-9 && dry==0 && m.audit().rim_outflow_m3==0,"2×2 分块交点跨窗静湖、干岸和零假流");
    return drift;
}

void reverse() {
    JobPool pool;
    pool.start(8);
    auto terrain=std::make_shared<Terrain>(Terrain::valley);
    // 两次都从静水开始，排除前一次脉冲在谷端反射后冒充倒灌。
    for (bool back:{false,true}) {
        TiledMacroWater m({terrain,{},[](double,double,const DynamicBedSample &b){
            return std::max(0.0,3.0-b.bed_y);
        }},pool,budget);
        m.activate(256,256);
        Check audit;
        const double start=m.audit().elapsed_s;
        const double end=start+(back?230.0:150.0);
        double enter=0,leave=0,first_enter=0,first_leave=0;
        const double destination=back?240:784;
        const double original=m.read(destination,496)->depth_m;
        double rise=0;
        while (m.audit().elapsed_s<end) {
            const double t=m.audit().elapsed_s-start;
            const auto step=m.step(std::min(0.5,end-m.audit().elapsed_s),{{back?784.:240.,496.,back?240.:(t<60 ? 80. : 0.)}});
            if (step.waiting_for_tiles) throw std::runtime_error("unexpected valley escape");
            audit.scan(m);
            audit.ownership(m);
            for (const auto &i:m.interfaces()) {
                const auto &e=i.exchange;
                const double v=back ? -e.step_m3 : e.step_m3;
                if (v<=0) continue;
                if (e.fine_on_positive_side!=back) {
                    enter+=v;
                    if (enter>1.0 && first_enter==0) first_enter=t+step.dt;
                } else {
                    leave+=v;
                    if (leave>1.0 && first_leave==0) first_leave=t+step.dt;
                }
            }
            rise=std::max(rise,m.read(destination,496)->depth_m-original);
        }
        const auto &a=m.audit();
        std::printf("through reverse=%d enter=%.7f leave=%.7f first_enter=%.6f first_leave=%.6f "
                    "rise_m=%.7f owned=%.10g net=%.9g fine_exchange=%.9g rel=%.12g\n",
                    back,enter,leave,first_enter,first_leave,rise,audit.max_owned,a.reflux_net_m3,
                    m.fine()->audit().exchange_m3,audit.worst);
        std::fflush(stdout);
        check(enter>1 && leave>1 && first_enter>0 && first_leave>first_enter && rise>0.01 &&
              std::abs(a.reflux_net_m3-m.fine()->audit().exchange_m3)<1.e-8 && a.rim_outflow_m3==0,
              back?"下游回水穿过精细窗向上游增水":"上游洪峰穿过精细窗向下游增水");
    }
}

void moves() {
    JobPool pool;
    pool.start(6);
    auto terrain=std::make_shared<Terrain>(Terrain::ridge);
    TiledMacroWater m({terrain,{},[](double,double z,const DynamicBedSample &b) {
        return z<494 ? std::max(0.0,0.8-b.bed_y) : 0.0;
    }},pool,budget);
    m.activate(128,256);
    Check audit;
    const auto original=m.snapshot();
    const double start=m.audit().current_m3;
    double worst=0,dry=0;
    for (int i=0;i<20;++i) {
        const double end=m.audit().elapsed_s+0.5;
        while (m.audit().elapsed_s<end) {
            auto step=m.step(end-m.audit().elapsed_s,{{224,480,30.0}});
            if (step.waiting_for_tiles) throw std::runtime_error("unexpected move escape");
            audit.scan(m);
        }
        const double v=m.audit().current_m3;
        m.sleep();
        audit.scan(m);
        audit.ownership(m);
        worst=std::max(worst,std::abs(m.audit().current_m3-v));
        const auto left=m.read(224,480).value();
        const double retained=m.volume(left.tile,left.zone);
        const double west=i%2?128:384;
        m.activate(west,256);
        audit.scan(m);
        audit.ownership(m);
        worst=std::max(worst,std::abs(m.audit().current_m3-v));
        if (i%2) {
            const auto &f=*m.fine();
            double scan=0;
            for (int r=224;r<256;r+=2) for (int c=96;c<128;c+=2) {
                const int k=r/2*256+c/2;
                if (m.tile(left.tile)->zone_at(west+c+1,256+r+1)==left.zone) scan+=4*f.cells()[k].h;
            }
            worst=std::max(worst,std::abs(scan-retained));
        } else worst=std::max(worst,std::abs(m.volume(left.tile,left.zone)-retained));
        dry=std::max(dry,m.read(512,501)->depth_m);
    }
    const auto &a=m.audit();
    std::printf("moves=20 t=%.6f initial=%.12f injected=%.12f current=%.12f handoff=%.10g "
                "dry=%.10g owned=%.10g rel=%.12g\n",a.elapsed_s,start,a.artificial_in_m3,a.current_m3,worst,dry,audit.max_owned,audit.worst);
    check(dry==0 && worst<1.e-8 && std::abs(a.artificial_in_m3-300)<1.e-9 &&
          std::abs(a.current_m3-start-300)<1.e-8,"20 次跨窗交回按分区守恒，未跨内脊覆水");
    m.restore(original);
    audit.ownership(m);
    check(m.audit().elapsed_s==0 && m.audit().current_m3==start && m.read(512,501)->depth_m==0,
          "同步恢复精细水柱、宏观库存、接缝和物理钟");
    std::fflush(stdout);
}

struct Shore : Terrain {
    Shore() : Terrain(lake) {}
    DynamicBedSample sample(double x,double z) const override {
        auto b=swe_a3_checks::Terrain::land(0.0);
        b.valid_land=x>=256 && x<768 && z>=256 && z<768;
        b.through_void=x>=510 && x<514 && z>=510 && z<514;
        return b;
    }
};

void waterfalls() {
    JobPool pool;
    pool.start(4);
    TiledMacroWater m({std::make_shared<Shore>(),{},[](double,double,const DynamicBedSample &){return 1.0;}},pool,budget);
    m.activate(256,256);
    Check audit;
    double worst=0;
    for (int i=0;i<6;++i) {
        const auto s=m.step(0.25);
        audit.scan(m);
        double volume=0;
        for (const auto &o:m.outlets()) volume+=o.volume_m3;
        worst=std::max(worst,std::abs(volume-m.audit().emitted_m3()));
        if (s.waiting_for_tiles) throw std::runtime_error("island rim requested next tile");
    }
    std::printf("fine_rim=%.12g outlet_error=%.12g reflux=%.12g rel=%.12g\n",m.audit().rim_outflow_m3,
                worst,m.audit().reflux_net_m3,audit.worst);
    check(worst<1.e-8 && m.audit().flight_m3>0 && m.audit().rim_outflow_m3==0 && m.audit().reflux_net_m3==0 &&
          std::abs(m.fine()->audit().boundary_out_m3-m.audit().emitted_m3())<1.e-8,
          "精细四边与中部贯穿洞只计一次离床，前锋到达云海前不外排");
}

// 同床、同一批 2 m 初态与有效控制格，独立重放原先四边自由外排的对照。
// 两组时间积分相同；对照仅存于验收代码，不进入游戏运行时。
double open_control(const Island &a,const Solver &coupled,JobPool &pool,int alt) {
    auto grid=coupled.grid();
    grid.west=grid.east=grid.north=grid.south=Boundary::open;
    Solver control(grid,*a.bed,[&](double x,double z,const DynamicBedSample &) {
        return coupled.cells()[int((z-grid.north_m)/2)*256+int((x-grid.west_m)/2)];
    });
    const auto &g=a.input->grid();
    const double start=a.opening->calendar_day*86400.0;
    std::vector<Source> sources;
    std::vector<std::pair<size_t,double>> weights;
    for (size_t i=0;i<a.input->cells().size();++i) {
        const auto &c=a.input->cells()[i];
        const double x0=g.x0_m+(c.grid%g.cols-0.5)*g.spacing_m-grid.west_m;
        const double z0=g.z0_m+(c.grid/g.cols-0.5)*g.spacing_m-grid.north_m;
        const double x1=x0+g.spacing_m,z1=z0+g.spacing_m;
        if (x1<=0 || z1<=0 || x0>=512 || z0>=512) continue;
        Source s;
        double area=0;
        for (int z=int(std::max(z0,0.)/2);z<256 && z*2<z1;++z)
            for (int x=int(std::max(x0,0.)/2);x<256 && x*2<x1;++x) {
                if (!control.bed()[z*256+x].holds_water()) continue;
                const double w=std::min(x1,x*2.+2)-std::max(x0,x*2.);
                const double h=std::min(z1,z*2.+2)-std::max(z0,z*2.);
                area+=w*h;
                s.cells.push_back({x,z,w*h});
            }
        if (area>0) {
            sources.push_back(std::move(s));
            weights.emplace_back(i,area/c.area_m2);
        }
    }
    double worst=0.0;
    for (int k=0;k<480;++k) {
        const double end=(k+1)*0.125;
        for (size_t j=0;j<sources.size();++j) {
            const auto [i,f]=weights[j];
            sources[j].flow_m3s=a.input->integrate_cell(i,start+k*0.125,start+end).supply_m3()*f/0.125;
        }
        while (control.audit().elapsed_s<end) {
            control.step(end-control.audit().elapsed_s,sources,nullptr,&pool);
            const auto &q=control.audit();
            const double rel=q.residual_m3()/std::max(1.0,q.initial_m3+q.injected_m3+q.out_m3());
            if (q.negative_depth_events || q.nan_inf_events || q.clamped_volume_m3!=0 || !(rel<=1.e-8))
                throw std::runtime_error("open control failed");
            worst=std::max(worst,rel);
        }
    }
    const auto &q=control.audit();
    std::printf("Alt+%d control initial=%.9f open60=%.9f open_out=%.9f injected=%.9f retained=%.7f rel=%.12g\n",
             alt,q.initial_m3,q.current_m3,q.out_m3(),q.injected_m3,q.current_m3/q.initial_m3,worst);
    std::fflush(stdout);
    return q.current_m3;
}
void island(const Island &a,int alt) {
    JobPool pool;
    pool.start(8);
    TiledMacroWater m(MacroTerrain::island(a.opening,a.input,a.bed->terrain_version()),pool,budget);
    const auto [x,z]=station(alt);
    const auto start=Clock::now();
    m.activate(std::round(x/32)*32-256,std::round(z/32)*32-256);
    Check audit;
    audit.ownership(m);
    const double first=m.audit().fine_current_m3;
    double minimum=first,maximum=first,seam=m.seam_difference(),total_ms=0;
    std::printf("Alt+%d x=%.6f z=%.6f first=%.6f ms=%.3f tile=%zu seam=%.6g interfaces=%zu\n",
        alt,x,z,first,elapsed(start)*1000,m.loaded().size(),seam,m.interfaces().size());
    std::fflush(stdout);
    const double reference=open_control(a,*m.fine(),pool,alt);
    const auto start_run=Clock::now();
    const auto opening=m.snapshot();
    std::map<Key,double> joined;
    for (auto k:m.loaded()) joined.emplace(k,0.0);
    const double outer_x=m.fine()->grid().west_m-1.0, outer_z=m.fine()->grid().north_m+255.0;
    const auto frozen=opening.read(outer_x,outer_z);
    int next=1;
    while(m.audit().elapsed_s<60) {
        const auto before=Clock::now();
        const double t=m.audit().elapsed_s;
        const auto s=m.step(std::min(0.125,60-m.audit().elapsed_s));
        for (auto k:m.loaded()) joined.emplace(k,t);
        audit.scan(m);
        if (s.waiting_for_tiles) {
            if (s.dt!=0.0 || s.missing.empty()) throw std::runtime_error("invalid wait");
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        const auto &q=m.audit();
        total_ms+=elapsed(before)*1000;
        minimum=std::min(minimum,q.fine_current_m3);
        maximum=std::max(maximum,q.fine_current_m3);
        seam=std::max(seam,m.seam_difference());
        if (q.elapsed_s>=next) {
            audit.ownership(m);
            std::printf("Alt+%d wall=%.3f t=%.5f steps=%llu waits=%llu tiles=%zu MiB=%.3f fine=%.8f retained=%.7f "
                        "macro=%.8f in=%.6f out=%.6f net=%.6f rim=%.6f hydro=%.9g seam=%.8g max_seam=%.8g "
                        "rel=%.9g avg_ms=%.3f\n",alt,elapsed(start_run),q.elapsed_s,q.steps,q.waiting_steps,m.loaded().size(),
                        m.cache().stats().resident_bytes/1048576.0,q.fine_current_m3,q.fine_current_m3/first,q.macro_current_m3,
                        q.reflux_in_m3,q.reflux_out_m3,q.reflux_net_m3,q.rim_outflow_m3,q.hydro_supply_m3,
                        m.seam_difference(),seam,audit.worst,total_ms/q.steps);
            std::fflush(stdout);
            next+=next<5?1:5;
        }
        if (elapsed(start_run)>240) throw std::runtime_error("real island time limit");
    }
    // 对每个接管块反算母格交集，整个块只计一份供水，不依赖粗细划分。
    double expected=0.0;
    for (const auto &[key,begin]:joined) {
        swe_c1_checks::AreaAudit independent{*a.input};
        independent.add(*m.tile(key));
        expected+=independent.supply(60.0)-independent.supply(begin);
    }
    const double delta=std::abs(m.audit().hydro_supply_m3-expected);
    const auto retained=opening.read(outer_x,outer_z);
    check(frozen && retained && frozen->stage_m==retained->stage_m && frozen->vx_m_s==retained->vx_m_s &&
          frozen->vz_m_s==retained->vz_m_s && !opening.read(x,z),"旧宏观帧只读且不重叠精细所有权");
    check(delta<1.e-8 && m.fine_hydro_supply()>0 && m.fine_hydro_supply()<expected,"跨窗、懒载 A0 只累计一次");
    std::printf("Alt+%d independent=%.12f hydro_error=%.12g fine_hydro=%.12f\n",alt,expected,delta,m.fine_hydro_supply());
    check(m.audit().elapsed_s==60 && m.audit().fine_current_m3>reference && minimum>=0.9*first && maximum<=1.1*first &&
          m.audit().reflux_in_m3>0 && m.audit().reflux_out_m3>0 && m.audit().hydro_supply_m3>0,
          "天然实岛跨界双向通量维持局部库存，60 s 全程相对开局波动不超过 10%");
    std::printf("Alt+%d fine_min=%.6f max=%.6f initial=%.6f\n",alt,minimum,maximum,first);
}
void run() {
    still();
    reverse();
    moves();
    waterfalls();
    Island a;
    island(a,1);
    island(a,2);
}

} // namespace swe_c2_checks

void test_swe_c2() {
    try { swe_c2_checks::run(); }
    catch (const std::exception &e) { check(false,std::string("swe_c2: ")+e.what()); }
}
