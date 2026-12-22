#include "terrain/water_review.h"

namespace water_v2_6b {
using namespace swe;
using water_v2_4::Pos;
using water_v2_4::norm;
using Frame=WaterRenderFrame;
using V=FlightVector;
constexpr double pi=3.141592653589793;
V vec(Pos p) {return {p[0],p[1],p[2]};}
V area(V a,V b,V c) {
    const auto u=c-a,v=b-a;
    return {u.y*v.z-u.z*v.y,u.z*v.x-u.x*v.z,u.x*v.y-u.y*v.x};
}

int invalid(const WaterTriangles &batch) {
    int bad=0;
    for (size_t i=0;i<batch.points.size();i+=3) {
        const auto *p=&batch.points[i];
        const auto n=area(vec(p[0].position),vec(p[1].position),vec(p[2].position));
        bad+=!(n.norm()>0 && std::isfinite(n.norm()));
        for (int j=0;j<3;++j) {
            const auto d=vec(p[j].position)-vec(p[(j+1)%3].position);
            bad+=!(std::abs(vec(p[j].normal).norm()-1.)<1.e-4 && std::hypot(d.x,d.z)<=128. && std::abs(d.y)<=4096.);
        }
    }
    return bad;
}

void shore() {
    review::Scene scene(1);
    auto &s=scene.field;
    const int isolated=97*256+187;
    s.bed_y[isolated]=300.;s.depth_m[isolated]=.06;
    auto m=build_water_field_mesh(s,0,0.,0.,Frame::bed_limit,Frame::outer_limit,nullptr,nullptr,scene.support());
    std::vector<V> sum(m.vertices.size());
    int tips=0,thin=0;
    double worst=0.;
    const auto pos=[&](int index) {
        const auto &v=m.vertices[m.indices[index]];
        return V{v.x,v.y,v.z};
    };
    for (int i=0;i<int(m.indices.size());i+=3) {
        const auto n=area(pos(i),pos(i+1),pos(i+2));
        tips+=n.y<=0;
        for (int k=0;k<3;++k) {
            const int id=m.indices[i+k];
            const auto &v=m.vertices[id];
            sum[id]=sum[id]+n;
            tips+=v.x>350;
            thin+=v.depth>.059f && v.depth<.061f;
        }
    }
    for (size_t i=0;i<sum.size();++i) if (sum[i].y>0) {
        const V n{-m.vertices[i].gx,1,-m.vertices[i].gz};
        worst=std::max(worst,180./pi*std::acos(std::clamp(n.dot(sum[i])/(n.norm()*sum[i].norm()),-1.,1.)));
    }
    std::printf("6B shore angle_deg=%.9g unsupported=%d thin=%d triangles=%zu\n",worst,tips,thin,m.indices.size()/3);
    check(thin>50 && worst<2. && !tips,"6B 急弯浅槽连续，悬空单柱和反面为零，法线取最终面积矢量");
}

void bowl(int side,bool spin) {
    auto s=water_r2_checks::lake(side,14.);
    auto &d=s.drain_shafts[0];
    const auto a=d;
    d.circulation=1.e-6;d.jet(9.81);
    double dh=0,dg=0;
    for (int j=0;j<=200;++j) {
        const double r=d.capture_radius()*j/200.;
        const auto u=a.capture(r,0),v=d.capture(r,0);
        dh=std::max(dh,std::abs(u.drop-v.drop));dg=std::max(dg,std::abs(u.slope-v.slope));
    }
    check(dh<1.e-10 && dg<1.e-10 && d.flow_m3s==a.flow_m3s,"6B 环量过零连续，泄流不变");
    d.circulation=spin?2.*pi*d.core_radius*std::sqrt(9.81*16.):0.;
    d.limit(5000.,9.81);
    const auto m=build_dynamic_water_mesh(s);
    const double eye=.5*d.equiv_diameter_m*std::sqrt(d.air_core);
    std::map<std::pair<int,int>,int> edges;
    int seams=0,center=0,outer=0,samples=0,flips=0;
    double err=0.,normal=0.,radius=d.capture_radius();
    for (size_t i=0;i<m.indices.size();i+=3) {
        flips+=water_r2_checks::twice(m,i)<=0;
        for (int j=0;j<3;++j) {
            const int id=m.indices[i+j];
            ++edges[std::minmax(id,m.indices[i+(j+1)%3])];
            const auto &p=m.vertices[id];
            const double x=p.x-256.,z=p.z-256.,r=std::hypot(x,z);
            if (r>=radius) continue;
            ++samples;
            center+=r==0;
            outer+=std::max(std::abs(x),std::abs(z))>side*.5 && p.y<13.99999;
            const auto c=d.capture(std::max(eye,r),eye);
            err=std::max(err,std::abs(m.base_y+p.y-d.surface_y+c.drop));
            if (r>0) normal=std::max(normal,std::abs(p.gx*z-p.gz*x)/r);
        }
    }
    std::set<std::pair<int,int>> vent;
    for (const auto &ring:m.eyes) for (size_t i=0;i<ring.size();++i)
        vent.insert(std::minmax(ring[i],ring[(i+1)%ring.size()]));
    for (const auto &[e,count]:edges) {
        const auto &p=m.vertices[e.first];
        if (std::hypot(p.x-256.,p.z-256.)<radius+3.) seams+=count!=(vent.count(e)?1:2);
    }
    std::printf("6B bowl side=%d spin=%d radius=%.8g sample=%d outer=%d center_valence=%d seam=%d flips=%d radial_error=%.9g tangent_error=%.9g dh=%.9g dg=%.9g\n",
        side,int(spin),radius,samples,outer,center,seams,flips,err,normal,dh,dg);
    check(samples>200 && outer && radius>=std::max(1.1*d.equiv_diameter_m,.5*d.equiv_diameter_m+6.) &&
          !seams && !flips && err<.001 && normal<.001 && (spin?(!center && vent.size()==48):(center==6 && vent.empty())),
          "6B 实际输出圆涡等势面、径向法线、捕捉域和全边配对");
}

void falls() {
    double prev=0.,previous_mist=0.;
    for (int grade=0;grade<3;++grade) {
        review::Scene scene(3,grade);
        Frame frame;frame.build(scene.field,scene.flight,nullptr,0.,0.,scene.support());
        FreeFallStream f;f.flow=scene.flow;f.width=scene.width;f.drop=scene.drop;f.speed=scene.speed;
        const auto fracture=waterfall_breakup(f);
        double gap=0.,shell=0.;
        std::map<std::pair<float,float>,Pos> rows;
        std::map<std::pair<Pos,Pos>,int> edges;
        std::set<Pos> wet,core;
        for (auto &v:frame.outer.points) wet.insert(v.position);
        const auto &p=frame.liquid.points;
        for (size_t i=0;i<p.size();++i) if (p[i].layer==WaterLayer::Core) {
            if (!p[i].lining) core.insert(p[i].position);
            const auto [it,added]=rows.emplace(std::make_pair(p[i].age,p[i].across),p[i].position);
            if (!added) shell=std::max(shell,norm(it->second,p[i].position));
            ++edges[std::minmax(p[i].position,p[i-i%3+(i+1)%3].position)];
        }
        int open=0;
        for (const auto &e:edges) open+=e.second!=2;
        for (const auto &j:frame.joints) {
            gap=std::max(gap,norm(j.bed.position,j.core.position));
            if (!wet.count(j.bed.position) || !core.count(j.core.position)) gap=INFINITY;
        }
        double core_span=0.,fog=0.,rain=0.,soft=0.;
        const double axis=grade==0?1.:0.;
        for (const auto &v:p) {
            if (v.layer==WaterLayer::Core && !v.lining) {
                core_span=std::max(core_span,std::abs(frame.x+v.position[0]-axis));
                soft=std::max(soft,double(v.longitudinal));
            } else if (v.layer==WaterLayer::Droplets && v.density>0) rain=std::max(rain,double(v.thickness));
        }
        for (const auto &v:frame.mist.points) if (v.density>0.) fog=std::max(fog,double(v.thickness));
        std::printf("R1 spray Q=%.6g half=%.6g spread=%.6g rain=%.6g mist=%.6g tip=%.6g banks=%d\n",
            scene.flow,.5*scene.width,core_span,rain,fog,soft,frame.outer.triangles());
        check(core_span>.5*scene.width && rain>.5*scene.width && fog>core_span && fog>previous_mist &&
            soft==1. && frame.outer.triangles()==int(scene.width)+1,
            "R1 破碎后液核、雨幕和雾层展宽，末段可淡出，翻唇两岸补齐");
        previous_mist=fog;
        const int bad=invalid(frame.liquid)+invalid(frame.mist);
        std::printf("6B fall flow=%.6g drop=%.6g shell_m=%.9g joints=%zu gap_mm=%.9g breakup_m=%.9g open=%d bad=%d liquid=%d mist=%d\n",
            scene.flow,scene.drop,shell,frame.joints.size(),gap*1000.,fracture.break_m,open,bad,frame.liquid.triangles(),frame.mist.triangles());
        check(!open && !bad && shell>0. && !gap && !frame.joints.empty() && fracture.break_m>prev,
            "6B 三档液核实体厚度、闭合、曲面共边和 Weber 破碎距离");
        prev=fracture.break_m;
    }
    FlightScene air;air.cloud_y=-450.;
    FlightWater crowd;
    for (int i=0;i<64;++i)
        crowd.prime({uint64_t(i),{1.+6.*i,0.,0.},{0,0,3},2.},4.,0.,air);
    Frame batch;batch.build_flight({},crowd,{});
    WaterUpload upload;upload.pack(batch.liquid);
    std::set<int> present;
    for (auto &v:batch.liquid.points) if (v.layer==WaterLayer::Core) present.insert(int(std::lround((v.position[0]-1.)/6.)));
    std::printf("6B stress runs=%d visible=%zu liquid=%d mist=%d stride=%zu bytes=%zu\n",
        batch.flight_runs,present.size(),batch.liquid.triangles(),batch.mist.triangles(),WaterUpload::attribute_size,
        upload.vertices.size()+upload.attributes.size());
    check(present.size()==64 && batch.liquid.triangles()<=Frame::fall_limit && batch.mist.triangles()<=Frame::mist_limit &&
        upload.vertices.size()==20ull*upload.count && upload.attributes.size()==48ull*upload.count && !invalid(batch.liquid),
        "6B 六十四瀑布全部有液核，上传字节步长及面数预算");
}

void keel(const WaterfallFlow &falls) {
    // hydro2 龙骨下仰视。按实测风场重放同向终端漂移，禁止把离散雾滴的质心轨迹
    // 绘制成高浓度斜带。液核、雨层与雾层分别量测，不以隐藏全部雾作为通过。
    const auto it=std::find_if(falls.falls.begin(),falls.falls.end(),[](const auto &f){return f.reach==0;});
    if (it==falls.falls.end()) throw std::runtime_error("missing south outlet");
    const auto &f=*it;
    FlightScene scene;
    scene.wind=[](V,double){return V{-2.85,0.,-1.095};};
    scene.cloud_y=f.y-f.drop;
    const FlightSource src{FlightSource::remote,{f.x,f.y,f.z},{f.nx*f.speed,0.,f.nz*f.speed},f.width};
    FlightWater water;water.prime(src,f.flow,0.,scene);
    DynamicWaterSnapshot s;
    s.waterfalls=falls;
    Frame frame;frame.x=f.x-256;frame.y=f.y;frame.z=f.z-256;
    frame.build_flight(s,water,{});
    const V side{-f.nz,0,f.nx};
    const auto lateral=[&](V v){return std::abs(v.dot(side));};
    const double drift=lateral(water.packets.at(0).groups[2].point-src.point);
    double mist=0.,dense=0.,coverage=0.,core=0.,drops=0.;
    for (const auto *batch:{&frame.liquid,&frame.mist}) for (const auto &v:batch->points) {
        const auto pos=vec(v.position)-V{256,0,256};
        const double x=lateral(pos);
        if (v.layer==WaterLayer::Core && v.weight>.05) core=std::max(core,x);
        if (v.layer==WaterLayer::Droplets && v.density>0) drops=std::max(drops,x);
        if (v.layer!=WaterLayer::Mist || v.density<=0) continue;
        mist=std::max(mist,x);
        coverage=std::max(coverage,double(v.density));
        if (v.density>.0001) dense=std::max(dense,x);
    }
    std::printf("R1 keel reach=%d width=%.8g drift=%.8g core=%.8g rain=%.8g fog=%.8g dense=%.8g density=%.8g\n",
        f.reach,f.width,drift,core,drops,mist,dense,coverage);
    check(drift>4.*f.width && core>0. && drops>0. && coverage>.0001 && dense>0. &&
        dense<2.*f.width && mist<.5*drift && !invalid(frame.mist),
        "R1 真实高崖的斜风雾带在主流外稀释，真实末端库存仍保留");
}

void lips() {
    for (int side:{16,32}) {
        const double depth=side==16?1.:7.;
        auto s=water_r2_checks::lake(side,depth);
        auto &d=s.drain_shafts.at(0);
        if (side==32) for (int k=0;k<65536;++k) if (s.land[k]) {
            const double r=std::max(std::abs(2.*(k%256)-255),std::abs(2.*(k/256)-255));
            s.depth_m[k]+=std::clamp(r-17.,0.,7.);
        }
        for (auto &p:d.wet_rim) {p.vx=1.4*p.nx;p.vz=1.4*p.nz;p.flow=2.*p.depth_m*1.4;}
        d.limit(4.*side*1.4*depth,9.81);
        FlightWater water;
        FlightScene scene;scene.cloud_y=55.;
        water.prime({d.id,{d.x,d.bed_y,d.z},{0,-d.jet_speed_m_s,0},0,.05,0,true},d.flow_m3s,0.,scene);
        Frame frame;frame.build(s,water);
        double lo=1.e9,hi=0.,gap=0.,well=0.;
        int backwards=0;
        for (const auto &v:frame.bed.points) well=std::max(well,double(v.density));
        for (const auto &j:frame.joints) gap=std::max(gap,norm(j.bed.position,j.core.position));
        for (const auto &v:frame.liquid.points) if (!v.lining && v.layer==WaterLayer::Core) {
            const double down=d.surface_y-frame.y-v.position[1];
            if (down>.02 && v.age<=0.) ++backwards;
            if (v.longitudinal>.999) {
                const double r=std::hypot(v.position[0]-256.,v.position[2]-256.);
                lo=std::min(lo,r);hi=std::max(hi,r);
            }
        }
        std::printf("R1 opening side=%d lip=%zu gap_mm=%.8g time_resets=%d min_r=%.8g max_r=%.8g well=%.6g\n",
            side,frame.joints.size(),gap*1000.,backwards,lo,hi,well);
        check(!backwards && !gap && frame.joints.size()==size_t(side*2) && lo>0. && hi>=lo &&
            (side==16 || (hi/lo<1.1 && well>.20)) && !invalid(frame.liquid),
            "R1 翻唇水龄连续且共边，大孔汇入圆形深腔");
    }
}

void coast_island() {
    JobPool pool;pool.start(4);
    hydro_recalc_checks::Field field;
    constexpr double x=45241.8,z=-17285.8;
    const auto terrain=field.bed();
    WaterfallFlow falls;falls.add_island(*terrain.opening);
    keel(falls);
    // 实岛陡岸的短弦可能穿过岩肩，单测重心不足以发现这类反例。
    const auto found=std::find_if(falls.falls.begin(),falls.falls.end(),[](const auto &f){return f.reach==35;});
    if (found==falls.falls.end()) throw std::runtime_error("missing steep outlet");
    const auto &mouth=*found;
    {
        TiledMacroWater local(terrain,pool,water_r1_checks::budget,0.);
        local.activate(water_r1_checks::origin(mouth.x),water_r1_checks::origin(mouth.z));
        local.prime_falls(falls);
        auto snapshot=water_v2_4::snapshot(local,1);
        snapshot.waterfalls=falls;
        Frame test;test.build(snapshot,snapshot.macro.flight(),nullptr,mouth.x,mouth.z);
        const auto &v=test.outer.points;
        int tested=0;
        double below=0.;
        for (size_t j=0;j<v.size();j+=3) {
            const V a=vec(v[j].position),b=vec(v[j+1].position),c=vec(v[j+2].position);
            if (std::hypot(test.x+a.x-mouth.x,test.z+a.z-mouth.z)>9.) continue;
            for (auto p:{(a+b)*.5,(b+c)*.5,(c+a)*.5,(a+b+c)*(1./3.)}) {
                const auto h=terrain.bed->sample(p.x+test.x,p.z+test.z);
                if (!h.holds_water()) continue;
                ++tested;
                below=std::max(below,h.bed_y-test.y-p.y);
            }
        }
        std::printf("R1 bank reach=%d samples=%d penetration=%.9g\n",mouth.reach,tested,below);
        check(tested>0 && below<=.10,"R1 陡岸短弦三边中点与面内均须通过实床检查");
    }
    TiledMacroWater base(terrain,pool,water_r1_checks::budget,0.);
    base.activate(water_r1_checks::origin(x),water_r1_checks::origin(z));
    base.prime_falls(falls);
    auto m=water_v2_6a::punch(base,field,x,z);
    double worst=0.;
    for (int i=0;i<20;++i) {
        water_v2_6a::advance(*m,.05);
        worst=std::max(worst,m->audit().relative_mass(m->hydro_columns().audit));
    }
    auto s=water_v2_4::snapshot(*m,7);
    s.waterfalls=falls;
    const auto &d=s.drain_shafts.at(0);
    const auto &flight=s.macro.flight();
    Frame frame;frame.build(s,flight,nullptr,x,z);
    // 实孔的两段对岸湿边被干格隔开，同一控制体的各历史包不得重复绘制这两段。
    const auto surface=build_dynamic_water_mesh(s,x,z);
    int runs=0;
    for (const auto &r:surface.mouths) runs+=r.shaft==d.id;
    int packages=0;
    for (const auto &r:flight.packets) packages+=r.source.shaft;
    const int bad=invalid(frame.liquid)+invalid(frame.mist);
    std::printf("6B east wet=%zu open=%zu packages=%d curtains=%d slugs=%d joints=%zu bad=%d liquid=%d mist=%d residual=%.12g\n",
        d.wet_rim.size(),d.open_edges.size(),packages,frame.curtains,frame.closed_slugs,frame.joints.size(),bad,
        frame.liquid.triangles(),frame.mist.triangles(),worst);
    check(!d.open_edges.empty() && !d.wet_rim.empty() && packages>0 && runs>0 && frame.curtains==runs && !frame.closed_slugs &&
        !bad && worst<1.e-12,"6B 东岸实岛凿穿接岸孔，每段实湿边仅生成一幕，零悬浮短管");
}

void coast() {
    review::Scene scene(4);
    Frame frame;frame.build(scene.field,scene.flight);
    const auto &p=frame.liquid.points;
    int across=0,rock=0;
    int tails=0,heads=0,body=0;
    std::map<std::pair<Pos,Pos>,int> edges;
    for (size_t i=0;i<p.size();i+=3) for (int j=0;j<3;++j) {
        const auto &a=p[i+j],&b=p[i+(j+1)%3];
        across+=std::abs(a.position[0]-b.position[0])>16.;
        if (a.layer!=WaterLayer::Core) continue;
        if (a.profile==LiquidProfile::Pulse) {
            ++edges[std::minmax(a.position,b.position)];
            tails+=a.longitudinal==0 && a.thickness==0;
            heads+=a.longitudinal==1 && a.thickness==0;
            body+=a.longitudinal>.35 && a.longitudinal<.85 && a.thickness>0;
        }
        const double x=a.position[0]+frame.x,y=a.position[1]+frame.y,z=a.position[2]+frame.z;
        rock+=x<-18 && y<-24.001 && z>6. && z<8.;
        across+=x>18 && std::min(a.age,b.age)<1. && std::max(a.age,b.age)>1.;
    }
    std::printf("6B coast curtain=%d slugs=%d joints=%zu runs=%d stops=%d bridges=%d rock=%d bad=%d\n",
        frame.curtains,frame.closed_slugs,frame.joints.size(),frame.flight_runs,frame.rock_stops,across,rock,invalid(frame.liquid));
    const int open=int(std::count_if(edges.begin(),edges.end(),[](const auto &e){return e.second!=2;}));
    std::printf("R1 pulses count=%d tail=%d head=%d body=%d open=%d\n",frame.pulses,tails,heads,body,open);
    check(frame.pulses==3 && tails>0 && heads>0 && body>0 && !open,"R1 脉冲水团的真实首尾、椭圆厚度与全边配对");
    check(frame.curtains==1 && !frame.closed_slugs && frame.joints.size()==size_t(scene.banks+1) && frame.flight_runs==4 &&
        frame.rock_stops && !across && !rock && !invalid(frame.liquid),"6B 接岸湿周单幕，断流和空间跳变断开，实体列截断");
}
}

void test_water_v2_6b_render_core() {
    using namespace water_v2_6b;
    shore();
    for (int side:{4,12,32}) bowl(side,side==12);
    falls();
    lips();
    coast();
    coast_island();
}
