namespace swe_rim_fix_checks {
using namespace swe;
struct Ramp final : swe_a3_checks::Terrain {
    DynamicBedSample sample_cell(double x,double z,double) const override {
        // 一格跌 5 m，同格两个沟底，中间山脊高 12 m。
        const bool valley=(z>=226 && z<238) || (z>=246 && z<254);
        auto b=land(100.-x*(5./32.)+(valley ? 0. : 12.));
        b.blocked={x<=1,x>=1023,z<=1,z>=511};
        return b;
    }
};

void moves() {
    JobPool pool;
    pool.start(4);
    TiledMacroWater m({std::make_shared<Ramp>(),{},[](double x,double z,const DynamicBedSample &) {
        return x>=0 && x<1024 && z>=226 && z<238 ? 3.0 : 0.;
    }},pool,swe_c2_checks::budget);
    swe_c2_checks::Check audit;
    const auto move=[&](int i) {m.activate(512.*i,0);audit.scan(m);};
    const auto inspect=[&] {
        double lo=1.e9,dry=0;
        for (int x=1;x<512;x+=2) {
            lo=std::min(lo,m.read(x,233)->depth_m);
            dry=std::max(dry,m.read(x,249)->depth_m);
        }
        const auto t=m.transfer();
        std::printf("  min_h=%.12g other=%.12g first=%d slope=%d memory=%d ms=%.6g residual=%.12g\n",
            lo,dry,t.initial_zones,t.slope_zones,t.cached_zones,t.slope_ms,t.max_error_m3);
        check(lo>0 && dry==0 && t.max_error_m3<1.e-11,"陡坡中轴不断流、分区严格配平且不跨脊");
    };
    move(0); inspect();
    check(m.transfer().initial_zones==16 && m.read(1,233)->depth_m==3,"首窗直接用天然水深");
    const auto advance=[&](double flow) {
        double end=m.audit().elapsed_s+.125;
        while (m.audit().elapsed_s<end) {
            const auto step=m.step(end-m.audit().elapsed_s,{{239,233,flow}});
            if (step.waiting_for_tiles) throw std::runtime_error("unexpected missing tile");
            audit.scan(m);
        }
    };
    advance(240);
    const auto a=*m.read(239,233),b=*m.read(237,233);
    move(1);
    const double old=m.volume(a.tile,a.zone);
    advance(240);
    const double added=m.volume(a.tile,a.zone);
    advance(-50);
    const double target=m.volume(a.tile,a.zone);
    move(0);
    const auto c=*m.read(239,233),d=*m.read(237,233);
    double sum=0,err=0;
    for (int x=225;x<256;x+=2) for (int z=225;z<256;z+=2) {
        const auto q=*m.read(x,z);
        if (q.zone==a.zone) accumulate_volume(sum,err,4*q.depth_m);
    }
    std::printf("  volume=%.12g -> %.12g -> %.12g actual=%.12g pulse=%.8g -> %.8g velocity=%.8g -> %.8g\n",
        old,added,target,sum,a.depth_m-b.depth_m,c.depth_m-d.depth_m,a.vx_m_s,c.vx_m_s);
    check(added>old && target<added && std::abs(sum-target)<1.e-11 && m.transfer().cached_zones==16 &&
          a.depth_m>b.depth_m+.1 && std::abs((a.depth_m-b.depth_m)-(c.depth_m-d.depth_m))<1.e-5 &&
          std::abs(a.vx_m_s)>.01 && std::abs(c.vx_m_s-a.vx_m_s)<1.e-5,"水包及流速延续，离窗增减按当前库存结算");
    inspect();
    move(2);move(3);move(4);move(5);
    const auto t=m.transfer();
    check(t.slots==4 && t.bytes<=4*1024*1024,"离窗形貌最多四槽");
    move(0);
    check(m.transfer().cached_zones==16,"最近复访的首窗在满槽换回时仍命中");
    move(1);
    check(m.transfer().cached_zones==0,"已淘汰旧窗无法读到残留水包");
    move(2);move(3);move(4);move(5);move(6);
    move(0);inspect();
    check(m.transfer().cached_zones==0 && m.transfer().slope_zones==16 && m.transfer().slope_ms<.5,
          "第五次离窗淘汰最久未用项，走湿共享面坡度");
    move(1);
    WaterWorks works;
    ++works.bed_version;
    m.install(works);
    check(!m.transfer().slots,"改床后所有离窗形貌失效");
    move(0);inspect();
    std::printf("  slots=%d bytes=%zu worst_relative=%.12g\n",t.slots,t.bytes,audit.worst);
}

void cliff() {
    auto s=swe_b3_checks::field();
    for (int i=0;i<256*256;++i) s.land[i]=i%256*3+i/256*2<624;
    const auto m=build_dynamic_water_mesh(s);
    int outside=0;
    for (const auto &p:m.vertices) {
        const int x=std::min(255,int(p.x/2)),z=std::min(255,int(p.z/2));
        outside+=!s.land[z*256+x] || 3*(p.x-1)+2*(p.z-1)>=1248;
    }
    std::printf("  cliff vertices=%zu outside=%d triangles=%zu\n",m.vertices.size(),outside,m.indices.size()/3);
    check(!m.vertices.empty() && outside==0,"斜切崖岸三个层级都在陆地收口");
}
} // namespace swe_rim_fix_checks

void test_swe_rim_fix() {
    try {
        swe_rim_fix_checks::moves();
        swe_rim_fix_checks::cliff();
    } catch (const std::exception &e) {check(false,std::string("swe_rim_fix: ")+e.what());}
}
