namespace water_v2_1 {
using namespace swe;
namespace ib=skyisle::island;
using Field=hydro_recalc_checks::Field;
using Clock=std::chrono::steady_clock;
constexpr double gravity=9.81, rho=1000.;
constexpr int rate=10;
const std::filesystem::path directory=std::filesystem::path(ZHOUZHU_SOURCE_DIR)/"build/water-v2-1-verification";

struct Station {
    int reach, index;
    double x,z;
};

struct Reading {
    double volume=0, px=0, pz=0, kinetic=0, potential=0, outer=0, peak=0;
    double section=0, h=0, speed=0, gravity_x=0, gravity_z=0, pressure_x=0, pressure_z=0;
    double bank_estimate=0;
};

struct Series {
    int count=0;
    double total=0,square=0,peak=0;
    void add(double q) { ++count; total+=q; square+=q*q; peak=std::max(peak,std::abs(q)); }
    double mean() const {return total/count;}
    double cv() const {
        return std::abs(mean())>1.e-12 ? std::sqrt(std::max(0.,square/count-mean()*mean()))/std::abs(mean()) : 1.e9;
    }
};

struct Probe {
    Station site;
    int x0,z0;
    double tx=1,tz=0;
    struct Land { bool valid=false,channel=false,outer=false; double bed=0; };
    static constexpr int stride=18;
    std::array<Land,stride*stride> bed{};
    size_t first=0;
    bool fine=false;
    Reading last{};
    TiledMacroWater::ZoneMeter sum{};
    double bank=0;
    double max_outer=0,start_peak=0;
    Series section,accepted_flow;
    double accepted_peak=0;

    Probe(const Field &field,const MacroTerrain &terrain,Station s):site(s) {
        x0=int(std::floor(s.x/32))*32;
        z0=int(std::floor(s.z/32))*32;
        double curve=0;
        if (s.reach>=0) {
            const auto &st=field.body->reaches.at(s.reach).stations.at(s.index);
            tx=st.tx; tz=st.tz; curve=st.curvature;
        }
        for (int k=0;k<int(bed.size());++k) {
            const double x=x0+2*(k%stride)-1,z=z0+2*(k/stride)-1;
            const auto b=terrain.bed->sample_cell(x,z,2.);
            auto &p=bed[k];
            p.bed=b.bed_y; p.valid=b.holds_water();
            if (!p.valid || s.reach<0) continue;
            const auto sf=field.body->sample_surface(x,z);
            const auto &r=field.body->reaches[s.reach];
            const auto a=ib::sample_river_axis(r,sf.reach_s_m);
            const double width=r.stations[a.next-1].w_bf_m*(1-a.fraction)+r.stations[a.next].w_bf_m*a.fraction;
            p.channel=sf.reach_id==s.reach && std::abs(sf.reach_n_m)<=.5*width;
            p.outer=!p.channel && ((x-s.x)*(-tz)+(z-s.z)*tx)*curve<0;
        }
    }

    void bind(const TiledMacroWater &m,std::vector<int> &sites) {
        sum={}; bank=0;
        fine=false;
        if (!m.fine()) return;
        const auto &g=m.fine()->grid();
        int i=int((x0-g.west_m)/2),j=int((z0-g.north_m)/2);
        fine=i>=1 && i+16<g.columns && j>=1 && j+16<g.rows;
        if (!fine) return;
        first=sites.size();
        for (int k=0;k<int(bed.size());++k)
            sites.push_back((j+k/stride-1)*g.columns+i+k%stride-1);
    }

    void accepted(const TiledMacroWater &m,double dt) {
        if (fine) return;
        const auto q=m.measure_zone(site.x,site.z,dt);
        sum.in+=q.in; sum.out+=q.out; sum.local+=q.local; sum.rim+=q.rim;
        sum.drag_x+=q.drag_x; sum.drag_z+=q.drag_z; sum.dissipation+=q.dissipation;
    }

