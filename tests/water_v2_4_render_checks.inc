namespace water_v2_4 {
using namespace swe;
using Vertex=WaterRenderVertex;
using Pos=Vertex::V3;
using Frame=WaterRenderFrame;
using Clock=std::chrono::steady_clock;
double norm(Pos a,Pos b) {
    return std::hypot(double(a[0])-b[0],double(a[1])-b[1],double(a[2])-b[2]);
}
double area(const WaterTriangles &m,size_t i) {
    const auto &a=m.points[i].position,&b=m.points[i+1].position,&c=m.points[i+2].position;
    return (double(b[0])-a[0])*(c[2]-a[2])-(double(c[0])-a[0])*(b[2]-a[2]);
}
double elapsed(Clock::time_point t) {return std::chrono::duration<double,std::milli>(Clock::now()-t).count();}

void mouth() {
    auto s=water_r2_checks::lake(0,1.);
    s.air_fraction.resize(65536);s.turbulence.resize(65536);
    for (int i=126*256;i<65536;++i) {
        s.land[i]=0;s.depth_m[i]=0.;
    }
    std::vector<RimOutlet> edges;
    FlightWater water;
    for (int x=125;x<=131;++x) {
        const int k=125*256+x;
        s.vz_m_s[k]=4.+.15*(x-125);
        s.air_fraction[k]=float(.15+.01*(x-125));s.turbulence[k]=.75f;
        const auto o=water_s1a_checks::outlet(s,x,125,0,1);
        edges.push_back(o);
        water.emit({uint64_t(x),{o.x,101.,o.z},{0,0,s.vz_m_s[k]},2.},0.,.1,
                   sim::WaterParcel::from_volume(s.vz_m_s[k]*.2));
    }
    s.waterfalls=water_s1a_checks::hang(s,edges);
    s.revision=42;s.sim_time_s=.1;
    water.advance(0.,.1,{});
    Frame render;
    render.build(s,water);
    // 两个独立上传区间各自解出唯一实测端点。不能仅比较两份输入断面。
    std::map<Pos,Vertex> wet,free;
    for (const auto &v:render.outer.points) if (v.position[2]==252.f) wet[v.position]=v;
    for (const auto &v:render.liquid.points) if (!v.lining && !v.age && v.layer==WaterLayer::Core) free[v.position]=v;
    double gap=0,dv=0,dn=0,da=0,dk=0,dh=0;
    bool actual=true;
    for (const auto &[pos,v]:wet) {
        auto it=free.find(pos);
        if (it==free.end()) {actual=false;continue;}
        const auto &q=it->second;
        gap=std::max(gap,norm(v.position,q.position));dv=std::max(dv,norm(v.velocity,q.velocity));
        dn=std::max(dn,norm(v.normal,q.normal));
        da=std::max(da,std::abs(double(v.alpha-q.alpha)));dk=std::max(dk,std::abs(double(v.k-q.k)));
        dh=std::max(dh,std::abs(double(v.thickness-q.thickness)));
        actual&=q.velocity[2]>=4.f && q.alpha>=.14f && q.k==.75f && q.thickness==1.f;
    }
    std::printf("W4 lip vertices=%zu free=%zu gap=%.12g dv=%.12g dn=%.12g da=%.12g dk=%.12g dh=%.12g revision=%llu\n",
        wet.size(),free.size(),gap,dv,dn,da,dk,dh,static_cast<unsigned long long>(render.revision));
    check(wet.size()==8 && free.size()==8 && actual && render.revision==s.revision &&
          gap<=.001 && std::max({dv,dn,da,dk,dh})<1.e-6,"W4 真实 HLL 公共边的位置、矢量、法线、卷气、能量、光程和版本");
}

void curtain() {
    FlightWater water;
    DynamicWaterSnapshot s;
    s.sim_time_s=1.;
    // 三类物理上仍在记账的支流。极小流量和 2 mm 水膜应完全消隐，
    // 位于过渡区的湿边应有部分光学贡献。
    for (auto [x,q,speed]:std::vector<std::array<double,3>>{{101.,3.7e-12,.01},{109.,.008,4.},{61.,.021,1.}}) {
        water.emit({uint64_t(x),{x,100.,0.},{0,0,speed},2.},0.,1.,sim::WaterParcel::from_volume(2.*q));
    }
    water.emit({1000,{7.,100.,0.},{0,0,3.5},22.},-1.4,0.,sim::WaterParcel::from_volume(42.));
    for (int j=0;j<7;++j) {
        const double x=1.+2.*j;
        water.emit({uint64_t(j),{x,100.,0.},{j<3?-4.:4.,0,3.5},2.},0.,1.,sim::WaterParcel::from_volume(4.));
    }
    water.advance(-1.4,2.4,{});
    Frame r;
    r.build_flight(s,water,{});
    int fence=0,partial=0,tips=0,cut_seam=0;
    std::map<float,std::set<Pos>> rows;
    std::map<std::pair<Pos,Pos>,int> seam;
    for (const auto *mesh:{&r.liquid,&r.mist}) for (size_t i=0;i<mesh->points.size();++i) {
        const auto &v=mesh->points[i];
        fence+=v.position[0]>80;
        if (v.lining || v.layer!=WaterLayer::Core) continue;
        if (v.position[0]>40) {partial+=v.density>0 && v.density<1;continue;}
        rows[v.age].insert(v.position);
        tips+=v.front_age>2.f && v.age==v.front_age;
        cut_seam+=v.age==1.f && v.front_age==1.f;
        const auto &q=mesh->points[i-i%3+(i+1)%3];
        if (v.age==1.f && q.age==1.f) ++seam[std::minmax(v.position,q.position)];
    }
    double widest=0,smallest=100.;
    bool connected=true;
    for (const auto &[age,row]:rows) {
        connected&=row.size()==8;
        smallest=std::min(smallest,double((*row.rbegin())[0]-(*row.begin())[0]));
        for (auto it=std::next(row.begin());it!=row.end();++it)
            widest=std::max(widest,norm(*it,*std::prev(it)));
    }
    const double dv=std::accumulate(r.mass.begin(),r.mass.end(),0.)-water.volume();
    std::printf("W4 curtain fence=%d partial=%d rows=%zu seam=%zu width_min=%.7g gap_max=%.7g dv=%.9g\n",
        fence,partial,rows.size(),seam.size(),smallest,widest,dv);
    check(!fence && partial>0 && std::abs(dv)<1.e-10,"W4 干崖微流和毫米水膜零栅栏，过渡区光学淡入且不改水账");
    check(tips && !cut_seam && connected && rows.size()>12 && rows.rbegin()->first>2.f && smallest>=13.9 && widest<3.6 &&
        seam.size()==7 && std::all_of(seam.begin(),seam.end(),[](const auto &a){return a.second==2;}),
        "W4 相向与分叉流速的七面水幕逐排连通，负时间历史与实时前锋共用七条边");
}

void spray() {
    FlightWater water;
    FlightScene scene;
    scene.cloud_y=-570.;
    scene.wind=[](FlightVector,double){return FlightVector{3,0,-1};};
    water.emit({31,{0,0,0},{0,0,.5},3.927},-10.,0.,sim::WaterParcel::from_volume(1.74537));
    water.advance(-10.,10.,scene);
    Frame frame;
    frame.build_flight({},water,{});
    double core_end=0,drop_start=1.e6,drop_end=0,fog_start=1.e6,fog_end=0;
    for (const auto &p:frame.liquid.points) if (p.layer==WaterLayer::Core && !p.lining && p.weight>.05)
        core_end=std::max(core_end,-double(p.position[1]));
    for (const auto *mesh:{&frame.liquid,&frame.mist}) {
        WaterUpload packed;
        packed.pack(*mesh);
        int start=0,end=0,body=0,errors=0;
        for (size_t i=0;i<mesh->points.size();++i) {
            const auto &p=mesh->points[i];
            if (p.layer==WaterLayer::Core) continue;
            // 从上传字节读 UV.y、密度和独立年龄，防止只在 CPU 结构体上通过。
            float a[12];
            std::memcpy(a,packed.attributes.data()+i*WaterUpload::attribute_size,sizeof(a));
            const float u=a[1];
            errors+=u<0 || u>1 || u!=p.longitudinal || a[11]!=1.f+p.age || a[7]>6.f;
            if (u==0 || u==1) {
                start+=u==0;end+=u==1;
                errors+=a[10]!=0.f;
            } else if (a[10]>0.f) {
                ++body;
                const double d=-double(p.position[1]);
                const bool fog=p.layer==WaterLayer::Mist;
                auto &low=fog?fog_start:drop_start;
                auto &high=fog?fog_end:drop_end;
                low=std::min(low,d);high=std::max(high,d);
            }
        }
        check(start && end && body && !errors,"W4 雾与滴层上传的 UV.y=0/1 两端光学贡献严格归零，内部非空且扩散有界");
    }
    std::printf("W4 spray core_to=%.7g drops=%.7g..%.7g fog=%.7g..%.7g\n",
        core_end,drop_start,drop_end,fog_start,fog_end);
    check(core_end>drop_start && drop_end>fog_start && fog_end>core_end,"W4 高崖小流量液核、大滴和随风细雾的实际覆盖区间相交");
    const auto path=std::string(ZHOUZHU_SOURCE_DIR)+"/game/shaders/";
    const auto envelope=read_bytes(path+"waterfall_spray.gdshaderinc");
    check(envelope.find("smoothstep(0.0, 0.10, uv.y)")!=std::string::npos &&
          envelope.find("1.0 - smoothstep(0.82, 1.0, uv.y)")!=std::string::npos &&
          envelope.find("abs(view_y)")!=std::string::npos &&
          read_bytes(path+"waterfall_mist.gdshader").find("spray_envelope(UV,")!=std::string::npos &&
          read_bytes(path+"waterfall.gdshader").find("spray_envelope(UV,")!=std::string::npos,
          "W4 两种切片在片元端共用纵向软边和俯视淡出，含只有两排的撞击片");
}

void front() {
    FlightWater water;
    FlightScene scene;
    scene.cloud_y=-503.;
    scene.wind=[](FlightVector,double){return FlightVector{4,0,-3};};
    const FlightSource src{91,{0,0,0},{4,0,1},20};
    DynamicWaterSnapshot s;
    Frame render;
    double now=0,prev=1.;
    for (double t:{.5,1.,2.,4.515,10.,10.5}) {
        while (now<t) {
            const double to=std::min(t,now+.05);
            if (now<10.) water.emit(src,now,to,sim::WaterParcel::from_volume(80.*(to-now)));
            water.advance(now,to-now,scene);now=to;
        }
        s.sim_time_s=t;
        render.build_flight(s,water,{});
        double head=0,tail=1.e9,last_weight=1.,wind=0;
        std::array<int,3> counts{};
        std::map<float,float> weights;
        for (const auto &v:render.liquid.points) {
            if (v.layer==WaterLayer::Droplets) {++counts[1];continue;}
            if (v.lining) continue;
            ++counts[0];
            tail=std::min(tail,-double(v.position[1]));
            if (-v.position[1]>head) {head=-v.position[1];last_weight=v.weight;}
            weights[v.age]=v.weight;
        }
        for (const auto &v:render.mist.points) {
            ++counts[2];
            wind=std::min(wind,double(v.velocity[2]));
        }
        const double expected=water_v2_3::front(water);
        const double mass=std::accumulate(render.mass.begin(),render.mass.end(),0.);
        std::printf("W4 front t=%.6g measured=%.12g expected=%.12g tail=%.9g core=%.12g drops=%.12g mist=%.12g weight=%.9g n=%d,%d,%d\n",
            t,head,expected,tail,render.mass[0],render.mass[1],render.mass[2],last_weight,counts[0],counts[1],counts[2]);
        check(counts[0]>0 && std::abs(head-expected)<.001 && std::abs(mass-water.volume())<1.e-8,
              "W4 同刻渲染前锋对照三组实际在途库存");
        if (t<=10.) {
            double w=1.,jump=0.;
            bool ordered=true;
            for (auto [age,value]:weights) {
                ordered&=value<=w+1.e-6 && value>=0.;
                jump=std::max(jump,w-value);w=value;
            }
            check(ordered && jump<.15 && last_weight<=prev+1.e-6 &&
                  std::abs(head-4.905*t*t)<.001,"W4 重力前锋、连续液核覆盖率与单调质量损失");
            prev=last_weight;
        }
        if (t==10.) check(head>490. && counts[1]>0 && counts[2]>=18 && wind<0. &&
              *std::min_element(render.mass.begin(),render.mass.end())>0.,
              "W4 503 米实包三层共存、细雾随风离柱");
        if (t>10.) check(std::abs(tail-1.22625)<1.e-4,"W4 关闸后液核尾端离开出口");
    }
    water={};
    water.emit(src,0.,.1,sim::WaterParcel::from_volume(8.));
    water.emit(src,.5,.6,sim::WaterParcel::from_volume(8.));
    water.advance(0.,.6,scene);
    s.sim_time_s=.6;
    render.build_flight(s,water,{});
    int gaps=0;
    for (size_t i=0;i<render.liquid.points.size();i+=3) {
        float lo=100,hi=0;
        for (int j=0;j<3;++j) {
            const auto &v=render.liquid.points[i+j];
            if (v.layer!=WaterLayer::Core) continue;
            lo=std::min(lo,v.age);hi=std::max(hi,v.age);
        }
        gaps+=lo<.25f && hi>.25f;
    }
    check(!gaps && !render.liquid.points.empty(),"W4 闸门重开后不跨越停发时段连面");
}

void shafts() {
    for (int side:{4,12,16}) {
        auto s=water_r2_checks::lake(side,side==16?1.:14.);
        auto &d=s.drain_shafts.front();
        if (side==12) {
            d.circulation=2.*water_v2_3::pi*d.core_radius*std::sqrt(9.81*std::hypot(14.,5.));
            d.limit(5000.,9.81);
        }
        FlightWater flight;
        s.sim_time_s=.2;
        if (side==16) {
            flight.emit({d.id,{d.x,d.bed_y,d.z},{0,-1,0},0,.05,0,true},0.,.2,
                        sim::WaterParcel::from_volume(2.));
            flight.advance(0.,.2,{});
        }
        Frame r;
        r.build(s,flight);
        std::map<std::pair<Pos,Pos>,int> edges;
        int flips=0,open=0,well=0,crossings=0,invalid_air=0;
        double minimum=1.e9,foam=0,eye_min=1.e9,eye_max=0;
        std::map<float,std::set<Pos>> rings;
        for (const auto *m:{&r.bed,&r.liquid}) for (size_t i=0;i<m->points.size();i+=3) {
            // 离散滴是浮空的速度条带，没有贴床边。对其另验三维面积和真实组质量。
            if (m->points[i].layer==WaterLayer::Droplets) {
                const auto &a=m->points[i],&b=m->points[i+1],&c=m->points[i+2];
                const double ab=norm(a.position,b.position),bc=norm(b.position,c.position),ac=norm(a.position,c.position);
                check(a.weight>0 && std::min({ab+bc-ac,ab+ac-bc,bc+ac-ab})>0,"W4 竖向飞滴三维面积为正");
                continue;
            }
            if (m->points[i].lining) continue;
            flips+=area(*m,i)<=0;
            for (int k=0;k<3;++k) {
                const auto &p=m->points[i+k];
                const auto &a=p.position,&b=m->points[i+(k+1)%3].position;
                ++edges[std::minmax(a,b)];
                minimum=std::min(minimum,r.y+a[1]);
                if (p.layer==WaterLayer::Core) {
                    invalid_air+=p.alpha>flight.packets.front().alpha+1.e-6;
                } else foam=std::max(foam,double(p.alpha));
                if (p.layer==WaterLayer::Core) rings[p.age].insert(a);
                if (p.layer==WaterLayer::Well) ++well;
                if (p.layer==WaterLayer::Bed && p.density==1.f) {
                    const double radius=std::hypot(a[0]-256.,a[2]-256.);
                    eye_min=std::min(eye_min,radius);eye_max=std::max(eye_max,radius);
                }
            }
        }
        for (const auto &[e,n]:edges) {
            const auto near=[](const Pos &p){return std::max(std::abs(p[0]-256),std::abs(p[2]-256))<32;};
            if (near(e.first) && near(e.second) && n!=2) ++open;
        }
        // 独立检查不同列之间的投影相交，不用三角形面积代替自交检验。
        const auto orient=[](Pos a,Pos b,Pos c) {
            return (b[0]-a[0])*(c[2]-a[2])-(b[2]-a[2])*(c[0]-a[0]);
        };
        for (const auto &[age,ring]:rings) {
            std::vector<std::pair<Pos,Pos>> segments;
            for (const auto &[e,n]:edges) if (ring.count(e.first) && ring.count(e.second)) segments.push_back(e);
            for (const auto &[a,b]:segments) for (const auto &[c,f]:segments) {
                crossings+=orient(a,b,c)*orient(a,b,f)<0 && orient(c,f,a)*orient(c,f,b)<0;
            }
        }
        std::printf("W4 shaft side=%d core=%.9g min_y=%.9g well=%d eye_spread=%.9g flips=%d open=%d crossings=%d foam=%.9g\n",
            side,d.air_core,minimum,well,eye_max?eye_max-eye_min:0.,flips,open,crossings,foam);
        check(!flips && !crossings && !invalid_air && foam==0.,"W4 孔口无反面、自交或无来源白框");
        if (side==4) check(!well && !open && !d.air_core && std::abs(d.surface_y-minimum-d.depression)<.001,
            "W4 深孔微凹封盖闭合");
        if (side==12) check(!well && open==48 && d.air_core>0 && eye_max>0 &&
            eye_max-eye_min<.001 && std::abs(minimum-d.bed_y)<.001,
            "W4 Rankine 圆形眼缘开放至床面，未发射液柱时没有假井底");
        if (side==16) check(rings.size()>=8 && open==int(d.wet_rim.size()) && !well &&
            std::abs(minimum-(d.bed_y-.2-4.905*.04))<.001,"W4 浅孔唯一开放边是尚在下落的前锋");
    }
}

DynamicWaterSnapshot snapshot(const TiledMacroWater &m,uint64_t revision) {
    DynamicWaterSnapshot s;
    const auto &fine=*m.fine();
    s.revision=revision;s.macro=m.snapshot();s.grid=fine.grid();
    s.sim_time_s=m.audit().elapsed_s;
    for (const auto &b:fine.bed()) {s.bed_y.push_back(b.bed_y);s.land.push_back(b.holds_water());}
    for (const auto &q:fine.cells()) {
        s.depth_m.push_back(q.h);
        s.vx_m_s.push_back(q.h?q.hu/q.h:0.);
        s.vz_m_s.push_back(q.h?q.hv/q.h:0.);
    }
    s.drain_shafts=s.macro.drain_shafts();
    s.shore.update(s,nullptr,0.,fine.bed());
    return s;
}

void window() {
    JobPool pool;pool.start(4);
    auto b=std::make_shared<water_v2_3::Lake>();
    MacroTerrain t{b,{},[](double,double,const auto &){return 14.;}};
    TiledMacroWater lake(t,pool,water_r1_checks::budget,0.);
    lake.activate(256,256);
    lake.sleep();
    water_v2_2::evolve(lake,.25,{{256,256,768,768,-32768.}},.01);
    const auto near=lake.read(400,512).value(),far=lake.read(910,512).value();
    check(near.stage_m<114. && std::abs(near.stage_m-far.stage_m)<1.e-8,
          "W4 跨页湖库抽排后近岸、远岸同降");
    lake.activate(128,256);
    const auto old=snapshot(lake,52);
    Frame a,batch;
    a.build(old,old.macro.flight());
    lake.activate(384,256);
    const auto moved=snapshot(lake,53);
    batch.build(moved,moved.macro.flight());
    // 相机保持在 512,512。左、右两点各自交换一次 L0/L1 所有权。
    auto sample=[](const Frame &f,int x,int z) {
        for (const auto *m:{&f.bed,&f.outer}) for (size_t i=0;i<m->points.size();i+=3) {
            const auto &a=m->points[i].position,&b=m->points[i+1].position,&c=m->points[i+2].position;
            const auto bary=[&](Pos p,Pos q) {
                return ((p[0]+f.x-x)*(q[2]+f.z-z)-(p[2]+f.z-z)*(q[0]+f.x-x))/area(*m,i);
            };
            const double weights[]={bary(b,c),bary(c,a),bary(a,b)};
            if (*std::min_element(weights,weights+3)<-1.e-7) continue;
            Vertex out;
            for (int j=0;j<3;++j) {
                const auto &p=m->points[i+j];
                const float w=float(weights[j]);
                for (int k=0;k<3;++k) {
                    out.position[k]+=p.position[k]*w;out.normal[k]+=p.normal[k]*w;
                    out.velocity[k]+=p.velocity[k]*w;
                }
                out.thickness+=p.thickness*w;out.alpha+=p.alpha*w;out.k+=p.k*w;
            }
            return out;
        }
        throw std::runtime_error("missing shared field vertex");
    };
    double dh=0,dn=0,color=0,bank=0;
    for (int x:{320,448,512,576,704}) {
        const auto p=sample(a,x,512),q=sample(batch,x,512);
        dh=std::max({dh,std::abs(a.y+p.position[1]-batch.y-q.position[1]),
                       std::abs(a.y+p.position[1]-near.stage_m)});
        dn=std::max(dn,norm(p.normal,q.normal));
        color=std::max({color,norm(p.velocity,q.velocity),std::abs(double(p.thickness-q.thickness)),
                        std::abs(double(p.alpha-q.alpha)),std::abs(double(p.k-q.k)),
                        std::abs(std::exp(-.23*p.thickness)-std::exp(-.23*q.thickness))});
        const auto wet=[](const Frame &frame,int x,int channel) {
            const int i=int((x-frame.cache.x)/2.),j=int((512.-frame.cache.z)/2.);
            return frame.shore.at(4*(j*Frame::side+i)+channel)/255.;
        };
        for (int channel=0;channel<3;++channel)
            bank=std::max(bank,std::abs(wet(a,x,channel)-wet(batch,x,channel)));
    }
    const auto level=a.atlas.sample(0,-1,0),next=batch.atlas.sample(0,-1,0);
    const auto tris=std::max(a.triangles(),batch.triangles());
    std::printf("W4 window near=%.12g far=%.12g atlas=%.12g moved=%.12g dh=%.12g dn=%.12g material=%.12g bank=%.12g triangles=%d\n",
        near.stage_m,far.stage_m,level[0],next[0],dh,dn,color,bank,tris);
    check(level[3]>0 && next[3]>0 && std::abs(level[0]+114.-near.stage_m)<.0001 &&
          std::abs(next[0]+114.-near.stage_m)<.0001 && dh<.0001 && dn<1.e-5 && color<1.e-5 && bank<1.e-5 &&
          tris<=35000,"W4 固定机位跨精细窗的渲染顶点、L0 纹理、法线、吸收及湿岸连续");
    WaterAtlas sections;
    sections.build({{-1,7,8.,103.,2.,-1.,12,true},{-1,7,24.,101.,4.,1.,8,true}});
    check(sections.sample(-1,7,16.)==WaterAtlas::Texel{102.f,3.f,0.f,1.f},"W4 实时 1D 链距、断面流速与水头插值");
    const auto path=std::string(ZHOUZHU_SOURCE_DIR)+"/game/shaders/";
    sections.build({{0,-1,0,NAN,0,0,0,false},{1,-1,0,INFINITY,0,0,1,true},
                    {-1,2,8,NAN,0,0,0,true},{-1,2,8,73.,1,2,4,true},{-1,2,8,0,0,0,8,false}});
    WaterUpload padding;
    padding.pack(a.bed,a.bed.triangles()+1);
    const auto *last=padding.vertices.data()+12*(padding.count-3);
    const auto field=read_bytes(path+"water_field.gdshaderinc");
    check(sections.sample(0,-1,0)[3]<0 && sections.sample(1,-1,0)[3]<0 &&
          sections.sample(-1,2,8)==WaterAtlas::Texel{73,1,2,1} &&
          std::memcmp(last,last+12,12)==0 && std::memcmp(last,last+24,12)==0 &&
          field.find("else if (field.w > 0.0)")!=std::string::npos &&
          std::all_of(sections.texels.begin(),sections.texels.end(),[](auto t){
              return std::all_of(t.begin(),t.end(),[](float v){return std::isfinite(v);});
          }),"W4 远景干段与零面积不污染湿水头，废弃槽整面退化防竖针");
    for (const auto name:{"island_water.gdshader","island_water_far.gdshader"}) {
        const auto shader=read_bytes(path+name);
        check(shader.find("water_field_owner(v_group_xz - water_field_center)")!=std::string::npos &&
              shader.find("water_coverage(")==std::string::npos && shader.find("water_basis(")!=std::string::npos &&
              shader.find("freshwater_waves(")!=std::string::npos && shader.find("water_optics_shade(")!=std::string::npos,
              "W4 跨窗近远水共用覆盖判定、切线和波场，透射只绘制一次");
    }
    for (const auto name:{"water_coverage.gdshaderinc","island_water.gdshader","island_water_far.gdshader","water_optics.gdshaderinc",
                           "water_field.gdshaderinc","ground.gdshader"}) {
        const auto shader=read_bytes(std::string(ZHOUZHU_SOURCE_DIR)+"/game/shaders/"+name);
        check(!shader.empty() && shader.find("dynamic_water_pixel")==std::string::npos &&
              shader.find("bayer4x4")==std::string::npos && shader.find("dynamic_water_keep")==std::string::npos &&
              shader.find("min(inside.x, inside.y)")==std::string::npos,"W4 水面、湿岸无矩形抖动裁剪");
    }
}

void real_shaft() {
    JobPool pool;pool.start(4);
    const hydro_recalc_checks::Field f;
    constexpr double x=45202.,z=-19786.;
    TiledMacroWater initial(f.bed(),pool,water_r1_checks::budget,0.);
    initial.activate(water_r1_checks::origin(x),water_r1_checks::origin(z));
    const auto edits=std::make_shared<const MacroTerrainEdits>(MacroTerrainEdits{}.punch(*f.body,
        {x-8,z-8,x+8,z+8}));
    std::set<swe::TileKey> keys;
    for (int i:{-1,1}) for (int j:{-1,1}) keys.insert(swe::TileKey::at(x+i*8,z+j*8));
    auto m=initial.with_bed(f.bed(edits),keys);
    double error=0;
    for (double t:{.5,2.}) {
        water_r1_checks::advance(*m,t-m->audit().elapsed_s,error,.05);
        const auto s=snapshot(*m,10);
        Frame frame;
        frame.build(s,s.macro.flight(),nullptr,x,z);
        const auto &d=s.drain_shafts.at(0);
        double min_r=1.e9,deep=0,min_all=1.e9,min_ratio=1.,max_error=0.;
        std::map<float,Pos> edge;
        std::set<float> tested;
        int flips=0;
        for (const auto &joint:frame.joints) edge[joint.core.across]=joint.core.position;
        for (size_t i=0;i<frame.liquid.points.size();++i) {
            const auto &v=frame.liquid.points[i];
            if (v.lining || v.layer!=WaterLayer::Core) continue;
            const auto radius=std::hypot(v.position[0]+frame.x-x,v.position[2]+frame.z-z);
            if (radius>20.) continue;
            const double down=d.bed_y-v.position[1]-frame.y;
            if (down>=1. && down<=2.) {
                min_r=std::min(min_r,radius);
                const auto &a=edge.at(v.across);
                const double ox=a[0]+frame.x,oz=a[2]+frame.z;
                min_ratio=std::min(min_ratio,radius/std::hypot(ox-x,oz-z));
                const auto it=std::find_if(d.wet_rim.begin(),d.wet_rim.end(),[&](const auto &q){
                    return std::hypot(q.x+q.nx-q.nz-ox,q.z+q.nz+q.nx-oz)<.001;
                });
                if (it==d.wet_rim.end()) continue;
                const auto other=std::find_if(d.wet_rim.begin(),d.wet_rim.end(),[&](const auto &q){
                    return std::hypot(q.x+q.nx+q.nz-ox,q.z+q.nz-q.nx-oz)<.001;
                });
                check(other!=d.wet_rim.end(),"W4 直段及转角由相邻两个湿面共用");
                if (other==d.wet_rim.end()) continue;
                double speed=it->vx*it->nx+it->vz*it->nz;
                if (it->nx==other->nx && it->nz==other->nz)
                    speed=.5*(speed+other->vx*other->nx+other->vz*other->nz);
                if (speed<=0.) continue;
                const double seconds=std::sqrt(2.*(a[1]-v.position[1])/9.81);
                const double distance=(v.position[0]-a[0])*it->nx+(v.position[2]-a[2])*it->nz;
                max_error=std::max(max_error,std::abs(distance-speed*seconds));
                tested.insert(v.across);
            }
            if (!(i%3) && area(frame.liquid,i)<=0.) ++flips;
            deep=std::max(deep,down);
            min_all=std::min(min_all,radius);
        }
        std::printf("W4 real_shaft t=%.7g rim=%zu joints=%zu down=%.9g min_r=%.8g all=%.8g ratio=%.8g columns=%zu dx_err=%.8g flips=%d\n",
            s.sim_time_s,d.wet_rim.size(),frame.joints.size(),deep,min_r,min_all,min_ratio,tested.size(),max_error,flips);
        check(d.regime==DrainRegime::FreeFallShaft && frame.joints.size()==32 && !flips &&
              tested.size()==32 && min_ratio>=.5 && min_all>4. && max_error<.001,
              "W4 实岛 16 米浅孔下落 1–2 米时逐面服从局部入流抛距，全部湿周半径至少保留一半");
        check(std::abs(deep-water_v2_3::front(s.macro.flight()))<.001 &&
              (t<1. ? deep>1. && deep<1.5 : deep>19. && deep<21.),"W4 浅孔整圈前锋取自同一真实在途截面");
    }
}

void crossing() {
    JobPool pool;pool.start(4);
    for (int side:{4,16}) {
        auto b=std::make_shared<water_v2_3::Lake>();
        b->side=side;
        const double h=side==4?14.:1.;
        TiledMacroWater lake({b,{},[h](double,double,const auto &){return h;}},pool,water_r1_checks::budget,0.);
        lake.activate(512,256);
        double error=0;
        water_r1_checks::advance(lake,.2,error,.025);
        Frame outside,inside;
        auto first=snapshot(lake,10);
        outside.build(first,first.macro.flight(),nullptr,512,512);
        lake.activate(256,256);
        auto second=snapshot(lake,11);
        inside.build(second,second.macro.flight(),&outside.cache,512,512);
        double levels[2]={1.e9,1.e9},jets[2]={1.e9,1.e9};
        int index=0;
        for (const auto *frame:{&outside,&inside}) {
            for (auto *mesh:{&frame->bed,&frame->outer,&frame->liquid}) for (const auto &p:mesh->points)
                if (std::hypot(p.position[0]+frame->x-512,p.position[2]+frame->z-512)<(side==4?3.:14.)) {
                    if (p.layer==WaterLayer::Core) jets[index]=std::min(jets[index],frame->y+p.position[1]);
                    if (p.layer==WaterLayer::Bed) levels[index]=std::min(levels[index],frame->y+p.position[1]);
                }
            ++index;
        }
        std::printf("W4 cross side=%d shared=%zu,%zu levels=%.12g,%.12g front=%.12g,%.12g delta=%.12g\n",side,outside.joints.size(),
                inside.joints.size(),levels[0],levels[1],jets[0],jets[1],std::abs(levels[0]-levels[1]));
        check(jets[0]<100. && std::abs(jets[0]-jets[1])<.001 &&
              levels[0]<114. && std::abs(levels[0]-levels[1])<.001 &&
              (side==4 ? levels[0]>113. : outside.joints.size()==32 && inside.joints.size()==32),
              "W4 实际控制体跨越 L1 边界，深孔封盖与浅孔湿周、下落前锋连续");
    }
}

void updates() {
    FlightWater water;
    FlightScene scene;scene.cloud_y=-503.;
    DynamicWaterSnapshot s;
    Frame r;
    std::array<WaterUpload,2> buffers,old;
    const int capacity[]={Frame::fall_limit,Frame::mist_limit};
    int rebuilds=0,peak_faces=0,batches=0;
    double peak=0,mean=0,pack=0,transfer=0;
    uint64_t uploaded=0,full=0;
    for (int frame=0;frame<100;++frame) {
        const double t=.05*frame;
        water.emit({7,{0,0,0},{4.,0,1.},20},t,t+.05,sim::WaterParcel::from_volume(4.));
        water.advance(t,.05,scene);
        s.sim_time_s=t+.05;
        r.build_flight(s,water,{});
        const auto start=Clock::now();
        buffers[0].pack(r.liquid,capacity[0]);
        buffers[1].pack(r.mist,capacity[1]);
        const auto middle=Clock::now();
        for (int k=0;k<2;++k) {
            const auto &buf=buffers[k];
            auto &dst=old[k];
            if (dst.count!=buf.count) {
                ++rebuilds;dst.count=buf.count;
                dst.vertices.resize(buf.vertices.size());dst.attributes.resize(buf.attributes.size());
            }
            const auto push=[&](uint8_t *to,const uint8_t *from,size_t n,int stride) {
                const auto part=WaterUpload::dirty(to,from,n,stride);
                if (part.size) std::memcpy(to+part.offset,from+part.offset,part.size);
                uploaded+=part.size;full+=n;
            };
            const size_t pos=12*buf.count;
            push(dst.vertices.data(),buf.vertices.data(),pos,4);
            push(dst.vertices.data()+pos,buf.vertices.data()+pos,buf.vertices.size()-pos,4);
            push(dst.attributes.data(),buf.attributes.data(),buf.attributes.size(),48);
        }
        const double ms=elapsed(start);
        peak=std::max(peak,ms);mean+=ms/100.;
        const double worker=std::chrono::duration<double,std::milli>(middle-start).count();
        pack=std::max(pack,worker);transfer=std::max(transfer,ms-worker);
        for (int k=0;k<2;++k) check(old[k].vertices==buffers[k].vertices && old[k].attributes==buffers[k].attributes,
                                     "W4 子区更新后的两个缓冲逐字节一致");
        peak_faces=std::max(peak_faces,r.triangles());
        batches=std::max(batches,int(!r.liquid.points.empty())+int(!r.mist.points.empty()));
    }
    const int budget=Frame::bed_limit+Frame::outer_limit+Frame::fall_limit+Frame::mist_limit;
    std::printf("W4 updates frames=100 initial=2 rebuilds=%d peak=%.8g mean=%.8g pack=%.8g transfer=%.8g changed=%llu full=%llu flight=%d capacity=%d calls=%d shadows=%d\n",
        rebuilds-2,peak,mean,pack,transfer,static_cast<unsigned long long>(uploaded),static_cast<unsigned long long>(full),
        peak_faces,budget,batches+2,int(Frame::casts_shadows));
    check(rebuilds==2 && uploaded<full && peak<=1. && peak_faces<=capacity[0]+capacity[1] &&
          budget<=35000 && batches+2<=8 && !Frame::casts_shadows,"W4 百帧固定容量、变更区间、主线程预算和阴影");
}

void publication() {
    // 运行真实水线程，保留旧帧跨越一次推进和一次切窗，再核对备料没有串版。
    const hydro_recalc_checks::Field island;
    const auto root=std::string(ZHOUZHU_SOURCE_DIR)+"/build/island-body-6068-hydro2/game/groups/6068/watershed/";
    GenConfig config;
    std::string error;
    if (!parse_gen_config(read_bytes(root+"config.tsv"),config,error)) throw std::runtime_error(error);
    const auto wx=read_bytes(root+"weather.bin");
    const auto weather=gen_export::read_watershed_weather(reinterpret_cast<const uint8_t*>(wx.data()),wx.size(),6068,config);
    struct Published final : WaterRenderPayload {
        Frame mesh;
        double time=0;
        uint64_t window=0;
    };
    const auto prepare=[](const DynamicWaterSnapshot &s,const WaterRenderPayload *prior) {
        auto data=std::make_shared<Published>();
        auto old=static_cast<const Published *>(prior);
        data->time=s.sim_time_s;
        data->window=s.window_id;
        data->mesh.build(s,s.macro.flight(),old ? &old->mesh.cache : nullptr,
            s.grid.west_m+256.,s.grid.north_m+256.);
        return data;
    };
    {
        DynamicWaterRuntime east(island.opening,island.input,weather,island.version,4,island.calendar,prepare);
        east.set_center(45242.65,-17275.99);
        const auto initial=east.advance_sync_for_test(0.);
        east.stop();
        if (!initial || !initial->render) throw std::runtime_error("east opening missing: "+east.diagnostics().render_error);
        const auto &mesh=static_cast<const Published &>(*initial->render).mesh;
        std::map<Pos,int> boundary;
        for (const auto &joint:mesh.joints) ++boundary[joint.core.position];
        const int ends=int(std::count_if(boundary.begin(),boundary.end(),[](auto &e){return e.second==1;}));
        std::map<std::pair<float,Pos>,Pos> normals;
        double seam=0;
        for (const auto &v:mesh.liquid.points) {
            if (v.lining || v.layer!=WaterLayer::Core || std::hypot(v.position[0]+mesh.x-45242.65,v.position[2]+mesh.z+17275.99)>25.) continue;
            const auto [it,added]=normals.emplace(std::make_pair(v.age,v.position),v.normal);
            if (!added) seam=std::max(seam,norm(v.normal,it->second));
        }
        std::printf("W4 east edges=%zu unique=%zu ends=%d samples=%zu seam=%.7g\n",
            mesh.joints.size()/2,boundary.size(),ends,normals.size(),seam);
        check(ends==2 && boundary.size()>=4 && mesh.joints.size()==2*(boundary.size()-1) &&
              normals.size()>boundary.size() && seam<1.e-6,
              "W4 实岛东岸开局弯折崖唇连续，液核下落共边法线一致");
    }
    DynamicWaterRuntime runtime(island.opening,island.input,weather,island.version,4,island.calendar,prepare);
    runtime.set_center(22904.,-36573.);
    auto first=runtime.advance_sync_for_test(0.);
    auto next=runtime.advance_sync_for_test(.25);
    const auto audit=runtime.advance_sync_for_test(1.01983-.25);
    runtime.set_center(22968.,-36573.,audit);
    auto last=runtime.advance_sync_for_test(0.);
    runtime.set_center(34595.,-12327.,last);
    auto high=runtime.advance_sync_for_test(0.);
    runtime.stop();
    int joints=0;
    double worst=0;
    for (auto &s:{first,next,audit,last,high}) {
        if (!s || !s->error.empty() || !s->render) throw std::runtime_error(s?s->error+runtime.diagnostics().render_error:"runtime missing frame");
        auto &payload=static_cast<const Published &>(*s->render);
        const auto &f=payload.mesh;
        const double live=std::accumulate(f.mass.begin(),f.mass.end(),0.);
        if (s==audit || s==high) {
            const auto &falls=first->waterfalls.falls;
            const int reach=s==audit ? 0 : 31;
            const auto fall=std::find_if(falls.begin(),falls.end(),[&](const auto &q){return q.reach==reach;});
            if (fall==falls.end()) throw std::runtime_error("missing natural opening");
            std::map<float,std::set<Pos>> rows;
            int stray=0,drops=0,fog=0;
            for (const auto *mesh:{&f.liquid,&f.mist}) for (const auto &v:mesh->points) {
                const double lateral=std::hypot(v.position[0]+f.x-fall->x,v.position[2]+f.z-fall->z);
                if (lateral>=100.) continue;
                if (v.layer==WaterLayer::Core && !v.lining && v.age<=1.01984f) {
                    if (lateral>15.) ++stray;
                    else rows[v.age].insert(v.position);
                }
                if (v.density>0.) {
                    drops+=v.layer==WaterLayer::Droplets;
                    fog+=v.layer==WaterLayer::Mist;
                }
            }
            int wall=0,impact=0,full=0;
            double extent=0,wet_extent=0,depth_extent=0;
            for (const auto &[cell,w]:s->macro.flight().wet_wall) {
                const auto dist=std::hypot(2.*cell.first+1-fall->x,2.*cell.second+1-fall->z);
                if (dist>400.) continue;
                ++wall;
                wet_extent=std::max(wet_extent,dist);
            }
            for (const auto &hit:s->macro.flight().impacts)
                if (std::hypot(hit.point.x-fall->x,hit.point.z-fall->z)<400.) ++impact;
            for (const auto *mesh:{&f.liquid,&f.mist}) for (const auto &v:mesh->points) {
                const double lateral=std::hypot(v.position[0]+f.x-fall->x,v.position[2]+f.z-fall->z);
                if (lateral>400. || v.density==0.f || (v.layer==WaterLayer::Core && v.thickness<.00008)) continue;
                extent=std::max(extent,lateral);
                depth_extent=std::max(depth_extent,fall->y-v.position[1]-f.y);
                full+=lateral>50.;
            }
            std::printf("W4 cliff reach=%d n_wet_wall=%d r_wet=%.7g n_impact=%d extent=%.7g depth=%.7g outer=%d\n",
                reach,wall,wet_extent,impact,extent,depth_extent,full);
            if (reach==31) check(!full && extent>0 && extent<2.*fall->width,
                "W4 实岛高崖可见水帘和雾不超宽，侧面没有大面积切片");
            int broken=0;
            for (const auto &[age,row]:rows) if (row.size()!=(reach==0?6:2)) ++broken;
            std::printf("W4 island reach=%d rows=%zu broken=%d stray=%d drop_samples=%d mist_samples=%d\n",
                reach,rows.size(),broken,stray,drops,fog);
            check(!stray && !broken && rows.size()>=8 && drops && fog,
                  "W4 实岛南口五个相邻湿面与高崖主流逐排成幕，干崖无孤立发射，滴雾均有采样");
        }
        int invalid=0;
        for (const auto *mesh:{&f.bed,&f.outer}) for (size_t i=0;i<mesh->points.size();i+=3)
            invalid+=area(*mesh,i)<=0;
        for (const auto &joint:f.joints) {
            ++joints;
            worst=std::max({worst,norm(joint.bed.position,joint.core.position),
                norm(joint.bed.normal,joint.core.normal),norm(joint.bed.velocity,joint.core.velocity)});
        }
        std::printf("W4 published rev=%llu window=%llu t=%.9g bed=%d outer=%d liquid=%d mist=%d shared=%zu invalid=%d mass=%.12g\n",
            static_cast<unsigned long long>(f.revision),static_cast<unsigned long long>(payload.window),payload.time,
            f.bed.triangles(),f.outer.triangles(),f.liquid.triangles(),f.mist.triangles(),f.joints.size(),invalid,live);
        check(payload.time==s->sim_time_s && payload.window==s->window_id && f.revision==s->revision &&
              std::abs(live-s->flight_m3)<1.e-7 && !invalid && f.bed.triangles()>0 && f.liquid.triangles()>0 &&
              f.bed.triangles()<=Frame::bed_limit && f.outer.triangles()<=Frame::outer_limit && f.triangles()<=35000,
              "W4 实岛接受帧原子携带同刻贴床、离床、雾与光学数据");
    }
    check(first->revision<next->revision && next->revision<last->revision && first->window_id!=last->window_id &&
          joints>0 && worst<=.001,"W4 实岛同口换窗、旧帧不被覆盖、公共出口不漂移");
    for (const auto &f:first->waterfalls.falls)
        std::printf("W4 camera reach=%d x=%.9f y=%.9f z=%.9f nx=%.8g nz=%.8g width=%.9g drop=%.9g\n",
                    f.reach,f.x,f.y,f.z,f.nx,f.nz,f.width,f.drop);
    for (const auto p:std::vector<std::pair<double,double>>{{44720,-19390},{45042,-19488},{45202,-19786},{44830,-19030}}) {
        const auto sf=island.body->sample_surface(p.first,p.second);
        const auto q=island_body_water_at(*island.opening,p.first,p.second,sf,sf.ground_y);
        std::printf("W4 site x=%.9g y=%.12g z=%.9g depth=%.9g lake=%d\n",p.first,q.stage,p.second,q.depth,q.lake);
    }
}

void impact() {
    FlightWater water;
    for (auto kind:{ImpactKind::Ground,ImpactKind::Water,ImpactKind::Wall,ImpactKind::Cloud}) {
        WaterImpact hit;
        hit.kind=kind;hit.cell_i=int(kind);hit.point={32.*int(kind),5.,20.};
        hit.normal=kind==ImpactKind::Wall ? FlightVector{1,0,0} : FlightVector{0,1,0};
        hit.power_w=10000.;
        water.impacts.push_back(hit);
    }
    water.wet_wall[{3,2}]=.875;
    Frame r;
    r.build_flight({},water,{});
    int splash=0,fog=0;
    for (const auto &v:r.mist.points) {
        splash+=v.layer==WaterLayer::Splash;fog+=v.layer==WaterLayer::Mist;
    }
    check(r.impact_power==30000. && splash>0 && fog>0 && r.contacts.size()==4 &&
          std::any_of(r.contacts.begin(),r.contacts.end(),[](auto &c){return c.wet==.875;}),
          "W4 三类撞击功率进入飞溅和雾层，云海不发光，湿壁记忆同帧发布");
}
} // namespace water_v2_4

void test_water_v2_4_render() {
    using namespace water_v2_4;
    for (auto run:{mouth,curtain,spray,front,shafts,real_shaft,window,crossing,updates,impact,publication}) {
        try {run();}
        catch (const std::exception &e) {check(false,std::string("W4 ")+e.what());}
    }
}
