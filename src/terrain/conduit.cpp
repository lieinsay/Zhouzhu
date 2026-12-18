#include "conduit.h"

#include "island_bed_sampler.h"
#include "island_body_view.h"
#include "macro_geology.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace swe {
namespace {
namespace ib=skyisle::island;
constexpr double pi=3.14159265358979323846,gravity=9.81,dx=HydraulicTable::fine_m;
constexpr double roughness=.045; // island_body_network.hpp 岩溶底槽的 Manning n

double center(double x) {return dx*(std::floor(x/dx)+.5);}
void require(bool ok,const char *message) {if (!ok) throw std::domain_error(message);}

double distance(const ib::SubsurfaceNode &a,const ib::SubsurfaceNode &b) {
    return std::hypot(a.x-b.x,a.y-b.y,a.z-b.z);
}

// 椭圆截面的弓形湿面积。用真实上下限截取，干节点不从饱和标志、年均流量或天气借水。
double wet_area(const ib::SubsurfaceNode &p) {
    if (p.water_depth_m<=0) return 0.;
    const double a=std::acos(std::clamp(1.-p.water_depth_m/p.ry_m,-1.,1.));
    return p.rx_m*p.ry_m*(a-std::sin(a)*std::cos(a));
}

double friction(const ib::SubsurfaceNode &p,double area) {
    if (!(area>0)) return 0.;
    const double half=std::acos(std::clamp(1.-p.water_depth_m/p.ry_m,-1.,1.));
    double perimeter=0;
    constexpr int samples=32;
    for (int j=0;j<samples;++j) {
        const double a=half*(j+.5)/samples;
        perimeter+=std::hypot(p.rx_m*std::cos(a),p.ry_m*std::sin(a));
    }
    perimeter*=2*half/samples;
    const double radius=area/perimeter;
    return std::pow(roughness/(area*std::pow(radius,2./3.)),2.);
}

const ib::SubsurfaceCavity &source(const ib::IslandBody3D &body,int id) {
    for (auto &c:body.cavities) if (c.id==id) return c;
    throw std::domain_error("CND1 unknown cavity");
}

uint32_t closest(const ib::SubsurfaceCavity &cv,double x,double y,double z) {
    double best=std::numeric_limits<double>::infinity();
    uint32_t result=0;
    for (uint32_t i=1;i<cv.nodes.size();++i) {
        const auto &a=cv.nodes[i-1],&b=cv.nodes[i];
        const double u=b.x-a.x,v=b.y-a.y,w=b.z-a.z;
        const double f=std::clamp(((x-a.x)*u+(y-a.y)*v+(z-a.z)*w)/std::max(1.e-12,u*u+v*v+w*w),0.,1.);
        const double d=std::hypot(x-a.x-u*f,y-a.y-v*f,z-a.z-w*f);
        if (d<best) {best=d;result=f<.5?i-1:i;}
    }
    return result;
}

void book(Conduit &c,ConduitPortal &p,double amount,double dt,const PortWrite &write) {
    p.flow_m3s=amount/dt;
    if (p.drain) {
        require(amount<=0,"CND1 inflow from void");
        p.removed_m3-=amount;
        c.removed_m3-=amount;
    } else {
        if (amount>0) { p.in_m3+=amount; c.in_m3+=amount; }
        else { p.out_m3-=amount; c.out_m3-=amount; }
        if (amount!=0) write(p,-amount);
    }
}
} // namespace

double Conduit::current_m3() const {
    double v=0,roundoff=0;
    for (double s:volumes) accumulate_volume(v,roundoff,s);
    return v;
}
double Conduit::residual_m3() const {
    return std::abs(initial_m3+in_m3-out_m3-removed_m3-current_m3());
}
double ConduitAudit::residual_m3() const {
    return std::abs(initial_m3+in_m3-out_m3-removed_m3-current_m3);
}

ConduitAudit ConduitState::audit() const {
    ConduitAudit a;
    for (const auto &[id,c]:active) {
        a.initial_m3+=c.initial_m3; a.current_m3+=c.current_m3();
        a.in_m3+=c.in_m3; a.out_m3+=c.out_m3; a.removed_m3+=c.removed_m3;
        for (const auto &p:c.portals) if (!p.drain) a.exchange_m3s+=p.flow_m3s;
    }
    return a;
}

