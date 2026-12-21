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
void jump_foam(FlightWater &flight,const TiledPatch &patch,double dt) {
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
            const double volume=dt*rate;
            if (volume*head>1.e-10)
                flight.foam[{west+neighbor%n,north+neighbor/n}].add(
                    {.1*gravity*head*volume,volume*(-std::expm1(-head/b.h))});
        };
        if (a.hu>0 && k%n<n-1) offer(k+1,faces[k].east,true);
        if (a.hu<0 && k%n>0) offer(k-1,-faces[k-1].east,true);
        if (a.hv>0 && k<n*(n-1)) offer(k+n,faces[k].south,false);
        if (a.hv<0 && k>=n) offer(k-n,-faces[k-n].south,false);
    }
}
}

const FlightWater &TiledMacroWater::flight() const {return domain_->flight;}
void TiledMacroWater::set_wind(FlightWind wind) {domain_->wind=std::move(wind);}

void TiledMacroWater::prime_falls(const WaterfallFlow &natural) {
    auto &d=*domain_;
    if (d.audit.steps || d.audit.initial_flight_m3 || d.audit.elapsed_s!=0.) return;
    const double retained=d.flight.volume();
    // 稳态口按延迟线持有一份 Qτ 开局库存。未接管时入、出同为 Q，净变化为零。
    // 只有开局天然河口进入此表，新增孔、闸门、漫溢均只能走 emit_rim。
    for (const auto &f:natural.falls) if (f.reach>=0 && f.flow>0 && f.y>0) {
        // 已弛豫的本地出口已有实际历史，不能叠加天然历史。
        if (retained>0 && std::any_of(d.flight.packets.begin(),d.flight.packets.end(),[&](const auto &p){
            return !p.source.natural() && !p.source.shaft &&
                std::hypot(f.x-p.source.point.x,f.z-p.source.point.z)<std::max(4.,f.width);
        })) continue;
        auto &p=d.flight.packets.emplace_back();
        p.source={FlightSource::remote|uint32_t(f.reach),{f.x,f.y,f.z},{f.speed*f.nx,0,f.speed*f.nz},f.width};
        p.begin=-flight_time(f.y);
        p.rate=f.flow;
        p.water=sim::WaterParcel::from_volume(-p.begin*p.rate);
        p.groups[0]={p.water.volume_m3,0.,p.source.point-p.source.velocity*p.begin,
                     p.source.velocity+FlightVector{0,9.81*p.begin,0}};
        p.groups[0].point.y=0.;
        p.area=f.flow/std::max(f.speed,1.e-9);
        p.delay_segment=true;
    }
    d.unfold_mouths();
    d.audit.flight_m3=d.flight.volume();
    d.audit.initial_flight_m3=d.audit.flight_m3-retained;
}

void TiledMacroWater::Domain::unfold_mouths() {
    // 页预取不接管。以陆侧格的真实所有权为准，在首个实测通量之前原位移交。
    const double now=audit.elapsed_s;
    FlightWater expanded;
    for (auto &p:flight.packets) if (p.source.folded_mouth()) {
        auto src=p.source;
        const auto pos=src.point-src.velocity*(dx/std::max(src.velocity.norm(),1.e-9));
        const auto b=blocks.find(TileKey::at(pos.x,pos.z));
        const int k=b==blocks.end()?-1:b->second.tile->zone_at(pos.x,pos.z);
        const bool near=patch && patch->index(pos.x,pos.z)>=0;
        if (!near && (k<0 || (!b->second.zones[k].awake && !b->second.zones[k].detailed()))) continue;
        const double age=p.water.volume_m3/p.rate;
        src.id=FlightSource::history|uint32_t(src.id);
        FlightWater line;
        line.emit(src,now-age,now,p.water);
        // 历史口只有云海端点。首次接触恰在 now，不能预结未来的落地量。
        line.advance(now-age,age,{-1.,{},wind});
        for (auto &q:line.packets) expanded.packets.push_back(std::move(q));
        p.water={};
    }
    if (expanded.packets.empty()) return;
    auto &v=flight.packets;
    v.erase(std::remove_if(v.begin(),v.end(),[](const auto &p){return !p.water.volume_m3;}),v.end());
    v.insert(v.end(),expanded.packets.begin(),expanded.packets.end());
    audit.flight_m3=flight.volume();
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
    flight.emit(source,t,t+dt,sim::WaterParcel::from_volume(volume));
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
        FlightSource from{s.id,{s.x,s.bed_y,s.z},{s.vx,-s.jet_speed_m_s,s.vz},0.,.05,s.air_core,true};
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
            // 旧柱尚在孔中时，新汇入量进入同一控制体，不能再并列发射第二股满孔射流。
            auto &c=*it;
            const double v=c.water.volume_m3;
            c.water.merge(water);
            from.velocity=(c.source.velocity*v+from.velocity*d.accepted)*(1./c.water.volume_m3);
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
        c.original=std::max(0.,c.original-moved.volume_m3);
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
        if (zone.fine) audit.fine_current_m3=solver.audit_.current_m3;
        else {restrict_guard(p);audit.macro_current_m3+=v;}
    } else {
        seed(zone);
        const double mass=zone.volume;
        zone.velocity={(mass*zone.velocity.vx()+v*u.x),(mass*zone.velocity.vz()+v*u.z),mass+v,mass+v};
        zone.volume+=v;
        zone.level=zone.bed->storage.level(zone.volume);
        zone.evolved=true;
        audit.macro_current_m3+=v;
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
    if (!drains.empty() || !flight.columns.empty()) drain_stock(dt);
    if (flight.packets.empty() && flight.foam.empty() && flight.wet_wall.empty() && !patch && guards.empty()) {
        flight.impacts.clear();audit.flight_m3=flight.vertical_volume();return;
    }
    // 外部风场回调没有线程安全保证。静风大批量求交只读同一接受帧，每个任务自持床面缓存。
    const int count=!wind && flight.packets.size()>=8192?std::max(1,pool.thread_count()):1;
    if (flight_bed.size()<size_t(count)) flight_bed.resize(count);
    std::vector<FlightScene> scenes(count);
    for (int job=0;job<count;++job) {
        auto &samples=flight_bed[job];
        if (samples.size()>65536) samples.clear();
        scenes[job]={cache.terrain().opening?0.:-100.,
            [this,&samples](int i,int j){return flight_site(samples,i,j);},wind};
    }
    for (auto &s:scenes) s.bed_revision=works->bed_version;
    for (auto &p:flight.packets) if (p.source.folded_mouth()) {
        audit.remote_through_m3+=p.rate*dt;
        p.end=audit.elapsed_s;
        p.begin=p.end-p.water.volume_m3/p.rate;
    }
    auto &scene=scenes.front();
    std::map<FlightCell,FlightVector> local_wind;
    if (wind) scene.wind=[&](FlightVector p,double time) {
        const FlightCell key{int(std::floor(p.x/32.)),int(std::floor(p.z/32.))};
        auto [it,inserted]=local_wind.try_emplace(key);
        if (inserted) it->second=wind(p,time);
        return it->second;
    };
    flight.transport(dt,scene);
    if (patch && !patch->still && (!time_model.local || time_model.remeasure)) jump_foam(flight,*patch,dt);
    for (auto &p:guards) jump_foam(flight,*p,dt);
    flight.advance_stripes(audit.elapsed_s-dt,dt,scenes.data(),count,&pool);
    for (auto &impact:flight.impacts) accept_impact(impact);
    audit.flight_m3=flight.volume();

}
} // namespace swe