    // 读同一 32 m 足迹；Qsection 是站点格心动量积分，与周界的数值流量独立。
    // 用同一对相邻湿柱作床坡/静压中心求积；剩余项含平流、边界反力及截断误差。
    Reading read(const TiledMacroWater &m) {
        Reading result;
        std::array<State,stride*stride> values{};
        for (int k=0;k<int(bed.size());++k) {
            if (!bed[k].valid) continue;
            if (fine) {
                values[k]=m.fine()->cells()[m.fine()->meters().at(first+k).site];
            } else {
                const auto p=m.read(x0+2*(k%stride)-1,z0+2*(k/stride)-1);
                if (p) values[k]={p->depth_m,p->depth_m*p->vx_m_s,p->depth_m*p->vz_m_s};
            }
        }
        const bool along_x=std::abs(tx)>=std::abs(tz);
        const int sx=int((site.x-x0)/2)+1,sz=int((site.z-z0)/2)+1;
        const auto center=values[sz*stride+sx];
        result.h=center.h;
        if (center.h>0) result.speed=std::hypot(center.hu,center.hv)/center.h;
        for (int j=1;j<=16;++j) for (int i=1;i<=16;++i) {
            const int k=j*stride+i;
            if (!bed[k].valid) continue;
            const auto &s=values[k];
            result.volume+=4*s.h;
            result.px+=4*rho*s.hu; result.pz+=4*rho*s.hv;
            if (s.h>0) result.kinetic+=2*rho*(s.hu*s.hu+s.hv*s.hv)/s.h;
            result.potential+=4*rho*gravity*s.h*(bed[k].bed+.5*s.h);
            if (bed[k].outer && s.h>.02) {
                result.outer+=4*s.h;
                result.peak=std::max(result.peak,s.h);
            }
            if (along_x?i==sx:j==sz)
                result.section+=2*(along_x ? (tx>=0?s.hu:-s.hu) : (tz>=0?s.hv:-s.hv));
            for (int d:{-1,1,-stride,stride}) {
                const bool x=std::abs(d)==1;
                const double sign=d>0?1.:-1.;
                const auto &adj=bed[k+d];
                const auto &v=values[k+d];
                if (adj.valid && s.h>0 && v.h>0) {
                    const double w=-sign*rho*gravity*.5*(s.h+v.h);
                    (x?result.gravity_x:result.gravity_z)+=w*(adj.bed-bed[k].bed);
                    (x?result.pressure_x:result.pressure_z)+=w*(v.h-s.h);
                }
                if (bed[k].channel && adj.valid && !adj.channel) {
                    result.bank_estimate+=std::max(0.,sign*(x?s.hu+v.hu:s.hv+v.hv));
                }
            }
        }
        return result;
    }