void ConduitState::validate() const {
    for (const auto &[id,c]:active) {
        require(id>=0 && c.id==id && c.kind<=2 && !c.volumes.empty(),"CND1 invalid identity");
        for (double v:{c.initial_m3,c.in_m3,c.out_m3,c.removed_m3})
            require(v>=0 && std::isfinite(v),"CND1 invalid ledger");
        for (size_t i=0;i<c.volumes.size();++i) {
            const double v=c.volumes[i];
            require(v>=0 && std::isfinite(v) && (!c.path || v<=c.path->at(i).capacity_m3),"CND1 invalid storage");
        }
        require(std::isfinite(c.initial_m3+c.in_m3) && (!c.path || c.path->size()==c.volumes.size()),
                "CND1 invalid profile");
        size_t first=0;
        for (const auto &p:c.portals) {
            require(p.section>=first && p.section<c.volumes.size() && int(p.type)<=int(PortalType::cut) &&
                    (!p.drain || (!p.in_m3 && !p.out_m3 && p.flow_m3s<=0 && !c.volumes[p.section])) &&
                    p.in_m3<=c.in_m3 && p.out_m3<=c.out_m3 && p.removed_m3<=c.removed_m3 &&
                    p.in_m3>=0 && p.out_m3>=0 && p.removed_m3>=0 &&
                    std::isfinite(p.x+p.z+p.bed+p.pipe_head+p.surface_head+p.flow_m3s+p.in_m3+p.out_m3+p.removed_m3),
                    "CND1 invalid portal");
            first=size_t(p.section)+1;
        }
        require(c.residual_m3()<=1.e-8*std::max(1.,c.initial_m3+c.in_m3),"CND1 unbalanced cavity");
    }
}

Conduit ConduitNetwork::make(const ib::SubsurfaceCavity &cv) {
    require(cv.nodes.size()>=2,"CND1 missing path");
    Conduit c;
    c.id=cv.id;c.kind=cv.kind;
    auto path=std::make_shared<std::vector<ConduitSection>>();
    const auto &nodes=cv.nodes;
    double s=0.,last=0.;
    for (size_t i=0;i<nodes.size();++i) {
        const auto &p=nodes[i];
        const double left=i?distance(nodes[i-1],p):0.;
        const double right=i+1<nodes.size()?distance(p,nodes[i+1]):0.;
        const double length=.5*(left+right);
        require(length>0 && p.rx_m>0 && p.ry_m>0 && p.water_depth_m>=0,"CND1 invalid shape");
        s+=left;
        const double area=wet_area(p),k=friction(p,area);
        // 每个节点持有两侧各半段，整条折线为湿截面对弧长的梯形积分。
        const double capacity=pi*p.rx_m*p.ry_m*length;
        const double initial=area*length;
        path->push_back({p.x,p.z,s,length,p.y-p.ry_m,p.y+p.ry_m,area,capacity,initial,.5*left*(last+k)});
        last=k;
        c.volumes.push_back(initial);
    }
    c.path=std::move(path);
    c.initial_m3=c.current_m3();
    if (cv.open_inlet) c.portals.push_back({0,PortalType::sink,nodes.front().x,nodes.front().z});
    if (cv.open_outlet) c.portals.push_back({uint32_t(nodes.size()-1),PortalType::spring,nodes.back().x,nodes.back().z});
    return c;
}

