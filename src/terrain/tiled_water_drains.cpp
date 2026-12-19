#include "tiled_macro_state.h"

namespace swe {
using namespace tiled;

// 以世界 2 m 网格聚类，移窗只改变孔周面的求解者。缺页时等待整圈陆地，
// 不能把窗或页的裁切边误判为岛外，也不能按每一段的面积重复授予孔口容量。
void TiledMacroWater::Domain::rebuild_drains() {
    using Cell=DrainShaft::Cell;
    drains_dirty=false;
    for (const auto &d:drains) for (auto b:d.bands) faces[b.face].shaft=false;
    drains.clear();
    if (patch) patch->solver->shafts_.clear();
    std::vector<Cell> holes;
    for (auto key:shaft_tiles) {
        const auto it=blocks.find(key);
        if (it==blocks.end()) continue;
        for (int k:it->second.tile->holes()) holes.emplace_back(key.tx*n+k%n,key.tz*n+k/n);
    }
    auto groups=DrainShaft::cluster(holes,dx,0.,0.,[&](int i,int j) {
        const double x=(i+.5)*dx,z=(j+.5)*dx;
        const auto it=blocks.find(TileKey::at(x,z));
        return it!=blocks.end() && it->second.tile->zone_at(x,z)>=0;
    });
    std::map<Cell,size_t> by_void;
    for (auto &g:groups) {
        for (auto cell:g.holes) by_void.emplace(cell,drains.size());
        drains.push_back({std::move(g)});
        auto &d=drains.back();
        DrainShaft local;
        local.state=d.geometry.state;
        for (const auto &p:d.geometry.perimeter)
            if (patch && patch->index(p.x,p.z)>=0) local.perimeter.push_back(p);
        if (!local.perimeter.empty()) {
            local.holes=d.geometry.holes;
            d.fine=int(patch->solver->shafts_.size());
            patch->solver->shafts_.push_back(std::move(local));
        }
    }
    for (size_t i=0;i<faces.size();++i) {
        auto &f=faces[i];
        if (f.a && f.b) continue;
        auto &z=*(f.a?f.a:f.b);
        if (z.fine) continue;
        for (size_t j=0;j<f.link->profile.bands().size();++j) {
            const auto &o=outlets[f.outlet+j];
            const auto it=by_void.find({int(std::floor((o.x+o.nx)/dx)),int(std::floor((o.z+o.nz)/dx))});
            if (it==by_void.end()) continue;
            auto &d=drains[it->second];
            d.bands.push_back({i,f.outlet+j});
            f.shaft=true;
            seed(z);
        }
    }
    if (patch) patch->solver->index_shafts();
    prepare_drains(0.);
    if (patch) patch->solver->limit_shafts(patch->solver->cells_,0);
}

void TiledMacroWater::Domain::prepare_drains(double dt) {
    // 按各带自身的临界流分摊供方已经限额的候选量。同一面可能还有别的孔或普通崖口。
    if (dt>0.) for (auto *f:wet_faces) if (f->shaft) {
        size_t k=f->outlet;
        for (const auto &b:f->link->profile.bands()) {
            const double h=std::max(0.,f->link->profile.local(f->a!=nullptr,b,f->head)-b.sill_m);
            outlets[k++].flow_m3s=f->p.critical_area>0. ?
                std::abs(f->trial)/dt*b.width_m*h*std::sqrt(h)/f->p.critical_area : 0.;
        }
    }
    for (auto &d:drains) {
        auto &s=d.geometry.state;
        s.wet_rim.clear();
        double raw=0.;
        for (auto b:d.bands) {
            const auto &f=faces[b.face];
            const auto &zone=*(f.a?f.a:f.b);
            const auto &o=outlets[b.outlet];
            const auto &band=f.link->profile.bands()[b.outlet-f.outlet];
            const double h=f.link->profile.local(f.a!=nullptr,band,zone.level.stage_m)-o.sill_m;
            if (h<=0. || zone.volume<=0.) continue;
            s.wet_rim.push_back({o.x-o.nx,o.z-o.nz,o.sill_m,h,o.nx,o.nz});
            if (dt>0. && f.trial!=0.) raw+=o.flow_m3s;
        }
        if (d.fine<0) d.geometry.scale=s.limit(raw,gravity);
        else {
            auto &local=patch->solver->shafts_[d.fine];
            local.outside=s.wet_rim;
            local.outside_flow=raw;
            local.integrated_scale=0.;
        }
    }
}

void TiledMacroWater::Domain::settle_drains(double dt,MacroBudget &next,Totals &sums) {
    // 精细侧每个 RK 阶段已经按本阶段系数扣款。宏观侧预留了全额原始出流，
    // 将各子步未用部分退给原供方，逐带外排、面动量和总账只记同一笔净量。
    for (const auto &d:drains) {
        const double scale=d.fine<0 ? d.geometry.scale :
            std::clamp(patch->solver->shafts_[d.fine].integrated_scale/dt,0.,1.);
        for (auto b:d.bands) {
            auto &f=faces[b.face];
            if (f.trial==0.) continue;
            auto &o=outlets[b.outlet];
            const double refund=o.flow_m3s*(1.-scale)*dt;
            o.flow_m3s*=scale;
            f.trial+=f.a ? -refund : refund;
            (f.a?f.a:f.b)->next+=refund;
            accumulate_volume(next.rim_outflow_m3,sums.rim,-refund);
        }
    }
}

} // namespace swe
