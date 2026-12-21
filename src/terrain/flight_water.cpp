#include "flight_water.h"
#include "swe_parallel.h"
#include <stdexcept>
#include <unordered_map>

namespace swe {
namespace {
constexpr double g=9.81,rho=1000.,air_density=1.225,sigma=.072,pi=3.141592653589793;
constexpr FlightVector gravity{0,-g,0};

int cell(double x) {return int(std::floor(.5*x));}

struct Hit {
    ImpactKind kind=ImpactKind::Air;
    double u=1;
    FlightVector normal;
    FlightSite site;
    int i=0,j=0;
};

// 沿线段有序遍历穿过的全部 2 m 列。先入侧面为壁，先过柱顶为床/水。
// 岛体底面以下不再延长侧壁。对重力轨迹在列内解二次式。
Hit sweep(const FlightScene &scene,FlightVector a,FlightVector b,double sag) {
    const auto d=b-a;
    const auto height=[&](double u){return a.y+u*(d.y+sag*(1.-u));};
    const auto crossing=[&](double y) {
        if (a.y<=y) return 0.;
        if (sag==0) return (y-a.y)/d.y;
        const double v=d.y+sag;
        return 2.*(a.y-y)/(std::sqrt(v*v+4.*sag*(a.y-y))-v);
    };
    Hit h;
    if (b.y<=scene.cloud_y) h={ImpactKind::Cloud,crossing(scene.cloud_y)};
    if (!scene.site) return h;
    const int sx=d.x>=0?1:-1,sz=d.z>=0?1:-1;
    int x=cell(std::nextafter(a.x,b.x)),z=cell(std::nextafter(a.z,b.z));
    double u=0.;
    FlightVector side;
    do {
        const double ux=d.x==0?2.:(2.*(x+(sx>0))-a.x)/d.x;
        const double uz=d.z==0?2.:(2.*(z+(sz>0))-a.z)/d.z;
        const double stop=std::min({h.u,ux,uz});
        const auto s=scene.site(x,z);
        if (s.land && height(u)>=s.bottom) {
            const double top=s.bed+s.depth;
            if (height(u)<s.bed && u>0.)
                return {ImpactKind::Wall,u,side,s,x,z};
            if (height(stop)<=top) {
                const bool wet=s.depth>0.;
                return {wet?ImpactKind::Water:ImpactKind::Ground,
                    std::clamp(crossing(top),u,std::max(u,stop)),wet?FlightVector{0,1,0}:s.normal,s,x,z};
            }
        }
        if (stop>=h.u) break;
        if (ux<=uz) {x+=sx;side={-double(sx),0,0};}
        if (uz<=ux) {z+=sz;side={0,0,-double(sz)};}
        u=stop;
    } while (u<h.u);
    return h;
}

WaterImpact collide(ImpactKind kind,FlightVector p,FlightVector v,FlightVector n,
                    const FlightSite &s,sim::WaterParcel water,double seconds) {
    WaterImpact impact{kind,p,v,n,{},water};
    if (kind==ImpactKind::Cloud) return impact;
    const auto relative=v-s.velocity;
    const double vn=std::min(0.,relative.dot(n));
    const auto tangent=relative-n*vn;
    // 法向非弹性，壁面保留少量回弹；床面切向滑移，其余交给固体。
    if (kind==ImpactKind::Wall) impact.outgoing=tangent*.92-n*(.12*vn);
    if (kind==ImpactKind::Ground) impact.outgoing=tangent*.92;
    const double mass=rho*water.volume_m3;
    const auto impulse=(v-impact.outgoing)*mass;
    impact.work_j=.5*mass*relative.dot(relative);
    impact.power_w=impact.work_j/seconds;
    impact.load={.5*rho*.008*tangent.dot(tangent),.5*rho*vn*vn,s.depth,s.version,false,
                 impulse.x,impulse.y,impulse.z,impact.power_w,seconds};
    return impact;
}

void transfer(FlightGroup &from,FlightGroup &to,double rate,double dt) {
    if (!(from.volume>0 && rate>0) || from.contact!=ImpactKind::Air || to.contact!=ImpactKind::Air) return;
    const double amount=from.volume*(-std::expm1(-rate*dt));
    if (!(amount>0)) return;
    const double weight=amount/(amount+to.volume);
    to.point=to.point+(from.point-to.point)*weight;
    to.velocity=to.velocity+(from.velocity-to.velocity)*weight;
    to.volume+=amount;
    from.volume-=amount;
}

// 二次阻力子步。冻结相对方向时速度衰减因子 1/(1+β|u|dt)，对雾滴隐式求模，
// 恒风的终端速度严格满足 g=βv²。无阻时退化为解析抛物线。
FlightVector accelerate(FlightVector v,FlightVector wind,double diameter,double dt) {
    const auto trial=v+gravity*dt;
    if (diameter<=0) return trial;
    const auto u=trial-wind;
    const double beta=.75*.47*air_density/(rho*diameter);
    return wind+u*(2./(1.+std::sqrt(1.+4.*beta*dt*u.norm())));
}

void integrate(FlightPacket &p,double time,double dt,const FlightScene &scene,
               std::vector<WaterImpact> &impacts) {
    auto &core=p.groups[0],&drops=p.groups[1],&mist=p.groups[2];
    const auto wind=[&](FlightVector x){return scene.wind?scene.wind(x,time):FlightVector{};};
    if (core.volume>0) {
        const double speed=(core.velocity+gravity*(.5*dt)).norm();
        p.area=p.rate/std::max(speed,1.e-9);
        transfer(core,drops,breakup_rate(p.area,p.source.width,speed,
            (core.velocity-wind(core.point)).norm(),p.source.turbulence),dt);
    }
    if (drops.volume>0) {
        const auto u=drops.velocity-wind(drops.point);
        const double we=air_density*u.dot(u)*drops.diameter/sigma;
        // 破碎时间取气动变形时间，临界空气 Weber 数 12。
        const double rate=std::max(0.,1.-12./std::max(we,1.))*u.norm()*
            std::sqrt(air_density/rho)/(6.*drops.diameter);
        transfer(drops,mist,rate,dt);
    }
    for (auto &q:p.groups) {
        if (!(q.volume>0)) continue;
        FlightSite target;
        if (q.contact==ImpactKind::Air) {
            const auto before=q.velocity;
            const auto v=accelerate(before,q.diameter>0?wind(q.point):FlightVector{},q.diameter,dt);
            const auto end=q.point+(before+v)*(.5*dt);
            const double sag=(before.y-v.y)*.5*dt;
            const auto h=sweep(scene,q.point,end,sag);
            q.velocity=before+(v-before)*h.u;
            q.point=q.point+(end-q.point)*h.u;
            q.point.y+=sag*h.u*(1.-h.u);
            if (h.kind==ImpactKind::Air) continue;
            if (h.kind==ImpactKind::Wall) {
                const auto wet=collide(h.kind,q.point,q.velocity,h.normal,h.site,
                    sim::WaterParcel::from_volume(q.volume,p.water.temp_c()),p.end-p.begin);
                impacts.push_back(wet);
                impacts.back().emitter=p.source.id;
                impacts.back().shaft=p.source.shaft;
                q.point=q.point+h.normal*1.e-6;
                q.velocity=wet.outgoing;
                const double left=dt*(1.-h.u);
                if (left>0) {
                    // 仅推进碰撞后剩余时间，防止停在棱角内反复受力。
                    const auto next=accelerate(q.velocity,wind(q.point),q.diameter,left);
                    const auto dest=q.point+(q.velocity+next)*(.5*left);
                    const auto after=sweep(scene,q.point,dest,(q.velocity.y-next.y)*.5*left);
                    if (after.kind==ImpactKind::Air) {q.point=dest;q.velocity=next;}
                    else if (after.kind!=ImpactKind::Wall) {
                        q.point=q.point+(dest-q.point)*after.u;
                        q.velocity=q.velocity+(next-q.velocity)*after.u;
                        q.contact=after.kind;q.normal=after.normal;target=after.site;
                        q.cell_i=after.i;q.cell_j=after.j;
                        q.arrival=time+dt-left*(1.-after.u);
                    }
                }
                if (q.contact==ImpactKind::Air) continue;
            } else {
                q.contact=h.kind;q.normal=h.normal;target=h.site;
                q.cell_i=h.i;q.cell_j=h.j;
                q.arrival=time+dt*h.u;
            }
        } else if (q.contact!=ImpactKind::Cloud && scene.site) {
            target=scene.site(q.cell_i,q.cell_j);
            if (!target.land) {q.contact=ImpactKind::Air;continue;}
        }
        const double remaining=p.end-p.begin+q.arrival-std::max(q.arrival,time);
        const double elapsed=time+dt-std::max(q.arrival,time);
        if (!(elapsed>0)) continue;
        const double amount=elapsed>=remaining ? q.volume : q.volume*(elapsed/remaining);
        auto moved=p.water.split(amount);
        q.volume-=amount;
        if (moved.volume_m3>0) {
            impacts.push_back(collide(q.contact,q.point,q.velocity,q.normal,target,moved,
                                      std::max(1.e-12,std::min(remaining,elapsed))));
            impacts.back().emitter=p.source.id;
            impacts.back().shaft=p.source.shaft;
            impacts.back().cell_i=q.cell_i;
            impacts.back().cell_j=q.cell_j;
        }
    }
    // 分组与包的最后一位舍入误差归给最大分量。
    auto &largest=*std::max_element(p.groups.begin(),p.groups.end(),[](auto &a,auto &b){return a.volume<b.volume;});
    if (largest.volume==0 && p.water.volume_m3>0 && !impacts.empty())
        impacts.back().water.merge(p.water.split(p.water.volume_m3));
    else largest.volume+=p.water.volume_m3-(core.volume+drops.volume+mist.volume);
    if (p.water.volume_m3>0) {
        const double fraction=(drops.volume+mist.volume)/p.water.volume_m3;
        p.alpha=std::clamp(p.source.air+(1.-p.source.air)*fraction,0.,1.);
        p.k=1.5*std::pow(p.source.turbulence*core.velocity.norm(),2);
    }
}
} // namespace

double flight_time(double height,double down_speed) {
    return (std::sqrt(down_speed*down_speed+2*g*std::max(0.,height))-down_speed)/g;
}

double breakup_rate(double area,double width,double speed,double relative_speed,double tu) {
    const double r=width>0 ? area/width : std::sqrt(area/pi);
    if (!(r>0)) return 0.;
    const double we=air_density*relative_speed*relative_speed*r/sigma;
    const double fr=speed/std::sqrt(g*r);
    const double capillary=width>0 ? 0. : .343/std::sqrt(rho*r*r*r/sigma);
    const double shear=std::sqrt(air_density/rho)*relative_speed/r;
    return capillary+shear*(.008+.12*tu)*(fr/(1.+fr))*(we/(1.+we));
}

FlightVector FlightPacket::tail(double now) const {
    const double age=std::max(0.,now-end);
    return source.point+source.velocity*age+gravity*(.5*age*age);
}

void FlightWater::emit(const FlightSource &from,double begin,double end,sim::WaterParcel water) {
    if (!(water.volume_m3>0)) return;
    if (!(end>begin && std::isfinite(end-begin))) throw std::invalid_argument("invalid flight interval");
    const int count=std::max(1,int(std::ceil((end-begin)/.2)));
    const double dt=(end-begin)/count;
    const double rate=water.volume_m3/(end-begin);
    for (int i=0;i<count;++i) {
        auto &p=packets.emplace_back();
        p.source=from;p.begin=begin+i*dt;p.end=i+1==count?end:begin+(i+1)*dt;p.rate=rate;
        p.water=water.split(i+1==count?water.volume_m3:rate*dt);
        p.groups[0]={p.water.volume_m3,0.,from.point,from.velocity};
        p.groups[1].diameter=.006;
        p.groups[2].diameter=.00045;
        p.area=rate/std::max(1.e-9,from.velocity.norm());
        p.alpha=from.air;
    }
}

void FlightWater::advance(double start,double dt,const FlightScene &scene) {
    advance_stripes(start,dt,&scene,1,nullptr);
}

void FlightWater::advance_stripes(double start,double dt,const FlightScene *scenes,int count,JobPool *pool) {
    impacts.clear();
    if (packets.empty()) return;
    // 仅合并紧邻且仍在自由飞行中的同源时段。前锋保持原抛物线，
    // 后缘与停流时刻由 end 决定。接触后 integrate 按 [arrival,arrival+Δt] 交割。
    // 0.8 s 限制分组破碎率的求积窗，风、床面或出口突变即另开瞬态段。
    std::unordered_map<uint64_t,size_t> latest;
    const auto &scene=scenes[0];
    for (size_t i=0;i<packets.size();++i) {
        auto &p=packets[i];
        if (p.source.natural() || p.end<start-1.e-8) continue;
        if (p.begin>=start-1.e-8) {
            p.sampled_wind=scene.wind ? scene.wind(p.source.point,p.begin) : FlightVector{};
            p.bed_revision=scene.bed_revision;
        }
        auto [it,inserted]=latest.try_emplace(p.source.id,i);
        if (inserted) continue;
        auto &q=packets[it->second];
        if (p.end<=q.end) continue;
        const auto &a=p.source,&b=q.source;
        if (std::abs(p.begin-q.end)>1.e-8 || p.end-q.begin>.8 || a.shaft!=b.shaft ||
                a.width!=b.width || std::abs(p.rate-q.rate)>.005*q.rate ||
                (a.velocity-b.velocity).norm()>.01 || (a.point-b.point).norm()>.002 ||
                std::abs(a.air-b.air)>.002 || std::abs(a.turbulence-b.turbulence)>.002 ||
                (p.sampled_wind-q.sampled_wind).norm()>.05 || p.bed_revision!=q.bed_revision ||
                std::any_of(q.groups.begin(),q.groups.end(),[](const auto &g){return g.contact!=ImpactKind::Air;})) {
            it->second=i;
            continue;
        }
        q.end=p.end;
        q.water.merge(p.water);
        q.rate=q.water.volume_m3/(q.end-q.begin);
        q.groups[0].volume+=p.water.volume_m3;
        q.delay_segment=true;
        p.water={};
    }
    // 每个条带只推进自己的一段库存，地形和风场只读，触地消息按发射顺序归并。
    std::vector<std::vector<WaterImpact>> events(count);
    parallel_ranges(pool,count,[&](int begin,int end) {
        for (int job=begin;job<end;++job) {
            const size_t limit=packets.size()*(job+1)/count;
            auto &hits=count==1?impacts:events[job];
            for (size_t k=packets.size()*job/count;k<limit;++k) {
                auto &p=packets[k];
                if (p.source.folded_mouth() || p.water.volume_m3<=0) continue;
                const double first=std::max(start,p.begin);
                const double span=start+dt-first;
                if (!(span>0)) continue;
                // 年级追算只对尚未落地的尾水执行碰撞步，无论请求多长都保持 0.1 s 上限。
                const int steps=int(std::ceil(span/.1));
                for (int i=0;i<steps && p.water.volume_m3>0;++i)
                    integrate(p,first+i*(span/steps),span/steps,scenes[job],hits);
            }
        }
    });
    for (auto &hits:events) impacts.insert(impacts.end(),hits.begin(),hits.end());
    // 只回收已清空的槽，避免每个 CFL 步移动全部高崖库存。
    for (size_t i=0;i<packets.size();) {
        if (packets[i].water.volume_m3>0) {++i;continue;}
        if (i+1<packets.size()) packets[i]=std::move(packets.back());
        packets.pop_back();
    }
    for (auto &i:impacts) if (i.kind==ImpactKind::Wall)
        wet_wall[{cell(i.point.x-i.normal.x*.01),cell(i.point.z-i.normal.z*.01)}]=1.;
}

void FlightWater::transport(double dt,const FlightScene &scene) {
    for (auto it=wet_wall.begin();it!=wet_wall.end();) {
        it->second*=std::exp(-dt/20.);
        if (it->second<1.e-8) it=wet_wall.erase(it); else ++it;
    }
    if (foam.empty()) return;
    // 以水柱的体积积分量迎风平流，按出流比例限制，干壁反射。逸气与湍耗散分开。
    std::map<FlightCell,Foam> next;
    const double dk=std::exp(-dt/2.),da=std::exp(-dt/5.);
    for (const auto &[key,value]:foam) {
        const auto [i,j]=key;
        const auto s=scene.site(i,j);
        const Foam q{value.energy*dk,value.air*da};
        if (s.depth<=0 || q.energy+q.air<1.e-10) continue;
        double x=.5*dt*s.velocity.x,z=.5*dt*s.velocity.z;
        const double scale=1./std::max(1.,std::abs(x)+std::abs(z));
        double keep=1.;
        const auto move=[&](int u,int v,double amount) {
            if (amount>0 && scene.site(u,v).depth>0) {
                next[{u,v}].add(q,amount);
                keep-=amount;
            }
        };
        move(i+(x>=0?1:-1),j,std::abs(x)*scale);
        move(i,j+(z>=0?1:-1),std::abs(z)*scale);
        next[key].add(q,std::max(0.,keep));
    }
    foam.swap(next);
}

double FlightWater::vertical_volume() const {
    double total=0;
    for (auto &p:columns) total+=p.water.volume_m3;
    return total;
}
double FlightWater::volume() const {
    double total=vertical_volume(),err=0;
    for (auto &p:packets) {
        const double v=p.water.volume_m3-err,next=total+v;
        err=(next-total)-v;total=next;
    }
    return total;
}
void FlightWater::shift_clock(double dt) {
    for (auto &p:packets) {
        p.begin+=dt;p.end+=dt;
        for (auto &q:p.groups) q.arrival+=dt;
    }
}
} // namespace swe
