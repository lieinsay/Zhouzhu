#include "tiled_macro_state.h"
#include "island_bed_sampler.h"
#include "macro_terrain_edits.h"
#include "swe_parallel.h"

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
    if (a.resistance()!=b.resistance() || left.size()!=right.size()) return false;
    for (size_t i=0;i<left.size();++i) {
        const auto p=left[i],q=right[i];
        if (p.a!=q.a || p.b!=q.b || p.width_m!=q.width_m || p.sill_m!=q.sill_m ||
                p.step_m!=q.step_m || p.n_squared!=q.n_squared) return false;
    }
    return true;
}

struct LostColumn {
    double x,z,bed,volume,vx,vz;
};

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
std::vector<Transfer> migrate(const Block &old,const MacroTile &next,const DamBedSampler &bed,double &error,
                              std::vector<LostColumn> *lost=nullptr) {
    std::vector<std::map<int,double>> weights(old.zones.size());
    const auto &g=next.grid();
    for (int j=0;j<n;++j) for (int i=0;i<n;++i) {
        const double x=g.west_m+dx*(i+0.5),z=g.north_m+dx*(j+0.5);
        const int k=old.tile->zone_at(x,z);
        if (k<0) continue;
        auto &from=old.zones[k];
        if (from.fine) continue; // 同一批精细水柱仍在 Solver 中，bind 重指向所有者。
        const int to=next.zone_at(x,z);
        if (to<0 && !lost) throw std::logic_error("SWE: dam removed land");
        double &weight=weights[k][to<0?-1-j*n-i:to];
        if (from.volume==0) continue;
        const auto b=bed.sample_cell(x,z,dx);
        const double h=from.guarded ? from.guarded->solver->cells().at(from.guarded->index(x,z)).h :
            from.shape ? from.shape->at(ZoneDatum::index(j*n+i),from.volume,from.velocity.vx(),from.velocity.vz()).h :
            std::max(0.,from.bed->stage(from.level.stage_m,j*n+i)-b.bed_y);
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
        auto give=[&](int index,double amount) {
            if (index<0) {
                const int site=-1-index;
                const double x=g.west_m+dx*(site%n+.5),z=g.north_m+dx*(site/n+.5);
                const auto q=from.guarded?from.guarded->solver->cells().at(from.guarded->index(x,z)):
                    from.shape?from.shape->at(ZoneDatum::index(site),from.volume,from.velocity.vx(),from.velocity.vz()):State{};
                if (amount>0) lost->push_back({x,z,bed.sample_cell(x,z,dx).bed_y,amount,
                    q.h>0?q.hu/q.h:from.velocity.vx(),q.h>0?q.hv/q.h:from.velocity.vz()});
            }
            else result[index].add(from,amount);
        };
        double sent=0.0, correction=0.0;
        for (auto it=parts.begin();it!=parts.end();++it) if (it!=largest) {
            const double take=total>0 ? from.volume*(it->second/total) : 0.0;
            give(it->first,take);
            accumulate_volume(sent,correction,take);
        }
        const double remaining=from.volume-sent;
        if (!(remaining>=0.0 && std::isfinite(remaining))) throw std::domain_error("SWE: bad dam transfer");
        give(largest->first,remaining);
        error=std::max(error,std::abs((sent+remaining)-from.volume));
    }
    return result;
}
} // namespace

void TiledMacroWater::Domain::reset_links(const std::vector<TileKey> &keys) {
    flight_bed.clear();
    clear_shapes();
    guards.clear();
    lakes.clear();
    lakes_dirty=true;
    faces.clear();
    bank_faces.clear();
    blocks.clear();
    seams.clear();
    active.clear();
    watched.clear();
    wet_faces.clear();
    shares.clear();
    if (patch) patch->level_checked=patch->still=false;
    order.clear();
    outlets.clear();
    shaft_tiles.clear();
    drains.clear();
    drains_dirty=false;
    interfaces.clear();
    audit={};
    correction={};
    for (auto k:keys) load(k);
}

