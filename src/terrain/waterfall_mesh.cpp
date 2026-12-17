#include "waterfall_mesh.h"
#include "dynamic_water_runtime.h"
#include "island_body_view.h"
#include <algorithm>
#include <cmath>

namespace swe {
namespace {
constexpr double spill_threshold=.05; // m³/s，同一段溢口合计
constexpr int budget=3500;
constexpr double pi=3.141592653589793;
double intensity(double flow,double reference) {
    return flow<=0 ? 0. : std::log1p(flow/std::max(spill_threshold,reference))/std::log(2.);
}
double distance2(const Waterfall &a,double x,double z) {
    return (a.x-x)*(a.x-x)+(a.z-z)*(a.z-z);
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
        const double x=a.x+lo*dx,z=a.z+lo*dz;
        const double nx=coast(x-1,z)-coast(x+1,z),nz=coast(x,z-1)-coast(x,z+1);
        const double len=std::hypot(nx,nz);
        if (len<1.e-6) continue;
        const double width=a.w_bf_m+lo*(b.w_bf_m-a.w_bf_m);
        const double flow=extended ? q[j]+lo*(q[j+1]-q[j]) : q[j];
        if (!(flow>0 && width>0)) continue;
        const double stage=extended ? h[j]+lo*(h[j+1]-h[j]) : h[j];
        const double y=std::max(stage,body.sample_hydraulic_surface(x,z).ground_y);
        falls.push_back({snapshot.island,r.id,x,z,y,nx/len,nz/len,width,a.q_mean_m3s,
                         flow,intensity(flow,a.q_mean_m3s)});
    }
}

void WaterfallMesh::build(const std::vector<Waterfall> &falls) {
    positions.clear(); normals.clear(); attributes.clear(); indices.clear();
    vertices_per_strip=0;
    if (falls.empty()) return;
    // 默认横向三格、纵向二十段。出口密集时先降横向分段，再按总预算分配纵向段。
    const int strips=std::min(int(falls.size()),budget/2);
    const int across=std::clamp(budget/(strips*36),1,3);
    const int rows=std::min(20,budget/(2*across*strips));
    vertices_per_strip=(rows+1)*(across+1);
    positions.reserve(strips*vertices_per_strip);
    normals.reserve(strips*vertices_per_strip);
    attributes.reserve(strips*vertices_per_strip);
    indices.reserve(strips*rows*across*6);
    for (int k=0;k<strips;++k) {
        const auto &f=falls[k];
        const double height=120.+std::min(120.,4.*f.width);
        const double reach=std::clamp(.4*f.width,4.,14.);
        // 以坠落时间参数化：初段抛出后水平速度衰减，重力方向保持抛物线。
        // 顶部回搭一格，覆盖陆侧收口与真实崖缘之间的距离。
        for (int i=0;i<=rows;++i) {
            const double t=double(i)/rows, e=std::exp(-7.*t);
            const double out=reach*(1.-e)-2.,drop=height*t*t;
            const double dn=2.*height*t,dy=7.*reach*e,norm=std::hypot(dn,dy);
            for (int j=0;j<=across;++j) {
                const double u=double(j)/across;
                const double side=(u-.5)*f.width*(1.+.18*t);
                const double bulge=out+.035*f.width*std::sin(pi*u);
                positions.push_back({float(f.x+bulge*f.nx-side*f.nz),float(f.y-drop),float(f.z+bulge*f.nz+side*f.nx)});
                normals.push_back({float(dn*f.nx/norm),float(dy/norm),float(dn*f.nz/norm)});
                const int a=int(attributes.size());
                attributes.push_back({float(u),float(t),float(f.strength),float(f.lift)});
                if (i==rows || j==across) continue;
                const int b=a+across+1;
                indices.insert(indices.end(),{a,b,a+1,a+1,b,b+1});
            }
        }
    }
}

void WaterfallMesh::update_attributes(const std::vector<Waterfall> &falls) {
    dirty_first=attributes.size();
    dirty_end=0;
    for (size_t i=0;i<attributes.size();i+=vertices_per_strip) {
        const auto &f=falls[i/vertices_per_strip];
        if (attributes[i][2]==float(f.strength) && attributes[i][3]==float(f.lift)) continue;
        dirty_first=std::min(dirty_first,i);
        dirty_end=i+vertices_per_strip;
        for (int j=0;j<vertices_per_strip;++j) {
            attributes[i+j][2]=float(f.strength);
            attributes[i+j][3]=float(f.lift);
        }
    }
}

void WaterfallFlow::retain_outlets(const std::vector<RimOutlet> &outlets) {
    // 改地不推进时钟。只撤掉已封闭或改高的溢口，保留未触及水幕及其挂帘计时。
    const auto closed=[&](const Waterfall &f) {
        return f.reach<0 && std::none_of(outlets.begin(),outlets.end(),[&](const auto &o) {
            return o.x==f.x && o.z==f.z && o.sill_m==f.y && o.nx==f.nx && o.nz==f.nz;
        });
    };
    falls.erase(std::remove_if(falls.begin(),falls.end(),closed),falls.end());
    spills.erase(std::remove_if(spills.begin(),spills.end(),[&](const Spill &s){return closed(s.fall);}),spills.end());
}

void WaterfallFlow::update(int island,const std::vector<RimOutlet> &outlets,
                           double time,const DynamicWaterSnapshot *fine) {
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
    for (const auto &o:outlets) {
        const double flow=std::max(0.,o.flow_m3s);
        if (!flow && !(rewind && o.volume_m3)) continue;
        Waterfall *nearest=nullptr;
        double best=1.e30;
        for (auto &f:falls) {
            if (f.island!=island) continue;
            const double d=distance2(f,o.x,o.z);
            const double radius=std::max(4.,f.width*.75+2.);
            if (d<=radius*radius && d<best) {nearest=&f;best=d;}
        }
        if (nearest) {
            if (!nearest->measured) {nearest->measured=true;nearest->flow=0.;}
            nearest->flow+=flow;
            continue;
        }
        if (flow<spill_threshold) continue;
        // 2 m 相邻台阶合为一条窄帘。非河口只认实际流出，短脉冲不挂帘。
        auto it=std::find_if(spills.begin(),spills.end(),[&](const Spill &s){
            return distance2(s.fall,o.x,o.z)<=16.;
        });
        if (it==spills.end()) {
            if ((!o.nx && !o.nz) || spills.size()>=size_t(budget/2)) continue;
            spills.push_back({{island,-1,o.x,o.z,o.sill_m,double(o.nx),double(o.nz),4.,spill_threshold,
                               flow,0.,0.,true}});
        } else it->fall.flow+=flow;
    }
    const double blend=rewind ? 1. : -std::expm1(-dt/.35);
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
        if (fine && f.flow>0) {
            const int k=fine->index_at(f.x-2.*f.nx,f.z-2.*f.nz);
            if (k>=0 && fine->land[k] && fine->depth_m[k]>0)
                f.lift+=blend*(fine->bed_y[k]+fine->depth_m[k]-f.y-f.lift);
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
        if (next==fresh.size() || f.reach!=fresh[next].reach || f.x!=fresh[next].x || f.z!=fresh[next].z) {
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