void ConduitNetwork::configure(const MacroTerrain &t) {
    *this=ConduitNetwork{};
    if (!t.opening || !t.opening->body) return;
    body_=t.opening->body;
    const auto &b=*body_;
    // 只用 ZHY1 同河旁路核对拓扑，不把参考转移流量再次注入。
    if (t.hydro) for (const auto &edge:t.hydro->transfers()) if (edge.cavity>=0) {
        const auto &cv=source(b,edge.cavity);
        const auto &r=b.reaches.at(edge.from);
        require(cv.kind==0 && r.into_cavity==cv.id && r.sink_station==edge.from_station &&
                r.spring_station==edge.to_station,"CND1 mismatched hydro link");
    }
    for (const auto &cv:b.cavities) if (cv.kind==0 && !cv.nodes.empty()) {
        if (cv.open_inlet) endpoints_[TileKey::at(cv.nodes.front().x,cv.nodes.front().z)].push_back(cv.id);
        if (cv.open_outlet) endpoints_[TileKey::at(cv.nodes.back().x,cv.nodes.back().z)].push_back(cv.id);
    }
    auto *bed=dynamic_cast<const IslandBedSampler *>(t.bed.get());
    const auto *edits=bed ? bed->edits() : nullptr;
    if (!edits || edits->empty() || b.buckets.empty()) return;
    edits->visit(edits->bounds(),[&](double x,double z,const MacroEdit &e) {
        const int i=std::clamp(int(std::floor((z-b.z0_m)/b.CHUNK_SIZE_M)),0,b.bucket_rows-1);
        const int j=std::clamp(int(std::floor((x-b.x0_m)/b.CHUNK_SIZE_M)),0,b.bucket_cols-1);
        const auto &ids=b.buckets[size_t(i)*b.bucket_cols+j].cavity_ids;
        if (ids.empty()) return;
        const auto col=MacroGeology::resolve(b,edits,x,z);
        const auto add=[&](const auto &cv,double y) {
            const auto k=closest(cv,x,y,z);
            // 一个管段同一缺口只取最低的有效 2 m 口，贯穿优先；同高按坐标确定次序。
            auto &list=cuts_[cv.id];
            ConduitPortal p{k,PortalType::cut,x,z,col.top_y,col.through_void};
            auto it=std::find_if(list.begin(),list.end(),[&](const auto &q){return q.section==k;});
            if (it==list.end()) list.push_back(p);
            else if (p.drain!=it->drain ? p.drain : std::tie(p.bed,p.x,p.z)<std::tie(it->bed,it->x,it->z)) *it=p;
        };
        if (col.exposed_cavity) add(source(b,col.cavity_id),e.has_top?e.top_m:col.top_y);
        if (!col.through_void) return;
        // 贯穿柱不再有候选顶，按管轴投影回查源空腔，不能将整块空间桶都当成断口。
        for (int cid:ids) {
            const auto &cv=b.cavities.at(cid);
            for (size_t k=1;k<cv.nodes.size();++k) {
                const auto &a=cv.nodes[k-1], &d=cv.nodes[k];
                const double u=d.x-a.x,v=d.z-a.z;
                const double t=std::clamp(((x-a.x)*u+(z-a.z)*v)/std::max(1.e-9,u*u+v*v),0.,1.);
                if (std::hypot(x-a.x-t*u,z-a.z-t*v)>1.14*std::max(a.rx_m,d.rx_m)) continue;
                const double y=a.y+t*(d.y-a.y);
                const auto g=b.sample_geology_3d(x,y,z);
                if (g.cavity_id==cv.id && (g.mat==ib::SUB_CAVE_AIR || g.mat==ib::SUB_CAVE_WATER)) {
                    add(cv,y);break;
                }
            }
        }
    });
    for (const auto &[id,list]:cuts_) activate(id);
}

void ConduitNetwork::activate(int id,const Conduit *prior) {
    if (!prior && state.active.count(id)) return;
    const auto &cv=source(*body_,id);
    auto c=make(cv);
    for (auto &p:c.portals) p.bed=body_->sample_surface(center(p.x),center(p.z)).ground_y;
    if (auto it=cuts_.find(id);it!=cuts_.end()) for (const auto &p:it->second) {
        auto same=std::find_if(c.portals.begin(),c.portals.end(),[&](const auto &q){return q.section==p.section;});
        if (same==c.portals.end()) c.portals.push_back(p);
        else *same=p;
    }
    std::sort(c.portals.begin(),c.portals.end(),[](const auto &a,const auto &b){return a.section<b.section;});
    // 裂隙矿片不是整个充水大厅。只在实际截露的格心量到同一晶洞的顶板，
    // 以一格的实际开口面积给出局地有限库容。零初始水深不能凭饱和标签补水。
    if (c.kind==1 && c.initial_m3==0 && !c.portals.empty()) {
        auto path=std::make_shared<std::vector<ConduitSection>>(*c.path);
        for (const auto &p:c.portals) if (!p.drain) {
            const auto inside=[&](double y) {
                const auto g=body_->sample_geology_3d(p.x,y,p.z);
                return g.cavity_id==c.id && (g.mat==ib::SUB_CAVE_AIR || g.mat==ib::SUB_CAVE_WATER);
            };
            double lo=p.bed,hi=lo+.001;
            while (inside(hi)) {lo=hi; hi+=.05;}
            for (int k=0;k<24;++k) {
                const double mid=(lo+hi)*.5;
                if (inside(mid)) lo=mid; else hi=mid;
            }
            auto &s=path->at(p.section);
            s.invert=p.bed; s.crown=hi;
            s.capacity_m3=dx*dx*(hi-p.bed);
            s.column=true;
        }
        c.path=std::move(path);
    }
    if (prior) {
        require(prior->kind==c.kind && prior->volumes.size()==c.volumes.size() &&
                prior->initial_m3==c.initial_m3,"CND1 foreign profile");
        c.volumes=prior->volumes;
        c.in_m3=prior->in_m3; c.out_m3=prior->out_m3; c.removed_m3=prior->removed_m3;
    }
    for (auto &p:c.portals) {
        if (prior) for (const auto &old:prior->portals) {
            if (old.section==p.section && old.type==p.type && old.x==p.x && old.z==p.z &&
                old.bed==p.bed && old.drain==p.drain)
                p=old;
        }
        if (p.drain) {
            const double v=c.volumes[p.section];
            c.removed_m3+=v;
            p.removed_m3+=v;
            c.volumes[p.section]=0.;
        }
        required_.insert(TileKey::at(p.x,p.z));
    }
    state.active[id]=std::move(c);
}

