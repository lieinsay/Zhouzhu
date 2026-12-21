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
    const auto jumps=m.report.jumps;
    m={};
    m.report.jumps=jumps;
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
    for (const auto &[id,s]:works->sources)
        if (s.start_s+s.ramp_s>audit.elapsed_s && patch->forcing.active(audit.elapsed_s)) return true;
    for (const auto &d:drains) if (d.fine>=0 && d.geometry.state.stock_m3>0.) return true;
    return false;
}

bool TiledMacroWater::Domain::coupled_macro() const {
    return !guards.empty() || !conduits.state.active.empty() || !drains.empty() || cache.terrain().overlay;
}

void TiledPatch::disturb(double x,double z) {
    const int k=index(x,z);
    if (k<0) return;
    const int c=partition(k);
    for (int j=std::max(0,c/16-1);j<=std::min(15,c/16+1);++j)
        for (int i=std::max(0,c%16-1);i<=std::min(15,c%16+1);++i) disturbed.set(j*16+i);
}

void TiledPatch::decode() {
    auto &mask=solver->decoded_;
    if (disturbed.none()) {mask.clear();return;}
    // 湿面两端同时解码，不能在分区边界制造假墙。包含临界干岸的缓冲带，
    // 后续若有新湿柱，下一接受步再沿该柱向下游展开。
    const auto &v=solver->cells();
    auto wet=[&](int k) {return v[k].h>0.;};
    std::vector<int> queue;
    for (int c=0;c<256;++c) if (disturbed[c]) queue.push_back(c);
    for (size_t k=0;k<queue.size();++k) {
        const int c=queue[k],first=(c/16)*4096+(c%16)*16;
        auto offer=[&](int next,int a,int step,int stride) {
            if (disturbed[next]) return;
            for (int j=0;j<16;++j,a+=step) if (wet(a) || wet(a+stride)) {
                disturbed.set(next);
                queue.push_back(next);
                return;
            }
        };
        if (c%16) offer(c-1,first,n,-1);
        if (c%16<15) offer(c+1,first+15,n,1);
        if (c/16) offer(c-16,first,1,-n);
        if (c/16<15) offer(c+16,first+15*n,1,n);
    }
    if (disturbed.all()) {mask.clear();return;}
    mask.resize(n*n);
    for (int k=0;k<n*n;++k) mask[k]=disturbed[partition(k)];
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
    for (auto &lake:lakes) if (!lake.buffer.surface && !lake.disturbed) {
        for (auto *z:lake.members) z->next=z->volume;
        lake.settle(1.);
        if (std::all_of(lake.members.begin(),lake.members.end(),[](const Zone *z) {
                return z->volume==z->bed->initial_m3;
            })) lake.buffer.initial_stage=lake.buffer.stage;
    }
    auto &m=time_model;
    m.equilibrium=true;
    // 干岸邻格也属于静态剖面。否则任何远端未登记的干格都会把相邻湿面
    // 拉回动量求解器，即使此处没有波前。
    for (auto &[key,block]:blocks) for (auto &z:block.zones)
        if (!z.detailed() && (!z.distance_m || z.awake) && !z.bed->modified) z.compiled=true;
    for (const auto &share:shares) share.zone->compiled=false;
    m.discharge.reserve(faces.size());
    for (const auto &f:faces) m.discharge.push_back(f.q);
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
    if (needs_observation() || (!patch && coupled_macro())) {
        if (m.observed || !m.nodes.empty()) invalidate_time();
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
        m.previous=v;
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
        m.equilibrium=patch && cache.terrain().opening && works->sources.empty() &&
            works->dams.empty() && !cache.terrain().overlay && drains.empty();
        compile_routes();
    }
}

