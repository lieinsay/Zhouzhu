#include "sim/fold_contract.h"
#include "sim/sim_ports.h"
#include <type_traits>

namespace water_s1a_checks {
using namespace swe;

void contracts() {
    using namespace sim;
    static_assert(std::is_trivially_copyable_v<WaterParcel> && std::is_trivially_copyable_v<WaterFlux>);
    static_assert(!SoluteHandle::pure() && SoluteHandle::pure().raw==0);
    const auto a=WaterParcel::from_volume(2.,4.);
    const auto b=WaterParcel::from_volume(3.,24.,.75,{9});
    auto mixed=WaterParcel::mix(a,b);
    check(mixed.volume_m3==5. && mixed.enthalpy_m3_c==80. && mixed.sediment_m3==.75 &&
          mixed.temp_c()==16. && mixed.solutes==b.solutes,"水包按体积混温并保留非纯水句柄");
    const auto taken=mixed.split(1.7);
    check(std::abs(taken.temp_c()-16.)<1.e-12 && std::abs(taken.sediment_m3-.255)<1.e-12 &&
          taken.solutes==mixed.solutes,"等比例取走水、热、沙和溶质句柄");
    mixed.merge(taken);
    const double error=std::max({std::abs(mixed.volume_m3-5.),std::abs(mixed.enthalpy_m3_c-80.),
                                 std::abs(mixed.sediment_m3-.75)});
    const double nan=std::numeric_limits<double>::quiet_NaN();
    check(error<1.e-12 && !mixed.split(nan).volume_m3 && !mixed.split(-1.).volume_m3 &&
          mixed.split(7.).volume_m3==5. && !mixed.solutes && !mixed.volume_m3 && !mixed.sediment_m3 &&
          !mixed.enthalpy_m3_c && mixed.temp_c(8.)==8.,"拆分合并三项守恒，非法取量不改原包，全取后清空");
    const auto dirty=WaterParcel::from_volume(1.,15.,2.,{3});
    check(a.solutes.raw==0 && a.turbidity()==0. && b.turbidity()>0. && b.turbidity()<dirty.turbidity() &&
          dirty.turbidity()<=1. && dirty.sediment_m3==1. && !WaterParcel::from_volume(nan).volume_m3 &&
          WaterParcel::mix(b,dirty).solutes==WaterParcel::mix(dirty,b).solutes,"纯水无浑浊，泥沙单调且有界，异句柄顺序无关");
    const auto flow=WaterFlux::from_flow(1.5,24.,.375,{9});
    const auto p=flow.integrate(2.);
    check(p.volume_m3==b.volume_m3 && p.enthalpy_m3_c==b.enthalpy_m3_c && p.sediment_m3==b.sediment_m3 &&
          p.solutes==b.solutes && flow.turbidity()==b.turbidity() && flow.temp_c()==24. &&
          !flow.integrate(0.).volume_m3 && !flow.integrate(nan).volume_m3,"水流三项按同一时间窗积分");
    ActuatorRamp ramp{0.,1.,.5};
    check(ramp.advance(0.)==0. && ramp.advance(.5)>.63 && ramp.current<.64 &&
          ramp.advance(4.)>.999 && ramp.current<1.,"执行器按时间常数渐近收敛");
    ramp.tau_s=0.; ramp.target=0.;
    check(ramp.advance(-.1)>.999 && ramp.advance(.01)==0.,"零惯性执行器仅在正时长内直达目标");
    GuardBound guard{10.,9.,1.,2.,1.};
    check(guard.can_refold() && guard.update(10.,.1) && guard.update(9.1,.25) &&
          !guard.update(9.,.25) && !guard.can_refold() && !guard.update(9.9,.5) && guard.can_refold(),
          "上界回差解除后仍要等待冷却，回差区内不乒乓");
    check(guard.update(.9,.1) && guard.update(1.9,2.) && !guard.can_refold() &&
          guard.update(1.,.1) && !guard.update(2.,.5) && !guard.can_refold() &&
          !guard.update(3.,.5) && guard.can_refold(),"下界回差保持，重新越界重置冷却");
    check(PowerTransfer{1.,24.,3.}.mean_power_w()==8. && PowerTransfer{7.}.mean_power_w()==7. &&
          FieldGuard{1,-1,3.,9}.triggered(3.),"区间平均功率与瞬时功率及场哨兵阈值");
    std::printf("  parcel_max_residual=%.12g\n",error);
}

DynamicWaterSnapshot field() {
    auto s=swe_b3_checks::field();
    s.grid.west_m=64.; s.grid.north_m=-32.;
    s.natural_bed_y.assign(65536,100.);
    s.bed_y=s.natural_bed_y;
    return s;
}

void rim() {
    auto s=field();
    for (int j=0;j<256;++j) for (int i=0;i<256;++i) {
        const int k=j*256+i;
        if (i>=145 || i+j>=268 || (i>=112 && i<116 && j>=119 && j<123)) {
            s.land[k]=0; s.depth_m[k]=0.;
        } else if (j==105 && i>=119 && i<=125) {
            s.depth_m[k]=0.; s.bed_y[k]=140.;
        }
    }
    const auto m=build_dynamic_water_mesh(s);
    bool on_land=true,truth=true,facing=true;
    std::set<int> dry;
    int cuts=0;
    std::map<int,int> wet_centers;
    for (const auto &p:m.vertices) {
        const int i=std::min(255,int(p.x/2)),j=std::min(255,int(p.z/2)),k=j*256+i;
        on_land&=s.land[k] && p.x<=289 && p.x+p.z<=536;
        if (s.depth_m[k]==0) {
            truth=false; // 陡坝干格中心不再被引用
        } else if (!p.depth && p.z>=209 && p.z<=213 && p.x>=237 && p.x<=253) {
            const int col=std::clamp(i,119,125);
            const double t=s.depth_m[k]/(140.-s.bed_y[k]);
            const double x=2*i+1+2*(col-i)*t,z=2*j+1+2*(105-j)*t;
            truth&=std::hypot(x-p.x,z-p.z)<.0001 && std::abs(p.y-s.depth_m[k])<.0001;
            dry.insert(col);
            ++cuts;
        } else if (p.depth>0) {
            truth&=p.depth==s.depth_m[k] && p.y+m.base_y==s.bed_y[k]+s.depth_m[k] &&
                   p.vx==s.vx_m_s[k] && p.vz==s.vz_m_s[k];
            if (p.x==2*i+1 && p.z==2*j+1) ++wet_centers[k];
        }
    }
    // 独立按细圈的空角点统计所需列数，不能用湿侧本来就有的顶点掩盖深度归零。
    int empty=0;
    for (int j=99;j<157;++j) for (int i=99;i<157;++i) {
        const int k=j*256+i;
        if (s.land[k]) continue;
        int nearest=-1,best=3;
        for (int z=j-1;z<=j+1;++z) for (int x=i-1;x<=i+1;++x) {
            const int d=(x-i)*(x-i)+(z-j)*(z-j);
            if (s.depth_m[256*z+x]>0 && d<best) {best=d;nearest=256*z+x;}
        }
        if (nearest>=0) { ++empty; truth&=--wet_centers[nearest]>=0; }
    }
    for (size_t i=0;i<m.indices.size();i+=3) {
        const auto &a=m.vertices.at(m.indices[i]),&b=m.vertices.at(m.indices[i+1]),&c=m.vertices.at(m.indices[i+2]);
        facing&=(b.x-a.x)*(c.z-a.z)>(b.z-a.z)*(c.x-a.x);
    }
    check(empty>50 && dry.size()==7 && cuts==16 && truth,"直崖、斜崖和天窗湿格心高程、深度、速度精确回查，干坝仍为零深");
    check(on_land && facing && !m.indices.empty(),"三圈所有顶点在陆内，三角形正向且非退化");
    // 外圈 8 m 单元的远空角同样回落在湿格心，但不能复制整根水柱。
    auto isolated=field();
    std::fill(isolated.land.begin(),isolated.land.end(),0);
    isolated.land[2*256+2]=1;
    const auto coarse=build_dynamic_water_mesh(isolated);
    check(std::count_if(coarse.vertices.begin(),coarse.vertices.end(),[](const auto &v) {
        return v.x==5 && v.z==5 && v.depth==0;
    })==4,"非紧邻的四个空角只取床高，保留零深回退");
    std::printf("  adjacent_void_corners=%d dry_bank=%d\n",empty,int(dry.size()));
}

template<class Mesh>
bool valid(const Mesh &m,bool closed) {
    const size_t n=m.positions.size();
    if (m.indices.empty() || m.indices.size()%3 || n!=m.normals.size() || n!=m.uvs.size() ||
        n!=m.attributes.size()) return false;
    for (size_t i=0;i<n;++i) {
        const auto &normal=m.normals[i];
        const double len=std::inner_product(normal.begin(),normal.end(),normal.begin(),0.);
        if (!(std::abs(len-1.)<1.e-5)) return false;
        for (float v:m.positions[i]) if (!std::isfinite(v)) return false;
        for (float v:m.attributes[i]) if (!std::isfinite(v)) return false;
        for (float v:m.uvs[i]) if (!std::isfinite(v)) return false;
    }
    std::map<std::pair<WaterfallMesh::Point,WaterfallMesh::Point>,int> edges;
    for (size_t i=0;i<m.indices.size();i+=3) {
        const auto &a=m.positions.at(m.indices[i]),&b=m.positions.at(m.indices[i+1]),&c=m.positions.at(m.indices[i+2]);
        double area=0.;
        for (int j=0;j<3;++j) {
            const int k=(j+1)%3;
            const double t=(b[j]-a[j])*(c[k]-a[k])-(b[k]-a[k])*(c[j]-a[j]);
            area+=t*t;
            if (closed) ++edges[{m.positions.at(m.indices[i+j]),m.positions.at(m.indices[i+k])}];
        }
        if (!(area>1.e-12 && std::isfinite(area))) return false;
    }
    // R2 贴床断面向上游开放，只有两端均为首行的入流边允许单侧。
    std::set<WaterfallMesh::Point> inlet;
    if (closed) for (size_t i=0;i<n;++i) if (m.uvs[i][1]==0.f) inlet.insert(m.positions[i]);
    for (const auto &[e,count]:edges)
        if (count!=1 || (!edges.count({e.second,e.first}) && !(inlet.count(e.first) && inlet.count(e.second)))) return false;
    size_t vertices=0,indices=0;
    for (const auto &r:m.strips) {
        if (r.index_offset!=indices || r.vertex_offset!=vertices || !r.vertex_count || !r.index_count) return false;
        vertices+=r.vertex_count; indices+=r.index_count;
        for (size_t j=r.index_offset;j<indices;++j)
            if (size_t(m.indices[j])<r.vertex_offset || size_t(m.indices[j])>=vertices) return false;
    }
    return indices==m.indices.size() && vertices==n;
}

bool liquid(const WaterfallMesh &m) {
    return valid(m,true) && m.indices.size()/3<=5500 && m.uv2s.size()==m.positions.size() &&
        std::all_of(m.uv2s.begin(),m.uv2s.end(),[](const auto &p) {
            return std::isfinite(p[0]) && p[0]>=0 && p[1]>0 && p[1]<=1.;
        });
}

RimOutlet outlet(const DynamicWaterSnapshot &s,int i,int j,int nx,int nz) {
    return {s.grid.west_m+2*i+1+nx,s.grid.north_m+2*j+1+nz,s.bed_y[256*j+i],.5,1.,int8_t(nx),int8_t(nz)};
}

WaterfallFlow hang(const DynamicWaterSnapshot &s,const std::vector<RimOutlet> &o) {
    WaterfallFlow field;
    field.update(1,o,.1,&s);
    field.update(1,o,.1,&s);
    check(field.falls.empty(),"未满 0.3 秒及重复帧不挂帘");
    field.update(1,o,.4,&s);
    return field;
}

void mouth() {
    auto s=field();
    std::vector<RimOutlet> o;
    for (int k=126*256;k<65536;++k) {s.land[k]=0; s.depth_m[k]=0.;}
    for (int i=125;i<=131;++i) {
        const int k=125*256+i;
        s.depth_m[k]=1.5-.375*std::abs(i-128);
        s.bed_y[k]=102.-s.depth_m[k]+(i-128)*.03125;
        s.vz_m_s[k]=2.;
        o.push_back(outlet(s,i,125,0,1));
    }
    const auto river=build_dynamic_water_mesh(s);
    auto flow=hang(s,o);
    check(flow.falls.size()==1 && flow.falls.front().lip.size()==7,"U 口连续七列合为一条");
    const auto &run=flow.falls.at(0);
    WaterfallMesh mesh;
    mesh.build(flow.falls);
    double gap=0.;
    bool anchored=true;
    for (size_t j=0;j<run.lip.size();++j) {
        const auto &p=run.lip[j];
        const auto &v=mesh.positions.at(j);
        const int k=s.index_at(p.x,p.z);
        anchored&=p.x==s.grid.west_m+2*(131-j)+1 && p.z==s.grid.north_m+251 &&
                  p.depth_m==s.depth_m.at(k) && p.y==s.bed_y[k]+s.depth_m[k];
        double best=1.e9;
        for (const auto id:river.indices) {
            const auto &q=river.vertices[id];
            if (q.depth>0) best=std::min(best,std::hypot(v[0]-q.x-river.west_m,v[1]-q.y-river.base_y,v[2]-q.z-river.north_m));
        }
        gap=std::max(gap,best);
    }
    check(anchored && gap<1.e-4 && run.flux.flow_m3s==3.5 && run.landing.kind==LandingKind::CloudSea,
          "逐列对照实际贴床三角形，顶缘咬合且流量落点齐备");
    const size_t bridge=2*(run.lip.size()-1)+3;
    const auto &tip=mesh.positions.at(bridge);
    check(std::abs(tip[2]-run.lip[3].z-1.15)<1.e-4 && std::abs(tip[1]-run.lip[3].y+.04)<.001 &&
          mesh.normals.at(bridge)[1]>.999f,"精细口第二行平伸越过一米岩唇，向上法线与贴床水面衔接");
    check(liquid(mesh) && mesh.uv2s.at(3)[0]>mesh.uv2s.at(1)[0] && mesh.uv2s[3][0]>mesh.uv2s.at(5)[0] &&
          !mesh.uv2s[0][0] && !mesh.uv2s.at(6)[0] && mesh.uvs[6][0]==12 && mesh.uvs.back()[1]>100,
          "U 口端角收薄，中间更深，米制弧长、落距与闭合双壳有效");
    std::printf("  u_lip_columns=%zu u_lip_max_gap_m=%.12g\n",run.lip.size(),gap);

    WaterfallFlow natural;
    natural.falls.push_back({1,4,s.grid.west_m+257,s.grid.north_m+252,101.,0.,1.,14.,3.,3.,1.});
    natural.update(1,o,.1,&s);
    const auto &mouth=natural.falls.front();
    check(natural.falls.size()==1 && mouth.reach==4 && mouth.lip.size()==7 && mouth.measured &&
          mouth.lip.at(3).y==run.lip.at(3).y && mouth.flux.flow_m3s==3.5,"天然口认领精细外排边后同样逐列咬合");
    WaterfallBatch batch;
    batch.accept(1,natural);
    for (auto &e:o) { e.flow_m3s+=.001; s.depth_m[s.index_at(e.x,e.z-1)]+=.01; }
    natural.update(1,o,.2,&s);
    check(batch.accept(1,natural)==WaterfallBatch::Change::attributes && batch.mesh.attributes.front()[3]>0,
          "水位小幅变化只抬升，不触发拓扑重建");
    natural.falls[0].lip[3].x+=.5;
    check(batch.accept(1,natural)==WaterfallBatch::Change::topology,"列位置变化触发重建");
    natural.update(1,o,.3);
    check(natural.falls.front().lip.empty() && natural.falls.front().y==101. &&
          natural.falls.front().flux.flow_m3s==natural.falls.front().flow,"退出精细窗恢复原天然口，外排流量仍同步");
}

void corners() {
    auto s=field();
    std::vector<RimOutlet> o;
    constexpr int lo=124,hi=126;
    for (int j=lo;j<hi;++j) for (int i=lo;i<hi;++i) {
        s.land[j*256+i]=0; s.depth_m[j*256+i]=0.;
    }
    for (int i=lo;i<hi;++i) {
        o.push_back(outlet(s,i,lo-1,0,1));
        o.push_back(outlet(s,hi,i,-1,0));
        o.push_back(outlet(s,i,hi,0,-1));
        o.push_back(outlet(s,lo-1,i,1,0));
    }
    for (const auto &e:o) {
        const int k=s.index_at(e.x-e.nx,e.z-e.nz);
        s.vx_m_s[k]=12.*e.nx; s.vz_m_s[k]=12.*e.nz;
    }
    auto field=hang(s,o);
    const auto &ring=field.falls.at(0);
    const size_t n=ring.lip.size();
    check(field.falls.size()==1 && ring.closed_loop && n==8,"乱序输入的方形天窗四壁合为单一闭环");
    WaterfallMesh m;
    m.build(field.falls);
    double clearance=1.e9;
    const double west=s.grid.west_m+lo*2,north=s.grid.north_m+lo*2,span=(hi-lo)*2;
    bool inside=n>0;
    for (size_t v=0;v<m.positions.size() && n;++v) {
        const auto &p=m.positions[v];
        const size_t stride=2*(n+1);
        const size_t k=v%stride;
        const size_t seam_j=k<=n ? k : 2*n+1-k;
        const auto &lip=ring.lip[seam_j==n ? 0 : seam_j];
        const double x=p[0]-west,z=p[2]-north;
        // 顶缘从陆侧一米处的湿格心起，按该列实际所属的壁量到对侧陆格边界。
        inside&=x>=-1 && z>=-1 && x<=span+1 && z<=span+1 && lip.max_reach_m>0;
        const double d=lip.x<west ? span-x : lip.x>west+span ? x : lip.z<north ? span-z : z;
        clearance=std::min(clearance,d);
    }
    bool seam_continuous=true;
    const size_t loop_stride=2*(n+1);
    for (size_t j=0;j<n;++j) {
        seam_continuous&=m.uvs.at(j+1)[0]>m.uvs.at(j)[0] &&
                         m.attributes.at(j+1)[0]>m.attributes.at(j)[0];
    }
    seam_continuous&=m.positions.at(n)==m.positions.at(0) &&
                     m.uvs.at(n)[0]>m.uvs.at(n-1)[0] &&
                     m.attributes.at(n)[0]==1.f &&
                     m.positions.at(loop_stride-1)==m.positions.at(n+1) &&
                     std::abs(m.attributes.at(loop_stride-1)[0]-2.f)<1.e-6f;
    check(inside && clearance>0 && seam_continuous && liquid(m),"高速窄天窗双壳首尾闭合，接缝 UV 连续无倒插，前后壳所有顶点严格不穿对壁");
    auto loop_mist_fall=ring;
    loop_mist_fall.drop=80.;
    WaterfallMistMesh loop_mist;
    loop_mist.build({loop_mist_fall});
    size_t mist_cols=1;
    while (mist_cols<loop_mist.positions.size() && !loop_mist.attributes[mist_cols][1]) ++mist_cols;
    check(valid(loop_mist,false) && mist_cols==n+1 &&
          loop_mist.positions.at(n)==loop_mist.positions.at(0) &&
          loop_mist.uvs.at(n)[0]>loop_mist.uvs.at(n-1)[0] &&
          loop_mist.attributes.at(n)[0]==1.f,"闭环高崖雾帘接缝首尾重合且横向 UV 连续无倒插");
    std::printf("  window_loops=%zu wall_min_clearance_m=%.12g\n",field.falls.size(),clearance);
    field.retain_outlets(o);
    check(field.falls.size()==1,"改床保留未变的拐角流带");
    field.retain_outlets({});
    check(field.falls.empty(),"封住天窗即撤帘");

    // 单侧高速出流没有内拐角，必须只靠对壁探测限制射程。正好 2.5 m 仍相连。
    auto slit=water_s1a_checks::field();
    o.clear();
    for (int j=120;j<125;++j) {
        slit.land[256*j+121]=0;
        slit.vx_m_s[256*j+120]=16.;
        slit.depth_m[256*j+120]=1.;
        slit.bed_y[256*j+120]+=j<122 ? 0. : j<124 ? 2.5 : 5.01;
        o.push_back(outlet(slit,120,j,1,0));
    }
    const auto split=hang(slit,o);
    m.build(split.falls);
    const double wall=slit.grid.west_m+244;
    check(split.falls.size()==2 && split.falls.front().lip.size()==4 && liquid(m) &&
          std::all_of(m.positions.begin(),m.positions.end(),[&](const auto &p) {return p[0]<wall;}),
          "2.5 米水位差连通，更高则断开，独立直口的双壳也不穿过一格宽洞口");

    for (bool stairs:{false,true}) {
        auto t=water_s1a_checks::field();
        o.clear();
        for (int i=0;i<5;++i) {
            o.push_back(outlet(t,stairs ? 130-i : 130,122+i,1,0));
            o.push_back(outlet(t,130-i,stairs ? 122+i : 126,0,1));
        }
        for (const auto &e:o) t.land[t.index_at(e.x+e.nx,e.z+e.nz)]=0;
        std::reverse(o.begin(),o.end());
        const auto flow=hang(t,o);
        const auto &run=flow.falls.at(0);
        m.build(flow.falls);
        check(flow.falls.size()==1 && run.lip.size()==(stairs ? 5 : 9) && !run.closed_loop &&
              run.flow==5. && liquid(m),stairs ? "斜阶梯同格两面并列且无缝" : "L 形拐角不重列、闭壳无退化");
    }
}

void jet() {
    FreeFallStream jet;
    jet.kind=StreamKind::CircularJet;
    jet.radius_m=.08; jet.speed=1.5; jet.flow=.03; jet.strength=1.; jet.drop=8.;
    WaterfallFlow flow;
    flow.falls={jet};
    WaterfallMesh m;
    m.build(flow.falls);
    const auto radius=[&](size_t i) {const auto &v=m.positions.at(i); return std::hypot(v[0],v[2]);};
    const double r0=radius(0),r1=radius(m.positions.size()-1);
    size_t tube_cols=1;
    while (tube_cols<m.positions.size() && m.attributes[tube_cols][1]==0.f) ++tube_cols;
    bool tube_uv_ok=tube_cols>=7 && m.positions.at(tube_cols-1)==m.positions.at(0) &&
                    std::abs(m.attributes.at(tube_cols-1)[0]-2.f)<1.e-6f;
    for (size_t j=0;j+1<tube_cols;++j) tube_uv_ok&=m.uvs.at(j+1)[0]>m.uvs.at(j)[0];
    const double onset=waterfall_breakup(jet).onset_m,vt=12.+6.*.16/(.35+.16);
    const double v=std::sqrt(vt*vt+(1.5*1.5+2.*9.81*onset-vt*vt)*std::exp(-2.*9.81*(8.-onset)/(vt*vt)));
    check(liquid(m) && tube_uv_ok && std::abs(r0-.08)<1.e-6 && r1<r0 && r1>0 &&
          std::abs(r1*r1*v-r0*r0*1.5)<1.e-7 &&
          m.uv2s.front()[1]==1. && std::abs(m.uv2s.back()[0]-2.*r1)<1.e-6,"低落差小圆管闭合收缩，接缝 UV 单调连续且截面积乘流速守恒");
    std::printf("  jet_radius_m=%.9g -> %.9g\n",r0,r1);

    Waterfall wide{1,3,0.,0.,100.,1.,0.,18.,2.,2.,1.};
    wide.drop=80.;
    jet.island=1;
    flow.falls={wide,jet,wide};
    WaterfallBatch batch;
    batch.accept(1,flow);
    auto &mesh=batch.mesh;
    const auto middle=mesh.strips.at(1);
    const auto old=mesh.attributes;
    flow.falls[1].strength=2.; flow.falls[1].lift=.05;
    bool exact=batch.accept(1,flow)==WaterfallBatch::Change::attributes &&
               middle.vertex_count!=mesh.strips.front().vertex_count && middle.vertex_offset==mesh.dirty_first &&
               middle.vertex_offset+middle.vertex_count==mesh.dirty_end;
    for (size_t v=0;v<old.size();++v) {
        if (v>=middle.vertex_offset && v<middle.vertex_offset+middle.vertex_count)
            exact&=mesh.attributes[v][2]==2.f && mesh.attributes[v][3]==.05f;
        else exact&=mesh.attributes[v]==old[v];
    }
    check(exact && batch.accept(1,flow)==WaterfallBatch::Change::none,"变长流带只更新目标区间，未变时不重复上传");
    flow.falls[1].radius_m=.1;
    check(batch.accept(1,flow)==WaterfallBatch::Change::topology,"圆管半径改变时重建拓扑");
}

void natural() {
    // 小型弧岸和一条横穿岸线的河槽，干净检出也可单跑，不依赖 build 中的实岛包。
    namespace ib=skyisle::island;
    auto body=std::make_shared<ib::IslandBody3D>();
    body->rows=body->cols=8; body->spacing_m=20.;
    body->rim_m=1000.; body->peak_m=1010.;
    body->ctrl_rock_m.assign(64,1000); body->ctrl_soil_m.assign(64,1);
    body->ctrl_alluvium_m.assign(64,0); body->ctrl_strat_top_m.assign(64,1000);
    body->ctrl_skel_top_m.assign(64,500); body->ctrl_wt_m.assign(64,990);
    body->ctrl_runoff_mm.assign(64,600);
    for (int j=0;j<8;++j) for (int i=0;i<8;++i)
        body->ctrl_coast_m.push_back(float(80.-20*i-3*(j-3)*(j-3)));
    ib::ContinuousReach reach;
    reach.length_m=60.;
    for (double x:{40.,100.}) {
        ib::RiverStation st;
        st.x=x; st.z=60.; st.s_m=x-40.;
        st.z_orig=1001.; st.z_thalweg=998.; st.z_rock_bed=997.; st.z_sill=998.;
        st.w_bf_m=16.; st.d_bf_m=1.5; st.d_max_m=3.; st.w_fp_m=30.; st.q_mean_m3s=8.;
        reach.stations.push_back(st);
    }
    body->reaches.push_back(reach);
    body->rebuild_spatial_index();
    IslandBodySnapshot snapshot;
    snapshot.body=body;
    snapshot.island=1;
    snapshot.water.reach_flow_m3s={{8.,8.}};
    snapshot.water.reach_stage_m={{1000.,1000.}};
    snapshot.water.reach_max_depth_m={{2.,2.}};
    WaterfallFlow flow;
    flow.add_island(snapshot);
    const auto &f=flow.falls.at(0);
    WaterfallMesh m;
    m.build(flow.falls);
    double depth=0.,coast_error=0.;
    for (const auto &p:f.lip) {
        depth=std::max(depth,p.depth_m);
        coast_error=std::max(coast_error,std::abs(body->sample_hydraulic_surface(p.x,p.z).coast_dist_m));
    }
    check(f.kind==StreamKind::CliffMouth && f.reach==0 && f.lip.size()>=4 && f.lip.size()<=16 &&
          f.lip.front().depth_m==0 && f.lip.back().depth_m==0 && depth>0 && coast_error<1.e-4 &&
          f.flux.flow_m3s==8. && liquid(m),"窗外天然口保留沿弧岸采样的变深断面与真实流量");
    const auto &tip=m.positions.at(2*(f.lip.size()-1)+1);
    check(std::abs(std::hypot(tip[0]-f.lip[1].x,tip[2]-f.lip[1].z)-.30)<1.e-4,
          "天然岸线起弯前仅平伸三十厘米");
    std::printf("  natural_columns=%zu depth_m=%.9g coast_error_m=%.9g\n",f.lip.size(),depth,coast_error);
}

void mist() {
    Waterfall f{1,0,0.,0.,250.,1.,0.,12.,2.,2.,1.};
    f.drop=120.;
    auto low=f,small=f,off=f,empty=f,threshold=f;
    low.drop=11.99; small.flow=.079; empty.flow=0.; off.measured=true; off.strength=0.;
    threshold.flow=.08; threshold.drop=25.; threshold.strength=0.;
    WaterfallMistMesh m;
    m.build({low,small,empty,off,threshold});
    check(m.strips.size()==1 && m.strips.front().stream_index==4 && valid(m,false),
          "只保留达到落差和流量门槛的未实测天然流，不给实测停水挂雾");
    auto high=f;
    high.drop=503.; high.flow=.175; high.measured=true;
    high.width=4.;
    high.lip={{0.,-2.,250.,1.,0.,0.,2.},{0.,0.,250.,1.,0.,.4,2.},{0.,2.,250.,1.,0.,0.,2.}};
    std::vector<Waterfall> flows{f,low,high,empty};
    m.build(flows);
    const bool original=m.strips.size()==2 && m.strips[0].stream_index==0;
    const auto strip=m.strips.at(1);
    auto stronger=high;
    stronger.flow=.8;
    stronger.lip[1].depth_m=.6;
    WaterfallMesh thin,strong;
    thin.build({high});
    strong.build({stronger});
    const double end=thin.uv2s.front()[1],start=high.y-m.positions.at(strip.vertex_offset)[1];
    const auto last_row=thin.positions.size()-4;
    // 雾帘纵向非等距，在相同的物理半高处插值测量宽度。
    const double half_y=high.y-.5*(start+high.drop);
    size_t mid=strip.vertex_offset;
    while (m.positions.at(mid+3)[1]>half_y) mid+=3;
    const double t=(m.positions.at(mid)[1]-half_y)/(m.positions.at(mid)[1]-m.positions.at(mid+3)[1]);
    const double mist_width=(1.-t)*(m.positions.at(mid+2)[2]-m.positions.at(mid)[2])+
                              t*(m.positions.at(mid+5)[2]-m.positions.at(mid+3)[2]);
    check(liquid(thin) && end>0. && end<strong.uv2s.front()[1] && strong.uv2s.front()[1]<.38 &&
          std::abs(start-waterfall_breakup(high).onset_m)<.001 && mist_width>=30. && mist_width<=40. &&
          thin.positions.at(last_row+2)[2]-thin.positions.at(last_row)[2]>high.width,
          "503 米高崖低流量先破碎，单层雾帘提前重叠并展宽，开链液柱温和外扩");
    std::printf("  high_cliff_end=%.6f stronger_end=%.6f mist_start_m=%.3f mist_mid_width_m=%.3f\n",
                end,strong.uv2s.front()[1],start,mist_width);
    const auto before=m.attributes;
    flows[2].flow=flows[2].strength=0.;
    m.update_attributes(flows);
    bool closed=m.dirty_first==strip.vertex_offset && m.dirty_end==strip.vertex_offset+strip.vertex_count;
    for (size_t i=0;i<before.size();++i) {
        auto expected=before[i];
        if (i>=strip.vertex_offset) expected[2]=0.f;
        closed=closed && m.attributes[i]==expected;
    }
    flows[2]=high;
    m.update_attributes(flows);
    const bool reopened=m.attributes==before && m.dirty_first==strip.vertex_offset && m.dirty_end==before.size();
    m.update_attributes(flows);
    check(original && m.strips.size()==2 && strip.stream_index==2 && closed && reopened && !m.dirty_end,
          "高崖细流自然挂雾，闭闸开闸只更新对应雾帘强度，无变化不上传");
    WaterfallMistMesh still;
    still.build({f});
    m.build({f},{2.,-1.});
    const auto &a=m.positions;
    const auto last=a.size()-1;
    size_t n=1;
    while (n<a.size() && !m.attributes[n][1]) ++n;
    check(valid(m,false) && m.strips.size()==1 && m.indices.size()==6*(n-1)*(a.size()/n-1) &&
          a.front()==still.positions.front() && a[last][0]>still.positions[last][0] && a[last][2]<still.positions[last][2] &&
          a[last][2]-a[a.size()-n][2]>a[n-1][2]-a[0][2] && m.uvs.back()[1]>0,
          "单层雾帘上段无风偏，下落顺风平移且展宽");
    std::vector<Waterfall> many(64,f);
    for (int i=0;i<64;++i) {
        many[i].x=i*50.;
        many[i].width=4.+i%16;
        many[i].drop=100.+6.*i;
    }
    WaterfallMesh water;
    water.build(many);
    m.build(many,{3.,1.});
    check(liquid(water) && water.strips.size()==64 && water.strips.back().index_count>water.strips.front().index_count &&
          water.uv2s.front()[1]<=.85f && water.uv2s.back()[1]>0.f && water.uv2s.back()[1]<water.uv2s.front()[1],
          "64 条高崖按宽和落差分配液柱预算，落差越大液态段占比越低");
    check(valid(m,false) && m.strips.size()==64 && m.indices.size()/3<=1600,"64 条单层雾帘全部建网且不超预算");
    std::printf("  stress_streams=64 liquid_triangles=%zu mist_triangles=%zu\n",water.indices.size()/3,m.indices.size()/3);
    m.build(many,{0.,0.,25.,.5,128});
    check(valid(m,false) && m.indices.size()==128*3 && m.strips.size()==64 &&
          m.attributes.front()[3]>0,"极低预算仍给每条达标流带一个可见四边形");
    many.front().width=2.; // 另压低首条份额，核对最低细分。
    water.build(many);
    check(liquid(water) && water.strips.at(0).vertex_count>=40 && std::abs(water.uvs.at(4)[1]-.04f)<1.e-6f &&
          std::abs(water.uvs.at(water.strips.front().vertex_count-1)[1]-many.front().drop*many.front().liquid_end_frac)<1.e-4,
          "最低预算仍保留首行、过唇桥、四段翻唇和物理液柱末端");
}
} // namespace water_s1a_checks

void test_water_s1a() {
    using namespace water_s1a_checks;
    for (auto run:{contracts,rim,mouth,corners,jet,natural,mist}) {
        try { run(); }
        catch (const std::exception &e) { check(false,std::string("water_s1a: ")+e.what()); }
    }
}