void ConduitNetwork::visit(TileKey key) {
    if (auto it=endpoints_.find(key);it!=endpoints_.end())
        for (int id:it->second) activate(id);
}

void ConduitNetwork::inherit(const ConduitState &old) {
    for (const auto &[id,c]:old.active) {
        if (state.active.count(id) || c.in_m3 || c.out_m3 || c.removed_m3) activate(id,&c);
    }
    state.validate();
}

void ConduitNetwork::restore(const ConduitState &saved) {
    saved.validate();
    for (const auto &[id,c]:saved.active) {
        require(bool(body_),"CND1 no source");
        activate(id);
        auto &bound=state.active.at(id);
        require(bound.initial_m3==c.initial_m3 && bound.kind==c.kind && c.volumes.size()==bound.volumes.size() &&
                c.portals.size()==bound.portals.size(),"CND1 invalid topology");
        for (size_t i=0;i<c.portals.size();++i) {
            const auto &p=c.portals[i],&q=bound.portals[i];
            require(p.section==q.section && p.type==q.type && p.x==q.x && p.z==q.z && p.drain==q.drain &&
                    p.bed==q.bed && (!p.drain || c.volumes.at(p.section)==0.),"CND1 foreign portal");
        }
        const auto path=bound.path;
        bound=c;bound.path=path;
    }
    state.validate();
}

