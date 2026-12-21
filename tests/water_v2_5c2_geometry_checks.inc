namespace water_v2_5c2 {
using namespace swe;
using Mesh=DynamicWaterMesh;
using Vertex=DynamicWaterVertex;
using Edge=std::pair<int,int>;
using water_r2_checks::lake;

Mesh field(const DynamicWaterSnapshot &s,int budget=21000) {
    return build_water_field_mesh(s,0,s.grid.west_m+256,s.grid.north_m+256,budget,budget);
}

double orient(const Vertex &a,const Vertex &b,double x,double z) {
    return (b.x-a.x)*(z-a.z)-(b.z-a.z)*(x-a.x);
}

double depth_at(const Mesh &m,double x,double z) {
    double h=-1.;
    for (size_t i=0;i<m.indices.size();i+=3) {
        const auto &a=m.vertices[m.indices[i]],&b=m.vertices[m.indices[i+1]],&c=m.vertices[m.indices[i+2]];
        const double u=orient(b,c,x,z),v=orient(c,a,x,z),w=orient(a,b,x,z);
        if (std::min({u,v,w})>=-1.e-7)
            h=std::max(h,(u*a.depth+v*b.depth+w*c.depth)/(u+v+w));
    }
    return h;
}

void channel() {
    auto s=lake(0,0.);
    for (int k=0;k<65536;++k) {
        const double x=2*(k%256)+1,z=2*(k/256)+1;
        const double d=2.5-std::abs((z-256)*std::sqrt(.75)-.5*(x-256));
        const double h=std::max(0.,.12*d);
        s.bed_y[k]=100.+.72*(x-256)-.12*d;
        s.depth_m[k]=h;
        s.vx_m_s[k]=h*2.;
    }
    const auto m=field(s);
    int faces=0,steep=0,thin=0,seams=0,cracks=0;
    double minimum=100.;
    for (int k=0;k<65536;++k) for (int step:{1,256}) {
        const int j=k+step;
        if (j>=65536 || k%256<1 || k%256>=254 || j/256>=255 || k/256<1 ||
                hydraulic_face(s,k,j)!=HydraulicFace::Connected) continue;
        ++faces;
        thin+=std::min(s.depth_m[k],s.depth_m[j])<.24;
        steep+=std::abs(s.bed_y[k]+s.depth_m[k]-s.bed_y[j]-s.depth_m[j])>1.;
        for (int i=0;i<=8;++i) {
            const double t=i/8.;
            const double h=depth_at(m,2*(k%256+t*(j%256-k%256))+1,2*(k/256+t*(j/256-k/256))+1);
            minimum=std::min(minimum,h);
            seams+=h<=0.;
        }
    }
    std::map<std::pair<float,float>,float> height;
    for (int id:m.indices) {
        const auto &p=m.vertices[id];
        const auto [it,added]=height.emplace(std::make_pair(p.x,p.z),p.y);
        cracks+=!added && std::abs(it->second-p.y)>.0001;
    }
    std::printf("5C2 channel connected=%d thin=%d steep=%d minimum=%.9g seams=%d cracks=%d\n",
        faces,thin,steep,minimum,seams,cracks);
    check(faces>500 && thin && steep && !seams && !cracks && minimum>0.,"G08 斜浅河陡降、湿边连续且无立缝");
    const int k=128*256+128;
    s.shore.barrier.assign(65536,0);s.shore.barrier[k]=2;
    check(hydraulic_face(s,k,k+1)==HydraulicFace::SolidBarrier,"G10 单侧封闭面不能跨越");
    s.shore.barrier[k]=15;s.depth_m[k]=s.depth_m[k+1]=3.;
    check(hydraulic_face(s,k,k+1)==HydraulicFace::Overtopping,"G10 实际越顶单独分类");
    s.land[k+1]=0;
    check(hydraulic_face(s,k,k+1)==HydraulicFace::Unsupported,"G10 失撑边不得借水头");
    s.bed_y[k+1]=NAN;
    check(hydraulic_face(s,k,k+1)==HydraulicFace::MissingData,"G10 缺页与空列分离");
}

void profile() {
    const hydro_recalc_checks::Field island;
    const auto fixed=MacroTerrain::calibrated_opening(island.opening,island.input,island.version);
    const auto dynamic=MacroTerrain::island(fixed,island.input,island.version);
    const auto &a=fixed->water,&b=dynamic.opening->water;
    JobPool pool;pool.start(4);
    TiledMacroWater w(dynamic,pool,water_r1_checks::budget,0.);
    w.activate(water_r1_checks::origin(23208.),water_r1_checks::origin(-34776.));
    WaterAtlas atlas;
    atlas.build(w.snapshot().render_profiles());
    int old=0,bad=0,missing=0;
    double worst=0.,depth=0.,delta=0.;
    std::vector<double> gaps;
    for (const auto &r:fixed->body->reaches) {
        for (size_t i=0;i<r.stations.size();++i) {
            const auto id=r.id;
            gaps.push_back(std::abs(a.reach_stage_m[id][i]-island.opening->water.reach_stage_m[id][i]));
            old+=gaps.back()>.05;
            const auto t=atlas.sample(-1,id,r.stations[i].s_m);
            const double diff=std::abs(a.reach_stage_m[id][i]+t[0]-b.reach_stage_m[id][i]);
            missing+=!std::isfinite(diff);
            delta=std::max(delta,std::abs(double(t[0])));
            worst=std::max(worst,diff);
            depth=std::max(depth,std::abs(a.reach_max_depth_m[id][i]-b.reach_max_depth_m[id][i]));
            bad+=diff>.05;
        }
    }
    std::sort(gaps.begin(),gaps.end());
    std::printf("5C2 opening reaches=%zu stations=%zu old=%d median=%.9g p95=%.9g max_old=%.9g mismatch=%d max_new=%.9g depth=%.9g atlas=%.9g\n",
        fixed->body->reaches.size(),gaps.size(),old,gaps[gaps.size()/2],gaps[95*gaps.size()/100],gaps.back(),bad,worst,depth,delta);
    check(fixed->body->reaches.size()==76 && gaps.size()>28000 && old>0 && !bad && !missing &&
        worst<=.005 && depth<=.005 && dynamic.opening==fixed && !island.opening->calibration &&
        a.reach_velocity_ms==b.reach_velocity_ms && a.reach_wet_width_m==b.reach_wet_width_m,"P0-04 原档只读，动静河网和图集开局对齐");
    // 用实岛出口反查坡岸，特别覆盖一个湿格心连接两个不同高程干岸点的逆坡反例。
    WaterfallFlow falls;
    falls.add_island(*fixed);
    int coast=0,checked=0,over=0;
    double worst_gap=0.;
    for (const auto &fall:falls.falls) if (fall.reach==0 || fall.reach==4 || fall.reach==31) {
        const double x=fall.x-24.*fall.nx,z=fall.z-24.*fall.nz;
        w.activate(water_r1_checks::origin(x),water_r1_checks::origin(z));
        const auto snap=water_v2_4::snapshot(w,1);
        WaterRenderFrame frame;
        frame.build(snap,snap.macro.flight(),nullptr,x,z);
        ++coast;
        for (auto surface:{&frame.bed,&frame.outer}) for (size_t i=0;i<surface->points.size();i+=3) {
            const auto &p=surface->points[i],&q=surface->points[i+1],&t=surface->points[i+2];
            if ((p.thickness+q.thickness+t.thickness)/3.>=.08) continue;
            const auto axis=[&](int j){return (p.position[j]+q.position[j]+t.position[j])/3.f;};
            const double px=frame.x+axis(0),pz=frame.z+axis(2);
            const int k=snap.index_at(px,pz);
            const auto macro=snap.macro.read(px,pz);
            if (k>=0 ? !snap.land[k] : !macro) continue;
            const double gap=frame.y+axis(1)-(k>=0?snap.bed_y[k]:macro->bed_m);
            ++checked;
            worst_gap=std::max(worst_gap,gap);
            over+=gap>.5;
        }
    }
    std::printf("5C2 coast mouths=%d thin=%d over=%d max_gap=%.9g\n",coast,checked,over,worst_gap);
    check(coast==3 && checked>0 && !over,"G11 实岛崖口薄岸不离床");
    const auto path=std::string(ZHOUZHU_SOURCE_DIR)+"/game/shaders/";
    const auto shader=read_bytes(path+"water_field.gdshaderinc");
    const auto guard=shader.find("if (column.w <= 0.0001)");
    atlas.build({{-1,0,8.,103.,2.,1.,1.,true,100.}});
    const auto flood=atlas.sample(-1,0,8.);
    for (float h:{0.f,.0001f,.5f}) {
        const double shift=h<=.0001f?0.f:std::max(-h,flood[0]);
        check(flood[0]>0 && shader.find("return;",guard)<shader.find("pos.y += delta") &&
            (h<=.0001f?(100.+shift==100. && h+shift==h):shift==3.),"P1-22 正涨水只改变湿点，不拔高原岸");
    }
}

void transforms() {
    const GroupFrame group(32.,117.);
    const auto view=CurveView::at(group,{12,20,-16});
    const auto gpu=CurveViewF::from(view);
    const double co=std::cos(.7),sn=std::sin(.7);
    const PlanetBasis model{{{co*2.,0.,-sn*2.},{0.,.75,0.},{sn*1.4,0.,co*1.4}}};
    PlanetBasis inv=model;
    for (auto &v:inv.cols) v=v*(1./v.dot(v));
    inv=inv.transposed();
    const PlanetVec pos{7.5,-1.,4.25},offset{8.,5.,11.};
    const auto world=model.apply(pos)+offset;
    const float p[]={float(world.x),float(world.y),float(world.z)};
    float q[3];
    gpu.visual(p,q);
    const auto local=pos+inv.apply(PlanetVec{q[0]-p[0],q[1]-p[1],q[2]-p[2]});
    const double diff=(model.apply(local)+offset-view.visual(group,world)).length();
    double basis=0.;
    for (int j=0;j<3;++j) {
        const auto m=j==1?inv.transposed():model;
        const auto back=j==1?model.transposed():inv;
        const auto v=m.apply({double(j==0),double(j==1),double(j==2)});
        const float dir[]={float(v.x),float(v.y),float(v.z)};
        gpu.visual_normal(p,dir,q);
        const auto bent=back.apply({q[0],q[1],q[2]}).normalized();
        basis=std::max(basis,(m.apply(bent).normalized()-view.visual_dir(world,v).normalized()).length());
    }
    const auto path=std::string(ZHOUZHU_SOURCE_DIR)+"/game/shaders/";
    for (const auto name:{"island_water.gdshader","island_water_far.gdshader","waterfall.gdshader"}) {
        const auto shader=read_bytes(path+name);
        check(shader.find("VERTEX += planet_visual")==std::string::npos &&
              shader.find("MODEL_MATRIX, ")!=std::string::npos,"行星水体使用模型变换");
    }
    std::printf("5C2 model position=%.12g basis=%.12g\n",diff,basis);
    check(diff<1.e-5 && basis<1.e-5,"非等比模型位置、法线、切线和副切线精度");
    for (double height:{-250.,120.}) {
        auto b=std::make_shared<water_v2_3::Lake>();
        MacroTerrain terrain{b};terrain.cloud_y=height;
        JobPool pool;pool.start(2);
        TiledMacroWater water(terrain,pool,water_r1_checks::budget,0.);
        WaterfallFlow falls;
        auto &f=falls.falls.emplace_back();
        f.y=300.;f.x=2048.;f.z=2048.;f.reach=0;f.nx=1.;f.speed=3.;f.width=4.;f.flow=50.;
        water.prime_falls(falls);
        const auto &flight=water.flight();
        const auto &packet=flight.packets.at(0);
        WaterRenderFrame frame;
        frame.build_flight({},flight,{});
        double tip=1.e9;
        for (const auto &v:frame.liquid.points) if (v.layer==WaterLayer::Core)
            tip=std::min(tip,double(v.position[1]));
        const double physical=packet.groups[0].point.y;
        std::printf("5C2 cloud y=%.6g physical=%.12g rendered=%.12g error=%.9g\n",height,physical,tip,std::abs(tip-physical));
        check(std::abs(physical-height)<1.e-5 && std::abs(tip-physical)<1.e-5,"云海高度约束物理交割及液幕末端");
    }
}

void budgets() {
    auto s=lake(0,1.);
    const int k=41*256+41;
    s.bed_y[k]=102.;s.depth_m[k]=0.;
    const auto m=field(s,1);
    double area=0.;
    for (size_t i=0;i<m.indices.size();i+=3) area+=water_r2_checks::twice(m,i)*.5;
    std::printf("5C2 mixed area=%.12g triangles=%zu\n",area,m.indices.size()/3);
    check(std::abs(area-(512.*512.-2.))<.001 && depth_at(m,83,83)<0 && depth_at(m,85,83)>0,
          "P0-08 降档后粗块只扣实床交线包围的菱形");
    for (int i=0;i<65536;++i) if ((i%256+i/256)%2==0) {
        s.depth_m[i]=0.;s.bed_y[i]=104.;
    }
    const auto dense=field(s,1);
    WaterTriangles triangles;
    for (auto id:dense.indices) {
        const auto &p=dense.vertices[id];
        auto &v=triangles.points.emplace_back();
        v.position={p.x,p.y,p.z};v.normal={0,1,0};v.thickness=p.depth;
    }
    const int count=triangles.triangles();
    const int slots=WaterUpload::capacity_for(count,0,WaterRenderFrame::bed_limit,false);
    WaterUpload upload;
    upload.pack(triangles,slots);
    const auto ids=upload.indices();
    int valid=0;
    if (ids.size()!=size_t(upload.count)*4) throw std::runtime_error("wrong index width");
    for (int i=0;i<upload.count;++i) {
        uint32_t id;
        std::memcpy(&id,ids.data()+4*i,4);
        if (i<3*count && id==uint32_t(i) && !std::memcmp(upload.vertices.data()+12*i,triangles.points[i].position.data(),12)) ++valid;
    }
    std::printf("5C2 upload triangles=%d slots=%d index_bytes=%zu valid=%d\n",count,slots,ids.size(),valid/3);
    check(count>25000 && slots>=count && ids.size()==size_t(slots)*12 && valid==3*count &&
        WaterUpload::capacity_for(count-1,slots,21600,false)==slots,"P0-07/G17 超 16 位索引逐点回读，完整上传与复用");
}

void hole(int type) {
    const char *names[]={"square16","square32","L","U","islet","slot","bank","page","submerged_islet"};
    auto s=lake(0,14.);
    std::vector<DrainShaft::Cell> points;
    std::vector<int> cells;
    const int side=type==0?8:16;
    for (int j=0;j<side;++j) for (int i=0;i<side;++i) {
        if (type==2 && i>=7 && j<10) continue;
        if (type==3 && i>=4 && i<12 && j<12) continue;
        if ((type==4 || type==8) && i>=4 && i<12 && j>=4 && j<12) continue;
        if (type==5 && i) continue;
        points.emplace_back(120+i,120+j);
        const int k=(120+j)*256+120+i;
        cells.push_back(k);
        s.land[k]=0;s.depth_m[k]=0.;
    }
    auto d=DrainShaft::cluster(points,2.,s.grid.west_m,s.grid.north_m,
            [&](int x,int z){return bool(s.land[z*256+x]);}).at(0).state;
    if (type==6) for (int i=0;i<65536;++i) if (i%256+i/256>255 && s.land[i]) {
        s.depth_m[i]=0.;s.bed_y[i]=115.;
    }
    if (type==7) for (int x=124;x<127;++x) {
        const int k=119*256+x;
        s.land[k]=0;s.depth_m[k]=0.;s.bed_y[k]=NAN;
    }
    for (auto p:d.polygon) {
        const auto k=s.index_at(p.x,p.z);
        if (!s.land[k] || !s.depth_m[k]) continue;
        p.depth_m=14.;p.bed_y=100.;p.flow=2.;
        d.wet_rim.push_back(p);
    }
    if (type!=8) d.circulation=2.*water_r2_checks::pi*.125*d.equiv_diameter_m*std::sqrt(9.81*16.);
    d.limit(200.,9.81);
    s.drain_shafts.push_back(d);
    const auto loops=hole_rings(cells,256);
    int winding=0,gaps=0,reverse=0;
    std::set<Edge> expected,actual;
    for (int k:cells) for (int j:{k-1,k+1,k-256,k+256})
        if (std::find(cells.begin(),cells.end(),j)==cells.end()) expected.emplace(k,j);
    for (const auto &ring:loops) {
        winding+=ring.twice_area;
        reverse+=ring.twice_area<0;
        for (size_t i=0;i<ring.edges.size();++i) {
            const auto &a=ring.edges[i],&b=ring.edges[(i+1)%ring.edges.size()];
            gaps+=a.x+a.tx!=b.x || a.z+a.tz!=b.z;
            actual.emplace(a.bank+a.tx*256-a.tz,a.bank);
        }
    }
    check(actual==expected && !gaps && winding==2*int(cells.size()) && reverse==(type==4 || type==8) &&
          loops.size()==(type==4 || type==8?2:1),"H01/H02/H14 有向边集、环绕向、闭合与贯穿面积完全相同");
    const auto m=field(s);
    const size_t start=m.indices.size()-3*m.shaft_triangles;
    std::map<Edge,int> pairs;
    std::set<Edge> vents;
    int below=0,beyond=0,invalid=0,open=0,orphan=0,well=0;
    const auto inside=[&](double x,double z) {
        for (auto [u,v]:points) if (x>=2*u && x<=2*u+2 && z>=2*v && z<=2*v+2) return true;
        return false;
    };
    for (const auto &run:m.mouths) {
        for (size_t j=0;j<run.inward.size();++j)
            vents.emplace(std::minmax(run.rim[j],run.rim[(j+1)%run.rim.size()]));
    }
    for (size_t i=0;i<m.indices.size();i+=3) {
        const auto &a=m.vertices[m.indices[i]],&b=m.vertices[m.indices[i+1]],&c=m.vertices[m.indices[i+2]];
        invalid+=!(orient(a,b,c.x,c.z)>0 && std::max({a.depth,b.depth,c.depth})>=.02f);
        for (int j=0;j<3;++j) {
            const int u=m.indices[i+j],v=m.indices[i+(j+1)%3];
            const auto &p=m.vertices[u],&q=m.vertices[v];
            ++pairs[std::minmax(u,v)];
            if (i<start) below+=m.base_y+p.y<100.;
            else beyond+=!inside(p.x,p.z) || !inside(.5*(p.x+q.x),.5*(p.z+q.z));
        }
        if (i>=start) beyond+=!inside((a.x+b.x+c.x)/3.,(a.z+b.z+c.z)/3.);
    }
    for (auto &[edge,count]:pairs) {
        const auto &a=m.vertices[edge.first],&b=m.vertices[edge.second];
        if (count>2) ++open;
        if (count!=1 || vents.count(edge) || (a.depth==0 && b.depth==0)) continue;
        if (std::max({std::abs(a.x-256.),std::abs(a.z-256.),std::abs(b.x-256.),std::abs(b.z-256.)})>24) continue;
        const int k=s.index_at(m.west_m+.5*(a.x+b.x),m.north_m+.5*(a.z+b.z));
        bool boundary=false;
        for (int j:{k,k-1,k+1,k-256,k+256}) if (!std::isfinite(s.bed_y[j]) || (s.land[j] && !s.depth_m[j]))
            boundary=true;
        open+=!boundary;
    }
    for (size_t i=0;i<m.indices.size();i+=3) {
        int neighbors=0;
        for (int j=0;j<3;++j) neighbors+=pairs.at(std::minmax(m.indices[i+j],m.indices[i+(j+1)%3]))==2;
        orphan+=!neighbors;
    }
    FlightWater flight;
    flight.emit({d.id,{d.x,d.bed_y,d.z},{0,-1,0},0,.05,0,true},0.,.5,sim::WaterParcel::from_volume(2.));
    s.sim_time_s=.5;flight.advance(0.,.5,{});
    WaterRenderFrame frame;frame.build(s,flight);
    double gap=0.;
    for (auto &pair:frame.joints)
        gap=std::max(gap,water_v2_4::norm(pair.bed.position,pair.core.position));
    for (const auto *batch:{&frame.bed,&frame.outer,&frame.liquid}) for (auto &p:batch->points) {
        well+=p.layer==WaterLayer::Well;
        if (p.layer==WaterLayer::Core) beyond+=!inside(p.position[0],p.position[2]);
    }
    std::printf("5C2 hole=%s cells=%zu rings=%zu symmetric_diff=%d wet=%zu vents=%zu joints=%zu gap_mm=%.9g below=%d beyond=%d unpaired=%d slivers=%d invalid=%d well=%d\n",
        names[type],cells.size(),loops.size(),int(2*cells.size())-winding,d.wet_rim.size(),vents.size(),frame.joints.size(),
        gap*1000.,below,beyond,open,orphan,invalid,well/3);
    check(!invalid && !below && !beyond && !open && !orphan && !well && gap==0.,
        "G01–G07/G15/H03–H09 实体、唇线、漏斗、射流投影及孔内共边");
    if (type==8) check(m.throats.size()==1 && m.shaft_triangles>0 && m.eyes.empty() &&
        !frame.liquid.points.empty(),"H07 淹没孔喷柱避开内岛");
    if (type==6 || type==7) check(vents.size()==d.wet_rim.size() && frame.joints.size()>vents.size(),
        "H10 局部干岸或缺页仅缩短本段湿周");
    if (!m.mouths.empty()) check(!frame.joints.empty(),"H11–H13 有在途射流时眼缘与湿周均须接至真实首排");
}

} // namespace water_v2_5c2

void test_water_v2_5c2_geometry() {
    using namespace water_v2_5c2;
    for (auto run:{channel,profile,transforms,budgets}) {
        try {run();} catch (const std::exception &e) {check(false,std::string("5C2 ")+e.what());}
    }
    for (int i=0;i<9;++i) try {hole(i);} catch (const std::exception &e) {check(false,std::string("5C2 hole ")+e.what());}
}
