#include "water_time_folding.h"
#include "tiled_macro_state.h"
#include "macro_flow.h"
#include "swe_parallel.h"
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
    disturbed.set(partition(k));
}

void TiledMacroWater::Domain::compile_window() {
    group_lakes(true);
    // 干岸邻格也属于静态剖面。否则任何远端未登记的干格都会把相邻湿面
    // 拉回动量求解器，即使此处没有波前。
    for (auto &[key,block]:blocks) for (auto &z:block.zones)
        if (!z.detailed() && (!z.distance_m || z.awake) && !z.bed->modified) z.compiled=true;
    for (const auto &share:shares) share.zone->compiled=false;
    compile_routes();
}

namespace {
struct TemporalChange {
    double dh=0.,dq=0.,wave=0.,flow=0.,local=0.;
    double weight=0.,square=0.,signal=0.,port_trip=0.;
    // 离窗时还要投影到沿程剖面。狭长波包的等面积圆会低估纵向传播距离，
    // 按各河段实测扰动的链距二阶中心矩估计半径，未受扰岸线不参与。
    struct Envelope {
        double weight=0.,mean=0.,moment=0.,signal=0.;
        void add(double x,double w,double speed) {
            const double d=x-mean;
            weight+=w;
            mean+=w*d/weight;
            moment+=w*d*(x-mean);
            signal+=w*speed;
        }
        double travel() const {return signal>0.?2.*std::sqrt(std::max(0.,moment*weight))/signal:0.;}
    };
    std::map<int,Envelope> reaches;
    void face(double q,double prior,double scale=1.) {
        local=std::max(local,std::abs(q-prior)/std::max({scale,std::abs(q),std::abs(prior)}));
    }
    // 用达到分辨率的扰动能量的参与面积估计波包半径。相互隔离的点不会
    // 因为相距一整窗而延长观测。孔周另算一次跨孔往返，不用远岸的水深。
    double round_trip() const {
        if (!signal) return port_trip;
        const double radius=dx*weight/std::sqrt(3.141592653589793*square);
        return std::max(port_trip,2.*radius*weight/signal);
    }
    double head_rate(double dt) const {return dh/dt;}
    double flux_rate(double dt) const {return std::max(local,dq/std::max({1.,flow,wave}))/dt;}
    double residual(double dt) const {return std::max(head_rate(dt)/.05,flux_rate(dt)/.15);}