namespace {
// 已充水的底部管道按刚性水柱处理。相邻口之间所有源管段串联，沿程损失为
// h_f=Q|Q| Σ ds n²/(A² R^(4/3))，口部另计 v²/(2g)。无须引入声速或虚设顺应性。
// 给定每个口的水头，内部节点不蓄增量。水沿管段同时交接，同一笔水不重复入账。
struct Contact {
    double head=0,sill=0,resistance=0,available=0;
    double from_surface(double h,double friction=0.) const {
        // 端口外串联一段管路时，h 是另一端水头。入口另受自由出流上限约束。
        const double diff=std::max(head,sill)-(friction?h:std::max(h,sill));
        return std::min(available,std::copysign(std::sqrt(std::abs(diff)/(resistance+friction)),diff));
    }
};

void confined(Conduit &c,size_t first,size_t last,double dt,const PortRead &read,const PortWrite &write) {
    const auto &path=*c.path;
    const size_t n=last-first+1;
    auto *ports=c.portals.data()+first;
    std::vector<Contact> ends(n);
    std::vector<double> resistance(n),head(n),q(n);
    double lo=INFINITY,hi=-INFINITY;
    for (size_t i=0;i<n;++i) {
        auto &p=ports[i];
        const auto &station=path[p.section];
        const auto surface=p.drain ? SurfacePort{station.invert,station.invert,0.} : read(p,station.invert);
        const double area=std::min(dx*dx,station.area_m2);
        const double sill=std::max(surface.bed,station.invert);
        p.surface_head=surface.head;
        const double free_flow=area*std::sqrt(2*gravity*std::max(0.,surface.head-sill));
        const double mobile=std::nextafter(surface.mobile_m3/dt,0.); // 防止除 dt 后乘回时超支一个 ulp
        ends[i]={surface.head,sill,p.drain?0.:1./(2*gravity*area*area),std::min(free_flow,mobile)};
        head[i]=std::max(surface.head,sill);
        lo=std::min(lo,head[i]); hi=std::max(hi,head[i]);
        if (i) for (size_t k=ports[i-1].section+1;k<=p.section;++k) resistance[i]+=path[k].resistance;
    }
    auto flow=[](double diff,double r){return std::copysign(std::sqrt(std::abs(diff)/r),diff);};
    if (n==2) {
        const double f=flow(head[0]-head[1],ends[0].resistance+ends[1].resistance+resistance[1]);
        q[0]=std::clamp(f,-ends[1].available,ends[0].available);
        q[1]=-q[0];
    } else {
        // 两端孔口与首末管段串联。内部断口解单调的节点连续方程。
        const auto net=[&](size_t i,double h) {
            const double left=i==1 ? ends.front().from_surface(h,resistance[i]) : flow(head[i-1]-h,resistance[i]);
            const double right=i+2==n ? ends.back().from_surface(h,resistance[i+1]) : flow(head[i+1]-h,resistance[i+1]);
            return left+right+ends[i].from_surface(h);
        };
        for (int iteration=0;iteration<64;++iteration) {
            double change=0;
            for (size_t i=1;i+1<n;++i) {
                double bottom=lo,top=hi;
                for (int k=0;k<56;++k) {
                    const double mid=.5*(bottom+top);
                    if (net(i,mid)>0) bottom=mid;
                    else top=mid;
                }
                const double h=.5*(bottom+top);
                change=std::max(change,std::abs(head[i]-h));
                head[i]=h;
            }
            if (n==3 || change<1.e-10) break;
        }
        q[0]=ends[0].from_surface(head[1],resistance[1]);
        q[n-1]=ends[n-1].from_surface(head[n-2],resistance[n-1]);
        for (size_t i=1;i+1<n;++i) q[i]=ends[i].from_surface(head[i]);
    }
    double in=0.,out=0.;
    for (double v:q) (v>0?in:out)+=std::abs(v);
    // 只缩小过量的一侧。截断管段对云海开放，不可由云海反灌。
    for (auto &v:q) if (v!=0.) v*=std::min(in,out)/(v>0?in:out);
    double scale=1.,through=0.;
    for (size_t i=0;i<n;++i) {
        const auto &p=ports[i];
        // 串联管段同一步等量置换，受方可容纳本步让出的空间。一个管段同时向
        // 两侧出水时合并限流。贯穿端为自由边界，既不供水，也不占库容。
        const double left=through;
        through+=q[i];
        const double sent=std::max(0.,-left)+std::max(0.,through)+std::max(0.,-q[i]);
        if (!p.drain && sent>0) scale=std::min(scale,c.volumes[p.section]/(dt*sent));
        if (i+1<n && through!=0.) for (size_t j=p.section+1;j<ports[i+1].section;++j)
            scale=std::min(scale,c.volumes[j]/(dt*std::abs(through)));
    }
    for (size_t i=0;i<n;++i) {
        auto &p=ports[i];
        const double rate=q[i]*scale;
        p.pipe_head=i && i+1<n ? head[i] : head[i]-ends[i].resistance*rate*std::abs(rate);
        const double prior=p.drain?p.flow_m3s:0.;
        book(c,p,rate*dt,dt,write);
        p.flow_m3s+=prior;
    }
}

// 无外部补给的局部含水囊。按源椭圆湿面积反算水深，以孔底为溢流槛。
// 孔口宽度和最大面积由实际暴露的 2 m 水柱限制。
double stored(const ConduitSection &s,double h) {
    if (h>=s.crown) return s.capacity_m3;
    if (h<=s.invert) return 0.;
    const double span=s.crown-s.invert;
    if (s.column) return s.capacity_m3*(h-s.invert)/span;
    const double a=std::acos(std::clamp(1.-2.*(h-s.invert)/span,-1.,1.));
    return s.capacity_m3*(a-std::sin(a)*std::cos(a))/pi;
}
double level(const ConduitSection &s,double v) {
    if (!v) return s.invert;
    if (s.column) return s.invert+v/(dx*dx);
    double lo=s.invert,hi=s.crown;
    for (int i=0;i<48;++i) {
        const double mid=.5*(lo+hi);
        if (stored(s,mid)<v) lo=mid; else hi=mid;
    }
    return .5*(lo+hi);
}

// 无连续湿底槽时按局部自由水面传递。相邻半段依次交接，先算平衡水位和可动水量，
// 再用上风截面的 Manning 输水能力限流。贯穿柱只收不发，随后全数转入洞排账。
void channel(Conduit &c,double dt) {
    const auto &path=*c.path;
    std::vector<bool> drain(path.size());
    for (const auto &p:c.portals) drain[p.section]=p.drain;
    for (size_t j=1;j<path.size();++j) {
        const double left=level(path[j-1],c.volumes[j-1]),right=level(path[j],c.volumes[j]);
        const size_t donor=left>right?j-1:j,receiver=left>right?j:j-1;
        const auto &a=path[donor],&b=path[receiver];
        if (drain[donor] || !c.volumes[donor]) continue;
        const double high=std::max(left,right),low=std::min(left,right);
        const double mobile=c.volumes[donor]-stored(a,low);
        const double room=stored(b,high)-c.volumes[receiver];
        if (mobile<=0 || room<=0 || high<=low) continue;
        const double ry=.5*(a.crown-a.invert),rx=a.capacity_m3/(pi*ry*a.length_m);
        const double k=friction({0.,0.,0.,rx,ry,high-a.invert},mobile/a.length_m);
        const double amount=dt*std::sqrt((high-low)/(k*(path[j].arc_m-path[j-1].arc_m)));
        // 不能一步越过两段等水头处，尤其在断口回灌遇到干段时。
        double lo=low,hi=high;
        const double total=c.volumes[donor]+c.volumes[receiver];
        for (int i=0;i<40;++i) {
            const double mid=(lo+hi)*.5;
            if (stored(a,mid)+stored(b,mid)<total) lo=mid;
            else hi=mid;
        }
        const double transfer=std::min({amount,mobile,room,std::max(0.,c.volumes[donor]-stored(a,hi))});
        c.volumes[donor]-=transfer;
        c.volumes[receiver]+=transfer;
    }
}

void pocket(Conduit &c,ConduitPortal &p,double dt,const PortRead &read,const PortWrite &write) {
    const auto &s=c.path->at(p.section);
    double &v=c.volumes[p.section];
    if (p.drain) {
        book(c,p,-v,dt,write); v=0.; return;
    }
    const auto surface=read(p,s.invert);
    const double sill=std::max(surface.bed,s.invert);
    p.surface_head=surface.head;
    p.pipe_head=level(s,v);
    const double diff=std::max(sill,surface.head)-std::max(sill,p.pipe_head);
    const double area=s.column?dx*dx:std::min(dx*dx,s.capacity_m3/s.length_m);
    const double demand=dt*area*std::sqrt(2*gravity*std::abs(diff));
    const double limit=stored(s,std::max(sill,surface.head));
    const double amount=diff>0 ? std::min({demand,surface.mobile_m3,std::max(0.,limit-v)}) :
                                 -std::min(demand,std::max(0.,v-limit));
    v+=amount;
    book(c,p,amount,dt,write);
}
} // namespace