void TiledMacroWater::Domain::change_dams(const WaterWorks &next,ProtectedWater &retained) {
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
    if (patch) for (const auto &site:changed) patch->disturb(site.x,site.z);
    // 水工版本全局递增，只撤回实际触及坝床的保护区。其余在新面图上按坐标重接。
    for (size_t i=guards.size();i>0;--i) {
        const auto &p=*guards[i-1];
        if (std::any_of(changed.begin(),changed.end(),[&](const auto &s){return p.index(s.x,s.z)>=0;}))
            release_guard(i-1);
    }
    for (const auto &p:guards) retained.emplace_back(p->grid,p->solver->cells());
    const DamBedSampler previous(*base.bed,*works);
    WaterWorks overlay=next;
    overlay.bed_version=base.bed->terrain_version(); // 同一原生地形版本，水工版本独立管理
    auto terrain=base;
    terrain.bed=std::make_shared<DamBedSampler>(*base.bed,overlay);
    if (base.initial_depth) terrain.initial_depth=[&base](double x,double z,const DynamicBedSample &) {
        return base.initial_depth(x,z,base.bed->sample_cell(x,z,dx));
    };
    if (base.initial_column) terrain.initial_column=[&base](double x,double z,const DynamicBedSample &,double *ref) {
        return base.initial_column(x,z,base.bed->sample_cell(x,z,dx),ref);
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
    shaped.clear(); // 旧页仍拥有未受坝体触及的实柱剖面，重接时按新地址登记
    auto retained_drains=std::move(drains);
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
            z.compiled=v.compiled;
            z.shape=v.shape;
            if (z.shape) list_shape(z);
            z.awake=v.awake; opened=v.opened;
            z.signal_m=v.signal_m; z.distance_m=v.distance_m;
        }
        z.level=z.bed->storage.level(z.volume);
        z.opened=z.listed=false;
        if (opened) open(z);
        else if (z.volume>0 || z.bed->receives()) include(z);
    }
    for (auto &dr:retained_drains) {
        dr.bands.clear();
        dr.fine=-1;
    }
    drains=std::move(retained_drains);
    audit=history;
    for (const auto &entry:old_rim) audit.retired_rim_m3+=entry.second.volume_m3;
    correction=sums;
    for (const auto &site:changed) {
        auto &b=blocks.at(TileKey::at(site.x,site.z));
        seed(b.zones.at(b.tile->zone_at(site.x,site.z)));
    }
}

