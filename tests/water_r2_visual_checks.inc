namespace water_r2_checks {
using namespace swe;
using water_s1a_checks::field;
constexpr double pi=3.141592653589793;

DynamicWaterSnapshot lake(int side,double h) {
    auto s=field();
    std::fill(s.depth_m.begin(),s.depth_m.end(),h);
    std::fill(s.vx_m_s.begin(),s.vx_m_s.end(),0.);
    std::fill(s.vz_m_s.begin(),s.vz_m_s.end(),0.);
    if (!side) return s;
    std::vector<DrainShaft::Cell> holes;
    for (int j=128-side/4;j<128+side/4;++j) for (int i=128-side/4;i<128+side/4;++i) {
        holes.emplace_back(i,j);
        s.land[j*256+i]=0;
        s.depth_m[j*256+i]=0.;
    }
    auto cluster=DrainShaft::cluster(holes,2.,s.grid.west_m,s.grid.north_m,
        [&](int i,int j){return s.land[j*256+i]!=0;});
    const auto &hole=cluster.at(0);
    auto d=hole.state;
    d.wet_rim=hole.perimeter;
    for (auto &r:d.wet_rim) {r.depth_m=h; r.bed_y=100.;}
    d.limit(5000.,9.81);
    s.drain_shafts.push_back(d);
    return s;
}

void lip(const Waterfall &f) {
    WaterfallMesh m;
    m.build({f});
    const size_t n=f.lip.size(),stride=f.closed_loop ? 2*(n+1) : 2*(n-1);
    int caps=0,arc=0;
    double angle=0.,gap=0.,orthogonal=0.,min_dot=1.;
    for (size_t i=0;i<m.indices.size();i+=3) {
        if (size_t(m.indices[i])<stride && size_t(m.indices[i+1])<stride && size_t(m.indices[i+2])<stride) ++caps;
    }
    for (size_t i=0;i<n;++i) {
        const auto &p=f.lip[i];
        const auto &v=m.positions.at(i);
        gap=std::max(gap,std::hypot(v[0]-p.x,v[1]-p.y,v[2]-p.z));
    }
    for (size_t i=0;i<m.positions.size();++i) {
        const auto &p=m.normals[i];
        const auto &t=m.tangents.at(i);
        orthogonal=std::max(orthogonal,std::abs(std::inner_product(p.begin(),p.end(),t.begin(),0.)));
        if (i<stride) continue;
        const auto &q=m.normals[i-stride];
        const auto &u=m.tangents.at(i-stride);
        const double dot=std::inner_product(p.begin(),p.end(),q.begin(),0.);
        min_dot=std::min(min_dot,std::inner_product(t.begin(),t.begin()+3,u.begin(),0.));
        angle=std::max(angle,std::acos(std::clamp(dot,-1.,1.))*180./pi);
        if (i%stride==1 && p[1]<.9999f && p[1]>=.7071f) ++arc;
    }
    std::printf("  lip loop=%d columns=%zu top_caps=%d arc_rows=%d max_deg=%.9g tangent_min_dot=%.9g orthogonal=%.9g gap_m=%.9g\n",
        int(f.closed_loop),n,caps,arc,angle,min_dot,orthogonal,gap);
    check(!caps && arc>=4 && gap==0. && angle<=18.,"R2 开链与闭环首行无盖，翻唇连续且逐列咬合");
    check(min_dot>.95 && orthogonal<1.e-5 && water_s1a_checks::liquid(m),"R2 纵向切基不跳轴，双壳仅入流断面开放");
}

void falls() {
    auto mouth=lake(0,1.);
    std::vector<RimOutlet> edges;
    for (int i=125;i<=131;++i) {
        mouth.land[126*256+i]=0;
        mouth.depth_m[125*256+i]=1.5-.375*std::abs(128-i);
        mouth.vz_m_s[125*256+i]=2.;
        edges.push_back(water_s1a_checks::outlet(mouth,i,125,0,1));
    }
    lip(water_s1a_checks::hang(mouth,edges).falls.at(0));
    edges.resize(1);
    edges[0].flow_m3s=.08;
    auto trickle=water_s1a_checks::hang(mouth,edges).falls.at(0);
    trickle.drop=100.;
    check(trickle.flow==.08 && MistBuildParams{}.accepts(trickle),"R2 实测单面 0.08 细流完成持续挂帘并获雨雾");
    std::vector<Waterfall> falls;
    double onset=0.,end=0.;
    for (const auto &p:std::vector<std::array<double,4>>{{.08,1.5,100.,.2},{.45,2.5,150.,10.},{1.,4.,503.,80.}}) {
        const auto [h,v,H,q]=p;
        Waterfall f{1,0,0.,0.,600.,1.,0.,q/(v*h),q,q,1.};
        f.drop=H; f.speed=v; f.measured=true;
        for (int i=-1;i<=1;++i) f.lip.push_back({0.,f.width*.5*i,f.y,1.,0.,h,v});
        const auto b=waterfall_breakup(f);
        const bool mist=MistBuildParams{}.accepts(f);
        check(b.onset_m>onset && b.break_m>end && b.onset_m<b.break_m &&
              b.end_m>b.break_m && (H<500. || b.end_m>148.5),
              "R2 起裂和溃散距离按厚度及出速标定");
        onset=b.onset_m; end=b.break_m;
        WaterfallMesh liquid;
        WaterfallMistMesh veil;
        liquid.build({f}); veil.build({f},{1.,-.5});
        const auto still=liquid.positions;
        liquid.apply_wind(1.,-.5);
        check(still.front()==liquid.positions.front() && still.back()[0]<liquid.positions.back()[0] &&
              still.back()[2]>liquid.positions.back()[2],"R2 液核起裂前无风偏，尾丝平滑顺风漂移");
        liquid.apply_wind(0.,0.);
        check(still==liquid.positions,"R2 风向重采不积累位移误差");
        const double duration=veil.uvs.back()[1];
        const double last_drop=veil.positions[veil.positions.size()-4][1]-veil.positions.back()[1];
        const double speed=last_drop/(duration-veil.uvs[veil.uvs.size()-4][1]);
        check(mist && veil.strips.size()==1 && std::abs(liquid.uvs.back()[1]-b.end_fraction*H)<.0001 &&
              (h>.08 || b.end_fraction<.25) && speed>=5. && speed<=9.1,"R2 液态末段与雨丝终速匹配，细瀑起雾");
        std::printf("  breakup h=%.5g v=%.5g H=%.5g Q=%.5g onset_m=%.10g break_m=%.10g liquid_end=%.10g mist=%d rain_m_s=%.7g\n",
                h,v,H,q,onset,end,b.end_fraction,int(mist),speed);
        falls.push_back(f);
    }
    auto small=falls.front();
    small.drop=1.;
    check(waterfall_breakup(small).end_fraction==1. && !MistBuildParams{}.accepts(small),"R2 起裂前完整水舌");
    small.drop=12.; small.flow=.08;
    check(MistBuildParams{}.accepts(small),"R2 12 米落差已越过细水破碎尺度，边界流量仍挂雾");
    std::vector<Waterfall> stress;
    for (int i=0;i<64;++i) {
        auto f=falls[i%3];
        f.x=100.*i;
        for (auto &p:f.lip) p.x=f.x;
        stress.push_back(std::move(f));
    }
    WaterfallMesh m;
    WaterfallMistMesh mist;
    m.build(stress); mist.build(stress,{1.,-1.,12.,.08,1600,0.,0.,true});
    check(m.strips.size()==64 && mist.strips.size()==64 && m.indices.size()/3<=5500 && mist.indices.size()/3<=1600 &&
          mist.strips[0].index_count>mist.strips[63].index_count,"R2 64 口均有液柱与雾帘，近处优先");
    std::printf("  pressure count=%zu liquid=%zu mist=%zu near_mist=%zu far_mist=%zu\n",m.strips.size(),
        m.indices.size()/3,mist.indices.size()/3,mist.strips[0].index_count/3,mist.strips[63].index_count/3);
}

double twice(const DynamicWaterMesh &m,size_t index) {
    const auto &a=m.vertices.at(m.indices.at(index)),&b=m.vertices.at(m.indices.at(index+1)),
               &c=m.vertices.at(m.indices.at(index+2));
    return (b.x-a.x)*(c.z-a.z)-(b.z-a.z)*(c.x-a.x);
}

void shore() {
    auto s=lake(0,0.);
    const auto offset=[](double x,double z){return std::abs((z-256.)*std::sqrt(.75)-.5*(x-256.))-2.5;};
    for (int j=0;j<256;++j) for (int i=0;i<256;++i) {
        const int k=j*256+i;
        const double d=offset(2*i+1,2*j+1)*2.;
        s.bed_y[k]=100.+d;
        s.depth_m[k]=std::max(0.,-d);
    }
    const auto m=build_dynamic_water_mesh(s);
    // 旧网格在变号边的干侧正交角点输出零深。两版都量实际零深边到理论岸线的垂距。
    double old=0.,now=0.,bed_gap=0.;
    for (int j=98;j<158;++j) for (int i=98;i<158;++i) {
        const int k=j*256+i;
        for (int stride:{1,256}) if ((s.depth_m[k]>=.02)!=(s.depth_m[k+stride]>=.02)) {
            const int b=s.depth_m[k]>=.02 ? k+stride : k;
            old=std::max(old,std::abs(offset(2*(b%256),2*(b/256))));
        }
    }
    size_t count=0,bad=0;
    std::set<int> used;
    for (size_t i=0;i<m.indices.size();i+=3) {
        if (!(twice(m,i)>0.)) ++bad;
        if (i<size_t(m.triangles[0])*3) used.insert(m.indices.begin()+i,m.indices.begin()+i+3);
    }
    for (int k:used) {
        const auto &p=m.vertices[k];
        if (p.depth>0.f) continue;
        now=std::max(now,std::abs(offset(p.x,p.z)));
        bed_gap=std::max(bed_gap,std::abs(p.y+m.base_y-100.-2.*offset(p.x,p.z)));
        ++count;
    }
    std::printf("  shore cuts=%zu old_dry_max_m=%.9g new_max_m=%.9g bed_gap_m=%.9g degenerate=%zu\n",count,old,now,bed_gap,bad);
    check(count>120 && old>1. && now<=.15 && bed_gap<.0001 && !bad,"R2 30 度五米槽交线贴实床且无退化面");
    auto dense=lake(0,1.);
    for (int k=0;k<65536;++k) if ((k%256+k/256)%2==0) {
        dense.depth_m[k]=0.;
        dense.bed_y[k]=101.2;
    }
    const auto stress=build_dynamic_water_mesh(dense);
    check(stress.indices.size()/3<=25000 && !stress.indices.empty(),"R2 密集交错鞍点不超水面预算");
    std::printf("  saddle_stress triangles=%zu\n",stress.indices.size()/3);
    for (double dry:{.25,3.}) {
        auto saddle=lake(0,0.);
        const int k=128*256+128;
        saddle.depth_m[k]=saddle.depth_m[k+257]=1.;
        saddle.bed_y[k+1]=saddle.bed_y[k+256]=101.+dry;
        const auto t=build_dynamic_water_mesh(saddle);
        int inner=0;
        for (size_t i=0;i<t.indices.size();i+=3) {
            bool in=true;
            for (int c=0;c<3;++c) {
                const auto &p=t.vertices[t.indices[i+c]];
                in&=p.x>=257 && p.z>=257 && p.x<=259 && p.z<=259;
            }
            if (in) ++inner;
        }
        check(inner==(dry>1. ? 2 : 4),"R2 鞍点按中心符号保留湿连通或拆分");
    }
}

// 在实际三角带上按世界高程插值，避免用同一行号误判不同采样密度的轨迹。
using Point=WaterfallMesh::Point;
Point at_height(const std::vector<Point> &v,size_t column,size_t stride,double y) {
    for (size_t k=column;k+stride<v.size();k+=stride) {
        const auto &a=v[k],&b=v[k+stride];
        if (b[1]>y) continue;
        const double t=std::clamp((a[1]-y)/(a[1]-b[1]),0.,1.);
        return {float(a[0]+t*(b[0]-a[0])),float(y),float(a[2]+t*(b[2]-a[2]))};
    }
    return v.at(v.size()-stride+column);
}

void handoff() {
    Waterfall f{1,31,0.,0.,650.,1.,0.,4.,1.,1.115,1.};
    f.measured=true; f.drop=503.; f.speed=1.7;
    for (double z:{-2.,0.,2.}) f.lip.push_back({0.,z,f.y,1.,0.,.30,f.speed});
    const auto b=waterfall_breakup(f);
    WaterfallMesh liquid;
    WaterfallMistMesh rain,still;
    liquid.build({f}); still.build({f});
    const auto &v=still.positions;
    int near_rows=0;
    for (size_t i=0;i<v.size();i+=3) near_rows+=f.y-v[i][1]<=1.5*b.break_m+.001;
    const double first=v.at(0)[1]-v.at(3)[1];
    double min_out=1.e9,worst=0.,drift=0.;
    for (const auto &w:std::vector<MistBuildParams>{{-3.,0.},{-2.4,1.8},{0.,3.},{3.,0.}}) {
        liquid.apply_wind(w.wind_x,w.wind_z);
        rain.build({f},w);
        for (const auto &p:liquid.positions) min_out=std::min(min_out,double(p[0]));
        for (size_t i=0;i<v.size();++i) {
            const auto &p=rain.positions.at(i);
            min_out=std::min(min_out,double(p[0]));
            drift=std::max(drift,std::hypot(double(p[0]-v[i][0]),double(p[2]-v[i][2])));
        }
        for (double down=b.onset_m;down<=1.35*b.break_m;down+=.1) {
            const auto a=at_height(liquid.positions,1,4,f.y-down);
            const auto c=at_height(liquid.positions,3,4,f.y-down);
            const auto m=at_height(rain.positions,1,3,f.y-down);
            worst=std::max(worst,std::hypot(.5*(a[0]+c[0])-m[0],.5*(a[2]+c[2])-m[2]));
        }
    }
    std::printf("  handoff H=503 near_rows=%d first_m=%.8g min_out_m=%.8g drift_m=%.8g max_gap_m=%.8g mist_faces=%zu\n",
                near_rows,first,min_out,drift,worst,rain.indices.size()/3);
    check(near_rows>=7 && first<3. && rain.indices.size()/3<=56,"R2 细瀑起裂至溃散加密，不增加雾帘面数");
    check(min_out>=0. && drift>5. && drift<=30.,"R2 逆风下液柱双壳和整幅雾帘不穿崖，轻风飘距有界");
    check(worst<.30,"R2 503 米细瀑交接区液雾同高程中心偏差小于 30 cm");

    // 实岛 31 号口：三列保持同一条东西向湿边，局部法线逐渐向西偏转。
    f.drop=568.;
    for (int i=0;i<3;++i) {
        auto &p=f.lip[i];
        p.x=1.-i; p.z=0.;
        p.nx=-std::sin((i+1)*pi/16.); p.nz=std::cos((i+1)*pi/16.);
    }
    liquid.build({f});
    liquid.apply_wind(-3.113,-1.195);
    rain.build({f},{-3.113,-1.195});
    double chord=1.e9,normal=1.e9;
    const auto measure=[&](const auto &points,size_t stride) {
        for (size_t i=0;i<points.size();++i) {
            const auto &p=f.lip[i%stride==3 ? 1 : i%stride];
            const auto &v=points[i];
            chord=std::min(chord,double(v[2]));
            normal=std::min(normal,(v[0]-p.x)*p.nx+v[2]*p.nz);
        }
    };
    measure(liquid.positions,4); measure(rain.positions,3);
    check(chord>=0. && normal>=0.,"R2 局部法线偏离湿边时同时约束弦线和逐列出射方向");
}

void loop_corners() {
    auto s=lake(8,1.);
    const auto &shaft=s.drain_shafts.front();
    for (const auto &p:shaft.wet_rim) {
        const int k=s.index_at(p.x,p.z);
        s.vx_m_s[k]=4.*p.nx; s.vz_m_s[k]=4.*p.nz;
    }
    WaterfallFlow flow;
    flow.update(1,{},1.,&s);
    auto &f=flow.falls.at(0);
    f.drop=120.;
    WaterfallMesh m;
    m.build(flow.falls);
    const size_t n=f.lip.size(),stride=2*(n+1);
    const auto cross=[](const Point &a,const Point &b,const Point &p) {
        return (b[0]-a[0])*(p[2]-a[2])-(b[2]-a[2])*(p[0]-a[0]);
    };
    int crossings=0,flips=0;
    double min_edge=1.e9;
    for (size_t start=0;start<m.positions.size();start+=stride) for (bool back:{false,true}) {
        const auto point=[&](size_t j)->const Point & {
            return m.positions.at(start+(back ? stride-1-j : j));
        };
        for (size_t i=0;i<n;++i) {
            const auto &a=point(i),&b=point(i+1);
            const auto &p=f.lip[i],&q=f.lip[(i+1)%n];
            min_edge=std::min(min_edge,.5*((b[2]-a[2])*(p.nx+q.nx)-(b[0]-a[0])*(p.nz+q.nz)));
            for (size_t j=i+2;j<n;++j) {
                if (!i && j==n-1) continue;
                const auto &c=point(j),&d=point(j+1);
                crossings+=cross(a,b,c)*cross(a,b,d)<0 && cross(c,d,a)*cross(c,d,b)<0;
            }
        }
    }
    for (size_t t=0;t<m.indices.size();t+=3) {
        const int i=m.indices[t],j=m.indices[t+1],k=m.indices[t+2];
        if (i/stride==j/stride && j/stride==k/stride) continue; // 底封口
        const auto &a=m.positions[i],&b=m.positions[j],&c=m.positions[k];
        double facing=0.;
        for (int axis=0;axis<3;++axis) {
            const int u=(axis+1)%3,v=(axis+2)%3;
            facing+=((c[u]-a[u])*(b[v]-a[v])-(c[v]-a[v])*(b[u]-a[u]))*
                    (m.normals[i][axis]+m.normals[j][axis]+m.normals[k][axis]);
        }
        flips+=!(facing>0.);
    }
    std::printf("  corner side=8 columns=%zu rows=%zu crossings=%d flips=%d min_edge_m=%.9g\n",
                n,m.positions.size()/stride,crossings,flips,min_edge);
    check(f.closed_loop && n==16 && crossings==0 && min_edge>.05,"R2 八米天窗逐层检查双壳内角，无自交或逆序");
    check(!flips && water_s1a_checks::liquid(m),"R2 八米天窗逐三角形核对前后壳朝向，无翻面");

    // 斜向阶梯崖口（模拟实岛南口）：局部有远肩 max_reach_m 时，同向阶梯列不得被误裁抛距或翻面。
    Waterfall diag{1,0,0.,0.,1070.,-.33,-.94,18.,95.,8.,3.7};
    diag.measured=true; diag.drop=120.; diag.speed=3.;
    for (int i=0;i<10;++i) {
        const double z=4.-2.*(i>=1)-2.*(i>=4)-2.*(i>=7);
        const double nx=i%3==1 ? -.38 : -.19,nz=i%3==1 ? -.92 : -.98;
        diag.lip.push_back({-8.+2.*i,z,1070.,nx,nz,1.5,3.,i%3==0 ? 25. : 0.,10.,0.});
    }
    WaterfallMesh dm;
    dm.build({diag});
    const size_t dstride=2*(diag.lip.size()-1);
    double min_bridge=1.e9;
    int diag_flips=0;
    for (size_t j=0;j<diag.lip.size();++j) {
        const auto &a=dm.positions.at(j),&b=dm.positions.at(dstride+j);
        min_bridge=std::min(min_bridge,std::hypot(double(b[0]-a[0]),double(b[2]-a[2])));
    }
    for (size_t t=0;t<dm.indices.size();t+=3) {
        const int i=dm.indices[t],j=dm.indices[t+1],k=dm.indices[t+2];
        if (i/dstride==j/dstride && j/dstride==k/dstride) continue;
        // 开链左右尖端列的顶点法线朝两侧，只核对内部主水舌前后壳朝向。
        const auto tip=[&](int id){const size_t c=size_t(id)%dstride; return !c || c==diag.lip.size()-1;};
        if (tip(i) || tip(j) || tip(k)) continue;
        const auto &a=dm.positions[i],&b=dm.positions[j],&c=dm.positions[k];
        double facing=0.;
        for (int axis=0;axis<3;++axis) {
            const int u=(axis+1)%3,v=(axis+2)%3;
            facing+=((c[u]-a[u])*(b[v]-a[v])-(c[v]-a[v])*(b[u]-a[u]))*
                    (dm.normals[i][axis]+dm.normals[j][axis]+dm.normals[k][axis]);
        }
        diag_flips+=!(facing>0.);
    }
    std::printf("  diag_mouth min_bridge_m=%.6g flips=%d\n",min_bridge,diag_flips);
    check(min_bridge>1.14 && diag_flips==0 && water_s1a_checks::liquid(dm),
          "R2 同向斜崖阶梯口不被内角限距误裁，桥段连续且零翻面");
}

void irregular_shafts() {
    for (bool bend:{false,true}) {
        std::vector<DrainShaft::Cell> cells;
        for (int j=123;j<133;++j) {
            cells.emplace_back(125,j);
            if (bend) cells.emplace_back(131,j);
        }
        if (bend) for (int i=126;i<131;++i) cells.emplace_back(i,132);
        auto s=lake(0,bend ? 5.5 : 3.4);
        for (const auto &[i,j]:cells) { s.land[j*256+i]=0; s.depth_m[j*256+i]=0.; }
        const auto cluster=DrainShaft::cluster(cells,2.,s.grid.west_m,s.grid.north_m,
            [&](int i,int j){return s.land[j*256+i]!=0;});
        auto d=cluster.at(0).state;
        d.wet_rim=cluster.front().perimeter;
        for (auto &r:d.wet_rim) {r.depth_m=bend ? 5.5 : 3.4; r.bed_y=100.;}
        d.circulation=2.*pi*.125*d.equiv_diameter_m*std::sqrt(9.81*(bend ? 5.5 : 3.4)*1.08);
        d.limit(200.,9.81);
        s.drain_shafts.push_back(d);
        const auto m=build_dynamic_water_mesh(s);
        double area=0.,eye=0.;
        int invalid=0,inner=0;
        for (const auto &v:m.vertices) {
            invalid+=!std::isfinite(v.x+v.y+v.z+v.gx+v.gz+v.depth+v.vx+v.vz+v.aeration);
            if (v.aeration>.94f) ++inner;
            if (!bend && v.aeration>.94f)
                eye=std::max(eye,std::hypot(v.x+m.west_m-d.x,v.z+m.north_m-d.z));
        }
        for (size_t i=0;i<m.indices.size();i+=3) {
            const double a=twice(m,i);
            invalid+=!(a>0.);
            area+=.5*a;
        }
        const double missing=512.*512.-area;
        std::printf("  irregular bend=%d faces=%d invalid=%d inner=%d slot_eye_m=%.8g uncovered_m2=%.9g\n",
                    int(bend),m.shaft_triangles,invalid,inner,eye,missing);
        check(d.regime==DrainRegime::AirCoreVortex && m.shaft_triangles>0 && !invalid &&
              missing>0. && missing<12. && inner>=4 && (bend || (eye>0. && eye<1.)),
              bend ? "R2 U 形孔不跨陆面或翻面" : "R2 2×20 米槽气眼小于窄向湿周半径，漏斗有限且正向");
    }
}

void shafts() {
    for (int side:{4,12,16}) {
        auto s=lake(side,side==16 ? 1. : 14.);
        auto &d=s.drain_shafts.front();
        if (side==12) {
            d.circulation=2.*pi*d.core_radius*std::sqrt(9.81*hypot(14.,5.));
            d.limit(5000.,9.81);
        }
        const auto m=build_dynamic_water_mesh(s);
        const size_t first=m.indices.size()-3*(m.shaft_triangles+m.skirt_triangles);
        std::set<int> water(m.indices.begin(),m.indices.begin()+first),joint;
        std::map<std::pair<int,int>,int> pairs;
        double min_r=1.e9,min_y=1.e9,gap=0.,area=0.,foam=0.;
        bool good=true;
        for (size_t i=0;i<m.indices.size();i+=3) {
            good&=twice(m,i)>0.;
            area+=.5*twice(m,i);
            for (int c=0;c<3;++c) {
                const int id=m.indices[i+c];
                ++pairs[std::minmax(id,m.indices[i+(c+1)%3])];
                if (i<first) continue;
                const auto &p=m.vertices[id];
                const double r=std::hypot(double(p.x)-256.,double(p.z)-256.);
                min_r=std::min(min_r,r);
                min_y=std::min(min_y,p.y+m.base_y);
                foam=std::max(foam,double(p.aeration));
                good&=p.depth==14 && std::isfinite(p.vx+p.vz+p.gx+p.gz);
                if (water.count(id)) {
                    joint.insert(id);
                    double err=1.e9;
                    for (const auto &v:d.wet_rim) err=std::min(err,std::hypot(p.x+m.west_m-v.x,
                        p.y+m.base_y-v.bed_y-v.depth_m,p.z+m.north_m-v.z));
                    gap=std::max(gap,err);
                }
            }
        }
        if (side==16) {
            WaterfallFlow flow;
            flow.update(1,{water_s1a_checks::outlet(s,124,123,0,1)},1.,&s);
            const auto &f=flow.falls.at(0);
            lip(f);
            std::array<int,4> sides{};
            double clearance=1.e9;
            WaterfallMesh sheet;
            sheet.build(flow.falls);
            for (size_t j=0;j<f.lip.size();++j) {
                const auto &p=f.lip[j];
                const auto &n=sheet.normals[sheet.positions.size()-2*(f.lip.size()+1)+j];
                ++sides[std::abs(p.nx)>std::abs(p.nz) ? (p.nx>0 ? 0 : 1) : (p.nz>0 ? 2 : 3)];
                good&=n[0]*(d.x-p.x)+n[2]*(d.z-p.z)>0 && p.max_reach_m>0.;
                for (size_t i=j;i<sheet.positions.size();i+=2*(f.lip.size()+1)) {
                    const auto &q=sheet.positions[i];
                    const double dist=(q[0]-p.x)*p.nx+(q[2]-p.z)*p.nz;
                    clearance=std::min(clearance,p.max_reach_m-dist);
                }
            }
            check(good && !m.shaft_triangles && f.closed_loop && f.flow==d.flow_m3s && flow.falls.size()==1 &&
                sides==std::array<int,4>{8,8,8,8} && clearance>=-.0001 && area<512.*512.-250.,
                "R2 浅湖天窗四壁湿边闭合且不穿对壁，孔仍开放");
            std::printf("  free side=16 faces=%d walls=%d,%d,%d,%d clearance_m=%.9g\n",
                m.shaft_triangles,sides[0],sides[1],sides[2],sides[3],clearance);
            continue;
        }
        int unpaired=0;
        for (const auto &[edge,count]:pairs) {
            const auto &a=m.vertices[edge.first],&b=m.vertices[edge.second];
            const bool inside=std::max({std::abs(a.x-256),std::abs(a.z-256),std::abs(b.x-256),std::abs(b.z-256)})<24;
            if (inside && count!=2) ++unpaired;
        }
        check(good && joint.size()==d.wet_rim.size() && gap<1.e-3 && m.indices.size()/3<=25000,"R2 外圈与原网格共享整圈索引且深度同源");
        std::printf("  shaft side=%d S=%.8g faces=%d shared=%zu gap_m=%.9g min_y=%.9g depression_m=%.9g eye_m=%.9g foam=%.9g internal_edges=%d area_m2=%.12g\n",
            side,d.submergence_ratio,m.shaft_triangles,joint.size(),gap,min_y,d.surface_y-min_y,min_r,foam,unpaired,area);
        if (side==4) {
            check(!unpaired && min_r==0. && d.surface_y-min_y>0 && d.surface_y-min_y<=.30 &&
                  std::abs(d.surface_y-min_y-d.depression)<1.e-4 &&
                  area==512.*512. && foam==0.,"R2 淹没封盖无孔、无叠片且微凹");
        } else {
            check(unpaired==24 && min_r>0 && m.shaft_triangles==8*24*2 && std::abs(min_y-d.bed_y)<1.e-4 && foam>.9,"R2 漏斗八环且仅气眼开放，压降到达床面");
            const auto coarse=build_dynamic_water_mesh(s,s.grid.west_m+50.,s.grid.north_m+50.);
            double footprint=0.;
            for (size_t i=0;i<coarse.indices.size();i+=3) footprint+=.5*twice(coarse,i);
            std::printf("  coarse_funnel faces=%d area_m2=%.12g delta=%.9g\n",coarse.shaft_triangles,footprint,footprint-area);
            check(coarse.shaft_triangles==m.shaft_triangles && std::abs(footprint-area)<.001,
                  "R2 漏斗处于外圈时局部细化，投影面积保持不变");
            double last=1.e9;
            for (double ratio:{.46,.7,1.,1.25,1.45}) {
                d.mean_depth_m=ratio*d.equiv_diameter_m;
                d.circulation=2.*pi*d.core_radius*std::sqrt(9.81*1.6*d.equiv_diameter_m);
                d.jet(9.81);
                const auto eye=build_dynamic_water_mesh(s);
                double r=1.e9;
                for (const auto &v:eye.vertices) r=std::min(r,std::hypot(v.x-256.,v.z-256.));
                check(r>0 && r<last && r<=.36*d.equiv_diameter_m,"R2 实测吸气眼随淹没比连续收缩");
                std::printf("  eye S=%.5g radius_m=%.9g\n",ratio,r);
                last=r;
            }
        }
    }
}

void border() {
    auto s=lake(0,14.);
    const auto m=build_dynamic_water_mesh(s,NAN,NAN,[](double,double){return 114.25;});
    double lo=1.e9,hi=-1.e9,area=0.,delta=0.;
    for (const auto &p:m.vertices) {
        lo=std::min(lo,double(std::min(p.x,p.z)));
        hi=std::max(hi,double(std::max(p.x,p.z)));
        if (p.x<=0 || p.z<=0 || p.x>=512 || p.z>=512) delta=std::max(delta,std::abs(p.y+p.border_lift-14.25));
    }
    for (size_t i=0;i<m.indices.size();i+=3) area+=.5*twice(m,i);
    check(m.triangles[0]==8192 && lo==-8 && hi==520 && delta==0 && area==528.*528. &&
          m.skirt_triangles==512 && m.indices.size()/3<=25000,"R2 湖面裙边四角闭合，16 米内接平外侧水位");
    const auto land=[](double x,double z){return 3.*(x-1)+2.*(z-1)<1248.;};
    for (int i=0;i<65536;++i) s.land[i]=land(2*(i%256)+1,2*(i/256)+1);
    const auto cliff=build_dynamic_water_mesh(s,NAN,NAN,[&](double x,double z)->std::optional<double> {
        if (land(x-s.grid.west_m,z-s.grid.north_m)) return 114.;
        return {};
    });
    int outside=0;
    for (const auto &p:cliff.vertices) if (!land(p.x,p.z)) ++outside;
    std::printf("  border min=%.7g max=%.7g skirt=%d triangles=%zu area=%.10g stage_error=%.7g cliff_skirt=%d outside=%d\n",
        lo,hi,m.skirt_triangles,m.indices.size()/3,area,delta,cliff.skirt_triangles,outside);
    check(cliff.skirt_triangles>0 && cliff.skirt_triangles<512 && !outside,"R2 斜崖外缘不向空格延伸");
    int masks=0;
    for (int p=0;p<16;++p) {
        const int x=p%4,y=p/4;
        const int rank=4*(2*((x^y)&1)+(y&1))+((x^y)&2)+((y>>1)&1);
        masks|=1<<rank;
    }
    check(masks==65535,"R2 Bayer 4×4 恰取十六个不重复的有序阈值");
}

void packing() {
    const WaterfallLayout liquid{1,32,0,8,16},mist{1,24,0,0,8};
    check(liquid.valid(true) && mist.valid(false) && !mist.valid(true) && !liquid.valid(false),
          "R2 液体与雨雾分别保持 32/24 B 布局");
    Waterfall stream{1,0,0.,0.,300.,1.,0.,6.,3.,3.,1.};
    stream.drop=100.;
    WaterfallBatch batch;
    WaterfallFlow published;
    published.falls={stream};
    batch.accept(1,published);
    bool unchanged=false;
    check(batch.same_sections(published,unchanged) && unchanged,"R2 首次发布后识别相同断面");
    published.falls[0].strength=.33;
    check(batch.same_sections(published,unchanged) && !unchanged &&
          batch.refresh_attributes(published)==WaterfallBatch::Change::attributes &&
          batch.mesh.attributes.back()[2]==.33f && batch.refresh_attributes(published)==WaterfallBatch::Change::none,
          "R2 原拓扑复用，强度仅首次变化时上传");
    WaterfallMesh mesh;
    WaterfallMistMesh rain;
    mesh.build({stream}); rain.build({stream});
    const auto verify=[&](auto &m,const WaterfallLayout &layout) {
        const auto signature=[&]() {
            uint64_t hash=waterfall_hash_seed;
            for (auto index:m.indices) hash=waterfall_hash_index(hash,uint16_t(index));
            return WaterfallTopology{int(m.positions.size()),int(m.indices.size()),hash};
        };
        const auto old=signature();
        const auto uv=m.uvs;
        const auto tangent=m.tangents;
        auto changed=stream;
        changed.strength=.32;
        m.update_attributes({changed});
        bool match=old.matches(signature()) && uv==m.uvs && tangent==m.tangents && m.dirty_end==uv.size();
        std::vector<uint8_t> data(uv.size()*layout.stride);
        for (size_t i=0;i<uv.size();++i) {
            auto *p=data.data()+i*layout.stride;
            pack_waterfall_attribute(p,layout,m,i);
            float strength=0;
            std::memcpy(&strength,p+layout.custom+8,4);
            match&=strength==.32f && std::memcmp(p,m.uvs.data()+i,8)==0;
            if constexpr (std::is_same_v<std::decay_t<decltype(m)>,WaterfallMesh>)
                match&=std::memcmp(p+8,m.uv2s.data()+i,8)==0;
        }
        std::swap(m.indices[0],m.indices[1]);
        check(match && !old.matches(signature()),"R2 仅换属性命中，等长索引换序拒绝复用");
        std::printf("  packed stride=%u count=%d indices=%d fnv=%016llx matched=%d\n",
            layout.stride,old.vertex_count,old.index_count,(unsigned long long)old.index_hash,int(match));
    };
    verify(mesh,liquid);
    verify(rain,mist);
}
} // namespace water_r2_checks

void test_water_r2_visual_core() {
    using namespace water_r2_checks;
    for (auto run:{falls,shore,shafts,border,packing,handoff,loop_corners,irregular_shafts}) {
        try { run(); }
        catch (const std::exception &e) { check(false,std::string("water_r2_visual_core: ")+e.what()); }
    }
}