    // 外缘两侧都记表，含西/北负向过面及岛缘流失。所有细子步的 RK 两阶段均已归约。
    void take_fine(const TiledMacroWater &m) {
        if (!fine) return;
        const auto &meters=m.fine()->meters();
        for (int j=1;j<=16;++j) for (int i=1;i<=16;++i) {
            const int k=j*stride+i;
            if (!bed[k].valid) continue;
            const auto &a=meters[first+k];
            sum.local+=a.supply; sum.drag_x+=a.drag_x; sum.drag_z+=a.drag_z;
            sum.dissipation+=a.dissipation;
            const auto face=[&](int d,double v,bool boundary) {
                if (!bed[k+d].valid) sum.rim+=v;
                else {
                    if (boundary) (v>0?sum.out:sum.in)+=std::abs(v);
                    if (bed[k].channel && !bed[k+d].channel && v>0) bank+=v;
                }
            };
            face(1,a.east,i==16);
            face(stride,a.south,j==16);
            face(-1,-meters[first+k-1].east,i==1);
            face(-stride,-meters[first+k-stride].south,j==1);
        }
    }
};

struct Track {
    std::ofstream file;
    std::vector<Probe> probes;
    double worst=0,max_balance=0;
    int samples=0;
    explicit Track(const std::string &id):file(directory/(id+".csv")) {
        file.exceptions(std::ios::badbit|std::ios::failbit);
        file.precision(15);
        file<<"track,event,t,reach,station,x,z,fine,h,speed,Qsection,Qin,Qout,Qlocal,Qrim,V,dV,balance,"
              "px,pz,dpx,dpz,Jgx,Jgz,Jpx,Jpz,Jfx,Jfz,Jrestx,Jrestz,K,Ep,Emech,Dfriction,"
              "Qbank,Qbank_est,Vouter,houter,flight_m3,rim_total_m3,removed_m3,global_residual,cache_hits\n";
    }
    void sample(TiledMacroWater &m,const char *track,const char *event,double dt) {
        const auto &a=m.audit();
        const double rel=a.residual_m3()/std::max(1.,a.initial_m3+a.hydro_supply_m3+a.artificial_in_m3);
        worst=std::max(worst,rel);
        const double inv=dt>0?1./dt:0.;
        for (auto &p:probes) {
            const auto v=p.read(m);
            p.take_fine(m);
            const auto &s=p.sum;
            const auto &u=p.last;
            const double dv=v.volume-u.volume,dx=v.px-u.px,dz=v.pz-u.pz;
            const double gx=.5*dt*(v.gravity_x+u.gravity_x),gz=.5*dt*(v.gravity_z+u.gravity_z);
            const double px=.5*dt*(v.pressure_x+u.pressure_x),pz=.5*dt*(v.pressure_z+u.pressure_z);
            const double fx=rho*s.drag_x,fz=rho*s.drag_z;
            const double balance=dv-s.in+s.out-s.local+s.rim;
            if (p.fine && !std::strcmp(track,"fine")) {
                p.max_outer=std::max(p.max_outer,v.peak);
                const double discharge=(s.out+s.rim)*inv;
                if (a.elapsed_s<=60.) {
                    p.start_peak=std::max(p.start_peak,std::abs(v.section));
                    p.accepted_peak=std::max(p.accepted_peak,discharge);
                } else {
                    p.section.add(v.section);
                    p.accepted_flow.add(discharge);
                }
            }
            if (dt>0) max_balance=std::max(max_balance,std::abs(balance));
            file<<track<<','<<event<<','<<a.elapsed_s<<','<<p.site.reach<<','<<p.site.index<<','<<p.site.x<<','<<p.site.z
                <<','<<p.fine<<','<<v.h<<','<<v.speed<<','<<v.section<<','<<s.in*inv<<','<<s.out*inv<<','<<s.local*inv
                <<','<<s.rim*inv<<','<<v.volume<<','<<dv<<','<<balance<<','<<v.px<<','<<v.pz<<','<<dx<<','<<dz
                <<','<<gx<<','<<gz<<','<<px<<','<<pz<<','<<fx<<','<<fz<<','<<dx-gx-px-fx<<','<<dz-gz-pz-fz
                <<','<<v.kinetic<<','<<v.potential<<','<<v.kinetic+v.potential<<','<<rho*s.dissipation<<',';
            file<<(p.fine?p.bank*inv:v.bank_estimate);
            file<<','<<v.bank_estimate<<','<<v.outer<<','<<v.peak<<",0,"<<a.rim_outflow_m3<<','<<a.terrain_removed_m3
                <<','<<rel<<','<<m.transfer().cached_zones<<'\n';
            p.last=v; p.sum={}; p.bank=0; ++samples;
        }
        // 每段结束后清空累计表，不改变求解器状态。
        bind(m);
    }
    void bind(TiledMacroWater &m) {
        std::vector<int> sites;
        for (auto &p:probes) p.bind(m,sites);
        if (m.fine()) m.watch_cells(sites);
    }
    void segment(TiledMacroWater &m,const char *name,int begin,int end) {
        for (int i=begin*rate+1;i<=end*rate;++i) {
            const double target=double(i)/rate;
            while (m.audit().elapsed_s<target) {
                const auto step=m.step(target-m.audit().elapsed_s);
                if (step.waiting_for_tiles) {std::this_thread::sleep_for(std::chrono::milliseconds(2));continue;}
                if (!(step.dt>0)) throw std::runtime_error("W0 no progress");
                for (auto &p:probes) p.accepted(m,step.dt);
                const auto &a=m.audit();
                const double rel=a.residual_m3()/std::max(1.,a.initial_m3+a.hydro_supply_m3+a.artificial_in_m3);
                if (!std::isfinite(rel) || a.nan_inf_events || a.negative_volume_events || a.clamped_volume_m3)
                    throw std::runtime_error("W0 invalid water state");
                worst=std::max(worst,rel);
            }
            sample(m,name,"step",1./rate);
            if (i%(rate*10)==0) {
                file.flush();
                std::printf("W0 %s t=%.1f Q=%.7g h=%.7g balance=%.3g rel=%.3g\n",
                    name,target,probes[0].last.section,probes[0].last.h,max_balance,worst);
                std::fflush(stdout);
            }
        }
    }
};

void compare(const Field &field,const std::string &id,const std::vector<Station> &sites) {
    JobPool pool; pool.start(8);
    const auto start=Clock::now();
    auto t=field.bed();
    t.reference_s=0.; // 全部轨道冻结同一开局秒的 A0 强迫，不重置库存。
    Track record(id);
    for (auto s:sites) record.probes.emplace_back(field,t,s);
    const double west=water_r1_checks::origin(sites[0].x),north=water_r1_checks::origin(sites[0].z);
    TiledMacroWater fine(t,pool,water_r1_checks::budget,0.);
    fine.activate(west,north);
    double reference=0;
    for (auto key:fine.loaded()) reference+=fine.tile(key)->reference_m3();
    std::printf("W1 %s reference_m3=%.12g initial_m3=%.12g delta_m3=%.12g\n",
        id.c_str(),reference,fine.audit().current_m3,fine.audit().current_m3-reference);
    const auto initial=fine.snapshot();
    std::printf("W0 %s load_ms=%.5f initial_m3=%.10g\n",id.c_str(),
        std::chrono::duration<double,std::milli>(Clock::now()-start).count(),fine.audit().current_m3);
    std::fflush(stdout);
    const auto mark=[&](TiledMacroWater &m,const char *track,const char *event) {
        record.bind(m);
        if (!std::strstr(event,"-after")) for (auto &p:record.probes) p.last=p.read(m);
        record.sample(m,track,event,0.);
    };
    mark(fine,"fine","start");
    for (const auto &p:record.probes) if (p.site.reach<0)
        check(p.last.h>0 && p.last.kinetic==0.,"W1 静湖开局控制体无虚假动量");
    record.segment(fine,"fine",0,60);
    const auto visit=fine.snapshot();
    record.segment(fine,"fine",60,100);
    const auto supply=opening_discharges(*field.body,*field.input);
    for (const auto &p:record.probes) {
        if (p.site.reach<0) {
            check(p.last.speed<.01,"W1 无外力深湖对照点无显著自发加速");
            continue;
        }
        const double q=supply[p.site.reach][p.site.index];
        const auto &s=p.section,&flux=p.accepted_flow;
        std::printf("W1 coupled r=%d j=%d ref=%.9g peak=%.9g outer=%.9g mean=%.9g cv=%.9g "
                    "accepted_peak=%.9g accepted_mean=%.9g accepted_cv=%.9g\n",
            p.site.reach,p.site.index,q,p.start_peak,p.max_outer,s.mean(),s.cv(),
            p.accepted_peak,flux.mean(),flux.cv());
        check(s.count==40*rate && s.mean()>0 && s.cv()<=.05 && flux.mean()>0 && flux.cv()<=.05 &&
              p.start_peak<=2*q && p.max_outer==0,
              "W1 恒定外力下 60–100 秒格心断面与接受通量 CV、启动峰值和外岸明水");
        if (p.site.reach==4 && (p.site.index==224 || p.site.index==227))
            check(p.accepted_peak<=2*q,"W1 急弯两站接受的真实出流无启动洪峰");
    }
    TiledMacroWater macro(t,pool,water_r1_checks::budget,0.);
    macro.restore(initial);
    macro.sleep(); // t=0 限制同一初值；本轨没有任何精细推进
    mark(macro,"macro","start");
    record.segment(macro,"macro",0,100);
    TiledMacroWater trip(t,pool,water_r1_checks::budget,0.);
    trip.restore(visit);
    mark(trip,"roundtrip","leave-before");
    trip.activate(west-608.,north);
    mark(trip,"roundtrip","leave-after");
    record.segment(trip,"roundtrip",60,75);
    const auto away=trip.snapshot();
    for (bool cold:{false,true}) {
        if (cold) {trip.restore(away);trip.set_window_memory_slots(0);}
        const auto name=cold?"cold":"hot";
        mark(trip,name,"return-before");
        trip.activate(west,north);
        mark(trip,name,"return-after");
        check((trip.transfer().cached_zones>0)!=cold,"W0 同源离站帧分别热返、禁用形貌记忆冷返");
        record.segment(trip,name,75,100);
    }
    std::printf("W0 %s samples=%d max_balance=%.9g worst=%.9g\n",
        id.c_str(),record.samples,record.max_balance,record.worst);
    check(record.samples==int(sites.size())*(265*rate+8) && record.worst<=1.e-8 && record.max_balance<=1.e-7,
        "W0 完整 10 Hz 三轨同刻数据和全域收支");
}

// 全部 ZIB 断面逐站保留；天然参考开局湿点只是另一个可筛选的分母。
// 用不超过 1 m 的横向积分条带量实床，水位以上无输水面积。另读轴上实际 2 m 柱。
void census(const Field &field) {
    const auto terrain=field.bed();
    const auto rates=opening_discharges(*field.body,*field.input);
    std::ofstream out(directory/"stations.csv");
    out.exceptions(std::ios::badbit|std::ios::failbit);
    out.precision(14);
    out<<"reach,station,ephemeral,x,z,arc,land,bed,axis_depth,reference_depth,wet_max,class,"
          "Qzhy,Qgen,slope,width,dmean,dmax,d50,curvature,bank,sill,capacity_gen,capacity_grid,n_axis,bed_min,"
          "profile_level,axis_exact_bed,axis_exact_h,n_at_wet,n_at_full,thalweg,axis_speed,grain_k,pool_n2,bankfull_m\n";
    int count[2]{},classes[2][4]{};
    for (const auto &r:field.body->reaches) {
        const int group=r.is_ephemeral?1:0;
        ++count[group];
        for (size_t i=0;i<r.stations.size();++i) {
            const auto &p=r.stations[i];
            const auto a=ib::sample_river_axis(r,p.s_m);
            const auto sf=field.body->sample_surface(a.x,a.z);
            const double x=2*std::floor(a.x/2)+1,z=2*std::floor(a.z/2)+1;
            const auto bed=terrain.bed->sample_cell(x,z,2.);
            const auto u=bed.holds_water()?terrain.initial_column(x,z,bed,nullptr):State{};
            const double h=u.h;
            const double ref=island_body_water_at(*field.opening,a.x,a.z,sf,sf.ground_y).depth;
            const double bank=p.z_thalweg+p.d_max_m;
            double high=h,capacity=0,low=bed.bed_y;
            const int strips=std::max(1,int(std::ceil(p.w_bf_m)));
            for (int k=0;k<strips;++k) {
                const double d=p.w_bf_m*((k+.5)/strips-.5);
                const double xx=2*std::floor((p.x-p.tz*d)/2)+1,zz=2*std::floor((p.z+p.tx*d)/2)+1;
                const auto b=terrain.bed->sample_cell(xx,zz,2.);
                if (!b.holds_water()) continue;
                low=std::min(low,b.bed_y);
                const double depth=std::max(0.,bank-b.bed_y);
                if (b.manning_n>0) capacity+=p.w_bf_m/strips*std::pow(depth,5./3.)*std::sqrt(p.slope)/b.resistance(depth);
                high=std::max(high,terrain.initial_depth(xx,zz,b));
            }
            const int kind=h>=ISLAND_BODY_WET_DEPTH_M?0:high>=ISLAND_BODY_WET_DEPTH_M?1:high>0.?2:3;
            if (sf.land) ++classes[group][kind];
            out<<r.id<<','<<i<<','<<group<<','<<a.x<<','<<a.z<<','<<p.s_m<<','<<sf.land<<','<<bed.bed_y
                <<','<<h<<','<<ref<<','<<high<<','<<kind<<','<<rates[r.id][i]<<','<<field.opening->water.reach_flow_m3s[r.id][i]
                <<','<<p.slope<<','<<p.w_bf_m<<','<<p.d_bf_m<<','<<p.d_max_m<<','<<p.d50_mm<<','<<p.curvature
                <<','<<bank<<','<<p.z_sill<<','<<p.q_bf_m3s<<','<<capacity<<','<<bed.manning_n<<','<<low
                <<','<<terrain.opening->water.reach_stage_m[r.id][i]<<','<<sf.ground_y
                <<','<<island_body_water_at(*terrain.opening,a.x,a.z,sf,sf.ground_y).depth
                <<','<<(h>0?bed.resistance(h):0.)<<','<<bed.resistance(bank-bed.bed_y)<<','<<p.z_thalweg
                <<','<<(h>0?std::hypot(u.hu,u.hv)/h:0.)<<','<<bed.drag.grain_k
                <<','<<bed.drag.pool_n2<<','<<bed.drag.bankfull_m<<'\n';
        }
    }
    for (int g:{0,1}) std::printf("W0 census ephemeral=%d reaches=%d visible=%d offset=%d threshold=%d dry=%d\n",
        g,count[g],classes[g][0],classes[g][1],classes[g][2],classes[g][3]);
    check(count[0]==57 && count[1]==19,"W0 ZIB1 实际常流河与山溪标志");
}

// 恒定上游边界的独立精细控制。只取实际河段周围的 128 m 实床，三侧自由出流。
// 在进流边界加一行质量与动量源，另三边和两岸从不钳位。与自然演化三轨分开报告。
void controlled(const Field &field,const MacroTerrain &t,int rid,int index,std::ofstream &trace) {
    const auto &r=field.body->reaches.at(rid);
    const auto &st=r.stations.at(index);
    constexpr int n=64;
    Grid g{n,n,2.,2*std::floor(st.x/2)-n,2*std::floor(st.z/2)-n};
    g.west=g.north=g.south=g.east=Boundary::open;
    int edge=-1,up=index;
    for (;up>0;--up) {
        const auto &a=r.stations[up];
        if (a.x<g.west_m) {edge=0;g.west=Boundary::wall;break;}
        if (a.x>=g.west_m+2*n) {edge=1;g.east=Boundary::wall;break;}
        if (a.z<g.north_m) {edge=2;g.north=Boundary::wall;break;}
        if (a.z>=g.north_m+2*n) {edge=3;g.south=Boundary::wall;break;}
    }
    if (edge<0) throw std::runtime_error("missing upstream section");
    Solver solver(g,*t.bed,[&](double x,double z,const DynamicBedSample &bed){
        return t.initial_column(x,z,bed,nullptr);
    });
    const auto q=opening_discharges(*field.body,*field.input)[rid][up];
    Source source;
    source.flow_m3s=q;
    double area=0;
    for (int j=0;j<n;++j) {
        const int x=edge==0?0:edge==1?n-1:j,z=edge==2?0:edge==3?n-1:j;
        const auto a=field.body->sample_surface(g.west_m+2*x+1,g.north_m+2*z+1);
        const auto &s=solver.cells()[z*n+x];
        if (a.reach_id!=rid || !s.h || std::abs(a.reach_s_m-r.stations[up].s_m)>32.) continue;
        area+=2*s.h;
        source.cells.push_back({x,z,std::pow(s.h,5./3.)/solver.bed()[z*n+x].resistance(s.h)});
    }
    if (!area || !(q>0)) throw std::runtime_error("no wet inlet on measured reach");
    source.vx_m_s=r.stations[up].tx*q/area;
    source.vz_m_s=r.stations[up].tz*q/area;
    const std::vector<Source> sources{source};
    const bool x=std::abs(st.tx)>=std::abs(st.tz);
    const double sign=(x?st.tx:st.tz)>0?1.:-1.;
    const auto &a=solver.audit();
    Series stable;
    double worst=0,overflow=0;
    std::vector<int> outer;
    for (int k=0;k<n*n;++k) {
        const double px=g.west_m+2*(k%n)+1,pz=g.north_m+2*(k/n)+1;
        if (std::hypot(px-st.x,pz-st.z)>24.) continue;
        const auto sf=field.body->sample_surface(px,pz);
        if (sf.reach_id==rid && std::abs(sf.reach_n_m)>.5*st.w_bf_m) outer.push_back(k);
    }
    for (int i=1;i<=300*rate;++i) {
        double vol=0;
        const double target=double(i)/rate;
        while (a.elapsed_s<target) {
            const double dt=solver.step(target-a.elapsed_s,sources);
            double flow=0;
            // 只量站点两侧各 32 m。延长至全窗会二次切过折返河道（如 10 号第 288 站）。
            for (int j=n/4;j<3*n/4;++j) {
                const int k=x?j*n+n/2:n*n/2+j;
                const auto &f=solver.discharges()[k];
                flow+=sign*(x?f.east:f.south);
            }
            vol+=dt*flow;
            worst=std::max(worst,a.residual_m3()/std::max(1.,a.initial_m3+a.injected_m3));
            for (int k:outer) overflow=std::max(overflow,solver.cells()[k].h);
        }
        if (i>240*rate) stable.add(vol*rate);
        trace<<rid<<','<<index<<','<<target<<','<<q<<','<<vol*rate<<','<<a.current_m3<<','<<overflow<<','<<worst<<'\n';
    }
    std::printf("W1 controlled r=%d j=%d upstream=%d q=%.9g mean=%.9g cv=%.9g peak_outer_m=%.8g relative=%.9g\n",
        rid,index,up,q,stable.mean(),stable.cv(),overflow,worst);
    std::fflush(stdout);
    check(stable.cv()<=.05 && stable.mean()>0 && std::abs(stable.mean()/q-1.)<=.05 && worst<=1.e-8,
          "W1 实岛恒定来流精细断面稳态 CV、通量与水账");
    if (rid==4) check(overflow<=.02,"W1 实岛急弯常流未在满岸外形成明水");
}

struct Channel final : DynamicBedSampler {
    bool curved=false;
    uint64_t terrain_version() const override {return 1;}
    double axis(double x) const {return 16.+(curved?5.*std::sin(x*6.283185307179586/64.):0.);}
    DynamicBedSample sample(double x,double z) const override {
        const double offset=std::abs(z-axis(x));
        const double half=curved?3.5+.8*std::sin(x*6.283185307179586/37.):3.;
        // 满岸深度 0.8 m，真实漫滩至两侧开边。
        auto b=swe_a3_checks::Terrain::land(6.-.025*x+(offset<half?0.:.8));
        b.blocked.west=x<1.;
        return b;
    }
};

void flume(bool curved,bool flood) {
    Channel bed;
    bed.curved=curved;
    Grid g{128,32,1.,0.,0.};
    g.east=g.north=g.south=Boundary::open;
    const double n=.035,slope=.025,width=6.,depth=.32;
    const auto normal=[&](double h){return std::pow(h,2./3.)*std::sqrt(slope)/n;};
    const double speed=normal(depth),full=width*.8*normal(.8);
    const double q=flood?2.*full:width*depth*speed;
    Solver solver(g,bed,[&](double x,double z,const auto &b) {
        return b.bed_y<6.-slope*x+.1?State{depth,depth*speed,0.}:State{};
    });
    Source s;
    s.flow_m3s=q; s.vx_m_s=flood?normal(.8):speed;
    for (int j=13;j<=18;++j) s.cells.push_back({0,j,1});
    const std::vector<Source> sources{s};
    std::array<Series,4> stats;
    double worst=0,spill=0,bank_volume=0,head_error=0;
    const auto &a=solver.audit();
    for (int i=1;i<=(flood?50:220)*rate;++i) {
        const double target=double(i)/rate;
        std::array<double,4> v{};
        while (a.elapsed_s<target) {
            const double dt=solver.step(target-a.elapsed_s,sources);
            for (int k=0;k<4;++k) for (int row=0;row<32;++row)
                v[k]+=dt*solver.discharges()[row*128+24+k*24].east;
            if (flood) for (int col=0;col<128;++col)
                spill+=dt*(std::max(0.,solver.discharges()[18*128+col].south)+std::max(0.,-solver.discharges()[12*128+col].south));
            worst=std::max(worst,a.residual_m3()/std::max(1.,a.initial_m3+a.injected_m3));
        }
        if (i>160*rate) for (size_t k=0;k<v.size();++k) stats[k].add(v[k]*rate);
        if (flood) {
            double stored=0.;
            for (int j=0;j<32;++j) if (j<13 || j>18)
                for (int x=0;x<128;++x) stored+=solver.cells()[j*128+x].h;
            bank_volume=std::max(bank_volume,stored);
        }
    }
    if (!flood) {
        double error=0,cv=0,head0=0,head=0,loss=0;
        for (auto &v:stats) {
            cv=std::max(cv,v.cv());
            error=std::max(error,std::abs(v.mean()/q-1.));
        }
        for (int x=24;x<=96;++x) {
            double sum=0,weight=0,friction=0;
            for (int j=0;j<32;++j) {
                const int k=j*128+x;
                const auto &p=solver.cells()[k];
                if (p.h<=0) continue;
                // 先除后平方。近干滩地的 h² 可能下溢，不能把 0/0 藏进 max。
                // 回流携带负向能量通量，摩阻耗散则始终为正。
                const double speed=std::hypot(p.hu/p.h,p.hv/p.h);
                const double u2=speed*speed;
                sum+=p.hu*(solver.bed()[k].bed_y+p.h+u2/(2*gravity));
                friction+=n*n*speed*u2/std::cbrt(p.h);
                weight+=p.hu;
            }
            if (!(weight>0) || !std::isfinite(sum+friction))
                throw std::runtime_error("invalid moving energy flux");
            head=sum/weight;
            if (x==24) head0=head;
            else loss+=friction/weight;
            head_error=std::max(head_error,std::abs(head+loss-head0));
        }
        std::printf("W1 flume bend=%d Qin=%.8g Q_error=%.9g CV=%.9g head_residual_m=%.9g "
                    "head_drop_m=%.9g friction_m=%.9g rel=%.9g\n",
            int(curved),q,error,cv,head_error,head0-head,loss,worst);
        // 弯道收扩和局部水跃可另外耗能。单独量出差额，不将其倒算进等效糙率。
        check(cv<=.02 && error<=.02 && std::isfinite(head_error) && loss>0 && head0-head>=loss-.02 &&
              (curved || head_error<=.02),
            "W1 恒流斜槽/变断面急弯与直槽能量线");
    } else {
        std::printf("W1 flood Q=%.9g Qbank=%.9g gross_spill_m3=%.9g bank_peak_m3=%.9g rel=%.9g\n",
            q,full,spill,bank_volume,worst);
        check(q>full && spill>0 && bank_volume>0,"W1 超满岸洪水确实越岸并占用滩地库存");
    }
    check(!a.negative_depth_events && !a.nan_inf_events && !a.clamped_volume_m3 && worst<=1.e-8,"W1 合成通量守恒");
}

// Δz=0.16 m 大于 h 的非零流量平衡。如果把连续坡一律当床阶，面出流会退化成干边通量。
void moving_balance() {
    struct Incline final : DynamicBedSampler {
        uint64_t terrain_version() const override {return 1;}
        DynamicBedSample sample(double x,double) const override {
            return swe_a3_checks::Terrain::land(10.-.08*x);
        }
    } bed;
    Grid grid{32,4,2.};
    grid.west=grid.east=Boundary::periodic;
    grid.period_drop_x_m=grid.columns*grid.cell_m*.08;
    const double h=.12;
    const double q=h*std::pow(h,2./3.)*std::sqrt(.08)/.035;
    Solver s(grid,bed,[&](double,double,const auto &){return State{h,q,0.};});
    double worst=0,head=0;
    while (s.audit().elapsed_s<60) {
        s.step(std::min(.1,60.-s.audit().elapsed_s));
        for (size_t i=0;i<s.cells().size();++i) {
            const auto u=s.cells()[i];
            const double energy=s.bed()[i].bed_y+u.h+std::pow(u.hu/u.h,2)/(2.*gravity);
            const double reference=10.+h+std::pow(q/h,2)/(2.*gravity);
            head=std::max(head,std::abs(energy+.08*2.*(i%32+.5)-reference));
            worst=std::max(worst,std::abs(s.discharges()[i].east/(2.*q)-1.));
        }
    }
    std::printf("W1 moving Q_error=%.12g head_error_m=%.12g residual_m3=%.12g\n",worst,head,s.audit().residual_m3());
    check(worst<=.02 && head<1.e-8 && s.audit().residual_m3()<1.e-8,"W1 逐面保持陡坡等流与总能量线");
}

void resistance(const MacroTerrain &terrain,const Field &field) {
    const auto &r=field.body->reaches.at(4);
    double worst=0;
    for (int j:{224,227,250}) {
        const auto &s=r.stations[j];
        const double x=2*std::floor(s.x/2)+1,z=2*std::floor(s.z/2)+1;
        HydraulicSite a;
        a.bed=terrain.bed->sample_cell(x,z,2.);
        a.zone=0;
        const auto sf=field.body->sample_surface(x,z);
        const auto axis=ib::sample_river_axis(r,sf.reach_s_m);
        const double grain_mm=r.stations[axis.next-1].d50_mm*(1-axis.fraction)+r.stations[axis.next].d50_mm*axis.fraction;
        const double k=std::clamp(sf.chan_valley_w,0.,1.)*std::pow(grain_mm*.001/2.5,2)/gravity;
        const auto &drag=a.bed.drag;
        check(k>0 && std::abs(drag.grain_k/k-1.)<1.e-12 && drag.pool_n2>0 && drag.bankfull_m>0,
              "W1 真实颗粒项不含深潭倍率");
        FaceProfile p;
        p.connect(a,a,true,0,1,256);
        const double d=drag.bankfull_m;
        for (double h:{.02,.2,1.,3.,d*.5,d,d*2}) {
            const auto v=p.at(a.bed.bed_y+h,a.bed.bed_y+h);
            const auto single=p.at(a.bed.bed_y+h);
            const double fine=std::pow(h,2./3.)/a.bed.resistance(h);
            const double macro=std::pow(v.radius_m,2./3.)/v.manning_n;
            const double err=std::max(std::abs(macro/fine-1.),std::abs(std::pow(single.radius_m,2./3.)/single.manning_n/fine-1.));
            worst=std::max(worst,err);
            check(err<1.e-9,"W1 L0/L1 同湿带输水能力一致");
            const double pool=std::pow(a.bed.resistance(h),2)-std::pow(a.bed.manning_n,2)-k/std::pow(h,5./3.);
            check(std::abs(pool/drag.pool_n2-std::min(1.,std::pow(d/h,5./3.)))<1.e-10,
                  "W1 深潭损失浅水封顶，满岸以上按相对淹没衰减");
        }
        // 水位势差顺坡，受侧的局部湿带却较深。反向顶托时供侧交换。
        ZoneDatum upstream,downstream;
        upstream.span=downstream.span=2.;
        upstream.flat=downstream.flat=a.bed.bed_y+3.;
        upstream.points[0].delta=-.75f;
        downstream.points[1].delta=.5f;
        p.attach(&upstream,&downstream);
        const double y=a.bed.bed_y;
        const auto forward=p.at(y+1.,y+.9),back=p.at(y+1.,y+1.1);
        check(std::abs(forward.radius_m-.25)<1.e-10 && std::abs(back.radius_m-1.6)<1.e-10,
              "W1 坡面输水能力只取供侧可过流湿带，反向顶托时翻转");
    }
    std::printf("W1 bands max_relative=%.12g\n",worst);
}

// 逐时比较同一个南口坝的两种操作。截取离边界有余量的实床，北侧截断，不补来流。
// “与继续关闸的差”能区分尚未到达的泄流波和原本就在排空的坝下库存。
void gate_trace(const Field &field,const MacroTerrain &terrain,bool thalweg) {
    WaterfallFlow falls;
    falls.add_island(*field.opening);
    const auto pos=std::find_if(falls.falls.begin(),falls.falls.end(),[](const auto &q){return q.reach==0;});
    if (pos==falls.falls.end()) throw std::runtime_error("no reference outlet");
    const auto &f=*pos;
    const double x=f.x-14.*f.nx,z=f.z-14.*f.nz;
    const double center=terrain.bed->sample_cell(2*std::floor(x/2)+1,2*std::floor(z/2)+1,2.).bed_y;
    double sill=center;
    const int half=std::max(1,int(std::ceil(.5*f.width)));
    if (thalweg) for (int k=-half;k<=half;++k) {
        const double offset=.5*f.width*k/half;
        const double px=2*std::floor((x-offset*f.nz)/2)+1,pz=2*std::floor((z+offset*f.nx)/2)+1;
        const auto bed=terrain.bed->sample_cell(px,pz,2.);
        if (bed.holds_water()) sill=std::min(sill,bed.bed_y);
    }
    std::printf("W1 gate thalweg=%d center=%.10f sill=%.10f\n",int(thalweg),center,sill);
    Grid g{64,96,2.,2*std::floor(f.x/2)-64,2*std::floor(f.z/2)-10};
    std::ofstream out(directory/(thalweg?"gate.csv":"gate-old-sill.csv"));
    out.exceptions(std::ios::badbit|std::ios::failbit);
    out.precision(15);
    out<<"reopen,t,rim,volume,residual,head_above_sill,gate_exit,lip_h\n";
    for (bool reopen:{false,true}) {
        Solver solver(g,*terrain.bed,[&](double x,double z,const auto &bed) {
            return terrain.initial_column(x,z,bed,nullptr);
        });
        std::vector<double> bed;
        for (const auto &b:solver.bed()) bed.push_back(b.bed_y);
        WaterWorks work;
        double worst=0;
        const auto &a=solver.audit();
        for (int i=1;i<=60*rate;++i) {
            const double target=double(i)/rate,old=a.out_m3();
            double gate=0;
            while (a.elapsed_s<target) {
                const double dt=solver.step(target-a.elapsed_s);
                for (int k=0;k<g.columns;++k) gate-=dt*solver.discharges()[int((-36561-g.north_m)/2)*g.columns+k].south;
                worst=std::max(worst,a.residual_m3()/a.initial_m3);
            }
            const int upstream=int((-36555-g.north_m)/2)*g.columns+32;
            out<<reopen<<','<<target<<','<<(a.out_m3()-old)*rate<<','<<a.current_m3<<','<<worst<<','
               <<bed[upstream]+solver.cells()[upstream].h-sill<<','<<gate*rate<<','
               <<solver.cells()[int((-36571-g.north_m)/2)*g.columns+32].h<<'\n';
            if (i==rate) {
                work.dams.emplace(1,TemporaryDam{x,z,std::atan2(f.nz,f.nx)+1.5707963267948966,
                    3*f.width,4.,center+6,0.,f.width,sill});
                DamBedSampler(*terrain.bed,work).apply(solver,bed);
            }
            if (i==21*rate && reopen) {
                work.dams.at(1).gate_open=1.;
                DamBedSampler(*terrain.bed,work).apply(solver,bed);
            }
        }
        check(worst<=1.e-8 && !a.nan_inf_events && !a.negative_depth_events,"W1 南口开关闸控制体水量守恒");
    }
}

void run() {
    std::filesystem::create_directories(directory);
    moving_balance();
    Field f;
    const auto terrain=f.bed();
    gate_trace(f,terrain,true);
    gate_trace(f,terrain,false);
    resistance(terrain,f);
    census(f);
    compare(f,"east",{{4,224,45310,-17446},{4,227,45290,-17430},{4,250,45241,-17277}});
    for (bool curved:{false,true}) flume(curved,false);
    flume(false,true);
    std::ofstream stream(directory/"control.csv");
    stream.precision(15);
    stream<<"reach,station,t,Qin,Qsection,V,peak_bank,relative\n";
    for (auto [r,i]:{std::pair{4,224},{4,227},{0,85},{10,281}})
        controlled(f,terrain,r,i,stream);
    compare(f,"lake",{{-1,0,44830,-19030}});
    for (int r:{0,10}) {
        const auto &reach=f.body->reaches.at(r);
        const int i=int(reach.stations.size())*2/3;
        const auto &st=reach.stations[i];
        compare(f,"reach"+std::to_string(r),{{r,i,st.x,st.z}});
    }
    check(swe_c2_checks::still()<=1.e-9,"W1 600 秒静湖漂移 ≤ 1 nm");
}
} // namespace water_v2_1

void test_water_v2_1_hydraulics() {
    try { water_v2_1::run(); }
    catch (const std::exception &e) {check(false,std::string("V2-1 水力诊断失败 ")+e.what());}
}