// 在独立候选域准备地形。旧域和发布帧仍可读；任何建表、交接或水工校验失败都不替换它。
std::unique_ptr<TiledMacroWater> TiledMacroWater::with_bed(MacroTerrain terrain,
                                                          const std::set<TileKey> &changed) const {
    const auto &old=*domain_;
    if (!old.patch) throw std::logic_error("SWE: missing active window");
    terrain.recalculate();
    auto result=std::make_unique<TiledMacroWater>(terrain,old.pool,old.cache.stats().budget_bytes,old.horizon);
    auto &d=*result->domain_;
    d.sparse=old.sparse;
    d.event_clock=old.event_clock;
    d.flight=old.flight;
    d.wind=old.wind;
    if (terrain.hydro) {
        const auto &id=terrain.hydro->identity();
        d.columns=old.columns;
        d.columns.replace(*terrain.hydro,id.start_day*terrain.hydro->day_seconds+id.start_seconds+old.audit.elapsed_s,
                          old.cache.terrain().overlay.get(),terrain.overlay.get());
    }
    d.rebuilt=old.rebuilt;
    d.last_grid=old.last_grid;
    d.wakes=old.wakes+old.dormant;
    auto works=std::make_shared<WaterWorks>(*old.works);
    ++works->bed_version;
    ++works->revision;
    for (auto &[id,source]:works->sources) source.area_m2=work_footprint(*terrain.bed,source).area;
    for (const auto &[id,dam]:works->dams) work_footprint(*terrain.bed,dam);
    d.works=works;
    const DamBedSampler previous(*old.cache.terrain().bed,*old.works);
    auto overlay=*works;
    overlay.bed_version=terrain.bed->terrain_version();
    auto with_dams=terrain;
    if (!works->dams.empty()) with_dams.bed=std::make_shared<DamBedSampler>(*terrain.bed,overlay);
    std::map<TileKey,std::vector<Transfer>> moved;
    std::vector<LostColumn> lost;
    for (const auto &key:old.order) {
        const auto &block=old.blocks.at(key);
        std::shared_ptr<MacroTile> tile;
        // 同一控格可覆盖两页。即使几何切口在邻页，另一半的供水归属也要换版。
        if (changed.count(key) || old.column_tiles.count(key) || d.column_tiles.count(key)) {
            tile=std::make_shared<MacroTile>(with_dams,Grid{16,16,32.,key.west(),key.north()},nullptr,&d.pool);
            moved[key]=migrate(block,*tile,previous,d.migration_error,&lost);
            ++d.rebuilt;
        } else {
            // 已证明不触及块或其共享面。复用水力曲线和区划，旧发布帧的版本不可原地改写。
            tile=std::make_shared<MacroTile>(*block.tile);
            tile->version_=overlay.bed_version;
        }
        d.cache.adopt(key,tile);
    }
    d.reset_links(old.order);
    d.active.clear();
    d.watched.clear();
    std::map<FaceId,const Face *> flow;
    for (const auto &f:old.faces) if (f.q!=0) flow.emplace(face_id(f),&f);
    for (auto &f:d.faces) {
        f.listed=false;
        f.q=0.; // 拓扑重建不重放天然初场。仅恢复两侧断面完全相同的接受通量。
        auto it=flow.find(face_id(f));
        if (it!=flow.end() && same_face(it->second->link->profile,f.link->profile)) f.q=it->second->q;
    }
    const double initial=d.audit.initial_m3;
    d.audit=old.audit;
    d.conduits.inherit(old.conduits.state);
    d.audit.conduit=d.conduits.state.audit();
    d.audit.initial_bed_delta_m3=old.audit.initial_m3-initial;
    d.correction=old.correction;
    std::map<std::tuple<double,double,int,int>,RimOutlet> history;
    for (const auto &o:old.outlets) {
        auto &r=history[{o.x,o.z,o.nx,o.nz}];
        r.volume_m3+=o.volume_m3;
        r.flow_m3s+=o.flow_m3s;
    }
    for (auto &o:d.outlets) {
        auto it=history.find({o.x,o.z,o.nx,o.nz});
        if (it==history.end()) continue;
        o.volume_m3=it->second.volume_m3;
        o.flow_m3s=it->second.flow_m3s;
        history.erase(it);
    }
    for (auto &entry:history) d.audit.retired_rim_m3+=entry.second.volume_m3;
    for (auto &[key,b]:d.blocks) for (size_t i=0;i<b.zones.size();++i) {
        auto &z=b.zones[i];
        bool opened;
        if (auto it=moved.find(key);it!=moved.end()) {
            const auto &v=it->second[i];
            z.volume=v.volume;
            z.velocity={v.mx,v.mz,v.volume,v.volume};
            z.signal_m=v.signal; z.distance_m=v.distance;
            z.evolved=true; z.awake=true; opened=true;
        } else {
            const auto &v=old.blocks.at(key).zones[i];
            z.volume=v.volume; z.velocity=v.velocity;
            z.signal_m=v.signal_m; z.distance_m=v.distance_m;
            z.evolved=v.evolved; z.awake=v.awake; opened=v.opened;
            z.compiled=v.compiled;
            z.shape=v.shape;
            if (z.shape) d.list_shape(z);
        }
        z.listed=z.opened=false;
        z.level=z.bed->storage.level(z.volume);
        if (opened) d.open(z);
        else if (z.volume>0 || z.bed->receives()) d.include(z);
    }
    // 同一精细窗口逐格交接 h、hu、hv，绝不先汇总再按新水位铺平。
    d.patch=std::make_unique<TiledPatch>();
    auto &p=*d.patch;
    p.grid=old.patch->grid;
    p.disturbed=old.patch->disturbed;
    d.invalidate_time();
    const auto &cells=old.patch->solver->cells();
    const auto *prior=dynamic_cast<const IslandBedSampler *>(old.cache.terrain().bed.get());
    const auto *next=dynamic_cast<const IslandBedSampler *>(terrain.bed.get());
    if (!prior || !next || &prior->body()!=&next->body()) throw std::logic_error("SWE: unrelated island edits");
    p.solver=std::make_unique<Solver>(*old.patch->solver);
    p.natural_y=old.patch->natural_y;
    p.land=old.patch->land;
    auto &solver=*p.solver;
    parallel_ranges(&d.pool,int(cells.size()),[&](int begin,int end) {
        for (int k=begin;k<end;++k) {
            const double x=p.grid.west_m+dx*(k%n+.5),z=p.grid.north_m+dx*(k/n+.5);
            const auto *a=prior->edits()?prior->edits()->at(x,z):nullptr;
            const auto *b=next->edits()?next->edits()->at(x,z):nullptr;
            if (a==b || (a && b && *a==*b)) continue;
            auto &bed=solver.bed_[k];
            bed=next->sample_cell(x,z,dx);
            solver.sections_[k]=Section::at(bed,x,z,dx);
            p.natural_y[k]=bed.bed_y;
            p.land[k]=bed.holds_water();
            auto &q=solver.cells_[k];
            if (!p.land[k]) q={};
            else if (q.h>0.) {
                const double stored=old.patch->solver->sections_[k].stored_depth(q.h);
                const double h=solver.sections_[k].depth(stored);
                q={h,q.hu*(h/q.h),q.hv*(h/q.h)};
            }
        }
    });
    p.sites.resize(cells.size());
    double fine=0.,roundoff=0.;
    for (size_t i=0;i<cells.size();++i) {
        if (p.land[i]!=old.patch->land[i] || p.natural_y[i]!=old.patch->natural_y[i])
            p.disturbed.set(TiledPatch::partition(int(i)));
        const auto &q=cells[i];
        const double v=old.patch->solver->sections_[i].stored_depth(q.h)*dx*dx;
        if (p.land[i]) accumulate_volume(fine,roundoff,v);
        else if (v>0) lost.push_back({p.grid.west_m+dx*(i%n+.5),p.grid.north_m+dx*(i/n+.5),
            old.patch->solver->bed_[i].bed_y,v,q.hu/q.h,q.hv/q.h});
    }
    // 封孔时，尚未穿过孔底的柱塞重新获得支撑。沿原孔的实际湿足迹
    // 反解共同自由面，不能把整根库存当成下一帧打回孔心单格的射流。
    // 已经发射出去的时段仍在 flight.packets 中沿自己的时钟传播。
    for (auto &stock:d.flight.columns) {
        const auto drain=std::find_if(old.drains.begin(),old.drains.end(),[&](const auto &entry) {
            return entry.geometry.state.id==stock.source.id;
        });
        if (drain==old.drains.end()) continue;
        const auto &holes=drain->geometry.holes;
        struct Support {int site; Zone *outer; double bed;};
        std::vector<Support> support;
        for (auto [i,j]:holes) {
            const double x=(i+.5)*dx,z=(j+.5)*dx;
            const int k=p.index(x,z);
            if (k>=0) {
                if (p.land[k]) support.push_back({k,nullptr,solver.bed_[k].bed_y});
            } else {
                auto &b=d.blocks.at(TileKey::at(x,z));
                const int zone=b.tile->zone_at(x,z);
                if (zone>=0) support.push_back({-1,&b.zones[zone],terrain.bed->sample_cell(x,z,dx).bed_y});
            }
        }
        if (support.empty()) continue;
        const double fraction=double(support.size())/holes.size();
        const double amount=stock.water.split(stock.water.volume_m3*fraction).volume_m3;
        stock.area*=1.-fraction;
        stock.original=std::min(stock.original*(1.-fraction),stock.water.volume_m3);
        std::sort(support.begin(),support.end(),[](auto a,auto b){return a.bed<b.bed;});
        double head=support.front().bed+amount/(dx*dx);
        size_t wet=1;
        while (wet<support.size() && support[wet].bed<head) {
            head+=(support[wet].bed-head)/(wet+1);
            ++wet;
        }
        double left=amount;
        for (size_t j=wet;j>0;--j) {
            const auto &cell=support[j-1];
            const double v=j==1?left:std::min(left,dx*dx*(head-cell.bed));
            left-=v;
            const auto &u=stock.source.velocity;
            if (auto *z=cell.outer) {
                const double prior=z->volume;
                z->volume+=v;
                z->velocity={prior*z->velocity.vx()+v*u.x,prior*z->velocity.vz()+v*u.z,z->volume,z->volume};
                z->level=z->bed->storage.level(z->volume);
                d.seed(*z);
            } else {
                const double h=solver.sections_[cell.site].depth(v/(dx*dx));
                solver.cells_[cell.site]={h,h*u.x,h*u.z};
                accumulate_volume(fine,roundoff,v);
            }
        }
        d.audit.landed_m3+=amount;
        d.audit.current_m3+=amount;
    }
    auto &columns=d.flight.columns;
    columns.erase(std::remove_if(columns.begin(),columns.end(),[](const auto &c){return !c.water.volume_m3;}),columns.end());
    solver.audit_={};
    solver.build_shafts();
    solver.audit_.initial_m3=solver.audit_.current_m3=fine;
    std::fill(solver.discharges_.begin(),solver.discharges_.end(),Solver::Discharge{});
    p.map_supply(terrain);
    d.bind();
    for (const auto &protected_patch:old.guards) {
        const auto &g=protected_patch->grid;
        const bool affected=std::any_of(changed.begin(),changed.end(),[&](TileKey key){
            return key.west()<g.west_m+span && key.west()+span>g.west_m &&
                key.north()<g.north_m+span && key.north()+span>g.north_m;
        });
        if (!affected && d.shaft_tiles.empty()) d.restore_guard(g,protected_patch->solver->cells());
    }
    d.distribute_works();
    for (auto &dr:d.drains) for (auto &before:old.drains) {
        auto &s=dr.geometry.state;
        const auto &last=before.geometry.state;
        if (s.id==last.id) {
            s.circulation=last.circulation;
            s.back_pressure_pa=last.back_pressure_pa;
            s.ventilated=last.ventilated;
        }
    }
    // 原柱按孔的世界键交接。临岸孔和封闭孔共享控制体，失撑柱只交给所属孔一次。
    double moved_volume=0.,lost_error=0.;
    for (auto &c:lost) {
        const DrainShaft::Cell cell{int(std::floor(c.x/dx)),int(std::floor(c.z/dx))};
        const auto group=std::find_if(d.drains.begin(),d.drains.end(),[&](const auto &dr){
            const auto &holes=dr.geometry.holes;
            return std::find(holes.begin(),holes.end(),cell)!=holes.end();
        });
        if (group==d.drains.end()) throw std::domain_error("SWE: unsupported column without drain owner");
        const auto &shaft=group->geometry.state;
        const auto id=shaft.id;
        auto &stocks=d.flight.columns;
        auto it=std::find_if(stocks.begin(),stocks.end(),[&](auto &s){return s.source.id==id;});
        if (it==stocks.end()) {
            FlightSource from{id,{shaft.x,c.bed,shaft.z},{},group->geometry.open_width_m,.05,0.,true};
            stocks.push_back({from});
            it=stocks.end()-1;
        }
        auto &a=*it;
        const double prior_v=a.water.volume_m3;
        a.water.merge(sim::WaterParcel::from_volume(c.volume));
        a.area+=dx*dx;
        a.original+=c.volume;
        a.source.velocity=(a.source.velocity*prior_v+FlightVector{c.vx,0,c.vz}*c.volume)*(1./a.water.volume_m3);
        accumulate_volume(moved_volume,lost_error,c.volume);
    }
    for (auto &dr:d.drains) {
        auto &s=dr.geometry.state;
        for (const auto &c:d.flight.columns) if (c.source.id==s.id) s.stock_m3=c.water.volume_m3;
        if (dr.fine>=0) d.patch->solver->shafts_[dr.fine].state=s;
    }
    d.audit.dislodged_m3+=moved_volume;
    d.audit.flight_m3=d.flight.volume();
    d.audit.current_m3-=moved_volume;
    d.reconcile(p.solver->audit().current_m3);
    d.audit.current_m3=d.audit.fine_current_m3+d.audit.macro_current_m3;
    return result;
}

