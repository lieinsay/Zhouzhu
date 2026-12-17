#include "tiled_macro_state.h"

#include <chrono>
#include <thread>

namespace swe {
using namespace tiled;
namespace {
bool same(const TemporaryDam &a,const TemporaryDam &b) {
    return a.x==b.x && a.z==b.z && a.yaw_rad==b.yaw_rad && a.length_m==b.length_m &&
           a.thickness_m==b.thickness_m && a.crest_y_m==b.crest_y_m && a.gate_open==b.gate_open &&
           a.gate_width_m==b.gate_width_m && a.gate_sill_y_m==b.gate_sill_y_m;
}

using FaceId=std::tuple<TileKey,int,TileKey,int,bool>;
FaceId face_id(const Face &f) {
    const auto &first=f.link->profile.bands().front();
    return {f.a ? f.a->key : TileKey{},first.a,f.b ? f.b->key : TileKey{},first.b,f.link->along_x};
}

bool same_face(const FaceProfile &a,const FaceProfile &b) {
    const auto &left=a.bands(),&right=b.bands();
    return std::equal(left.begin(),left.end(),right.begin(),right.end(),[](const auto &p,const auto &q) {
        return p.a==q.a && p.b==q.b && p.width_m==q.width_m && p.sill_m==q.sill_m &&
               p.step_m==q.step_m && p.n_squared==q.n_squared;
    });
}

struct Transfer {
    double volume=0, correction=0, mx=0, mz=0, signal=0, distance=0;
    bool awake=false,opened=false;
    void add(const Zone &from,double amount) {
        accumulate_volume(volume,correction,amount);
        mx+=from.velocity.vx()*amount;
        mz+=from.velocity.vz()*amount;
        awake|=from.awake;
        opened|=from.opened;
        signal=std::max(signal,from.signal_m);
        distance=std::max(distance,from.distance_m);
    }
};

// 按旧连通分区原水位、含旧坝的原床和真实存水断面拆分；最后一份取剩余量。
// 未拆分的洼地直接转交原 double，不经过一次水位反解的舍入。
std::vector<Transfer> migrate(const Block &old,const MacroTile &next,const DamBedSampler &bed,double &error) {
    std::vector<std::map<int,double>> weights(old.zones.size());
    const auto &g=next.grid();
    for (int j=0;j<n;++j) for (int i=0;i<n;++i) {
        const double x=g.west_m+dx*(i+0.5),z=g.north_m+dx*(j+0.5);
        const int k=old.tile->zone_at(x,z);
        if (k<0) continue;
        auto &from=old.zones[k];
        if (from.fine) continue; // 同一批精细水柱仍在 Solver 中，bind 重指向所有者。
        const int to=next.zone_at(x,z);
        if (to<0) throw std::logic_error("SWE: dam removed land");
        double &weight=weights[k][to];
        if (from.volume==0) continue;
        const auto b=bed.sample_cell(x,z,dx);
        const double h=std::max(0.,from.level.stage_m-b.bed_y);
        weight+=dx*dx*Section::at(b,x,z,dx).stored_depth(h);
    }
    std::vector<Transfer> result(next.zones().size());
    for (size_t i=0;i<weights.size();++i) {
        const auto &from=old.zones[i];
        if (from.fine) continue;
        const auto &parts=weights[i];
        double total=0;
        for (auto &p:parts) total+=p.second;
        if (parts.empty()) throw std::logic_error("SWE: missing dam transfer");
        const auto largest=std::max_element(parts.begin(),parts.end(),[](auto &a,auto &b){return a.second<b.second;});
        double sent=0.0, correction=0.0;
        for (auto it=parts.begin();it!=parts.end();++it) if (it!=largest) {
            const double take=total>0 ? from.volume*(it->second/total) : 0.0;
            result[it->first].add(from,take);
            accumulate_volume(sent,correction,take);
        }
        const double remaining=from.volume-sent;
        if (!(remaining>=0.0 && std::isfinite(remaining))) throw std::domain_error("SWE: bad dam transfer");
        result[largest->first].add(from,remaining);
        error=std::max(error,std::abs((sent+remaining)-from.volume));
    }
    return result;
}
} // namespace

void TiledMacroWater::Domain::reset_links(const std::vector<TileKey> &keys) {
    faces.clear();
    blocks.clear();
    seams.clear();
    active.clear();
    watched.clear();
    wet_faces.clear();
    shares.clear();
    order.clear();
    outlets.clear();
    interfaces.clear();
    audit={};
    correction={};
    for (auto k:keys) load(k);
}

void TiledMacroWater::Domain::change_dams(const WaterWorks &next) {
    const auto &base=cache.terrain();
    std::set<TileKey> keys;
    std::vector<WorkFootprint::Site> changed;
    const auto affected=[&](const WaterWorks &a,const WaterWorks &b) {
        for (auto &[id,d]:a.dams) {
            auto it=b.dams.find(id);
            if (it!=b.dams.end() && same(d,it->second)) continue;
            const auto footprint=work_footprint(*base.bed,d);
            changed.insert(changed.end(),footprint.sites.begin(),footprint.sites.end());
            for (const auto &s:footprint.sites) keys.insert(TileKey::at(s.x,s.z));
        }
    };
    affected(*works,next);
    affected(next,*works);
    migration_error=0;
    if (keys.empty()) return;
    const DamBedSampler previous(*base.bed,*works);
    WaterWorks overlay=next;
    overlay.bed_version=base.bed->terrain_version(); // 同一原生地形版本，水工版本独立管理
    auto terrain=base;
    terrain.bed=std::make_shared<DamBedSampler>(*base.bed,overlay);
    if (base.initial_depth) terrain.initial_depth=[&base](double x,double z,const DynamicBedSample &) {
        return base.initial_depth(x,z,base.bed->sample_cell(x,z,dx));
    };
    std::map<TileKey,std::shared_ptr<const MacroTile>> replacement;
    std::map<TileKey,std::vector<Transfer>> moved;
    for (auto key:keys) {
        load(key);
        auto tile=std::make_shared<MacroTile>(terrain,key);
        moved[key]=migrate(blocks.at(key),*tile,previous,migration_error);
        replacement.emplace(key,std::move(tile));
    }
    // 仅替换命中条带的几何。重排跨块面索引时，未受影响的图元与通量按原标识接回。
    std::map<FaceId,std::pair<double,FaceProfile>> old_flow;
    for (const auto &f:faces) if (f.q!=0) old_flow.emplace(face_id(f),std::make_pair(f.q,f.link->profile));
    std::map<std::pair<double,double>,RimOutlet> old_rim;
    for (auto &o:outlets) {
        auto &r=old_rim[{o.x,o.z}];
        r.volume_m3+=o.volume_m3;
        r.flow_m3s+=o.flow_m3s;
    }
    const auto history=audit;
    const auto sums=correction;
    const auto original_order=order;
    auto old=std::move(blocks);
    for (auto &[key,tile]:replacement) cache.replace(key,tile);
    reset_links(original_order);
    rebuilt+=keys.size();
    active.clear();
    watched.clear();
    for (auto &f:faces) {
        f.listed=false;
        const auto it=old_flow.find(face_id(f));
        f.q=it!=old_flow.end() && same_face(it->second.second,f.link->profile) ? it->second.first : 0.0;
    }
    for (auto &o:outlets) {
        const auto k=std::make_pair(o.x,o.z);
        if (auto it=old_rim.find(k);it!=old_rim.end()) {
            o.volume_m3=it->second.volume_m3;
            o.flow_m3s=it->second.flow_m3s;
            old_rim.erase(it);
        }
    }
    for (auto &[key,b]:blocks) for (size_t i=0;i<b.zones.size();++i) {
        auto &z=b.zones[i];
        bool opened;
        if (auto it=moved.find(key);it!=moved.end()) {
            const auto &v=it->second[i];
            z.volume=v.volume;
            z.evolved=true;
            z.velocity={v.mx,v.mz,v.volume,v.volume};
            z.awake=v.awake; opened=v.opened;
            z.signal_m=v.signal; z.distance_m=v.distance;
        } else {
            const auto &v=old.at(key).zones.at(i);
            z.volume=v.volume; z.velocity=v.velocity;
            z.evolved=v.evolved;
            z.awake=v.awake; opened=v.opened;
            z.signal_m=v.signal_m; z.distance_m=v.distance_m;
        }
        z.level=z.bed->storage.level(z.volume);
        z.opened=z.listed=false;
        if (opened) open(z);
        else if (z.volume>0 || z.bed->effective_m2>0 || z.bed->lake_m2>0) include(z);
    }
    audit=history;
    correction=sums;
    for (const auto &site:changed) {
        auto &b=blocks.at(TileKey::at(site.x,site.z));
        seed(b.zones.at(b.tile->zone_at(site.x,site.z)));
    }
}

void TiledMacroWater::Domain::distribute_works() {
    shares.clear();
    for (const auto &[id,s]:works->sources) {
        auto footprint=work_footprint(*cache.terrain().bed,s);
        std::map<Zone*,double> weights;
        for (const auto &p:footprint.sites) {
            const auto key=TileKey::at(p.x,p.z);
            load(key);
            auto &b=blocks.at(key);
            auto &z=b.zones.at(b.tile->zone_at(p.x,p.z));
            if (!z.fine) weights[&z]+=p.area;
        }
        for (auto &[z,a]:weights) {
            seed(*z);
            shares.push_back({z,&s,a/footprint.area});
        }
    }
    if (patch) {
        patch->works=works;
        patch->forcing=WaterWorkForcing(*works,patch->grid,patch->land);
        DamBedSampler(*cache.terrain().bed,*works).apply(*patch->solver,patch->natural_y);
    }
}

void TiledMacroWater::install(const WaterWorks &works) {
    auto &d=*domain_;
    if (works.revision || !works.sources.empty() || !works.dams.empty()) wake();
    auto next=std::make_shared<WaterWorks>(works);
    for (auto &[id,s]:next->sources) s.area_m2=work_footprint(*d.cache.terrain().bed,s).area;
    const size_t before=d.rebuilt;
    d.change_dams(*next);
    if (d.rebuilt!=before || d.works->bed_version!=next->bed_version) d.memory={};
    d.works=std::move(next);
    if (d.rebuilt!=before) {
        if (d.patch) d.bind();
        d.reconcile(fine()?fine()->audit().current_m3:0.0);
    }
    d.distribute_works();
}

size_t TiledMacroWater::rebuilt_tiles() const { return domain_->rebuilt; }
double TiledMacroWater::migration_error() const { return domain_->migration_error; }

void TiledMacroWater::catchup_macro(double seconds,const std::function<bool()> &cancel) {
    if (!(seconds>=0 && std::isfinite(seconds+audit().elapsed_s))) throw std::invalid_argument("invalid absence");
    if (fine()) sleep();
    const double end=audit().elapsed_s+seconds;
    while (audit().elapsed_s<end) {
        if (cancel && cancel()) throw std::runtime_error("macro catchup cancelled");
        const auto r=step(std::min(1.0,end-audit().elapsed_s));
        if (r.waiting_for_tiles) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

} // namespace swe
