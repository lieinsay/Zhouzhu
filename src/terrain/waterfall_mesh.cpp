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
constexpr double spill_threshold=cell_spill_threshold;
constexpr double reference_flow=.20; // 保持原强度标尺，起挂与起雾同用 0.08 m³/s
constexpr int liquid_budget=5500, mist_budget=1600;
constexpr double pi=3.141592653589793;
constexpr double gravity=9.81;

double intensity(double flow,double reference) {
    return flow<=0 ? 0. : std::log1p(flow/std::max(reference_flow,reference))/std::log(2.);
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
    return f.flight.tracked ? std::max(f.flight.front,1.e-8) : f.drop>0. ? f.drop : 120.+std::min(120.,4.*f.width);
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

double smooth(double x) {
    x=std::clamp(x,0.,1.);
    return x*x*(3.-2.*x);
}
} // namespace

Breakup waterfall_breakup(const FreeFallStream &f) {
    const double v=exit_speed(f);
    double sum=0.,weight=0.;
    const bool measured=std::any_of(f.lip.begin(),f.lip.end(),[](const auto &p){return p.flow_m3s>0.;});
    for (const auto &p:f.lip) {
        const double q=measured ? p.flow_m3s : p.depth_m*(p.speed_m_s>0. ? p.speed_m_s : v);
        sum+=q*p.depth_m;
        weight+=q;
    }
    const double depth=weight>0. ? sum/weight : std::max(f.flow,f.reference)/(v*std::max(.01,f.width));
    const bool tube=f.kind==StreamKind::CircularJet;
    const double h=std::max(.0001,tube?2.*f.radius_m:depth);
    const double area=tube?pi*.25*h*h:h;
    // 对未接管的静态口，按同一质量损失率积分一个单位宽水幕或一个圆射流。
    // 纵向距离由无阻液核的飞行时间反解，不设落差上限。
    const double height=fall_height(f);
    double onset=0.,middle=0.,end=0.,loss=0.,last=0.;
    const double down=tube?v:0.;
    for (double t=.025;t<120. && !end;t*=1.16) {
        const double mid=.5*(last+t);
        const double speed=tube?v+gravity*mid:std::hypot(v,gravity*mid);
        const double k=breakup_rate(area*v/speed,tube?0.:1.,speed,speed,.05);
        const double next=loss+(t-last)*k;
        const auto at=[&](double threshold,double &y) {
            if (!y && next>=threshold) {
                const double age=last+(threshold-loss)/k;
                y=age*(down+.5*gravity*age);
            }
        };
        at(.018,onset);at(.45,middle);at(1.,end);
        last=t;loss=next;
    }
    if (!onset) onset=height+1.;
    if (!middle) middle=std::max(height,onset)+1.;
    if (!end) end=std::max(height,middle)+1.;
    return {h,onset,middle,f.flight.tracked?1.:std::min(1.,end/height),end};
}

double Breakup::progress(double down) const {
    if (down<=onset_m) return .25*down/onset_m;
    if (down<=break_m) return .25+.5*(down-onset_m)/(break_m-onset_m);
    return std::min(1.,.75+.25*(down-break_m)/(end_m-break_m));
}

bool MistBuildParams::accepts(const FreeFallStream &f) const {
    if (f.flight.tracked) return f.flight.spray_front>=min_drop_m && f.flight.spray_front>
        std::max(f.flight.spray_top,waterfall_breakup(f).onset_m) && f.flight.volume>0;
    return f.flow>=min_flow_m3s && f.drop>=min_drop_m &&
        (f.drop>=25. || f.drop>waterfall_breakup(f).break_m) &&
        (f.strength>0. || (!f.measured && f.kind==StreamKind::CliffMouth));
}

namespace {
// 未接管的解析断面对照也直接从湿边出射。曲率来自重力和速度，
// 离床后才施加阻力。实景在途水逐组读取 FlightPacket。
struct Trajectory {
    struct Sample { double out,down,pn,py,speed,time; };
    Breakup breakup;
    double height,v0,vx,vy,drag,terminal,onset_time,half_limit;
    std::array<double,8> turns{};

    Trajectory(const Waterfall &f,const StreamLipPoint &p,const Breakup &scale,bool sample_turns=false) : breakup(scale) {
        height=fall_height(f);
        v0=p.speed_m_s>0 ? p.speed_m_s : exit_speed(f);
        const bool vertical=f.kind==StreamKind::CircularJet && !f.nx && !f.nz;
        double reach=f.max_reach_m>0 ? f.max_reach_m : 1.e9;
        if (p.max_reach_m>0) reach=std::min(reach,p.max_reach_m);
        vx=vertical ? 0. : v0;
        vy=vertical ? v0 : 0.;
        half_limit=std::min(.4*reach,.5*p.depth_m);
        drag=vertical ? 1. : std::min(2.4,(reach-half_limit)/vx);
        terminal=12.+6.*scale.thickness_m/(.35+scale.thickness_m);
        onset_time=at(breakup.onset_m).time;
        if (sample_turns && vx>0.) {
            const double limit=.9*height*breakup.end_fraction;
            const auto last=at(limit);
            const double end=std::min(std::atan2(last.pn,last.py),.46*pi);
            double lo=0.;
            for (int i=0;i<8;++i) {
                const double ratio=std::tan(i<5 ? std::min(end*.625,pi*.25)*(i+1)/5. :
                    std::min(end*.625,pi*.25)+(end-std::min(end*.625,pi*.25))*(i-4)/3.);
                double hi=limit;
                for (int k=0;k<32;++k) {
                    const double mid=(lo+hi)*.5;
                    const auto s=at(mid);
                    if (s.pn<ratio*s.py) lo=mid; else hi=mid;
                }
                turns[i]=lo;
            }
        }
    }