void TiledMacroWater::Domain::compile_routes() {
    auto &m=time_model;
    // 宏观分区撞线后，L0 用完整动量步重新测流。未越界的 L1 仍拥有原承载剖面、
    // 端口参考水头和产流面积，不能因远处重编而重置其误差基准。
    const bool refresh=m.refresh_macro && m.nodes.size()==active.size() && m.discharge.size()==faces.size();
    if (m.refresh_macro) {
        if (!refresh) {
            const auto report=m.report;
            m={};
            m.report=report;
        }
        m.discharge.resize(faces.size());
        for (size_t i=0;i<faces.size();++i) m.discharge[i]=faces[i].q;
        m.edges.clear();
        m.exits.clear();
        m.local=m.refresh_macro=false;
    }
    if (!refresh) m.anchor=audit.elapsed_s;
    // 只把与当前精细窗没有已加载连通路径的地块划为远域。连接一旦扩展便重新分组。
    std::set<TileKey> connected;
    std::vector<TileKey> queue;
    if (patch && !refresh) {
        for (const auto &[key,b]:blocks) if (b.owned_by_fine.any()) {
            connected.insert(key);
            queue.push_back(key);
        }
        for (size_t i=0;i<queue.size();++i) for (auto side:sides) {
            const auto key=neighbor(queue[i],side);
            if (blocks.count(key) && connected.insert(key).second) queue.push_back(key);
        }
    }
    m.nodes.resize(active.size());
    for (size_t i=0;i<active.size();++i) {
        auto &z=*active[i];
        z.fold_index=i;
        auto &node=m.nodes[i];
        if (!refresh) node.remote=patch && works->sources.empty() && !connected.count(z.key);
        if (refresh && z.fine) {
            node.held=sim::GuardSet::never;
            node.out=0.;
            continue;
        }
        node.crest=sim::GuardSet::never;
        node.out=0.;
        node.initial=z.volume;
        node.reference_vx=z.velocity.vx();
        node.reference_vz=z.velocity.vz();
        node.area=z.fine?0.:z.level.surface_m2;
        node.held=sim::GuardSet::never;
    }
    if (patch && !refresh) {
        const auto &solver=*patch->solver;
        for (int k=0;k<n*n;++k) if (const auto *z=patch->sites[k]) {
            auto &node=m.nodes[z->fold_index];
            const auto h=solver.cells()[k].h;
            if (node.low<0 || solver.bed()[k].bed_y<solver.bed()[node.low].bed_y) node.low=k;
            if (h<=0) continue;
            const auto v=dx*dx*solver.sections()[k].stored_depth(h);
            node.initial+=v;
            node.area+=v/h;
            m.wet.push_back({k,z->fold_index});
        }
    }
    // 只编译本观测窗实际接受的流向。未过水的门槛保留为场哨兵，不从坡度猜流量。
    for (size_t i=0;i<faces.size();++i) {
        const auto &f=faces[i];
        if (!f.listed && !(f.a && f.a->fine) && !(f.b && f.b->fine)) continue;
        for (const auto *z:{f.a,f.b}) if (z && z->listed) {
            auto &node=m.nodes[z->fold_index];
            if (f.a && f.b && !f.bank.side && (z->fine || f.q!=0)) continue;
            if (z->fine) {
                if (refresh) continue;
                // L1 仍持有不等水头的逐柱形貌。必须用临槛实柱的储水截面反解首次过槛，
                // 不能拿 L0 的等水头库容阈值去比较整片 L1 库存。
                for (const auto &band:f.link->profile.bands()) {
                    const int site=z==f.a?band.a:band.b;
                    const auto k=patch->index(z->key.west()+dx*(site%n+.5),z->key.north()+dx*(site/n+.5));
                    if (k<0) continue;
                    const auto &solver=*patch->solver;
                    const double h=solver.cells()[k].h,limit=band.sill_m-solver.bed()[k].bed_y;
                    // 天然降雨在原干岸的首个低点成膜。河岸两侧均由本窗持有时，
                    // 新过槛量可直接走断面黎曼解，不必因此解开无关的天然瀑布。
                    if (m.equilibrium && f.bank.side && f.a->fine && f.b->fine &&
                            limit>=h && ((h>0 && limit>h) || (!node.initial && k==node.low))) {
                        const auto *other=z==f.a?f.b:f.a;
                        const int dst=z==f.a?band.b:band.a;
                        const auto to=patch->index(other->key.west()+dx*(dst%n+.5),other->key.north()+dx*(dst/n+.5));
                        if (to>=0) {
                            const auto &sec=solver.sections()[k];
                            const double area=h>0?node.initial/sec.stored_depth(h):dx*dx;
                            m.spills.push_back({i,k,to,band.sill_m,band.width_m,area*sec.stored_depth(limit)});
                            node.crest=std::min(node.crest,area*sec.stored_depth(h+.05));
                            continue;
                        }
                    }
                    if (h>0 && limit>h) {
                        const auto &sec=solver.sections()[k];
                        node.crest=std::min(node.crest,node.initial*sec.stored_depth(limit)/sec.stored_depth(h));
                    } else if (!node.initial && k==node.low) {
                        node.crest=std::min(node.crest,dx*dx*solver.sections()[k].stored_depth(std::max(0.,limit)));
                    }
                }
            } else {
                const double crest=z==f.a?f.held_a:f.held_b;
                if (crest>node.initial) node.crest=std::min(node.crest,crest);
            }
        }
        if (!f.a || !f.b) {
            const auto *z=f.a?f.a:f.b;
            if (!z->listed) continue;
            auto &node=m.nodes[z->fold_index];
            if (node.initial<=0.) continue;
            size_t port=f.outlet;
            for (const auto &band:f.link->profile.bands()) {
                const auto index=port++;
                const auto &o=outlets[index];
                if (!(o.flow_m3s>0.)) continue;
                double vx=z->velocity.vx(),vz=z->velocity.vz();
                double h=f.link->profile.local(f.a!=nullptr,band,z->level.stage_m)-o.sill_m;
                if (z->fine) {
                    const auto k=patch->index(o.x-o.nx,o.z-o.nz);
                    if (k<0) continue;
                    const auto &q=patch->solver->cells()[k];
                    h=q.h;
                    if (h>0.) {vx=q.hu/h;vz=q.hv/h;}
                }
                if (!(h>0.)) continue;
                node.held=std::min(node.held,z->fine?0.:(f.a?f.held_a:f.held_b));
                node.out+=o.flow_m3s;
                m.exits.push_back({i,index,z->fold_index,o.flow_m3s,band.width_m,h,vx,vz});
            }
            continue;
        }
        if (!f.q || !f.a->listed || !f.b->listed) continue;
        const auto *donor=f.q>0?f.a:f.b;
        auto &node=m.nodes[donor->fold_index];
        if (node.initial<=0) continue;
        node.held=std::min(node.held,f.q>0?f.held_a:f.held_b);
        node.out+=std::abs(f.q);
        m.edges.push_back({i,f.q});
    }
    for (size_t i=0;i<m.nodes.size();++i) {
        auto &node=m.nodes[i];
        if (!refresh || !active[i]->fine) node.head_reference=node.volume=node.initial;
        node.held=node.out?std::min(node.held,node.initial):0.;
    }
    // 1D 解码仍只遍历实际碰线的面。整条河的回水判据要按它的首末实测桩号，
    // 否则切页、湿带变窄或一个断面暂时露床会把回波观测窗缩到单个控制体。
    if (m.equilibrium) {
        const auto &opening=cache.terrain().opening;
        for (auto *z:active) if (!z->detailed() && z->bed->river) {
            const auto &r=*z->bed->river;
            auto &length=m.nodes[z->fold_index].wave_extent_m;
            length=r.length;
            if (!opening || !opening->body || r.reach<0 || size_t(r.reach)>=opening->body->reaches.size()) continue;
            const auto &stations=opening->body->reaches[r.reach].stations;
            if (stations.size()>1) length=std::max(length,double(stations.back().s_m-stations.front().s_m));
        }
    }
    // 有独立 L0 事件时，编译的精细窗通过共享面参与结算，无需跑 2D 子步。
    if (patch && !refresh) {
        m.local=!guards.empty() || std::any_of(shares.begin(),shares.end(),[&](const auto &share) {
            return share.source->start_s+share.source->ramp_s>audit.elapsed_s;
        });
        patch->disturbed.reset();
        patch->solver->decoded_.clear();
        for (size_t i=0;i<active.size();++i) if (active[i]->fine) m.inside.push_back(i);
        for (const auto &e:interfaces) {
            const auto &f=faces[e.exchange.link];
            m.outer_stage.push_back((f.a->fine?f.b:f.a)->level.stage_m);
        }
        for (const auto &i:patch->interior) if (faces[i.face].q!=0.) m.wet_edges.push_back(i.face);
        std::sort(m.wet_edges.begin(),m.wet_edges.end());
        m.wet_edges.erase(std::unique(m.wet_edges.begin(),m.wet_edges.end()),m.wet_edges.end());
        for (size_t i=0;i<patch->natural_count;++i) {
            std::map<size_t,double> areas;
            double sum=0.;
            for (const auto &p:patch->sources[i].cells) {
                areas[patch->sites[p.row*n+p.column]->fold_index]+=p.weight;
                sum+=p.weight;
            }
            auto &v=m.fractions.emplace_back();
            for (auto [k,area]:areas) v.emplace_back(k,area/sum);
        }
    }
    m.report.state=FoldState::Steady;
    m.report.tripped=false;
    m.report.cooldown=0.;
    m.report.margin=1.;
    if (!refresh) m.elapsed=0.;
    m.previous.clear();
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

// 远端守卫只解码发生变化的 1D 面。湖内由总库容仲裁，未过水头守卫
// 不唤醒湖的其它出口。新漫滩的开放时长从本区第一次越槛的时刻起算。
void TiledMacroWater::Domain::route_l0(double dt) {
    auto &m=time_model;
    // 先按实际连通库区合并所有端口意图。入湖点的几平方米变化不能当作
    // 整个库区的水头变化，只有总量或实测出流跨线才向下游传播。
    std::vector<bool> isolated(lakes.size());
    for (size_t i=0;i<lakes.size();++i) {
        const auto &lake=lakes[i];
        const auto &b=lake.buffer;
        if (lake.disturbed || !(b.surface>0.)) continue;
        double net=0.,err=0.;
        for (auto *z:lake.members) accumulate_volume(net,err,m.nodes[z->fold_index].delta);
        isolated[i]=b.decoupled(net+b.surface*(b.stage-b.initial_stage),.02) &&
            std::abs(net/dt-b.discharge)<.025*b.surface;
    }
    for (auto *z:active) if (!z->fine) {
        auto &v=m.nodes[z->fold_index];
        z->next=std::max(0.,v.volume+v.delta);
        if (z->basin>=0 && isolated[z->basin]) {
            v.routed=false;
            z->compiled=true;
            continue;
        }
        // 水平湿面积会随过槛突增，按库容曲线反解两端的实际水头。
        if (z->next>v.crest || (std::abs(z->next-v.head_reference)>.05*dx*dx &&
                std::abs(z->bed->storage.level(z->next).stage_m-
                         z->bed->storage.level(v.head_reference).stage_m)>.05))
            v.routed=true;
        if (!v.routed) continue;
        // routed 在已编译基流之上解增量，仍保有基准。邻域的换床或
        // 2D 脉冲不能把这个状态误交给无基准的全量解算器。
        z->demand=0.;
        z->available=z->next;
        z->mx=z->volume*z->velocity.vx();
        z->mz=z->volume*z->velocity.vz();
    }
    wet_faces.clear();
    for (auto *z:active) if (!z->fine && m.nodes[z->fold_index].routed) {
        auto &v=m.nodes[z->fold_index];
        for (auto i:z->incident) {
            auto &f=faces[i];
            auto *other=f.a==z?f.b:f.a;
            if (!other || !other->listed || other->fine || (z->basin>=0 && z->basin==other->basin)) continue;
            // 共享面只能有一次候选。两侧都已解码时由负侧登记，不能分别以
            // 各自越槛时间求解同一面，否则第二次试算会覆盖第一次的供方。
            if (f.b==z && m.nodes[other->fold_index].routed) continue;
            const double left=f.a->bed->storage.level(f.a->next).stage_m;
            const double right=f.b->bed->storage.level(f.b->next).stage_m;
            f.p=f.link->profile.at(left,right);
            if (!f.p.area_m2) continue;
            // 相同的 HLL 与摩阻核分别作用于当前态和参考态。只路由扰动，
            // 避免把标定断面的静态压力差再次加速为洪峰。
            const auto reference=[&](const Zone &owner) {
                const auto &base=m.nodes[owner.fold_index];
                return Zone{owner.bed,base.initial,owner.bed->storage.level(base.initial),
                    {base.reference_vx,base.reference_vz,1.,1.}};
            };
            auto ref_a=reference(*f.a),ref_b=reference(*f.b);
            double q;
            if (f.dynamic) {
                auto base=f;
                base.a=&ref_a;
                base.b=&ref_b;
                base.solve_river();
                f.solve_river();
                f.flux.discharge-=base.flux.discharge;
                f.flux.left-=base.flux.left;
                f.flux.right-=base.flux.right;
                f.flux.tangent-=base.flux.tangent;
                q=f.flux.discharge;
            } else {
                q=macro_flux(*f.link,f.p,left,right,f.q,dt,gravity)-
                    macro_flux(*f.link,f.p,ref_a.level.stage_m,ref_b.level.stage_m,m.discharge[i],dt,gravity);
            }
            if (!q) continue;
            auto *donor=q>0.?f.a:f.b;
            const double held=q>0.?f.held_a:f.held_b;
            if (!m.nodes[donor->fold_index].routed || donor->next<=held) continue;
            const double span=donor->volume>=held?dt:dt*(donor->next-held)/(donor->next-donor->volume);
            // 已编译边仍携带基流。独立动量步仅交割偏离参考通量的正向增量。
            const double area_a=std::max(dx*dx,m.nodes[f.a->fold_index].area);
            const double area_b=std::max(dx*dx,m.nodes[f.b->fold_index].area);
            const double admittance=f.dynamic?.5*span*f.p.width_m*f.flux.wave:
                span*span*gravity*f.p.area_m2/f.link->distance_m;
            const double response=1.+admittance*(1./area_a+1./area_b);
            const double volume=std::min(donor->next-held,span*std::abs(q)/response);
            if (!(volume>0.)) continue;
            f.trial=std::copysign(volume,q);
            donor->demand+=volume;
            wet_faces.push_back(&f);
        }
        v.head_reference=z->next;
        v.area=z->bed->storage.level(z->next).surface_m2;
    }
    for (auto *f:wet_faces) {
        auto *donor=f->trial>0?f->a:f->b;
        auto *receiver=f->trial>0?f->b:f->a;
        auto &a=m.nodes[donor->fold_index],&b=m.nodes[receiver->fold_index];
        // 比例仲裁后从供方余量逐笔过账，不得预支同一步的入流。
        const double share=std::min(1.,.9*donor->next/donor->demand);
        const double amount=std::min(donor->available,std::abs(f->trial)*share);
        donor->available-=amount;
        a.delta-=amount;
        b.delta+=amount;
        f->trial=std::copysign(amount,f->trial);
        f->q=m.discharge[size_t(f-faces.data())]+f->trial/dt;
        // 入流先进入接收方的真实库存。统一由下一步的累计水头、过槛和
        // 湖区总量守卫决定是否继续解码，微量渗入不反复开启整条支流。
        if (!b.routed && receiver->bed->river) {
            const double v=b.volume+b.delta;
            receiver->mx=(v-amount)*receiver->velocity.vx();
            receiver->mz=(v-amount)*receiver->velocity.vz();
        }
        if (f->dynamic) {
            f->transport(dt);
            if (!b.routed && receiver->bed->river) {
                const double v=b.volume+b.delta;
                receiver->velocity={receiver->mx,receiver->mz,v,v};
            }
        }
    }
    for (auto *z:active) if (!z->fine) {
        auto &v=m.nodes[z->fold_index];
        if (!v.routed) continue;
        const double volume=v.volume+v.delta;
        if (const auto &r=z->bed->river; r && volume>0.) {
            const double weight=z->bed->datum?z->bed->datum->weight(z->level.stage_m):0.;
            const double impulse=dt*gravity*z->volume*r->slope*weight;
            State p{volume,z->mx+impulse*r->tx,z->mz+impulse*r->tz};
            r->resist(p,z->level.stage_m,weight,gravity,dt);
            State base{volume,volume*v.reference_vx+impulse*r->tx,volume*v.reference_vz+impulse*r->tz};
            r->resist(base,z->level.stage_m,weight,gravity,dt);
            const double du=((p.hu-base.hu)*r->tx+(p.hv-base.hv)*r->tz)/volume;
            z->velocity={v.reference_vx+du*r->tx,v.reference_vz+du*r->tz,1.,1.};
        }
        const double h=volume/std::max(4.,v.area);
        if (!v.quiet_s) v.quiet_volume=v.volume;
        const double tolerance=.02*std::max(dx*dx,v.area);
        // 往返期内也要检查累积漂移，避免缓慢涨落每过一个守卫就重编一次。
        v.quiet_s=std::abs(v.delta)<tolerance*dt && std::abs(volume-v.quiet_volume)<tolerance
            ?v.quiet_s+dt:0.;
        // 刚过鞍点的水膜可能不足毫米，不能以绘制湿深替代其波速。
        // 饱和前按实际水深等待回波，完全排空后只需冷却。
        // 漫滩的状态按整页发布，等到回波能跨过该页才退回静态解。
        const double distance=z->bed->river?std::max(cell_m,v.wave_extent_m):span;
        const double crossing=h>0.?2.*distance/std::sqrt(gravity*h):0.;
        if (v.quiet_s>=std::max(3.,crossing)) {
            v.routed=false;
            v.quiet_s=0.;
            v.head_reference=v.initial=volume;
            v.reference_vx=z->velocity.vx();
            v.reference_vz=z->velocity.vz();
            v.crest=sim::GuardSet::never;
            for (auto i:z->incident) {
                const auto &f=faces[i];
                const auto held=f.a==z?f.held_a:f.held_b;
                if (held>volume) v.crest=std::min(v.crest,held);
            }
            z->compiled=true;
        }
    }
}

// 常强迫区间内用实测分流比和可动库容的解析退水响应。
// dV/dt=I-k(V-Vs)，k=Q0/(V0-Vs)。各边只交割一次，供方不能透支下游。
double TiledMacroWater::Domain::jump(double seconds,bool away) {
    auto &m=time_model;
    auto &r=m.report;
    auto &g=r.guards;
    const auto &terrain=cache.terrain();
    const double t=audit.elapsed_s;
    g={};
    g.input=weather_span(terrain,t);
    if (!controls.empty()) g.input=std::min(g.input,controls.begin()->first-t);
    // 近身代理定期回到原求解器重测。封闭静水和离岛按实际事件而非墙钟重测。
    if (!away && !m.equilibrium && !m.edges.empty()) g.error=std::max(0.,1800.-m.elapsed);
    for (auto &v:m.nodes) v.in=v.delta=v.send=v.supply=v.pump=0.;
    const auto shares_for=[&](const WaterWorkSource &s,auto visit) {
        auto a=work_footprint(*terrain.bed,s);
        for (const auto &site:a.sites) {
            auto &b=blocks.at(TileKey::at(site.x,site.z));
            auto &z=b.zones.at(b.tile->zone_at(site.x,site.z));
            if (!z.listed) throw std::logic_error("unregistered water source");
            visit(z,site.area/a.area);
        }
    };
    for (const auto &[id,s]:works->sources) if (s.enabled)
        shares_for(s,[&](Zone &z,double weight){
            auto &v=m.nodes[z.fold_index];
            const double q=s.flow_m3s*weight;
            v.in+=q;
            (q>0?v.supply:v.pump)+=std::abs(q);
        });
    for (const auto &v:m.nodes) {
        if (v.in<0 && v.volume>0.) g.threshold=std::min(g.threshold,v.volume/-v.in);
        if (v.in>0 && v.crest>v.volume) g.threshold=std::min(g.threshold,(v.crest-v.volume)/v.in);
    }
    double dt=g.span(seconds);
    if (!(dt>0 && t+dt>t)) {invalidate_time();return 0.;}
    double hydro=0.,fine_supply=0.,in=0.,pump=0.,fine_in=0.,fine_pump=0.;
    std::optional<ColumnState> trial;
    double distributed=0.,supplied=0.;
    bool macro_event=false;
    Zone *trigger=nullptr;
    double fraction_used=0.;
    double error=0.;
    // 试算只写临时体积和面意图。降雨和非线性退水改变撞线时间时，
    // 对同一帧重新做区间积分，直到找出第一条触发的哨兵再统一提交。
    for (const auto &e:interfaces) {
        auto &f=faces[e.exchange.link];
        f.trial=0.;
        if (!m.equilibrium) f.q=0.;
    }
    const auto predict=[&]() {
        for (auto &v:m.nodes) v.delta=0.;
        error=hydro=fine_supply=in=pump=fine_in=fine_pump=0.;
        double runoff=0.,rain=0.;
        if (const auto &input=terrain.hydro) {
            const auto &id=input->identity();
            const double from=id.start_day*input->day_seconds+id.start_seconds+terrain.reference_s.value_or(t);
            const auto q=input->integrate(from,from+(terrain.reference_s?1.:dt));
            const double fraction=terrain.reference_s?dt:1.;
            if (input->area().effective_m2>0) runoff=q.runoff_m3()*fraction/input->area().effective_m2;
            rain=q.rain_mm*.001*fraction;
            if (const auto &overlay=terrain.overlay) {
                trial=columns;
                distributed=0.;
                supplied=trial->advance(*input,*overlay,from,from+dt,local_flux);
            }
            if (patch) for (size_t i=0;i<patch->natural_count;++i) {
                const auto &part=patch->parts[i];
                double add=0.;
                if (part.local_area>0.) {
                    add=local_flux.at(uint32_t(part.index)).volume(part.local_area,part.lake);
                    distributed+=add;
                } else {
                    const auto cell=input->integrate_cell(part.index,from,from+(terrain.reference_s?1.:dt));
                    add=part.fraction*cell.supply_m3()*fraction;
                }
                fine_supply+=add;
                if (!(add>0)) continue;
                for (auto [j,weight]:m.fractions[i]) m.nodes[j].delta+=add*weight;
            }
        }
        hydro=fine_supply;
        for (auto *z:active) {
            auto &v=m.nodes[z->fold_index];
            if (!z->fine) {
                double a=runoff*z->bed->effective_m2+rain*z->bed->lake_m2;
                if (trial) for (const auto &part:z->bed->local) {
                    const auto &flux=local_flux.at(part.index);
                    const double amount=flux.volume(part.land,false)+flux.volume(part.lake,true);
                    a+=amount;
                    distributed+=amount;
                }
                v.delta+=a;
                hydro+=a;
            }
            const double addition=v.supply*dt,take=std::min(v.pump*dt,v.volume+v.delta+addition);
            v.delta+=addition-take;
            in+=addition;
            pump+=take;
            if (z->fine) {fine_in+=addition;fine_pump+=take;}
            v.in=v.delta;
        }
        // 预测、校正两次上游输入，用 expm1 避免小时间间隔的消去误差。
        for (int pass=0;pass<3;++pass) {
            for (auto &v:m.nodes) if (v.out>0.) {
                // 天然剖面的稳态过流已由等量的上下游端口平衡。仅路由相对
                // 编译库存的扰动，避免重复扣除同一份天然基流。
                const double mobile=std::max(0.,v.volume-(m.equilibrium?v.initial:v.held));
                if (!pass) {
                    const double at=dt*v.out/std::max(1.e-12,v.initial-v.held);
                    const double decay=-std::expm1(-at);
                    v.response=at<1.e-6?at*(.5-at/6.):1.-decay/at;
                    v.base_out=mobile*decay;
                }
                const double request=v.base_out+v.in*v.response;
                v.send=std::clamp(request,0.,std::max(0.,mobile+v.delta))/v.out;
                v.in=v.delta;
            }
            for (const auto &e:m.edges) {
                const auto &f=faces[e.face];
                auto &a=m.nodes[(e.q>0?f.a:f.b)->fold_index];
                auto &b=m.nodes[(e.q>0?f.b:f.a)->fold_index];
                if (b.out) b.in+=a.send*std::abs(e.q);
            }
        }
        for (const auto &e:m.edges) {
            auto &f=faces[e.face];
            auto &a=m.nodes[f.a->fold_index],&b=m.nodes[f.b->fold_index];
            f.trial=e.q*(e.q>0?a.send:b.send);
            // 远端小湖口的过水面积可能只占一柱。按隐式局部惯性方程扣除本次
            // 交换引起的反压，限于已仲裁的出水量，反向流由下一次动量步重测。
            if (!m.equilibrium && a.remote && (f.a->basin>=0 || f.b->basin>=0) &&
                    a.area>0 && b.area>0 && f.p.area_m2>0.) {
                const double k=dt*dt*gravity*f.p.area_m2/f.link->distance_m;
                const double dh=f.a->level.stage_m-f.b->level.stage_m+a.delta/a.area-b.delta/b.area;
                const double amount=(f.trial+k*dh)/(1.+k*(1./a.area+1./b.area));
                f.trial=std::clamp(amount,std::min(0.,f.trial),std::max(0.,f.trial));
            }
            a.delta-=f.trial;
            b.delta+=f.trial;
        }
        // 远端狭小河段不能将上一刻的断面流量外推至两侧水头反复倒置。
        // 先算完所有端口净交换，再按浅水特征导纳 B c / 2 隐式校正新增的水头差。
        // 均匀过流的净水头增量为零。仅收回已批准的面通量，不追加出流或改变方向。
        for (const auto &e:m.edges) {
            auto &f=faces[e.face];
            if (!f.dynamic || !f.trial) continue;
            auto &a=m.nodes[f.a->fold_index],&b=m.nodes[f.b->fold_index];
            if (!a.remote || !a.area || !b.area) continue;
            const double k=.5*dt*f.p.width_m*f.flux.wave;
            const double dh=a.delta/a.area-b.delta/b.area;
            const double adjust=std::clamp(k*dh/(1.+k*(1./a.area+1./b.area)),
                std::min(0.,-f.trial),std::max(0.,-f.trial));
            f.trial+=adjust;
            a.delta-=adjust;
            b.delta+=adjust;
        }
        for (const auto &e:m.exits) {
            auto &v=m.nodes[e.node];
            v.delta-=e.q*v.send;
        }
        fraction_used=0.;
        bool macro=false;
        for (size_t i=0;i<m.nodes.size();++i) {
            const auto &v=m.nodes[i];
            const double final=v.volume+v.delta;
            if (!std::isfinite(final) || final<-1.e-10) {
                fraction_used=sim::GuardSet::never;
                macro_event=false;
                return false;
            }
            // 远区动量、越槛和解耦库容由 route_l0 消化，不得反压到 L1 的 CFL。
            if (m.equilibrium && !active[i]->fine) continue;
            double room=sim::GuardSet::never;
            if (v.volume<v.crest && v.delta>0.) room=v.crest-v.volume;
            if (v.area>0 && (!away || v.out>0.)) {
                error=std::max(error,std::abs(final-v.initial)/v.area);
                room=std::min(room,.05*v.area+std::copysign(1.,v.delta)*(v.initial-v.volume));
            }
            const double used=room>0.?std::abs(v.delta)/room:sim::GuardSet::never;
            if (used>fraction_used) {
                fraction_used=used;
                // 包括湖岸所在页的 L0。下一步全部宏观面按 CFL 重测，L1 继续由
                // local_step 检查实际接触面的水头、湿槛和逐区误差，越界则立即展开。
                macro=patch && !active[i]->fine && works->sources.empty();
                if (macro) trigger=active[i];
            }
        }
        if (fraction_used>1.) macro_event=macro;
        return fraction_used<=1.;
    };
    bool reached=false;
    if (!predict()) {
        // 取实际最紧守卫的余量比例做保区间割线求根。始终提交安全侧的试算，
        // 强非线性、控线更换或舍入停滞时退回二分。
        double lo=0.,hi=dt,low_use=0.,high_use=fraction_used;
        for (int iter=0;iter<52 && hi-lo>1.e-9;++iter) {
            // 宏观分区由下一次 CFL 步直接接管，可以在界内提前交接，无需追到最后一位。
            const double ratio=((macro_event?.98:1.)-low_use)/(high_use-low_use);
            dt=lo+(hi-lo)*ratio;
            if (!(dt>lo && dt<hi) || iter>=8) dt=lo+(hi-lo)*.5;
            if (predict()) {
                lo=dt;
                low_use=fraction_used;
                if (macro_event || 1.-low_use<1.e-10) break;
            } else {
                hi=dt;
                high_use=fraction_used;
            }
        }
        const bool accepted=dt==lo;
        dt=lo;
        if (!(t+dt>t) || (!accepted && !predict())) {
            if (macro_event) {
                if (trigger) seed(*trigger);
                m.local=m.refresh_macro=true;
            }
            else invalidate_time();
            return 0.;
        }
        reached=true;
    }
    if (trial) {
        if (std::abs(supplied-distributed)>1.e-10*std::max(1.,supplied))
            throw std::domain_error("folded overlay supply mismatch");
        columns=std::move(*trial);
    }

    r.margin=1.-error/.05;
    r.stage_error=error;
    double fine=0.,macro=0.,roundoff=0.,reflux=0.;
    for (const auto &e:m.edges) {
        auto &f=faces[e.face];
        f.q=(m.equilibrium?e.q:0.)+f.trial/dt;
        if (f.bank.side) f.bank.accept(f.a->bed->river?f.trial:-f.trial);
    }
    if (patch && !m.spills.empty()) {
        const auto &solver=*patch->solver;
        const auto depth=[&](int k,const TimeModel::Node &v) {
            const auto &section=solver.sections()[k];
            const double mass=std::max(0.,v.volume+v.delta);
            const double stored=v.volume?section.stored_depth(solver.cells()[k].h)*mass/v.volume:
                k==v.low?mass/(dx*dx):0.;
            return section.depth(stored);
        };
        for (const auto &port:m.spills) if (!m.discharge[port.face]) faces[port.face].q=0.;
        for (const auto &port:m.spills) {
            auto &f=faces[port.face];
            auto *from=patch->sites[port.from];
            auto &a=m.nodes[from->fold_index],&b=m.nodes[patch->sites[port.to]->fold_index];
            const double mobile=a.volume+a.delta-port.held;
            if (!(mobile>0.)) continue;
            const double left=depth(port.from,a)+solver.bed()[port.from].bed_y-port.sill;
            const double right=std::max(0.,depth(port.to,b)+solver.bed()[port.to].bed_y-port.sill);
            if (left<=right) continue;
            const double sign=f.a==from?1.:-1.;
            const auto speed=[&](int k) {
                const auto &s=solver.cells()[k];
                return s.h>0.?sign*(f.link->along_x?s.hu:s.hv)/s.h:0.;
            };
            const auto flow=saint_venant(port.width*left,port.width*right,speed(port.from),speed(port.to),
                0.,0.,std::sqrt(gravity*left),std::sqrt(gravity*right),.5*gravity*port.width*(right*right-left*left));
            const double span=a.volume>=port.held?dt:dt*mobile/a.delta;
            const double amount=std::clamp(flow.discharge*span,0.,mobile);
            a.delta-=amount;
            b.delta+=amount;
            f.bank.accept(from->bed->river?amount:-amount);
            f.q+=sign*amount/dt;
        }
    }
    if (m.equilibrium) route_l0(dt);
    for (auto *z:active) {
        auto &v=m.nodes[z->fold_index];
        if (v.volume+v.delta < -1.e-8)
            throw std::domain_error("negative folded zone "+std::to_string(z->fold_index)+
                " v="+std::to_string(v.volume)+" change="+std::to_string(v.delta)+
                " demand="+std::to_string(z->demand));
        z->next=z->fine?0.:std::max(0.,v.volume+v.delta);
    }
    for (auto &l:lakes) l.settle(dt);
    for (auto *z:active) if (!z->fine) {
        auto &v=m.nodes[z->fold_index];
        if (z->next!=z->volume) {
            z->volume=v.volume=z->next;
            z->evolved=true;
            z->level=z->bed->storage.level(z->volume);
            if (!z->volume) z->velocity={};
        }
        accumulate_volume(macro,roundoff,z->volume);
    }
    // 只对本次实际参与交割的共享面记回流。
    for (auto &edge:interfaces) {
        auto &a=edge.exchange;
        a.step_m3=faces[a.link].trial;
        (a.step_m3>=0?a.positive_m3:a.negative_m3)+=std::abs(a.step_m3);
        const double x=a.fine_on_positive_side?a.step_m3:-a.step_m3;
        reflux+=x;
        (x>=0?audit.reflux_in_m3:audit.reflux_out_m3)+=std::abs(x);
    }
    double fine_out=0.;
    for (const auto &e:m.exits) faces[e.face].q=0.;
    for (const auto &e:m.exits) {
        auto &f=faces[e.face];
        auto &o=outlets[e.port];
        const double amount=e.q*m.nodes[e.node].send;
        o.volume_m3+=amount;
        o.flow_m3s=amount/dt;
        f.q+=(f.a?1.:-1.)*o.flow_m3s;
        if (active[e.node]->fine) fine_out+=amount;
        if (amount>0.) emit_rim(o,e.width,e.head,e.vx,e.vz,t,dt,amount);
    }
    if (patch) {
        auto &s=*patch->solver;
        const double prior=s.audit_.current_m3;
        fine=apply_columns();
        patch->hydro+=fine_supply;
        accumulate_volume(patch->artificial,patch->roundoff,fine_in);
        auto &a=s.audit_;
        a.current_m3=fine;
        a.elapsed_s+=dt;
        a.exchange_m3+=reflux;
        a.pumped_m3+=fine_pump;
        a.boundary_out_m3+=fine_out;
        accumulate_volume(a.injected_m3,a.injected_roundoff,fine_supply+fine_in);
        if (a.residual_m3()>1.e-9*std::max(1.,a.initial_m3+a.injected_m3))
            throw std::domain_error("unbalanced folded interface grid="+std::to_string(patch->grid.west_m)+
                ","+std::to_string(patch->grid.north_m)+" t="+std::to_string(t)+" dt="+std::to_string(dt)+
                " residual="+std::to_string(a.residual_m3())+" prior="+std::to_string(prior)+
                " actual="+std::to_string(fine)+" hydro="+std::to_string(fine_supply)+
                " reflux="+std::to_string(reflux)+" conduits="+std::to_string(conduits.state.active.size()));
    }
    accumulate_volume(audit.reflux_net_m3,correction.reflux,reflux);
    accumulate_volume(audit.artificial_in_m3,correction.artificial,in);
    accumulate_volume(audit.pumped_m3,correction.pump,pump);
    accumulate_volume(audit.hydro_supply_m3,correction.hydro,hydro);
    audit.fine_current_m3=fine;
    audit.macro_current_m3=macro;
    audit.current_m3=fine+macro;
    if (!conduits.state.active.empty()) {
        const auto size=active.size();
        exchange_conduits(dt,audit);
        // 洞口只更新自己的供受柱，下一次路由从实交割后的库存继续。
        for (auto *z:active) if (!z->fine && z->next!=z->volume) {
            audit.macro_current_m3+=z->next-z->volume;
            z->volume=z->next;
            if (size==active.size()) m.nodes[z->fold_index].volume=z->next;
            z->level=z->bed->storage.level(z->volume);
            z->evolved=true;
        }
        audit.current_m3=audit.fine_current_m3+audit.macro_current_m3;
        if (size!=active.size()) {
            invalidate_time(false);
            compile_window();
        }
    }
    audit.elapsed_s+=dt;
    ++audit.steps;
    expire_shapes();
    advance_flight(dt);
    ++r.jumps;
    m.elapsed+=dt;
    if (reached && macro_event) {
        if (trigger) seed(*trigger);
        m.local=m.refresh_macro=true;
    } else if (reached || dt>=g.span(sim::GuardSet::never)) {
        // 无连通面的封闭库对输入线性响应，日界只更换 ZHY1 的快慢库积分区间。
        // 有水头反馈的域及外部控制变化必须撤销原通量模型。
        const bool day_only=!reached && m.edges.empty() && !patch && (controls.empty() || audit.elapsed_s<controls.begin()->first) &&
                dt==g.input && dt<g.threshold && dt<g.error;
        if (!day_only) {
            invalidate_time();
            m.report.guards.threshold=0.;
        } else g.input=weather_span(terrain,audit.elapsed_s);
    } else {
        g.input-=dt;
        g.threshold-=dt;
        g.error-=dt;
    }
    return dt;
}

double TiledMacroWater::Domain::apply_columns() {
    auto &m=time_model;
    double roundoff=0.,fine=0.;
    auto &s=*patch->solver;
    for (auto index:m.inside) {
        auto &v=m.nodes[index];
        v.scale=v.volume?std::max(0.,1.+v.delta/v.volume):1.;
    }
    size_t kept=0;
    for (auto point:m.wet) {
        const double ratio=m.nodes[point.node].scale;
        if (ratio!=1.) {
            auto &w=s.cells_[point.site];
            const auto &section=s.sections_[point.site];
            const double h=section.bank_m?section.depth(section.stored_depth(w.h)*ratio):w.h*ratio;
            const double scale=section.bank_m?h/w.h:ratio;
            w={h,w.hu*scale,w.hv*scale};
            if (!h) continue;
        }
        if (m.wet[kept].site!=point.site) m.wet[kept]=point;
        ++kept;
    }
    m.wet.resize(kept);
    for (auto index:m.inside) {
        auto &v=m.nodes[index];
        const double amount=std::max(0.,v.volume+v.delta);
        if (!v.volume && amount>0) {
            if (v.low<0) throw std::logic_error("missing fold receiver");
            s.cells_[v.low]={s.sections_[v.low].depth(amount/(dx*dx))};
            m.wet.push_back({v.low,index});
        }
        v.volume=amount;
        accumulate_volume(fine,roundoff,amount);
    }
    return fine;
}

// 只有同一平底水库、定湿面积、无外来补给且孔口已经受水头限制时，
// 才能从竖向连续性方程消去 Q。仍由原排水控制体发射，空中水不提前出账。
bool TiledMacroWater::Domain::measure_orifice(double dt) {
    if (patch || !guards.empty() || drains.size()!=1 || !flight.columns.empty() || wind ||
            !conduits.state.active.empty() || !works->sources.empty() || cache.terrain().hydro ||
            !flight.foam.empty() || !flight.wet_wall.empty()) return false;
    const auto &shaft=drains.front().geometry.state;
    if (shaft.regime!=DrainRegime::SubmergedOrifice || shaft.head_m<=0 || shaft.air_core ||
            shaft.back_pressure_pa || shaft.raw_flow_m3s<=shaft.flow_m3s || shaft.wet_rim.empty() ||
            std::abs(shaft.circulation)>1.e-6 || shaft.flow_m3s<=0) return false;
    for (const auto &o:outlets) if (o.shaft<0 && o.flow_m3s>0.) return false;
    for (const auto &p:flight.packets) if (!p.source.shaft || p.source.id!=shaft.id) return false;
    double surface=0.;
    for (auto *z:active) if (z->volume>0.) {
        const double depth=z->level.stage_m-shaft.bed_y;
        if (z->bed->datum || z->bed->river || z->bed->storage.floor()!=shaft.bed_y ||
                !close(z->volume,z->level.surface_m2*depth)) return false;
        surface+=z->level.surface_m2;
    }
    if (!(surface>0.)) return false;
    const double head=audit.current_m3/surface;
    double deviation=std::abs(head-shaft.head_m);
    for (auto *z:active) if (z->volume>0.)
        deviation=std::max(deviation,std::abs(z->level.stage_m-shaft.bed_y-head));
    const double flux_error=std::abs(shaft.flow_m3s/(.62*shaft.effective_area_m2*std::sqrt(2*gravity*head))-1.);
    auto &m=time_model;
    const double relative=std::max(deviation/.05,flux_error/.001);
    m.error.update(relative,dt);
    m.observed=relative<.8?m.observed+dt:0.;
    m.report.stage_error=deviation;
    m.report.flux_error=flux_error;
    m.report.cooldown=m.error.cooldown_s;
    if (m.observed>=.5 && m.error.can_refold()) {
        m.drain_area=surface;
        m.drain_head=head;
        m.report.state=FoldState::Steady;
    }
    return true;
}

double TiledMacroWater::Domain::advance_orifice(double limit) {
    auto &m=time_model;
    if (!measure_orifice(0.) || m.error.active) {invalidate_time();return 0.;}
    auto &drain=drains.front();
    auto &s=drain.geometry.state;
    const double area=m.drain_area,head=audit.current_m3/area;
    const double k=.62*s.effective_area_m2*std::sqrt(2.*gravity)/(2.*area);
    const double transit=flight_time(s.bed_y-(cache.terrain().opening?0.:-100.),s.jet_speed_m_s);
    auto &g=m.report.guards;
    g.threshold=std::max(0.,(std::sqrt(head)-std::sqrt(.25*s.equiv_diameter_m))/k);
    g.error=std::sqrt(head)*.001/k;
    g.collision=transit;
    const StorageLaw curve{area,sim::GuardSet::never,s.effective_area_m2};
    const auto debit=curve.integrate(audit.current_m3,{},limit,g);
    if (!(audit.elapsed_s+debit.dt>audit.elapsed_s)) {invalidate_time();return 0.;}
    const double dt=debit.dt,keep=1.-debit.out_m3/audit.current_m3;
    double total=0.,err=0.;
    for (auto *z:active) {
        z->next=z->volume*keep;
        z->evolved=true;
    }
    for (auto &lake:lakes) lake.settle(dt);
    for (auto *z:active) {
        z->volume=z->next;
        z->level=z->bed->storage.level(z->volume);
        accumulate_volume(total,err,z->volume);
    }
    clear_shapes();
    double sum=0.;
    for (auto b:drain.bands) {faces[b.face].q=0.;sum+=outlets[b.outlet].flow_m3s;}
    if (!(sum>0)) throw std::logic_error("orifice missing accepted lip flux");
    for (auto b:drain.bands) {
        auto &o=outlets[b.outlet];
        if (!(o.flow_m3s>0)) continue;
        const double amount=debit.out_m3*(o.flow_m3s/sum);
        o.volume_m3+=amount;
        o.flow_m3s=amount/dt;
        auto &f=faces[b.face];
        f.q+=(f.a?1.:-1.)*o.flow_m3s;
        const auto &motion=(f.a?f.a:f.b)->velocity;
        emit_rim(o,dx,head,motion.vx(),motion.vz(),audit.elapsed_s,dt,amount);
    }
    s.mean_depth_m=total/area;
    s.surface_y=s.bed_y+s.mean_depth_m;
    for (auto &p:s.wet_rim) p.depth_m=std::max(0.,s.surface_y-p.bed_y);
    audit.current_m3=audit.macro_current_m3=total;
    audit.elapsed_s+=dt;
    ++audit.steps;
    advance_flight(dt);
    ++m.report.jumps;
    if (dt>=g.threshold) invalidate_time();
    return dt;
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

// 定时通量端口只在隔离的等水头蓄容内跳周期，遇到连通槛即交回外部控制。
double TiledMacroWater::Domain::advance_periodic(double limit) {
    auto &b=blocks.at(TileKey::at(port_x,port_z));
    auto &z=b.zones.at(b.tile->zone_at(port_x,port_z));
    if (patch || cache.terrain().hydro || !works->sources.empty() || coupled_macro() ||
            std::any_of(active.begin(),active.end(),[&](auto *p){return p!=&z && p->volume>0;}))
        throw std::logic_error("periodic port needs an isolated storage buffer");
    StorageLaw law{z.level.surface_m2};
    for (auto i:z.incident) {
        const auto &f=faces[i];
        law.capacity_m3=std::min(law.capacity_m3,&z==f.a?f.held_a:f.held_b);
    }
    sim::GuardSet guards;
    if (!controls.empty()) guards.input=controls.begin()->first-audit.elapsed_s;
    const auto moved=periodic->advance(law,z.volume,limit,guards);
    time_model.report=periodic->report();
    if (moved.dt>0) {
        z.volume+=moved.in_m3-moved.out_m3;
        z.level=z.bed->storage.level(z.volume);
        z.evolved=true;
        clear_shapes();
        audit.current_m3=audit.macro_current_m3=z.volume;
        accumulate_volume(audit.artificial_in_m3,correction.artificial,moved.in_m3);
        accumulate_volume(audit.pumped_m3,correction.pump,moved.out_m3);
        audit.elapsed_s+=moved.dt;
        ++audit.steps;
        advance_flight(moved.dt);
    }
    if (moved.hit) periodic.reset();
    return moved.dt;
}

MacroStep TiledMacroWater::advance_time(double requested,bool away) {
    if (!(requested>0 && std::isfinite(requested))) throw std::invalid_argument("invalid time request");
    auto &d=*domain_;
    auto &m=d.time_model;
    const auto start=Clock::now();
    const auto clock_ms=[&]{return std::chrono::duration<double,std::milli>(Clock::now()-start).count();};
    while (!d.controls.empty() && d.controls.begin()->first<=d.audit.elapsed_s) {
        install(d.controls.begin()->second);
        d.controls.erase(d.controls.begin());
    }
    sim::GuardSet bounds;
    bounds.input=weather_span(d.cache.terrain(),d.audit.elapsed_s);
    if (!d.controls.empty()) bounds.input=std::min(bounds.input,d.controls.begin()->first-d.audit.elapsed_s);
    for (const auto &[id,s]:d.works->sources) {
        const double remaining=s.start_s+s.ramp_s-d.audit.elapsed_s;
        if (remaining>0) bounds.input=std::min(bounds.input,remaining);
    }
    if (!d.event_clock) {
        d.event_clock=true;
        if (d.patch && d.cache.terrain().opening && !d.audit.steps && !d.patch->forced(d.audit.elapsed_s) &&
                !d.cache.terrain().overlay && d.drains.empty() && d.patch->disturbed.none()) d.compile_window();
    }
    const double limit=bounds.span(requested);
    if (m.restored_steady && m.nodes.empty() && d.patch && d.cache.terrain().opening &&
            !d.patch->forced(d.audit.elapsed_s) && !d.cache.terrain().overlay) {
        d.invalidate_time(false);
        d.compile_window();
    }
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
    if (d.dormant && d.passive && d.patch && !d.cache.terrain().hydro) return step(limit);
    // 空的宏观域既无库存也没有能接收产流的分区，只有定时命令可能打断。
    if (!d.patch && !d.periodic && d.active.empty() && !d.audit.current_m3 &&
            !d.audit.flight_m3 && d.works->sources.empty() && !d.coupled_macro()) {
        d.audit.elapsed_s+=limit;
        m.report.state=FoldState::Dormant;
        m.report.guards.input=bounds.input-limit;
        ++m.report.jumps;
        return {limit,false,{},true};
    }
    if (m.drain_area>0.) {
        const double elapsed=d.advance_orifice(limit);
        if (elapsed>0.) return {elapsed};
    }
    if (d.periodic) {
        const double elapsed=d.advance_periodic(limit);
        if (elapsed>0) return {elapsed};
    }
    if (!m.nodes.empty() && !d.conduits.state.active.empty()) {
        const auto &needed=d.conduits.required();
        if (std::any_of(needed.begin(),needed.end(),[&](TileKey key){return !d.blocks.count(key);})) {
            auto ready=d.prepare({},{});
            if (ready.waiting_for_tiles) return ready;
            d.invalidate_time(false);
            if (d.patch) d.compile_window();
        }
    }
    if (!m.nodes.empty()) {
        if (!d.needs_observation() && !m.local) {
            const double dt=d.jump(limit,away);
            if (dt>0.) {
                m.report.transition_ms=m.report.tripped?clock_ms():0.;
                return {dt};
            }
        } else if (!m.local) d.invalidate_time();
    }
    // 瞬态受单批工作量限制，步内继续由 Saint-Venant 和 SSP-RK2 各自取 CFL。
    // 受保护的跨窗扰动沿用原精细对照采样节奏。
    const double budget=!d.guards.empty() || !d.works->sources.empty() || !d.drains.empty() ||
            !d.conduits.state.active.empty() ? WaterWorkForcing::max_batch_s : .25;
    const double scan_ms=clock_ms();
    MacroStep result;
    if (m.local) {
        result=d.prepare({},{});
        if (!result.waiting_for_tiles) {
            d.sources({},{});
            result.dt=d.advance(std::min(limit,budget));
        }
    } else {
        if (d.patch) d.patch->decode();
        result=step(std::min(limit,budget));
        if (d.patch) d.patch->solver->decoded_.clear();
    }
    const auto after=Clock::now();
    if (result.dt>0 && m.remeasure) {
        // 以实际 CFL 校正步验证代理残差。缓慢、可解释的库容变化只需更新线性化点，
        // 真实波动超过观测误差才解锁，不能把单调水位变化本身当作逼近误差。
        const auto &now=d.patch->solver->cells();
        double dh=0.,dq=0.,flow=0.;
        for (size_t k=0;k<now.size();++k) {
            const auto &p=now[k],&q=m.previous[k];
            dh=std::max(dh,std::abs(p.h-q.h));
            dq+=std::abs(p.hu-q.hu)+std::abs(p.hv-q.hv);
            flow+=std::abs(q.hu)+std::abs(q.hv)+.01*q.h;
        }
        const double error=dq/std::max(1.,flow);
        if (dh>.02 || error>.05) {
            d.invalidate_time();
        } else {
            auto report=m.report;
            m={};
            m.report=report;
            m.report.stage_error=dh;
            m.report.flux_error=error;
            for (const auto &f:d.faces) m.discharge.push_back(f.q);
            d.compile_routes();
        }
    } else if (result.dt>0 && m.refresh_macro) {
        d.compile_routes();
    } else if (result.dt>0 && !result.dormant && !m.local && !d.measure_orifice(result.dt)) d.observe(result.dt);
    m.report.transition_ms=scan_ms+std::chrono::duration<double,std::milli>(Clock::now()-after).count();
    return result;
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

namespace swe {
// 周围河网仍按本次真实 CFL 步推进。在窗口侧按 32 m 交换面累计接受量，
// 对水位偏离观测点的部分叠加浅水特征导纳 W√(gh)，隐式消除两侧水头差。
bool TiledMacroWater::Domain::local_step(double dt,MacroBudget &next,Totals &sums) {
    auto &m=time_model;
    const auto reject=[&]{invalidate_time();return false;};
    if (!patch || needs_observation() || interfaces.size()!=m.outer_stage.size()) return reject();
    for (size_t i:m.inside) m.nodes[i].delta=0.;
    const auto &terrain=cache.terrain();
    double supplied=0.;
    if (const auto &input=terrain.hydro) {
        const auto &id=input->identity();
        const double begin=id.start_day*input->day_seconds+id.start_seconds+next.elapsed_s;
        for (size_t i=0;i<patch->natural_count;++i) {
            const auto &part=patch->parts[i];
            const double v=part.fraction*input->integrate_cell(part.index,begin,begin+dt).supply_m3();
            supplied+=v;
            for (auto [j,fraction]:m.fractions[i]) m.nodes[j].delta+=v*fraction;
        }
    }
    for (auto *z:patch->neighbors) z->available=z->next;
    const auto conductance=[](double q,double a,double b,double h) {
        // ∂Q/∂η≈1.5 Q/h。窄口以实测过流宽度为限，不把整条粗格边算作过水面。
        return std::min(std::sqrt(gravity*h)*std::sqrt(std::min(a,b)),1.5*std::abs(q)/h);
    };
    // 未受扰的基流已在稳态端口平衡。L0 事件处理期间，精细窗只承接
    // 相对基流的差量，避免远端一轮动量更新把整条河重算一遍。
    for (auto i:m.wet_edges) {
        auto &f=faces[i];
        auto &a=m.nodes[f.a->fold_index],&b=m.nodes[f.b->fold_index];
        const double aa=std::max(4.,a.area),ab=std::max(4.,b.area);
        const double q=m.equilibrium?0.:m.discharge[i];
        const auto &donor=q>0?a:b;
        const double h=std::max(.001,donor.initial/std::max(4.,donor.area));
        const double k=conductance(q,aa,ab,h);
        const double diff=(a.volume+a.delta-a.initial)/aa-(b.volume+b.delta-b.initial)/ab;
        const double amount=dt*(q+k*diff)/(1.+dt*k*(1./aa+1./ab));
        f.trial=std::clamp(amount,-std::max(0.,b.volume+b.delta),std::max(0.,a.volume+a.delta));
        a.delta-=f.trial; b.delta+=f.trial;
    }
    for (size_t i=0;i<interfaces.size();++i) {
        const auto &r=interfaces[i].exchange;
        auto &f=faces[r.link];
        auto &inner=m.nodes[(f.a->fine?f.a:f.b)->fold_index];
        auto &outer=*(f.a->fine?f.b:f.a);
        const double delta=outer.level.stage_m-m.outer_stage[i];
        const double q=m.equilibrium?0.:(f.a->fine?-1.:1.)*m.discharge[r.link];
        const double threshold=f.a->fine?f.held_b:f.held_a;
        const double mobile=std::max(0.,outer.available-threshold);
        if ((mobile>0 || q!=0) && std::abs(delta)>.05 && (!m.equilibrium || !outer.compiled)) {
            return reject();
        }
        if (!q && outer.volume<=threshold && mobile>1.e-6 && (!m.equilibrium || !outer.compiled)) {
            return reject();
        }
        const double a=std::max(4.,inner.area),b=std::max(4.,outer.level.surface_m2);
        const double k=conductance(q,a,b,std::max(.001,inner.initial/a));
        const double h=(inner.volume+inner.delta-inner.initial)/a;
        const double amount=dt*(q+k*(delta-h))/(1.+dt*k*(1./a+1./b));
        const double into=std::clamp(amount,-std::max(0.,inner.volume+inner.delta),mobile);
        inner.delta+=into;
        outer.available-=into;
        f.trial=f.a->fine?-into:into;
    }
    double error=0;
    for (size_t i:m.inside) {
        const auto &v=m.nodes[i];
        if (v.volume+v.delta>v.crest) {
            return reject();
        }
        error=std::max(error,std::abs(v.volume+v.delta-v.initial)/std::max(4.,v.area));
    }
    if (error>.05) {
        return reject();
    }
    if (error>=.01 || (!m.equilibrium && !m.refresh_macro && audit.elapsed_s-m.anchor>=10.)) {
        m.previous=patch->solver->cells();
        m.remeasure=true;
        return false;
    }
    for (auto i:m.wet_edges) faces[i].q=faces[i].trial/dt+(m.equilibrium?m.discharge[i]:0.);
    double reflux=0.;
    for (auto &edge:interfaces) {
        auto &r=edge.exchange;
        auto &f=faces[r.link];
        r.step_m3=f.trial; f.q=f.trial/dt+(m.equilibrium?m.discharge[r.link]:0.);
        const double into=f.a->fine?-r.step_m3:r.step_m3;
        (f.a->fine?f.b:f.a)->next-=into;
        (r.step_m3>=0?r.positive_m3:r.negative_m3)+=std::abs(r.step_m3);
        (into>=0?next.reflux_in_m3:next.reflux_out_m3)+=std::abs(into);
        reflux+=into;
    }
    auto &a=patch->solver->audit_;
    next.fine_current_m3=a.current_m3=apply_columns();
    a.elapsed_s+=dt;
    a.exchange_m3+=reflux;
    patch->hydro+=supplied;
    accumulate_volume(a.injected_m3,a.injected_roundoff,supplied);
    accumulate_volume(next.hydro_supply_m3,sums.hydro,supplied);
    accumulate_volume(next.reflux_net_m3,sums.reflux,reflux);
    m.report.stage_error=error;
    m.report.margin=1.-error/.05;
    m.report.guards.input=weather_span(terrain,next.elapsed_s+dt);
    ++m.report.jumps;
    return true;
}
} // namespace swe
