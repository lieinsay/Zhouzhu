#include "water_render_frame.h"
#include "dynamic_water_runtime.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <numeric>
#include <set>
#include <stdexcept>

namespace swe {
namespace {
using V=FlightVector;
using P=WaterRenderVertex;
using F3=P::V3;
constexpr double pi=3.141592653589793;
V vector(F3 v) {return {v[0],v[1],v[2]};}
F3 point(V v) {return {float(v.x),float(v.y),float(v.z)};}
V unit(V v,V fallback={0,1,0}) {
    const auto n=v.norm();
    return n>1.e-10?v*(1./n):fallback;
}
V cross(V a,V b) {return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
double smooth(double x) {
    x=std::clamp(x,0.,1.);
    return x*x*(3.-2.*x);
}
P bed_point(const DynamicWaterVertex &v) {
    P p;
    p.position={v.x,v.y,v.z}; p.normal=point(unit({-v.gx,1.,-v.gz}));
    p.velocity={v.vx,0,v.vz}; p.thickness=v.depth;
    p.alpha=v.aeration; p.k=v.turbulence; p.density=v.well;
    return p;
}
void quad(WaterTriangles &m,const P &a,const P &b,const P &c,const P &d) {
    m.triangle(a,b,c); m.triangle(c,b,d);
}
} // namespace

void WaterTriangles::triangle(const P &a,const P &b,const P &c) {
    const auto ab=vector(b.position)-vector(a.position),ac=vector(c.position)-vector(a.position);
    const auto area=cross(ab,ac);
    const double squared=area.dot(area);
    if (!(squared>1.e-20 && std::isfinite(squared))) return;
    points.push_back(a); points.push_back(b); points.push_back(c);
}

void WaterAtlas::build(const std::vector<WaterProfile> &profiles) {
    int lakes=0,rivers=0;
    for (const auto &p:profiles) {
        lakes=std::max(lakes,p.lake+1);
        rivers=std::max(rivers,p.reach+1);
    }
    std::vector<int> counts(rivers);
    const auto valid_station=[](double s) {return s>=0. && s<16.*(1<<24);};
    for (const auto &p:profiles) if (p.reach>=0 && valid_station(p.station))
        counts[p.reach]=std::max(counts[p.reach],1+int(p.station/16.));
    int size=1+lakes+rivers;
    texels.assign((size+std::accumulate(counts.begin(),counts.end(),0)+width-1)/width*width,{});
    texels[0]={float(lakes),float(rivers)};
    for (int r=0;r<rivers;++r) {
        texels[1+lakes+r]={float(size),float(counts[r])};
        size+=counts[r];
    }
    std::vector<double> areas(size);
    for (const auto &p:profiles) {
        if (p.lake<0 && (p.reach<0 || !valid_station(p.station))) continue;
        const int i=p.lake>=0 ? 1+p.lake : int(texels[1+lakes+p.reach][0])+int(p.station/16.);
        auto &t=texels[i];
        // 同一链距可跨页，逐断面按实际投影面积归约，干段留独立标志。
        if (!p.wet || !(p.area>0.) || !std::isfinite(areas[i]+p.area) ||
                !std::isfinite(float(p.stage-p.initial_stage)) || !std::isfinite(float(p.vx)) || !std::isfinite(float(p.vz))) {
            if (!areas[i]) t={0,0,0,-1};
            continue;
        }
        const double a=p.area/(areas[i]+p.area);
        areas[i]+=p.area;
        t={float(t[0]+a*((p.stage-p.initial_stage)-t[0])),float(t[1]+a*(p.vx-t[1])),
           float(t[2]+a*(p.vz-t[2])),1.f};
    }
}

WaterAtlas::Texel WaterAtlas::sample(int lake,int reach,double station) const {
    if (texels.empty()) return {};
    const int lakes=int(texels[0][0]);
    if (lake>=0 && lake<lakes) return texels[1+lake];
    if (lake>=0 || reach<0 || reach>=int(texels[0][1]) || station<0 || !std::isfinite(station)) return {};
    const auto header=texels[1+lakes+reach];
    const double u=std::max(0.,station/16.-.5);
    if (u>=header[1]) return {};
    const int j=int(u);
    auto a=texels[int(header[0])+j];
    if (j+1<int(header[1])) {
        const auto b=texels[int(header[0])+j+1];
        if (a[3]>0 && b[3]>0) for (int k=0;k<3;++k) a[k]+=float(u-j)*(b[k]-a[k]);
    }
    return a;
}

namespace {
// 细窗仅决定某个样本归哪个求解器。先在同一个世界格心格网上汇合
// L1、守护柱、折叠形貌和 L0 水柱，再确定绘制的叶块，绝不跨空格补水。
DynamicWaterMesh field_mesh(WaterRenderFrame &out,const DynamicWaterSnapshot &s,
        const WaterFieldCache *old,double focus_x,double focus_z) {
    constexpr int n=WaterRenderFrame::side,m=WaterRenderFrame::margin;
    if (!s.macro.state) return build_dynamic_water_mesh(s,focus_x,focus_z);
    DynamicWaterSnapshot field;
    field.grid={n,n,2.,s.grid.west_m-2*m,s.grid.north_m-2*m};
    field.macro=s.macro;field.drain_shafts=s.drain_shafts;
    auto &cache=out.cache;
    cache.x=field.grid.west_m;cache.z=field.grid.north_m;cache.version=s.bed_version;
    cache.barrier.resize(n*n);cache.time=s.sim_time_s;
    cache.bed.assign(n*n,std::numeric_limits<double>::quiet_NaN());
    const bool reuse=old && old->version==cache.version && old->bed.size()==cache.bed.size();
    const int ox=reuse ? int((cache.x-old->x)/2.) : n,oz=reuse ? int((cache.z-old->z)/2.) : n;
    field.bed_y.resize(n*n);field.land.resize(n*n);
    field.depth_m.resize(n*n);field.vx_m_s.resize(n*n);field.vz_m_s.resize(n*n);
    field.turbulence.resize(n*n);field.air_fraction.resize(n*n);
    const auto &flight=s.macro.flight();
    out.shore.assign(4*n*n,0);
    std::vector<uint8_t> coverage(n*n,0);
    // 已知干地和缺页分开处理，只有缺页才回退到同帧低分辨率水力断面。
    for (auto key:s.macro.keys()) {
        const int x=int((key.west()-cache.x)/2.),z=int((key.north()-cache.z)/2.);
        if (x>=n || x+256<=0) continue;
        for (int j=std::max(0,z);j<std::min(n,z+256);++j)
            std::fill(coverage.begin()+j*n+std::max(x,0),coverage.begin()+j*n+std::min(n,x+256),255);
    }
    for (int j=0;j<n;++j) for (int i=0;i<n;++i) {
        const int k=j*n+i;
        double &bed=cache.bed[k];
        if (i>=m && j>=m && i<m+256 && j<m+256) {
            const int a=(j-m)*256+i-m;
            field.land[k]=s.land[a];bed=s.bed_y[a];field.depth_m[k]=s.depth_m[a];
            field.vx_m_s[k]=s.vx_m_s[a];field.vz_m_s[k]=s.vz_m_s[a];
            if (!s.air_fraction.empty()) field.air_fraction[k]=s.air_fraction[a];
            if (!s.turbulence.empty()) field.turbulence[k]=s.turbulence[a];
            if (!s.shore.barrier.empty()) cache.barrier[k]=s.shore.barrier[a];
            if (!s.shore.rg.empty()) {
                out.shore[4*k+1]=s.shore.rg[2*a+1];
            }
        } else {
            if (!coverage[k]) {field.bed_y[k]=bed;continue;}
            if (reuse && i+ox>=0 && j+oz>=0 && i+ox<n && j+oz<n) {
                const int last=(j+oz)*n+i+ox;
                bed=old->bed[last];cache.barrier[k]=old->barrier[last];
            }
            const auto sample=s.macro.render_sample(cache.x+2*i+1,cache.z+2*j+1,bed,cache.barrier[k]);
            if (!sample) {field.bed_y[k]=bed;continue;}
            field.land[k]=1;field.depth_m[k]=sample->depth_m;
            field.vx_m_s[k]=sample->vx_m_s;field.vz_m_s[k]=sample->vz_m_s;
            const double h=field.depth_m[k];
            out.shore[4*k+1]=uint8_t(255.*smooth(h/.08)+.5);
            if (h>0 && !flight.foam.empty()) {
                const auto it=flight.foam.find({int(cache.x/2)+i,int(cache.z/2)+j});
                if (it!=flight.foam.end()) {
                    field.air_fraction[k]=float(std::min(1.,it->second.air/(4.*h)));
                    field.turbulence[k]=float(it->second.energy/(4.*h));
                }
            }
        }
        field.bed_y[k]=bed;
    }
    // 在整个有数据的区域传播一次，以同一格的物理时间保留退水湿痕。
    // 仅把原湿痕作为衰减初值，绝不从旧帧向邻格传播。
    WetShore::spread(field,cache.barrier,cache.moisture);
    const double decay=reuse ? std::exp(-std::max(0.,s.sim_time_s-old->time)/WetShore::drying_s) : 0.;
    for (int j=0;j<n;++j) for (int i=0;i<n;++i) {
        const int k=j*n+i;
        if (!field.land[k]) continue;
        double value=smooth(cache.moisture[k]);
        if (reuse && i+ox>=0 && j+oz>=0 && i+ox<n && j+oz<n) {
            const double prev=old->moisture[(j+oz)*n+i+ox];
            value+=std::max(0.,prev-value)*decay;
        }
        if (i>=m && j>=m && i<m+256 && j<m+256 && !s.shore.moisture.empty())
            value=std::max(value,s.shore.moisture[(j-m)*256+i-m]);
        cache.moisture[k]=float(value);
        out.shore[4*k]=uint8_t(255.*value+.5);
    }
    for (const auto &[cell,wet]:flight.wet_wall) {
        const int k=field.index_at(2.*cell.first+1.,2.*cell.second+1.);
        if (k>=0) out.shore[4*k+3]=uint8_t(255.*std::clamp(wet,0.,1.)+.5);
    }
    // 已展开的水场至少有一圈 32 m 宏观邻居，页尚未接管时在完整水场一侧
    // 逐渐让出细节。湿岸、近水和远水都读同一份线性权重。
    for (int k=0;k<n*n;++k) {
        if (k%n) coverage[k]=uint8_t(std::min<int>(coverage[k],coverage[k-1]+20));
        if (k>=n) coverage[k]=uint8_t(std::min<int>(coverage[k],coverage[k-n]+20));
    }
    for (int k=n*n-1;k>=0;--k) {
        if (k%n<n-1) coverage[k]=uint8_t(std::min<int>(coverage[k],coverage[k+1]+20));
        if (k+n<n*n) coverage[k]=uint8_t(std::min<int>(coverage[k],coverage[k+n]+20));
        out.shore[4*k+2]=uint8_t(255.*smooth(coverage[k]/255.)+.5);
    }
    field.shore.barrier=cache.barrier;
    return build_water_field_mesh(field,m,focus_x,focus_z,WaterRenderFrame::bed_limit-512,WaterRenderFrame::outer_limit-512,
            &cache.solid,reuse && !ox && !oz ? &old->solid : nullptr);
}

} // namespace

void WaterRenderFrame::build(const DynamicWaterSnapshot &s,const FlightWater &flight,
        const WaterFieldCache *old,double focus_x,double focus_z) {
    revision=s.revision;
    bed.points.clear();outer.points.clear();
    atlas.build(s.macro.render_profiles());
    const auto surface=field_mesh(*this,s,old,focus_x,focus_z);
    x=surface.west_m; y=surface.base_y; z=surface.north_m;
    bed.points.reserve(surface.indices.size());
    // 细窗的逐柱读回仅含原生湿格心与零深岸线。重建点、孔缘和跨所有权
    // 边界的面进入连续水场批次，共用原点、材质和顶点数据。
    for (size_t i=0;i<surface.indices.size();i+=3) {
        bool inside=true;
        for (int j=0;j<3;++j) {
            const auto &p=surface.vertices[surface.indices[i+j]];
            inside&=p.x>=0 && p.z>=0 && p.x<512 && p.z<512 &&
                (p.depth==0 || p.column);
            if (inside && s.macro.state) inside=s.land[int(p.z/2)*256+int(p.x/2)]!=0;
        }
        auto &points=inside || !s.macro.state ? bed.points : outer.points;
        for (int j=0;j<3;++j) points.push_back(bed_point(surface.vertices[surface.indices[i+j]]));
    }
    // 气眼始终开放。首包尚未发射时没有离床面，不用质心扇形伪造孔口或井底。
    build_flight(s,flight,surface);
}

namespace {
using EmitterKey=std::pair<bool,uint64_t>;
struct Run {
    std::vector<const FlightPacket *> packets;
    double begin=0,end=0,mass=0,priority=0;
    std::optional<FlightSource> column;
    const FlightSource &source() const {return column?*column:packets.front()->source;}
    bool history() const {return begin<0. || source().natural();}
};

// q 为单宽体积流量，h 为该发射断面的液层厚度。只调制光学贡献，
// 不用已经因自由落体收缩的末段厚度判定整条瀑布是否存在。
double sheet_visibility(const FlightPacket &p) {
    if (p.source.shaft || !(p.source.width>0.)) return 1.;
    const double q=p.rate/p.source.width;
    const double h=q/std::max(.001,p.source.velocity.norm());
    return smooth((q-.002)/.038)*smooth((h-.003)/.027);
}

struct Knot {
    V p,v;
    double age,weight,area,air,k,rate,support;
};

// 发射时段的后端和最前端均保留。雾和液滴只对同组的在途位置插值。
// 触地分批交割后，不把已经移交出去的长度重新画入下一帧。
std::vector<Knot> trajectory(const Run &run,int layer,double now,int segments) {
    std::vector<Knot> points;
    for (const auto *p:run.packets) {
        const auto &g=p->groups[layer];
        if (!(g.volume>0.)) continue;
        if (p->profile && flight_contiguous(p->end,now)) {
            for (const auto &section:*p->profile) {
                const auto &phase=section.phase[layer];
                if (phase.volume>0.)
                    points.push_back({phase.point,phase.velocity,section.age,phase.volume,section.area,
                        section.alpha,section.k,p->rate*phase.volume,sheet_visibility(*p)});
            }
            continue;
        }
        const double age=std::max(0.,now-p->begin);
        const double fraction=g.volume/p->water.volume_m3;
        const double span_s=p->end-p->begin;
        const double active=g.contact==ImpactKind::Air ? span_s : std::clamp(g.arrival+span_s-now,0.,span_s);
        const double rate=g.volume/std::max(1.e-9,active);
        if (points.empty()) {
            const double dt=std::min(age,p->end-p->begin);
            V pos=p->tail(now);
            V vel=p->source.velocity-V{0,9.81*std::max(0.,now-p->end),0};
            if (layer) {
                const double span=g.contact==ImpactKind::Air ? dt :
                    std::clamp(g.arrival+p->end-p->begin-now,0.,dt);
                pos=g.point-g.velocity*span;
                pos.y=std::clamp(pos.y,g.point.y,std::max(g.point.y,p->source.point.y));
                vel=g.velocity;
            }
            points.push_back({pos,vel,age-dt,fraction,p->area,p->alpha,p->k,rate,sheet_visibility(*p)});
        }
        points.push_back({g.point,g.velocity,age,fraction,p->area,p->alpha,p->k,rate,sheet_visibility(*p)});
    }
    if (points.size()<2 || points.back().age<=points.front().age) return {};
    std::vector<Knot> output;
    // 末端常只剩 10⁻⁵⁰ 量级的组分。优先把纵向采样给仍有光学厚度的
    // 破碎段，同时保留真实末端，不用全程等距插值越过液核与大滴的交接区。
    const double duration=points.back().age-points.front().age;
    double visible=duration;
    if (layer!=2 && segments>=3) {
        size_t last=points.size()-1;
        while (last>1 && points[last].weight<1.e-5) --last;
        if (layer==1) points.resize(std::min(last+1,points.size()-1)+1);
        visible=points[std::min(last+1,points.size()-1)].age-points.front().age;
    }
    size_t i=1;
    for (int row=0;row<=segments;++row) {
        const int inner=layer==0 && visible<duration ? segments-1 : segments;
        const double u=double(row)/inner;
        const double t=row==segments ? points.back().age :
            points.front().age+visible*(layer==2 ? u : u*(.24+.76*u));
        while (i+1<points.size() && points[i].age<t) ++i;
        const auto &a=points[i-1],&b=points[i];
        const double dt=b.age-a.age;
        const double f=dt>0 ? std::clamp((t-a.age)/dt,0.,1.) : 1.;
        auto mix=[&](double x,double y){return x+(y-x)*f;};
        auto pos=a.p+(b.p-a.p)*f;
        // 无阻段的重力弧矢修正，不能让短包插值越过任一实测前锋。
        if (!layer) pos.y=std::min(std::max(a.p.y,b.p.y),pos.y+4.905*dt*dt*f*(1.-f));
        output.push_back({pos,a.v+(b.v-a.v)*f,t,mix(a.weight,b.weight),mix(a.area,b.area),
                          mix(a.air,b.air),mix(a.k,b.k),mix(a.rate,b.rate),mix(a.support,b.support)});
    }
    output.front()=points.front();output.back()=points.back();
    return output;
}

struct Lip {
    std::array<P,2> ends;
    P bank;
    bool attached=false;
    bool grid_face=false,continuation=false;
    std::array<float,2> history_across{};
};

struct Junction {
    std::vector<P *> ends;
    std::vector<P> banks;
};

// 控制体的最后半格止于真实 HLL 面。共角上的高程、流速和输运量只归约一次，
// 贴床三角形与离床首行都引用归约后的两个端点。
std::vector<Lip> outlets(WaterRenderFrame &out,const DynamicWaterSnapshot &s,
                         const DynamicWaterMesh &surface,const std::vector<Run> &runs) {
    std::map<std::pair<int,int>,const RimOutlet *> faces;
    for (const auto &o:s.macro.rim_outlets()) if (o.shaft<0)
        faces[{int(o.x),int(o.z)}]=&o;
    constexpr int stride=WaterRenderFrame::side;
    std::vector<int> centers(stride*stride,-1);
    const auto cell=[=](int x,int z){
        x+=WaterRenderFrame::margin*2;z+=WaterRenderFrame::margin*2;
        if (x<0 || z<0 || x>=stride*2 || z>=stride*2 || !(x%2) || !(z%2)) return -1;
        return z/2*stride+x/2;
    };
    for (int i:surface.indices) {
        const auto &p=surface.vertices[i];
        const int k=cell(int(p.x),int(p.z));
        if (p.depth>0 && k>=0) centers[k]=i;
    }
    std::vector<Lip> lips(runs.size());
    std::map<std::pair<int,int>,Junction> corners;
    const V origin{out.x,out.y,out.z};
    for (size_t i=0;i<runs.size();++i) {
        const auto &run=runs[i];
        const auto &src=run.source();
        if (src.shaft || src.width<=0) continue;
        V direction=unit({src.velocity.x,0,src.velocity.z},{1,0,0});
        const auto face=faces.find({int(src.point.x),int(src.point.z)});
        if (face!=faces.end()) direction={double(face->second->nx),0,double(face->second->nz)};
        else if (src.width==2. && !run.history()) {
            // 断流尾段可能已不在当前出口列表，仍按发射面在 2 m 网格上的朝向展开。
            if (std::fmod(src.point.x,2.)==0. && std::abs(std::fmod(src.point.z,2.))==1.)
                direction={std::copysign(1.,src.velocity.x),0,0};
            if (std::fmod(src.point.z,2.)==0. && std::abs(std::fmod(src.point.x,2.))==1.)
                direction={0,0,std::copysign(1.,src.velocity.z)};
        }
        const V center=src.point-origin;
        const V bank=center-direction;
        auto &lip=lips[i];
        lip.grid_face=!run.history() && src.width==2. && (direction.x==0. || direction.z==0.);
        const int k=cell(int(std::round(bank.x)),int(std::round(bank.z)));
        lip.attached=run.end>=s.sim_time_s-1.e-8 && k>=0 && centers[k]>=0 && src.width<=2.00001 &&
                run.packets.front()->groups[0].volume>0;
        if (lip.attached) lip.bank=bed_point(surface.vertices[centers[k]]);
        for (int side=0;side<2;++side) {
            auto &v=lip.ends[side];
            v=lip.bank;
            const V at=center+V{-direction.z,0,direction.x}*((side-.5)*src.width);
            v.position=point(at); v.velocity=point(src.velocity);
            v.across=float((side-.5)*src.width);
            if (!lip.attached) {
                v.normal={0,1,0};
                v.thickness=float(run.packets.front()->area/src.width);
                continue;
            }
            auto &corner=corners[{int(std::round(at.x)),int(std::round(at.z))}];
            corner.ends.push_back(&v);
            corner.banks.push_back(lip.bank);
        }
    }
    for (auto &[key,j]:corners) {
        V velocity{},normal{};
        double h=0,k=0,alpha=0,depth=0;
        for (auto p:j.ends) {
            velocity=velocity+vector(p->velocity);normal=normal+vector(p->normal);
            h+=p->position[1];depth+=p->thickness;k+=p->k;alpha+=p->alpha;
        }
        const double w=1./j.ends.size();
        for (auto p:j.ends) {
            p->position[1]=float(h*w);p->velocity=point(velocity*w);p->normal=point(unit(normal));
            p->alpha=float(alpha*w);p->k=float(k*w);p->thickness=float(depth*w);
        }
        // 出口的 HLL 公共角可能在真实弯岸内部。沿相邻湿格心到公共角的
        // 线段回求床交线，整列一起收回，不能只改液幕或只改贴床三角形。
        if (const auto *bed=s.macro.solid_bed()) {
            const auto target=vector(j.ends.front()->position);
            V start{};
            for (const auto &b:j.banks) start=start+vector(b.position);
            start=start*(1./j.banks.size());
            const auto solid=[&](V p) {
                const auto b=bed->sample(p.x+origin.x,p.z+origin.z);
                return b.holds_water() && b.bed_y>p.y+origin.y;
            };
            const auto blocked=[&](V p) {
                if (solid(p)) return true;
                for (const auto &b:j.banks) if (solid((p+vector(b.position))*.5)) return true;
                return false;
            };
            if (blocked(target)) {
                double lo=0.,hi=1.;
                for (int i=0;i<16;++i) {
                    const double t=.5*(lo+hi);
                    if (blocked(start+(target-start)*t)) hi=t;else lo=t;
                }
                for (auto *p:j.ends) p->position=point(start+(target-start)*lo);
            }
        }
        if (j.banks.size()==2) {
            const auto &p=*j.ends.front();
            const auto n=cross(vector(j.banks[0].position)-vector(p.position),vector(j.banks[1].position)-vector(p.position));
            if (std::abs(n.y)<1.e-8) {
                // 阶梯岸的两格心与公共转角恰好共线，转角落在原岸面的对角边上。
                // 直接沿边插值，绝不能把水头差画成一片直立的三角形。
                for (auto *v:j.ends) v->position[1]=.5f*(j.banks[0].position[1]+j.banks[1].position[1]);
            } else {
                if (n.y>0) std::swap(j.banks[0],j.banks[1]);
                out.outer.triangle(p,j.banks[0],j.banks[1]);
            }
        }
    }
    for (const auto &p:lips) if (p.attached) out.outer.triangle(p.bank,p.ends[0],p.ends[1]);
    return lips;
}

// 负时间宽口历史只有一组发射矢量。按实际湿表面的单侧边展开，
// 不把弯曲河口退化成过中心的一条直线。远景保留天然断面的宽深分布。
std::vector<Lip> opening_profile(WaterRenderFrame &out,const DynamicWaterSnapshot &s,
        const DynamicWaterMesh &surface,const Run &run) {
    const auto &src=run.source();
    if (src.shaft || (!run.history() && src.width<=2.)) return {};
    const auto near=src.point-V{out.x,out.y,out.z};
    const auto forward=unit({src.velocity.x,0,src.velocity.z},{1,0,0});
    const V across{-forward.z,0,forward.x};
    std::vector<Lip> result;
    if (run.end>=s.sim_time_s-1.e-8 && std::hypot(near.x-256.,near.z-256.)<=400.) {
        // 物理只持有一个时段，首行则按实际 2 m 湿边建立共享端点。
        // 同一格边的亚格条带只出现一次，干侧与空角不参与端点归约。
        std::vector<Run> columns;
        std::set<std::pair<int,int>> used;
        for (const auto &edge:s.macro.rim_outlets()) {
            if (edge.shaft>=0 || std::hypot(edge.x-src.point.x,edge.z-src.point.z)>.65*src.width+2. ||
                    edge.nx*forward.x+edge.nz*forward.z<-.2) continue;
            const int k=s.index_at(edge.x-edge.nx,edge.z-edge.nz);
            if (k<0 || !s.land[k] || s.depth_m[k]<.02 ||
                    !used.emplace(int(edge.x),int(edge.z)).second) continue;
            auto &col=columns.emplace_back();
            col.packets.push_back(run.packets.front());
            col.end=run.end;
            col.column=src;
            col.column->point={edge.x,s.bed_y[k]+s.depth_m[k],edge.z};
            col.column->width=2.;
        }
        if (!columns.empty()) {
            auto edges=outlets(out,s,surface,columns);
            for (auto &l:edges) if (l.attached) {
                for (auto &v:l.ends) v.across=float((vector(v.position)-near).dot(across));
                result.push_back(l);
            }
            if (!result.empty()) return result;
        }
        std::map<std::pair<int,int>,bool> boundary;
        for (size_t i=0;i<surface.indices.size();i+=3) for (int j=0;j<3;++j) {
            const int a=surface.indices[i+j],b=surface.indices[i+(j+1)%3];
            const auto &p=surface.vertices[a],&q=surface.vertices[b];
            if (p.depth<.02 || q.depth<.02) continue;
            const V mid{.5*(p.x+q.x)-near.x,0,.5*(p.z+q.z)-near.z};
            if (std::abs(mid.dot(forward))>6. || std::abs(mid.dot(across))>.5*src.width+1.) continue;
            if (!boundary.erase({b,a})) boundary[{a,b}]=true;
        }
        for (auto &[pair,open]:boundary) {
            const auto &a=surface.vertices[pair.first],&b=surface.vertices[pair.second];
            if ((b.x-a.x)*across.x+(b.z-a.z)*across.z<=0.) continue;
            auto &l=result.emplace_back();
            l.attached=true;l.ends={bed_point(a),bed_point(b)};
            for (auto &v:l.ends) v.across=float((vector(v.position)-near).dot(across));
        }
    }
    if (!result.empty()) return result;
    for (const auto &f:s.waterfalls.falls) {
        if (f.lip.size()<2 || (src.natural()?f.reach!=int(uint32_t(src.id)):
                std::hypot(f.x-src.point.x,f.z-src.point.z)>.01)) continue;
        const auto vertex=[&](const StreamLipPoint &p) {
            P v;
            v.position=point(V{p.x-out.x,p.y-out.y,p.z-out.z});
            v.velocity=point(src.velocity);
            v.normal=point(unit({-p.slope*p.nx,1.,-p.slope*p.nz}));
            v.thickness=float(p.depth_m);v.across=float((vector(v.position)-near).dot(across));
            return v;
        };
        // 远处按等分索引抽稀，但相邻段仍共享同一个真实断面点。
        const size_t last=f.lip.size()-1;
        const size_t count=std::min(last,size_t(std::ceil(src.width/6.)));
        for (size_t i=1;i<=count;++i) {
            auto &l=result.emplace_back();
            l.ends={vertex(f.lip[last*(i-1)/count]),vertex(f.lip[last*i/count])};
            if (l.ends[0].across>l.ends[1].across) std::swap(l.ends[0],l.ends[1]);
        }
        break;
    }
    return result;
}

P liquid_point(const Knot &q,V origin,double width) {
    P v;
    v.position=point(q.p-origin); v.velocity=point(q.v);
    v.age=float(q.age);v.weight=float(q.weight);v.alpha=float(q.air);v.k=float(q.k);
    v.thickness=float(width>0 ? q.area*q.weight/width : 2.*std::sqrt(q.area*q.weight/pi));
    v.layer=WaterLayer::Core;v.density=float(q.support);
    return v;
}

// 在同一个时间切片上构造整条湿边。相邻 2 m 格共享从顶到底的列，
// 不能只焊上端，再按每个台阶各自的法向把水幕分开。
struct Band {
    std::vector<size_t> runs;
    std::vector<P> front;
    size_t predecessor=SIZE_MAX;
    bool history=false,continues=false;
};

std::vector<Band> bands(const std::vector<Run> &runs,const std::vector<Lip> &lips) {
    using Key=std::pair<float,float>;
    const auto key=[](const P &p){return Key{p.position[0],p.position[2]};};
    std::map<Key,std::vector<size_t>> starts;
    const size_t n=runs.size();
    std::vector<size_t> prev(n,n),next(n,n);
    for (size_t i=0;i<n;++i) if (lips[i].grid_face) starts[key(lips[i].ends[0])].push_back(i);
    for (size_t i=0;i<n;++i) if (lips[i].grid_face) {
        auto it=starts.find(key(lips[i].ends[1]));
        if (it==starts.end()) continue;
        for (auto j:it->second) {
            if (i==j || prev[j]!=n || std::abs(runs[i].end-runs[j].end)>1.e-7 ||
                std::abs(lips[i].ends[1].position[1]-lips[j].ends[0].position[1])>2.) continue;
            next[i]=j;prev[j]=i;
            break;
        }
    }
    std::vector<bool> used(n);
    std::vector<Band> result;
    // 正时间带先建。仅在相同发射时刻、同一口的真实历史段上复用在途截面。
    for (bool history:{false,true}) for (size_t i=0;i<n;++i) {
        if (used[i] || runs[i].history()!=history) continue;
        size_t head=i;
        while (prev[head]!=n && prev[head]!=i) head=prev[head];
        Band b;
        b.history=history;
        for (size_t j=head;j<n && !used[j];j=next[j]) {
            used[j]=true;
            b.runs.push_back(j);
        }
        if (history && !runs[i].source().shaft) {
            const auto &src=runs[i].source();
            double best=0.;
            for (size_t j=0;j<result.size();++j) {
                const auto &candidate=result[j];
                if (candidate.history) break;
                double score=0.;
                for (auto r:candidate.runs) {
                    const auto &a=runs[r];
                    const auto delta=a.source().point-src.point;
                    if (!lips[r].grid_face || std::abs(a.begin-runs[i].end)>1.e-7 ||
                        std::hypot(delta.x,delta.z)>.5*src.width+2. || std::abs(delta.y)>src.width) continue;
                    score+=a.mass/(1.+delta.dot(delta));
                }
                if (score>best) {best=score;b.predecessor=j;}
            }
        }
        if (b.predecessor!=SIZE_MAX) result[b.predecessor].continues=true;
        result.push_back(std::move(b));
    }
    return result;
}

P shared_point(P a,const P &b) {
    a.position=point((vector(a.position)+vector(b.position))*.5);
    a.velocity=point((vector(a.velocity)+vector(b.velocity))*.5);
    a.normal=point(unit(vector(a.normal)+vector(b.normal)));
    a.thickness=.5f*(a.thickness+b.thickness);
    a.alpha=.5f*(a.alpha+b.alpha);a.k=.5f*(a.k+b.k);
    a.weight=.5f*(a.weight+b.weight);a.density=.5f*(a.density+b.density);
    return a;
}

Knot sample_at(const std::vector<Knot> &path,double age,bool ballistic) {
    auto it=std::lower_bound(path.begin(),path.end(),age,[](const Knot &k,double t){return k.age<t;});
    if (it==path.begin()) return path.front();
    if (it==path.end()) return path.back();
    const auto &a=*(it-1),&b=*it;
    const double u=(age-a.age)/(b.age-a.age);
    const auto mix=[&](double x,double y){return x+u*(y-x);};
    auto p=a.p+(b.p-a.p)*u;
    if (ballistic) p.y=std::min(std::max(a.p.y,b.p.y),p.y+4.905*(age-a.age)*(b.age-age));
    return {p,a.v+(b.v-a.v)*u,age,mix(a.weight,b.weight),mix(a.area,b.area),
            mix(a.air,b.air),mix(a.k,b.k),mix(a.rate,b.rate),mix(a.support,b.support)};
}

void joined_sheet(WaterRenderFrame &out,const DynamicWaterSnapshot &s,const std::vector<Run> &runs,
                  const std::vector<Lip> &lips,Band &band,int rows) {
    const size_t n=band.runs.size();
    std::vector<std::vector<Knot>> paths;
    std::vector<double> ages;
    double begin=1.e30,end=0.;
    for (auto id:band.runs) {
        paths.push_back(trajectory(runs[id],0,s.sim_time_s,rows));
        if (paths.back().empty()) continue;
        begin=std::min(begin,paths.back().front().age);
        end=std::max(end,paths.back().back().age);
        ages.push_back(paths.back().back().age);
    }
    if (begin>=end) return;
    // 前锋间有实际时差时在短段末端加一排，长段继续，不延长短段。
    std::sort(ages.begin(),ages.end());
    ages.erase(std::unique(ages.begin(),ages.end()),ages.end());
    const int regular=std::max(1,rows+1-int(ages.size()));
    for (int j=0;j<regular;++j) {
        const double t=double(j)/regular;
        ages.push_back(begin+(end-begin)*t*(.24+.76*t));
    }
    std::sort(ages.begin(),ages.end());
    ages.erase(std::unique(ages.begin(),ages.end()),ages.end());
    if (ages.size()>size_t(rows+1)) {
        // 超出行数时保留最早发射与最晚前锋，按时序抽稀中间切片。
        for (int j=1;j<=rows;++j) ages[j]=ages[j*(ages.size()-1)/rows];
        ages.resize(rows+1);
    }
    std::vector<P> last(n+1),row(n+1);
    std::vector<Knot> knots(n);
    std::vector<int> count(n+1);
    double previous_age=begin;
    for (double age:ages) {
        const auto active=[&](size_t j) {
            return !paths[j].empty() && previous_age<paths[j].back().age;
        };
        std::fill(count.begin(),count.end(),0);
        V momentum{};
        double mass=0.;
        for (size_t j=0;j<n;++j) if (active(j)) {
            const auto &q=knots[j]=sample_at(paths[j],age,true);
            momentum=momentum+(q.p-runs[band.runs[j]].source().point)*q.rate;
            mass+=q.rate;
        }
        if (!(mass>0.)) continue;
        const V drift=momentum*(1./mass);
        for (size_t j=0;j<n;++j) {
            if (!active(j)) continue;
            const auto id=band.runs[j];
            const auto &src=runs[id].source();
            const auto &q=knots[j];
            const V displacement=q.p-src.point;
            const V local{displacement.x-drift.x,0,displacement.z-drift.z};
            // 共用质量中心的平移，保留亚格相对速度。限制横向剪切，防止
            // 直角台阶的两列互相超越。垂向仍来自各自实际水包。
            const double length=local.norm(),limit=.35*src.width;
            const V travel=V{drift.x,displacement.y,drift.z}+local*(limit/std::hypot(limit,length));
            const auto &lip=lips[id];
            const V across=vector(lip.ends[1].position)-vector(lip.ends[0].position);
            for (int k=0;k<2;++k) {
                const auto &p=lip.ends[k];
                auto v=liquid_point(q,V{out.x,out.y,out.z},src.width);
                const double blend=smooth(age*src.velocity.norm()/std::max(.1,double(p.thickness)));
                v.position=point(vector(p.position)+travel);
                if (age==paths[j].back().age && runs[id].packets.back()->groups[0].contact==ImpactKind::Cloud)
                    v.position[1]=float(q.p.y-out.y);
                v.normal=point(unit(vector(p.normal)*(1.-blend)+unit(cross(across,q.v))*blend));
                v.thickness=float(p.thickness+(v.thickness-p.thickness)*blend);
                v.alpha=float(p.alpha+(v.alpha-p.alpha)*blend);
                v.k=float(p.k+(v.k-p.k)*blend);
                if (lip.attached && age<1.e-8) {
                    v=p;v.layer=WaterLayer::Core;v.density=float(q.support);
                    out.joints.push_back({p,v});
                }
                if (count[j+k]++) v=shared_point(row[j+k],v);
                if (!band.continues && runs[id].packets.back()->groups[0].contact==ImpactKind::Air)
                    v.front_age=float(paths[j].back().age);
                v.across=float(2.*(j+k)-n);
                row[j+k]=v;
            }
        }
        if (age!=begin) for (size_t j=0;j<n;++j)
            if (active(j)) quad(out.liquid,last[j],row[j],last[j+1],row[j+1]);
        previous_age=age;
        row.swap(last);
    }
    // 边缘若晚开始出流，只接上真正抵达换手时刻的连续湿段。
    for (size_t j=0;j<n;) {
        if (paths[j].empty() || paths[j].back().age<end) {++j;continue;}
        const auto first=j;
        while (j<n && !paths[j].empty() && paths[j].back().age==end) ++j;
        if (j-first+1>band.front.size()) band.front.assign(last.begin()+first,last.begin()+j+1);
    }
}

void sheet(WaterRenderFrame &out,const Run &run,const Lip &lip,const std::vector<Knot> &path) {
    const auto &src=run.source();
    const V origin{out.x,out.y,out.z};
    const V tangent=vector(lip.ends[1].position)-vector(lip.ends[0].position);
    // 一个历史包只有一组发射速度。在弯折湿边上也用相同的离床方向，
    // 否则两段共享同一列位置却带有不同的法线，整条折线都成为亮条。
    const V along=unit({src.velocity.x,0,src.velocity.z},{1,0,0});
    const V across=run.history() ? V{-along.z,0,along.x} : unit({tangent.x,0,tangent.z},{0,0,1});
    std::array<P,2> last;
    for (size_t i=0;i<path.size();++i) {
        const auto &q=path[i];
        const V n=unit(cross(across,q.v));
        std::array<P,2> row;
        for (int j=0;j<2;++j) {
            const auto &p=lip.ends[j];
            auto &v=row[j];
            v=liquid_point(q,origin,src.width);
            v.across=p.across;
            const V offset=vector(p.position)+origin-src.point;
            const double f=smooth(q.age*std::max(1.,src.velocity.norm())/std::max(.1,double(p.thickness)));
            const double drop=std::max(0.,src.point.y-q.p.y);
            const double reach=std::max(1.e-9,src.point.y-path.back().p.y);
            const double height_blend=smooth(drop/std::min(reach,std::max(.05,3.*std::abs(offset.y))));
            v.position=point(q.p-origin+V{offset.x,offset.y*(1.-height_blend),offset.z});
            v.normal=point(unit(vector(p.normal)*(1.-f)+n*f));
            if (lip.continuation) {
                const double travel=(q.p-path.front().p).norm();
                const double t=smooth(travel/std::max(1.,src.width));
                const V goal=q.p-origin+across*lip.history_across[j];
                const V from=vector(p.position)+q.p-path.front().p;
                v.position=point(from*(1.-t)+goal*t);
                v.normal=point(unit(vector(p.normal)*(1.-t)+n*t));
                v.velocity=point(vector(p.velocity)*(1.-t)+q.v*t);
                v.across=float(p.across+(lip.history_across[j]-p.across)*t);
                v.thickness=float(p.thickness+(v.thickness-p.thickness)*t);
                v.density=float(p.density+(v.density-p.density)*t);
                v.alpha=float(p.alpha+(v.alpha-p.alpha)*t);
                v.k=float(p.k+(v.k-p.k)*t);
                if (!i) v=p;
            } else if (lip.attached || run.history()) {
                if (!i && q.age<=1.e-8) {
                    v=p;v.layer=WaterLayer::Core;v.density=float(q.support);
                    if (lip.attached) out.joints.push_back({p,v});
                } else {
                    v.thickness=float(p.thickness+(v.thickness-p.thickness)*f);
                    v.alpha=float(p.alpha+(v.alpha-p.alpha)*f);
                    v.k=float(p.k+(v.k-p.k)*f);
                }
            }
        }
        if (run.packets.back()->groups[0].contact==ImpactKind::Air)
            for (auto &v:row) v.front_age=float(path.back().age);
        if (i) quad(out.liquid,last[0],row[0],last[1],row[1]);
        last=row;
    }
}

// 宽浅孔的竖向控制体提供发射时段和垂直前锋。横向展开必须保留各湿面的
// 入射动量。圆射流只用于淹没孔下方，不以它的半径反推方孔水舌的收缩。
struct RimColumn {
    P edge;
    V inward,side;
    double speed=0,along=0,room=0,arc=0,slide=0;
    bool end=false;

