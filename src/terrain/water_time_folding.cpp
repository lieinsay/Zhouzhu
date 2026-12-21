#include "water_time_folding.h"
#include "tiled_macro_state.h"
#include "macro_flow.h"
#include "island_body_view.h"
#include "skyisle/island/hydro_input.hpp"

#include <chrono>
#include <stdexcept>

namespace swe {
using namespace tiled;
using sim::FoldState;
namespace {
bool close(double a,double b) {
    return std::abs(a-b)<=1.e-10*std::max({1.,std::abs(a),std::abs(b)});
}
bool repeat(const PeriodicPort::Cycle &a,const PeriodicPort::Cycle &b) {
    if (a.trace.size()!=b.trace.size() || !close(a.seconds,b.seconds) ||
        !close(a.low-a.start,b.low-b.start) || !close(a.high-a.start,b.high-b.start)) return false;
    for (size_t i=0;i<a.trace.size();++i) {
        const auto &x=a.trace[i],&y=b.trace[i];
        if (!close(x.dt,y.dt) || !close(x.in_m3,y.in_m3) ||
            !close(x.out_m3,y.out_m3) || !close(x.work_j,y.work_j)) return false;
    }
    return true;
}
}

PortIntegral StorageLaw::integrate(double v,const WaterPhase &p,double requested,
                                   const sim::GuardSet &guards) const {
    if (!(area_m2>0 && capacity_m3>=v && v>=0 && p.in_m3s>=0 && p.out_m3s>=0 &&
          requested>=0 && std::isfinite(requested+v+p.in_m3s+p.out_m3s+p.power_w)))
        throw std::invalid_argument("invalid storage port");
    auto bounds=guards;
    const double q=p.in_m3s-p.out_m3s;
    double end=sim::GuardSet::never;
    if (orifice_m2>0) {
        if (!(cd>0 && cd<=1.) || p.in_m3s || p.out_m3s) throw std::invalid_argument("mixed orifice law");
        const double root=std::sqrt(v/area_m2);
        const double k=cd*orifice_m2*std::sqrt(2.*gravity)/(2.*area_m2);
        end=root/k;
        bounds.threshold=std::min(end,bounds.threshold);
        const double dt=bounds.span(requested),dh=std::min(root,dt*k);
        return {dt,0.,dt>=end?v:area_m2*dh*(2.*root-dh),0.,dt>=bounds.span(sim::GuardSet::never)};
    }
    if (q>0) end=(capacity_m3-v)/q;
    if (q<0) end=-v/q;
    bounds.threshold=std::min(end,bounds.threshold);
    const double dt=bounds.span(requested);
    return {dt,p.in_m3s*dt,p.out_m3s*dt,p.power_w*dt,dt>=bounds.span(sim::GuardSet::never)};
}

PeriodicPort::PeriodicPort(std::vector<WaterPhase> phases):phases_(std::move(phases)) {
    if (phases_.empty()) throw std::invalid_argument("empty signal");
    for (const auto &p:phases_) if (!(p.seconds>0 && std::isfinite(p.seconds)))
        throw std::invalid_argument("invalid signal period");
}

void PeriodicPort::invalidate() {
    report_.state=FoldState::Unfolded;
    report_.tripped=true;
    excursion_.update(1.,0);
    report_.cooldown=excursion_.cooldown_s;
    observed_={};
}

PortIntegral PeriodicPort::advance(const StorageLaw &storage,double v,double requested,
                                   sim::GuardSet guards,bool fold) {
    if (!(requested>=0 && std::isfinite(requested+v)) || v<0)
        throw std::invalid_argument("invalid control interval");
    if (std::isfinite(expected_) && !close(v,expected_)) invalidate();
    PortIntegral total;
    const double limit=guards.span(requested);
    report_.guards=guards;
    report_.tripped=false;
    const double initial=v;
    while (total.dt<limit) {
        const double remaining=limit-total.dt;
        if (index_==0 && !partial_.dt) {
            current_.start=current_.low=current_.high=v;
            const auto &c=observed_;
            if (fold && (report_.state==FoldState::Periodic || report_.state==FoldState::Steady) &&
                    c.seconds>0 && remaining>=c.seconds) {
                const double delta=c.in-c.out;
                // 逐相位从本次起点重建前缀包络，外界缩小库容也不能越过边界。
                double lo=v,hi=v,h=v;
                for (const auto &s:c.trace) {
                    h+=s.in_m3-s.out_m3;
                    lo=std::min(lo,h); hi=std::max(hi,h);
                }
                double k=std::floor(remaining/c.seconds);
                if (delta>0) k=std::min(k,std::ceil((storage.capacity_m3-hi)/delta));
                if (delta<0) k=std::min(k,std::ceil(lo/-delta));
                if (delta!=0 && std::any_of(phases_.begin(),phases_.end(),
                        [](auto p){return std::isfinite(p.stop_m3);})) k=0.;
                if (k>=1 && lo>0 && hi<storage.capacity_m3) {
                    total.dt+=k*c.seconds;
                    total.in_m3+=k*c.in;
                    total.out_m3+=k*c.out;
                    total.work_j+=k*c.work;
                    report_.cycles+=uint64_t(k);
                    ++report_.jumps;
                    v+=k*delta;
                    continue;
                }
            }
        }
        const auto &p=phases_[index_];
        double duration=p.seconds-partial_.dt;
        const double q=p.in_m3s-p.out_m3s;
        if (q && std::isfinite(p.stop_m3)) {
            const double hit=(p.stop_m3-v)/q;
            if (hit>0.) duration=std::min(duration,hit);
        }
        const auto step=storage.integrate(v,p,std::min(remaining,duration));
        total.dt+=step.dt;
        total.in_m3+=step.in_m3;
        total.out_m3+=step.out_m3;
        total.work_j+=step.work_j;
        v=initial+(total.in_m3-total.out_m3);
        current_.seconds+=step.dt;
        current_.low=std::min(current_.low,v);
        current_.high=std::max(current_.high,v);
        partial_.dt+=step.dt;
        partial_.in_m3+=step.in_m3;
        partial_.out_m3+=step.out_m3;
        partial_.work_j+=step.work_j;
        excursion_.update(0.,step.dt);
        if (step.hit) {total.hit=true;break;}
        if (step.dt<duration) break;
        current_.trace.push_back(partial_);
        current_.in+=partial_.in_m3;
        current_.out+=partial_.out_m3;
        current_.work+=partial_.work_j;
        partial_={};
        index_=(index_+1)%phases_.size();
        if (index_==0) {
            if (fold && repeat(current_,observed_) && excursion_.can_refold())
                report_.state=phases_.size()>1?FoldState::Periodic:FoldState::Steady;
            else if (report_.state==FoldState::Periodic) invalidate();
            observed_=std::move(current_);
            current_={};
        }
    }
    total.hit|=total.dt>=guards.span(sim::GuardSet::never);
    if (total.hit) invalidate();
    expected_=v;
    report_.guards.input=std::max(0.,guards.input-total.dt);
    report_.guards.threshold=std::max(0.,guards.threshold-total.dt);
    report_.guards.collision=std::max(0.,guards.collision-total.dt);
    report_.guards.error=std::max(0.,guards.error-total.dt);
    report_.margin=std::min(v,storage.capacity_m3-v)/storage.area_m2;
    report_.cooldown=excursion_.cooldown_s;
    return total;
}

void TiledMacroWater::Domain::invalidate_time(bool trip) {
    auto &m=time_model;
    const auto jumps=m.report.jumps,retries=m.report.retries;
    const auto events=m.report.events;
    const auto crossing=m.report.crossing_s;
    m={};
    m.report.jumps=jumps;
    m.report.retries=retries;
    m.report.events=events;
    m.report.crossing_s=crossing;
    if (trip) {
        m.error.update(1.,0.);
        m.report.cooldown=m.error.cooldown_s;
        m.report.tripped=true;
        if (periodic) periodic->invalidate();
    }
}

// 窗内只受自己的控制端口和观测仪表约束。外域另选 L0 步长，
// 出流、白沫、湿壁和在途尾水均由独立账本推进。
bool TiledMacroWater::Domain::needs_observation() const {
    if (!patch) return false;
    if (patch->gauge.edge>=0 || !patch->solver->meters_.empty()) return true;
    // 热交接时上游仍有活动水工，湿崖口必须先实测，不把旧的天然流束当成新边界。
    if (!guards.empty() && !works->sources.empty()) for (const auto &rim:patch->rims) {
        const auto &f=faces[rim.face];
        const int k=rim.site+(f.a?0:f.link->along_x?1:n);
        if (patch->solver->cells()[k].h>0.) return true;
    }
    for (const auto &[id,s]:works->sources)
        if (s.start_s+s.ramp_s>audit.elapsed_s && patch->forcing.active(audit.elapsed_s)) return true;
    for (const auto &c:flight.columns) if (c.original>0.) return true;
    return false;
}

void TiledPatch::disturb(double x,double z) {
    const int k=index(x,z);
    if (k<0) return;
    const int c=partition(k);
    for (int j=std::max(0,c/16-1);j<=std::min(15,c/16+1);++j)
        for (int i=std::max(0,c%16-1);i<=std::min(15,c%16+1);++i) disturbed.set(j*16+i);
}

void TiledPatch::decode(double dt) {
    auto &s=*solver;
    auto &mask=s.decoded_;
    if (disturbed.none() || disturbed.all()) {mask.clear();return;}
    const auto &v=s.cells();
    if (baseline.empty()) baseline=v;
    // 只比较当前波前一圈。按局部特征速度向内检查下一步能碰到分区界的柱，
    // 含一个重构模板宽度，未改变的远端湿格不会继续扩张。
    auto next=disturbed;
    for (int c=0;c<256;++c) if (disturbed[c]) {
        const int first=(c/16)*4096+(c%16)*16;
        auto offer=[&](int dest,int k,int step,int stride) {
            if (next[dest]) return;
            for (int i=0;i<16;++i,k+=step) {
                for (int j=0;j<16;++j) {
                    const int a=k-j*stride;
                    const auto &q=v[a],&old=baseline[a];
                    const double speed=q.h>0.?std::sqrt(gravity*q.h)+
                        std::max(std::abs(q.hu),std::abs(q.hv))/q.h:0.;
                    if (j*dx>speed*dt+2*dx) continue;
                    const double change=std::abs(q.h-old.h)+
                        (std::abs(q.hu-old.hu)+std::abs(q.hv-old.hv))/std::max(1.,speed);
                    if (change>1.e-5 || (!j && !s.bed()[a].holds_water() && v[a+stride].h>0.)) {
                        next.set(dest);return;
                    }
                }
            }
        };
        if (c%16) offer(c-1,first,n,-1);
        if (c%16<15) offer(c+1,first+15,n,1);
        if (c/16) offer(c-16,first,1,-n);
        if (c/16<15) offer(c+16,first+15*n,1,n);
    }
    disturbed=next;
    if (disturbed.all()) {mask.clear();return;}
    if (mask_blocks==disturbed && !mask.empty()) return;
    mask_blocks=disturbed;
    s.active_.clear();
    mask.assign(n*n,0);
    s.rows_.assign(n,{});s.columns_.assign(n,{});
    for (int c=0;c<256;++c) if (disturbed[c]) {
        const int x=c%16*16,z=c/16*16;
        for (int j=z;j<z+16;++j) {
            for (int i=x;i<x+16;++i) mask[j*n+i]=1;
            auto &row=s.rows_[j];
            if (!row.empty() && row.back().end==x) row.back().end+=16;
            else row.push_back({x,x+16});
        }
        for (int i=x;i<x+16;++i) {
            auto &col=s.columns_[i];
            if (!col.empty() && col.back().end==z) col.back().end+=16;
            else col.push_back({z,z+16});
        }
    }
    for (int j=0;j<n;++j) for (auto run:s.rows_[j]) for (int i=run.begin;i<run.end;++i) {
        const int k=j*n+i;
        for (int p:{i?k-1:k,i+1<n?k+1:k,j?k-n:k,j+1<n?k+n:k})
            if (!mask[p]) mask[p]=2;
    }
    for (int k=0;k<n*n;++k) if (mask[k]) s.active_.push_back(k);
    local_sources.assign(natural_count,{});
    local_weights.assign(natural_count,0.);
    remote_cells.assign(natural_count,{});
    for (size_t i=0;i<natural_count;++i) for (auto &p:sources[i].cells) {
        if (mask[p.row*n+p.column]) {
            local_sources[i].cells.push_back(p);
            local_weights[i]+=p.weight;
        } else remote_cells[i].push_back(p);
    }
}

double TiledPatch::round_trip() const {
    double total=0.; size_t count=0;
    const auto &v=solver->cells();
    for (int k=0;k<n*n;++k) if (disturbed[partition(k)] && v[k].h>.02) {
        total+=v[k].h;
        ++count;
    }
    return count?2.*cell_m/std::sqrt(gravity*(total/count)):.5;
}

void TiledMacroWater::Domain::compile_window() {
    group_lakes();
    auto &m=time_model;
    // 干岸邻格也属于静态剖面。否则任何远端未登记的干格都会把相邻湿面
    // 拉回动量求解器，即使此处没有波前。
    for (auto &[key,block]:blocks) for (auto &z:block.zones)
        if (!z.detailed() && (!z.distance_m || z.awake) && !z.bed->modified) z.compiled=true;
    for (const auto &share:shares) share.zone->compiled=false;
    compile_routes();
}

namespace {
struct TemporalChange {
    double dh=0.,dq=0.,volume=0.,flow=0.,peak=0.;
    size_t wet=0;
    void sample(const std::vector<State> &now,const std::vector<State> &before) {
        for (size_t k=0;k<now.size();++k) {
            const auto &a=now[k],&b=before[k];
            const double change=std::abs(a.hu-b.hu)+std::abs(a.hv-b.hv);
            dh=std::max(dh,std::abs(a.h-b.h));
            volume+=a.h;
            wet+=a.h>0.;
            flow+=std::abs(a.hu)+std::abs(a.hv);
            dq+=change;
            peak=std::max(peak,change);
        }
    }
    double head_rate(double dt) const {return dh/dt;}
    double flux_rate(double dt) const {return dq/(std::max({1.,flow,.01*volume})*dt);}
    double residual(double dt) const {return std::max(head_rate(dt)/.05,flux_rate(dt)/.15);}
};
}

bool TiledPatch::forced(double now) const {
    if (forcing.active(now) || sources.size()>natural_count || !solver->drain_shafts().empty()) return true;
    return works && !works->dams.empty() && std::any_of(solver->bed().begin(),solver->bed().end(),
        [](const auto &b){return b.dam;});
}

bool TiledPatch::settled(double dt,double now) {
    auto &a=departure;
    const auto &cells=solver->cells();
    // 每个保护窗独立观测。局部动量峰值另作上界，不能让大面积静水掩盖小范围脉冲。
    const bool active=forced(now);
    if (active || a.previous.empty()) {
        a.residual.update(1.,0.);
        a.quiet_s=0.;
        if (active) a.previous.clear();
        else a.previous=cells;
        return false;
    }
    TemporalChange change;
    change.sample(cells,a.previous);
    a.previous=cells;
    const double error=std::max(change.residual(dt),change.peak/(.15*dt));
    a.residual.update(error,dt);
    a.quiet_s=error<.8?a.quiet_s+dt:0.;
    // 分区的缓慢回波可能在短观测窗内近似静止。留出重力波往返一格的时间，
    // 水膜以下按湿干容差封顶，干窗仅需常规观测和冷却。
    const double h=change.wet?change.volume/change.wet:0.;
    const double travel=h>0.?2.*cell_m/std::sqrt(gravity*std::max(.02,h)):0.;
    return a.quiet_s>=std::max(.5,travel) && a.residual.can_refold();
}

void TiledMacroWater::Domain::observe(double dt) {
    auto &m=time_model;
    if (needs_observation()) {
        if (m.observed || !m.graph.nodes.empty()) invalidate_time();
        return;
    }
    auto &r=m.report;
    if (patch && patch->still && patch->quiet_guard.can_refold() && works->sources.empty() &&
            !cache.terrain().hydro && !audit.flight_m3 &&
            std::all_of(faces.begin(),faces.end(),[](const auto &f){return f.q==0.;}) &&
            std::all_of(active.begin(),active.end(),[](const auto *z){
                return !z->velocity.vx() && !z->velocity.vz() && !z->distance_m;
            })) {
        passive=dormant=true;
        r.state=FoldState::Dormant;
        return;
    }
    r.tripped=false;
    TemporalChange change;
    // 新接管的远页只追加面，不能重置本窗的重力波观测期。
    const bool initial=patch?m.previous.empty():
        (m.discharge.size()!=faces.size() || m.previous.size()!=active.size());
    m.discharge.resize(faces.size());
    for (size_t i=0;i<faces.size();++i) {
        const auto &f=faces[i];
        if (!f.listed && !(f.a && f.a->fine) && !(f.b && f.b->fine)) continue;
        if (!patch || (f.a && f.a->fine) || (f.b && f.b->fine)) {
            if (!initial) change.dq+=std::abs(f.q-m.discharge[i]);
            change.flow+=std::abs(f.q);
        }
        m.discharge[i]=f.q;
    }
    if (patch) {
        const auto &v=patch->solver->cells();
        if (!initial) change.sample(v,m.previous);
    }
    if (!patch) {
        m.previous.resize(active.size());
        for (size_t i=0;i<active.size();++i) {
            const auto &z=*active[i];
            if (!initial && z.opened && z.volume>0.)
                change.dh=std::max(change.dh,std::abs(m.previous[i].h-z.level.stage_m));
            m.previous[i].h=z.level.stage_m;
            change.volume+=z.volume/(dx*dx);
        }
    }
    if (patch && !drains.empty()) {
        // 孔周已由竖向端口吸收的准稳态降深与外传波分开观测。守卫同时要求
        // 库区净降深、每一个湿周水头和相对泄量在一整个往返期内稳定。
        const bool first=m.heads.size()!=drains.size();
        m.heads.resize(drains.size());m.rates.resize(drains.size());
        double head_change=0.,flux_change=0.;
        for (size_t i=0;i<drains.size();++i) {
            const auto &s=drains[i].geometry.state;
            head_change=std::max(head_change,std::abs(s.mean_depth_m-m.heads[i]));
            flux_change=std::max(flux_change,std::abs(s.flow_m3s-m.rates[i])/std::max(1.,s.flow_m3s));
            m.heads[i]=s.mean_depth_m;m.rates[i]=s.flow_m3s;
        }
        if (first || initial) {m.previous=patch->solver->cells();m.observed=0.;return;}
        const auto &v=patch->solver->cells();
        double dh=0.,wet=0.;
        for (size_t k=0;k<v.size();++k) if (v[k].h>0. || m.previous[k].h>0.) {
            const auto &sec=patch->solver->sections()[k];
            dh+=sec.stored_depth(v[k].h)-sec.stored_depth(m.previous[k].h);
            wet+=v[k].h<sec.bank_m?sec.hi-sec.lo:1.;
        }
        change.dh=std::max(head_change,wet?std::abs(dh)/wet:0.);
        change.dq=std::max(change.dq,flux_change*change.flow);
    }
    if (patch) m.previous=patch->solver->cells();
    if (initial) {m.observed=0;return;}
    // 以湿水柱体积约束静水附近的速度残差，避免用接近零的净通量作分母。
    const double interval=std::max(.01,dt);
    r.stage_error=change.head_rate(interval);
    r.flux_error=change.flux_rate(interval);
    const double residual=change.residual(interval);
    m.error.update(residual,dt);
    r.cooldown=m.error.cooldown_s;
    r.margin=1.-residual;
    m.observed=residual<.8 ? m.observed+dt : 0.;
    if (m.observed>=.5 && m.error.can_refold() &&
            (!patch || patch->disturbed.none() || m.observed>=patch->round_trip())) {
        compile_routes();
    }
}

namespace {
using Clock=std::chrono::steady_clock;

double weather_span(const MacroTerrain &t,double now) {
    if (!t.hydro || t.reference_s) return sim::GuardSet::never;
    const auto &input=*t.hydro;
    const double seconds=now+input.identity().start_seconds;
    return input.day_seconds-std::fmod(seconds,input.day_seconds);
}
}

void TiledMacroWater::Domain::compile_routes() {
    group_lakes();
    auto &m=time_model;
    const auto prior=m.report;
    m={};
    m.report=prior;
    auto &graph=m.graph;
    const size_t none=HydraulicPort::outside;
    std::vector<size_t> basins(lakes.size(),none);
    // 连通且同一基准的湿湖只注册一个库存。初始形貌复杂的河段另保留纵向偏移。
    for (auto *z:active) {
        size_t id=graph.nodes.size();
        if (z->basin>=0 && !z->guarded) {
            auto &key=basins[z->basin];
            if (key==none) key=id;
            id=key;
        }
        if (id==graph.nodes.size()) {
            graph.nodes.emplace_back();
            m.owners.emplace_back();
        }
        z->fold_index=id;
        auto &owner=m.owners[id];
        owner.basin=z->basin;
        if (z->fine) {owner.window=patch.get();continue;}
        owner.macro.push_back(z);
        accumulate_volume(graph.nodes[id].volume,owner.compensation,z->volume);
    }
    const auto compile_patch=[&](TiledPatch &p) {
        auto &s=*p.solver;
        for (int k=0;k<n*n;++k) if (auto *z=p.sites[k]) {
            const auto id=z->fold_index;
            auto &node=graph.nodes[id];
            auto &owner=m.owners[id];
            const auto &q=s.cells()[k];
            const auto &section=s.sections()[k];
            // 沿坡采用 H_k=H+δ_k，故导数为 1。库区的 δ 恒为零。
            const double bed=s.bed()[k].bed_y;
            double datum=bed;
            if (z->basin<0 && (z->bed->datum || z->bed->river || z->guarded) && q.h>0.) {
                const double reference=z->bed->storage.level(z->bed->initial_m3).stage_m;
                datum=reference-q.h;
            }
            node.storage.add(datum,section,dx*dx);
            owner.fine.push_back({k,datum});
            accumulate_volume(node.volume,owner.compensation,dx*dx*section.stored_depth(q.h));
        }
        for (size_t i=0;i<p.natural_count;++i) {
            std::map<size_t,double> weights;
            for (auto &q:p.sources[i].cells) weights[p.sites[q.row*n+q.column]->fold_index]+=q.weight;
            for (auto [id,a]:weights) m.allocation.push_back({i,id,a/p.parts[i].area,&p});
        }
    };
    if (patch) compile_patch(*patch);

    for (const auto &[id,s]:works->sources) {
        auto footprint=work_footprint(*cache.terrain().bed,s);
        for (const auto &p:footprint.sites) {
            auto &b=blocks.at(TileKey::at(p.x,p.z));
            auto &z=b.zones.at(b.tile->zone_at(p.x,p.z));
            if (!z.guarded) m.work.push_back({size_t(id),z.fold_index,p.area/footprint.area,z.fine?patch.get():z.guarded});
        }
    }
    for (size_t i=0;i<graph.nodes.size();++i) {
        auto &owner=m.owners[i];
        auto &node=graph.nodes[i];
        if (!owner.window && owner.macro.size()==1) node.storage.compact=&owner.macro.front()->bed->storage;
        else for (auto *z:owner.macro) node.storage.merge(z->bed->storage);
        node.storage.finish();
        m.reference.push_back(node.storage.level(node.volume).stage_m);
    }
    if (patch) {
        auto &s=*patch->solver;
        // 松弛缓存是一条已积分的参考轨，不能把时间平稳误作空间平坦。
        // 唤醒时先做一次零时长逐柱往返，采用与隐式步相同的水头误差界。
        // 拒绝前保留解码掩码、原水柱和所有面动量，等待下一个稳定窗。
        if (wakes) {
            double error=0.;
            for (size_t i=0;i<m.owners.size();++i) for (const auto &c:m.owners[i].fine) {
                const double h=std::max(0.,m.reference[i]-c.datum);
                error=std::max(error,std::abs(h-s.cells()[c.k].h));
            }
            if (error>.002) {
                invalidate_time();
                time_model.report.stage_error=error;
                ++time_model.report.retries;
                for (auto *z:active) z->compiled=false;
                return;
            }
        }
        patch->disturbed.reset();
        patch->baseline.clear();patch->mask_blocks.reset();
        s.decoded_.clear();
    }
    for (size_t i=0;i<interfaces.size();++i) {
        const auto &f=faces[interfaces[i].exchange.link];
        if (f.a->fold_index==f.b->fold_index) m.owners[f.a->fold_index].shared=i;
    }
    std::map<std::pair<int,size_t>,size_t> shafts;
    std::vector<double> perimeter(drains.size());
    for (auto &d:drains) perimeter[&d-drains.data()]=dx*d.geometry.perimeter.size();
    for (size_t i=0;i<faces.size();++i) {
        const auto &f=faces[i];
        m.discharge.push_back(f.q);
        if ((f.a && (!f.a->listed || f.a->guarded)) || (f.b && (!f.b->listed || f.b->guarded))) continue;
        if (!f.a || !f.b) {
            auto *z=f.a?f.a:f.b;
            const auto id=z->fold_index;
            size_t j=f.outlet;
            for (const auto &band:f.link->profile.bands()) {
                const auto index=j++;
                auto &o=outlets[index];
                HydraulicPort port;
                port.from=id;
                port.width=band.width_m;
                port.sill=o.sill_m;
                port.reference=m.reference[id];
                if (o.shaft>=0) {
                    auto &d=drains[o.shaft];
                    port.kind=HydraulicPort::Shaft;
                    port.shaft=&d.geometry.state;
                    port.share=band.width_m/perimeter[o.shaft];
                    const auto &s=*port.shaft;
                    for (auto &r:s.wet_rim) if (r.x==o.x-o.nx && r.z==o.z-o.nz && r.depth_m>0.) {
                        port.normal=r.nx*r.vx+r.nz*r.vz;
                        break;
                    }
                    const auto [it,first]=shafts.emplace(std::make_pair(o.shaft,id),graph.ports.size());
                    if (first) {
                        graph.ports.push_back(port);
                        m.links.push_back({i,index,f.a?1.:-1.});
                    }
                    auto &combined=graph.ports[it->second];
                    combined.sill=std::min(combined.sill,o.sill_m);
                    if (!first) combined.share+=port.share;
                    combined.rim.push_back({o.sill_m,band.width_m,port.normal});
                    m.links[it->second].rim.push_back({i,index,f.a?1.:-1.});
                    continue;
                } else {
                    if (!(o.flow_m3s>0.)) continue;
                    port.kind=HydraulicPort::River;
                    port.flow=o.flow_m3s;
                    port.gain=1.5*port.flow/std::max(.01,port.reference-port.sill);
                }
                graph.ports.push_back(port);
                m.links.push_back({i,index,f.a?1.:-1.});
            }
            continue;
        }
        const auto a=f.a->fold_index,b=f.b->fold_index;
        if (a==b) continue;
        const bool changed=f.a->bed->modified || f.b->bed->modified;
        if (!changed && !f.bank.side && (!f.q || (!f.dynamic && cache.terrain().opening &&
                !f.a->bed->datum && !f.b->bed->datum))) continue;
        for (bool forward:{true,false}) {
            HydraulicPort port;
            port.from=forward?a:b;port.to=forward?b:a;
            port.reference=m.reference[port.from];
            port.tail=m.reference[port.to];
            port.sill=f.link->profile.opening(forward);
            if (changed || f.bank.side) {
                port.kind=changed?HydraulicPort::Gate:HydraulicPort::Bank;
                port.characteristic=!changed;
                // 每条带沿用含闸门高度的实际床槛。未达门槛前无可动库存。
                for (const auto &band:f.link->profile.bands()) if (band.sill_m==f.link->profile.sill())
                    port.width+=band.width_m;
                if (!changed && port.reference>port.sill) continue;
            } else {
                if ((f.q>0.)!=forward) continue;
                port.characteristic=bool(cache.terrain().opening);
                port.flow=port.characteristic?0.:std::abs(f.q);
                port.gain=1.5*std::abs(f.q)/std::max(.01,port.reference-port.sill);
                for (const auto &band:f.link->profile.bands()) port.width+=band.width_m;
                const auto &v=(forward?f.a:f.b)->velocity;
                port.normal=(forward?1.:-1.)*(f.link->along_x?v.vx():v.vz());
                if (port.characteristic) port.sill=std::max(port.sill,port.reference);
            }
            graph.ports.push_back(port);
            m.links.push_back({i,none,forward?1.:-1.});
        }
    }
    for (const auto &[key,index]:shafts) {
        auto &p=graph.ports[index];
        const auto &s=*p.shaft;
        double available=0.,width=0.;
        for (const auto &r:p.rim) {
            available+=r.width*std::max(0.,p.reference-r.sill);
            width+=r.width;
        }
        // 孔周的局部径向加速已消耗一部分库区水头，按实测湿周的速度头校准。
        if (s.mean_depth_m>0. && available>0.) p.head_ratio=std::min(1.,s.mean_depth_m*width/available);
    }
    // 泵与孔口、闸门竞争同一节点的可动库存。相同节点的全部泵合并为
    // 一条定流需求，实际外排在图求解后再按原足迹交割。
    std::set<size_t> pumps;
    for (const auto &a:m.work) {
        const auto &s=works->sources.at(a.source);
        if (s.flow_m3s<0. || s.start_flow_m3s<0.) pumps.insert(a.node);
    }
    for (auto id:pumps) {
        HydraulicPort p;
        p.kind=HydraulicPort::Pump;p.from=id;
        p.sill=graph.nodes[id].storage.level(0.).stage_m;
        graph.ports.push_back(p);
    }
    graph.compile();
    m.report.state=FoldState::Steady;
    m.report.tripped=false;
    m.report.cooldown=0.;
    m.report.margin=1.;
}

double TiledMacroWater::Domain::solve_graph(double limit) {
    auto &m=time_model;
    auto &graph=m.graph;
    const auto none=HydraulicPort::outside;
    for (int attempt=0;attempt<20;++attempt,limit*=.5) {
        auto control=periodic;
        double dt=limit;
        PortIntegral phase;
        size_t reservoir=none;
        if (control) {
            auto &b=blocks.at(TileKey::at(port_x,port_z));
            auto &z=b.zones.at(b.tile->zone_at(port_x,port_z));
            reservoir=z.fold_index;
            const auto &node=graph.nodes[reservoir];
            StorageLaw tank{node.storage.level(node.volume).surface_m2};
            sim::GuardSet bounds;
            if (!controls.empty()) bounds.input=controls.begin()->first-audit.elapsed_s;
            const bool isolated=std::none_of(graph.ports.begin(),graph.ports.end(),[&](const auto &p) {
                return p.from==reservoir || p.to==reservoir;
            });
            phase=control->advance(tank,node.volume,dt,bounds,isolated && works->sources.empty() && !cache.terrain().hydro);
            dt=phase.dt;
        }
        if (!(audit.elapsed_s+dt>audit.elapsed_s)) break;
        auto plan=plan_sources(dt);
        std::vector<double> fine_net(graph.nodes.size()),pump(graph.nodes.size()),fine_demand(graph.nodes.size());
        double hydro=0.,err=0.,in=phase.in_m3,taken=phase.out_m3,fine_in=0.,fine_out=0.,fine_pump=0.;
        for (auto &v:graph.nodes) v.input=0.;
        if (reservoir!=none) graph.nodes[reservoir].input=phase.in_m3-phase.out_m3;
        for (auto *z:active) if (!z->detailed()) {
            const double a=plan.supply(*z);
            graph.nodes[z->fold_index].input+=a;
            accumulate_volume(hydro,err,a);
        }
        for (auto &a:m.allocation) {
            const double v=a.window->sources[a.source].flow_m3s*dt*a.weight;
            graph.nodes[a.node].input+=v;
            if (a.window==patch.get()) fine_net[a.node]+=v;
            accumulate_volume(hydro,err,v);
        }
        plan.verify();
        for (auto &a:m.work) {
            const double v=plan.works.at(a.source)*a.weight;
            if (v>=0.) {
                graph.nodes[a.node].input+=v;
                in+=v;
                if (patch && a.window==patch.get()) {fine_in+=v;fine_net[a.node]+=v;}
            } else {
                pump[a.node]-=v;
                if (patch && a.window==patch.get()) fine_demand[a.node]-=v;
            }
        }
        for (size_t j=m.links.size();j<graph.ports.size();++j) {
            auto &p=graph.ports[j];
            p.flow=pump[p.from]/dt;
        }
        HydraulicGraph::Result result;
        if (!graph.solve(dt,result)) {++m.report.retries;continue;}
        for (size_t j=m.links.size();j<graph.ports.size();++j) {
            const auto &tx=result.transfers[j];
            if (!tx.volume) continue;
            taken+=tx.volume;
            const double local=tx.volume*(fine_demand[tx.from]/pump[tx.from]);
            fine_net[tx.from]-=local;
            fine_pump+=local;
        }
        // 通过守恒验算才允许写入面寄存器、精细动量、控制列和延迟线。
        double expected=0.,ec=0.,actual=0.,ac=0.;
        for (size_t i=0;i<graph.nodes.size();++i) {
            accumulate_volume(expected,ec,graph.nodes[i].volume+graph.nodes[i].input);
            accumulate_volume(actual,ac,result.volume[i]);
        }
        for (const auto &tx:result.transfers) if (tx.to==none) accumulate_volume(actual,ac,tx.volume);
        if (std::abs(expected-actual)>=1.e-12*std::max(1.,expected)) {++m.report.retries;continue;}
        if (control) {
            m.report=control->report();
            periodic=phase.hit?std::nullopt:std::move(control);
        }
        m.report.events|=result.events;
        for (size_t i=0;i<result.crossing.size();++i)
            if (result.crossing[i]) m.report.crossing_s[i]=audit.elapsed_s+result.crossing[i];
        m.report.retries+=result.retries;
        m.report.stage_error=result.head_error;
        m.report.flux_error=result.flow_error;
        m.report.guards.input=weather_span(cache.terrain(),audit.elapsed_s+dt);
        ++m.report.jumps;
        for (auto &r:interfaces) faces[r.exchange.link].trial=0.;
        for (const auto &l:m.links) {
            auto &f=faces[l.face];
            f.trial=0.;
            if (l.outlet!=none) f.q=0.;
        }
        for (auto &d:drains) d.geometry.state.wet_rim.clear();
        for (size_t j=0;j<m.links.size();++j) {
            const auto &link=m.links[j];
            auto &f=faces[link.face];
            const auto &tx=result.transfers[j];
            if (!link.rim.empty()) {
                const auto &p=graph.ports[j];
                auto &s=drains[outlets[link.outlet].shaft].geometry.state;
                const auto &node=graph.nodes[tx.from];
                const double start=node.storage.level(node.volume).stage_m;
                const double end=node.storage.level(result.volume[tx.from]).stage_m;
                double weight=0.;
                std::vector<double> shares;
                for (auto &b:p.rim) {
                    const double h=std::max(0.,(std::max(start,end)-b.sill)*p.head_ratio);
                    const double speed=std::max({0.,b.normal,(b.normal+2.*std::sqrt(gravity*h))/3.});
                    weight+=b.width*h*speed;
                    shares.push_back(weight);
                }
                double prior=0.;
                for (size_t k=0;k<link.rim.size();++k) {
                    const auto &r=link.rim[k];
                    auto &face=faces[r.face];
                    auto &o=outlets[r.outlet];
                    const double total=weight>0.?tx.volume*(shares[k]/weight):tx.volume*((k+1.)/link.rim.size());
                    const double amount=total-prior;
                    prior=total;
                    const auto &b=p.rim[k];
                    const double h=std::max(0.,(end-b.sill)*p.head_ratio);
                    if ((face.a?face.a:face.b)->fine) {fine_out+=amount;fine_net[tx.from]-=amount;}
                    if (k==0 || r.face!=link.rim[k-1].face) face.trial=0.;
                    face.trial+=r.sign*amount;
                    face.q=face.trial/dt;
                    o.volume_m3+=amount;
                    o.flow_m3s=amount/dt;
                    if (h>0.) s.wet_rim.push_back({o.x-o.nx,o.z-o.nz,o.sill_m,h,o.nx,o.nz,o.flow_m3s});
                    if (amount>0.) emit_rim(o,b.width,h,b.normal*o.nx,b.normal*o.nz,audit.elapsed_s,dt,amount);
                }
                continue;
            }
            f.trial+=tx.volume*link.sign;
            const auto *from=link.sign>0?f.a:f.b;
            if (from->fine) fine_net[tx.from]-=tx.volume;
            if (tx.to!=none) {
                if ((link.sign>0?f.b:f.a)->fine) fine_net[tx.to]+=tx.volume;
                f.q=(cache.terrain().opening?m.discharge[link.face]:0.)+f.trial/dt;
                if (f.bank.side) f.bank.accept((from->bed->river?1.:-1.)*tx.volume);
                continue;
            }
            auto &o=outlets[link.outlet];
            o.volume_m3+=tx.volume;
            o.flow_m3s=tx.volume/dt;
            f.q=f.trial/dt;
            const auto &p=graph.ports[j];
            const double h=std::max(0.,graph.nodes[tx.from].storage.level(result.volume[tx.from]).stage_m-p.sill);
            if (from->fine) fine_out+=tx.volume;
            if (tx.volume>0.) emit_rim(o,p.width,h,p.normal*o.nx,p.normal*o.nz,audit.elapsed_s,dt,tx.volume);
        }
        for (auto &d:drains) {
            auto &s=d.geometry.state;
            double supply=0.;
            for (const auto &p:s.wet_rim) supply+=dx*p.depth_m*(2./3.)*std::sqrt(gravity*p.depth_m);
            s.limit(supply,gravity);
            if (d.fine>=0) patch->solver->shafts_[d.fine].state=s;
        }
        double macro=0.,mc=0.,fine=0.,fc=0.;
        for (size_t i=0;i<graph.nodes.size();++i) {
            auto &node=graph.nodes[i];
            auto &owner=m.owners[i];
            const double target=result.volume[i];
            node.volume=target;
            if (node.storage.compact) {
                auto &z=*owner.macro.front();
                if (z.volume!=target) {
                    z.volume=target;z.level=z.bed->storage.level(target);z.evolved=true;
                    if (!target) z.velocity={};
                }
                z.next=target;
                accumulate_volume(macro,mc,target);
                continue;
            }
            const auto level=node.storage.level(target);
            double sum=0.,roundoff=0.,old=0.,oc=0.,deep=0.;
            Zone *deep_zone=nullptr;
            int site=-1;
            for (auto *z:owner.macro) {
                const double v=z->bed->storage.volume(level.stage_m);
                if (v>deep) {deep=v;deep_zone=z;}
                if (v!=z->volume) {
                    z->volume=v;z->evolved=true;
                    z->level=z->bed->storage.level(v);
                    if (owner.basin>=0) z->shape.reset();
                    if (!v) z->velocity={};
                }
                z->next=v;
                accumulate_volume(sum,roundoff,v);
            }
            const double outer=sum;
            if (auto *p=owner.window) {
                auto &s=*p->solver;
                for (const auto &c:owner.fine) {
                    auto &q=s.cells_[c.k];
                    const auto &sec=s.sections_[c.k];
                    accumulate_volume(old,oc,dx*dx*sec.stored_depth(q.h));
                    const double h=std::max(0.,level.stage_m-c.datum);
                    const double speed=q.h>0.?h/q.h:0.;
                    q={h,q.hu*speed,q.hv*speed};
                    const double v=dx*dx*sec.stored_depth(h);
                    if (v>deep) {deep=v;site=c.k;deep_zone=nullptr;}
                    accumulate_volume(sum,roundoff,v);
                }
            }
            // 高海拔反解的尾数交给最深柱，不从零深柱借量。
            const double residue=target-sum;
            if (residue!=0.) {
                if (deep+residue<0.) throw std::domain_error("C2 invalid storage inverse");
                if (deep_zone) {
                    deep_zone->volume=deep_zone->next=deep+residue;
                    deep_zone->level=deep_zone->bed->storage.level(deep_zone->volume);
                } else {
                    auto &s=*owner.window->solver;
                    if (site<0) site=std::min_element(owner.fine.begin(),owner.fine.end(),
                        [](auto a,auto b){return a.datum<b.datum;})->k;
                    auto &q=s.cells_[site];
                    const double h=s.sections_[site].depth((deep+residue)/(dx*dx));
                    const double w=q.h?h/q.h:0.;
                    q={h,q.hu*w,q.hv*w};
                }
            }
            if (patch && owner.window==patch.get()) {
                const double outside=outer+(deep_zone?residue:0.);
                accumulate_volume(macro,mc,outside);
                accumulate_volume(fine,fc,target-outside);
                if (owner.shared!=none) {
                    auto &r=interfaces[owner.shared].exchange;
                    faces[r.link].trial+=(r.fine_on_positive_side?1.:-1.)*(target-outside-old-fine_net[i]);
                }
            } else accumulate_volume(macro,mc,target);
            if (owner.basin>=0) {
                auto &b=lakes[owner.basin].buffer;
                b.volume=target;b.surface=level.surface_m2;b.stage=level.stage_m;
                b.state=FoldState::Steady;
            }
        }

        double reflux=0.,rc=0.;
        for (auto &edge:interfaces) {
            auto &r=edge.exchange;
            r.step_m3=faces[r.link].trial;
            (r.step_m3>=0?r.positive_m3:r.negative_m3)+=std::abs(r.step_m3);
            const double amount=r.fine_on_positive_side?r.step_m3:-r.step_m3;
            accumulate_volume(reflux,rc,amount);
            (amount>=0?audit.reflux_in_m3:audit.reflux_out_m3)+=std::abs(amount);
        }
        if (patch) {
            auto &a=patch->solver->audit_;
            a.current_m3=fine;a.elapsed_s+=dt;
            a.exchange_m3+=reflux;
            a.pumped_m3+=fine_pump;
            a.boundary_out_m3+=fine_out;
            patch->hydro+=patch->planned_hydro;
            accumulate_volume(patch->artificial,patch->roundoff,fine_in);
            accumulate_volume(a.injected_m3,a.injected_roundoff,patch->planned_hydro+fine_in);
            if (a.residual_m3()>1.e-9*std::max(1.,a.initial_m3+a.injected_m3+std::abs(a.exchange_m3)))
                throw std::domain_error("C2 unbalanced compiled interface "+std::to_string(a.residual_m3()));
        }
        accumulate_volume(audit.reflux_net_m3,correction.reflux,reflux);
        accumulate_volume(audit.artificial_in_m3,correction.artificial,in);
        accumulate_volume(audit.pumped_m3,correction.pump,taken);
        accumulate_volume(audit.hydro_supply_m3,correction.hydro,hydro);
        audit.fine_current_m3=fine;audit.macro_current_m3=macro;
        audit.current_m3=fine+macro;
        // 热返保护期只对未平息的旧波前做精算。供水已在当前计划分配，
        // 共享面按真实接受量回写对应图节点，冷却到期即移交。
        if (!guards.empty()) {
            for (auto &p:guards) {
                p->protected_s+=dt;
                p->subcycle(dt,pool,faces,p->edges,outlets,audit,correction);
                restrict_guard(*p);
            }
            audit.fine_current_m3=fine;
            audit.macro_current_m3=0.;mc=0.;
            for (auto *z:active) if (!z->fine) {
                auto &node=graph.nodes[z->fold_index];
                if (z->guarded) node.volume=z->volume;
                else if (z->next!=z->volume) {
                    node.volume+=z->next-z->volume;
                    z->volume=z->next;z->level=z->bed->storage.level(z->volume);
                }
                accumulate_volume(audit.macro_current_m3,mc,z->volume);
            }
            audit.current_m3=fine+audit.macro_current_m3;
        }
        accept_sources(std::move(plan));
        if (!conduits.state.active.empty()) {
            const size_t count=active.size();
            exchange_conduits(dt,audit);
            for (auto *z:active) if (!z->fine && z->next!=z->volume) {
                const double dv=z->next-z->volume;
                audit.macro_current_m3+=dv;
                z->volume=z->next;z->level=z->bed->storage.level(z->volume);z->evolved=true;
                if (count==active.size()) graph.nodes[z->fold_index].volume+=dv;
            }
            audit.current_m3=audit.fine_current_m3+audit.macro_current_m3;
            if (count!=active.size()) compile_routes();
        }
        audit.elapsed_s+=dt;
        ++audit.steps;
        expire_shapes();
        advance_flight(dt);
        return dt;
    }
    return 0.;
}

void TiledMacroWater::schedule_works(double seconds,WaterWorks works) {
    if (!(seconds>=audit().elapsed_s && std::isfinite(seconds))) throw std::invalid_argument("expired control");
    domain_->controls.insert_or_assign(seconds,std::move(works));
}

void TiledMacroWater::set_periodic_port(double x,double z,std::vector<WaterPhase> phases) {
    auto &d=*domain_;
    load(TileKey::at(x,z));
    d.invalidate_time();
    d.port_x=x; d.port_z=z;
    d.periodic.emplace(std::move(phases));
}

MacroStep TiledMacroWater::advance_time(double requested,bool away,double wall_budget_ms) {
    if (!(requested>0 && std::isfinite(requested))) throw std::invalid_argument("invalid time request");
    auto &d=*domain_;
    auto &m=d.time_model;
    const auto checked=[&](MacroStep step) {
        if (step.dt>0. && !(d.audit.relative_mass(d.columns.audit)<1.e-12))
            throw std::domain_error("SWE: global inventory balance failed at "+std::to_string(d.audit.elapsed_s));
        return step;
    };
    const auto start=Clock::now();
    const auto clock_ms=[&]{return std::chrono::duration<double,std::milli>(Clock::now()-start).count();};
    while (!d.controls.empty() && d.controls.begin()->first<=d.audit.elapsed_s) {
        install(d.controls.begin()->second);
        d.controls.erase(d.controls.begin());
    }
    sim::GuardSet bounds;
    bounds.input=weather_span(d.cache.terrain(),d.audit.elapsed_s);
    if (!d.controls.empty()) bounds.input=std::min(bounds.input,d.controls.begin()->first-d.audit.elapsed_s);
    bounds.input=d.control_span(bounds.input);
    if (!d.event_clock) {
        d.event_clock=true;
        if (d.patch && d.cache.terrain().opening && !d.audit.steps && !d.wakes && !d.patch->forced(d.audit.elapsed_s) &&
                !d.cache.terrain().overlay && d.drains.empty() && d.patch->disturbed.none()) d.compile_window();
    }
    const double limit=bounds.span(requested);
    if (m.restored_steady && m.graph.nodes.empty() && d.patch && d.guards.empty() &&
            !d.needs_observation() && d.patch->disturbed.none()) d.compile_window();
    if (d.patch && !d.guards.empty() && d.cache.terrain().opening &&
            d.guards.front()->protected_s>=d.guards.front()->departure.residual.min_refold_cooldown_s) {
        // 短时间热返保持原窗的逐柱解。冷却后远端扰动交给 L0，方向和剖面跟随
        // 真实库存保留，不再为远方水泵常驻额外的 2D 计算窗。
        while (!d.guards.empty() && d.guards.front()->protected_s>=
                d.guards.front()->departure.residual.min_refold_cooldown_s) d.release_guard(0,true);
        d.distribute_works();
        d.invalidate_time(false);
        if (d.patch->disturbed.none() && !d.patch->forced(d.audit.elapsed_s)) d.compile_window();
    }
    if (d.dormant && d.passive && d.patch && !d.cache.terrain().hydro) return checked(step(limit));
    // 空的宏观域既无库存也没有能接收产流的分区，只有定时命令可能打断。
    if (!d.patch && !d.periodic && d.active.empty() && !d.audit.current_m3 &&
            !d.audit.flight_m3 && d.works->sources.empty() && d.drains.empty() && !d.cache.terrain().overlay && d.conduits.state.active.empty()) {
        d.audit.elapsed_s+=limit;
        m.report.state=FoldState::Dormant;
        m.report.guards.input=bounds.input-limit;
        ++m.report.jumps;
        return {limit,false,{},true};
    }
    const bool offline=away && !d.patch;
    if (offline || d.periodic || !m.graph.nodes.empty()) {
        const auto missing=[&](const auto &keys) {
            return std::any_of(keys.begin(),keys.end(),[&](auto k){return !d.blocks.count(k);});
        };
        if (d.drains_dirty || missing(d.column_tiles) || missing(d.shaft_tiles) || missing(d.conduits.required())) {
            auto ready=d.prepare({},{});
            if (ready.waiting_for_tiles) return ready;
            d.invalidate_time(false);
            d.compile_window();
        }
        if (m.graph.nodes.empty() && (offline || d.periodic)) d.compile_window();
        if (!m.graph.nodes.empty() && !d.needs_observation()) {
            const double dt=d.solve_graph(d.guards.empty()?limit:std::min(.125,limit));
            if (dt>0.) return checked({dt});
        }
        d.invalidate_time();
    }
    const bool forced=!d.guards.empty() || !d.works->sources.empty() || !d.drains.empty() ||
        !d.conduits.state.active.empty();
    const double scan_ms=clock_ms();
    double span=std::min(limit,forced?WaterWorkForcing::max_batch_s:.25);
    // 在领水前切出本批的物理区间。每批含完整的 SSP 校正、边界交割和柱收据，
    // 外部抢占无需保留半步。若一个子步已用尽时间片，下一批仅做一个 CFL 步。
    auto budget=[&](const TiledPatch &p) {
        if (wall_budget_ms<=0.) return;
        const double step=p.last_cfl_s>0.?p.last_cfl_s:.02;
        const double count=p.substep_ms>0.?std::floor((wall_budget_ms-scan_ms)/p.substep_ms):1.;
        span=std::min(span,step*std::max(1.,count));
    };
    for (const auto &g:d.guards) budget(*g);
    if (d.patch) {
        budget(*d.patch);
        d.patch->decode(span);
        d.patch->local_trial=true;
    }
    auto result=step(span);

    const auto after=Clock::now();
    if (result.dt>0 && !result.dormant) d.observe(result.dt);
    m.report.transition_ms=scan_ms+std::chrono::duration<double,std::milli>(Clock::now()-after).count();
    return checked(std::move(result));
}

sim::FoldState TiledMacroWater::partition_state(size_t i) const {
    const auto &p=domain_->patch;
    if (p && i<256 && p->disturbed.any())
        return p->disturbed[i]?FoldState::Unfolded:FoldState::Steady;
    return fold_report().state;
}

FoldReport TiledMacroWater::fold_report() const {
    auto r=domain_->time_model.report;
    if (domain_->dormant || (domain_->patch && domain_->patch->still &&
            domain_->patch->quiet_guard.can_refold())) r.state=FoldState::Dormant;
    return r;
}
} // namespace swe
