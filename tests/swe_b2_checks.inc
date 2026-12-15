// 用合成实床分别隔离动量、抽排与坝体，再在真实河口验证后台命令和三笔进出账。
namespace swe_b2_checks {
using namespace swe;
using swe_checks::Bed;
constexpr double half_pi=1.57079632679489661923;

struct Basin {
    Grid g;
    Bed bed;
    Solver solver;
    swe_checks::Run scan;
    std::vector<double> natural;
    std::vector<uint8_t> land;
    WaterWorks works;
    WaterWorkForcing forcing;
    double added=0;
    Basin(int cols,int rows, Bed b, const Solver::Initial &initial={})
        :g{cols,rows,2.},bed(std::move(b)),solver(g,bed,initial),scan(solver) {
        for (const auto &cell : solver.bed()) {
            natural.push_back(cell.bed_y);
            land.push_back(cell.holds_water());
        }
    }
    double time() const {return solver.audit().elapsed_s;}
    void source(WaterWorkSource s) {
        s.prepare(g,land,time(),works.sources.empty() ? nullptr : &works.sources.at(1));
        works.sources[1]=s;
        forcing=WaterWorkForcing(works,g,land);
    }
    void dam(const TemporaryDam *d) {
        const auto before=solver.audit();
        const auto cells=solver.cells();
        if (d) {
            d->validate(g,land);
            works.dams[2]=*d;
        } else works.dams.clear();
        ++works.bed_version;
        DamBedSampler sampler(bed,works);
        sampler.apply(solver,natural);
        bool same=before.current_m3==solver.audit().current_m3 && before.steps==solver.audit().steps &&
                  before.injected_m3==solver.audit().injected_m3 && before.elapsed_s==solver.audit().elapsed_s;
        for (size_t i=0;i<cells.size();++i) {
            const auto &a=cells[i], &b=solver.cells()[i];
            same=same && a.h==b.h && a.hu==b.hu && a.hv==b.hv;
        }
        check(same && solver.terrain_version()==works.bed_version,"换床版本递增，逐格 h、hu、hv 和历史账完全不变");
        scan.inspect();
    }
    void run(double duration,const std::function<void()> &observe={}) {
        const double end=time()+duration;
        while (time()<end) {
            forcing.step(solver,time(),std::min(WaterWorkForcing::max_batch_s,end-time()),{},nullptr,added);
            scan.inspect();
            if (std::abs(solver.audit().injected_m3-added)>1.e-8) throw std::runtime_error("B2 artificial ledger mismatch");
            if (observe) observe();
        }
    }
    const State &at(int i,int j) const {return solver.cells().at(j*g.columns+i);}
    double sum(int x0,int x1,int z0,int z1) const {
        double volume=0;
        for (int j=z0;j<z1;++j) for (int i=x0;i<x1;++i) volume+=4*at(i,j).h;
        return volume;
    }
};

void sources() {
    const Bed flat([](double,double){return 0.;});
    Basin small(24,20,flat);
    WaterWorkSource s{21.5,20.5,0.37,7.,5.,0.5,1.2,1.5};
    small.source(s);
    check(std::abs(small.works.sources.at(1).area_m2-35.)<1.e-10,"斜向矩形精确分割格边");
    small.run(0.7);
    const double partial=small.added;
    check(std::abs(partial-0.5*0.7*0.7/3.)<1.e-12,"小流量渐增中途与三角形面积相同");
    small.run(1.55);
    check(std::abs(small.added-0.75)<1.e-12,"跨斜坡末端的解析梯形积分");
    s.enabled=false;
    small.source(s);
    small.run(2.);
    check(std::abs(small.added-1.125)<1.e-12 && std::abs(small.solver.audit().injected_m3-1.125)<1.e-10,
          "小流量渐停至零");
    Basin stress(60,40,flat);
    WaterWorkSource flood{60,40,0.,64,32,5000,6};
    stress.source(flood);
    stress.run(2.);
    check(std::abs(stress.solver.audit().injected_m3-10000)<1.e-8 && stress.scan.worst_relative<=1.e-8,
          "5000 立方米每秒分布注水稳定闭合");
    auto shifted=stress.g;
    shifted.west_m=60;
    Solver half(shifted,flat);
    WaterWorkForcing clipped(stress.works,shifted,stress.land);
    double part=0.;
    const double dt=clipped.step(half,0.,0.125,{},nullptr,part);
    check(std::abs(part-2500.*dt)<1.e-10 && std::abs(half.audit().injected_m3-part)<1.e-10,
          "换窗只覆盖一半水源时另一半流量不会挤入窗内");
    std::printf("  ramp partial=%.15g total=%.15g stress_A=%.12g stress_in=%.15g max_h=%.12g rel=%.12g\n",
        partial,small.added,stress.works.sources.at(1).area_m2,stress.added,stress.scan.max_depth,stress.scan.worst_relative);

    const auto rejects=[&](WaterWorkSource bad,const std::vector<uint8_t> &land) {
        try {bad.prepare(stress.g,land,0.);} catch (const std::invalid_argument &e) {return *e.what()!=0;}
        return false;
    };
    auto bad=flood; bad.length_m=bad.width_m=2.;
    check(rejects(bad,stress.land),"拒绝单格大流量");
    bad=flood; bad.x=std::numeric_limits<double>::quiet_NaN();
    check(rejects(bad,stress.land),"拒绝 NaN 坐标");
    bad=flood; bad.flow_m3s=std::numeric_limits<double>::infinity();
    check(rejects(bad,stress.land),"拒绝无穷流量");
    bad=flood; bad.width_m=0;
    check(rejects(bad,stress.land) && rejects(flood,std::vector<uint8_t>(stress.land.size(),0)),
          "拒绝零宽度与无陆地覆盖");
    bad=flood; bad.z=-200;
    check(rejects(bad,stress.land),"拒绝窗口外的空足迹");

    Basin jet(52,28,flat);
    jet.source({52,28,0.,8.,12.,48.,6.});
    jet.run(3.);
    const double front=jet.sum(28,52,0,28), back=jet.sum(0,24,0,28);
    check(front>2.*back && front>0.25*jet.added,"射流朝向一侧的出源区水量显著大于后方");
    Basin turn(52,28,flat);
    turn.source({52,28,half_pi,8.,12.,48.,6.});
    turn.run(3.);
    check(turn.sum(0,52,16,28)>2.*turn.sum(0,52,0,12),"旋转朝向后动量沿正 Z 偏置");

    // 主槽两侧为 0.25 米高的滩地。中央凸丘横断主槽，水必须先漫滩再绕回下游。
    Basin hill(52,28,Bed([](double x,double z) {
        if (x>=40 && x<48 && z>=20 && z<36) return 12.;
        return z>=22 && z<34 ? 0. : 0.25;
    }));
    hill.source({28,28,0.,8.,10.,60.,5.});
    hill.run(18.);
    const double left=hill.sum(20,24,0,10),right=hill.sum(20,24,18,28),beyond=hill.sum(24,52,11,17);
    check(hill.sum(20,24,10,18)==0. && left>0. && right>0. && beyond>0.,"凸丘顶干燥，水漫滩沿两翼绕行后回槽");
    std::printf("  jet_m3 front=%.12g back=%.12g hill_sides=%.12g/%.12g beyond=%.12g hill_top=%.12g\n",
                front,back,left,right,beyond,hill.sum(20,24,10,18));

    Basin pump(10,10,flat,[](double,double,const DynamicBedSample &){return State{0.5,0.,0.};});
    pump.source({10,10,0.,20.,20.,-400.});
    pump.run(2.);
    check(pump.solver.audit().pumped_m3==200. && pump.solver.audit().current_m3==0. && pump.added==0.,
          "请求 800，库存 200，实际只取 200 立方米");
    std::printf("  pump requested=800 taken=%.15g remaining=%.15g\n",
                pump.solver.audit().pumped_m3,pump.solver.audit().current_m3);
    Grid periodic{6,6,2.};
    periodic.west=periodic.east=periodic.north=periodic.south=Boundary::periodic;
    Solver moving(periodic,flat,[](double,double,const DynamicBedSample &){return State{0.5,2.,-1.};});
    WaterWorks work;
    const std::vector<uint8_t> land(36,1);
    auto &out=work.sources[1];
    out={6.,6.,0.,12.,12.,-72.};
    out.prepare(periodic,land,0.);
    WaterWorkForcing draw(work,periodic,land);
    double external=0.;
    const double elapsed=draw.step(moving,0.,0.05,{},nullptr,external);
    const auto &p=moving.cells().front();
    check(std::abs(p.h-(0.5-0.5*elapsed))<1.e-12 && p.hu==4.*p.h && p.hv==-2.*p.h &&
          std::abs(moving.audit().pumped_m3-72.*elapsed)<1.e-10 && !external,
          "均匀流抽排时质量和两轴动量等比例减少");
}

void dams() {
    const Bed flat([](double,double){return 0.;});
    const auto pond=[](double x,double,const DynamicBedSample &) {
        return State{x<40 ? 0.8 : 0.,0.,0.};
    };
    Basin b(48,10,flat,pond);
    TemporaryDam wall{41,10,half_pi,20.,2.,3.,0.,8.,0.2};
    b.dam(&wall);
    b.source({14,10,0.,12.,20.,16.});
    b.run(12.);
    const double leak=b.sum(21,48,0,10),stored=b.sum(0,20,0,10);
    check(leak==0 && stored>320 && b.at(19,5).h>0.8,"高坝封闭时下游精确零新增，上游蓄水抬升");
    wall.gate_open=0.5;
    b.dam(&wall);
    check(std::abs(b.solver.bed()[5*48+20].bed_y-1.6)<1.e-12 && b.solver.bed()[20].bed_y==3.,
          "中线闸口半开按指定底槛线性降床，实体坝段不动");
    wall.gate_open=1;
    b.dam(&wall);
    check(b.solver.bed()[5*48+20].bed_y==0.2,"全开落至指定底槛");
    double gate_h=0.,gate_v=0.;
    b.run(4.,[&] {
        const auto p=b.at(23,5);
        if (p.h>0) {
            gate_h=std::max(gate_h,p.h);
            gate_v=std::max(gate_v,p.hu/p.h);
        }
    });
    check(gate_h>0 && gate_v>0 && b.at(20,5).h>0,"开闸下游出现正向泄流");
    const double pre=b.at(23,2).h;
    b.dam(nullptr);
    double highest=0.,vmax=0.;
    b.run(7.,[&] {
        const auto p=b.at(23,2);
        if (p.h>0) {
            highest=std::max(highest,p.h);
            vmax=std::max(vmax,p.hu/p.h);
        }
    });
    check(highest>pre && vmax>0. && b.solver.bed()[20].bed_y==0.,"撤坝后洪波到达闸外下游断面");
    wall.gate_open=0.;
    const auto flooded=b.at(20,2);
    const double before=b.solver.audit().current_m3;
    b.dam(&wall);
    check(flooded.h>0 && b.at(20,2).h==flooded.h,"水下筑坝保留被抬起的库存");
    b.dam(nullptr);
    const double change=b.solver.audit().current_m3-before;
    check(change==0,"水下撤坝库存精确守恒");

    Basin over(48,10,flat,pond);
    wall.crest_y_m=1.;
    over.dam(&wall);
    over.source({14,10,0.,12.,20.,24.});
    double first=-1,head=0;
    over.run(12.,[&] {
        head=std::max(head,over.at(19,5).h);
        if (first<0 && over.at(21,5).h>0) first=over.time();
    });
    check(head>wall.crest_y_m && first>0 && over.sum(21,48,0,10)>0,"超过坝顶后自然漫流");
    std::printf("  dam leak=%.12g stored=%.12g gate_peak_h=%.12g v=%.12g remove_h=%.12g->%.12g v=%.12g "
                "overtop_s=%.12g max_up=%.12g handoff=%.12g rel=%.12g\n",leak,stored,gate_h,gate_v,
                pre,highest,vmax,first,head,change,std::max(b.scan.worst_relative,over.scan.worst_relative));
}

void island() {
    namespace isl=skyisle::island;
    using Snapshot=DynamicWaterRuntime::Snapshot;
    const auto dir=std::string(ZHOUZHU_SOURCE_DIR)+"/build/island-body-6068-hydro1/game/groups/6068/watershed/";
    const auto zib=read_bytes(dir+"island-1.zib"),wx=read_bytes(dir+"weather.bin");
    GenConfig cfg;
    std::string err;
    if (!parse_gen_config(read_bytes(dir+"config.tsv"),cfg,err)) throw std::runtime_error(err);
    const isl::HydroIdentity id{42,6068,1,cfg.island_sha1,85,27000.};
    std::shared_ptr<const isl::IslandBody3D> body;
    const auto input=std::make_shared<const isl::HydroInput>(
        gen_export::read_island_hydro(id,zib,wx,read_bytes(dir+"island-1.hydro"),&body));
    const auto wx_data=gen_export::read_watershed_weather(reinterpret_cast<const uint8_t *>(wx.data()),wx.size(),6068,cfg);
    const auto natural=solve_island_body_snapshot(body,wx_data,85.3125);
    const isl::ContinuousReach *inlet=nullptr;
    for (const auto &r:body->reaches) if (r.into_lake>=0 && !r.stations.empty() &&
            (!inlet || r.stations.back().q_mean_m3s>inlet->stations.back().q_mean_m3s)) inlet=&r;
    if (!inlet) throw std::runtime_error("no real inlet for B2");
    const double x=inlet->stations.back().x,z=inlet->stations.back().z;
    DynamicWaterRuntime rt(natural,input,wx_data,IslandBedSampler::archive_version(zib));
    rt.set_center(x,z);
    double max_rel=0,max_delta=0;
    const auto advance=[&](double seconds) {
        auto s=rt.advance_sync_for_test(seconds);
        if (!s || !s->error.empty()) throw std::runtime_error(s ? s->error : "missing real B2 frame");
        const auto &a=s->audit;
        const double err_in=std::abs(a.injected_m3-(s->hydro_supply_m3+s->artificial_in_m3));
        const double rel=a.residual_m3()/std::max(1.,a.initial_m3+a.injected_m3+a.out_m3());
        max_delta=std::max(max_delta,err_in);
        max_rel=std::max(max_rel,rel);
        double sum=0;
        for (double h:s->depth_m) {
            if (!(h>=0 && std::isfinite(h))) throw std::runtime_error("invalid B2 depth");
            sum+=4*h;
        }
        if (!(rel<=1.e-8 && err_in<=1.e-8 && a.pumped_m3==s->artificial_pump_m3 &&
              std::abs(sum-a.current_m3)<=1.e-9*std::max(1.,sum) && !a.negative_depth_events && !a.nan_inf_events &&
              !a.clamped_volume_m3 && s->works_revision==rt.works()->revision))
            throw std::runtime_error("B2 mixed ledger failed");
        return s;
    };
    const auto handoff=[&](Snapshot before) {
        auto s=advance(0.);
        check(before->depth_m==s->depth_m && before->vx_m_s==s->vx_m_s && before->vz_m_s==s->vz_m_s &&
            before->audit.current_m3==s->audit.current_m3 && before->audit.steps==s->audit.steps &&
            before->audit.injected_m3==s->audit.injected_m3 && before->audit.pumped_m3==s->audit.pumped_m3 &&
            before->audit.boundary_out_m3==s->audit.boundary_out_m3 && s->bed_version>before->bed_version &&
            s->natural_bed_y==before->natural_bed_y,"实岛床面交接逐格水柱、流速和水账不变");
        return s;
    };
    auto first=advance(0.);
    const int k=first->index_at(x,z);
    if (k<0 || first->depth_m[k]<=0) throw std::runtime_error("dry inlet");
    WaterWorkSource src{x-12,z,0.,12.,16.,80.,4.,0.5};
    const auto source_id=rt.add_source(src);
    const auto pump_id=rt.add_source({x,z,0.,6.,6.,-1.});
    check(source_id>0 && pump_id>source_id,"注入和抽排有不同编号");
    auto before=advance(0.75);
    check(before->source_count==2 && std::abs(before->artificial_in_m3-40.)<1.e-9 &&
          before->artificial_pump_m3>0 && before->hydro_supply_m3>0,"实岛天然来水、斜坡注水和实际抽排独立");
    TemporaryDam d{x,z,half_pi,64.,4.,first->bed_y[k]+first->depth_m[k]+3.,0.,10.,{}};
    const auto dam_id=rt.add_dam(d);
    auto closed=handoff(before);
    check(dam_id>pump_id && closed->dam_count==1 && closed->bed_y[k]==d.crest_y_m,"实岛水下筑坝");
    const auto saved=rt.works();
    auto bad=d;
    bad.gate_open=1.01;
    check(!rt.update_dam(dam_id,bad) && !rt.last_work_error().empty() && rt.works()==saved,
          "非法开度失败保留原登记表");
    bad=d; bad.thickness_m=1;
    check(!rt.add_dam(bad) && rt.works()==saved && !rt.remove_source(dam_id),"薄坝和跨类型编号拒绝");
    before=advance(0.5);
    d.gate_open=1.;
    check(rt.update_dam(dam_id,d),"开闸命令接收");
    auto opened=handoff(before);
    check(opened->bed_y[k]==opened->natural_bed_y[k],"实岛闸底默认采用原床");
    before=advance(0.375);
    check(rt.remove_dam(dam_id),"撤坝命令接收");
    const auto cleared=handoff(before);
    check(cleared->bed_y==cleared->natural_bed_y && cleared->dam_count==0,"撤坝后全域恢复原生床面");
    src.enabled=false;
    check(rt.update_source(source_id,src),"停源");
    auto mixed=advance(0.75);
    check(std::abs(mixed->artificial_in_m3-130.)<1.e-8 && mixed->artificial_pump_m3>before->artificial_pump_m3,
          "渐停过程与前段水账连续");
    const auto &a=mixed->audit;
    std::printf("  real t=%.12g A0=%.15g artificial=%.15g total=%.15g pump=%.15g init=%.15g current=%.15g "
        "boundary=%.15g residual=%.15g beds=%llu/%llu/%llu/%llu\n",mixed->sim_time_s,mixed->hydro_supply_m3,
        mixed->artificial_in_m3,a.injected_m3,mixed->artificial_pump_m3,a.initial_m3,a.current_m3,a.boundary_out_m3,
        a.residual_m3(),(unsigned long long)first->bed_version,(unsigned long long)closed->bed_version,
        (unsigned long long)opened->bed_version,(unsigned long long)cleared->bed_version);

    rt.set_paused(true);
    d.gate_open=0;
    src.enabled=true;
    rt.update_source(source_id,src);
    rt.add_dam(d);
    const auto paused=advance(0.);
    rt.set_center(x+32,z,paused);
    const auto moved=advance(0.);
    const int kk=moved->index_at(x,z);
    check(moved->grid.west_m-paused->grid.west_m==32.0 && moved->dam_count==1 && moved->source_count==2 && moved->bed_y[kk]==d.crest_y_m &&
        moved->depth_m[kk]==paused->depth_m[k] && moved->sim_time_s==paused->sim_time_s,
        "停钟切窗按世界坐标恢复坝线，重叠区水柱不丢");
    rt.set_center(x+600,z,moved);
    const auto away=advance(0.);
    check(away->source_count==2 && away->dam_count==1 && away->bed_y==away->natural_bed_y,
        "移出覆盖范围保留登记且区外坝不影响本窗");
    rt.set_center(x,z,away);
    const auto back=advance(0.);
    check(back->bed_y[k]==d.crest_y_m && back->dam_count==1,"移回后按登记恢复坝体");
    rt.set_paused(false);
    const auto resumed=advance(0.5);
    check(std::abs(resumed->artificial_in_m3-20.)<1.e-8 && resumed->artificial_pump_m3>0,"移回后源与泵自动工作");
    // 留一帧后台已算完、宿主还未接收的结果。停钟改坝须以宿主帧为准。
    advance(0.125);
    rt.set_paused(true);
    check(rt.clear_works(resumed),"清空登记");
    const auto empty=advance(0.);
    check(empty->source_count==0 && empty->dam_count==0 && empty->bed_y==empty->natural_bed_y &&
          empty->sim_time_s==resumed->sim_time_s && empty->audit.current_m3==resumed->audit.current_m3 &&
          empty->artificial_in_m3==resumed->artificial_in_m3 && empty->depth_m==resumed->depth_m,"未接收进度不能越过停钟编辑");
    const auto large=rt.add_source({x,z,0.3,64.,32.,5000.,6.});
    rt.set_paused(false);
    const auto bulk=advance(1.);
    check(large>dam_id && std::abs(bulk->artificial_in_m3-empty->artificial_in_m3-5000.)<1.e-8 &&
          bulk->hydro_supply_m3>empty->hydro_supply_m3,"实岛大流量与天然小额产流同时入账");
    rt.request_advance_wall_dt(0.25);
    check(rt.remove_source(large,bulk) && rt.add_dam(d,bulk) && rt.clear_works(bulk),
          "在途推进时连续变更登记表");
    rt.set_paused(true);
    const auto last=advance(0.);
    check(last->audit.current_m3==bulk->audit.current_m3 && last->depth_m==bulk->depth_m &&
          last->artificial_in_m3==bulk->artificial_in_m3 && !last->dam_count && !last->source_count,
          "在途命令只接续宿主最后一次验收的库存和进度");
    rt.stop();
    std::printf("  real max_relative=%.15g max_input_error=%.15g negative=0 nonfinite=0 clamped=0\n",max_rel,max_delta);
}
} // namespace swe_b2_checks

void test_swe_b2() {
    try {
        swe_b2_checks::sources();
        swe_b2_checks::dams();
        swe_b2_checks::island();
    } catch (const std::exception &e) {check(false,std::string("swe_b2: ")+e.what());}
}
