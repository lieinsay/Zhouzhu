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
    m.set_window_memory_slots(4); // 在原来的 4 MiB 小预算下继续验证第五次移窗淘汰。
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
    // 同一注水瞬态在随后的 0.25 秒仍会传播，持续精细轨与回访轨使用同一外力和物理时刻。
    TiledMacroWater control(m.cache().terrain(),pool,swe_c2_checks::budget);
    control.restore(m.snapshot());
    for (const double flow:{240.,-50.}) {
        const double end=control.audit().elapsed_s+.125;
        while (control.audit().elapsed_s<end) {
            if (control.step(end-control.audit().elapsed_s,{{239,233,flow}}).waiting_for_tiles)
                throw std::runtime_error("missing reference tile");
            audit.scan(control);
        }
    }
    const auto u=*control.read(239,233),v=*control.read(237,233);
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
          control.audit().elapsed_s==m.audit().elapsed_s && a.depth_m>b.depth_m+.1 &&
          std::abs((u.depth_m-v.depth_m)-(c.depth_m-d.depth_m))<1.e-5 &&
          std::abs(a.vx_m_s)>.01 && std::hypot(c.vx_m_s-u.vx_m_s,c.vz_m_s-u.vz_m_s)<1.e-5,
          "回访水包及流速与同刻持续精细轨一致，离窗增减按当前库存结算");
    std::printf("  reference t=%.6f delta_h=%.12g delta_v=%.12g\n",control.audit().elapsed_s,
        (u.depth_m-v.depth_m)-(c.depth_m-d.depth_m),std::hypot(c.vx_m_s-u.vx_m_s,c.vz_m_s-u.vz_m_s));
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

void curtains() {
    WaterfallBatch draw;
    WaterfallFlow batch;
    for (int i=0;i<14;++i)
        batch.falls.push_back({1,i,100.*i,0.,1070.,.6,-.8,12.,2.,2.,1.});
    auto &m=draw.mesh;
    draw.accept(1,batch);
    auto nonzero=[&] {
        for (size_t i=0;i<m.indices.size();i+=3) {
            const auto &a=m.positions.at(m.indices[i]),&b=m.positions.at(m.indices[i+1]),&c=m.positions.at(m.indices[i+2]);
            double area2=0;
            for (int j=0;j<3;++j) {
                const int k=(j+1)%3;
                const double cross=(b[j]-a[j])*(c[k]-a[k])-(b[k]-a[k])*(c[j]-a[j]);
                area2+=cross*cross;
            }
            if (!(area2>1.e-12 && std::isfinite(area2))) return false;
        }
        return true;
    };
    check(m.indices.size()/3>14*120 && m.indices.size()/3<=5500 && nonzero() && m.positions.size()==m.attributes.size(),
          "十四口闭合立体拱壳同批且不超预算，水幕各三角形均有面积");
    const auto &top=m.positions[0],&bottom=m.positions[m.vertices_per_strip-1];
    check(top[1]-bottom[1]>=120 && top[1]-bottom[1]<=240,"下落范围");
    std::vector<RimOutlet> o{{0,0,1066,1.,1.,1,0},{2000,0,1080,.12,1.,0,-1},{2002,0,1080,.14,1.,0,-1}};
    batch.update(1,o,.1);
    check(batch.falls.size()==14,"短时溢流不挂帘");
    batch.update(1,o,.5);
    draw.accept(1,batch);
    check(batch.falls.size()==15 && batch.falls.back().strength>0 && batch.falls.back().width>3. &&
          batch.falls.back().width<=4. && nonzero(),"同法向相邻持续新崖口合并成单条立体水幕");
    o[2].flow_m3s=0;
    o[1].flow_m3s=0;
    o[0].flow_m3s=0;
    batch.update(1,o,6.);
    draw.accept(1,batch);
    check(batch.falls.size()==14 && batch.falls.front().strength==0. && m.attributes.front()[2]==0.,
          "停水时收零天然帘、回收新溢口");
    o[0].flow_m3s=20.;
    batch.update(1,o,8.);
    draw.accept(1,batch);
    check(m.attributes.front()[2]>1.,"开闸加强水幕");
    for (int i=0;i<64;++i) batch.falls.push_back(batch.falls.front());
    m.build(batch.falls);
    check(m.indices.size()/3<=5500 && nonzero(),"密集崖口也不超全岛预算");
}
} // namespace swe_rim_fix_checks

void test_swe_rim_fix() {
    try {
        swe_rim_fix_checks::moves();
        swe_rim_fix_checks::cliff();
        swe_rim_fix_checks::curtains();
    } catch (const std::exception &e) {check(false,std::string("swe_rim_fix: ")+e.what());}
}
