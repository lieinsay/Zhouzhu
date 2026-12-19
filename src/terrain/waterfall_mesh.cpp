#include "waterfall_mesh.h"
#include "dynamic_water_runtime.h"
#include "island_body_view.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>

namespace swe {
namespace {
constexpr double cell_spill_threshold=.08; // m³/s，单 2 m 外排面最小流量，过滤干岸细流
constexpr double spill_threshold=.20; // m³/s，连续湿格合并后的起挂门槛
constexpr int liquid_budget=5500, mist_budget=1600;
constexpr double pi=3.141592653589793;
constexpr double gravity=9.81;

double intensity(double flow,double reference) {
    return flow<=0 ? 0. : std::log1p(flow/std::max(spill_threshold,reference))/std::log(2.);
}
double distance2(const Waterfall &a,double x,double z) {
    return (a.x-x)*(a.x-x)+(a.z-z)*(a.z-z);
}
double cliff_drop_from_body(const skyisle::island::IslandBody3D &body,double x,double z,
                            double nx,double nz,double y,double width,bool natural) {
    const auto sf_lip=body.sample_surface(x,z);
    const auto sf_in=body.sample_surface(x-2.*nx,z-2.*nz);
    double bottom=1.e18;
    if (sf_lip.land) bottom=std::min(bottom,sf_lip.bottom_y);
    if (sf_in.land) bottom=std::min(bottom,sf_in.bottom_y);
    if (bottom>1.e17) return 0.;
    const double cliff_h=std::max(0.,y-bottom);
    if (cliff_h<=10.) return 0.;
    const double tail=natural ? std::clamp(24.+1.2*width,24.,56.) : 20.;
    return std::clamp(cliff_h+tail,natural ? 80. : 50.,620.);
}

double fall_height(const Waterfall &f) {
    return f.drop>0. ? f.drop : 120.+std::min(120.,4.*f.width);
}

double liquid_fraction(const Waterfall &f) {
    if (f.drop<25.) return 1.;
    const double scale=65.+32.*std::sqrt(std::max(0.,f.flow));
    return .38+.47*scale/(scale+f.drop-25.);
}

double exit_speed(const Waterfall &f) {
    if (f.speed>0) return f.speed;
    const double q=std::max(f.flow,f.reference)/std::max(1.,f.width);
    return std::clamp(std::cbrt(gravity*q),.5,4.5);
}

void normalize(double &x,double &z) {
    const double len=std::hypot(x,z);
    if (len>1.e-9) { x/=len; z/=len; }
    else { x=1.; z=0.; }
}

double distance(const StreamLipPoint &a,const StreamLipPoint &b) {
    return std::hypot(a.x-b.x,a.z-b.z);
}

// 先由湿格心平伸到岩唇外，短圆弧翻到 45° 后按弧尾切速抛出。
// 过唇段仍贴床，下落时间从圆弧起点算，双壳、落点、雾帘共用轨迹。
struct Trajectory {
    struct Sample { double out,down,pn,py,speed,time; };
    double height,v0,bridge_out,bridge_drop,radius,arc_drop,arc_out,arc_time,vx,vy,drag,duration;
    static constexpr double diagonal=.7071067811865475;

    Trajectory(const Waterfall &f,const StreamLipPoint &p) {
        height=fall_height(f);
        v0=p.speed_m_s>0 ? p.speed_m_s : exit_speed(f);
        const bool vertical=f.kind==StreamKind::CircularJet && !f.nx && !f.nz;
        double reach=f.max_reach_m>0 ? f.max_reach_m : 1.e9;
        if (p.max_reach_m>0) reach=std::min(reach,p.max_reach_m);
        const bool fine=f.measured && !f.lip.empty() && f.kind!=StreamKind::CircularJet;
        bridge_out=fine ? 1.15 : (!f.measured && f.kind==StreamKind::CliffMouth ? .30 : 0.);
        bridge_out=std::min(bridge_out,std::max(0.,reach*.45));
        bridge_drop=std::min({.04,bridge_out*.14,height*.10});
        // 在剩余抛距内同时容纳圆弧、外壳半厚和水平惯性。厚度上限与 section 一致。
        const double remaining=reach-bridge_out;
        radius=vertical ? 0. : std::min({.85,(height-bridge_drop)*.6,remaining*.55});
        const double half=f.kind==StreamKind::CircularJet ? 0. : .5*std::min(p.depth_m,1.9*radius);
        arc_drop=radius*(1.-diagonal);
        arc_out=radius*diagonal;
        vx=vertical ? 0. : std::sqrt(.5*v0*v0+gravity*arc_drop);
        vy=vertical ? v0 : vx;
        arc_time=.5*pi*radius/(v0+std::hypot(vx,vy));
        drag=vertical ? .8 : std::min(.8,(remaining-half-arc_out)/vx);
        duration=(std::sqrt(vy*vy+2.*gravity*(height-bridge_drop-arc_drop))-vy)/gravity;
    }

    Sample at(double down) const {
        if (down<bridge_drop) return {bridge_out*down/bridge_drop,down,0.,1.,v0,0.};
        const double fall=down-bridge_drop;
        if (fall<arc_drop) {
            const double py=1.-fall/radius,pn=std::sqrt(std::max(0.,1.-py*py));
            const double time=arc_time*(std::asin(pn)/(.25*pi));
            return {bridge_out+radius*pn,down,pn,py,std::sqrt(v0*v0+2.*gravity*fall),time};
        }
        const double dy=std::sqrt(vy*vy+2.*gravity*(fall-arc_drop));
        const double t=(dy-vy)/gravity, dx=vx*std::exp(-t/drag);
        const double v=std::hypot(dx,dy);
        return {bridge_out+arc_out+(vx-dx)*drag,down,dy/v,dx/v,v,arc_time+t};
    }

