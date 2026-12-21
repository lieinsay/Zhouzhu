#include "tiled_macro_state.h"

namespace swe {
using namespace tiled;

// 同一湖号仍需存在连通湿槛。以实测平水等势面为连通基准，坝和改地单元由自由面求解。
// 允许经过 L1 足迹寻找同一湖体，但只把 L0 成员计入待反解的库容。
void TiledMacroWater::Domain::group_lakes() {
    if (!lakes_dirty) return;
    // 新接管相邻页会重建连通分组。对成员完全不变的湖保留观测窗与冷却，
    // 不能把一次预取命中误记成全岛所有湖同时展开。
    auto previous=std::move(lakes);
    lakes.clear();
    std::map<uint64_t,const LakeBasin *> history;
    for (const auto &old:previous) history.emplace(old.buffer.key,&old);
    for (auto *z:active) z->basin=-1;
    std::vector<Zone *> queue;
    for (auto *z:active) {
        if (z->basin>=0 || z->bed->lake<0 || z->bed->datum || !z->bed->initial_m3) continue;
        const int id=int(lakes.size());
        const double level=z->bed->storage.level(z->bed->initial_m3).stage_m;
        queue.clear(); queue.push_back(z);
        z->basin=id;
        LakeBasin lake;
        lake.buffer.id=z->bed->lake;
        lake.buffer.key=(uint64_t(uint32_t(z->key.tx)&0xffffff)<<40) |
            (uint64_t(uint32_t(z->key.tz)&0xffffff)<<16) | uint16_t(z-blocks.at(z->key).zones.data());
        lake.buffer.stage=lake.buffer.initial_stage=level;
        for (size_t j=0;j<queue.size();++j) {
            auto *a=queue[j];
            if (!a->detailed()) lake.members.push_back(a);
            for (auto i:a->incident) {
                const auto &f=faces[i];
                auto *b=a==f.a?f.b:f.a;
                if (b && b->bed->modified) lake.disturbed=true;
                if (!b || b->basin>=0 || b->bed->lake!=lake.buffer.id || b->bed->datum ||
                    !b->bed->initial_m3 || f.link->profile.sill()>=level) continue;
                const auto h=b->bed->storage.level(b->bed->initial_m3).stage_m;
                if (std::abs(h-level)>1.e-8) continue;
                b->basin=id;
                queue.push_back(b);
            }
        }
        if (const auto it=history.find(lake.buffer.key);it!=history.end()) {
            const auto &old=*it->second;
            // 未演化的相邻页若本就与旧湖等水头，接管初始库存不构成入流脉冲。
            // 把增量同时计入观测基准，下一次 settle 仍以真实水头、流量残差判定。
            auto reference=old.buffer;
            const auto extension=[&]() {
                if (lake.disturbed || old.disturbed || !reference.surface ||
                        lake.members.size()<=old.members.size()) return false;
                std::set<const Zone *> pending(old.members.begin(),old.members.end());
                for (const auto *q:lake.members) if (!pending.erase(q)) {
                    if (q->evolved || q->volume!=q->bed->initial_m3 ||
                            std::abs(q->level.stage_m-reference.stage)>.02 ||
                            q->velocity.vx() || q->velocity.vz()) return false;
                    reference.volume+=q->volume;
                    reference.surface+=q->level.surface_m2;
                }
                return pending.empty();
            };
            if ((lake.members==old.members && lake.disturbed==old.disturbed) || extension()) {
                lake.buffer=reference;
                lake.stable_s=old.stable_s;
                lake.residual=old.residual;
                lake.idle_s=old.idle_s;
                lake.recovery_s=old.recovery_s;
            } else {
                // 新岸段加入后至少观察一次跨格重力波往返。下一页到达会重置此窗，
                // 防止正在展开的同一个湖在每次增加成员后短暂重折。
                const double h=old.buffer.volume/std::max(1.,old.buffer.surface);
                const double crossing=2.*cell_m/std::sqrt(gravity*std::max(.01,h));
                lake.residual.update(1.,0.);
                lake.residual.cooldown_s=std::max(lake.residual.cooldown_s,crossing);
            }
        }
        lakes.push_back(std::move(lake));
    }
    lakes_dirty=false;
}

// 各片 next 只暂存已仲裁的净交换。一个非线性方程、一个公共水头。
// 对分段线性单调凸 V(η) 用活动湿面积作牛顿斜率，干涸时从最低床重启。
void LakeBasin::settle(double dt) {
    if (members.empty()) return;
    if (!disturbed && buffer.state==sim::FoldState::Dormant && buffer.surface>0 &&
            std::all_of(members.begin(),members.end(),[](auto z){return z->next==z->volume;})) return;
    // 拓扑改变的泄槽会在整个库区产生长波。保留局部 δη 及其面动量，
    // 仍求解同一个总库容水头，避免在精细窗边界制造瞬时等压反射。
    double v=0,err=0;
    auto *deep=members.front();
    for (auto *z:members) {
        z->basin_exchange=disturbed?0.:-z->next;
        accumulate_volume(v,err,z->next);
        if (z->bed->storage.floor()<deep->bed->storage.floor()) deep=z;
    }
    const double low=deep->bed->storage.floor();
    double eta=v>0?std::max(low,buffer.stage):low;
    for (size_t pass=0;pass<=members.size()*512+2;++pass) {
        double sum=0,surface=0,correction=0;
        for (auto *z:members) {
            const auto &curve=z->bed->storage;
            const double part=curve.volume(eta);
            if (!disturbed) z->next=part;
            accumulate_volume(sum,correction,part);
            if (eta>=curve.floor()) surface+=curve.level(part).surface_m2;
        }
        const double h=eta+(v-sum)/surface;
        if (std::abs(h-eta)<=2*std::numeric_limits<double>::epsilon()*std::abs(eta) ||
                std::abs(v-sum)<=2.e-15*v) {
            if (!disturbed) {
                deep->next+=v-sum;
                for (auto *z:members) z->basin_exchange+=z->next;
            }
            const double net=buffer.surface>0?(v-buffer.volume)/dt:0.;
            const double dh=buffer.surface>0?(eta-buffer.stage)/dt:0.;
            const double deviation=std::abs(net-buffer.discharge)/surface;
            const bool idle=buffer.surface>0 && net==0. && !disturbed &&
                std::all_of(members.begin(),members.end(),[](auto *z){return z->next==z->volume && !z->pump && !z->supply;});
            idle_s=idle?idle_s+dt:0.;
            residual.update(disturbed?1.:std::max(std::abs(dh),deviation),dt);
            // 库区水头扰动至少观测一轮重力波往返。停流同样要越过观察窗，
            // 不因某个时段流量恰好舍入为零就把持续过水的湖切换为空闲。
            const double crossing=2.*std::max(cell_m,std::sqrt(surface))/
                std::sqrt(gravity*std::max(.02,v/surface));
            if (residual.active) recovery_s=std::max(recovery_s,crossing);
            stable_s=residual.can_refold()?stable_s+dt:0.;
            buffer.cooldown=residual.cooldown_s+std::max(0.,recovery_s-stable_s);
            buffer.discharge=net;
            buffer.next_event=net<0?v/-net:sim::GuardSet::never;
            buffer.stage=eta;
            buffer.volume=v;
            buffer.surface=surface;
            buffer.margin=eta-low;
            buffer.state=stable_s<std::max(.5,recovery_s)?sim::FoldState::Unfolded:
                idle_s>=std::max(3.,crossing)?sim::FoldState::Dormant:sim::FoldState::Steady;
            if (buffer.state!=sim::FoldState::Unfolded) recovery_s=0.;
            return;
        }
        eta=h;
    }
    throw std::domain_error("SWE: basin inversion failed");
}

RiverAudit TiledMacroWater::river_audit() const {
    RiverAudit r;
    using sim::FoldState;
    const auto &d=*domain_;
    const auto &model=d.time_model;
    const bool joined=(!model.local || model.refresh_macro) && model.report.state==FoldState::Steady;
    std::map<int,WaterUnit> reaches;
    for (const auto &[key,b]:d.blocks) {
        const auto id=(uint64_t(uint32_t(key.tx))<<32)|uint32_t(key.tz);
        WaterUnit plain{WaterUnit::Floodplain,id};
        for (const auto &z:b.zones) {
            r.guarded_zones+=z.guarded!=nullptr;
            if (z.detailed()) continue;
            auto *unit=&plain;
            if (const auto &river=z.bed->river) {
                ++r.segments;
                unit=&reaches.try_emplace(river->reach,WaterUnit{WaterUnit::Reach,uint64_t(river->reach)}).first->second;
            }
            ++unit->count;
            unit->volume+=z.volume;
            if (z.listed && (z.volume>0 || z.bed->receives())) {
                if (z.fold_index<model.nodes.size() && model.nodes[z.fold_index].routed)
                    unit->state=FoldState::Unfolded;
                else if (joined || z.compiled) unit->state=std::max(unit->state,FoldState::Steady);
                else if (z.awake || z.bed->receives()) unit->state=FoldState::Unfolded;
                if (z.volume>0) unit->margin=std::min(unit->margin,z.level.stage_m-z.bed->storage.floor());
                for (auto i:z.incident) {
                    const auto &f=d.faces[i];
                    unit->flow+=std::max(0.,f.a==&z?f.q:-f.q);
                }
            }
        }
        r.units.push_back(plain);
        r.macro_state=std::max(r.macro_state,plain.state);
    }
    for (auto &[key,u]:reaches) {
        if (u.flow>0) u.event=u.volume/u.flow;
        r.units.push_back(u);
    }
    for (const auto &f:domain_->faces) if (f.bank.side) {
        ++r.bank_ports;
        const int side=f.bank.side>0;
        r.bank_out_m3[side]+=f.bank.outward_m3;
        r.bank_in_m3[side]+=f.bank.inward_m3;
    }
    for (const auto &l:domain_->lakes) if (!l.members.empty()) r.basins.push_back(l.buffer);
    return r;
}
} // namespace swe