    V offset(double seconds,double) const {
        const double raw=speed*seconds;
        const double pivot=.78*room;
        const double beyond=std::max(0.,raw-pivot);
        const double travel=std::min(raw,pivot)+(room-pivot)*beyond/(room-pivot+beyond);
        return (inward+side*slide)*travel;
    }
};

std::vector<RimColumn> rim_columns(const WaterRenderFrame &out,const DynamicWaterSnapshot &s,
        const DynamicWaterMesh &surface,const DynamicWaterMesh::Mouth &mouth) {
    const auto drain=std::find_if(s.drain_shafts.begin(),s.drain_shafts.end(),
            [&](const auto &d){return d.id==mouth.shaft;});
    if (drain==s.drain_shafts.end() || mouth.inward.empty()) return {};
    double section=0;
    for (const auto &p:drain->wet_rim) section+=2.*p.depth_m;
    const size_t n=mouth.rim.size();
    std::vector<RimColumn> rim(n);
    std::vector<double> speed(mouth.inward.size());
    int turns=0;
    const auto normal=[&](size_t i) {const auto a=mouth.inward[i];return V{a[0],0,a[1]};};
    for (size_t i=0;i<speed.size();++i) {
        const auto &a=surface.vertices[mouth.rim[i]],&b=surface.vertices[mouth.rim[(i+1)%n]];
        const auto dir=normal(i);
        if (!mouth.eye && (dir-normal((i+1)%speed.size())).norm()>0.) ++turns;
        const auto it=std::find_if(drain->wet_rim.begin(),drain->wet_rim.end(),[&](const auto &p) {
            return std::abs(p.x+dir.x-out.x-.5*(a.x+b.x))<.001 &&
                   std::abs(p.z+dir.z-out.z-.5*(a.z+b.z))<.001;
        });
        if (it!=drain->wet_rim.end()) {
            speed[i]=it->vx*dir.x+it->vz*dir.z;
            if (speed[i]<=0. && it->depth_m>0.) speed[i]=it->flow/(2.*it->depth_m);
        }
        if (speed[i]<=0. && section>0.) speed[i]=drain->flow_m3s/section;
    }
    // 每个直角的两条法线分别携带本面的抛距。非凸环限于相邻的实孔格，
    // 多环间绝不向全孔质心收缩。开链端点只接受本端的湿面。
    double area=0.;
    for (size_t i=0;i<n;++i) {
        const auto &a=surface.vertices[mouth.rim[i]],&b=surface.vertices[mouth.rim[(i+1)%n]];
        area+=double(a.x)*b.z-double(a.z)*b.x;
    }
    for (size_t i=0;i<n;++i) {
        auto &c=rim[i];
        c.edge=bed_point(surface.vertices[mouth.rim[i]]);
        const size_t next=std::min(i,speed.size()-1),prev=i?i-1:mouth.closed?n-1:0;
        const auto a=normal(prev),b=normal(next);
        const bool corner=!mouth.eye && (a-b).norm()>0.;
        const V velocity=corner?a*speed[prev]+b*speed[next]:b*(.5*(speed[next]+speed[prev]));
        c.speed=velocity.norm();
        c.inward=unit(velocity,b);c.side={-c.inward.z,0,c.inward.x};
        c.end=!mouth.closed && i+1==n;
        c.room=.85;
        if (mouth.eye) {
            const auto &p=surface.vertices[mouth.rim[(i+1)%n]];
            const auto &q=surface.vertices[mouth.rim[i]];
            const double radius=std::hypot(p.x-q.x,p.z-q.z)/std::max(1.e-8,(b-normal((i+1)%n)).norm());
            c.room=.45*radius;
        } else if (turns==4 && mouth.closed && area>0. && std::abs(.5*area-drain->area_m2)<.001) {
            const V from=vector(c.edge.position)-V{drain->x-out.x,0,drain->z-out.z};
            const double width=std::min(-from.dot(a),-from.dot(b));
            c.room=std::max(.01,.45*width);
            if (!corner) c.slide=-from.dot(c.side)/std::max(.01,width);
            else c.room*=std::sqrt(2.);
        }
        if (i) c.arc=rim[i-1].arc+(vector(c.edge.position)-vector(rim[i-1].edge.position)).norm();
        c.edge.across=float(c.arc);
    }
    return rim;
}

constexpr int entry_rows=3;
void rim_sheet(WaterRenderFrame &out,const std::vector<RimColumn> &rim,const std::vector<Knot> &path,
               bool attached) {
    std::vector<P> previous(rim.size()),row(rim.size());
    const double width=2.*rim.size();
    const int first=attached ? -entry_rows : 0;
    for (int i=first;i<int(path.size());++i) {
        const auto &q=path[std::max(0,i)];
        const double u=i<0 ? 1.+double(i)/entry_rows : 1.;
        for (size_t j=0;j<rim.size();++j) {
            const auto &c=rim[j];
            auto &v=row[j];
            if (i==-entry_rows) {
                v=c.edge;v.layer=WaterLayer::Core;v.density=1;
                out.joints.push_back({c.edge,v});
                continue;
            }
            v=liquid_point(q,{out.x,out.y,out.z},width);
            const auto p=vector(c.edge.position);
            const double fall=std::max(0.,p.y+out.y-q.p.y);
            const double seconds=std::sqrt(2.*fall/9.81)*u;
            const auto slip=c.offset(seconds,u);
            v.position=point(p+slip);
            v.position[1]=float(p.y+(q.p.y-out.y-p.y)*u*u);
            v.velocity=point(c.inward*c.speed+c.side*c.along+V{0,-9.81*seconds,0});
            v.normal=point(c.inward);
            v.thickness=float(c.edge.thickness+(v.thickness-c.edge.thickness)*smooth(u));
            v.across=float(c.arc);
        }
        if (i>first) for (size_t j=0;j<rim.size();++j) {
            const size_t k=rim[j].end?j:(j+1)%rim.size();
            const size_t h=!j && rim.back().end?j:(j+rim.size()-1)%rim.size();
            const auto side=vector(row[k].position)-vector(row[h].position);
            const auto tangent=vector(row[j].position)-vector(previous[j].position);
            row[j].normal=point(unit(cross(tangent,side),rim[j].inward));
        }
        if (i>first) for (size_t j=0;j<rim.size();++j) {
            const size_t k=(j+1)%rim.size();
            if (!rim[j].end) quad(out.liquid,previous[j],previous[k],row[j],row[k]);
        }
        previous.swap(row);
    }
}

void jet(WaterRenderFrame &out,const std::vector<Knot> &path,int sides,const DynamicWaterMesh::Throat *hole) {
    const V origin{out.x,out.y,out.z};
    std::vector<P> previous(sides),row(sides);
    for (size_t i=0;i<path.size();++i) {
        const auto &q=path[i];
        double radius=std::sqrt(q.weight*q.area/pi);
        auto center=q.p-origin;
        if (hole) {
            // 深孔的圆射流位于水下，不能在凹孔或内岛的面积质心穿出岩层。
            center.x=hole->x;center.z=hole->z;radius=std::min(radius,hole->radius);
        }
        for (int j=0;j<sides;++j) {
            const double a=2.*pi*j/sides;
            const V radial{std::cos(a),0,std::sin(a)};
            auto &v=row[j];
            v=liquid_point(q,origin,0);
            v.position=point(center+radial*radius);v.normal=point(radial);
            v.across=float(a*radius);
        }
        if (i) for (int j=0;j<sides;++j) {
            const int k=(j+1)%sides;
            quad(out.liquid,previous[k],previous[j],row[k],row[j]);
        }
        row.swap(previous);
    }
}

// 同一湿边的滴群按各自的实际通量汇成一条带，不能为每个面叠一组交叉板。
// 只在分组仍在途的时段取样，末排取最长的真实前锋。
std::vector<Knot> spray_path(const std::vector<Run> &runs,const Band &band,int layer,
                             double now,int rows) {
    if (band.runs.size()==1) return trajectory(runs[band.runs.front()],layer,now,rows);
    std::vector<std::vector<Knot>> paths;
    double begin=1.e30,end=0.;
    for (auto id:band.runs) {
        auto path=trajectory(runs[id],layer,now,rows);
        if (path.empty()) continue;
        begin=std::min(begin,path.front().age);
        end=std::max(end,path.back().age);
        paths.push_back(std::move(path));
    }
    std::vector<Knot> result;
    for (int i=0;i<=rows && end>begin;++i) {
        const double t=i==rows ? end : begin+(end-begin)*i/rows;
        Knot sum{};
        for (const auto &path:paths) {
            if (t<path.front().age || t>path.back().age) continue;
            const auto q=sample_at(path,t,false);
            sum.p=sum.p+q.p*q.rate;
            sum.v=sum.v+q.v*q.rate;
            sum.weight+=q.weight*q.rate;
            sum.support+=q.support*q.rate;
            sum.rate+=q.rate;
        }
        if (!(sum.rate>0.)) continue;
        sum.p=sum.p*(1./sum.rate);sum.v=sum.v*(1./sum.rate);
        sum.weight/=sum.rate;sum.support/=sum.rate;sum.age=t;
        result.push_back(sum);
    }
    return result;
}

// 每个切片有自己的横向轴，纵向坐标取组分的真实弧长份额。世界年龄
// 单独打包，端部羽化不改变运动相位，也不增加任何未抵达的下落长度。
void plume(WaterRenderFrame &out,const DynamicWaterSnapshot &s,const FlightSource &src,int layer,
           const std::vector<Knot> &path,int slices,const std::vector<RimColumn> &rim) {
    auto &mesh=layer==1 ? out.liquid:out.mist;
    const V origin{out.x,out.y,out.z};
    const auto wind=s.macro.render_wind(path[path.size()/2].p);
    const double angle=std::atan2(src.velocity.z,src.velocity.x);
    std::vector<double> distance(path.size());
    for (size_t i=1;i<path.size();++i) distance[i]=distance[i-1]+(path[i].p-path[i-1].p).norm();
    if (distance.back()<1.e-5) return;
    for (int slice=0;slice<slices;++slice) {
        const double a=angle+slice*pi/slices;
        const auto *guide=rim.empty()?nullptr:&rim[(2*slice+1)*rim.size()/(2*slices)];
        const V axis=guide ? guide->side : V{-std::sin(a),0,std::cos(a)};
        std::array<P,2> previous;
        for (size_t i=0;i<path.size();++i) {
            const auto &q=path[i];
            const double u=distance[i]/distance.back();
            const double speed=std::max(.01,q.v.norm());
            const double half=guide ? .7 : src.width>0 ? src.width*.5 : std::sqrt(q.area/pi);
            const double spread=layer==1 ? .28 : 1.35;
            const double limit=guide ? .8 : layer==1 ? 1.1 : std::min(4.,.65*src.width+.8);
            const double radius=half+limit*std::tanh(spread*std::sqrt(q.age)/limit);
            V center=q.p-origin;
            if (guide) {
                const auto p=vector(guide->edge.position);
                const double t=std::sqrt(2.*std::max(0.,p.y-center.y)/9.81);
                const auto shift=guide->offset(t,1.);
                center.x=p.x+shift.x;center.z=p.z+shift.z;
            }
            const double concentration=q.rate/(speed*pi*radius*radius);
            const double fade=smooth(u/.07)*smooth((1.-u)/.12);
            std::array<P,2> row;
            for (int side=0;side<2;++side) {
                auto &v=row[side];
                v.layer=layer==1 ? WaterLayer::Droplets:WaterLayer::Mist;
                v.weight=float(q.weight);
                v.across=side?1.f:-1.f;
                v.position=point(center+axis*(v.across*radius));
                v.velocity=point(q.v);v.normal=point(unit(cross(axis,q.v)));
                v.thickness=float(radius);
                v.density=float(concentration*q.support*fade/slices);
                v.k=float(wind.x);v.alpha=float(wind.z);
                v.age=float(q.age);v.longitudinal=float(u);
            }
            if (i) quad(mesh,previous[0],row[0],previous[1],row[1]);
            previous=row;
        }
    }
    if (layer==2) {
        const auto &q=path[path.size()/2];
        out.contacts.push_back({q.p,2.*std::sqrt(q.age)+.5*src.width,std::min(1.,q.rate)*q.support});
    }
}

void impacts(WaterRenderFrame &out,const FlightWater &water) {
    const V origin{out.x,out.y,out.z};
    std::map<FlightCell,std::pair<double,const WaterImpact *>> hits;
    for (const auto &hit:water.impacts) {
        if (hit.kind==ImpactKind::Air || hit.kind==ImpactKind::Cloud || !(hit.power_w>0)) continue;
        auto &entry=hits[{int(std::floor(hit.point.x/2.)),int(std::floor(hit.point.z/2.))}];
        entry.first+=hit.power_w;
        entry.second=&hit;
        out.impact_power+=hit.power_w;
    }
    for (const auto &[key,entry]:hits) {
        const auto &hit=*entry.second;
        const double scale=std::cbrt(entry.first/(1000.*9.81));
        const double r=std::min(8.,scale);
        const V normal=unit(hit.normal);
        const V tangent=unit(cross(normal,{0,0,1}),{1,0,0});
        const V lateral=cross(tangent,normal);
        out.contacts.push_back({hit.point,r*2.,1.-std::exp(-scale)});
        if (out.mist.triangles()+8>128) continue;
        for (int i=0;i<4;++i) {
            const V d=(i%2?tangent:lateral)*(i<2 ? 1.:-1.);
            const V width=cross(normal,d)*r;
            const V p=hit.point-origin;
            P a,b;
            a.layer=i<2 ? WaterLayer::Splash:WaterLayer::Mist;
            a.velocity=point((normal+d)*std::sqrt(9.81*r));
            a.normal=point(normal);a.weight=float(1.-std::exp(-scale));
            a.density=float(.001*scale);a.thickness=float(r);
            b=a;b.age=1;b.longitudinal=1;
            auto corner=[&](P q,V pos,double side) {
                q.across=float(side);q.position=point(pos+width*side);
                return q;
            };
            const V end=p+(normal+d*.55)*r;
            quad(out.mist,corner(a,p,-1.),corner(b,end,-1.),corner(a,p,1.),corner(b,end,1.));
        }
    }
    for (const auto &[cell,wet]:water.wet_wall)
        out.contacts.push_back({{2.*cell.first+1.,0,2.*cell.second+1.},2.5,wet});
}
} // namespace

void WaterRenderFrame::build_flight(const DynamicWaterSnapshot &s,const FlightWater &flight,const DynamicWaterMesh &surface) {
    liquid.points.clear();mist.points.clear();mass={};
    joints.clear();contacts.clear();impact_power=0;
    impacts(*this,flight);
    std::map<EmitterKey,std::vector<const FlightPacket *>> sources;
    for (const auto &p:flight.packets) if (p.water.volume_m3>0.) {
        for (int k=0;k<3;++k) mass[k]+=p.groups[k].volume;
        if (sheet_visibility(p)>0.) sources[{p.source.shaft,p.source.id}].push_back(&p);
    }
    std::vector<Run> runs;
    for (auto &[key,packets]:sources) {
        std::sort(packets.begin(),packets.end(),[](auto a,auto b){return a->end>b->end;});
        Run *run=nullptr;
        for (auto p:packets) {
            if (!run || !flight_contiguous(p->end,run->begin)) {
                run=&runs.emplace_back();
                run->end=p->end;
            }
            run->packets.push_back(p);
            run->begin=run->packets.size()==1?p->begin:std::min(run->begin,p->begin);
            run->mass+=p->water.volume_m3;
        }
    }
    // 优先保留观察区内刚出现的出口、整圈孔口和有较大实际库存的流带。
    for (auto &r:runs) {
        const auto &p=r.source().point;
        const double distance=std::hypot(p.x-x-256,p.z-z-256);
        r.priority=(r.source().shaft ? 2.:1.)*std::sqrt(r.mass)/(64.+distance);
    }
    std::sort(runs.begin(),runs.end(),[](const Run &a,const Run &b){return a.priority>b.priority;});
    const auto lips=runs.empty() ? std::vector<Lip>{}:outlets(*this,s,surface,runs);
    auto groups=bands(runs,lips);
    for (size_t i=0;i<groups.size();++i) {
        auto &band=groups[i];
        const auto id=band.runs.front();
        const auto &r=runs[id];
        const auto &src=r.source();
        std::vector<RimColumn> rim;
        std::vector<std::vector<RimColumn>> other_rims;
        int columns=0;
        if (src.shaft) for (const auto &p:surface.mouths) if (p.shaft==src.id) {
            auto strip=rim_columns(*this,s,surface,p);
            if (strip.empty()) continue;
            columns+=int(strip.size());
            if (rim.empty()) rim=std::move(strip);
            else other_rims.push_back(std::move(strip));
        }
        std::vector<Lip> profile;
        if (band.predecessor!=SIZE_MAX) {
            const auto &front=groups[band.predecessor].front;
            // 历史段从真正的换手截面起步。仅在两段的发射区间相接时建立共边。
            for (size_t j=1;j<front.size();++j) {
                auto &l=profile.emplace_back();
                l.ends={front[j-1],front[j]};l.continuation=true;
                for (int k=0;k<2;++k)
                    l.history_across[k]=float(src.width*((j-1.+k)/(front.size()-1)-.5));
            }
        }
        if (profile.empty()) profile=opening_profile(*this,s,surface,r);
        const bool tube=src.shaft || !src.width;
        const int sides=!rim.empty() ? columns : tube ? 12 :
                int(std::max(band.runs.size(),profile.size()));
        // 保留独立的破碎段采样预算。远口抽稀断面而非耗尽所有三角形后
        // 再跳过整组。近处完整湿周、接力截面和离床首行优先。
        const int remaining=fall_limit-liquid.triangles();
        const int visible=std::clamp(int(groups.size()-i),1,48);
        const bool attached=!rim.empty() && r.end>=s.sim_time_s-1.e-8;
        const int extra=attached?2*sides*entry_rows:0;
        const bool near=std::hypot(src.point.x-x-256.,src.point.z-z-256.)<400.;
        const int guides=rim.empty()?1:4;
        const int required=near ? (rim.empty()?24:16) : 3;
        const int quota=std::max(extra+2*(sides+guides)*3,
            std::min(remaining,std::max(remaining/visible,extra+2*(sides+guides)*required)));
        const int drops=std::min({24,std::max(required,quota/(6*guides)),quota/(2*guides)});
        const int rows=std::min(48,(quota-extra-2*guides*drops)/(2*sides));
        if (rows>0) {
            if (lips[id].grid_face) joined_sheet(*this,s,runs,lips,band,rows);
            else {
                const auto path=trajectory(r,0,s.sim_time_s,rows);
                if (!path.empty()) {
                    if (!rim.empty()) {
                        rim_sheet(*this,rim,path,attached);
                        for (const auto &strip:other_rims) rim_sheet(*this,strip,path,attached);
                    }
                    else if (tube) {
                        const auto it=std::find_if(surface.throats.begin(),surface.throats.end(),
                            [&](const auto &t){return src.shaft && t.shaft==src.id;});
                        jet(*this,path,sides,it==surface.throats.end()?nullptr:&*it);
                    }
                    else if (!profile.empty()) for (const auto &l:profile) sheet(*this,r,l,path);
                    else sheet(*this,r,lips[id],path);
                }
            }
        }
        auto emitter=src;
        if (band.runs.size()>1) {
            const auto span=vector(lips[band.runs.back()].ends[1].position)-vector(lips[id].ends[0].position);
            emitter.velocity={span.z,0,-span.x};
            emitter.width=emitter.velocity.norm();
        }
        const int layers=rim.empty() ? (near?3:2) : 4;
        const int mist_rows=std::min(32,(mist_limit-mist.triangles())/(2*layers*visible));
        for (int layer:{1,2}) {
            const int samples=layer==1 ? drops : mist_rows;
            if (samples<2) continue;
            const auto path=spray_path(runs,band,layer,s.sim_time_s,samples);
            if (path.size()>1) plume(*this,s,emitter,layer,path,layer==1 ? guides : layers,rim);
        }
    }
    std::sort(contacts.begin(),contacts.end(),[&](const Contact &u,const Contact &v){
        const auto score=[&](const Contact &q){
            const double dx=q.point.x-x-256,dz=q.point.z-z-256;
            return q.wet*q.radius/(1.+dx*dx+dz*dz);
        };
        return score(u)>score(v);
    });
    if (contacts.size()>8) contacts.resize(8);
}

namespace {
std::array<uint16_t,2> oct(V n,bool tangent) {
    n=n*(1./(std::abs(n.x)+std::abs(n.y)+std::abs(n.z)));
    double x=n.x,y=n.y;
    if (n.z<0) {
        x=(1.-std::abs(n.y))*(n.x>=0 ? 1.:-1.);
        y=(1.-std::abs(n.x))*(n.y>=0 ? 1.:-1.);
    }
    x=.5*x+.5; y=.5*y+.5;
    if (tangent) y=.5+.5*std::max(1./32767.,y);
    return {uint16_t(65535.*x),uint16_t(65535.*y)};
}
}

int WaterUpload::capacity_for(int used,int previous,int target,bool fixed) {
    if (!used && !fixed) return 0;
    int slots=std::max(previous,fixed ? target : 512);
    while (slots<used && slots<target) slots=std::min(2*slots,target);
    // 目标是常规工况的复用桶。复杂岸线继续按整页增长，不改变有效索引。
    if (slots<used) slots=(used+1023)/1024*1024;
    return slots;
}

std::vector<uint8_t> WaterUpload::indices() const {
    const size_t width=count>65535 ? 4 : 2;
    std::vector<uint8_t> bytes(width*count);
    for (uint32_t i=0;i<uint32_t(count);++i) std::memcpy(bytes.data()+i*width,&i,width);
    return bytes;
}

void WaterUpload::pack(const WaterTriangles &mesh,int capacity) {
    const int used=int(mesh.points.size());
    count=capacity>0 ? capacity*3 : used;
    if (used%3 || used>count) throw std::length_error("water surface exceeds index capacity");
    vertices.resize(size_t(count)*20);
    attributes.resize(size_t(count)*attribute_size);
    // 固定索引槽的空闲区没有光学贡献。每个空三角的三个顶点都使用同一点，
    // 不把保留容量放在世界零点，也不让零长度法线进入八面体编码。
    if (count>used) {
        std::memset(attributes.data()+attribute_size*used,0,attribute_size*(count-used));
        const uint16_t up[]={32767,65535,65535,49151};
        for (int i=used;i<count;++i) {
            const F3 pos=used ? mesh.points.front().position : F3{};
            std::memcpy(vertices.data()+12*i,pos.data(),12);
            std::memcpy(vertices.data()+12*count+8*i,up,8);
        }
    }
    for (int i=0;i<used;++i) {
        const auto &p=mesh.points[i];
        const auto n=vector(p.normal);
        const V t=unit({n.y,-n.x,0},{1,0,0});
        const auto normal=oct(n,false),tangent=oct(t,true);
        std::memcpy(vertices.data()+12*i,p.position.data(),12);
        std::memcpy(vertices.data()+12*count+8*i,normal.data(),4);
        std::memcpy(vertices.data()+12*count+8*i+4,tangent.data(),4);
        const bool spray=p.layer==WaterLayer::Mist || p.layer==WaterLayer::Droplets || p.layer==WaterLayer::Splash;
        const float values[]={p.across,spray ? p.longitudinal : p.age,p.k,p.velocity[1],
            p.velocity[0],p.velocity[2],-p.alpha,p.thickness,
            float(p.layer),p.weight,p.density,1.f+(spray ? p.age : p.front_age)};
        static_assert(sizeof(values)==attribute_size);
        std::memcpy(attributes.data()+attribute_size*i,values,sizeof(values));
    }
}

WaterUpload::Range WaterUpload::dirty(const uint8_t *prior,const uint8_t *next,size_t n,size_t align) {
    if (!prior || !align) return {0,n};
    size_t lo=0,hi=n;
    const size_t block=align*64;
    while (lo+block<=hi && !std::memcmp(prior+lo,next+lo,block)) lo+=block;
    while (hi>=lo+block && !std::memcmp(prior+hi-block,next+hi-block,block)) hi-=block;
    while (lo+align<=hi && !std::memcmp(prior+lo,next+lo,align)) lo+=align;
    while (hi>=lo+align && !std::memcmp(prior+hi-align,next+hi-align,align)) hi-=align;
    return {lo,hi-lo};
}
} // namespace swe
