namespace water_r1_checks {
using namespace swe;
namespace ib=skyisle::island;
using Field=hydro_recalc_checks::Field;
constexpr size_t budget=384ull<<20;
double origin(double x) {return std::round(x/32.)*32.-256.;}

void advance(TiledMacroWater &m,double seconds,double &error,double limit=.125) {
    const double until=m.audit().elapsed_s+seconds;
    while (m.audit().elapsed_s<until) {
        const auto step=m.step(std::min(limit,until-m.audit().elapsed_s));
        if (step.waiting_for_tiles) {std::this_thread::sleep_for(std::chrono::milliseconds(2));continue;}
        conduit_checks::inspect(m,error);
    }
}

// 整格矩形渠道。弯道横向移动格心，纵向每米仍落 4 cm；不向求解器传入坡降或方向。
struct Channel : DynamicBedSampler {
    bool bend=false;
    uint64_t terrain_version() const override {return 87;}
    double axis(double x) const {
        return 15.+(bend ? 2.*std::round(3.*std::sin(6.283185307179586*x/128.)) : 0.);
    }
    bool wet(double x,double z) const {return std::abs(z-axis(x))<3.;}
    DynamicBedSample sample(double x,double z) const override {
        if (x<0 || x>=1024 || z<0 || z>=32) return {};
        auto b=swe_a3_checks::Terrain::land(wet(x,z)?.04*(1024.-x):55.);
        b.blocked={x<2,false,z<2,z>30};
        return b;
    }
};

double normal_depth() {
    double lo=0.,hi=2.;
    for (int i=0;i<60;++i) {
        const double h=(lo+hi)/2.;
        if (6.*h*std::pow(6.*h/(6.+2.*h),2./3.)*.2/.035<4.) lo=h;
        else hi=h;
    }
    return hi;
}

void curves(const TiledMacroWater &m) {
    double inverse=0.,direct=0.,derivative=0.;
    int count=0;
    for (auto key:m.loaded()) {
        const auto &tile=*m.tile(key);
        for (const auto &zone:tile.zones()) if (const auto &d=zone.datum) {
            ++count;
            const auto &curve=zone.storage;
            for (int i=0;i<=160;++i) {
                const double eta=curve.floor()+i*.025;
                const auto v=curve.volume(eta);
                const auto level=curve.level(v);
                inverse=std::max(inverse,std::abs(level.stage_m-eta));
                double exact=0.,a=0.;
                for (int j=0;j<256;++j) {
                    const double x=key.west()+32*(zone.cell%16)+2*(j%16)+1,z=key.north()+32*(zone.cell/16)+2*(j/16)+1;
                    if (tile.zone_at(x,z)!=int(&zone-tile.zones().data())) continue;
                    const double delta=d->points[j].delta;
                    const double h=eta+d->weight(eta)*delta-m.cache().terrain().bed->sample(x,z).bed_y;
                    exact+=4.*std::max(0.,h);
                    if (h>0.) a+=4.*(eta>=d->flat && eta<d->flat+d->span ? 1.-delta/d->span : 1.);
                }
                direct=std::max(direct,std::abs(v-exact)/std::max(1.,exact));
                if (i && std::abs(eta-d->flat)>1.e-10 && std::abs(eta-d->flat-d->span)>1.e-10)
                    derivative=std::max(derivative,std::abs(a-level.surface_m2));
            }
        }
    }
    std::printf("curves sloped=%d inverse=%.12g integral=%.12g area=%.12g\n",count,inverse,direct,derivative);
    check(count>=32 && inverse<=1.e-12 && direct<=1.e-12 && derivative<1.e-9,"R1 分段库容反解、细格积分和过渡段有效面积");
}

void channels(bool curved) {
    JobPool pool;pool.start(8);
    auto b=std::make_shared<Channel>();
    b->bend=curved;
    const double h=normal_depth();
    TiledMacroWater m({b,{},[=](double x,double z,const auto &){return b->wet(x,z)?h:0.;}},pool,budget,0.);
    m.load({0,0});m.load({1,0});
    curves(m);
    swe_c2_checks::Check audit;
    int dry=0,thin=0;
    double spill=0.,worst_q=0.,min_depth=100.;
    auto sample=[&] {
        double over=0.;
        for (int x=1;x<1024;x+=2) for (int z=1;z<32;z+=2) {
            const auto q=m.read(x,z).value();
            if (!b->wet(x,z)) over+=4.*q.depth_m;
            else {
                dry+=q.depth_m<=.02;
                thin+=q.depth_m>0. && q.depth_m<=.02;
                min_depth=std::min(min_depth,q.depth_m);
            }
        }
        spill=std::max(spill,over);
    };
    auto run=[&](double until,bool steady,bool returning) {
        while (m.audit().elapsed_s<until) {
            const auto step=m.step(std::min(.5,until-m.audit().elapsed_s),{},{{0,12,2,18,4}});
            if (step.waiting_for_tiles) throw std::runtime_error("斜槽意外跨界");
            audit.scan(m);
            if (steady && m.audit().elapsed_s>=540.) {
                for (int x=32;x<1024;x+=32) worst_q=std::max(worst_q,std::abs(m.macro_discharge(x,true)/4.-1.));
                double out=0.;
                for (auto &o:m.outlets()) out+=o.flow_m3s;
                worst_q=std::max(worst_q,std::abs(out/4.-1.));
            }
            if (steady || returning) sample();
        }
        audit.ownership(m);
    };
    run(600.,true,false);
    std::printf("channel bend=%d h0=%.7f q_error=%.10g dry=%d min_h=%.9g spill=%.12g rel=%.12g\n",
        int(curved),h,worst_q,dry,min_depth,spill,audit.worst);
    check(worst_q<=.05 && !dry && !spill && audit.worst<=1.e-8,"R1 600 秒纯宏观 31 个共享断面及下游出流");
    m.activate(0,0);run(900.,false,false);
    m.activate(608,0);run(1200.,false,false);
    m.set_window_memory_slots(0);
    m.activate(0,0);
    const auto t=m.transfer();
    dry=thin=0;spill=0.;min_depth=100.;
    sample();
    run(1320.,false,true);
    std::printf("margin bend=%d shallow_samples=%d\n",int(curved),thin);
    std::printf("cold bend=%d cached=%d projected=%d dry=%d min_h=%.8g spill=%.12g balance=%.12g rel=%.12g\n",
        int(curved),t.cached_zones,t.slope_zones,dry,min_depth,spill,t.max_error_m3,audit.worst);
    check(!t.cached_zones && t.slope_zones>0 && !t.slots && t.max_error_m3<=1.e-12,"R1 清空记忆逐区守恒展开");
    check(!dry && !spill && audit.worst<=1.e-8,"R1 强制冷返首帧及 120 秒全程无干断、漫岸和重记");
}

void history() {
    JobPool pool;pool.start(4);
    auto bed=std::make_shared<Channel>();
    TiledMacroWater m({bed,{},[bed](double x,double z,const auto &){return bed->wet(x,z)?.3:0.;}},pool,budget,0.);
    swe_c2_checks::Check audit;
    for (int i=0;i<=16;++i) {
        m.activate(32.*i,0.);
        audit.ownership(m);
    }
    m.activate(0.,0.);
    audit.ownership(m);
    const auto t=m.transfer();
    std::printf("history slots=%d bytes=%zu cached=%d volume_error=%.12g\n",t.slots,t.bytes,t.cached_zones,t.max_error_m3);
    check(t.slots==16 && t.bytes<=16ull*1024*1024 && t.cached_zones==16 && t.max_error_m3<=1.e-12,
        "R1 默认缓存装满十六个窗口后可回访最早一窗");
}

void regimes() {
    // 同一总面积下，湿邻格缓慢退水，验证两个转折点均连续且左右导数一致。
    DrainShaftState s;
    s.area_m2=3.141592653589793;
    s.equiv_diameter_m=2.;
    const auto rate=[&](double ratio) {
        s.wet_rim={{0.,0.,0.,ratio*s.equiv_diameter_m,1,0}};
        s.limit(100.,Grid{}.gravity_m_s2);
        return s.flow_m3s;
    };
    for (double t:{.45,1.5}) {
        const double e=1.e-6;
        const double left=rate(t-e),mid=rate(t),right=rate(t+e);
        check(std::abs((left-mid+right-mid)/e)<.001,"R1 三态泄流在切换点一阶连续");
    }
    const auto shafts=DrainShaft::cluster({{0,0},{1,1},{2,1}},2.,0.,0.,[](int i,int j) {
        return (i || j) && !(j==1 && (i==1 || i==2)) && !(i<0 && !j);
    });
    check(shafts.size()==1 && shafts.front().state.area_m2==8.,"R1 角点不连通，接触真实海岸的开口不当作底孔");
}

void barrier() {
    auto b=std::make_shared<Channel>();
    JobPool pool;pool.start(4);
    TiledMacroWater m({b},pool,budget,0.);
    m.load({0,0});m.load({1,0});
    WaterWorks w;
    constexpr double crest=26.48;
    w.dams.emplace(1,TemporaryDam{512,16,1.5707963267948966,24,4,crest,0,4,{}});
    w.revision=1;w.next_id=2;w.bed_version=1;
    m.install(w);
    swe_c2_checks::Check audit;
    double leaked=0.,first=0.,time=0.,level=0.,range=0.;
    int flat=0;
    while (m.audit().elapsed_s<3100. && (!time || m.audit().elapsed_s<time+30.)) {
        const double y=m.read(509,15)->stage_m;
        const double now=m.audit().elapsed_s;
        const bool pause=now>=500. && now<2100.;
        const auto step=m.step(std::min(.25,(pause?2100.:now<500.?500.:3100.)-now),
                              pause?std::vector<swe::WaterPoint>{}:std::vector<swe::WaterPoint>{{397,15,4.}});
        if (step.waiting_for_tiles) throw std::runtime_error("斜槽水坝意外跨界");
        audit.scan(m);
        const auto h=std::abs(m.macro_discharge(512,true));
        if (!time && y<=crest) leaked+=h*step.dt;
        if (h>0 && !time) {first=y;time=m.audit().elapsed_s;}
        if (now<2100. && m.audit().elapsed_s==2100.) {
            level=m.read(509,15)->stage_m;
            double lo=level,hi=level;
            for (int x=431;x<=509;x+=2) {
                const auto r=m.read(x,15).value();
                lo=std::min(lo,r.stage_m);
                hi=std::max(hi,r.stage_m);
                flat+=r.profile_weight==0. && r.depth_m>0.;
            }
            range=hi-lo;
        }
    }
    std::printf("dam level=%.9g range=%.10g flat=%d leak=%.12g over_s=%.4f head=%.8g crest=%.6f rel=%.12g\n",
        level,range,flat,leaked,time,first,crest,audit.worst);
    check(level<crest && level>crest-1.5 && flat==40 && range<.05,"R1 坝前斜槽转入水平库区");
    check(!leaked && first>crest && time>2100. && audit.worst<=1.e-8,"R1 越顶前无泄流、越顶后自然起流");
}

void shafts(const Field &f) {
    JobPool pool;pool.start(8);
    const auto terrain=f.bed();
    const auto depth=[&](double x,double z) {
        const auto sf=f.body->sample_surface(x,z);
        return island_body_water_at(*f.opening,x,z,sf,sf.ground_y);
    };
    const int lake=depth(44720,-19390).lake;
    double sx=0.,sz=0.,best=1.e20,dx14=0.,dz14=0.,near14=1.e20;
    // 在同一湖的浅滩找完整的 16 m 孔周；用编辑前的 32 个湿邻格选址。
    for (int i=0;i<64;++i) for (int r=8;r<=1800;r+=8) {
        const double angle=i*6.283185307179586/64;
        const double x=2.*std::round((44720.+r*std::cos(angle))*.5);
        const double z=2.*std::round((-19390.+r*std::sin(angle))*.5);
        const auto center=depth(x,z);
        if (center.lake!=lake) break;
        if (std::abs(center.depth-14.)<near14) {
            dx14=x;dz14=z;near14=std::abs(center.depth-14.);
        }
        if (center.depth>3.) continue;
        int count=0;
        double sum=0.;
        for (int t=-7;t<8;t+=2) for (int sign:{-9,9}) for (bool along:{false,true}) {
            auto w=depth(x+(along?t:sign),z+(along?sign:t));
            if (w.lake==lake && w.depth>.02) {sum+=w.depth;++count;}
        }
        const double diff=std::abs(sum/32.-1.);
        if (count==32 && diff<best) {sx=x;sz=z;best=diff;}
    }
    std::printf("lake id=%d deep=%.6f shallow_x=%g shallow_z=%g error=%.6g\n",lake,depth(44720,-19390).depth,sx,sz,best);
    if (lake<0 || best>.6) throw std::runtime_error("没有找到实测浅滩");
    TiledMacroWater original(terrain,pool,budget,0.);
    original.activate(origin(44720),origin(-19390));
    for (int which:{4,12,-4,-12,16}) {
        const int side=std::abs(which);
        const double x=side==16?sx:which<0?dx14:44720.,z=side==16?sz:which<0?dz14:-19390.,r=.5*side;
        if (which==-4 || side==16) original.activate(origin(x),origin(z));
        auto edits=std::make_shared<const MacroTerrainEdits>(MacroTerrainEdits{}.punch(*f.body,{x-r,z-r,x+r,z+r}));
        std::set<swe::TileKey> keys;
        for (int i:{-1,1}) for (int j:{-1,1}) keys.insert(swe::TileKey::at(x+i*r,z+j*r));
        auto m=original.with_bed(f.bed(edits),keys);
        double error=0.;
        auto test=[&](const char *owner) {
            const auto before=m->audit().rim_outflow_m3;
            advance(*m,.001,error,.001);
            const auto frame=m->snapshot();
            if (frame.drain_shafts().size()!=1) throw std::runtime_error("底孔分量数错误");
            const auto &s=frame.drain_shafts().front();
            const double speed=std::sqrt(2.*Grid{}.gravity_m_s2*s.mean_depth_m);
            const double cap=.62*s.area_m2*speed;
            if (which<0) check(std::abs(s.mean_depth_m-14.)<.2,"R1 同湖实际 14 米等深线工况");
            const double q=(m->audit().rim_outflow_m3-before)/.001;
            const double u=std::clamp((s.submergence_ratio-.45)/1.05,0.,1.);
            const double limit=s.raw_flow_m3s-u*u*(3.-2.*u)*std::max(0.,s.raw_flow_m3s-cap);
            std::printf("shaft side=%d owner=%s x=%.3f z=%.3f id=%llu area=%.6g D=%.8g wet=%zu h=%.10g S=%.9g regime=%d raw=%.10g cap=%.10g Q=%.10g debit=%.10g limit=%.10g speed=%.10g radius=%.10g rel=%.12g\n",
                side,owner,s.x,s.z,s.id,s.area_m2,s.equiv_diameter_m,s.wet_rim.size(),s.mean_depth_m,s.submergence_ratio,
                int(s.regime),s.raw_flow_m3s,cap,s.flow_m3s,q,limit,s.jet_speed_m_s,s.jet_radius_m,error);
            check(s.area_m2==side*side && s.x==x && s.z==z && s.wet_rim.size()==2*side,"R1 贯穿孔实测面积、中心和湿面轮廓");
            check(std::abs(s.flow_m3s-limit)<.001*limit && std::abs(q-s.flow_m3s)<1.e-7*std::max(1.,q) && error<=1.e-8,
                  "R1 通量按阶段平滑封顶且与实测外排账一致");
            if (side==4)
                check(s.regime==DrainRegime::SubmergedOrifice && s.submergence_ratio>2.5 &&
                      std::abs(q/cap-1.)<=.03 && std::abs(speed-s.jet_speed_m_s)<1.e-12,"R1 深湖 4 米孔托里拆利封顶与底喷速度");
            else if (side==12)
                check(s.regime==DrainRegime::AirCoreVortex && s.submergence_ratio>.5 && s.submergence_ratio<1.5 &&
                      q>cap && q<s.raw_flow_m3s,"R1 深湖 12 米孔平滑吸气漩涡");
            else check(s.regime==DrainRegime::FreeFallShaft && s.submergence_ratio<.2 && s.flow_m3s==s.raw_flow_m3s,
                       "R1 浅湖大孔维持自由跌水");
            DynamicWaterSnapshot snapshot;
            snapshot.drain_shafts=frame.drain_shafts();
            snapshot.grid.west_m=x+1024.;
            WaterfallFlow falls;
            falls.update(1,frame.rim_outlets(),1.,&snapshot,f.body.get());
            const auto jets=std::count_if(falls.falls.begin(),falls.falls.end(),[&](const auto &v){
                return v.kind==StreamKind::CircularJet && v.shaft_jet && v.shaft_id==s.id && v.flow==s.flow_m3s &&
                       v.speed==s.jet_speed_m_s && v.radius_m==s.jet_radius_m && v.landing.kind==LandingKind::CloudSea;
            });
            check(jets==(side==16?0:1) && (side==16 || falls.falls.size()==1),"R1 深孔仅发布同源圆形喷柱，浅孔不生成底喷");
        };
        test("fine");
        if (which==4) {
            m->activate(origin(x),-19392.);
            test("split");
        }
        m->sleep();
        test("macro");
    }
}

struct Bend {
    static constexpr double x=45290,z=-17430;
    double wx=origin(x),wz=origin(z);
    std::vector<int> bank,outer;
    std::vector<std::pair<int,double>> section;
    int thalweg=-1;
    bool along_x=false;
    double sign=1;
    Bend(const Field &f) {
        const auto sf=f.body->sample_surface(x,z);
        const auto &r=f.body->reaches.at(sf.reach_id);
        double best=1.e20,arc=0.;
        for (double s=0;s<r.length_m;s+=.5) {
            const auto a=ib::sample_river_axis(r,s);
            const double d=std::hypot(a.x-x,a.z-z);
            if (d<best) {best=d;arc=s;}
        }
        const auto a=ib::sample_river_axis(r,arc);
        along_x=std::abs(a.nz)>=std::abs(a.nx);
        sign=(along_x ? a.nz : -a.nx)>=0 ? 1. : -1.;
        const auto pre=ib::sample_river_axis(r,std::max(0.,arc-24.));
        const auto post=ib::sample_river_axis(r,std::min(r.length_m,arc+24.));
        const double curve=(post.x+pre.x-2.*a.x)*a.nx+(post.z+pre.z-2.*a.z)*a.nz;
        std::printf("bend reach=%d arc=%.3f x=%.4f z=%.4f offset=%.4f nx=%.5f nz=%.5f curvature=%.6f\n",
                r.id,arc,a.x,a.z,best,a.nx,a.nz,curve);
        double low=1.e20;
        for (int i=0;i<65536;++i) {
            const double px=wx+2*(i%256)+1,pz=wz+2*(i/256)+1;
            if (std::hypot(px-x,pz-z)>64.) continue;
            const auto s=f.body->sample_surface(px,pz);
            if (!s.land) continue;
            const auto wet=island_body_water_at(*f.opening,px,pz,s,s.ground_y);
            if (!wet.depth) {
                bank.push_back(i);
                const auto axis=ib::sample_river_axis(r,std::clamp(s.reach_s_m,0.,r.length_m));
                if (((px-axis.x)*axis.nx+(pz-axis.z)*axis.nz)*curve<0) outer.push_back(i);
            }
            if ((along_x ? std::abs(px-a.x) : std::abs(pz-a.z))<1. && std::hypot(px-a.x,pz-a.z)<=18.) {
                section.emplace_back(i,s.ground_y);
                if (s.ground_y<low) {low=s.ground_y;thalweg=i;}
            }
        }
        if (thalweg<0 || outer.empty()) throw std::runtime_error("弯道测站为空");
    }
    double observe(const TiledMacroWater &m,const char *phase,bool detailed=false,double *outer_volume=nullptr) const {
        const auto &fine=*m.fine();
        double flow=0.,dry=0.,wet=0.,peak=0.;
        for (const auto &[i,y]:section) {
            const auto &s=fine.cells()[i];
            flow+=2.*sign*(along_x ? s.hu : s.hv);
            if (detailed) std::printf("section phase=%s x=%.0f z=%.0f natural=%.9f bed=%.9f h=%.9f\n",phase,
                wx+2*(i%256)+1,wz+2*(i/256)+1,y,fine.bed()[i].bed_y,s.h);
        }
        for (int i:bank) if (fine.cells()[i].h>.02) dry+=4.*fine.cells()[i].h;
        for (int i:outer) if (fine.cells()[i].h>.02) {
            wet+=4.*fine.cells()[i].h;
            peak=std::max(peak,fine.cells()[i].h);
        }
        const double h=fine.cells()[thalweg].h;
        if (outer_volume) *outer_volume=wet;
        std::printf("bend_sample phase=%s t=%.5f h=%.8f flow=%.8f outer_m3=%.9f dry_m3=%.9f outer_peak=%.8f rel=%.12g\n",
            phase,m.audit().elapsed_s,h,flow,wet,dry,peak,m.audit().residual_m3()/std::max(1.,m.audit().initial_m3));
        return h;
    }
};

void bend(const Field &f) {
    JobPool pool;pool.start(8);
    const auto terrain=f.bed();
    TiledMacroWater m(terrain,pool,budget,0.);
    Bend b(f);
    m.activate(b.wx,b.wz);
    double error=0.;
    b.observe(m,"opening",true);
    for (int i=1;i<=12;++i) {
        advance(m,10.,error);
        b.observe(m,"hold",i==12);
    }
    const double last=b.observe(m,"leave");
    m.activate(origin(44720),origin(-19390));
    for (int i=0;i<6;++i) {
        advance(m,30.,error);
        std::printf("away t=%g tiles=%zu\n",m.audit().elapsed_s,m.loaded().size());
    }
    const auto frame=m.snapshot();
    TiledMacroWater empty(terrain,pool,budget,0.);
    for (bool cold:{false,true}) {
        auto &run=cold?empty:m;
        if (cold) {run.restore(frame);run.set_window_memory_slots(0);}
        const double px=b.wx+2*(b.thalweg%256)+1,pz=b.wz+2*(b.thalweg/256)+1;
        const double before=run.read(px,pz).value().depth_m;
        run.activate(b.wx,b.wz);
        const auto t=run.transfer();
        double outer=0.;
        const double first=b.observe(run,cold?"cold0":"hot0",true,&outer);
        check((cold ? t.cached_zones==0 && t.slope_zones>0 && !t.slots : t.cached_zones>0) &&
              t.bytes<=16ull*1024*1024 && t.max_error_m3<=1.e-12,"R1 回访路径、记忆预算和逐区交接残差");
        check(std::abs(last-first)<.5 && outer<.5*(cold?544.372736197:825.342481654),
              "R1 回访首帧弯道跳变小于半米且外岸库存较旧版至少减半");
        std::printf("return cold=%d cached=%d slopes=%d jump=%.8f balance=%.12g same_time=%.12g macro_h=%.9f\n",
            int(cold),t.cached_zones,t.slope_zones,std::abs(last-first),t.max_error_m3,std::abs(before-first),before);
        check(std::abs(before-first)<(cold?1.e-9:.05),"R1 同一时刻的宏观交接到精细水位连续");
        for (int i=1;i<=12;++i) {
            advance(run,10.,error);
            const double h=b.observe(run,cold?"cold":"hot",i==12,&outer);
            check(h>.02 && outer<.5*(cold?544.372736197:825.342481654),"R1 弯道连续有水且外岸无旧版漫流脉冲");
        }
    }
    std::printf("bend_end worst=%.12g\n",error);
    check(error<=1.e-8,"R1 实岛往返水量守恒");
}

void scan(const Field &f) {
    JobPool pool;pool.start(8);
    TiledMacroWater m(f.bed(),pool,5ull<<30,0.);
    struct Sample { double x,z; int reach,phase; };
    std::vector<Sample> sites;
    std::set<swe::TileKey> keys;
    int narrow=0,miss=0;
    for (const auto &r:f.body->reaches) {
        for (double s=0.;s<r.length_m;s+=8.) {
            const auto a=ib::sample_river_axis(r,s);
            const auto sf=f.body->sample_surface(a.x,a.z);
            if (!sf.land) continue;
            const auto w=island_body_water_at(*f.opening,a.x,a.z,sf,sf.ground_y);
            if (w.depth<=.02) continue;
            const double x=conduit_checks::center(a.x),z=conduit_checks::center(a.z);
            const auto &st=r.stations.at(a.next-1);
            if (st.w_bf_m>=3. && st.w_bf_m<=8.) {
                ++narrow;
                const auto bed=m.cache().terrain().bed->sample_cell(x,z,2.);
                if (!bed.holds_water() || w.stage<=bed.bed_y+.02) ++miss;
            }
            sites.push_back({a.x,a.z,r.id,int(s/8)%4});
            keys.insert(swe::TileKey::at(x,z));
        }
    }
    WaterfallFlow falls;
    falls.add_island(*f.opening);
    for (const auto &a:falls.falls) keys.insert(swe::TileKey::at(a.x-2.*a.nx,a.z-2.*a.nz));
    std::printf("island samples=%zu keys=%zu narrow=%d missed=%d mouths=%zu\n",sites.size(),keys.size(),narrow,miss,falls.falls.size());
    size_t count=0;
    for (const auto k:keys) {
        m.load(k);
        if (++count%25==0) std::printf("load %zu/%zu mem=%zu\n",count,keys.size(),m.cache().stats().resident_bytes);
    }
    const auto measure=[&](const char *label) {
        const auto frame=m.snapshot();
        int wet=0,at[4]={},n[4]={},map_wet=0,raster_wet=0,mismatch=0,live=0,visible=0,water=0;
        int perennial=0,flowing=0,by_phase[4]={},wet_by_phase[4]={};
        std::map<std::pair<swe::TileKey,int>,MacroReading> representatives;
        const auto pixel=[&](double x,double z,double threshold) {
            auto q=frame.read(x,z);
            if (!q) return false;
            const auto &r=representatives.emplace(std::make_pair(q->tile,q->zone),*q).first->second;
            const double stage=r.stage_at(float(q->delta));
            mismatch+=stage!=q->stage_m;
            return stage-q->bed_m>=threshold;
        };
        std::map<int,std::pair<int,int>> reaches;
        for (const auto &p:sites) {
            const auto q=frame.read(p.x,p.z);
            const bool good=q && q->depth_m>.02;
            const auto now=m.read(p.x,p.z);
            live+=now && now->depth_m>.02;
            mismatch+=bool(now)!=bool(q) || (q && (q->depth_m!=now->depth_m || q->stage_m!=now->stage_m));
            map_wet+=pixel(p.x,p.z,.02);
            visible+=q && q->depth_m>=ISLAND_BODY_WET_DEPTH_M;
            water+=q && q->depth_m>0.;
            raster_wet+=pixel(8.*std::floor(p.x/8.)+5.,8.*std::floor(p.z/8.)+5.,ISLAND_BODY_WET_DEPTH_M);
            wet+=good;at[p.phase]+=good;++n[p.phase];
            if (!f.body->reaches.at(p.reach).is_ephemeral) {
                ++perennial;flowing+=good;
                ++by_phase[p.phase];wet_by_phase[p.phase]+=good;
            }
            auto &counts=reaches[p.reach];++counts.first;counts.second+=good;
        }
        std::printf("continuity phase=%s total=%zu wet=%d rate=%.8f bins=%d/%d,%d/%d,%d/%d,%d/%d\n",
            label,sites.size(),wet,wet/double(sites.size()),at[0],n[0],at[1],n[1],at[2],n[2],at[3],n[3]);
        for (const auto &[id,r]:reaches) std::printf("reach phase=%s id=%d total=%d wet=%d\n",label,id,r.first,r.second);
        std::printf("map phase=%s wet=%d live=%d pixels8=%d mismatches=%d reaches=%zu\n",
                    label,map_wet,live,raster_wet,mismatch,reaches.size());
        std::printf("fold phase=%s slope=%zu flat=%zu positive=%d visible=%d\n",
                    label,frame.sloped_zones(),frame.flat_zones(),water,visible);
        check(mismatch==0 && wet==map_wet && wet==live,"R1 宏观快照、实时读数及地图分区代表点还原一致");
        // V2-1 的供水来自当刻快慢库。不能要求临时山溪持续复现 ZIB1 历日湿点。
        // 保留全样本地图、四相位与逐河统计，连续率和分相位再单独检验常流河。
        std::printf("perennial phase=%s total=%d wet=%d ephemeral_total=%zu ephemeral_wet=%d bins=%d/%d,%d/%d,%d/%d,%d/%d\n",
            label,perennial,flowing,sites.size()-perennial,wet-flowing,wet_by_phase[0],by_phase[0],
            wet_by_phase[1],by_phase[1],wet_by_phase[2],by_phase[2],wet_by_phase[3],by_phase[3]);
        double low=1.,high=0.,min_perennial=1.,max_perennial=0.;
        for (int i=0;i<4;++i) {
            const double rate=double(at[i])/n[i];
            low=std::min(low,rate); high=std::max(high,rate);
            if (!by_phase[i]) throw std::runtime_error("R1 missing perennial phase");
            const double fraction=double(wet_by_phase[i])/by_phase[i];
            min_perennial=std::min(min_perennial,fraction);
            max_perennial=std::max(max_perennial,fraction);
        }
        check(flowing>.9*perennial && high-low<.03 && max_perennial-min_perennial<.03,
              "R1 常流河沿程连续率超过九成，常流及全部测点四相位差均小于三个百分点");
    };
    measure("opening");
    double worst=0.;
    double minimum=1.e30;
    for (int i=1;i<=18;++i) {
        advance(m,10.,worst,.5);
        std::printf("rim t=%d tiles=%zu steps=%llu worst=%.12g",i*10,m.loaded().size(),m.audit().steps,worst);
        for (const auto &f:falls.falls) {
            double q=0.;
            for (const auto &o:m.outlets()) if (std::hypot(o.x-f.x,o.z-f.z)<std::max(8.,f.width)) q+=o.flow_m3s;
            std::printf(" r%d=%.8g",f.reach,q);
            minimum=std::min(minimum,q);
        }
        std::printf("\n");
    }
    measure("final");
    check(narrow>0 && miss<231,"R1 实测窄槽格心漏采减少");
    check(falls.falls.size()==14 && minimum>0.,"R1 14 个天然河口各时刻均有出流");
    check(worst<=1.e-8,"R1 全岛水量守恒");
}
} // namespace water_r1_checks

void test_water_r1_folding() {
    using namespace water_r1_checks;
    try {
        const Field f(std::string(ZHOUZHU_SOURCE_DIR)+"/build/water-s1b-verification/inputs/hydro2/game/groups/6068/");
        history();
        regimes();
        channels(false);
        channels(true);
        barrier();
        check(swe_c2_checks::still()<1.e-9,"R1 跨窗静湖 600 秒水位漂移严格小于 1 nm");
        shafts(f);
        bend(f);
        scan(f);
    } catch (const std::exception &e) {check(false,std::string("R1: ")+e.what());}
}