    Sample at(double down,bool mist=false) const {
        const double air=std::max(0.,down-breakup.onset_m);
        const double initial=std::sqrt(vy*vy+2.*gravity*std::max(0.,down-air));
        const double vt=mist ? 5.+(terminal-12.)*2./3. : terminal;
        const double dy=air>0. ? std::sqrt(vt*vt+(initial*initial-vt*vt)*std::exp(-2.*gravity*air/(vt*vt))) : initial;
        const double t0=(initial-vy)/gravity;
        const double t1=air/vt+vt/gravity*std::log((vt+dy)/(vt+initial));
        const double launch=vx*std::exp(-t0/drag);
        const double tau=std::min(drag,mist ? .55 : 1.25);
        const double dx=launch*std::exp(-t1/tau),v=std::hypot(dx,dy);
        return {(vx-launch)*drag+(launch-dx)*tau,down,dy/v,dx/v,v,t0+t1};
    }

    // 卷吸前两相共用同一条水平轨迹、同一阵风；下方雾滴的垂降时间单独积分。
    double wind_seconds(const Sample &s) const {
        const double seconds=std::max(0.,s.time-onset_time);
        const double air=std::max(0.,s.down-breakup.onset_m);
        constexpr double lag=1.25;
        return (seconds+lag*std::expm1(-seconds/lag))*smooth(air/(breakup.break_m-breakup.onset_m));
    }

    Sample row(int i,int rows,double extent) const {
        if (i==rows) return at(extent);
        if (!i) return at(0.);
        const int bend=vx>0. ? std::min(rows-1,8) : 0;
        if (i<=bend) return at(turns[(i*8-1)/bend]);
        const double lo=bend ? turns.back() : 0.;
        i-=bend; rows-=bend;
        const double t=double(i)/rows;
        const double tail=extent;
        return at(lo+(std::max(lo,tail)-lo)*t*t);
    }
};

void summarize(Waterfall &f) {
    if (f.flux.flow_m3s!=f.flow) f.flux=sim::WaterFlux::from_flow(f.flow);
    const auto breakup=waterfall_breakup(f);
    f.liquid_end_frac=breakup.end_fraction;
    if (f.flight.tracked || (f.kind!=StreamKind::CliffMouth && f.kind!=StreamKind::RimSpill)) return;
    if (f.landing.kind!=LandingKind::Pending && f.landing.kind!=LandingKind::CloudSea) return;
    auto p=f.lip.empty() ? StreamLipPoint{f.x,f.z,f.y,f.nx,f.nz} : f.lip[f.lip.size()/2];
    normalize(p.nx,p.nz);
    const auto end=Trajectory(f,p,breakup).at(fall_height(f));
    f.landing={LandingKind::CloudSea,p.x+end.out*p.nx,p.y-end.down,p.z+end.out*p.nz};
}
} // namespace

void WaterfallFlow::add_island(const IslandBodySnapshot &opening) {
    const auto &snapshot=opening;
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
                p.slope=(p.y-stage)/2.;
                f.lip.push_back(p);
            }
            if (f.lip.size()>2) f.lip.front().depth_m=f.lip.back().depth_m=0.;
            const double mid_s=.5*(s_lo+s_hi);
            if (std::abs(mid_s)<.4*bankfull) on_coast(mid_s,x,z);
            y=std::max(wet_stage,body.sample_hydraulic_surface(x,z).ground_y);
        }
        f.island=snapshot.island; f.reach=r.id;
        f.x=x; f.z=z; f.y=y; f.nx=nx; f.nz=nz;
        // 连续岸线法向只用于裁剪唇口。河轴出岛时仍带有沿岸动量，
        // 发射方向和垂直河道的水工基准取标定断面的实际出流切向。
        if (opening.calibration && dx*nx+dz*nz>0.) {
            f.nx=dx;f.nz=dz;
            normalize(f.nx,f.nz);
        }
        f.width=width; f.reference=a.q_mean_m3s;
        f.flow=flow; f.strength=intensity(flow,f.reference); f.speed=speed;
        f.drop=cliff_drop_from_body(body,x,z,nx,nz,y,width,true);
        if (opening.calibration || opening.cloud_y!=0.) f.drop=std::max(0.,y-opening.cloud_y);
        summarize(f);
        if (opening.calibration || opening.cloud_y!=0.) f.landing.y=opening.cloud_y;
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
    f.reference=reference_flow;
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
            last.flow_m3s+=p.flow_m3s;
            last.nx+=p.nx; last.nz+=p.nz;
            last.speed_m_s=std::hypot(last.speed_m_s,p.speed_m_s);
        } else f.lip.push_back(p);
        edge.visited=true;
        f.closed_loop=edge.next==head;
    }
    if (f.closed_loop && f.lip.size()>1 && !distance(f.lip.front(),f.lip.back())) {
        auto &p=f.lip.front();
        p.flow_m3s+=f.lip.back().flow_m3s;
        p.nx+=f.lip.back().nx; p.nz+=f.lip.back().nz;
        p.speed_m_s=std::hypot(p.speed_m_s,f.lip.back().speed_m_s);
        f.lip.pop_back();
    }
    f.x/=count; f.z/=count;
    if (f.flow>0.) { f.y/=f.flow; f.speed/=f.flow; }
    else {
        // 孔口合计量也可单独发布，几何列不负责分摊通量。
        for (const auto &p:f.lip) { f.y+=p.y; f.speed+=p.speed_m_s; }
        f.y/=f.lip.size(); f.speed/=f.lip.size();
    }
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
    return a.flight.matches(b.flight) && a.reach==b.reach && a.kind==b.kind && a.radius_m==b.radius_m &&
        std::abs(a.x-b.x)<=1.e-4 && std::abs(a.z-b.z)<=1.e-4 && std::abs(a.y-b.y)<=1.e-4 &&
        a.nx==b.nx && a.nz==b.nz && std::abs(a.width-b.width)<=1.e-4 &&
        std::abs(a.drop-b.drop)<=1.e-4 && a.max_reach_m==b.max_reach_m &&
        std::abs(a.speed-b.speed)<=.35 && same_lip(a,b,1.e-4,1.e-4);
}

