#include "tiled_macro_state.h"

namespace swe {
using namespace tiled;

// 以世界 2 m 网格聚类，移窗只改变孔周面的求解者。缺页时等待整圈陆地，
// 不能把窗或页的裁切边误判为岛外，也不能按每一段的面积重复授予孔口容量。
void TiledMacroWater::Domain::rebuild_drains() {
    using Cell=DrainShaft::Cell;
    drains_dirty=false;
    for (const auto &d:drains) for (auto b:d.bands) faces[b.face].shaft=false;
    std::map<uint64_t,DrainShaftState> previous;
    for (auto &d:drains) previous.emplace(d.geometry.state.id,std::move(d.geometry.state));
    drains.clear();
    for (auto &o:outlets) o.shaft=-1;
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
    },DrainShaft::Outlets::All);
    std::map<Cell,size_t> by_void;
    for (auto &g:groups) {
        for (auto cell:g.holes) by_void.emplace(cell,drains.size());
        drains.push_back({std::move(g)});
        auto &d=drains.back();
        auto &state=d.geometry.state;
        if (auto it=previous.find(state.id);it!=previous.end()) {
            state.circulation=it->second.circulation;
            state.back_pressure_pa=it->second.back_pressure_pa;
            state.ventilated=it->second.ventilated;
            state.stock_m3=it->second.stock_m3;
            state.vertical_momentum=it->second.vertical_momentum;
        }
        DrainShaft local;
        local.state=d.geometry.state;
        local.open_width_m=d.geometry.open_width_m;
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

        for (size_t j=0;j<f.link->profile.bands().size();++j) {
            const auto &o=outlets[f.outlet+j];
            const auto it=by_void.find({int(std::floor((o.x+o.nx)/dx)),int(std::floor((o.z+o.nz)/dx))});
            if (it==by_void.end()) continue;
            outlets[f.outlet+j].shaft=int(it->second);
            if (z.fine) continue;
            auto &d=drains[it->second];
            d.bands.push_back({i,f.outlet+j});
            f.shaft=true;
            seed(z);
        }
    }
    if (patch) patch->solver->index_shafts();
    prepare_drains(0.);
    if (patch) patch->solver->limit_shafts(patch->solver->cells_,0);
    for (auto &d:drains) if (d.fine>=0) d.geometry.state=patch->solver->shafts_[d.fine].state;
}

void TiledMacroWater::Domain::prepare_drains(double dt) {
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
            auto &p=s.wet_rim.back();
            p.vx=zone.velocity.vx();p.vz=zone.velocity.vz();
            if (dt>0. && f.trial!=0.) raw+=p.flow=o.flow_m3s;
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

// 与精细干侧 HLL 一致的稀疏波界 sl=u-c, sr=u+2c。只有孔边使用这条边界，
// 同一宏观面上的普通崖口仍按原来的临界流算。供方排空仲裁之前替换候选。
void TiledMacroWater::Domain::propose_drains(double dt) {
    for (auto *f:wet_faces) if (f->shaft) {
        auto &z=*(f->a?f->a:f->b);
        size_t k=f->outlet;
        double sum=0.;
        for (const auto &b:f->link->profile.bands()) {
            const double h=std::max(0.,f->link->profile.local(f->a!=nullptr,b,f->head)-b.sill_m);
            auto &o=outlets[k++];
            const double u=o.nx*z.velocity.vx()+o.nz*z.velocity.vz(),c=std::sqrt(gravity*h);
            const double speed=o.shaft<0 ? c : std::max({0.,u,(u+2.*c)/3.});
            sum+=o.flow_m3s=b.width_m*h*speed;
        }
        const double mobile=std::max(0.,z.volume-(f->a?f->held_a:f->held_b));
        f->trial=(f->a?1.:-1.)*std::min(sum*dt,mobile);
        if (sum>0) for (size_t i=f->outlet;i<k;++i) outlets[i].flow_m3s*=std::abs(f->trial)/(sum*dt);
    }
}

void TiledMacroWater::Domain::settle_drains(double dt) {
    for (auto &d:drains) {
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
        }
    }
}

void TiledMacroWater::Domain::restore_drains(const std::vector<DrainShaftState> &saved) {
    for (auto &d:drains) for (const auto &s:saved) if (d.geometry.state.id==s.id) {
        if (s.area_m2!=d.geometry.state.area_m2 || s.x!=d.geometry.state.x || s.z!=d.geometry.state.z)
            throw std::invalid_argument("ZHWS mismatched shaft");
        d.geometry.state=s;
        if (d.fine>=0) patch->solver->shafts_[d.fine].state=s;
    }
}
} // namespace swe