void ConduitNetwork::advance(Conduit &c,double dt,const PortRead &read,const PortWrite &write) {
    require(dt>0 && std::isfinite(dt),"CND1 invalid interval");
    const auto &path=*c.path;
    bool continuous=c.kind==0 && c.portals.size()>=2;
    for (auto &p:c.portals) if (p.drain) p.flow_m3s=0.;
    if (continuous) for (size_t k=0;k<path.size();++k) {
        if (path[k].area_m2<=0 || (!c.volumes[k] && std::none_of(c.portals.begin(),c.portals.end(),
                [&](const auto &p){return p.section==k && p.drain;}))) {continuous=false;break;}
    }
    if (continuous) {
        continuous=std::any_of(c.portals.begin(),c.portals.end(),[&](const auto &p) {
            return !p.drain && read(p,path[p.section].invert).mobile_m3>0;
        });
    }
    if (continuous) {
        // 贯穿段把两侧水柱截断，各自解到大气边界，不能从云海另一侧跨空传水。
        size_t first=0;
        for (size_t i=1;i<c.portals.size();++i) if (c.portals[i].drain || i+1==c.portals.size()) {
            confined(c,first,i,dt,read,write);
            first=i;
        }
    } else {
        if (c.kind==0) channel(c,dt);
        for (auto &p:c.portals) pocket(c,p,dt,read,write);
    }
}

void ConduitNetwork::step(double dt,const PortRead &read,const PortWrite &write) {
    for (auto &[id,c]:state.active) advance(c,dt,read,write);
    state.validate();
}
} // namespace swe