    // 以接受区间为不可分样本。两窗均至少积满半秒，再按均值中心的真实时间差求导。
    double observe(WaveHistory &a,double dt,const TiledPatch *patch,const std::vector<Face> &faces,
                   const std::vector<RimOutlet> &outlets,const std::vector<Zone *> *zones) {
        a.span+=dt;
        const bool ready=a.span>=.5;
        const double spacing=.5*(a.span+a.prior);
        const auto finish=[&](WaveHistory::Sample &s) {
            const double mean=s.sum/a.span,delta=mean-s.prior;
            s.prior=mean;s.sum=0.;
            return delta;
        };
        const auto discharge=[&](WaveHistory::Sample &s,double scale=1.) {
            const double prior=s.prior;
            finish(s);
            face(s.prior,prior,scale);
        };
        if (patch) {
            const auto &v=patch->solver->cells();
            const auto &q=patch->solver->discharges();
            a.column.resize(v.size());
            for (size_t k=0;k<v.size();++k) {
                auto &b=a.column[k];
                b.h.sum+=dt*v[k].h;b.hu.sum+=dt*v[k].hu;b.hv.sum+=dt*v[k].hv;
                b.east.sum+=dt*q[k].east;b.south.sum+=dt*q[k].south;
                if (!ready) continue;
                const double old=b.h.prior;
                const double head=std::abs(finish(b.h));
                const double change=std::abs(finish(b.hu))+std::abs(finish(b.hv));
                const double h=std::max(old,b.h.prior),c=std::sqrt(gravity*h);
                const double scale=std::max(1.,dx*(h*c+std::hypot(b.hu.prior,b.hv.prior)));
                const auto adjacent=[&](size_t i) {
                    const double d=i<v.size()?v[i].h:0.;
                    return std::max(scale,dx*d*std::sqrt(gravity*d));
                };
                discharge(b.east,k%n==n-1?scale:adjacent(k+1));discharge(b.south,adjacent(k+n));
                dh=std::max(dh,head);
                local=std::max(local,change/scale);
                const double flux=std::abs(b.hu.prior)+std::abs(b.hv.prior);
                wave+=b.h.prior*c;flow+=flux;dq+=change;
                if (c>0. && (head>.002 || change>.002*c)) {
                    const double w=head*head+change*change/(c*c);
                    weight+=w;square+=w*w;
                    const double speed=c+flux/h;
                    signal+=w*speed;
                }
                // 离窗会改变下一步的求解维度。即使相邻时间窗的均值近似不变，
                // 弯道的横向速度头仍可能在降维后产生传播波。逐柱对拍当前库容
                // 在 L0 的重建，以有可分辨损失的断面估计沿程影响区。
                const auto *z=patch->sites[k];
                if (!zones && z && z->bed->river) {
                    const auto &r=*z->bed->river;
                    const double expected=std::max(0.,z->bed->stage(z->level.stage_m,int(k))-patch->solver->bed()[k].bed_y);
                    const double depth=std::max(h,expected);
                    if (depth<=0.) continue;
                    const double du=b.hu.prior-expected*z->velocity.vx();
                    const double dv=b.hv.prior-expected*z->velocity.vz();
                    const double d=b.h.prior-expected;
                    const double error=d*d+(du*du+dv*dv)/(gravity*depth);
                    const double transient=head*head+change*change/(gravity*depth);
                    const double w=std::max(error,transient);
                    if (w>.002*.002) reaches[r.reach].add(r.center,w,std::sqrt(gravity*depth)+flux/depth);
                }
            }
            a.rim.resize(outlets.size());
            for (const auto &r:patch->rims) for (auto j=r.first;j<r.end;++j) {
                const auto i=faces[r.face].outlet+j;
                a.rim[i].sum+=dt*outlets[i].flow_m3s;
                if (ready) discharge(a.rim[i]);
            }
            const auto &shafts=patch->solver->drain_shafts();
            a.drain.resize(shafts.size());
            for (size_t i=0;i<shafts.size();++i) {
                const auto &s=shafts[i].state;
                auto &b=a.drain[i];
                b.h.sum+=dt*s.mean_depth_m;b.q.sum+=dt*s.flow_m3s;
                if (!ready) continue;
                dh=std::max(dh,std::abs(finish(b.h)));discharge(b.q);
                if (b.h.prior>0. && b.q.prior>0.)
                    port_trip=std::max(port_trip,2.*s.equiv_diameter_m/std::sqrt(gravity*b.h.prior));
            }
        } else {
            a.stage.resize(zones->size());
            for (size_t i=0;i<zones->size();++i) {
                const auto &z=*(*zones)[i];
                a.stage[i].sum+=dt*z.level.stage_m;
                if (!ready) continue;
                const double change=std::abs(finish(a.stage[i]));
                if (z.opened && z.volume>0.) dh=std::max(dh,change);

            }
        }
        if (zones) {
            a.face.resize(faces.size());
            for (size_t i=0;i<faces.size();++i) {
                const auto &f=faces[i];
                if (patch ? !(f.a && f.a->fine) && !(f.b && f.b->fine) : !f.listed) continue;
                a.face[i].sum+=dt*f.q;
                if (ready) {
                    // 聚合面与细面使用同一量纲。静水附近的双向特征通量由实际湿宽和水深给出。
                    double scale=std::max(1.,double(f.link->profile.bands().size()));
                    if (patch) {
                        const auto level=[](const Zone *z) {
                            return !z?-sim::GuardSet::never:z->fine?
                                z->bed->storage.level(z->bed->initial_m3).stage_m:z->level.stage_m;
                        };
                        const auto p=f.link->profile.at(level(f.a),level(f.b));
                        scale=std::max(scale,std::sqrt(gravity)*p.critical_area);
                    }
                    discharge(a.face[i],scale);
                }
            }
        }
        if (!ready) return 0.;
        const bool first=!a.prior;
        a.prior=a.span;a.span=0.;
        if (first) return 0.;
        a.travel=std::max(a.travel,round_trip());
        for (const auto &[id,band]:reaches) a.travel=std::max(a.travel,band.travel());
        return spacing;
    }
};
}

bool TiledPatch::forced(double now) const {
    if (forcing.active(now) || sources.size()>natural_count || !solver->drain_shafts().empty()) return true;
    return works && !works->dams.empty() && std::any_of(solver->bed().begin(),solver->bed().end(),
        [](const auto &b){return b.dam;});
}

bool TiledPatch::settled(double dt,double now,const std::vector<RimOutlet> &outlets,
                         const std::vector<Face> &faces) {
    auto &a=departure;
    // 每个保护窗独立观测。局部动量峰值另作上界，不能让大面积静水掩盖小范围脉冲。
    const bool active=works && forcing.active(now) && std::any_of(works->sources.begin(),works->sources.end(),
        [&](const auto &entry){const auto &s=entry.second;return s.start_s+s.ramp_s>now;});
    if (active) {
        a.residual.update(1.,0.);
        a.quiet_s=0.;a.history={};
        return false;
    }
    TemporalChange change;
    dt=change.observe(a.history,dt,this,faces,outlets,nullptr);
    if (!dt) return false;
    const double error=change.residual(dt);
    a.residual.update(error,dt);
    a.quiet_s=error<.8?a.quiet_s+dt:0.;
    // 传播时间从触发时刻计算，最后一段须另外满足连续低残差。
    return a.residual.can_refold() && a.quiet_s>=a.residual.min_refold_cooldown_s &&
        protected_s>=a.history.travel;
}

