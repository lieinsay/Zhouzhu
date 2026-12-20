#include "water_render_frame.h"
#include "dynamic_water_runtime.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <numeric>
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
    if (area.dot(area)<=1.e-20) return;
    points.push_back(a); points.push_back(b); points.push_back(c);
}

void WaterAtlas::build(const std::vector<WaterProfile> &profiles) {
    int lakes=0,rivers=0;
    for (const auto &p:profiles) {
        lakes=std::max(lakes,p.lake+1);
        rivers=std::max(rivers,p.reach+1);
    }
    std::vector<int> counts(rivers);
    for (const auto &p:profiles) if (p.reach>=0)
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
        if (p.lake<0 && p.reach<0) continue;
        const int i=p.lake>=0 ? 1+p.lake : int(texels[1+lakes+p.reach][0])+int(p.station/16.);
        auto &t=texels[i];
        // 同一链距可跨页，逐断面按实际投影面积归约，干段留独立标志。
        const double a=p.area/(areas[i]+p.area);
        areas[i]+=p.area;
        t={float(t[0]+a*(p.stage-t[0])),float(t[1]+a*(p.vx-t[1])),
           float(t[2]+a*(p.vz-t[2])),p.wet || t[3]>0 ? 1.f:-1.f};
    }
}

WaterAtlas::Texel WaterAtlas::sample(int lake,int reach,double station) const {
    if (texels.empty()) return {};
    const int lakes=int(texels[0][0]);
    if (lake>=0 && lake<lakes) return texels[1+lake];
    if (reach<0 || reach>=int(texels[0][1])) return {};
    const auto header=texels[1+lakes+reach];
    const double u=std::max(0.,station/16.-.5);
    const int j=int(u);
    if (j>=int(header[1])) return {};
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
            if (!coverage[k]) continue;
            if (reuse && i+ox>=0 && j+oz>=0 && i+ox<n && j+oz<n) {
                const int last=(j+oz)*n+i+ox;
                bed=old->bed[last];cache.barrier[k]=old->barrier[last];
            }
            const auto sample=s.macro.render_sample(cache.x+2*i+1,cache.z+2*j+1,bed,cache.barrier[k]);
            if (!sample) continue;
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
    return build_water_field_mesh(field,m,focus_x,focus_z,WaterRenderFrame::bed_limit-512,WaterRenderFrame::outer_limit-512);
}

