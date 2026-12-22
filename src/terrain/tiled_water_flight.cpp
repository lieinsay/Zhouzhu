#include "tiled_macro_state.h"
#include "island_bed_sampler.h"
#include "waterfall_mesh.h"

namespace swe {
using namespace tiled;
namespace {
uint64_t lip_id(const RimOutlet &o) {
    return (uint64_t(uint32_t(int(o.x)))<<32)|uint32_t(int(o.z));
}
FlightCell cell_at(FlightVector p) {return {int(std::floor(p.x/dx)),int(std::floor(p.z/dx))};}

// 矩形断面水跃的比能损失 ΔE=(h₂-h₁)³/(4h₁h₂)，不能超过入射动能。
// 只在有真实过面量且沿程从超临界变为亚临界时记源，静水床阶不会冒泡。
void jump_foam(FlightWater &flight,const TiledPatch &patch,double dt,bool steady=false) {
    const auto &cells=patch.solver->cells();
    const auto &faces=patch.solver->discharges();
    const int west=int(patch.grid.west_m/dx),north=int(patch.grid.north_m/dx);
    for (int k=0;k<n*n;++k) {
        const auto &a=cells[k];
        if (a.h<=0 || a.hu*a.hu+a.hv*a.hv<=gravity*a.h*a.h*a.h) continue;
        const auto offer=[&](int neighbor,double rate,bool x) {
            const auto &b=cells[neighbor];
            const double u=(x?a.hu:a.hv)/a.h;
            if (rate<=0 || b.h<=a.h || u*u<=gravity*a.h) return;
            const double v=(x?b.hu:b.hv)/b.h;
            if (v*v>=gravity*b.h) return;
            const double delta=b.h-a.h;
            const double head=std::min(.5*u*u/gravity,delta*delta*delta/(4.*a.h*b.h));
            const double energy=rate*(steady?2.*(-std::expm1(-dt/2.)):dt);
            const double air=rate*(steady?5.*(-std::expm1(-dt/5.)):dt);
            if (energy*head>1.e-10)
                flight.foam[{west+neighbor%n,north+neighbor/n}].add(
                    {.1*gravity*head*energy,air*(-std::expm1(-head/b.h))});
        };
        // 未跑过子步的天然断面由同一稳态柱的单位宽流量 hu、hv 给出过面量。
        const bool opening=steady && !patch.solver->audit().steps;
        if (a.hu>0 && k%n<n-1) offer(k+1,opening?dx*a.hu:faces[k].east,true);
        if (a.hu<0 && k%n>0) offer(k-1,opening?-dx*a.hu:-faces[k-1].east,true);
        if (a.hv>0 && k<n*(n-1)) offer(k+n,opening?dx*a.hv:faces[k].south,false);
        if (a.hv<0 && k>=n) offer(k-n,opening?-dx*a.hv:-faces[k-n].south,false);
    }
}
}

const FlightWater &TiledMacroWater::flight() const {return domain_->flight;}
void TiledMacroWater::set_wind(FlightWind wind) {domain_->wind=std::move(wind);}

void TiledMacroWater::prime_falls(const WaterfallFlow &natural) {
    auto &d=*domain_;
    d.event_clock=true;
    if (d.audit.steps || d.audit.initial_flight_m3 || d.audit.elapsed_s!=0.) return;
    if (d.patch && d.cache.terrain().opening && d.time_model.graph.nodes.empty() && !d.patch->forced(0.) &&
            !d.cache.terrain().overlay && d.drains.empty()) d.compile_window();
    const double retained=d.flight.volume();
    // 稳态口按延迟线持有一份 Qτ 开局库存。未接管时入、出同为 Q，净变化为零。
    // 只有开局天然河口进入此表，新增孔、闸门、漫溢均只能走 emit_rim。
    for (const auto &f:natural.falls) if (f.reach>=0 && f.flow>0 && f.y>d.cache.terrain().cloud_y) {
        // 已弛豫的本地出口已有实际历史，不能叠加天然历史。
        if (retained>0 && std::any_of(d.flight.packets.begin(),d.flight.packets.end(),[&](const auto &p){
            return !p.source.natural() && !p.source.shaft &&
                std::hypot(f.x-p.source.point.x,f.z-p.source.point.z)<std::max(4.,f.width);
        })) continue;
        FlightSource src{FlightSource::remote|uint32_t(f.reach),{f.x,f.y,f.z},
                         {f.speed*f.nx,0,f.speed*f.nz},f.width};
        d.flight.mouths.push_back(src);
        Domain::FlightBed samples;
        // 断面定位在连续岸线。穿出格心离散形成的最后半格后才可能再撞陆。
        const auto lip=cell_at(src.point);
        FlightScene scene{d.cache.terrain().cloud_y,[&](int i,int j) {
            if (FlightCell{i,j}==lip) return FlightSite{};
            return d.flight_site(samples,i,j);
        },d.wind};
        d.flight.prime(src,f.flow,0.,scene);
    }
    d.audit.flight_m3=d.flight.volume();
    d.audit.initial_flight_m3=d.audit.flight_m3-retained;
}

// 一次接受步只向每个口门交付一次各边实测的质量和动量。四邻共享端点
// 确定人工溢口，天然口按断面归属。逐边数据仍在 outlets 中供湿周取样。
void TiledMacroWater::Domain::flush_rim(double start) {
    // 回执由实际完成计算的断面签发。附近另一个自然漫溢口即使开通，
    // 也不能接管仍由远域供流的整条主河延迟线。
    const auto retire=[&](FlightPacket &p) {
        p.source.id=FlightSource::history|uint32_t(p.source.id);
        for (auto &g:p.groups) if (g.contact!=ImpactKind::Air) g.arrival=start;
    };
    for (auto &p:flight.packets) if (p.source.folded_mouth()) {
        const auto &mouth=p.source;
        const double radius=std::max(4.,.65*mouth.width+2.);
        const auto &at=mouth.point;
        if (std::any_of(outlets.begin(),outlets.end(),[&](const RimOutlet &o) {
            return o.measured && o.shaft<0 && std::abs(o.x-at.x)<=radius &&
                std::hypot(o.x-at.x,o.z-at.z)<=radius;
        }) && std::none_of(outlets.begin(),outlets.end(),[&](const RimOutlet &o) {
            return o.measured && o.shaft<0 && o.flow_m3s>0. && std::hypot(o.x-at.x,o.z-at.z)<=radius;
        })) retire(p);
    }
    if (rim_flux.empty()) return;
    // 天然河已在远域稳态延迟线上。仅部分岸格越槛时，它们交来的水首先
    // 替代同一河口同一时段的远域入量。未测完整个口门时不能重复发射两束水。
    // 实解、筑坝和改地回执走下方的整口换手，超过标定的漫溢继续按格边交割。
    for (const auto &p:flight.packets) if (p.source.folded_mouth()) {
        double remaining=p.rate*(audit.elapsed_s-start);
        for (auto it=rim_flux.begin();it!=rim_flux.end() && remaining>0.;) {
            auto &r=it->second;
            const double x=r.source.point.x-r.nx,z=r.source.point.z-r.nz;
            const auto &block=blocks.at(TileKey::at(x,z));
            const auto &a=block.zones.at(block.tile->zone_at(x,z));
            if (r.measured || !a.bed->river || a.bed->river->reach!=int(uint32_t(p.source.id)) ||
                    !flight_contiguous(r.begin,start) || !flight_contiguous(r.end,audit.elapsed_s)) {
                ++it;continue;
            }
            const double local=std::min(r.volume,remaining);
            accumulate_volume(audit.rim_outflow_m3,correction.rim,local);
            audit.remote_through_m3-=local;
            remaining-=local;r.volume-=local;
            if (!r.volume) it=rim_flux.erase(it);
            else ++it;
        }
    }
    std::map<FlightCell,std::vector<uint64_t>> vertices;
    const auto corner=[](const RimFlux &r,int side) {
        return FlightCell{int(r.source.point.x)+side*r.nz,int(r.source.point.z)-side*r.nx};
    };
    for (const auto &[key,r]:rim_flux)
        for (int side:{-1,1}) vertices[corner(r,side)].push_back(key);
    std::map<uint64_t,RimFlux> mouths;
    std::map<uint64_t,std::vector<FlightVector>> ports;
    while (!rim_flux.empty()) {
        auto id=rim_flux.begin()->first;
        std::vector<uint64_t> queue{id};
        RimFlux sum;
        std::vector<FlightVector> points;
        double best=sim::GuardSet::never;
        for (size_t j=0;j<queue.size();++j) {
            const auto it=rim_flux.find(queue[j]);
            if (it==rim_flux.end()) continue;
            const auto r=it->second;
            points.push_back(r.source.point);
            rim_flux.erase(it);
            for (int side:{-1,1}) {
                auto &adj=vertices[corner(r,side)];
                queue.insert(queue.end(),adj.begin(),adj.end());
                adj.clear();
            }
            if (r.measured) for (const auto &mouth:flight.mouths) {
                const auto d=mouth.point-r.source.point;
                const double distance=std::hypot(d.x,d.z);
                if (distance<best && distance<=std::max(4.,.65*mouth.width+2.)) {
                    id=FlightSource::history|uint32_t(mouth.id);
                    best=distance;
                }
            }
            if (!sum.volume) sum=r;
            else {
                const double w=r.volume/(r.volume+sum.volume);
                auto &a=sum.source;
                const auto &b=r.source;
                a.point=a.point+(b.point-a.point)*w;
                a.velocity=a.velocity+(b.velocity-a.velocity)*w;
                a.turbulence+=w*(b.turbulence-a.turbulence);
                a.air+=w*(b.air-a.air);
                a.width+=b.width;
                sum.volume+=r.volume;
                sum.begin=std::min(sum.begin,r.begin);
                sum.end=std::max(sum.end,r.end);
            }
        }
        if (!std::isfinite(best)) {
            // 湿边涨缩时沿用与本段相交的上一时刻口门键。
            for (auto &p:flight.packets) if (!p.source.natural() && !p.source.shaft &&
                    flight_contiguous(p.end,start) && (sum.source.point-p.source.point).norm()<=
                    .5*(sum.source.width+p.source.width) && !mouths.count(p.source.id)) {
                id=p.source.id;
                break;
            }
        }
        ports[id].insert(ports[id].end(),points.begin(),points.end());
        sum.source.id=id;
        auto [it,inserted]=mouths.try_emplace(id,sum);
        if (!inserted) {
            auto &a=it->second;
            const double w=sum.volume/(sum.volume+a.volume);
            a.source.velocity=a.source.velocity+(sum.source.velocity-a.source.velocity)*w;
            a.source.point=a.source.point+(sum.source.point-a.source.point)*w;
            a.source.width+=sum.source.width;
            a.volume+=sum.volume;
            a.begin=std::min(a.begin,sum.begin);a.end=std::max(a.end,sum.end);
        }
    }
    for (auto &[id,r]:mouths) {
        // 与原标定流量一致、已经贯通到云海的稳态流束保持 Qτ 不变。此时到达
        // 端交付的恰好是同一接受区间的入量，不重复创建第二段相同的发射历史。
        bool steady=false;
        for (auto &p:flight.packets) if (p.source.folded_mouth() &&
                id==(FlightSource::history|uint32_t(p.source.id))) {
            const double v=p.rate*(r.end-r.begin);
            if (flight_contiguous(start,r.begin) && flight_contiguous(audit.elapsed_s,r.end) &&
                    std::abs(v-r.volume)<=mass_tolerance*std::max(v,r.volume) &&
                    std::all_of(p.groups.begin(),p.groups.end(),[](const auto &g){
                        return !g.volume || g.contact==ImpactKind::Cloud;
                    })) {
                accumulate_volume(audit.rim_outflow_m3,correction.rim,r.volume);
                audit.remote_through_m3-=v;
                steady=true;
            } else retire(p);
        }
        if (steady) continue;
        // 凹岸各面形心可能落在陆地内部。以最外侧的实测湿面作扫掠起点，
        // 获得同一条离床轨迹，同时保留汇合动量与逐列几何。
        const auto &points=ports[id];
        const auto center=r.source.point;
        const auto along=r.source.velocity;
        const auto port=*std::max_element(points.begin(),points.end(),[&](auto u,auto v) {
            const double a=u.dot(along),b=v.dot(along);
            return a==b?(u-center).norm()>(v-center).norm():a<b;
        });
        r.source.point.x=port.x;
        r.source.point.z=port.z;
        flight.emit(r.source,r.begin,r.end,sim::WaterParcel::from_volume(r.volume));
    }
}

void TiledMacroWater::Domain::emit_rim(const RimOutlet &o,double width,double h,double vx,double vz,
                                        double t,double dt,double volume) {
    const double q=volume/dt;
    // HLL 干侧星区：静水 u*=c，h*=2h/3。沿岸速度由上游带来，不作沿法线投影。
    const double u=o.nx*vx+o.nz*vz;
    const double speed=std::max(u,std::cbrt(gravity*q/width));
    vx+=o.nx*(speed-u);vz+=o.nz*(speed-u);
    if (o.shaft>=0) {
        auto &d=drains[o.shaft];
        d.inflow.push_back({o.x-o.nx,o.z-o.nz,o.sill_m,h,o.nx,o.nz,volume,vx,vz});
        d.accepted+=volume;
        return;
    }
    FlightSource source{lip_id(o),{o.x,o.sill_m+h,o.z},{vx,0,vz},width};
    const auto cell=cell_at({o.x-o.nx,0.,o.z-o.nz});
    if (auto it=flight.foam.find(cell);it!=flight.foam.end() && h>0) {
        auto &foam=it->second;
        const double total=h*dx*dx+volume;
        source.air=std::min(1.,foam.air/total);
        source.turbulence=std::sqrt(2.*foam.energy/(3.*total))/source.velocity.norm();
        const double keep=1.-volume/total;
        foam.air*=keep;foam.energy*=keep;
    }
    auto [it,added]=rim_flux.try_emplace(source.id,RimFlux{source,volume,t,t+dt,o.nx,o.nz,o.measured});
    if (!added) {
        auto &r=it->second;
        const double w=volume/(r.volume+volume);
        r.source.velocity=r.source.velocity+(source.velocity-r.source.velocity)*w;
        r.source.point.y+=w*(source.point.y-r.source.point.y);
        r.volume+=volume;
        r.end=std::max(r.end,t+dt);
    }
}

void TiledMacroWater::Domain::drain_stock(double dt) {
    const double time=audit.elapsed_s-dt;
    for (auto &d:drains) {
        auto &s=d.geometry.state;
        if (d.fine>=0) s=patch->solver->shafts_[d.fine].state;
        for (auto &r:s.wet_rim) {
            double mx=0,mz=0,v=0;
            for (const auto &p:d.inflow) if (p.x==r.x && p.z==r.z && p.nx==r.nx && p.nz==r.nz) {
                mx+=p.flow*p.vx;mz+=p.flow*p.vz;v+=p.flow;
            }
            r.flow=v/dt;
            if (v>0) {r.vx=mx/v;r.vz=mz/v;}
        }
        s.flow_m3s=d.accepted/dt;
        s.integrate(dt,gravity);
        FlightSource from{s.id,{s.x,s.bed_y,s.z},{s.vx,-s.jet_speed_m_s,s.vz},d.geometry.open_width_m,.05,s.air_core,true};
        // 非凸孔的形心可能在陆地上，选取孔内最近的真实格心。
        const auto center=cell_at(from.point);
        if (std::find(d.geometry.holes.begin(),d.geometry.holes.end(),center)==d.geometry.holes.end()) {
            double near=1.e30;
            for (auto [i,j]:d.geometry.holes) {
                const double x=(i+.5)*dx,z=(j+.5)*dx,r=std::hypot(x-s.x,z-s.z);
                if (r<near) {near=r;from.point.x=x;from.point.z=z;}
            }
        }
        auto water=sim::WaterParcel::from_volume(d.accepted);
        auto it=std::find_if(flight.columns.begin(),flight.columns.end(),[&](auto &c){return c.source.id==s.id;});
        if (it==flight.columns.end()) {
            flight.emit(from,time,time+dt,water);
        } else {
            // 贯穿旧柱未落净时统一加速。周转期先按实测流量交割过量水，
            // 余量仍由竖向运动方程限制，避免长时间段的入流被当成步初压头。
            auto &c=*it;
            const double v=c.water.volume_m3;
            if (!c.original && d.accepted>0.) {
                const double keep=std::min(d.accepted,.62*s.effective_area_m2*s.head_m);
                if (d.accepted>keep) flight.emit(from,time,time+dt,water.split(d.accepted-keep));
            }
            const double incoming=water.volume_m3;
            c.water.merge(water);
            from.velocity=(c.source.velocity*v+from.velocity*incoming)*(1./c.water.volume_m3);
            c.source=from;
        }
        d.accepted=0.;d.inflow.clear();
    }
    for (auto &c:flight.columns) {
        const double v=c.water.volume_m3;
        const auto it=std::find_if(drains.begin(),drains.end(),[&](auto &d){return d.geometry.state.id==c.source.id;});
        auto *s=it==drains.end()?nullptr:&it->geometry.state;
        const double head=std::max(v/c.area,s?s->head_m:0.);
        const double terminal=std::sqrt(2.*gravity*head);
        const double u0=std::min(c.down_speed,terminal);
        const double t=std::min(dt,(terminal-u0)/gravity);
        c.down_speed=std::min(terminal,u0+gravity*dt);
        const double distance=t*(u0+.5*gravity*t)+(dt-t)*terminal;
        const double area=.62*(s?s->effective_area_m2:c.area);
        auto moved=c.water.split(area*distance);
        if (c.original>0. && moved.volume_m3>=c.original) {
            // 在加速段和匀速段分别反解初始柱尾离开时刻，新来水不重置哨兵。
            const double path=c.original/area;
            const double ramp=t*(u0+.5*gravity*t);
            const double event=path<=ramp ? 2.*path/(u0+std::sqrt(u0*u0+2.*gravity*path))
                : t+(path-ramp)/terminal;
            time_model.report.events|=16u;
            time_model.report.crossing_s[4]=time+event;
        }
        c.original-=std::min(c.original,moved.volume_m3);
        auto from=c.source;
        from.velocity.y=-distance/dt;
        flight.emit(from,time,time+dt,moved);
        if (s) {
            s->stock_m3=c.water.volume_m3;
            s->vertical_momentum=-c.water.volume_m3*c.down_speed;
        }
    }
    flight.columns.erase(std::remove_if(flight.columns.begin(),flight.columns.end(),
        [](auto &c){return !c.water.volume_m3;}),flight.columns.end());
    for (auto &d:drains) if (d.fine>=0) patch->solver->shafts_[d.fine].state=d.geometry.state;
}

FlightSite TiledMacroWater::Domain::flight_site(FlightBed &samples,int i,int j) const {
    const double x=(i+.5)*dx,z=(j+.5)*dx;
    const uint64_t key=(uint64_t(uint32_t(i))<<32)|uint32_t(j);
    const auto [it,inserted]=samples.try_emplace(key);
    if (inserted) {
        const auto &base=*cache.terrain().bed;
        const DamBedSampler bed(base,*works);
        const auto b=bed.sample_cell(x,z,dx);
        auto &s=it->second;
        s.land=b.holds_water();s.bed=b.bed_y;s.version=bed.terrain_version();
        if (s.land) {
            if (auto *island=dynamic_cast<const IslandBedSampler *>(&base))
                s.bottom=island->body().sample_surface(x,z).bottom_y;
            const auto level=[&](double u,double v) {
                const auto near=bed.sample_cell(u,v,dx);
                return near.holds_water()?near.bed_y:b.bed_y;
            };
            const FlightVector nrm{level(x-dx,z)-level(x+dx,z),2*dx,level(x,z-dx)-level(x,z+dx)};
            s.normal=nrm*(1./nrm.norm());
        }
    }
    auto s=it->second;
    if (!s.land) return s;
    const auto b=blocks.find(TileKey::at(x,z));
    if (b==blocks.end()) return s;
    const int k=b->second.tile->zone_at(x,z);
    if (k<0) return {};
    const auto &zone=b->second.zones[k];
    if (zone.detailed()) {
        const auto &p=zone.fine?*patch:*zone.guarded;
        const auto &q=p.solver->cells()[p.index(x,z)];
        s.depth=q.h;
        if (q.h>0) s.velocity={q.hu/q.h,0,q.hv/q.h};
    } else {
        s.depth=std::max(0.,zone.bed->stage(zone.level.stage_m,b->second.tile->site_at(x,z))-s.bed);
        s.velocity={zone.velocity.vx(),0,zone.velocity.vz()};
    }
    return s;
}

void TiledMacroWater::Domain::accept_impact(const WaterImpact &hit) {
    if (hit.kind==ImpactKind::Wall) return; // 只交反冲，偏转后的水仍在包内
    const double v=hit.water.volume_m3;
    if (hit.kind==ImpactKind::Cloud) {
        accumulate_volume(audit.rim_outflow_m3,correction.rim,v);
        return;
    }
    // 穿过负向格界时交点本身可能被 floor 分给上游空格。接收方必须是求交时命中的列。
    const int i=hit.cell_i,j=hit.cell_j;
    const auto key=TileKey::at((i+.5)*dx,(j+.5)*dx);
    if (!blocks.count(key)) load(key);
    auto &b=blocks.at(key);
    const double x=(i+.5)*dx,z=(j+.5)*dx;
    const int owner=b.tile->zone_at(x,z);
    if (owner<0) throw std::logic_error("SWE: flight contact outside receiving bed");
    auto &zone=b.zones.at(owner);
    const bool pool_hit=hit.kind==ImpactKind::Water;
    const auto u=pool_hit?hit.velocity:hit.outgoing;
    if (zone.detailed()) {
        auto &p=zone.fine?*patch:*zone.guarded;
        p.level_checked=p.still=false;
        auto &solver=*p.solver;
        const int k=p.index(x,z);
        auto &q=solver.cells_[k];
        const auto &section=solver.sections_[k];
        const double vol=dx*dx*section.stored_depth(q.h);
        const double h=section.depth((vol+v)/(dx*dx));
        const auto momentum=[&](double hu,double velocity) {
            return h*((q.h>0 ? vol*hu/q.h : 0.)+v*velocity)/(vol+v);
        };
        q={h,momentum(q.hu,u.x),momentum(q.hv,u.z)};
        // 等量反向的径向冲量只交给成对湿邻格，按受水质量限幅。
        if (pool_hit) for (int stride:{1,n}) {
            if ((stride==1 && (k%n==0 || k%n==n-1)) || k<stride || k+stride>=n*n) continue;
            auto &a=solver.cells_[k-stride],&c=solver.cells_[k+stride];
            const double ma=dx*dx*solver.sections_[k-stride].stored_depth(a.h);
            const double mc=dx*dx*solver.sections_[k+stride].stored_depth(c.h);
            if (!(ma>0 && mc>0)) continue;
            const double pulse=.1*std::abs(u.y)*std::min({v,ma,mc});
            (stride==1?a.hu:a.hv)-=pulse*a.h/ma;
            (stride==1?c.hu:c.hv)+=pulse*c.h/mc;
        }
        solver.audit_.current_m3+=v;
        solver.audit_.exchange_m3+=v;
        if (zone.fine) {
            audit.fine_current_m3=solver.audit_.current_m3;
            p.disturb(x,z);
            invalidate_time();
        }
        else {restrict_guard(p);audit.macro_current_m3+=v;}
    } else {
        seed(zone);
        const double mass=zone.volume;
        zone.velocity={(mass*zone.velocity.vx()+v*u.x),(mass*zone.velocity.vz()+v*u.z),mass+v,mass+v};
        zone.volume+=v;
        zone.level=zone.bed->storage.level(zone.volume);
        zone.evolved=true;
        audit.macro_current_m3+=v;
        if (!time_model.graph.nodes.empty()) invalidate_time();
    }
    audit.landed_m3+=v;
    audit.current_m3=audit.macro_current_m3+audit.fine_current_m3;
    const double work=hit.work_j/1000.;
    flight.foam[{i,j}].add({.1*work,v*(-std::expm1(-work/(v*gravity)))});
}

void TiledMacroWater::Domain::advance_flight(double dt) {
    const auto receive=[&](TiledPatch &p){
        for (auto &r:p.releases) emit_rim(outlets[r.outlet],r.width,r.h,r.vx,r.vz,r.t,r.dt,r.volume);
        p.releases.clear();
    };
    if (patch) receive(*patch);
    for (auto &p:guards) receive(*p);
    flush_rim(audit.elapsed_s-dt);
    if (!drains.empty() || !flight.columns.empty()) drain_stock(dt);
    if (flight.packets.empty() && flight.foam.empty() && flight.wet_wall.empty() && !patch && guards.empty()) {
        flight.impacts.clear();audit.flight_m3=flight.vertical_volume();return;
    }
    // 按口门归并后只需要一个扫掠缓存。风场在当前接受步按 32 m 单元复用。
    auto &samples=flight_bed;
    if (samples.size()>65536) samples.clear();
    FlightScene scene{cache.terrain().cloud_y,
        [this,&samples](int i,int j){return flight_site(samples,i,j);},wind,works->bed_version};
    for (auto &p:flight.packets) if (p.source.folded_mouth()) {
        audit.remote_through_m3+=p.rate*dt;
        p.end=audit.elapsed_s;
        p.begin=p.end-p.water.volume_m3/p.rate;
    }
    std::map<FlightCell,FlightVector> local_wind;
    if (wind) scene.wind=[&](FlightVector p,double time) {
        const FlightCell key{int(std::floor(p.x/32.)),int(std::floor(p.z/32.))};
        auto [it,inserted]=local_wind.try_emplace(key);
        if (inserted) it->second=wind(p,time);
        return it->second;
    };
    // 读档后延迟剖面由真值重建，风场改变只更新破碎和雾滴轨迹，库存、到达钟不重置。
    for (auto &p:flight.packets) if (p.source.folded_mouth()) {
        const auto sampled=scene.wind?scene.wind(p.source.point,p.end):FlightVector{};
        if (p.profile && (sampled-p.sampled_wind).norm()<=.05) continue;
        FlightWater replacement;
        const auto lip=cell_at(p.source.point);
        FlightScene path{scene.cloud_y,[&](int i,int j) {
            return FlightCell{i,j}==lip?FlightSite{}:scene.site(i,j);
        },scene.wind};
        replacement.prime(p.source,p.rate,p.end,path,p.end-p.begin);
        if (replacement.packets.empty()) continue;
        auto &q=replacement.packets.front();
        if (std::abs(q.begin-p.begin)>1.e-6) continue;
        p.sampled_wind=sampled;
        p.profile=std::move(q.profile);
        p.groups=q.groups;
        for (auto &phase:p.groups) phase.volume*=p.water.volume_m3/q.water.volume_m3;
        p.k=q.k;
        p.alpha=q.alpha;
        p.area=q.area;
    }
    flight.transport(dt,scene);
    if (patch && !patch->still)
        jump_foam(flight,*patch,dt,time_model.report.state==sim::FoldState::Steady);
    for (auto &p:guards) jump_foam(flight,*p,dt);
    flight.advance(audit.elapsed_s-dt,dt,scene);
    for (auto &impact:flight.impacts) accept_impact(impact);
    audit.flight_m3=flight.volume();

}
} // namespace swe
