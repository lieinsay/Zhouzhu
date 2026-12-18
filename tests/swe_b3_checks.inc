// 逐边检查实际提交的三角形，独立于构网器的圈号和统计。
namespace swe_b3_checks {
using namespace swe;
using Vertex=DynamicWaterVertex;

DynamicWaterSnapshot field() {
    DynamicWaterSnapshot s;
    s.grid={256,256,2.,-10538240.,8343680.};
    s.natural_bed_y.assign(65536,102400.);
    s.bed_y=s.natural_bed_y;
    s.land.assign(65536,1);
    for (int j=0;j<256;++j) for (int i=0;i<256;++i) {
        s.depth_m.push_back(1.125+i/512.+j/1024.);
        s.vx_m_s.push_back(1.-j/256.);
        s.vz_m_s.push_back(-i/128.);
    }
    s.audit.steps=87;
    s.audit.initial_m3=s.audit.current_m3=4.*std::accumulate(s.depth_m.begin(),s.depth_m.end(),0.);
    return s;
}

void full(const DynamicWaterSnapshot &s) {
    const auto m=build_dynamic_water_mesh(s);
    const auto &v=m.vertices;
    const auto &ids=m.indices;
    check(m.west_m==s.grid.west_m && m.north_m==s.grid.north_m && m.base_y==102400.,"大世界使用局部整米原点");
    check(ids.size()==20736*3 && ids.size()/3<=25000 && m.triangles==std::array<int,3>{8192,6272,6272},
          "基础面数加两条接缝的 256 面");
    bool valid=true;
    std::set<std::pair<float,float>> points;
    for (const auto &p:v) {
        valid=valid && p.x>=0 && p.z>=0 && p.x<=512 && p.z<=512 &&
            std::isfinite(p.y+p.gx+p.gz+p.depth+p.vx+p.vz) && p.depth>0 &&
            p.y==p.depth && std::abs(p.gx-1.f/1024)<1.e-6 && std::abs(p.gz-1.f/2048)<1.e-6;
        points.emplace(p.x,p.z);
    }
    check(valid && points.size()==v.size(),"顶点范围、局部高度、流速及单侧和中心梯度有效，共点只有一个索引");
    std::map<std::pair<int,int>,int> edges;
    double area=0,max_level=0,max_velocity=0;
    int samples=0;
    bool facing=true,spacing=true;
    for (size_t k=0;k<ids.size();k+=3) {
        const auto &a=v.at(ids.at(k)),&b=v.at(ids.at(k+1)),&c=v.at(ids.at(k+2));
        // Godot 正面采用 (c-a) × (b-a)，这里是 Y 分量。
        const double twice=(b.x-a.x)*(c.z-a.z)-(b.z-a.z)*(c.x-a.x);
        facing=facing && twice>0.;
        area+=0.5*twice;
        const double x=(double(a.x)+b.x+c.x)/3.,z=(double(a.z)+b.z+c.z)/3.;
        const double radius=std::max(std::abs(x-256.),std::abs(z-256.));
        const double expected=radius<64. ? 2. : radius<128. ? 4. : 8.;
        const float span_x=std::max({a.x,b.x,c.x})-std::min({a.x,b.x,c.x});
        const float span_z=std::max({a.z,b.z,c.z})-std::min({a.z,b.z,c.z});
        spacing=spacing && std::max(span_x,span_z)==expected;
        for (int e=0;e<3;++e) ++edges[std::minmax(ids[k+e],ids[k+(e+1)%3])];
        // 取每个三角形内部的重心，对照仿射水位和两轴流速。最外域边使用单侧值，另验。
        if (std::max({a.x,b.x,c.x,a.z,b.z,c.z})<512) {
            const double level=m.base_y+(double(a.y)+b.y+c.y)/3.;
            const double vx=(double(a.vx)+b.vx+c.vx)/3.,vz=(double(a.vz)+b.vz+c.vz)/3.;
            max_level=std::max(max_level,std::abs(level-(102401.125+x/1024.+z/2048.)));
            max_velocity=std::max({max_velocity,std::abs(vx-(1.-z/512.)),std::abs(vz+x/256.)});
            ++samples;
        }
    }
    check(facing && area==512.*512.,"全域无零面积、无反面，投影面积完整");
    check(spacing,"由三角形所在方圈独立核对 2/4/8 米步长");
    check(samples>19000 && max_level<1.e-8 && max_velocity<1.e-8,"湿区内部插值水位和真实速度同源");
    int seams[2]={},boundary=0;
    bool closed=true;
    for (const auto &pair:edges) {
        const auto &a=v[pair.first.first],&b=v[pair.first.second];
        const bool vertical=a.x==b.x,horizontal=a.z==b.z;
        const bool outer=(vertical && (a.x==0 || a.x==512)) || (horizontal && (a.z==0 || a.z==512));
        if (outer) ++boundary;
        closed=closed && pair.second==(outer ? 1 : 2);
        for (int band=0;band<2;++band) {
            const float radius=band ? 128.f : 64.f;
            const auto on=[&](float edge,float l,float h) {
                return std::abs(edge-256)==radius && std::abs(l-256)<=radius && std::abs(h-256)<=radius;
            };
            if ((vertical && on(a.x,a.z,b.z)) || (horizontal && on(a.z,a.x,b.x))) {
                ++seams[band];
                closed=closed && std::abs(a.x-b.x)+std::abs(a.z-b.z)==(band ? 4 : 2);
            }
        }
    }
    check(closed && boundary==256 && seams[0]==256 && seams[1]==256,
          "全部内部边双侧配对，两道方环均无悬挂点或裂口");
    std::printf("  full vertices=%zu triangles=%zu rings=%d/%d/%d area=%.12g seams=%d/%d boundary=%d "
                "centroids=%d max_dH=%.12g max_dV=%.12g\n",v.size(),ids.size()/3,m.triangles[0],m.triangles[1],
                m.triangles[2],area,seams[0],seams[1],boundary,samples,max_level,max_velocity);

    // 偏心焦点对齐三圈细环时，总面数、投影面积与所有内部双侧配对边必须同样严丝合缝。
    const auto off=build_dynamic_water_mesh(s,s.grid.west_m+340.,s.grid.north_m+182.);
    check(off.indices.size()==20736*3 && off.triangles==std::array<int,3>{8192,6272,6272},
          "偏心三圈对齐保持总面数与各圈预算不变");
    std::map<std::pair<int,int>,int> off_edges;
    double off_area=0;
    for (size_t k=0;k<off.indices.size();k+=3) {
        const auto &a=off.vertices.at(off.indices[k]),&b=off.vertices.at(off.indices[k+1]),&c=off.vertices.at(off.indices[k+2]);
        const double twice=(b.x-a.x)*(c.z-a.z)-(b.z-a.z)*(c.x-a.x);
        check(twice>0.,"偏心细环无零面积或反面");
        off_area+=.5*twice;
        for (int e=0;e<3;++e) ++off_edges[std::minmax(off.indices[k+e],off.indices[k+(e+1)%3])];
    }
    bool off_closed=true;
    for (const auto &pair:off_edges) {
        const auto &a=off.vertices[pair.first.first],&b=off.vertices[pair.first.second];
        const bool outer=((a.x==b.x) && (a.x==0 || a.x==512)) || ((a.z==b.z) && (a.z==0 || a.z==512));
        off_closed=off_closed && pair.second==(outer ? 1 : 2);
    }
    check(off_closed && off_area==512.*512.,"偏心细环两道过渡缝全部闭合并覆盖整窗");
}

void shore(DynamicWaterSnapshot s) {
    std::fill(s.depth_m.begin(),s.depth_m.end(),0.);
    const auto dry=build_dynamic_water_mesh(s);
    check(dry.vertices.empty() && dry.indices.empty(),"全干不上传顶点和面");
    for (int j=0;j<256;++j) for (int i=0;i<256;++i)
        if (j>=102 && j<153) s.depth_m[256*j+i]=0.875;
    const auto before=s;
    const auto river=build_dynamic_water_mesh(s);
    bool bounded=true;
    for (const auto &p:river.vertices)
        bounded=bounded && p.z>=196 && p.z<=314 && p.y>=0 && p.y<=0.875f;
    check(bounded && !river.indices.empty() && river.indices.size()<20736*3,"约 20% 湿区无远端干地面，岸缘不抬高水位");
    check(before.depth_m==s.depth_m && before.bed_y==s.bed_y && before.land==s.land &&
          before.vx_m_s==s.vx_m_s && before.vz_m_s==s.vz_m_s && before.audit.steps==s.audit.steps &&
          before.audit.current_m3==s.audit.current_m3 && before.audit.residual_m3()==s.audit.residual_m3(),
          "构网不改变 SWE 水柱和审计账");
    for (int j=90;j<165;++j) for (int i=0;i<256;++i) s.depth_m[256*j+i]=1.;
    const auto over=build_dynamic_water_mesh(s);
    check(over.indices.size()>river.indices.size(),"漫滩扩展时提交范围随湿区扩大");
    std::fill(s.depth_m.begin(),s.depth_m.end(),0.);
    s.depth_m[257]=1.;
    auto small=build_dynamic_water_mesh(s);
    check(small.indices.size()==12 && std::any_of(small.vertices.begin(),small.vertices.end(),[](const auto &p){
        return p.x==3 && p.z==3 && p.depth==1;
    }),"粗格内部孤立湿格有实际水柱顶点");
    s.land[257]=0;
    check(build_dynamic_water_mesh(s).indices.empty(),"非陆域不参与水面");
    std::printf("  dry=%zu partial=%zu spread=%zu isolated=%zu\n",dry.indices.size()/3,river.indices.size()/3,
                over.indices.size()/3,small.indices.size()/3);
}

void dam(const DynamicWaterSnapshot &s) {
    WaterWorks w;
    const double base=s.natural_bed_y.front();
    check(build_dynamic_dam_mesh(s,w,base).indices.empty(),"无坝不提交");
    auto &d=w.dams[1];
    d={s.grid.west_m+256.,s.grid.north_m+256.,0.42,64.,4.,base+8.,0.,12.,base+2.};
    for (const double open:{0.,0.5,1.}) {
        d.gate_open=open;
        const auto m=build_dynamic_dam_mesh(s,w,base);
        double high=0,low=100;
        bool fit=true;
        for (const auto &p:m.vertices) {
            const double a=std::cos(d.yaw_rad)*(p.x-256.)+std::sin(d.yaw_rad)*(p.z-256.);
            const double b=std::cos(d.yaw_rad)*(p.z-256.)-std::sin(d.yaw_rad)*(p.x-256.);
            fit=fit && std::abs(std::abs(b)-2.)<1.e-4 && std::abs(a)<32.0001;
            if (p.ny>0) {high=std::max(high,double(p.y));low=std::min(low,double(p.y));}
        }
        check(fit && high==8 && low==8-6*open && m.indices.size()/3==30,"斜坝两翼、厚度与闸门绝对高度正确");
        std::printf("  gate open=%.1f crest=%.3f gate_top=%.3f triangles=%zu\n",open,base+high,base+low,m.indices.size()/3);
    }
    d.gate_sill_y_m.reset();
    check(build_dynamic_dam_mesh(s,w,base).indices.size()/3==20,"天然底槛全开只保留两翼");
    d.x+=1000.;
    check(build_dynamic_dam_mesh(s,w,base).indices.empty(),"已登记的窗外坝不提交");
}
} // namespace swe_b3_checks

void test_swe_b3() {
    try {
        const auto s=swe_b3_checks::field();
        swe_b3_checks::full(s);
        swe_b3_checks::shore(s);
        swe_b3_checks::dam(s);
    } catch (const std::exception &e) {check(false,std::string("swe_b3: ")+e.what());}
}