void TiledMacroWater::Domain::distribute_works() {
    shares.clear();
    if (patch) patch->level_checked=patch->still=false;
    for (const auto &[id,s]:works->sources) {
        auto footprint=work_footprint(*cache.terrain().bed,s);
        std::map<Zone*,double> weights;
        for (const auto &p:footprint.sites) {
            const auto key=TileKey::at(p.x,p.z);
            load(key);
            auto &b=blocks.at(key);
            auto &z=b.zones.at(b.tile->zone_at(p.x,p.z));
            if (!z.detailed()) weights[&z]+=p.area;
        }
        for (auto &[z,a]:weights) {
            seed(*z);
            shares.push_back({z,id,a/footprint.area});
        }
    }
    for (auto &p:guards) {
        p->works=works;
        p->forcing=WaterWorkForcing(*works,p->grid,p->land);
    }
    if (patch) {
        patch->works=works;
        patch->forcing=WaterWorkForcing(*works,patch->grid,patch->land);
        DamBedSampler(*cache.terrain().bed,*works).apply(*patch->solver,patch->natural_y);
    }
    if (!shaft_tiles.empty() || !drains.empty()) rebuild_drains();
}

void TiledMacroWater::install(const WaterWorks &works) {
    auto &d=*domain_;
    const bool changed=works.revision!=d.works->revision || works.bed_version!=d.works->bed_version ||
        works.sources.size()!=d.works->sources.size() || works.dams.size()!=d.works->dams.size();
    if (changed) {
        if (d.patch) for (const auto *table:{d.works.get(),&works})
            for (const auto &[id,source]:table->sources)
                for (const auto &site:work_footprint(*d.cache.terrain().bed,source).sites)
                    d.patch->disturb(site.x,site.z);
        wake();
        d.invalidate_time();
    }
    auto next=std::make_shared<WaterWorks>(works);
    for (auto &[id,s]:next->sources) s.area_m2=work_footprint(*d.cache.terrain().bed,s).area;
    const size_t before=d.rebuilt;
    Domain::ProtectedWater retained;
    d.change_dams(*next,retained);
    if (d.rebuilt!=before || d.works->bed_version!=next->bed_version) d.memory={};
    d.works=std::move(next);
    if (d.rebuilt!=before) {
        if (d.patch) d.bind();
        for (auto &[g,water]:retained) d.restore_guard(g,water);
        d.reconcile(fine()?fine()->audit().current_m3:0.0);
    }
    d.distribute_works();
    if (changed && d.event_clock && d.patch && d.cache.terrain().opening && d.patch->disturbed.none() &&
            !d.patch->forced(d.audit.elapsed_s)) d.compile_window();
}

size_t TiledMacroWater::rebuilt_tiles() const { return domain_->rebuilt; }
double TiledMacroWater::migration_error() const { return domain_->migration_error; }

void TiledMacroWater::catchup_macro(double seconds,const std::function<bool()> &cancel) {
    if (!(seconds>=0 && std::isfinite(seconds+audit().elapsed_s))) throw std::invalid_argument("invalid absence");
    const auto begin=std::chrono::steady_clock::now();
    if (fine()) sleep();
    const double end=audit().elapsed_s+seconds;
    while (audit().elapsed_s<end) {
        if (cancel && cancel()) throw std::runtime_error("macro catchup cancelled");
        const auto r=advance_time(end-audit().elapsed_s,true);
        if (r.dt>0) ++domain_->audit.catchup_jumps;
        if (r.waiting_for_tiles) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    domain_->audit.catchup_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();
}

} // namespace swe