    Sample row(int i,int rows) const {
        // 最低两段预算只保留贴床首行、桥端和末行，不能再挤入一个圆弧采样。
        if (i==rows) return at(height);
        if (bridge_out>0.) {
            if (!i) return at(0.);
            --i;
            --rows;
        }
        const int arc_rows=radius>0 ? (rows>=6 ? 2 : 1) : 0;
        if (i<arc_rows) return at(bridge_drop+radius*(1.-std::cos(.25*pi*i/arc_rows)));
        const double t=duration*(i-arc_rows)/(rows-arc_rows);
        return at(bridge_drop+arc_drop+vy*t+.5*gravity*t*t);
    }
};

void summarize(Waterfall &f) {
    if (f.flux.flow_m3s!=f.flow) f.flux=sim::WaterFlux::from_flow(f.flow);
    f.liquid_end_frac=liquid_fraction(f);
    if (f.kind!=StreamKind::CliffMouth && f.kind!=StreamKind::RimSpill) return;
    if (f.landing.kind!=LandingKind::Pending && f.landing.kind!=LandingKind::CloudSea) return;
    auto p=f.lip.empty() ? StreamLipPoint{f.x,f.z,f.y,f.nx,f.nz} : f.lip[f.lip.size()/2];
    normalize(p.nx,p.nz);
    const auto end=Trajectory(f,p).at(fall_height(f));
    f.landing={LandingKind::CloudSea,p.x+end.out*p.nx,p.y-end.down,p.z+end.out*p.nz};
}
} // namespace

void WaterfallFlow::add_island(const IslandBodySnapshot &snapshot) {
    if (!snapshot.body) return;
    const auto &body=*snapshot.body;
    const auto coast=[&](double x,double z) {return body.sample_hydraulic_surface(x,z).coast_dist_m;};
    for (const auto &r:body.reaches) {
        const auto &s=r.stations;
        if (!r.exits_island() || s.size()<2 || size_t(r.id)>=snapshot.water.reach_flow_m3s.size() ||
                size_t(r.id)>=snapshot.water.reach_stage_m.size()) continue;
        const auto &q=snapshot.water.reach_flow_m3s[r.id],&h=snapshot.water.reach_stage_m[r.id];
        if (q.size()!=s.size() || h.size()!=s.size()) continue;
        size_t j=s.size()-1;
        while (j && coast(s[j].x,s[j].z)<=0) --j;
        const auto &a=s[j];
        if (coast(a.x,a.z)<=0) continue;
        const bool extended=j+1<s.size();
        const auto &b=extended ? s[j+1] : a;
        // 老包端盖仍在岛内。沿岸或背岸的末站取切向与岸外法向的角平分线，
        // 以免穿过岬角后在另一片流域挂帘。不改写原档地形、水位或出流。
        double dx=extended ? b.x-a.x : a.tx,dz=extended ? b.z-a.z : a.tz;
        double lo=0,hi=1;
        if (!extended) {
            const double scale=std::max(1.e-6,std::hypot(dx,dz));
            dx/=scale; dz/=scale;
            const double gx=coast(a.x-1,a.z)-coast(a.x+1,a.z);
            const double gz=coast(a.x,a.z-1)-coast(a.x,a.z+1);
            const double normal=std::hypot(gx,gz);
            if (normal>1.e-6 && dx*gx+dz*gz<.65*normal) {
                dx+=gx/normal;
                dz+=gz/normal;
                const double length=std::hypot(dx,dz);
                if (length<1.) {dx=gx/normal;dz=gz/normal;}
                else {dx/=length;dz/=length;}
            }
            hi=0;
            while (hi<4.*body.spacing_m && coast(a.x+hi*dx,a.z+hi*dz)>0) hi+=4.;
            if (coast(a.x+hi*dx,a.z+hi*dz)>0) continue;
        }
        for (int k=0;k<18;++k) {
            const double mid=(lo+hi)*.5;
            if (coast(a.x+mid*dx,a.z+mid*dz)>0) lo=mid; else hi=mid;
        }
        double x=a.x+lo*dx,z=a.z+lo*dz;
        const double raw_nx=coast(x-1,z)-coast(x+1,z),raw_nz=coast(x,z-1)-coast(x,z+1);
        const double len=std::hypot(raw_nx,raw_nz);
        if (len<1.e-6) continue;
        const double nx=raw_nx/len,nz=raw_nz/len;
        const double tx=-nz,tz=nx;
        const double bankfull=a.w_bf_m+lo*(b.w_bf_m-a.w_bf_m);
        const double flow=extended ? q[j]+lo*(q[j+1]-q[j]) : q[j];
        if (!(flow>0 && bankfull>0)) continue;
        const double stage=extended ? h[j]+lo*(h[j+1]-h[j]) : h[j];

        // 沿河口内侧 2 m 扫描真实过水宽度，避免枯/中水期按满岸宽伸到两侧干滩。
        double width=bankfull;
        double y=std::max(stage,body.sample_hydraulic_surface(x,z).ground_y);
        double speed=0.;
        const double half_scan=.5*bankfull;
        const int steps=std::clamp(int(std::ceil(bankfull/.5)),4,80);
        const double step_m=bankfull/steps;
        int best_lo=-1,best_hi=-1,cur_lo=-1;
        double best_dist=1.e18,wet_area=0.,wet_stage=-1.e18;
        std::vector<double> scan_depth(steps+1,0.),scan_stage(steps+1,-1.e18);
        for (int i=0;i<=steps;++i) {
            const double s_off=-half_scan+i*step_m;
            const double px=x-2.*nx+s_off*tx,pz=z-2.*nz+s_off*tz;
            const auto hsf=body.sample_hydraulic_surface(px,pz);
            const auto wr=island_body_water_at(snapshot,px,pz,hsf,hsf.ground_y);
            if (wr.has_source && wr.depth>.02) {
                scan_depth[i]=wr.depth;
                scan_stage[i]=wr.stage;
                if (cur_lo<0) cur_lo=i;
            } else if (cur_lo>=0) {
                const double mid_s=-half_scan+.5*(cur_lo+i-1)*step_m;
                if (std::abs(mid_s)<best_dist) {best_dist=std::abs(mid_s);best_lo=cur_lo;best_hi=i-1;}
                cur_lo=-1;
            }
        }
        if (cur_lo>=0) {
            const double mid_s=-half_scan+.5*(cur_lo+steps)*step_m;
            if (std::abs(mid_s)<best_dist) {best_lo=cur_lo;best_hi=steps;}
        }
        Waterfall f;
        if (best_lo>=0) {
            for (int i=best_lo;i<=best_hi;++i) {
                wet_area+=scan_depth[i]*step_m;
                wet_stage=std::max(wet_stage,scan_stage[i]);
            }
            const double s_lo=-half_scan+best_lo*step_m,s_hi=-half_scan+best_hi*step_m;
            width=std::clamp((s_hi-s_lo)+step_m,std::min(bankfull,1.8),bankfull);
            if (wet_area>.2) speed=std::clamp(flow/wet_area,.5,6.5);
            // 沿岸法线逐列找离原断面最近的岸距零点，保留内侧实测水柱。
            const auto on_coast=[&](double offset,double &px,double &pz) {
                const double sx=x+offset*tx,sz=z+offset*tz;
                double l=-2.,h=2.;
                while (l>-24 && coast(sx+l*nx,sz+l*nz)<=0) l-=2.;
                while (h<24 && coast(sx+h*nx,sz+h*nz)>0) h+=2.;
                if (coast(sx+l*nx,sz+l*nz)<=0 || coast(sx+h*nx,sz+h*nz)>0) return false;
                for (int k=0;k<19;++k) {
                    const double m=.5*(l+h);
                    if (coast(sx+m*nx,sz+m*nz)>0) l=m; else h=m;
                }
                px=sx+l*nx; pz=sz+l*nz;
                return true;
            };
            const int count=std::clamp(best_hi-best_lo+1,4,16);
            for (int c=0;c<count;++c) {
                const double u=double(c)/(count-1);
                const double offset=best_lo==best_hi ? s_lo+(u-.5)*step_m : s_lo+u*(s_hi-s_lo);
                StreamLipPoint p;
                if (!on_coast(offset,p.x,p.z)) continue;
                p.nx=coast(p.x-1,p.z)-coast(p.x+1,p.z);
                p.nz=coast(p.x,p.z-1)-coast(p.x,p.z+1);
                if (p.nx*nx+p.nz*nz<=0) { p.nx=nx; p.nz=nz; }
                normalize(p.nx,p.nz);
                const double t=best_lo+u*(best_hi-best_lo);
                const int a0=int(t),a1=std::min(a0+1,best_hi);
                p.y=scan_stage[a0]+(t-a0)*(scan_stage[a1]-scan_stage[a0]);
                p.depth_m=scan_depth[a0]+(t-a0)*(scan_depth[a1]-scan_depth[a0]);
                p.speed_m_s=speed;
                f.lip.push_back(p);
            }
            if (f.lip.size()>2) f.lip.front().depth_m=f.lip.back().depth_m=0.;
            const double mid_s=.5*(s_lo+s_hi);
            if (std::abs(mid_s)<.4*bankfull) on_coast(mid_s,x,z);
            y=std::max(wet_stage,body.sample_hydraulic_surface(x,z).ground_y);
        }
        f.island=snapshot.island; f.reach=r.id;
        f.x=x; f.z=z; f.y=y; f.nx=nx; f.nz=nz;
        f.width=width; f.reference=a.q_mean_m3s;
        f.flow=flow; f.strength=intensity(flow,f.reference); f.speed=speed;
        f.drop=cliff_drop_from_body(body,x,z,nx,nz,y,width,true);
        summarize(f);
        falls.push_back(std::move(f));
    }
}

namespace {
using Corner=std::pair<int64_t,int64_t>;

struct Face {
    Corner start,end;
    StreamLipPoint p;
    double flow;
    int next=-1,previous=-1;
    bool visited=false;
};

// 在同一角点内先配水位差最小、转角最小的一对。每条边至多一个前驱和一个后继。
struct Junction {
    std::vector<int> incoming,outgoing;
    void link(std::vector<Face> &faces) const {
        for (;;) {
            double best=2.5,alignment=-2.;
            int a=-1,b=-1;
            for (int i:incoming) for (int j:outgoing) {
                if (faces[i].next>=0 || faces[j].previous>=0) continue;
                const auto &p=faces[i].p,&q=faces[j].p;
                const double dy=std::abs(p.y-q.y),dot=p.nx*q.nx+p.nz*q.nz;
                if (dy<best || (dy==best && dot>alignment)) {
                    best=dy; alignment=dot; a=i; b=j;
                }
            }
            if (a<0) break;
            faces[a].next=b;
            faces[b].previous=a;
        }
    }
};

// 从湿格心精确步进到下一条网格线。对角命中时同时跨两轴，不跳过窄洞对壁。
double wall_clearance(const DynamicWaterSnapshot &s,const StreamLipPoint &p,double drop) {
    const double dx=p.nx ? s.grid.cell_m/std::abs(p.nx) : 1.e30;
    const double dz=p.nz ? s.grid.cell_m/std::abs(p.nz) : 1.e30;
    double tx=.5*dx,tz=.5*dz;
    while (std::min(tx,tz)<=24.) {
        const double t=std::min(tx,tz);
        const int k=s.index_at(p.x+p.nx*(t+1.e-6),p.z+p.nz*(t+1.e-6));
        if (k<0) break;
        if (s.land[k] && s.bed_y[k]>p.y-drop)
            return std::max(.05,t-.5*p.depth_m-.05);
        if (tx<=t+1.e-6) tx+=dx;
        if (tz<=t+1.e-6) tz+=dz;
    }
    return 0.;
}

void smooth_lip(Waterfall &f,const DynamicWaterSnapshot &s) {
    const auto original=f.lip;
    const size_t n=original.size();
    for (size_t i=0;i<n;++i) {
        const auto &a=original[i ? i-1 : f.closed_loop ? n-1 : 0];
        const auto &b=original[i];
        const auto &c=original[i+1<n ? i+1 : f.closed_loop ? 0 : n-1];
        auto &p=f.lip[i];
        const double nx=a.nx+2.*b.nx+c.nx,nz=a.nz+2.*b.nz+c.nz;
        if (nx*b.nx+nz*b.nz>1.e-6) {
            p.nx=nx; p.nz=nz;
            normalize(p.nx,p.nz);
        }
        p.max_reach_m=wall_clearance(s,p,fall_height(f));
    }
    // 内拐角的两股水可能先于对壁相交。按两列间连线上的剩余间隙约束外壳。
    for (size_t i=1;i<n+size_t(f.closed_loop);++i) {
        auto &a=f.lip[i-1],&b=f.lip[i%n];
        const double d=distance(a,b);
        if (d<1.e-6) continue;
        const double dx=(b.x-a.x)/d,dz=(b.z-a.z)/d;
        const double closing=(a.nx-b.nx)*dx+(a.nz-b.nz)*dz;
        if (closing<=.01) continue;
        for (auto *p:{&a,&b}) {
            const double limit=std::max(.05,.85*d/closing-.5*p->depth_m);
            if (!p->max_reach_m || p->max_reach_m>limit) p->max_reach_m=limit;
        }
    }
}

Waterfall trace(std::vector<Face> &faces,int head,const DynamicWaterSnapshot *fine,
                const skyisle::island::IslandBody3D *body) {
    Waterfall f;
    f.kind=StreamKind::RimSpill;
    f.measured=true;
    f.reference=spill_threshold;
    int count=0;
    // 开链先从无前驱处走，剩下的分量必为环。
    for (int i=head;i>=0 && !faces[i].visited;i=faces[i].next) {
        auto &edge=faces[i];
        const auto &p=edge.p;
        f.x+=p.x; f.z+=p.z; f.nx+=p.nx; f.nz+=p.nz;
        f.flow+=edge.flow; f.y+=edge.flow*p.y; f.speed+=edge.flow*p.speed_m_s;
        ++count;
        if (!f.lip.empty() && !distance(f.lip.back(),p)) {
            auto &last=f.lip.back();
            last.nx+=p.nx; last.nz+=p.nz;
            last.speed_m_s=std::hypot(last.speed_m_s,p.speed_m_s);
        } else f.lip.push_back(p);
        edge.visited=true;
        f.closed_loop=edge.next==head;
    }
    if (f.closed_loop && f.lip.size()>1 && !distance(f.lip.front(),f.lip.back())) {
        auto &p=f.lip.front();
        p.nx+=f.lip.back().nx; p.nz+=f.lip.back().nz;
        p.speed_m_s=std::hypot(p.speed_m_s,f.lip.back().speed_m_s);
        f.lip.pop_back();
    }
    f.x/=count; f.z/=count;
    f.y/=f.flow; f.speed/=f.flow;
    f.width=2.*count;
    for (auto &p:f.lip) normalize(p.nx,p.nz);
    const auto &mid=f.lip[f.lip.size()/2];
    if (!f.nx && !f.nz) { f.nx=mid.nx; f.nz=mid.nz; }
    normalize(f.nx,f.nz);
    if (body) f.drop=cliff_drop_from_body(*body,mid.x,mid.z,mid.nx,mid.nz,mid.y,f.width,false);
    if (fine) smooth_lip(f,*fine);
    else {
        f.lip.clear(); // 无细窗仍用外排面中点、标量宽度
        f.closed_loop=false;
    }
    return f;
}

std::vector<Waterfall> chains(std::vector<Face> &edges,const DynamicWaterSnapshot *fine,
                              const skyisle::island::IslandBody3D *body) {
    std::sort(edges.begin(),edges.end(),[](const Face &a,const Face &b) {
        return std::tie(a.start,a.end)<std::tie(b.start,b.end);
    });
    std::map<Corner,Junction> graph;
    for (int i=0;i<int(edges.size());++i) {
        graph[edges[i].start].outgoing.push_back(i);
        graph[edges[i].end].incoming.push_back(i);
    }
    for (const auto &entry:graph) entry.second.link(edges);
    std::vector<Waterfall> runs;
    for (bool cycles:{false,true}) for (int i=0;i<int(edges.size());++i)
        if (!edges[i].visited && (cycles || edges[i].previous<0))
            runs.push_back(trace(edges,i,fine,body));
    return runs;
}

bool same_lip(const Waterfall &a,const Waterfall &b,double stage_tolerance,double depth_tolerance) {
    if (a.closed_loop!=b.closed_loop || a.lip.size()!=b.lip.size()) return false;
    for (size_t i=0;i<a.lip.size();++i) {
        const auto &p=a.lip[i],&q=b.lip[i];
        if (p.x!=q.x || p.z!=q.z || p.nx!=q.nx || p.nz!=q.nz ||
                std::abs(p.y-q.y)>stage_tolerance || std::abs(p.depth_m-q.depth_m)>depth_tolerance ||
                std::abs(p.speed_m_s-q.speed_m_s)>.35 || (p.max_reach_m>0)!=(q.max_reach_m>0) ||
                std::abs(p.max_reach_m-q.max_reach_m)>depth_tolerance) return false;
    }
    return true;
}

bool same_geometry(const Waterfall &a,const Waterfall &b) {
    return a.reach==b.reach && a.kind==b.kind && a.radius_m==b.radius_m &&
        std::abs(a.x-b.x)<=1.e-4 && std::abs(a.z-b.z)<=1.e-4 && std::abs(a.y-b.y)<=1.e-4 &&
        a.nx==b.nx && a.nz==b.nz && std::abs(a.width-b.width)<=1.e-4 &&
        std::abs(a.drop-b.drop)<=1.e-4 && a.max_reach_m==b.max_reach_m &&
        std::abs(a.speed-b.speed)<=.35 && same_lip(a,b,1.e-4,1.e-4);
}

// 相对上一次实际建网的水位计算 lift，避免小变化累积漂移。
void refresh(Waterfall &f,Waterfall &&run,double blend) {
    f.flow=run.flow;
    if (same_lip(f,run,.12,.12) && std::abs(f.y-run.y)<=.12 &&
            (f.reach>=0 || (f.x==run.x && f.z==run.z && f.width==run.width))) {
        f.lift+=blend*(run.y-f.y-f.lift);
        return;
    }
    if (f.reach<0) {
        f.x=run.x; f.z=run.z; f.nx=run.nx; f.nz=run.nz; f.width=run.width;
        f.drop=run.drop;
    }
    f.lip=std::move(run.lip);
    f.closed_loop=run.closed_loop;
    f.speed=run.speed; f.y=run.y; f.lift=0.;
}

// 新增或撤掉一段格边后，用仍在外排的公共湿格延续计时，不能按拐角平滑后的法线找旧口。
bool overlaps(const Waterfall &a,const Waterfall &b) {
    if (a.island!=b.island || a.reach>=0 || std::abs(a.y-b.y)>2.5) return false;
    if (!a.lip.empty() && !b.lip.empty()) {
        const auto &small=a.lip.size()<b.lip.size() ? a.lip : b.lip;
        const auto &large=a.lip.size()<b.lip.size() ? b.lip : a.lip;
        const auto &p=small[small.size()/2];
        return std::any_of(large.begin(),large.end(),[&](const auto &q){return p.x==q.x && p.z==q.z;});
    }
    return a.nx==b.nx && a.nz==b.nz && std::abs((a.x-b.x)*a.nx+(a.z-b.z)*a.nz)<=1.5 &&
           std::abs((a.z-b.z)*a.nx-(a.x-b.x)*a.nz)<=.5*(a.width+b.width);
}
} // namespace

void WaterfallFlow::retain_outlets(const std::vector<RimOutlet> &outlets) {
    // 改地不推进时钟。只撤掉已封闭或改高的溢口，保留未触及水幕及其挂帘计时。
    const auto closed=[&](const Waterfall &f) {
        if (f.reach>=0) return false;
        return std::none_of(outlets.begin(),outlets.end(),[&](const RimOutlet &o) {
            if (!f.lip.empty()) return std::any_of(f.lip.begin(),f.lip.end(),[&](const auto &p) {
                return p.x==o.x-o.nx && p.z==o.z-o.nz && p.nx*o.nx+p.nz*o.nz>0 &&
                       std::abs(o.sill_m-p.y)<=4.5;
            });
            const double dx=o.x-f.x,dz=o.z-f.z;
            return o.nx==f.nx && o.nz==f.nz && std::abs(dx*f.nx+dz*f.nz)<=1.1 &&
                std::abs(dz*f.nx-dx*f.nz)<=.5*f.width+1.5 && std::abs(o.sill_m-f.y)<=4.5;
        });
    };
    falls.erase(std::remove_if(falls.begin(),falls.end(),closed),falls.end());
    spills.erase(std::remove_if(spills.begin(),spills.end(),[&](const Spill &s){return closed(s.fall);}),spills.end());
}

void WaterfallFlow::update(int island,const std::vector<RimOutlet> &outlets,
                           double time,const DynamicWaterSnapshot *fine,
                           const skyisle::island::IslandBody3D *body) {
    const double dt=std::max(0.,time-last_s);
    const bool rewind=time<last_s;
    last_s=time;
    // 由同一接受步的孔口解直接发布射流，不再把同一笔通量挂到孔壁。
    const auto covered=[&](double x,double z) {
        if (fine) for (const auto &s:fine->drain_shafts) if (s.regime!=DrainRegime::FreeFallShaft)
            for (const auto &p:s.wet_rim)
                if ((p.x+p.nx==x && p.z+p.nz==z) || (p.x==x && p.z==z)) return true;
        return false;
    };
    const auto obsolete=[&](const Waterfall &f) {
        if (f.island!=island) return false;
        return f.shaft_jet || (f.kind==StreamKind::RimSpill && std::any_of(f.lip.begin(),f.lip.end(),
            [&](const auto &p){return covered(p.x,p.z);}));
    };
    falls.erase(std::remove_if(falls.begin(),falls.end(),obsolete),falls.end());
    spills.erase(std::remove_if(spills.begin(),spills.end(),[&](const auto &s){return obsolete(s.fall);}),spills.end());
    const auto jets=[&]() {
        if (!fine) return;
        for (const auto &s:fine->drain_shafts) {
            if (s.regime==DrainRegime::FreeFallShaft || !(s.flow_m3s>0.)) continue;
            Waterfall f;
            f.kind=StreamKind::CircularJet;
            f.island=island; f.measured=f.shaft_jet=true; f.shaft_id=s.id;
            f.x=s.x; f.z=s.z; f.y=s.bed_y;
            f.radius_m=s.jet_radius_m; f.width=2.*f.radius_m; f.speed=s.jet_speed_m_s;
            f.flow=f.reference=s.flow_m3s; f.strength=intensity(f.flow,f.reference);
            if (body) f.drop=cliff_drop_from_body(*body,f.x,f.z,0.,0.,f.y,f.width,false);
            f.landing={LandingKind::CloudSea,f.x,f.y-fall_height(f),f.z};
            summarize(f);
            falls.push_back(std::move(f));
        }
    };
    if (!rewind && dt==0) {jets();return;}
    if (rewind) spills.clear();
    const double blend=rewind ? 1. : -std::expm1(-dt/.35);
    for (auto &f:falls) if (f.island==island) {
        if (rewind && f.reach>=0) f.measured=false;
        if (fine && fine->audit.steps && fine->index_at(f.x,f.z)>=0) f.measured=true;
        if (f.measured || f.reach<0) f.flow=0.;
    }
    for (auto &s:spills) s.fall.flow=0.;

    // 分天然口认领，未认领的精细边和窗外标量边分别合链。
    constexpr int outside=-2,unclaimed=-1;
    std::map<int,std::vector<Face>> groups;
    for (const auto &o:outlets) {
        if (!(o.flow_m3s>0.) || !std::isfinite(o.flow_m3s)) continue;
        if (covered(o.x,o.z)) continue;
        int owner=unclaimed;
        double best=1.e30;
        for (int i=0;i<int(falls.size());++i) {
            const auto &f=falls[i];
            if (f.island!=island || f.reach<0 || o.nx*f.nx+o.nz*f.nz<-.2) continue;
            const double d=distance2(f,o.x,o.z),r=std::max(4.,f.width*.65+2.);
            if (d<=r*r && d<best) { owner=i; best=d; }
        }
        const int k=fine ? fine->index_at(o.x-o.nx,o.z-o.nz) : -1;
        const bool directed=std::abs(o.nx)+std::abs(o.nz)==1;
        if (k>=0 && (!directed || !fine->land[k] || fine->depth_m[k]<.02)) continue;
        if (owner>=0) {
            auto &f=falls[owner];
            if (!f.measured) { f.measured=true; f.flow=0.; }
            f.flow+=o.flow_m3s;
            if (k<0 || !directed) continue;
        } else if (!directed || (k<0 && o.flow_m3s<cell_spill_threshold)) continue;
        StreamLipPoint p{o.x,o.z,o.sill_m,double(o.nx),double(o.nz)};
        if (k>=0) {
            const auto &g=fine->grid;
            p.x=g.west_m+(k%g.columns+.5)*g.cell_m;
            p.z=g.north_m+(k/g.columns+.5)*g.cell_m;
            p.depth_m=fine->depth_m[k];
            p.y=fine->bed_y[k]+p.depth_m;
            if (size_t(k)<fine->vx_m_s.size() && size_t(k)<fine->vz_m_s.size())
                p.speed_m_s=std::max(0.,fine->vx_m_s[k]*p.nx+fine->vz_m_s[k]*p.nz);
        }
        // (tx,tz)=(-nz,nx)，每条边从面心减一米切向到面心加一米切向。
        const auto x=std::llround(k<0 ? o.x : o.x-fine->grid.west_m);
        const auto z=std::llround(k<0 ? o.z : o.z-fine->grid.north_m);
        groups[k<0 ? outside : owner].push_back({{x+o.nz,z-o.nx},{x-o.nz,z+o.nx},p,o.flow_m3s});
    }

    for (auto it=coast_profiles.begin();it!=coast_profiles.end();) {
        const auto f=std::find_if(falls.begin(),falls.end(),[&](const Waterfall &v) {
            return v.island==it->island && v.reach==it->reach;
        });
        if (f==falls.end()) { it=coast_profiles.erase(it); continue; }
        if (it->island!=island || groups.count(int(f-falls.begin())) || (fine && fine->index_at(f->x,f->z)>=0)) {
            ++it;
            continue;
        }
        f->lip=std::move(it->lip);
        f->y=it->y; f->speed=it->speed; f->closed_loop=it->closed_loop; f->lift=0.;
        it=coast_profiles.erase(it);
    }

    const auto spill=[&](Waterfall &run) {
        if (run.flow<spill_threshold) return;
        run.island=island;
        for (auto &f:falls) if (!f.flow && overlaps(f,run)) {
            refresh(f,std::move(run),blend);
            return;
        }
        for (auto &s:spills) if (!s.fall.flow && overlaps(s.fall,run)) {
            s.fall=std::move(run);
            return;
        }
        if (spills.size()<size_t(liquid_budget/8)) spills.push_back({std::move(run)});
    };
    for (auto &[owner,edges]:groups) {
        auto runs=chains(edges,owner==outside ? nullptr : fine,body);
        if (owner>=0) {
            // 同一天然口若被干格分开，只用主支继承原河段号。余支单独挂帘，不能跨空补面或重复计流。
            const auto main=std::max_element(runs.begin(),runs.end(),[](const auto &a,const auto &b) {
                return a.flow<b.flow;
            });
            auto &f=falls[owner];
            if (std::none_of(coast_profiles.begin(),coast_profiles.end(),[&](const Waterfall &v) {
                return v.island==island && v.reach==f.reach;
            })) coast_profiles.push_back(f);
            for (auto &r:runs) if (&r!=&*main && r.flow>=spill_threshold) {
                f.flow-=r.flow;
                spill(r);
            }
            main->flow=f.flow;
            refresh(f,std::move(*main),blend);
        } else for (auto &r:runs) spill(r);
    }
    for (auto &s:spills) {
        if (s.fall.flow<spill_threshold) {s.age=-1.;continue;}
        s.age+=dt;
        if (s.age>=.3) {
            falls.push_back(std::move(s.fall));
            s.age=-1.;
        }
    }
    spills.erase(std::remove_if(spills.begin(),spills.end(),[](const Spill &s){return s.age<0;}),spills.end());
    for (auto &f:falls) if (f.island==island) {
        if (f.measured) {
            const double target=intensity(f.flow,f.reference);
            f.strength+=blend*(target-f.strength);
            if (std::abs(target-f.strength)<1.e-4) f.strength=target;
        }
        summarize(f);
    }
    falls.erase(std::remove_if(falls.begin(),falls.end(),[](const Waterfall &f){
        return f.reach<0 && f.strength==0 && f.flow==0;
    }),falls.end());
    jets();
}

namespace {
// 先为每条可见流带保留最粗网格，余量按宽 × 落差分摊。余数按剩余权重逐条结算。
struct Share {
    size_t index;
    int triangles;
    double weight;
};

std::vector<Share> allocate(const std::vector<Waterfall> &falls,const MistBuildParams *mist=nullptr) {
    int left=mist ? std::min(mist_budget,mist->max_triangles) : liquid_budget;
    double total=0.;
    std::vector<Share> shares;
    for (size_t i=0;i<falls.size();++i) {
        const auto &f=falls[i];
        const bool tube=f.kind==StreamKind::CircularJet;
        if (tube ? !(f.radius_m>0.) : f.lip.empty() && !(f.width>0.)) continue;
        if (mist && !mist->accepts(f)) continue;
        // 液柱至少两段、首尾封口。雾帘只有单面，最低一个四边形。
        const int minimum=mist ? (f.closed_loop ? 6 : 2) : tube ? 32 : f.closed_loop ? 36 : 20;
        if (minimum>left) continue;
        const double weight=std::max(.1,tube ? 2.*f.radius_m : f.width)*fall_height(f);
        shares.push_back({i,minimum,weight});
        left-=minimum; total+=weight;
    }
    for (auto &s:shares) {
        const int extra=s.weight>=total ? left : int(std::round(left*s.weight/total));
        s.triangles+=extra;
        left-=extra; total-=s.weight;
    }
    return shares;
}

struct Column {
    StreamLipPoint p;
    double u,thickness;
    Trajectory path;
};

// 只沿整条开链的共同切向展开，避免在拐角按各自的局部法线撕开前后壳。
bool free_sheet(const Waterfall &f) {
    return f.kind!=StreamKind::CircularJet && !f.closed_loop && f.max_reach_m<=0. &&
        std::none_of(f.lip.begin(),f.lip.end(),[](const auto &p){return p.max_reach_m>0.;});
}

std::vector<Column> section(const Waterfall &f,int count) {
    const auto &lip=f.lip;
    std::vector<Column> cols;
    cols.reserve(count);
    const bool tube=f.kind==StreamKind::CircularJet;
    const double speed=exit_speed(f);
    double arc=0.;
    for (int j=0;j<count;++j) {
        const double u=count==1 ? .5 : double(j)/(count-1);
        StreamLipPoint p;
        if (lip.empty() || tube) {
            p={f.x,f.z,f.y,f.nx,f.nz};
            normalize(p.nx,p.nz);
            if (!tube) {
                const double side=(u-.5)*f.width;
                p.x-=side*p.nz; p.z+=side*p.nx;
                const double mean=std::max(f.flow,f.reference)/(speed*f.width);
                p.depth_m=std::clamp(1.5*mean,.08,1.6)*4.*u*(1.-u);
            }
        } else if (lip.size()==1) {
            // 单格也保留实测中心列，左右尖端都落在该格内部。
            p=lip.front();
            p.x-=(u-.5)*p.nz; p.z+=(u-.5)*p.nx;
        } else if (lip.size()==2 && count==3 && j==1) {
            const auto &a=lip.front(),&b=lip.back();
            p={.5*(a.x+b.x),.5*(a.z+b.z),.5*(a.y+b.y),a.nx+b.nx,a.nz+b.nz,
               .5*(a.depth_m+b.depth_m),.5*(a.speed_m_s+b.speed_m_s)};
            p.max_reach_m=a.max_reach_m && b.max_reach_m ? std::min(a.max_reach_m,b.max_reach_m) :
                          std::max(a.max_reach_m,b.max_reach_m);
        } else {
            const size_t k=f.closed_loop && lip.size()>=3 ? j*lip.size()/count : size_t(std::round(u*(lip.size()-1)));
            p=lip[k];
        }
        normalize(p.nx,p.nz);
        if (j) arc+=distance(p,cols.back().p);
        // 开链两翼共用前后壳尖点，原始湿格的 depth_m 留在发布快照内。
        const double edge=f.closed_loop && lip.size()>=3 ? 1. : std::min({1.,6.*u,6.*(1.-u)});
        const Trajectory path(f,p);
        const double thickness=tube ? 2.*f.radius_m : std::min(p.depth_m,1.9*path.radius)*edge;
        cols.push_back({p,arc,thickness,path});
    }
    return cols;
}

using Point=WaterfallMesh::Point;

// 在最终上传的 float 精度下核对面积。远景极薄列经量化可能让两个点重合。
template<class Mesh>
void triangle(Mesh &mesh,int a,int b,int c) {
    const auto &p=mesh.positions[a],&q=mesh.positions[b],&r=mesh.positions[c];
    const double x=q[0]-p[0],y=q[1]-p[1],z=q[2]-p[2];
    const double u=r[0]-p[0],v=r[1]-p[1],w=r[2]-p[2];
    const double i=y*w-z*v,j=z*u-x*w,k=x*v-y*u;
    if (i*i+j*j+k*k>1.e-12) mesh.indices.insert(mesh.indices.end(),{a,b,c});
}

template<class Mesh>
void quad(Mesh &mesh,int a,int b,int c,int d) {
    triangle(mesh,a,b,c);
    triangle(mesh,c,b,d);
}

void liquid_strip(WaterfallMesh &m,const Waterfall &f,const Share &share) {
    const bool tube=f.kind==StreamKind::CircularJet,loop=f.closed_loop && !tube && f.lip.size()>=3;
    const int budget=share.triangles;
    const int desired=f.lip.empty() ? std::clamp(int(std::ceil(f.width/2.))+1,5,16) :
                                      std::max(3,int(f.lip.size()));
    // 细窗优先保全湿格列，过密时才抽样。标量口可让出更多横向细分给弹道。
    const int limit=f.lip.empty() ? budget/24+1 : loop ? budget/12 : (budget+4)/12+1;
    const int n=tube ? (budget>=44 ? 8 : 6) : std::clamp(limit,3,desired);
    const int segments=tube || loop ? n : n-1;
    const int ring_edges=tube ? n : 2*segments;
    const int stride=tube ? n+1 : loop ? 2*(n+1) : 2*segments;
    const int caps=2*(ring_edges-(loop ? 0 : 2));
    const int rows=std::min((budget-caps)/(2*ring_edges),std::clamp(10+int(std::sqrt(fall_height(f))),10,36));
    const auto cols=section(f,tube ? 1 : n);
    const double perimeter=loop ? cols.back().u+distance(cols.back().p,cols.front().p) : cols.back().u;
    const bool spread=f.drop>=25. && free_sheet(f);
    double tx=cols.back().p.x-cols.front().p.x,tz=cols.back().p.z-cols.front().p.z;
    normalize(tx,tz);
    const double end=liquid_fraction(f);
    const int start=int(m.positions.size());
    // 每行按正面顺序、背面逆序写入。开链两端共点；圆管与闭环在末列复制首列位置以保持 UV 连续单调。
    const auto ring=[&](int i,int j,bool back=false) {
        if (!back) return start+i*stride+j;
        if (loop) return start+i*stride+(n+1)+(n-j);
        return start+i*stride+(j ? stride-j : 0);
    };
    for (int i=0;i<=rows;++i) {
        for (int k=0;k<stride;++k) {
            const bool back=!tube && k>=(loop ? n+1 : n);
            const int seam_j=tube ? k : loop ? (back ? 2*n+1-k : k) : (back ? stride-k : k);
            const int j=seam_j==n ? 0 : seam_j;
            const auto &col=cols[tube ? 0 : j];
            const auto &p=col.p;
            const auto &path=col.path;
            const auto s=path.row(i,rows);
            const double u_ring=tube ? double(k)/n :
                loop ? (back ? .5+.5*double(k-(n+1))/n : .5*double(k)/n) : double(k)/ring_edges;
            const double u_geom=tube && k==n ? 0. : u_ring;
            const double ratio=path.v0/std::max(path.v0,s.speed);
            const double thick=col.thickness*(tube ? std::max(.04,std::sqrt(ratio)) : std::max(.06,ratio));
            const bool tip=!tube && !loop && (j==0 || j==n-1);
            const double angle=2.*pi*u_geom-.5*pi;
            const double side=tube ? std::sin(angle) : tip ? (j ? 1. : -1.) : 0.;
            const double normal=tube ? std::cos(angle) : tip ? 0. : back ? -1. : 1.;
            const double dx=normal*s.pn*p.nx-side*p.nz,dz=normal*s.pn*p.nz+side*p.nx;
            const double dy=normal*s.py;
            const double center=tube ? 0. : .5*col.thickness*(1.-s.down/path.height);
            const double widen=spread && s.down>6. ?
                (col.u-.5*perimeter)*std::min(.65,.035*std::sqrt(s.down-6.)) : 0.;
            m.positions.push_back({float(p.x+s.out*p.nx+.5*thick*dx+tx*widen),
                                   float(p.y-s.down-center+.5*thick*dy),
                                   float(p.z+s.out*p.nz+.5*thick*dz+tz*widen)});
            m.normals.push_back({float(dx),float(dy),float(dz)});
            m.attributes.push_back({float(2.*u_ring),float(s.time/(path.arc_time+path.duration)),float(f.strength),float(f.lift)});
            const double u_m=tube ? 2.*pi*f.radius_m*u_ring : seam_j==n ? perimeter : col.u;
            m.uvs.push_back({float(u_m),float(s.down)});
            m.uv2s.push_back({float(thick),float(end)});
        }
    }
    for (int j=0;j<segments;++j) {
        for (int i=0;i<rows;++i) {
            quad(m,ring(i,j),ring(i+1,j),ring(i,j+1),ring(i+1,j+1));
            if (!tube) quad(m,ring(i,j+1,true),ring(i+1,j+1,true),ring(i,j,true),ring(i+1,j,true));
        }
        // 封住上下端。闭环的正反两圈都在原列处接缝，不跨洞扇形封顶。
        if (tube) {
            if (j>0 && j+1<n) {
                triangle(m,ring(0,0),ring(0,j),ring(0,j+1));
                triangle(m,ring(rows,0),ring(rows,j+1),ring(rows,j));
            }
        } else {
            quad(m,ring(0,j),ring(0,j+1),ring(0,j,true),ring(0,j+1,true));
            quad(m,ring(rows,j+1),ring(rows,j),ring(rows,j+1,true),ring(rows,j,true));
        }
    }
}

template<class Mesh>
void record_strip(Mesh &m,size_t stream,size_t v,size_t i) {
    if (i!=m.indices.size()) {
        m.strips.push_back({stream,v,m.positions.size()-v,i,m.indices.size()-i});
    } else {
        m.positions.resize(v); m.normals.resize(v); m.uvs.resize(v); m.attributes.resize(v);
    }
}
} // namespace

void WaterfallMesh::build(std::vector<Waterfall> &falls) {
    for (auto &f:falls) summarize(f);
    build(static_cast<const std::vector<Waterfall> &>(falls));
}

void WaterfallMesh::build(const std::vector<Waterfall> &falls) {
    positions.clear(); normals.clear(); attributes.clear(); uvs.clear(); uv2s.clear();
    indices.clear(); strips.clear();
    dirty_first=dirty_end=0;
    for (const auto &share:allocate(falls)) {
        const size_t v=positions.size(),i=indices.size();
        liquid_strip(*this,falls[share.index],share);
        record_strip(*this,share.index,v,i);
        uv2s.resize(positions.size());
    }
    vertices_per_strip=strips.empty() ? 0 : int(strips.front().vertex_count);
}

void WaterfallMesh::update_attributes(const std::vector<Waterfall> &falls) {
    dirty_first=attributes.size();
    dirty_end=0;
    for (const auto &strip:strips) {
        const auto &f=falls[strip.stream_index];
        const auto first=strip.vertex_offset,end=first+strip.vertex_count;
        if (attributes[first][2]==float(f.strength) && attributes[first][3]==float(f.lift)) continue;
        dirty_first=std::min(dirty_first,first);
        dirty_end=end;
        for (size_t v=first;v<end;++v) {
            attributes[v][2]=float(f.strength);
            attributes[v][3]=float(f.lift);
        }
    }
    if (!dirty_end) dirty_first=0;
}

void WaterfallMistMesh::build(const std::vector<FreeFallStream> &streams,const MistBuildParams &params) {
    positions.clear(); normals.clear(); uvs.clear(); attributes.clear(); indices.clear(); strips.clear();
    dirty_first=dirty_end=0;
    for (const auto &share:allocate(streams,&params)) {
        const auto &f=streams[share.index];
        const size_t v=positions.size(),index=indices.size();
        const bool loop=f.closed_loop && f.lip.size()>=3;
        const bool tube=f.kind==StreamKind::CircularJet;
        const int max_segments=loop ? std::min(16,int(f.lip.size())) :
            f.lip.empty() ? 8 : std::clamp(int(f.lip.size())-1,2,8);
        const int segments=std::clamp(share.triangles/12,loop ? 3 : 1,max_segments);
        const int rows=std::min(14,share.triangles/(2*segments));
        if (!rows) continue;
        const int n=segments+1;
        const auto cols=section(f,tube ? 1 : (loop ? segments : n));
        const double perimeter=loop ? cols.back().u+distance(cols.back().p,cols.front().p) : cols.back().u;
        const double start=std::max(.10,liquid_fraction(f)-.28)*f.drop;
        const double width=tube ? 2.*f.radius_m : std::max(f.width,perimeter);
        const double strength=f.strength>0 ? f.strength : intensity(f.flow,f.reference);
        // spread 是两翼合计增加的宽度。用共同切向，近壁和闭环保持原断面。
        const bool open=free_sheet(f);
        const double spread=open ? std::max(.9*width,.32*std::sqrt(f.drop*std::max(2.,width))+.055*f.drop) :
            tube ? .22*std::sqrt(f.drop*std::max(1.,width)) : 0.;
        double tx=cols.back().p.x-cols.front().p.x,tz=cols.back().p.z-cols.front().p.z;
        normalize(tx,tz);
        for (int i=0;i<=rows;++i) {
            const double t=double(i)/rows;
            const double down=start+t*(f.drop-start);
            const double drift=t*t*std::sqrt(2.*(f.drop-start)/gravity);
            const double extra=spread*t*(tube ? t : 2.-t);
            for (int j=0;j<n;++j) {
                const double u=double(j)/segments;
                const int col_j=tube ? 0 : (loop && j==segments ? 0 : j);
                const auto &col=cols[col_j];
                const auto &p=col.p;
                const auto s=col.path.at(down);
                const double side=(u-.5)*((tube ? width : 0.)+extra);
                const double dx=(tube ? -p.nz : tx)*side;
                const double dz=(tube ? p.nx : tz)*side;
                positions.push_back({float(p.x+p.nx*s.out+dx+params.wind_x*drift),
                                     float(p.y-down+f.lift*(1.-t)),
                                     float(p.z+p.nz*s.out+dz+params.wind_z*drift)});
                normals.push_back({float(p.nx),0.f,float(p.nz)});
                const double u_m=tube ? u*width : (loop && j==segments ? perimeter : col.u);
                uvs.push_back({float(u_m),float(down-start)});
                attributes.push_back({float(u),float(t),float(strength),float(rows==1 ? .5 : 4.*t*(1.-t))});
            }
        }
        for (int i=0;i<rows;++i) for (int j=0;j<segments;++j) {
            const int a=int(v)+i*n+j;
            quad(*this,a,a+n,a+1,a+n+1);
        }
        record_strip(*this,share.index,v,index);
    }
}

void WaterfallMistMesh::update_attributes(const std::vector<FreeFallStream> &streams) {
    dirty_first=dirty_end=0;
    for (const auto &strip:strips) {
        const auto &f=streams[strip.stream_index];
        const float strength=float(f.strength);
        const size_t first=strip.vertex_offset;
        if (attributes[first][2]==strength) continue;
        if (!dirty_end) dirty_first=first;
        dirty_end=first+strip.vertex_count;
        for (size_t i=first;i<dirty_end;++i) attributes[i][2]=strength;
    }
}

// 主线程只取最后接受的水幕列表。即使中间跳过多帧，也按当前几何身份判断是否重建。
WaterfallBatch::Change WaterfallBatch::accept(int island,const WaterfallFlow &published) {
    auto &falls=field.falls;
    const auto &fresh=published.falls;
    size_t next=0;
    for (auto &f:falls) {
        if (f.island!=island) continue;
        if (next==fresh.size() || !same_geometry(f,fresh[next])) {
            next=fresh.size()+1;
            break;
        }
        f=fresh[next++];
        summarize(f);
    }
    if (next!=fresh.size()) {
        falls.erase(std::remove_if(falls.begin(),falls.end(),[=](const auto &f){return f.island==island;}),falls.end());
        falls.insert(falls.end(),fresh.begin(),fresh.end());
        mesh.build(falls);
        return Change::topology;
    }
    mesh.update_attributes(falls);
    return mesh.dirty_first<mesh.dirty_end ? Change::attributes : Change::none;
}
} // namespace swe
