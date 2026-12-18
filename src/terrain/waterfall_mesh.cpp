#include "waterfall_mesh.h"
#include "dynamic_water_runtime.h"
#include "island_body_view.h"
#include <algorithm>
#include <cmath>

namespace swe {
namespace {
constexpr double cell_spill_threshold=.08; // m³/s，单 2 m 外排面最小流量，过滤干岸细流
constexpr double spill_threshold=.20; // m³/s，同法向连续湿格合并后的起挂门槛
constexpr int budget=3500;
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
} // namespace

void WaterfallFlow::add_island(const IslandBodySnapshot &snapshot) {
    const auto &body=*snapshot.body;
    const auto coast=[&](double x,double z) {return body.sample_hydraulic_surface(x,z).coast_dist_m;};
    for (const auto &r:body.reaches) {
        const auto &s=r.stations;
        if (!r.exits_island() || s.size()<2 || size_t(r.id)>=snapshot.water.reach_flow_m3s.size()) continue;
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
            if (!hsf.land) continue;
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
        if (best_lo>=0) {
            for (int i=best_lo;i<=best_hi;++i) {
                wet_area+=scan_depth[i]*step_m;
                wet_stage=std::max(wet_stage,scan_stage[i]);
            }
            const double s_lo=-half_scan+best_lo*step_m,s_hi=-half_scan+best_hi*step_m;
            width=std::clamp((s_hi-s_lo)+step_m,std::min(bankfull,1.8),bankfull);
            const double mid_s=.5*(s_lo+s_hi);
            if (std::abs(mid_s)<.4*bankfull) {
                const double sx=x+mid_s*tx,sz=z+mid_s*tz;
                double c_lo=-4.,c_hi=4.;
                if (coast(sx+c_lo*nx,sz+c_lo*nz)>0 && coast(sx+c_hi*nx,sz+c_hi*nz)<=0) {
                    for (int k=0;k<14;++k) {
                        const double mid=.5*(c_lo+c_hi);
                        if (coast(sx+mid*nx,sz+mid*nz)>0) c_lo=mid; else c_hi=mid;
                    }
                    x=sx+c_lo*nx; z=sz+c_lo*nz;
                }
            }
            if (wet_stage>-1.e17) y=std::max(wet_stage,body.sample_hydraulic_surface(x,z).ground_y);
            if (wet_area>.2) speed=std::clamp(flow/wet_area,.5,6.5);
        }
        const double drop=cliff_drop_from_body(body,x,z,nx,nz,y,width,true);
        falls.push_back({snapshot.island,r.id,x,z,y,nx,nz,width,a.q_mean_m3s,
                         flow,intensity(flow,a.q_mean_m3s),0.,false,drop,speed});
    }
}

void WaterfallMesh::build(const std::vector<Waterfall> &falls) {
    positions.clear(); normals.clear(); attributes.clear(); indices.clear();
    vertices_per_strip=0;
    if (falls.empty()) return;
    // 轻量闭合双层拱壳 + 侧裙：每行形成闭合环截面，消除纸片中空与崖下仰视漏天。
    // 严格遵守全岛 3500 三角形与单 Draw Call 预算；密集溢口时逐级缩减环分段和纵向段。
    const int strips=std::min(int(falls.size()),budget/16);
    if (strips<=0) return;
    const int ring_segs=strips<=22 ? 8 : strips<=45 ? 6 : 4;
    const int rows=std::clamp(budget/(2*ring_segs*strips),2,13);
    vertices_per_strip=(rows+1)*(ring_segs+1);
    positions.reserve(size_t(strips)*vertices_per_strip);
    normals.reserve(size_t(strips)*vertices_per_strip);
    attributes.reserve(size_t(strips)*vertices_per_strip);
    indices.reserve(size_t(strips)*rows*ring_segs*6);

    // 预计算闭合扁椭圆环的相对横向、厚度坐标与单位外法线权重。
    struct RingSample { double s,d,sin_a,cos_a,u; };
    std::vector<RingSample> ring(size_t(ring_segs)+1);
    for (int j=0;j<=ring_segs;++j) {
        const double u=2.*double(j)/ring_segs;
        const double theta=-.5*pi+pi*u;
        const double sin_a=std::sin(theta),cos_a=std::cos(theta);
        const double s=std::copysign(std::pow(std::abs(sin_a),.78),sin_a);
        ring[size_t(j)]={s,cos_a,sin_a,cos_a,u};
    }

    for (int k=0;k<strips;++k) {
        const auto &f=falls[k];
        const double height=f.drop>0. ? f.drop : (120.+std::min(120.,4.*f.width));
        const double q_unit=std::max(.02,std::max(f.flow,f.reference)/std::max(1.,f.width));
        const double v_exit=f.speed>.2 ? std::clamp(f.speed,.5,7.) : std::clamp(std::cbrt(gravity*q_unit),.5,4.5);
        // 水平抛距随流速与尺度缩放：细水贴壁，大水抛射；洞口瀑布限幅避免穿透对壁或呈粗管状。
        const double reach=f.reach>=0 ?
            std::clamp(.6+1.35*v_exit+.08*f.width,1.4,10.5) :
            std::clamp(.4+.65*v_exit,.8,2.4);
        double thick0=std::clamp(.34+.22*std::sqrt(q_unit)+.024*f.width,.40,1.60);
        if (f.reach<0) thick0=std::min(thick0,std::max(.32,.28*f.width));
        const double t_total=std::sqrt(2.*height/gravity);
        constexpr double tau_drag=.80;
        const double tx=-f.nz,tz=f.nx;

        for (int i=0;i<=rows;++i) {
            const double t=std::pow(double(i)/rows,1.25);
            const double tau=t*t_total;
            const double e=std::exp(-tau/tau_drag);
            const double out_c=reach*(1.-e);
            const double drop_c=height*t*t;
            // 沿真实弹道求单位切向与外法向 (P_n, P_y)：顶缘垂直朝上，下坠后转向崖外。
            const double dout=(reach/tau_drag)*e;
            const double ddrop=gravity*tau;
            const double norm=std::max(1.e-6,std::hypot(dout,ddrop));
            const double p_n=ddrop/norm,p_y=dout/norm;
            const double half_w=.5*f.width*(1.+.24*t);
            const double half_t=.5*thick0*(1.+.45*t);
            const double top_fade=1.-std::min(1.,t*3.5);
            const double crest_fade=1.-std::min(1.,t*7.);
            const double max_lap=f.reach>=0 ? std::min(1.4,.05*f.width) : .22;

            for (int j=0;j<=ring_segs;++j) {
                const auto &rs=ring[size_t(j)];
                const double side=rs.s*half_w;
                // 严禁把顶缘往干土回拉出界：仅在湿槽核心区轻覆河面衔接，两侧端角 (|s|=1) 严格归零不侵干岸。
                const double center_w=std::pow(std::max(0.,1.-rs.s*rs.s),1.5);
                const double wet_center_lap=rs.d>0. ? -max_lap*rs.d*center_w*crest_fade : 0.;
                // 背面/内底深贴入崖壁岩缘封堵仰视缝隙，消除崖下仰视顶弯漏天月牙。
                const double back_tuck=rs.d<0. ? -1.35*(-rs.d)*top_fade : 0.;
                const double out_pos=out_c+half_t*rs.d*p_n+wet_center_lap+back_tuck;
                const double crest_lift=rs.d>0. ? .12*rs.d*crest_fade : .20*(-rs.d)*top_fade*p_y;
                const double y_pos=f.y-drop_c-.5*thick0*p_y+half_t*rs.d*p_y+crest_lift;

                const double px=f.x+out_pos*f.nx+side*tx;
                const double pz=f.z+out_pos*f.nz+side*tz;
                const double ns=half_t*rs.sin_a,nd=half_w*rs.cos_a;
                const double n_len=std::max(1.e-6,std::hypot(ns,nd));
                const double u_ns=ns/n_len,u_nd=nd/n_len;
                const double vx=u_nd*p_n*f.nx+u_ns*tx;
                const double vy=u_nd*p_y;
                const double vz=u_nd*p_n*f.nz+u_ns*tz;
                const double vlen=std::max(1.e-6,std::sqrt(vx*vx+vy*vy+vz*vz));

                positions.push_back({float(px),float(y_pos),float(pz)});
                normals.push_back({float(vx/vlen),float(vy/vlen),float(vz/vlen)});
                const int a=int(attributes.size());
                attributes.push_back({float(rs.u),float(t),float(f.strength),float(f.lift)});
                if (i==rows || j==ring_segs) continue;
                const int b=a+ring_segs+1;
                indices.insert(indices.end(),{a,b,a+1,a+1,b,b+1});
            }
        }
    }
}

void WaterfallMesh::update_attributes(const std::vector<Waterfall> &falls) {
    dirty_first=attributes.size();
    dirty_end=0;
    if (vertices_per_strip<=0) return;
    for (size_t i=0;i<attributes.size();i+=size_t(vertices_per_strip)) {
        const auto &f=falls[i/size_t(vertices_per_strip)];
        if (attributes[i][2]==float(f.strength) && attributes[i][3]==float(f.lift)) continue;
        dirty_first=std::min(dirty_first,i);
        dirty_end=i+size_t(vertices_per_strip);
        for (int j=0;j<vertices_per_strip;++j) {
            attributes[i+size_t(j)][2]=float(f.strength);
            attributes[i+size_t(j)][3]=float(f.lift);
        }
    }
}

void WaterfallFlow::retain_outlets(const std::vector<RimOutlet> &outlets) {
    // 改地不推进时钟。只撤掉已封闭或改高的溢口，保留未触及水幕及其挂帘计时。
    const auto closed=[&](const Waterfall &f) {
        if (f.reach>=0) return false;
        const double tx=-f.nz,tz=f.nx;
        return std::none_of(outlets.begin(),outlets.end(),[&](const auto &o) {
            if (double(o.nx)!=f.nx || double(o.nz)!=f.nz) return false;
            const double dx=o.x-f.x,dz=o.z-f.z;
            return std::abs(dx*f.nx+dz*f.nz)<=1.1 && std::abs(dx*tx+dz*tz)<=.5*f.width+1.5 &&
                   std::abs(o.sill_m-f.y)<=4.5;
        });
    };
    falls.erase(std::remove_if(falls.begin(),falls.end(),closed),falls.end());
    spills.erase(std::remove_if(spills.begin(),spills.end(),[&](const Spill &s){return closed(s.fall);}),spills.end());
}

void WaterfallFlow::update(int island,const std::vector<RimOutlet> &outlets,
                           double time,const DynamicWaterSnapshot *fine,
                           const skyisle::island::IslandBody3D *body) {
    // 所有时间常数只控制表现。暂停、反复接收同一帧不能累积溢流时长。
    const double dt=std::max(0.,time-last_s);
    const bool rewind=time<last_s;
    last_s=time;
    if (!rewind && dt==0) return;
    if (rewind) spills.clear();
    for (auto &f:falls) if (f.island==island) {
        if (rewind) f.measured=false;
        if (fine && fine->audit.steps && fine->index_at(f.x,f.z)>=0) f.measured=true;
        if (f.measured || f.reach<0) f.flow=0;
    }
    for (auto &s:spills) s.fall.flow=0;

    struct ActiveOutlet {
        const RimOutlet *o;
        double flow,perp,tang,surface_y,speed;
    };
    std::vector<ActiveOutlet> unclaimed;
    unclaimed.reserve(outlets.size());

    for (const auto &o:outlets) {
        const double flow=std::max(0.,o.flow_m3s);
        if (!flow && !(rewind && o.volume_m3)) continue;
        Waterfall *nearest=nullptr;
        double best=1.e30;
        for (auto &f:falls) {
            if (f.island!=island || f.reach<0) continue;
            if ((o.nx || o.nz) && double(o.nx)*f.nx+double(o.nz)*f.nz<-.2) continue;
            const double d=distance2(f,o.x,o.z);
            const double radius=std::max(4.,f.width*.65+2.);
            if (d<=radius*radius && d<best) {nearest=&f;best=d;}
        }
        if (nearest) {
            if (!nearest->measured) {nearest->measured=true;nearest->flow=0.;}
            nearest->flow+=flow;
            continue;
        }
        if ((!o.nx && !o.nz) || (flow<cell_spill_threshold && !(rewind && o.volume_m3))) continue;
        double surf_y=o.sill_m,spd=0.;
        if (fine) {
            const int k=fine->index_at(o.x-double(o.nx),o.z-double(o.nz));
            if (k>=0) {
                if (!fine->land[k] || fine->depth_m[k]<.03) continue;
                surf_y=fine->bed_y[k]+fine->depth_m[k];
                spd=std::max(0.,fine->vx_m_s[k]*double(o.nx)+fine->vz_m_s[k]*double(o.nz));
            }
        }
        const double nx=double(o.nx),nz=double(o.nz);
        const double tx=-nz,tz=nx;
        unclaimed.push_back({&o,flow,o.x*nx+o.z*nz,o.x*tx+o.z*tz,surf_y,spd});
    }

    // 按同法向、同崖线、切向相邻 2 m 格连续合并新溢口，避免碎片贴纸和干岸越界。
    std::sort(unclaimed.begin(),unclaimed.end(),[](const ActiveOutlet &a,const ActiveOutlet &b) {
        if (a.o->nx!=b.o->nx) return a.o->nx<b.o->nx;
        if (a.o->nz!=b.o->nz) return a.o->nz<b.o->nz;
        const int pa=int(std::llround(a.perp*.5)),pb=int(std::llround(b.perp*.5));
        if (pa!=pb) return pa<pb;
        return a.tang<b.tang;
    });

    const double blend=rewind ? 1. : -std::expm1(-dt/.35);
    size_t idx=0;
    while (idx<unclaimed.size()) {
        size_t end=idx+1;
        while (end<unclaimed.size()) {
            const auto &prev=unclaimed[end-1],&cur=unclaimed[end];
            if (cur.o->nx!=prev.o->nx || cur.o->nz!=prev.o->nz) break;
            if (std::abs(cur.perp-prev.perp)>1.0 || (cur.tang-prev.tang)>2.5 ||
                std::abs(cur.o->sill_m-prev.o->sill_m)>2.5) break;
            ++end;
        }
        double run_flow=0.,sum_perp=0.,sum_y=0.,sum_spd=0.,w_flow=0.;
        bool any_vol=false;
        for (size_t i=idx;i<end;++i) {
            const double w=std::max(1.e-4,unclaimed[i].flow);
            run_flow+=unclaimed[i].flow;
            sum_perp+=unclaimed[i].perp;
            sum_y+=unclaimed[i].surface_y*w;
            sum_spd+=unclaimed[i].speed*w;
            w_flow+=w;
            any_vol=any_vol || unclaimed[i].o->volume_m3>0.;
        }
        if (run_flow>=spill_threshold || (rewind && any_vol)) {
            const double nx=double(unclaimed[idx].o->nx),nz=double(unclaimed[idx].o->nz);
            const double tx=-nz,tz=nx;
            const double tang_lo=unclaimed[idx].tang-1.,tang_hi=unclaimed[end-1].tang+1.;
            const double mid_perp=sum_perp/double(end-idx);
            const double mid_tang=.5*(tang_lo+tang_hi);
            const double cx=mid_perp*nx+mid_tang*tx;
            const double cz=mid_perp*nz+mid_tang*tz;
            const double run_width=std::max(1.6,(tang_hi-tang_lo)-.30);
            const double run_y=sum_y/w_flow;
            const double run_spd=sum_spd/w_flow;
            const double run_drop=body ? cliff_drop_from_body(*body,cx,cz,nx,nz,run_y,run_width,false) : 0.;

            Waterfall *matched=nullptr;
            double best_d=1.e30;
            for (auto &f:falls) {
                if (f.island!=island || f.reach>=0 || f.nx!=nx || f.nz!=nz) continue;
                const double dx=f.x-cx,dz=f.z-cz;
                const double dp=std::abs(dx*nx+dz*nz),dtang=std::abs(dx*tx+dz*tz);
                if (dp<=1.5 && dtang<=.5*(f.width+run_width)+1.5 && dtang<best_d) {
                    matched=&f; best_d=dtang;
                }
            }
            if (matched) {
                matched->flow+=run_flow;
                if (std::abs(run_width-matched->width)>=1.5 || best_d>=1.5) {
                    matched->x=cx; matched->z=cz; matched->width=run_width;
                    matched->y=run_y; matched->lift=0.;
                    if (run_drop>0.) matched->drop=run_drop;
                    if (run_spd>0.) matched->speed=run_spd;
                } else {
                    matched->lift+=blend*(run_y-matched->y-matched->lift);
                }
            } else {
                auto it=std::find_if(spills.begin(),spills.end(),[&](const Spill &s) {
                    if (s.fall.nx!=nx || s.fall.nz!=nz) return false;
                    const double dx=s.fall.x-cx,dz=s.fall.z-cz;
                    return std::abs(dx*nx+dz*nz)<=1.5 && std::abs(dx*tx+dz*tz)<=.5*(s.fall.width+run_width)+1.5;
                });
                if (it==spills.end()) {
                    if (spills.size()<size_t(budget/8))
                        spills.push_back({{island,-1,cx,cz,run_y,nx,nz,run_width,spill_threshold,
                                           run_flow,0.,0.,true,run_drop,run_spd}});
                } else {
                    it->fall.flow+=run_flow;
                    it->fall.x=cx; it->fall.z=cz; it->fall.width=run_width;
                    it->fall.y=run_y;
                    if (run_drop>0.) it->fall.drop=run_drop;
                    if (run_spd>0.) it->fall.speed=run_spd;
                }
            }
        }
        idx=end;
    }

    for (auto &s:spills) {
        if (s.fall.flow<spill_threshold) {s.age=-1.;continue;}
        s.age+=dt;
        if (s.age>=.3) {
            falls.push_back(s.fall);
            s.age=-1.;
        }
    }
    spills.erase(std::remove_if(spills.begin(),spills.end(),[](const Spill &s){return s.age<0;}),spills.end());
    for (auto &f:falls) {
        if (!f.measured || f.island!=island) continue;
        const double target=intensity(f.flow,f.reference);
        f.strength+=blend*(target-f.strength);
        if (std::abs(target-f.strength)<1.e-4) f.strength=target;
        if (fine && f.reach>=0 && f.flow>0) {
            const double tx=-f.nz,tz=f.nx;
            double best_level=-1.e18;
            for (const double frac:{-.30,-.15,0.,.15,.30}) {
                for (const double back:{1.5,3.0}) {
                    const double sx=f.x-back*f.nx+frac*f.width*tx;
                    const double sz=f.z-back*f.nz+frac*f.width*tz;
                    const int k=fine->index_at(sx,sz);
                    if (k>=0 && fine->land[k] && fine->depth_m[k]>=.02) {
                        best_level=std::max(best_level,fine->bed_y[k]+fine->depth_m[k]);
                        break;
                    }
                }
            }
            if (best_level>-1.e17) f.lift+=blend*(best_level-f.y-f.lift);
        }
    }
    const auto dead=std::remove_if(falls.begin(),falls.end(),[](const Waterfall &f){
        return f.reach<0 && f.strength==0 && f.flow==0;
    });
    falls.erase(dead,falls.end());
}

// 主线程只取最后接受的水幕列表。即使中间跳过多帧，也按当前几何身份判断是否重建。
WaterfallBatch::Change WaterfallBatch::accept(int island,const WaterfallFlow &published) {
    auto &falls=field.falls;
    const auto &fresh=published.falls;
    size_t next=0;
    for (auto &f:falls) {
        if (f.island!=island) continue;
        if (next==fresh.size() || f.reach!=fresh[next].reach ||
            std::abs(f.x-fresh[next].x)>1.e-4 || std::abs(f.z-fresh[next].z)>1.e-4 ||
            std::abs(f.y-fresh[next].y)>1.e-4 || std::abs(f.width-fresh[next].width)>1.e-4 ||
            std::abs(f.drop-fresh[next].drop)>1.e-4) {
            next=fresh.size()+1;
            break;
        }
        f=fresh[next++];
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