// 内壁收束到不透光的井底。外圈直接复用 Rankine 曲面的眼缘，
// 井底仅是遮光面，不延长液核也不改变竖井库存。
void wells(WaterTriangles &m,const DynamicWaterMesh &surface) {
    for (const auto &loop:surface.eyes) {
        V center{};
        for (int i:loop) center=center+vector(bed_point(surface.vertices[i]).position);
        center=center*(1./loop.size());
        const double radius=(vector(bed_point(surface.vertices[loop[0]]).position)-center).norm();
        const double depth=std::max(.5,2.*radius);
        P bottom;bottom.layer=WaterLayer::Well;bottom.normal={0,1,0};
        bottom.position=point(center-V{0,depth,0});bottom.density=1;
        std::vector<P> high,low;
        for (int i:loop) {
            auto p=bed_point(surface.vertices[i]);
            p.layer=WaterLayer::Well;
            const auto r=vector(p.position)-center;
            p.normal=point(unit(r*(-1.)));p.density=.55f;
            high.push_back(p);
            p.position=point(center+r*.65-V{0,depth,0});p.density=1;
            low.push_back(p);
        }
        for (size_t j=0;j<loop.size();++j) {
            const size_t k=(j+1)%loop.size();
            quad(m,high[j],high[k],low[j],low[k]);
            m.triangle(low[j],low[k],bottom);
        }
    }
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
    // Godot 的细窗读回接口只接收 L1 所有的三角形。分批不改变任何共边属性，
    // 横跨所有权边界的面整体进入同材质第二批。
    for (size_t i=0;i<surface.indices.size();i+=3) {
        bool inside=true;
        for (int j=0;j<3;++j) {
            const auto &p=surface.vertices[surface.indices[i+j]];
            inside&=p.x>=0 && p.z>=0 && p.x<512 && p.z<512;
        }
        auto &points=inside || !s.macro.state ? bed.points : outer.points;
        for (int j=0;j<3;++j) points.push_back(bed_point(surface.vertices[surface.indices[i+j]]));
    }
    wells(bed,surface);
    // 刚开孔、尚未发射第一包时，只有竖向控制体里的真实原柱可以封住湿周。
    for (const auto &mouth:surface.mouths) {
        const auto has_jet=[&](const auto &p){return p.source.shaft && p.source.id==mouth.shaft &&
            p.end>=s.sim_time_s-1.e-8 && p.groups[0].volume>0;};
        if (std::any_of(flight.packets.begin(),flight.packets.end(),has_jet)) continue;
        for (const auto &c:flight.columns) if (c.source.id==mouth.shaft && c.water.volume_m3>0 && c.area>0) {
            P cap;
            cap.thickness=float(c.water.volume_m3/c.area);
            cap.position=point(c.source.point-V{x,y,z}+V{0,cap.thickness,0});
            cap.normal={0,1,0};
            cap.velocity=point(c.source.velocity);
            for (size_t i=0;i<mouth.rim.size();++i) {
                const int a=mouth.rim[i],b=mouth.rim[(i+1)%mouth.rim.size()];
                const auto u=bed_point(surface.vertices[a]),v=bed_point(surface.vertices[b]);
                if (cross(vector(v.position)-vector(u.position),vector(cap.position)-vector(u.position)).y<0.)
                    outer.triangle(u,v,cap);
            }
        }
    }
    build_flight(s,flight,surface);
}