// 相对上一次实际建网的水位计算 lift，避免小变化累积漂移。
void refresh(Waterfall &f,Waterfall &&run,double blend) {
    f.flow=run.flow;
    // 实际接管后，水工放样和湿边归属均采用本次实际出流的相邻面总宽。
    if (f.reach>=0 && !run.lip.empty()) f.width=run.width;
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
    falls.erase(std::remove_if(falls.begin(),falls.end(),[](const auto &f){return f.flight.detached;}),falls.end());
    for (auto &f:falls) f.flight={};
    const double dt=std::max(0.,time-last_s);
    const bool rewind=time<last_s;
    last_s=time;
    // 已知孔口按 R1 的湿周接续。一个方向的外排瞬时为零不能截断其余三壁。
    std::map<uint64_t,Waterfall> loops;
    if (fine) for (const auto &s:fine->drain_shafts) {
        if ((s.regime!=DrainRegime::FreeFallShaft && s.open_edges.empty()) ||
                !(s.flow_m3s>0.) || s.wet_rim.empty()) continue;
        std::vector<Face> edges;
        for (const auto &r:s.wet_rim) {
            const int k=fine->index_at(r.x,r.z);
            if (k<0 || size_t(k)>=fine->land.size() || !fine->land[k] || fine->depth_m[k]<.02) break;
            const auto x=std::llround(r.x+r.nx),z=std::llround(r.z+r.nz);
            StreamLipPoint p{r.x,r.z,fine->bed_y[k]+fine->depth_m[k],double(r.nx),double(r.nz),fine->depth_m[k]};
            p.speed_m_s=std::max(0.,fine->vx_m_s[k]*r.nx+fine->vz_m_s[k]*r.nz);
            for (const auto &o:outlets) if (o.x==x && o.z==z && o.nx==r.nx && o.nz==r.nz) {
                p.flow_m3s=o.flow_m3s;
                break;
            }
            edges.push_back({{x+r.nz,z-r.nx},{x-r.nz,z+r.nx},p,p.flow_m3s});
        }
        if (edges.size()!=s.wet_rim.size()) continue;
        auto runs=chains(edges,fine,body);
        if (runs.size()!=1 || (!runs.front().closed_loop && s.open_edges.empty())) continue;
        auto &f=runs.front();
        f.island=island; f.shaft_id=s.id;
        f.flow=s.flow_m3s; f.strength=intensity(f.flow,f.reference);
        summarize(f);
        loops.emplace(s.id,std::move(f));
    }
    const auto covered=[&](double x,double z) {
        if (fine) for (const auto &s:fine->drain_shafts)
            if (s.regime!=DrainRegime::FreeFallShaft || loops.count(s.id))
                for (const auto &p:s.wet_rim)
                    if ((p.x+p.nx==x && p.z+p.nz==z) || (p.x==x && p.z==z)) return true;
        return false;
    };
    const auto obsolete=[&](const Waterfall &f) {
        if (f.island!=island) return false;
        return f.shaft_jet || (f.closed_loop && f.shaft_id) || (f.kind==StreamKind::RimSpill && std::any_of(f.lip.begin(),f.lip.end(),
            [&](const auto &p){return covered(p.x,p.z);}));
    };
    falls.erase(std::remove_if(falls.begin(),falls.end(),obsolete),falls.end());
    spills.erase(std::remove_if(spills.begin(),spills.end(),[&](const auto &s){return obsolete(s.fall);}),spills.end());
    const auto jets=[&]() {
        if (!fine) return;
        for (auto &loop:loops) falls.push_back(std::move(loop.second));
        for (const auto &s:fine->drain_shafts) {
            if (s.regime==DrainRegime::FreeFallShaft || loops.count(s.id) || !(s.flow_m3s>0.)) continue;
            Waterfall f;
            f.kind=StreamKind::CircularJet;
            f.island=island; f.measured=f.shaft_jet=true; f.shaft_id=s.id;
            f.x=s.x; f.z=s.z; f.y=s.bed_y;
            f.radius_m=s.jet_radius_m; f.width=2.*f.radius_m; f.speed=s.jet_speed_m_s;
            f.flow=f.reference=s.flow_m3s; f.strength=intensity(f.flow,f.reference);
            if (body && !s.wet_rim.empty()) {
                const auto &p=s.wet_rim.front();
                f.drop=cliff_drop_from_body(*body,p.x,p.z,p.nx,p.nz,f.y,f.width,false);
            }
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
            p.flow_m3s=o.flow_m3s;
            const int up=fine->index_at(p.x-g.cell_m*p.nx,p.z-g.cell_m*p.nz);
            if (up>=0 && fine->land[up] && fine->depth_m[up]>.02)
                p.slope=(p.y-fine->bed_y[up]-fine->depth_m[up])/g.cell_m;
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
        f->y=it->y; f->width=it->width; f->speed=it->speed; f->closed_loop=it->closed_loop; f->lift=0.;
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
        if ((fine && fine->macro_coupled) || s.age>=.3) {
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

void WaterfallFlow::track_flight(int island,const FlightWater &water,double now) {
    using Packets=std::vector<const FlightPacket *>;
    std::map<std::pair<bool,uint64_t>,size_t> owners;
    std::map<size_t,Packets> runs;
    for (auto &f:falls) if (f.island==island) {
        f.flight={};f.flight.tracked=true;
        if (f.reach>=0 && std::any_of(water.mouths.begin(),water.mouths.end(),[&](const auto &mouth){
            return int(uint32_t(mouth.id))==f.reach;
        })) {
            // 有新发射时 update 已按本区间的真实湿边求和，延迟段均值不能覆盖它。
            if (std::none_of(water.packets.begin(),water.packets.end(),[&](const auto &p){
                return p.source.natural() && int(uint32_t(p.source.id))==f.reach && flight_contiguous(p.end,now);
            })) f.flow=0.;
            f.measured=true;
        }
        f.landing={};
    }
    for (const auto &p:water.packets) {
        const auto &src=p.source;
        const auto id=std::make_pair(src.shaft,src.id);
        auto it=owners.find(id);
        if (it==owners.end()) {
            size_t nearest=falls.size();
            double best=1.e30;
            for (size_t j=0;j<falls.size();++j) {
                const auto &f=falls[j];
                if (f.island!=island) continue;
                if (src.shaft) {
                    if ((f.shaft_jet || f.closed_loop || f.shaft_id) && f.shaft_id==src.id) {nearest=j;break;}
                    continue;
                }
                if (src.natural() && f.reach==int(uint32_t(src.id))) {nearest=j;break;}
                if (f.shaft_jet || f.closed_loop) continue;
                // 真实支流漫溢可以和主口同帧抵达。不能按坐标就近把支流尾水
                // 并入尚未接管的主口，让短前锋覆盖已贯通的标定延迟线。
                if (!src.natural() && f.reach>=0 && std::any_of(water.packets.begin(),water.packets.end(),
                        [&](const auto &a){return a.source.folded_mouth() && int(uint32_t(a.source.id))==f.reach;})) continue;
                const double dist=distance2(f,src.point.x,src.point.z),reach=std::max(4.,f.width*.65+2.);
                if (dist<best && dist<=reach*reach) {nearest=j;best=dist;}
            }
            if (nearest==falls.size()) {
                // 冷返或拆口后可能只剩尾水。用发射记录恢复其自身的断面，不能重置飞行钟。
                if (!src.shaft && p.rate<cell_spill_threshold) continue;
                Waterfall f;
                f.island=island;f.measured=true;f.shaft_jet=src.shaft;f.shaft_id=src.id;
                f.kind=src.shaft?StreamKind::CircularJet:StreamKind::RimSpill;
                f.x=src.point.x;f.y=src.point.y;f.z=src.point.z;
                f.speed=src.velocity.norm();
                if (src.shaft) {
                    f.radius_m=std::sqrt(p.rate/(pi*std::max(f.speed,1.e-9)));
                    f.width=2.*f.radius_m;
                } else {
                    f.width=src.width;f.nx=src.velocity.x;f.nz=src.velocity.z;normalize(f.nx,f.nz);
                }
                f.flight.detached=true;
                falls.push_back(std::move(f));
            }
            it=owners.emplace(id,nearest).first;
        }
        runs[it->second].push_back(&p);
    }
    for (auto &[index,packets]:runs) {
        std::sort(packets.begin(),packets.end(),[](auto a,auto b){return a->end>b->end;});
        size_t first=0;
        while (first<packets.size()) {
            size_t last=first+1;
            double begin=packets[first]->begin;
            while (last<packets.size() && flight_contiguous(packets[last]->end,begin)) {
                const auto &a=*packets[last-1],&b=*packets[last];
                if (a.source.id==b.source.id && !flight_join(a,b,now)) break;
                begin=std::min(begin,packets[last]->begin);++last;
            }
            if (first) {
                auto copy=falls[index];
                copy.flight.detached=true;copy.reach=-1;copy.flow=0.;
                falls.push_back(std::move(copy));
            }
            auto &f=first?falls.back():falls[index];
            auto &r=f.flight;
            r={true,r.detached};
            const auto &tail=*packets[first];
            if (first && !same_flight_origin(tail.source,packets.front()->source)) {
                f.lip.clear();f.closed_loop=false;
                f.x=tail.source.point.x;f.y=tail.source.point.y;f.z=tail.source.point.z;
                f.width=tail.source.width;
            }
            if (tail.source.folded_mouth()) {
                f.flow=tail.rate;
                f.strength=intensity(f.flow,f.reference);
                f.measured=true;
            }
            if (f.shaft_jet) {
                // 柱塞尚在加速时，射流断面取竖向控制体的实际出流，孔周径向流量仍留在底孔状态中。
                f.speed=tail.source.velocity.norm();
                f.radius_m=std::sqrt(tail.rate/(pi*std::max(f.speed,1.e-9)));
                f.width=2.*f.radius_m;
                f.flow=tail.end>=now-1.e-8?tail.rate:0.;
            }
            const auto offset=tail.tail(now)-tail.source.point;
            r.top=std::max(0.,-offset.y);r.tail_x=offset.x;r.tail_z=offset.z;
            r.spray_top=1.e30;
            for (size_t j=first;j<last;++j) {
                const auto &p=*packets[j];
                r.volume+=p.water.volume_m3;
                r.core+=p.groups[0].volume;
                r.drops+=p.groups[1].volume;
                r.mist+=p.groups[2].volume;
                for (int k=0;k<3;++k) if (p.groups[k].volume>0) {
                    const auto d=p.groups[k].point-p.source.point;
                    if (!k) {
                        if (-d.y>r.front) {r.front=-d.y;r.dx=d.x;r.dz=d.z;}
                    } else {
                        if (-d.y>r.spray_front) {r.spray_front=-d.y;r.spray_x=d.x;r.spray_z=d.z;}
                        if (-d.y<r.spray_top) {r.spray_top=-d.y;r.spray_tail_x=d.x;r.spray_tail_z=d.z;}
                    }
                }
            }
            if (r.volume>0) {r.core/=r.volume;r.drops/=r.volume;r.mist/=r.volume;}
            if (r.spray_top>r.spray_front) r.spray_top=r.spray_front;
            if (!r.core) {r.top=r.spray_top;r.front=r.spray_front;}
            // 按实际水段所在高度归约破碎份额。局部断流分开建带，不把整幕平均值铺满高度。
            std::array<double,9> mass{},spray{};
            for (size_t j=first;j<last;++j) {
                const auto &p=*packets[j];
                for (int k=0;k<3;++k) if (p.groups[k].volume>0) {
                    const double h=p.source.point.y-p.groups[k].point.y;
                    const int row=int(std::clamp(h/std::max(1.e-12,r.front),0.,1.)*8.+.5);
                    mass[row]+=p.groups[k].volume;
                    if (k) spray[row]+=p.groups[k].volume;
                }
            }
            for (int j=0;j<=8;++j) r.broken[j]=mass[j]>0?float(spray[j]/mass[j]):(j?r.broken[j-1]:0.f);
            if (tail.end<now-1.e-8 || r.detached) f.strength=intensity(tail.rate,f.reference);
            summarize(f);
            first=last;
        }
    }
    for (const auto &hit:water.impacts) {
        auto owner=owners.find({hit.shaft,hit.emitter});
        if (owner==owners.end()) continue;
        const auto kind=hit.kind==ImpactKind::Water?LandingKind::WaterSurface:
            hit.kind==ImpactKind::Ground?LandingKind::Ground:
            hit.kind==ImpactKind::Wall?LandingKind::Wall:LandingKind::CloudSea;
        falls[owner->second].landing={kind,hit.point.x,hit.point.y,hit.point.z};
    }
    for (auto &f:falls) if (f.island==island && !f.flight.visible()) f.strength=0.;
}

namespace {
double flight_fraction(const FlightRange &r,double down) {
    return std::clamp((std::sqrt(down)-std::sqrt(r.top))/
        std::max(1.e-12,std::sqrt(r.front)-std::sqrt(r.top)),0.,1.);
}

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
        if (!f.flight.visible() || (!mist && f.flight.tracked && f.flight.core==0.)) continue;
        if (mist && !mist->accepts(f)) continue;
        // 两段宽的开链也要保住八段重力转向和末段。底封口两面。
        const int minimum=mist ? (f.closed_loop ? 6 : 2) : tube ? 32 : f.closed_loop ? 114 : 74;
        if (minimum>left) continue;
        double weight=std::max(.1,tube ? 2.*f.radius_m : f.width)*fall_height(f);
        if (mist && mist->has_eye) {
            const double d2=distance2(f,mist->eye_x,mist->eye_z);
            weight/=10000.+d2+.04*f.drop*f.drop;
        }
        shares.push_back({i,minimum,weight});
        left-=minimum; total+=weight;
    }
    // 实测口的列对应湿格心，尤其闭环要覆盖四面。先为它们预留，剩余再分给远景。
    if (!mist) for (bool loop:{true,false}) for (auto &s:shares) {
        const auto &f=falls[s.index];
        if (!f.measured || f.lip.empty() || f.closed_loop!=loop) continue;
        const int cols=std::max(3,int(f.lip.size()));
        const int want=loop ? 38*cols : 38*(cols-1)-2;
        const int extra=std::clamp(want-s.triangles,0,left);
        left-=extra; s.triangles+=extra;
    }
    for (auto &s:shares) {
        const int extra=s.weight>=total ? left : int(std::round(left*s.weight/total));
        s.triangles+=extra;
        left-=extra; total-=s.weight;
    }
    return shares;
}

// 折去朝岩壁的分量。高空风只代表出口附近的局地采样，沿程去相关，
// 等效同向输运最多 9 秒且位移不超过 30 m。垂直圆射流传零法向。
WaterfallMesh::UV wind_offset(double vx,double vz,double nx,double nz,double shore_x,double shore_z,double seconds) {
    if (seconds<=0.) return {};
    // 曲折湿边的局部法线会偏离唇口整体朝向。先约束共同弦线，再约束每列。
    // 两法线同侧时，第二次投影只会增加第一方向的余量。
    if (nx*shore_x+nz*shore_z>0.) {
        const double across=std::min(0.,vx*shore_x+vz*shore_z);
        vx-=across*shore_x; vz-=across*shore_z;
    }
    const double inward=std::min(0.,vx*nx+vz*nz);
    vx-=inward*nx; vz-=inward*nz;
    const double span=30./std::max(30./9.,std::hypot(vx,vz));
    const double dt=span*std::tanh(seconds/span);
    return {float(vx*dt),float(vz*dt)};
}

// 沿每列的出流射线求它与真正迎面/垂直汇入的湿格心垂直平分线的最早交点。
// 忽略同向斜崖阶梯列，只约束 90° 凹角与对壁，保留 20% 间距防止壳面交叉。
void limit_inside_turn(StreamLipPoint &p,const Waterfall &f) {
    for (const auto &q:f.lip) {
        const double x=q.x-p.x,z=q.z-p.z;
        const double forward=x*p.nx+z*p.nz;
        if (forward<=1.e-6) continue;
        double qnx=q.nx,qnz=q.nz;
        normalize(qnx,qnz);
        if (p.nx*qnx+p.nz*qnz>.25 || -(x*qnx+z*qnz)<=1.e-6) continue;
        const double limit=.8*(x*x+z*z)/(2.*forward);
        if (!p.max_reach_m || limit<p.max_reach_m) p.max_reach_m=limit;
    }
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

std::vector<Column> section(const Waterfall &f,int count,const Breakup &breakup,bool liquid=false) {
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
        if (!tube && (f.closed_loop || p.max_reach_m>0.)) limit_inside_turn(p,f);
        if (j) arc+=distance(p,cols.back().p);
        // 开链两翼共用前后壳尖点，原始湿格的 depth_m 留在发布快照内。
        const double edge=f.closed_loop && lip.size()>=3 ? 1. : std::min({1.,6.*u,6.*(1.-u)});
        const Trajectory path(f,p,breakup,liquid);
        const double thickness=tube ? 2.*f.radius_m : std::min(p.depth_m,2.*path.half_limit)*edge;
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
    const int limit=loop ? budget/38 : (budget+2)/38+1;
    const int n=tube ? (budget>=44 ? 8 : 6) : std::clamp(limit,3,desired);
    const int segments=tube || loop ? n : n-1;
    const int ring_edges=tube ? n : 2*segments;
    const int stride=tube ? n+1 : loop ? 2*(n+1) : 2*segments;
    const int caps=tube ? 2*(n-2) : ring_edges-(loop ? 0 : 2);
    const int rows=std::min((budget-caps)/(2*ring_edges),std::clamp(10+int(std::sqrt(fall_height(f))),10,36));
    const auto breakup=waterfall_breakup(f);
    const auto cols=section(f,tube ? 1 : n,breakup,true);
    const double perimeter=loop ? cols.back().u+distance(cols.back().p,cols.front().p) : cols.back().u;
    const bool spread=free_sheet(f);
    double tx=cols.back().p.x-cols.front().p.x,tz=cols.back().p.z-cols.front().p.z;
    normalize(tx,tz);
    const double end=breakup.end_fraction;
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
            const auto &range=f.flight;
            const double a=double(i)/rows;
            const auto s=range.tracked ? path.at(range.top+a*a*(range.front-range.top)) :
                path.row(i,rows,path.height*(f.drop>0. ? end : 1.));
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
            const double air=std::max(0.,s.down-breakup.onset_m);
            const double widen=spread && perimeter>0. ?
                (2.*col.u/perimeter-1.)*.055*air*smooth(air/(breakup.break_m-breakup.onset_m)) : 0.;
            // 首行不随法线偏离湿格心。后续行沿解析法线收薄，开链双翼共点。
            const double half=.5*thick;
            const double offset=i || tube ? half*s.pn*normal : 0.;
            const double out=s.out+offset-std::min(0.,widen*(tx*p.nx+tz*p.nz));
            m.positions.push_back({float(p.x+out*p.nx-half*side*p.nz+tx*widen),
                                   float(p.y-s.down-center+half*(i || tube ? dy : normal)),
                                   float(p.z+out*p.nz+half*side*p.nx+tz*widen)});
            if (range.tracked) {
                auto &pt=m.positions.back();
                const double u=flight_fraction(range,s.down);
                pt[0]=float(p.x+range.tail_x+(range.dx-range.tail_x)*u+offset*p.nx-half*side*p.nz+tx*widen);
                pt[1]=float(p.y-s.down);
                pt[2]=float(p.z+range.tail_z+(range.dz-range.tail_z)*u+offset*p.nz+half*side*p.nx+tz*widen);
            }
            const double wind=!range.tracked && (spread || tube) ? path.wind_seconds(s) : 0.;
            m.wind_origin.push_back({m.positions.back()[0],m.positions.back()[2],float(wind),
                                     float(tube ? 0. : p.nx),float(tube ? 0. : p.nz),float(tz),float(-tx)});
            m.normals.push_back({float(dx),float(dy),float(dz)});
            // N × T 沿下落切向，圆管随圆周平行旋转。背壳 U 仍递增，反转手性。
            const double tu=back ? -normal : normal;
            m.tangents.push_back({float(-side*s.pn*p.nx-tu*p.nz),float(-side*s.py),
                                  float(-side*s.pn*p.nz+tu*p.nx),back ? -1.f : 1.f});
            m.attributes.push_back({float(2.*u_ring),range.tracked?range.breakup(s.down/path.height):float(breakup.progress(s.down)),float(f.strength),float(f.lift)});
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
        // 只有独立圆管封顶。贴床水舌的入流断面保持开放，闭环不跨洞连面。
        if (tube) {
            if (j>0 && j+1<n) {
                triangle(m,ring(0,0),ring(0,j),ring(0,j+1));
                triangle(m,ring(rows,0),ring(rows,j+1),ring(rows,j));
            }
        } else {
            quad(m,ring(rows,j+1),ring(rows,j),ring(rows,j+1,true),ring(rows,j,true));
        }
    }
}

template<class Mesh>
void record_strip(Mesh &m,size_t stream,size_t v,size_t i) {
    if (i!=m.indices.size()) {
        m.strips.push_back({stream,v,m.positions.size()-v,i,m.indices.size()-i});
    } else {
        m.positions.resize(v); m.normals.resize(v); m.tangents.resize(v); m.uvs.resize(v); m.attributes.resize(v);
    }
}
} // namespace

void WaterfallMesh::build(std::vector<Waterfall> &falls) {
    for (auto &f:falls) summarize(f);
    build(static_cast<const std::vector<Waterfall> &>(falls));
}

void WaterfallMesh::build(const std::vector<Waterfall> &falls) {
    positions.clear(); normals.clear(); tangents.clear(); attributes.clear(); uvs.clear(); uv2s.clear();
    wind_origin.clear();
    indices.clear(); strips.clear();
    dirty_first=dirty_end=0;
    for (const auto &share:allocate(falls)) {
        const size_t v=positions.size(),i=indices.size();
        liquid_strip(*this,falls[share.index],share);
        record_strip(*this,share.index,v,i);
        uv2s.resize(positions.size());
        wind_origin.resize(positions.size());
    }
    vertices_per_strip=strips.empty() ? 0 : int(strips.front().vertex_count);
}

void WaterfallMesh::apply_wind(double vx,double vz) {
    for (size_t i=0;i<positions.size();++i) {
        const auto &p=wind_origin[i];
        const auto offset=wind_offset(vx,vz,p.nx,p.nz,p.shore_x,p.shore_z,p.seconds);
        positions[i][0]=p.x+offset[0];
        positions[i][2]=p.z+offset[1];
    }
}

void WaterfallMesh::update_attributes(const std::vector<Waterfall> &falls) {
    dirty_first=attributes.size();
    dirty_end=0;
    for (const auto &strip:strips) {
        const auto &f=falls[strip.stream_index];
        const auto first=strip.vertex_offset,end=first+strip.vertex_count;
        if (!f.flight.tracked && attributes[first][2]==float(f.strength) && attributes[first][3]==float(f.lift)) continue;
        dirty_first=std::min(dirty_first,first);
        dirty_end=end;
        for (size_t v=first;v<end;++v) {
            if (f.flight.tracked) attributes[v][1]=f.flight.breakup(uvs[v][1]/std::max(1.e-12f,uvs[end-1][1]));
            attributes[v][2]=float(f.strength);
            attributes[v][3]=float(f.lift);
        }
    }
    if (!dirty_end) dirty_first=0;
}

void WaterfallMistMesh::build(const std::vector<FreeFallStream> &streams,const MistBuildParams &params) {
    positions.clear(); normals.clear(); tangents.clear(); uvs.clear(); attributes.clear(); indices.clear(); strips.clear();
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
        const auto breakup=waterfall_breakup(f);
        const auto cols=section(f,tube ? 1 : (loop ? segments : n),breakup);
        const double perimeter=loop ? cols.back().u+distance(cols.back().p,cols.front().p) : cols.back().u;
        const double start=std::max(f.flight.spray_top,breakup.onset_m);
        const double extent=f.flight.tracked?f.flight.spray_front:fall_height(f);
        const double width=tube ? 2.*f.radius_m : std::max(f.width,perimeter);
        const double strength=f.strength>0 ? f.strength : intensity(f.flow,f.reference);
        const double amount=std::sqrt(f.flow/(f.flow+4.));
        const bool open=free_sheet(f);
        // 两翼扩散角各约 3.1°～7.1°，闭环与受限列不能横穿对壁。
        const double spread=open || tube ? .11+.14*amount : 0.;
        double tx=cols.back().p.x-cols.front().p.x,tz=cols.back().p.z-cols.front().p.z;
        normalize(tx,tz);
        // 不加面数。前半行数给液雾交接，余下用增长的行距铺到落点。
        const double join=std::clamp(1.5*breakup.break_m,start,extent);
        const int dense=join==extent ? rows : rows/2;
        for (int i=0;i<=rows;++i) {
            const bool near_lip=i<=dense && dense>0;
            const double u_row=near_lip ? double(i)/dense : double(i-dense)/(rows-dense);
            const double fraction=u_row*(.4+.6*u_row);
            const double down=near_lip ? start+fraction*(join-start) :
                (dense ? join : start)+fraction*(extent-(dense ? join : start));
            const double t=(down-start)/(extent-start);
            const double air=down-start;
            const double extra=spread*air*smooth(air/std::max(1.,breakup.break_m-start));
            for (int j=0;j<n;++j) {
                const double u=double(j)/segments;
                const int col_j=tube ? 0 : (loop && j==segments ? 0 : j);
                const auto &col=cols[col_j];
                const auto &p=col.p;
                const auto s=col.path.at(down);
                const auto rain=col.path.at(down,true);
                const double seconds=std::max(0.,rain.time-col.path.onset_time);
                const auto wind=wind_offset(params.wind_x,params.wind_z,tube ? 0. : p.nx,tube ? 0. : p.nz,
                                            tz,-tx,spread ? col.path.wind_seconds(s) : 0.);
                const double side=(u-.5)*((tube ? width : 0.)+extra);
                const double dx=(tube ? -p.nz : tx)*side;
                const double dz=(tube ? p.nx : tz)*side;
                const double out=s.out-std::min(0.,dx*p.nx+dz*p.nz);
                positions.push_back({float(p.x+p.nx*out+dx+wind[0]),
                                     float(p.y-down+f.lift*(1.-smooth(breakup.progress(down)/.55))),
                                     float(p.z+p.nz*out+dz+wind[1])});
                if (f.flight.tracked) {
                    const auto &r=f.flight;
                    // 各粒径组已经积分过局地风，不能再叠加相机位置的第二股风。
                    const double t0=(down-r.spray_top)/(r.spray_front-r.spray_top);
                    positions.back()={float(p.x+r.spray_tail_x+(r.spray_x-r.spray_tail_x)*t0+dx),
                        float(p.y-down),float(p.z+r.spray_tail_z+(r.spray_z-r.spray_tail_z)*t0+dz)};
                }
                normals.push_back({float(p.nx),0.f,float(p.nz)});
                tangents.push_back({float(-p.nz),0.f,float(p.nx),1.f});
                // 插值米制横距和本行全宽，到片元再相除。两段宽的梯形也没有对角线折痕。
                const double lateral=tube ? side : loop ? (j==segments ? perimeter : col.u) :
                                           col.u-.5*perimeter+side;
                uvs.push_back({float(lateral),float(seconds)});
                attributes.push_back({float(loop ? u : -((tube ? width : perimeter)+extra)),float(t),
                                      float(strength),float(f.flight.tracked?f.flight.mist+f.flight.drops:.14+.86*amount)});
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
        const float density=f.flight.tracked?float(f.flight.mist+f.flight.drops):attributes[first][3];
        if (attributes[first][2]==strength && attributes[first][3]==density) continue;
        if (!dirty_end) dirty_first=first;
        dirty_end=first+strip.vertex_count;
        for (size_t i=first;i<dirty_end;++i) {
            attributes[i][2]=strength;
            attributes[i][3]=density;
        }
    }
}

bool WaterfallBatch::same_sections(const WaterfallFlow &published,bool &unchanged) const {
    const auto &v=field.falls;
    if (v.size()!=published.falls.size()) return false;
    unchanged=true;
    for (size_t i=0;i<v.size();++i) {
        const auto &a=v[i],&b=published.falls[i];
        if (!a.flight.matches(b.flight) || a.island!=b.island || a.reach!=b.reach || a.kind!=b.kind || a.radius_m!=b.radius_m ||
            a.x!=b.x || a.y!=b.y || a.z!=b.z || a.nx!=b.nx || a.nz!=b.nz || a.width!=b.width ||
            a.speed!=b.speed || a.drop!=b.drop || a.max_reach_m!=b.max_reach_m || a.closed_loop!=b.closed_loop ||
            a.lip.size()!=b.lip.size() || (!a.lip.empty() &&
                std::memcmp(a.lip.data(),b.lip.data(),a.lip.size()*sizeof(StreamLipPoint)))) return false;
        unchanged&=a.measured==b.measured && a.flow==b.flow && a.strength==b.strength && a.lift==b.lift &&
            a.flight.core==b.flight.core && a.flight.mist==b.flight.mist;
    }
    return true;
}

WaterfallBatch::Change WaterfallBatch::refresh_attributes(const WaterfallFlow &published) {
    auto &current=field.falls;
    for (size_t i=0;i<current.size();++i) {
        auto &a=current[i];
        const auto &b=published.falls[i];
        a.strength=b.strength; a.flow=b.flow; a.lift=b.lift; a.measured=b.measured;
        a.flux=b.flux; a.landing=b.landing; a.liquid_end_frac=b.liquid_end_frac;
        a.flight.core=b.flight.core; a.flight.drops=b.flight.drops; a.flight.mist=b.flight.mist;
        a.flight.volume=b.flight.volume; a.flight.broken=b.flight.broken;
    }
    mesh.update_attributes(current);
    return mesh.dirty_end ? Change::attributes : Change::none;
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
