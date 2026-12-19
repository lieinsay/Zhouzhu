#include "tiled_macro_state.h"

namespace swe {
using namespace tiled;

// 同一湖号仍需存在连通湿槛。以实测平水等势面为连通基准，坝和改地单元由自由面求解。
// 允许经过 L1 足迹寻找同一湖体，但只把 L0 成员计入待反解的库容。
void TiledMacroWater::Domain::group_lakes() {
    if (!lakes_dirty) return;
    lakes.clear();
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
        lake.buffer.stage=level;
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
        lakes.push_back(std::move(lake));
    }
    lakes_dirty=false;
}

// 各片 next 只暂存已仲裁的净交换。一个非线性方程、一个公共水头。
// 对分段线性单调凸 V(η) 用活动湿面积作牛顿斜率，干涸时从最低床重启。
void LakeBasin::settle() {
    if (members.empty()) return;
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
            buffer.stage=eta;
            buffer.volume=v;
            buffer.surface=surface;
            buffer.margin=eta-low;
            buffer.state=disturbed?sim::FoldState::Unfolded:v==0?sim::FoldState::Dormant:sim::FoldState::Steady;
            return;
        }
        eta=h;
    }
    throw std::domain_error("SWE: basin inversion failed");
}

RiverAudit TiledMacroWater::river_audit() const {
    RiverAudit r;
    for (const auto &[key,b]:domain_->blocks) for (const auto &z:b.zones) {
        r.segments+=bool(z.bed->river) && !z.detailed();
        r.guarded_zones+=z.guarded!=nullptr;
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