namespace {
using EmitterKey=std::pair<bool,uint64_t>;
struct Run {
    std::vector<const FlightPacket *> packets;
    double begin=0,end=0,mass=0,priority=0;
    const FlightSource &source() const {return packets.front()->source;}
};

struct Knot {
    V p,v;
    double age,weight,area,air,k,rate;
};

// 发射时段的后端和最前端均保留。雾和液滴只对同组的在途位置插值。
// 触地分批交割后，不把已经移交出去的长度重新画入下一帧。
std::vector<Knot> trajectory(const Run &run,int layer,double now,int segments) {
    std::vector<Knot> points;
    for (const auto *p:run.packets) {
        const auto &g=p->groups[layer];
        if (!(g.volume>0.)) continue;
        const double age=std::max(0.,now-p->begin);
        const double fraction=g.volume/p->water.volume_m3;
        const double span_s=p->end-p->begin;
        const double active=g.contact==ImpactKind::Air ? span_s : std::clamp(g.arrival+span_s-now,0.,span_s);
        const double rate=g.volume/std::max(1.e-9,active);
        if (points.empty()) {
            const double dt=std::min(age,p->end-p->begin);
            V pos=p->tail(now);
            V vel=p->source.velocity-V{0,9.81*std::max(0.,now-p->end),0};
            if (layer || g.contact!=ImpactKind::Air) {
                const double span=g.contact==ImpactKind::Air ? dt :
                    std::clamp(g.arrival+p->end-p->begin-now,0.,dt);
                pos=g.point-g.velocity*span;
                pos.y=std::clamp(pos.y,g.point.y,std::max(g.point.y,p->source.point.y));
                vel=g.velocity;
            }
            points.push_back({pos,vel,age-dt,fraction,p->area,p->alpha,p->k,rate});
        }
        points.push_back({g.point,g.velocity,age,fraction,p->area,p->alpha,p->k,rate});
    }
    if (points.size()<2 || points.back().age<=points.front().age) return {};
    std::vector<Knot> output;
    const double duration=points.back().age-points.front().age;
    size_t i=1;
    for (int row=0;row<=segments;++row) {
        const double u=double(row)/segments;
        const double t=points.front().age+duration*(layer ? u : u*(.24+.76*u));
        while (i+1<points.size() && points[i].age<t) ++i;
        const auto &a=points[i-1],&b=points[i];
        const double dt=b.age-a.age;
        const double f=dt>0 ? std::clamp((t-a.age)/dt,0.,1.) : 1.;
        auto mix=[&](double x,double y){return x+(y-x)*f;};
        auto pos=a.p+(b.p-a.p)*f;
        // 无阻段的重力弧矢修正，不能让短包插值越过任一实测前锋。
        if (!layer) pos.y=std::min(std::max(a.p.y,b.p.y),pos.y+4.905*dt*dt*f*(1.-f));
        output.push_back({pos,a.v+(b.v-a.v)*f,t,mix(a.weight,b.weight),mix(a.area,b.area),
                          mix(a.air,b.air),mix(a.k,b.k),mix(a.rate,b.rate)});
    }
    output.front()=points.front();output.back()=points.back();
    return output;
}

struct Lip {
    std::array<P,2> ends;
    P bank;
    bool attached=false;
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
        const V center=src.point-origin;
        const V bank=center-direction;
        auto &lip=lips[i];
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
std::vector<Lip> opening_profile(const WaterRenderFrame &out,const DynamicWaterSnapshot &s,
        const DynamicWaterMesh &surface,const Run &run) {
    const auto &src=run.source();
    if (src.shaft || run.end<s.sim_time_s-1.e-8 || run.begin>=0.) return {};
    const auto near=src.point-V{out.x,out.y,out.z};
    const auto forward=unit({src.velocity.x,0,src.velocity.z},{1,0,0});
    const V across{-forward.z,0,forward.x};
    std::vector<Lip> result;
    if (std::hypot(near.x-256.,near.z-256.)<=400.) {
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
        if (std::hypot(f.x-src.point.x,f.z-src.point.z)>.01 || f.lip.size()<2) continue;
        const auto vertex=[&](const StreamLipPoint &p) {
            P v;
            v.position=point(V{p.x-out.x,p.y-out.y,p.z-out.z});
            v.velocity=point(src.velocity);
            v.normal=point(unit({-p.slope*p.nx,1.,-p.slope*p.nz}));
            v.thickness=float(p.depth_m);v.across=float((vector(v.position)-near).dot(across));
            return v;
        };
        for (size_t i=1;i<f.lip.size();++i) {
            auto &l=result.emplace_back();
            l.ends={vertex(f.lip[i-1]),vertex(f.lip[i])};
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
    v.layer=WaterLayer::Core;
    return v;
}

void sheet(WaterRenderFrame &out,const Run &run,const Lip &lip,const std::vector<Knot> &path) {
    const auto &src=run.source();
    const V origin{out.x,out.y,out.z};
    const V tangent=vector(lip.ends[1].position)-vector(lip.ends[0].position);
    const V across=unit({tangent.x,0,tangent.z},{0,0,1});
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
            if (lip.attached || run.begin<0.) {
                if (!i && q.age<=1.e-8) {
                    v=p;v.layer=WaterLayer::Core;
                    if (lip.attached) out.joints.push_back({p,v});
                } else {
                    v.thickness=float(p.thickness+(v.thickness-p.thickness)*f);
                    v.alpha=float(p.alpha+(v.alpha-p.alpha)*f);
                    v.k=float(p.k+(v.k-p.k)*f);
                }
            }
        }
        if (i) quad(out.liquid,last[0],row[0],last[1],row[1]);
        last=row;
    }
}

// 浅孔用整条湿周的极角参数。向心速度由本孔的流量和垂向控制体给定。
// 每个横断面保持原来的环序，四角和直边共用同一个收缩函数。
void jet(WaterRenderFrame &out,const DynamicWaterMesh &surface,const DynamicWaterMesh::Mouth *mouth,
         const std::vector<Knot> &path,int sides) {
    const V origin{out.x,out.y,out.z};
    std::vector<P> rim;
    if (mouth) for (int v:mouth->rim) rim.push_back(bed_point(surface.vertices[v]));
    std::vector<P> previous(sides),row(sides);
    const V top=path.front().p-origin;
    double clearance=1.e20;
    for (const auto &p:rim) {
        const V v=vector(p.position)-top;
        clearance=std::min(clearance,std::hypot(v.x,v.z));
    }
    for (size_t i=0;i<path.size();++i) {
        const auto &q=path[i];
        const double radius=std::min(.9*clearance,std::sqrt(q.weight*q.area/pi));
        const V center=q.p-origin;
        const double down=std::max(0.,top.y-center.y);
        for (int j=0;j<sides;++j) {
            auto &v=row[j];
            v=liquid_point(q,origin,0);
            const double a=2.*pi*j/sides;
            V radial{std::cos(a),0,std::sin(a)};
            double r=radius;
            if (mouth) {
                const auto &p=rim[j];
                if (!i) {
                    v=p;v.layer=WaterLayer::Core;
                    out.joints.push_back({p,v});
                    continue;
                }
                const V from=vector(p.position)-top;
                const double length=std::hypot(from.x,from.z);
                radial=unit({from.x,0,from.z});
                const double h=std::max(.01,double(p.thickness));
                const double t=std::sqrt(down/(down+h));
                r=length+(radius-length)*t;
                // 只把床面以上的落差分配给入流段，末排严格落在真实水包前端。
                const double entry=std::max(1.e-9,std::min(h,path.front().p.y-path.back().p.y));
                v.position=point(center+radial*r+V{0,from.y*(1.-smooth(down/entry)),0});
                v.normal=point(unit(vector(p.normal)*(1.-t)-radial*t));
                v.thickness=float(h+(v.thickness/sides-h)*t);
            } else {
                v.position=point(center+radial*r);v.normal=point(radial);
            }
            v.across=float(a*r);
        }
        if (i) for (int j=0;j<sides;++j) {
            const int k=(j+1)%sides;
            if (mouth) quad(out.liquid,previous[j],previous[k],row[j],row[k]);
            else quad(out.liquid,previous[k],previous[j],row[k],row[j]);
        }
        row.swap(previous);
    }
}

void plume(WaterRenderFrame &out,const DynamicWaterSnapshot &s,const Run &run,int layer,
           const std::vector<Knot> &path,int slices) {
    auto &mesh=layer==1 ? out.liquid:out.mist;
    const V origin{out.x,out.y,out.z};
    const auto &src=run.source();
    const auto wind=s.macro.render_wind(path[path.size()/2].p);

    const double angle=std::atan2(src.velocity.z,src.velocity.x);
    for (int sheet=0;sheet<slices;++sheet) {
        const double a=angle+sheet*pi/slices;
        const V axis{-std::sin(a),0,std::cos(a)};
        std::array<P,2> previous;
        for (size_t i=0;i<path.size();++i) {
            const auto &q=path[i];
            const double speed=std::max(.01,q.v.norm());
            const double near_radius=src.width>0 ? src.width*.5 : std::sqrt(q.area/pi);
            const double age=std::sqrt(q.age);
            const double r=near_radius+(layer==1?.19:1.6)*age;
            // 质量流率除以实际扫过的体积流率。不可用全幕平均比例填满前锋。
            const double concentration=q.rate/(speed*pi*r*r);
            std::array<P,2> row;
            for (int side=0;side<2;++side) {
                auto &v=row[side];
                v.layer=layer==1 ? WaterLayer::Droplets:WaterLayer::Mist;
                v.weight=float(q.weight);
                v.across=side?1.f:-1.f;
                v.position=point(q.p-origin+axis*(double(v.across)*r));
                v.velocity=point(q.v);v.normal=point(unit(cross(axis,q.v)));
                v.thickness=float(r);
                v.density=float(concentration/slices);
                v.k=float(wind.x);v.alpha=float(wind.z);
                v.age=float(q.age);
            }
            if (i) quad(mesh,previous[0],row[0],previous[1],row[1]);
            previous=row;
        }
    }
    if (layer==2) {
        const auto &q=path[path.size()/2];
        out.contacts.push_back({q.p,2.*std::sqrt(q.age)+.5*src.width,std::min(1.,q.rate)});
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
            b=a;b.age=1;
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
        sources[{p.source.shaft,p.source.id}].push_back(&p);
        for (int k=0;k<3;++k) mass[k]+=p.groups[k].volume;
    }
    std::vector<Run> runs;
    for (auto &[key,packets]:sources) {
        std::sort(packets.begin(),packets.end(),[](auto a,auto b){return a->end>b->end;});
        Run *run=nullptr;
        for (auto p:packets) {
            if (!run || p->end<run->begin-1.e-8) {
                run=&runs.emplace_back();
                run->end=p->end;
            }
            run->packets.push_back(p);
            run->begin=p->begin;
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
    for (size_t i=0;i<runs.size();++i) {
        const auto &r=runs[i];
        const auto &src=r.source();
        const DynamicWaterMesh::Mouth *mouth=nullptr;
        if (src.shaft && r.end>=s.sim_time_s-1.e-8) for (const auto &p:surface.mouths)
            if (p.shaft==src.id) mouth=&p;
        auto profile=opening_profile(*this,s,surface,r);
        const bool tube=src.shaft || !src.width;
        const int sides=mouth ? int(mouth->rim.size()) : tube ? 12 : std::max(1,int(profile.size()));
        const int remaining=fall_limit-liquid.triangles();
        const int visible=std::clamp(int(runs.size()-i),1,48);
        const int rows_min=mouth ? 12 : !profile.empty() && profile.front().attached ? 10 : 4;
        const int allocation=std::min(remaining,std::max(remaining/visible,(2*sides+2)*rows_min));
        const int rows=std::min(48,allocation/(2*sides+2));
        if (rows>0) {
            const auto path=trajectory(r,0,s.sim_time_s,rows);
            if (!path.empty()) {
                if (tube) jet(*this,surface,mouth,path,sides);
                else if (!profile.empty()) for (const auto &l:profile) sheet(*this,r,l,path);
                else sheet(*this,r,lips[i],path);
            }
            const int drops=std::min({24,rows,(fall_limit-liquid.triangles())/2});
            if (drops>0) {
                const auto spray=trajectory(r,1,s.sim_time_s,drops);
                if (!spray.empty()) plume(*this,s,r,1,spray,1);
            }
        }
        const int mist_rows=std::min(32,(mist_limit-mist.triangles())/(6*visible));
        if (mist_rows>0) {
            const auto fog=trajectory(r,2,s.sim_time_s,mist_rows);
            if (!fog.empty()) plume(*this,s,r,2,fog,3);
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

void WaterUpload::pack(const WaterTriangles &mesh,int capacity) {
    const int used=int(mesh.points.size());
    count=capacity>0 ? capacity*3 : used;
    if (used>count || count>65535) throw std::length_error("water surface exceeds index capacity");
    vertices.resize(size_t(count)*20);
    attributes.resize(size_t(count)*attribute_size);
    // 固定索引槽的空闲区没有光学贡献。复用首个有效三角形的陆侧坐标，
    // 不把保留容量放在世界零点，也不让零长度法线进入八面体编码。
    if (count>used) {
        std::memset(attributes.data()+attribute_size*used,0,attribute_size*(count-used));
        const uint16_t up[]={32767,65535,65535,49151};
        for (int i=used;i<count;++i) {
            const F3 pos=used ? mesh.points[i%3].position : F3{float(i%3==1),0,float(i%3==2)};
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
        const float values[]={p.across,p.age,p.k,p.velocity[1],
            p.velocity[0],p.velocity[2],-p.alpha,p.thickness,
            float(p.layer),p.weight,p.density,1.f};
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