void TiledMacroWater::Domain::observe(double dt) {
    auto &m=time_model;
    if (needs_observation()) {
        if (m.history.span || m.history.prior || !m.graph.nodes.empty()) invalidate_time();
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
    m.elapsed+=dt;
    const double interval=change.observe(m.history,dt,patch.get(),faces,outlets,&active);
    if (!interval) return;
    dt=m.history.prior;
    r.stage_error=change.head_rate(interval);
    r.flux_error=change.flux_rate(interval);
    const double residual=change.residual(interval);
    m.error.update(residual,dt);
    r.cooldown=m.error.cooldown_s;
    r.margin=1.-residual;
    m.observed=residual<.8 ? m.observed+dt : 0.;
    if (m.observed>=.5 && m.error.can_refold() && (!patch ||
            (m.observed>=m.error.min_refold_cooldown_s && m.elapsed>=m.history.travel))) {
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

// 带孔湖进入等势编译态时，页界不能充当截断大湖的坝。用 ZIB1 实测库容扣除
// 已接管的部分，余库仅接到一个存在湿共享边的连通分量，不跨越已隔断的坝槛。
void TiledMacroWater::Domain::connect_lake_stock(const std::vector<size_t> &basins) {
    const auto &opening=cache.terrain().opening;
    if (!opening || !opening->body || audit.lake_stock.empty()) return;
    auto &m=time_model;
    std::set<int> draining;
    for (const auto &d:drains) for (const auto &p:d.geometry.perimeter) {
        const auto &b=blocks.at(TileKey::at(p.x,p.z));
        const auto &z=b.zones.at(b.tile->zone_at(p.x,p.z));
        if (z.basin>=0) draining.insert(z.basin);
    }
    std::map<int,size_t> selected;
    for (const auto &[key,b]:blocks) if (!b.connected.all()) for (const auto &f:b.tile->fronts()) {
        if (b.connected[size_t(f.side)]) continue;
        const auto &z=b.zones[f.zone];
        if (!z.listed || z.basin<0 || z.guarded) continue;
        const int id=lakes[z.basin].buffer.id;
        const auto &stock=audit.lake_stock.at(id);
        if (!stock.exchange && !draining.count(z.basin)) continue;
        const auto group=basins[z.basin];
        if (f.sill_m>=std::min(m.reference[group],stock.stage)) continue;
        const auto &owner=m.owners[group];
        if (owner.macro.empty() || (owner.window && owner.shared==HydraulicPort::outside)) continue;
        auto [it,added]=selected.emplace(id,group);
        if (!added && m.graph.nodes[group].volume>m.graph.nodes[it->second].volume) it->second=group;
    }
    for (auto [id,group]:selected) {
        const auto &stock=audit.lake_stock.at(id);
        const double initial=opening->water.lake_volume_m3.at(id)-stock.claimed;
        if (!(initial>0.)) continue;
        const double available=initial-stock.exchange;
        if (!(available>=0.)) throw std::domain_error("SWE: negative unclaimed lake stock");
        const auto &lake=opening->body->lakes.at(id);
        const double stage=opening->water.lake_stage_m.at(id);
        const auto owned=[&](double h) {
            double sum=0.,c=0.;
            for (auto *z:active) if (z->bed->lake==id && z->bed->initial_m3>0.)
                accumulate_volume(sum,c,z->bed->storage.volume(h));
            return sum;
        };
        const double base=owned(stage);
        if (!(base>0.)) continue;
        std::map<double,double> rest;
        for (size_t k=0;k<lake.level_curve_m.size();++k) {
            const double h=lake.level_curve_m[k];
            rest[h]=lake.vol_curve_m3[k]-stock.claimed*(owned(h)/base);
        }
        rest[stage]=initial;
        // 若采样分辨率不足以分离两条严格递增的曲线，仍只使用实页库存。
        if (rest.size()<2 || rest.begin()->second!=0. ||
                std::adjacent_find(rest.begin(),rest.end(),[](const auto &a,const auto &b) {
                    return !(b.second>a.second);
                })!=rest.end()) continue;
        auto &node=m.graph.nodes[group];
        m.unclaimed[id].extend(rest);
        node.storage.extend(rest);
        node.volume+=available;
        m.owners[group].remote_lake=id;
        m.reference[group]=node.storage.level(node.volume).stage_m;
    }
}

void TiledMacroWater::Domain::compile_routes() {
    group_lakes(true);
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
        // 未扰动陆面降水仍为面源。干坡承接的背景薄层不能在邻面初次到水时，
        // 整片瞬间变成已经到达下一个控制面的集中径流。
        if (cache.terrain().opening && !z->bed->modified && !z->bed->initial_m3 &&
                !z->bed->river && z->bed->local.empty()) {
            owner.runoff_area=z->bed->storage.footprint_m2();
            owner.film=z->bed->effective_m2>0.?z->volume:0.;
        }
        if (z->fine) {owner.window=patch.get();continue;}
        owner.macro.push_back(z);
        accumulate_volume(graph.nodes[id].volume,owner.compensation,z->volume);
    }
    const auto compile_patch=[&](TiledPatch &p) {
        auto &s=*p.solver;
        for (int k=0;k<n*n;++k) if (auto *z=p.sites[k]) {
            const auto id=z->fold_index;
            accumulate_volume(graph.nodes[id].volume,m.owners[id].compensation,
                dx*dx*s.sections()[k].stored_depth(s.cells()[k].h));
        }
        std::vector<double> stages(graph.nodes.size());
        for (auto *z:active) if (z->fine && z->basin<0) {
            const auto id=z->fold_index;
            stages[id]=z->bed->storage.level(graph.nodes[id].volume).stage_m;
        }
        for (int k=0;k<n*n;++k) if (auto *z=p.sites[k]) {
            const auto id=z->fold_index;
            auto &node=graph.nodes[id];
            auto &owner=m.owners[id];
            const auto &q=s.cells()[k];
            const auto &section=s.sections()[k];
            // 沿坡采用 H_k=H+δ_k，故导数为 1。库区的 δ 恒为零。
            const double bed=s.bed()[k].bed_y;
            const double reference=stages[id];
            double datum=bed,gap=0.;
            if (z->basin<0 && (z->bed->datum || z->bed->river || z->guarded)) {
                const double bottom=z->bed->parameter(bed,k);
                datum=q.h>0.?reference-q.h:std::max(reference,bottom);
                if (q.h>0. && bottom>reference) gap=bottom-datum;
            }
            node.storage.add(datum,section,dx*dx,reference,gap);
            owner.fine.push_back({k,datum,reference,gap});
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
        // 拒绝前保留原水柱和所有面动量，等待下一个稳定窗。
        if (wakes) {
            double error=0.;
            for (size_t i=0;i<m.owners.size();++i) for (const auto &c:m.owners[i].fine) {
                const double h=c.depth(m.reference[i]);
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
    }
    for (size_t i=0;i<interfaces.size();++i) {
        const auto &f=faces[interfaces[i].exchange.link];
        if (f.a->fold_index==f.b->fold_index) m.owners[f.a->fold_index].shared=i;
    }
    connect_lake_stock(basins);
    m.activated.resize(faces.size());
    std::map<std::pair<int,size_t>,size_t> shafts;
    std::vector<double> perimeter(drains.size());
    for (auto &d:drains) perimeter[&d-drains.data()]=dx*d.geometry.perimeter.size();
    for (size_t i=0;i<faces.size();++i) {
        const auto &f=faces[i];
        if ((f.a && f.a->guarded) || (f.b && f.b->guarded)) continue;
        if (f.a && f.b && f.a->listed && f.b->listed && f.a->fold_index==f.b->fold_index) continue;
        // 干面不进牛顿矩阵，保留两端真实开口的库容哨兵。试算越槛时连同新接收者
        // 重编同一区间，之前的候选没有交割。无水无源节点由第一个湿邻居唤醒。
        // 未改动坡面上的背景径流薄层只有在超过面流量分辨率或遇到真实波前后才参与回水。
        const bool film=f.a && f.b && (!f.a->bed->initial_m3 || !f.b->bed->initial_m3) &&
            !f.a->bed->modified && !f.b->bed->modified && std::abs(f.q)<.003 && cache.terrain().opening;
        // 上一接受区间的平均出量不代表末时刻仍可供水。退水露槛后须重新越槛。
        const auto *donor=f.q>0.?f.a:f.b;
        const bool shut=donor && donor->listed && m.reference[donor->fold_index]
            <=f.link->profile.opening(donor==f.a);
        if ((!f.q || film || shut) && !f.shaft &&
                !((!f.a || !f.b) && outlets[f.outlet].shaft>=0)) {
            for (auto *z:{f.a,f.b}) if (z && z->listed) {
                const auto id=z->fold_index;
                const double held=graph.nodes[id].storage.stored(f.link->profile.opening(z==f.a));
                m.watch(i,id,held);
            }
            continue;
        }
        if ((f.a && !f.a->listed) || (f.b && !f.b->listed)) {
            for (auto *z:{f.a,f.b}) if (z && z->listed)
                m.watch(i,z->fold_index,graph.nodes[z->fold_index].storage.stored(f.link->profile.opening(z==f.a)));
            continue;
        }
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
                    // 未接管的天然负时延迟段独立结算，实际湿边接管后即使回到零流也保留出口。
                    if (!o.flow_m3s && !z->bed->modified && cache.terrain().opening) {
                        m.watch(i,id,graph.nodes[id].storage.stored(o.sill_m));
                        continue;
                    }
                    port.kind=o.flow_m3s>0.?HydraulicPort::River:HydraulicPort::Gate;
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
        const auto &profile=f.link->profile;
        const auto section=profile.at(m.reference[a],m.reference[b]);
        const auto depth=std::max(.0,m.reference[f.q>=0.?a:b]-profile.opening(f.q>=0.));
        // 正反两个单向端口是同一有向关系的正负部，任一时刻只有一个供方。
        // 线性长波导纳 dQ/dH = T sqrt(g A/T)。水位沿特征线变化时，
        // 回水由实测湿断面传递，不能用接近零的基流导数替代。
        const double gain=std::max(1.5*std::abs(f.q)/std::max(.01,depth),
            f.dynamic?std::sqrt(gravity*section.width_m*section.area_m2):0.);
        for (bool forward:{true,false}) {
            HydraulicPort port;
            port.from=forward?a:b;port.to=forward?b:a;
            port.reference=m.reference[port.from];
            port.tail=m.reference[port.to];
            port.sill=profile.opening(forward);
            if (!f.q && (changed || !gain)) {
                port.kind=changed?HydraulicPort::Gate:HydraulicPort::Bank;
                for (const auto &band:profile.bands()) if (band.sill_m==profile.sill()) port.width+=band.width_m;
            } else {
                port.characteristic=true;
                port.flow=forward?f.q:-f.q;
                port.gain=gain;
                port.width=section.width_m;
                if (!port.width) for (const auto &band:profile.bands()) port.width+=band.width_m;
                const auto &v=(forward?f.a:f.b)->velocity;
                port.normal=(forward?1.:-1.)*(f.link->along_x?v.vx():v.vz());
            }
            if (f.q && port.characteristic) {
                const double crest=profile.opening(!forward);
                const auto &up=graph.nodes[port.from],&down=graph.nodes[port.to];
                const double held=up.storage.stored(port.sill);
                port.retained=down.storage.stored(crest);
                const double va=std::max(0.,up.volume-held),vb=std::max(0.,down.volume-port.retained);
                const double ha=std::max(0.,port.reference-port.sill),hb=std::max(0.,port.tail-crest);
                const double wave=va && vb?std::min(gain*std::min(ha,hb),
                    std::min(va*std::sqrt(gravity*ha),vb*std::sqrt(gravity*hb))/cell_m):0.;
                const auto rate=[&](double v,double h,double q,const Zone *z) {
                    if (!v) return 0.;
                    const double u=f.link->along_x?z->velocity.vx():z->velocity.vz();
                    return std::min((wave+std::max(0.,q))/v,(std::abs(u)+2.*std::sqrt(gravity*h))/dx);
                };
                port.upstream=rate(va,ha,port.flow,forward?f.a:f.b);
                port.downstream=rate(vb,hb,-port.flow,forward?f.b:f.a);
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
        if (s.flow_m3s>0. || s.start_flow_m3s>0.) m.owners[a.node].forced=true;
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
        if (reservoir!=none) {
            graph.nodes[reservoir].input=phase.in_m3-phase.out_m3;
            if (patch && patch->index(port_x,port_z)>=0) {
                fine_net[reservoir]=phase.in_m3-phase.out_m3;
                fine_in+=phase.in_m3;
                fine_pump+=phase.out_m3;
            }
        }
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
        // 只新增本次越槛涉及的列和端口，原有库容、坡度和校准通量不因别处涨水重建。
        if (!graph.solve(dt,result,&pool)) {++m.report.retries;continue;}
        std::map<size_t,double> crossing;
        for (size_t id=0;id<m.owners.size();++id) {
            const auto &owner=m.owners[id];
            const auto &q=graph.nodes[id];
            const double v=result.volume[id];
            if (owner.first==none || !v) continue;
            // A0 产流分布在实测平面足迹上。不能把本地薄层当作邻面入射水，
            // 让前锋在同一试算内无时延地穿过整片干坡。集中来水始终累积在原库中。
            const bool sheet=owner.runoff_area && !owner.forced && id!=reservoir;
            const double film=owner.film+q.input;
            if (sheet && !gravity_spill((v-film)/owner.runoff_area)) continue;
            for (size_t j=owner.first;j!=none;j=m.dry[j].next) {
                const auto &s=m.dry[j];
                if (v<=s.held || m.activated[s.face]) continue;
                if (sheet && s.held>film && !gravity_spill((v-s.held)/owner.runoff_area)) continue;
                const auto &f=faces[s.face];
                const auto *z=f.a && f.a->listed && f.a->fold_index==id?f.a:f.b;
                const bool shore=(!f.a || !f.b) && cache.terrain().opening && !z->bed->modified &&
                    !z->bed->initial_m3 && !owner.forced && id!=reservoir;
                if (q.volume>s.held && !sheet && !shore) continue;
                const double h=q.storage.level(v).stage_m-q.storage.level(s.held).stage_m;
                // 未接管崖缘达到重力主导（Bo≥1）才脱离，不裁减真实 2D 或改地交割量。
                if (shore && !gravity_spill(h)) continue;
                crossing[s.face]=std::max(crossing[s.face],h);
            }
        }
        if (!crossing.empty()) {
            const auto prior=m.links.size();
            for (const auto &[i,head]:crossing) {
                auto &f=faces[i];
                for (auto *z:{f.a,f.b}) if (z && !z->listed) {
                    include(*z);lakes_dirty=true;
                    z->fold_index=graph.nodes.size();
                    m.owners.emplace_back().macro.push_back(z);
                    auto &node=graph.nodes.emplace_back();
                    node.storage.compact=&z->bed->storage;
                    node.volume=z->volume;
                    m.reference.push_back(z->level.stage_m);
                    for (const auto j:z->incident) {
                        const auto &other=faces[j];
                        m.watch(j,z->fold_index,node.storage.stored(other.link->profile.opening(z==other.a)));
                    }
                }
                if (!f.a || !f.b) {
                    auto *z=f.a?f.a:f.b;
                    size_t j=f.outlet;
                    for (const auto &band:f.link->profile.bands()) {
                        if (std::any_of(m.links.begin(),m.links.end(),[&](const auto &l){return l.outlet==j;})) {
                            ++j;continue;
                        }
                        HydraulicPort p;
                        p.kind=HydraulicPort::Gate;
                        p.from=z->fold_index;
                        p.sill=outlets[j].sill_m;
                        p.width=band.width_m;
                        graph.ports.push_back(p);
                        m.links.push_back({i,j++,f.a?1.:-1.});
                    }
                    continue;
                }
                const auto &profile=f.link->profile;
                for (bool forward:{true,false}) {
                    const auto *a=forward?f.a:f.b,*b=forward?f.b:f.a;
                    HydraulicPort p;
                    p.from=a->fold_index;p.to=b->fold_index;
                    p.sill=profile.opening(forward);
                    p.kind=HydraulicPort::Bank;
                    for (auto &band:profile.bands()) if (band.sill_m==profile.sill()) p.width+=band.width_m;
                    if (!a->bed->modified && !b->bed->modified && cache.terrain().opening && head>0.) {
                        const double other=profile.opening(!forward);
                        p.retained=graph.nodes[p.to].storage.stored(other);
                        const double c=std::sqrt(gravity*head);
                        const auto admission=[&](size_t n,double crest) {
                            const auto &curve=graph.nodes[n].storage;
                            const double v=curve.stored(crest+head)-curve.stored(crest);
                            return v>0.?std::min(c/dx,(2./3.)*c*p.width*head/v):0.;
                        };
                        p.upstream=admission(p.from,p.sill);
                        p.downstream=admission(p.to,other);
                    }
                    graph.ports.push_back(p);
                    m.links.push_back({i,none,forward?1.:-1.});
                }
            }
            std::rotate(graph.ports.begin()+prior,graph.ports.end()-(m.links.size()-prior),graph.ports.end());
            for (const auto &[i,head]:crossing) m.activated[i]=true;
            // 有泵时插入点移动了旧端口编号，必须全量重建。
            if (graph.ports.size()==m.links.size()) graph.compile_appended();
            else graph.compile();
            --attempt;limit*=2.;
            continue;
        }
        for (size_t j=m.links.size();j<graph.ports.size();++j) {
            const auto &tx=result.transfers[j];
            if (!tx.volume) continue;
            taken+=tx.volume;
            const double local=tx.volume*(fine_demand[tx.from]/pump[tx.from]);
            fine_net[tx.from]-=local;
            fine_pump+=local;
        }
        // 端口只搬运其实际接受量携带的动量。流经量超过原库存时，隐式混合后再流出，
        // 与水量共用一个转移矩阵。每个接收速度都是供方速度的凸组合。
        std::vector<HydraulicGraph::Motion> motion(graph.nodes.size());
        JobPool *workers=motion.size()>=8192?&pool:nullptr;
        parallel_ranges(workers,int(motion.size()),[&](int begin,int end) {
            for (int i=begin;i<end;++i) {
                auto &a=motion[i];
                const auto &owner=m.owners[i];
                const auto &node=graph.nodes[i];
                a.weight=node.volume+std::max(0.,node.input);
                if (owner.remote_lake>=0) {
                    const auto &stock=audit.lake_stock.at(owner.remote_lake);
                    const double v=cache.terrain().opening->water.lake_volume_m3.at(owner.remote_lake)
                        -stock.claimed-stock.exchange;
                    a.x=v*stock.vx;a.z=v*stock.vz;
                }
                for (const auto *z:owner.macro) {
                    a.x+=z->volume*z->velocity.vx();
                    a.z+=z->volume*z->velocity.vz();
                }
                if (owner.window) {
                    const auto &s=*owner.window->solver;
                    for (const auto &c:owner.fine) {
                        const auto &q=s.cells()[c.k];
                        if (!q.h) continue;
                        const double scale=dx*dx*s.sections()[c.k].stored_depth(q.h)/q.h;
                        a.x+=scale*q.hu;a.z+=scale*q.hv;
                    }
                }
            }
        });
        for (const auto &a:m.work) {
            const auto &source=works->sources.at(a.source);
            const double p=std::max(0.,plan.works.at(a.source))*a.weight*source.speed_m_s;
            motion[a.node].x+=p*std::cos(source.yaw_rad);
            motion[a.node].z+=p*std::sin(source.yaw_rad);
        }
        if (!graph.mix(result,motion,&pool)) {++m.report.retries;continue;}

        // 通过守恒验算才允许写入面寄存器、精细动量、控制列和延迟线。
        double expected=0.,ec=0.,actual=0.,ac=0.;
        for (size_t i=0;i<graph.nodes.size();++i) {
            accumulate_volume(expected,ec,graph.nodes[i].volume+graph.nodes[i].input);
            accumulate_volume(actual,ac,result.volume[i]);
        }
        for (const auto &tx:result.transfers) if (tx.to==none) accumulate_volume(actual,ac,tx.volume);
        if (std::abs(expected-actual)>=mass_tolerance*std::max(1.,expected)) {++m.report.retries;continue;}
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
        for (auto &o:outlets) {o.flow_m3s=0.;o.measured=false;}
        for (auto &r:interfaces) faces[r.exchange.link].trial=0.;
        for (;m.cleared<m.dry.size();++m.cleared) faces[m.dry[m.cleared].face].q=0.;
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
                    o.measured=true;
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
                f.q=f.trial/dt;
                if (f.bank.side) f.bank.accept((from->bed->river?1.:-1.)*tx.volume);
                continue;
            }
            auto &o=outlets[link.outlet];
            o.measured=from->bed->modified;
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
        // 单独持有一个分区的节点之间没有共享写入。回写后仍按节点编号
        // 归约总量，共库与精细交界由主调线程逐面交割。
        parallel_ranges(workers,int(graph.nodes.size()),[&](int begin,int end) {
            for (int i=begin;i<end;++i) {
                auto &node=graph.nodes[i];
                if (!node.storage.compact) continue;
                auto &owner=m.owners[i];
                auto &z=*owner.macro.front();
                const double target=result.volume[i];
                const auto &mixed=motion[i];
                if (!z.guarded && (mixed.weight!=node.volume || target!=node.volume)) {
                    z.velocity={mixed.u,mixed.w,1.,1.};
                    if (mixed.weight>0.) z.shear*=std::min(1.,target/mixed.weight);
                }
                if (owner.runoff_area) owner.film=std::min(target,owner.film+node.input);
                if (z.volume!=target) {
                    z.volume=target;z.level=z.bed->storage.level(target);z.evolved=true;
                    if (!target) z.velocity={};
                }
                node.volume=z.next=target;
            }
        });
        double macro=0.,mc=0.,fine=0.,fc=0.;
        for (size_t i=0;i<graph.nodes.size();++i) {
            auto &node=graph.nodes[i];
            const double target=result.volume[i];
            if (node.storage.compact) {
                accumulate_volume(macro,mc,target);
                continue;
            }
            auto &owner=m.owners[i];
            const auto &mixed=motion[i];
            const bool transport=mixed.weight!=node.volume || target!=node.volume;
            node.volume=target;
            if (owner.runoff_area) owner.film=std::min(target,owner.film+node.input);
            const auto level=node.storage.level(target);
            double sum=0.,roundoff=0.,old=0.,oc=0.,deep=0.;
            Zone *deep_zone=nullptr;
            int site=-1;
            for (auto *z:owner.macro) {
                const double v=z->bed->storage.volume(level.stage_m);
                if (transport) z->velocity={mixed.u,mixed.w,1.,1.};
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
            // 精细窗只可能占共库的一小角。直接累加实柱，禁止用两份大湖库容
            // 的差表示小窗库存，否则反复交接会把宏观舍入误差带进精细账本。
            double inner=0.,ic=0.;
            if (auto *p=owner.window) {
                auto &s=*p->solver;
                for (const auto &c:owner.fine) {
                    auto &q=s.cells_[c.k];
                    const auto &sec=s.sections_[c.k];
                    accumulate_volume(old,oc,dx*dx*sec.stored_depth(q.h));
                    const double h=c.depth(level.stage_m);
                    // 水位变动时取给定节点动量下动能最小的公共速度。恒定剖面不改剪切。
                    if (transport || h!=q.h) q={h,h*mixed.u,h*mixed.w};
                    const double v=dx*dx*sec.stored_depth(h);
                    if (v>deep) {deep=v;site=c.k;deep_zone=nullptr;}
                    accumulate_volume(inner,ic,v);
                    accumulate_volume(sum,roundoff,v);
                }
            }
            // 高海拔反解的尾数交给最深柱，不从零深柱借量。
            double residue=target-sum;
            if (owner.remote_lake>=0) {
                // 与已接管页的实算柱量作差，即为本步余库实际持有量。
                // 余库耗尽时仅逆解的尾数留给实柱，总库存不能改变。
                auto &stock=audit.lake_stock.at(owner.remote_lake);
                const double initial=cache.terrain().opening->water.lake_volume_m3.at(owner.remote_lake)-stock.claimed;
                const double expected_stock=m.unclaimed.at(owner.remote_lake).stored(level.stage_m);
                if (std::abs(residue-expected_stock)>=mass_tolerance*std::max(1.,target))
                    throw std::domain_error("SWE: lake storage inverse mismatch");
                const double remaining=expected_stock>0.?residue:0.;
                if (!(remaining>=0.)) throw std::domain_error("SWE: negative remaining lake volume");
                if (transport || remaining!=initial-stock.exchange) {
                    stock.vx=remaining?mixed.u:0.;
                    stock.vz=remaining?mixed.w:0.;
                }
                stock.exchange=initial-remaining;
                stock.stage=level.stage_m;
                residue-=remaining;
            }
            if (residue!=0.) {
                if (deep+residue<0.) throw std::domain_error("C2 invalid storage inverse");
                if (!deep_zone && site<0 && !owner.macro.empty()) {
                    for (auto *z:owner.macro) if (!deep_zone || z->bed->storage.floor()<
                            deep_zone->bed->storage.floor()) deep_zone=z;
                }
                if (deep_zone) {
                    deep_zone->volume=deep_zone->next=deep+residue;
                    deep_zone->level=deep_zone->bed->storage.level(deep_zone->volume);
                } else {
                    auto &s=*owner.window->solver;
                    if (site<0) site=std::min_element(owner.fine.begin(),owner.fine.end(),
                        [](auto a,auto b){return a.datum<b.datum;})->k;
                    auto &q=s.cells_[site];
                    const double h=s.sections_[site].depth((deep+residue)/(dx*dx));
                    q={h,h*mixed.u,h*mixed.w};
                    accumulate_volume(inner,ic,dx*dx*s.sections_[site].stored_depth(h)-deep);
                }
            }
            if (patch && owner.window==patch.get()) {
                const double outside=outer+(deep_zone?residue:0.);
                accumulate_volume(macro,mc,outside);
                accumulate_volume(fine,fc,inner);
                if (owner.shared!=none) {
                    auto &r=interfaces[owner.shared].exchange;
                    faces[r.link].trial+=(r.fine_on_positive_side?1.:-1.)*(inner-old-fine_net[i]);
                }
            } else accumulate_volume(macro,mc,sum+residue);
            if (owner.basin>=0) {
                auto &b=lakes[owner.basin].buffer;
                b.volume=sum+residue;b.surface=level.surface_m2;b.stage=level.stage_m;
                b.state=FoldState::Steady;
            }
        }

        double reflux=0.,rc=0.;
        for (auto &edge:interfaces) {
            auto &r=edge.exchange;
            r.step_m3=faces[r.link].trial;
            faces[r.link].q=r.step_m3/dt;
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
            if (a.residual_m3()>=mass_tolerance*std::max(1.,a.initial_m3+a.injected_m3+std::abs(a.exchange_m3)))
                throw std::domain_error("C2 unbalanced compiled interface "+std::to_string(a.residual_m3()));
        }
        accumulate_volume(audit.reflux_net_m3,correction.reflux,reflux);
        accumulate_volume(audit.artificial_in_m3,correction.artificial,in);
        accumulate_volume(audit.pumped_m3,correction.pump,taken);
        accumulate_volume(audit.hydro_supply_m3,correction.hydro,hydro);
        audit.fine_current_m3=fine;audit.macro_current_m3=macro;
        audit.current_m3=fine+macro;
        // 热返保护期只对未平息的旧波前做精算。供水已在当前计划分配，
        // 共享面按真实接受量回写对应图节点。保护窗同样要求逐柱、逐面收敛。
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
        bool released=false;
        for (size_t i=guards.size();i>0;--i) if (guards[i-1]->settled(dt,audit.elapsed_s,outlets,faces)) {
            release_guard(i-1,true);
            released=true;
        }
        if (released) {distribute_works();compile_routes();}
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

void TiledMacroWater::discard_prediction() {
    auto &d=*domain_;
    d.invalidate_time();
    d.dormant=d.passive=false;
    for (auto *z:d.active) z->compiled=false;
    if (d.patch) d.patch->still=d.patch->level_checked=false;
    d.event_clock=true;
}

MacroStep TiledMacroWater::advance_time(double requested,bool away,double wall_budget_ms) {
    if (!(requested>0 && std::isfinite(requested))) throw std::invalid_argument("invalid time request");
    auto &d=*domain_;
    auto &m=d.time_model;
    const auto checked=[&](MacroStep step) {
        if (step.dt>0.) {
            if (inject_fault_) {
                inject_fault_=false;
                d.audit.current_m3+=1.; // 在守恒提交前插入一笔无对应来源的库存。
            }
            if (!(d.audit.relative_mass(d.columns.audit)<mass_tolerance))
                throw std::domain_error("SWE: global inventory balance failed"+d.audit.inventory(d.columns.audit));
        }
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
    if (d.patch) budget(*d.patch);

    auto result=step(span);

    const auto after=Clock::now();
    if (result.dt>0 && !result.dormant) d.observe(result.dt);
    m.report.transition_ms=scan_ms+std::chrono::duration<double,std::milli>(Clock::now()-after).count();
    return checked(std::move(result));
}

sim::FoldState TiledMacroWater::partition_state(size_t) const {
    return fold_report().state;
}

FoldReport TiledMacroWater::fold_report() const {
    auto r=domain_->time_model.report;
    if (domain_->dormant || (domain_->patch && domain_->patch->still &&
            domain_->patch->quiet_guard.can_refold())) r.state=FoldState::Dormant;
    return r;
}
} // namespace swe
