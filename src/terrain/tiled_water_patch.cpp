#include <chrono>
#include <iomanip>
#include <sstream>
#include "tiled_macro_state.h"
#include "island_body_view.h"
#include "skyisle/island/hydro_input.hpp"

namespace swe {
using namespace tiled;

namespace {
std::set<TileKey> footprint(double west,double north) {
    if (std::fmod(west,cell_m) != 0.0 || std::fmod(north,cell_m) != 0.0)
        throw std::invalid_argument("SWE: fine window must align to 32 m");
    std::set<TileKey> keys;
    // 窗内格心及四条外侧条带。角点不参与 HLL 通量。
    for (int j = -1; j <= cells; ++j) for (int i = -1; i <= cells; ++i) {
        if ((i < 0 || i == cells) && (j < 0 || j == cells)) continue;
        keys.insert(TileKey::at(west+cell_m*(i+0.5),north+cell_m*(j+0.5)));
    }
    return keys;
}

int local_site(const TiledPatch &p,TileKey key,int k) {
    return p.index(key.west()+dx*(k%n+0.5),key.north()+dx*(k/n+0.5));
}
} // namespace

int TiledPatch::index(double x,double z) const {
    const double i = (x-grid.west_m)/dx, j = (z-grid.north_m)/dx;
    return i>=0 && i<n && j>=0 && j<n ? int(j)*n+int(i) : -1;
}

void TiledPatch::add(double x,double z,double flow) {
    const int k = index(x,z);
    sources.push_back({flow,{{k%n,k/n}}});
}

// A0 同一有效陆地面积，切到精细侧之后按相交面积分配到 2 m 单元。
void TiledPatch::map_supply(const MacroTerrain &terrain) {
    if (!terrain.hydro) return;
    const auto &input = *terrain.hydro;
    const auto &g = input.grid();
    const double west = solver->grid().west_m, north = solver->grid().north_m;
    for (size_t i = 0; i < input.cells().size(); ++i) {
        const auto &cell = input.cells()[i];
        const HydroFootprint footprint(g,cell.grid);
        const double x0=footprint.x-footprint.r-west,z0=footprint.z-footprint.r-north;
        const double x1=footprint.x+footprint.r-west,z1=footprint.z+footprint.r-north;
        if (x1 <= 0.0 || x0 >= span || z1 <= 0.0 || z0 >= span) continue;
        Source src,lake;
        const auto *local=terrain.overlay && terrain.overlay->cells.count(uint32_t(i)) ?
            &terrain.overlay->cells.at(uint32_t(i)):nullptr;
        double lake_area=0.;
        double covered = 0.0;
        for (int z = int(std::max(0.0,z0)/dx); z < n && z*dx < z1; ++z) {
            for (int x = int(std::max(0.0,x0)/dx); x < n && x*dx < x1; ++x) {
                if (!terrain.supply_tiles.empty() && !terrain.supply_tiles.count(
                        TileKey::at(west+dx*(x+0.5),north+dx*(z+0.5)))) continue;
                if (!solver->bed()[z*n+x].holds_water()) continue;
                const double area=footprint.area(west+dx*(x+.5),north+dx*(z+.5));
                if (area <= 0.0) continue;
                covered += area;
                if (local ? !local->at(west+dx*(x+.5),north+dx*(z+.5)).land : cell.lake_surface) {
                    lake_area+=area;
                    lake.cells.push_back({x,z,area});
                } else src.cells.push_back({x,z,area});
            }
        }
        if (covered == 0.0) continue;
        if (covered > cell.area_m2 * (1.0 + 1.e-10))
            throw std::domain_error("C2: inconsistent source cell area");
        supply_area += covered;
        if (!src.cells.empty()) {
            parts.push_back({i,covered-lake_area,false});
            sources.push_back(std::move(src));
        }
        if (!lake.cells.empty()) {
            parts.push_back({i,lake_area,true});
            sources.push_back(std::move(lake));
        }
    }
    if (supply_area > span*span + 1.e-6) throw std::domain_error("C2: overlapping supply cells");
    natural_count = sources.size();
}

MacroStep TiledMacroWater::prepare_window(double west,double north) {
    auto &d = *domain_;
    d.cache.poll();
    MacroStep result;
    for (auto key : footprint(west,north)) {
        d.cache.request(key,true);
        if (!d.cache.find(key)) result.missing.push_back(key);
    }
    if (!result.missing.empty()) {
        result.waiting_for_tiles = true;
        ++d.audit.waiting_steps;
    }
    return result;
}

void TiledMacroWater::Domain::seed(Zone &z) {
    z.compiled=false;
    z.awake = true;
    open(z);
}

void TiledMacroWater::Domain::reconcile(double fine) {
    double total = 0.0, error = 0.0;
    for (const auto *z : active) {
        if (z->fine && z->volume != 0.0) throw std::logic_error("SWE: overlapping ownership");
        accumulate_volume(total,error,z->volume);
    }
    const double current = total+fine;
    if (!std::isfinite(current) || std::abs(current-audit.current_m3) >= mass_tolerance*std::max(1.0,audit.current_m3))
        throw std::domain_error("SWE: non-conservative window transfer");
    audit.macro_current_m3 = total;
    audit.fine_current_m3 = fine;
    // 交接没有外部收支。已接管域的账不因重排求和顺序而改变。
}

// 逐细格按原生床面连通分区交回实际体积。临时坝只改变床高，不改变存水截面。
void TiledMacroWater::Domain::return_water(bool retain) {
    if (!patch) return;
    const auto &fine = *patch->solver;
    for (auto &[key,b] : blocks) {
        if (b.owned_by_fine.none()) continue;
        for (auto &z : b.zones) if (z.fine) {
            z.velocity = {};
            z.available = 0.0;
        }
        b.owned_by_fine.reset();
    }
    for (size_t k = 0; k < patch->sites.size(); ++k) {
        auto *z = patch->sites[k];
        if (!z) continue;
        const auto &s = fine.cells()[k];
        const double v = dx*dx*fine.sections()[k].stored_depth(s.h);
        return_column(z->volume,z->available,z->velocity,v,s);
    }
    for (auto *z : active) if (z->fine) {
        z->fine = false;
        z->evolved = true;
        z->level = z->bed->storage.level(z->volume);
        seed(*z);
        z->compiled=retain;
    }
    preserve(*patch,retain);
    interfaces.clear();
    lakes_dirty=true;
    reconcile(0.0);
}

void TiledMacroWater::sleep() {
    if (!domain_->patch) throw std::logic_error("SWE: no fine patch");
    wake();
    domain_->invalidate_time(false);
    domain_->release_guards();
    auto shafts=std::vector<DrainShaftState>{};
    for (auto &d:domain_->drains) shafts.push_back(d.geometry.state);
    // 生产离窗仅保留静态剖面矩，时间演化由 L0 节点和端口独占。
    domain_->return_water(domain_->event_clock);
    domain_->memory.remember(*domain_->patch);
    domain_->patch.reset();
    domain_->distribute_works();
    domain_->restore_drains(shafts);
}

void TiledMacroWater::activate(double west,double north) {
    auto &d=*domain_;
    // 在唤醒、换页和重建索引前读取离窗时刻的时间判据。几何误差只决定保留多少形貌。
    const auto state=fold_report().state;
    const bool settled=(state==sim::FoldState::Steady || state==sim::FoldState::Dormant ||
                        d.time_model.restored_steady) && d.patch && !d.patch->forced(d.audit.elapsed_s);
    wake();
    // 实岛从活跃窗和一圈共享面开始唤醒。外围未参与交换的分区仍按真实足迹接收 A0。
    d.invalidate_time(false);
    d.sparse = bool(d.cache.terrain().opening);
    for (auto k : footprint(west,north)) d.load(k);
    d.activate(west,north,settled);
    d.distribute_works();
    // 天然首载沿用 ZIB1 运行时标定断面。观察窗平移本身不是控制事件。
    if (d.event_clock && d.cache.terrain().opening && !d.patch->forced(d.audit.elapsed_s) &&
            d.patch->disturbed.none() && !d.needs_observation())
        d.compile_window();
}

void TiledMacroWater::Domain::activate(double west,double north,bool settled) {
    auto p = std::make_unique<TiledPatch>();
    p->grid = Grid{n,n,dx,west,north};
    const auto &terrain = cache.terrain();
    // 窗口总是整格接管。重叠的分区完整保留全部细格状态，绝不拆半个洼地。
    const auto separated=[&](const TiledPatch &old) {
        return std::max(std::abs(west-old.grid.west_m),std::abs(north-old.grid.north_m))>=span+cell_m;
    };
    for (size_t i=guards.size();i>0;--i)
        if (!separated(*guards[i-1])) release_guard(i-1);
    auto previous=std::move(interfaces);
    return_water(settled);
    p->sites.resize(n*n);
    const DamBedSampler overlay(*terrain.bed,*works);
    p->solver = std::make_unique<Solver>(p->grid,works->dams.empty()?*terrain.bed:overlay);
    assign_sites(*p);
    expand(*p);
    if (patch) {
        memory.remember(*patch);
        const bool protect=guards.size()<max_protected_windows && drains.empty() && !settled &&
            (patch->forced(audit.elapsed_s) || needs_detail(*patch));
        if (protect && separated(*patch)) {
            transfer.refused=true;
            guards.push_back(std::move(patch));
            auto &guard=guards.back();
            guard->solver->meters_.clear();
            guard->edges=std::move(previous);
            for (auto *z:guard->sites) if (z && !z->guarded) {
                z->guarded=guard.get();
                z->shape.reset();
                guard->owners.push_back(z);
            }
        } else if (protect) {
            // 相邻窗口共边时退一格，在两块 HLL 域之间保留一带真实 L0 库存。
            // 先补齐退让后外侧的两角页，不能把未加载页当作空边。
            auto g=patch->grid;
            const double sx=west-g.west_m,sz=north-g.north_m;
            if (std::max(std::abs(sx),std::abs(sz))==span) {
                if (std::abs(sx)==span) g.west_m-=std::copysign(cell_m,sx);
                else g.north_m-=std::copysign(cell_m,sz);
                const auto keys=footprint(g.west_m,g.north_m);
                const bool overlap=std::any_of(guards.begin(),guards.end(),[&](const auto &q) {
                    return std::max(std::abs(q->grid.west_m-g.west_m),std::abs(q->grid.north_m-g.north_m))<span+cell_m;
                });
                if (!overlap) for (auto key:keys) load(key);
                if (!overlap && !drains_dirty) {
                    TiledPatch shifted;
                    shifted.grid=g;
                    shifted.sites.resize(n*n);
                    shifted.solver=std::make_unique<Solver>(g,overlay);
                    assign_sites(shifted);
                    const auto main=transfer;
                    expand(shifted);
                    restore_guard(g,shifted.solver->cells());
                    transfer=main;
                    transfer.refused=true;
                }
            }
        }
    }
    p->natural_y.reserve(n*n);
    p->land.reserve(n*n);
    for (const auto &bed : p->solver->bed()) {
        const int k=int(p->natural_y.size());
        p->natural_y.push_back(works->dams.empty()?bed.bed_y:
            terrain.bed->sample_cell(west+(k%n+0.5)*dx,north+(k/n+0.5)*dx,dx).bed_y);
        p->land.push_back(bed.holds_water());
    }
    p->map_supply(terrain);
    patch = std::move(p);
    last_grid=patch->grid;
    bind(true);
    reconcile(patch->solver->audit().current_m3);
}

// 接管和归还共用同一张逐柱归属表，在可并行重建之前一次解析。
void TiledMacroWater::Domain::assign_sites(TiledPatch &p) {
    const double west=p.grid.west_m,north=p.grid.north_m;
    p.indices.resize(n*n);
    p.hot.reset();
    for (int j=0;j<cells;++j) for (int i=0;i<cells;++i) {
        const double x=west+cell_m*i,z=north+cell_m*j;
        auto &b=blocks.at(TileKey::at(x,z));
        const int *cached=memory.lookup(x,z);
        if (cached) p.hot.set(j*cells+i);
        for (int r=0;r<16;++r) for (int col=0;col<16;++col) {
            const int k=(j*16+r)*n+i*16+col;
            const int id=cached?cached[r*n+col]:b.tile->zone_at(x+dx*(col+.5),z+dx*(r+.5));
            p.indices[k]=id;
            p.sites[k]=id<0 ? nullptr : &b.zones.at(id);
        }
    }
}

// 列举现有共享面，按法向区分正负侧。无论同块还是跨块，一个面仅有一组寄存器。
void TiledMacroWater::Domain::bind(bool sites_ready) {
    auto &p = *patch;
    if (!sites_ready) assign_sites(p);
    const double west = p.grid.west_m, north = p.grid.north_m;
    lakes_dirty=true;
    p.level_checked=p.still=false;
    p.interior.clear();
    p.rims.clear();
    p.contacts.clear();
    p.neighbors.clear();
    interfaces.clear();
    for (int j = 0; j < cells; ++j) for (int i = 0; i < cells; ++i) {
        const double x = west+cell_m*i, z = north+cell_m*j;
        auto &b = blocks.at(TileKey::at(x,z));
        const auto &g = b.tile->grid();
        const int c = int((z-g.north_m)/cell_m)*cells + int((x-g.west_m)/cell_m);
        b.owned_by_fine.set(c);
        const auto range=b.tile->zone_range(c);
        for (int id=range.first;id<range.second;++id) {
            auto &q=b.zones[id];
            include(q);
            q.volume = q.next = 0.0;
            q.level = q.bed->storage.level(0.0);
            q.fine = true;
            q.shape.reset();
        }
    }
    bind_edges(p,interfaces,false);
}

void TiledMacroWater::Domain::bind_edges(TiledPatch &p,std::vector<TileInterface> &edges,bool retained) {
    const double west=p.grid.west_m,north=p.grid.north_m;
    const auto inside=[&](const Zone *z){return retained?z->guarded==&p:z->fine;};
    auto &edge = p.boundary;
    const DamBedSampler bed(*cache.terrain().bed,*works);
    auto border = [&](auto &ports,bool x,bool high) {
        ports.assign(n,{});
        for (int j=0; j<n; ++j) {
            const double outer = high ? span+dx/2 : -dx/2;
            const double px = west+(x ? outer : dx*(j+0.5));
            const double pz = north+(x ? dx*(j+0.5) : outer);
            auto &port = ports[j];
            port.bed = bed.sample_cell(px,pz,dx);
            port.section = Section::at(port.bed,px,pz,dx);
            port.active = !port.bed.holds_water(); // 真实岛缘。陆地仅从确实连通的条带开启。
        }
    };
    border(edge.west,true,false);
    border(edge.east,true,true);
    border(edge.north,false,false);
    border(edge.south,false,true);
    std::set<Zone *> unique;
    for (size_t i = 0; i < faces.size(); ++i) {
        auto &face = faces[i];
        if (!face.a || !face.b) {
            const auto *land = face.a ? face.a : face.b;
            if (!inside(land)) continue;
            const auto &bands = face.link->profile.bands();
            const bool x = face.link->along_x;
            for (size_t j = 0, end; j < bands.size(); j = end) {
                end = j+1;
                while (end < bands.size() && bands[end].a == bands[j].a && bands[end].b == bands[j].b) ++end;
                const int k = local_site(p,land->key,face.a ? bands[j].a : bands[j].b);
                const ExchangePort *port = nullptr;
                if (!face.a && (x ? k%n : k/n) == 0)
                    port = x ? &edge.west[k/n] : &edge.north[k%n];
                p.rims.push_back({i,j,end,face.a ? k : k-(x ? 1 : n),port,0.0});
            }
            continue;
        }
        const bool left = inside(face.a), right = inside(face.b);
        if (!left && !right) continue;
        const auto &e = *face.link;
        if (left && right) {
            int previous = -1;
            for (const auto &band : e.profile.bands()) if (band.a != previous) {
                p.interior.push_back({i,local_site(p,face.a->key,band.a)});
                previous = band.a;
            }
            continue;
        }
        auto *outer = left ? face.b : face.a;
        if (unique.insert(outer).second) {
            seed(*outer);
            p.neighbors.push_back(outer);
        }
        edges.push_back({face.a->key,face.b->key,{int(i),right}});
        const auto &bands = e.profile.bands();
        for (size_t j = 0, end; j < bands.size(); j = end) {
            end = j+1;
            while (end < bands.size() && bands[end].a == bands[j].a && bands[end].b == bands[j].b) ++end;
            const int k = left ? local_site(p,face.a->key,bands[j].a) : local_site(p,face.b->key,bands[j].b);
            auto &port = e.along_x ? (left ? edge.east : edge.west).at(k/n) :
                                    (left ? edge.south : edge.north).at(k%n);
            if (port.active || !port.bed.holds_water()) throw std::logic_error("SWE: mismatched fine edge");
            port.active = true;
            p.contacts.push_back({edges.size()-1,j,end,&port,outer,k,0.0});
        }
    }
}

bool TiledPatch::stationary(double dt,const std::vector<Face> &faces,
                            const std::vector<TileInterface> &interfaces) {
    if (!level_checked) {
        level_checked=true;
        plane=-std::numeric_limits<double>::infinity();
        double floor=std::numeric_limits<double>::infinity();
        still=true;
        for (int k=0;k<n*n;++k) {
            const auto &s=solver->cells()[k];
            const auto &bed=solver->bed()[k];
            if (!bed.holds_water()) continue;
            if (!s.h) {floor=std::min(floor,bed.bed_y);continue;}
            const double h=bed.bed_y+s.h;
            if (s.hu!=0 || s.hv!=0 || (std::isfinite(plane) && std::abs(plane-h)>1.e-12)) {
                still=false; break;
            }
            plane=h;
        }
        still=still && plane<=floor && solver->shafts_.empty();
        if (still) for (const auto &r:rims) {
            const auto &face=faces[r.face];
            const int k=r.site+(face.a?0:face.link->along_x?1:n);
            if (solver->cells()[k].h>0) {still=false;break;}
        }
        field={int(grid.west_m/cell_m),int(grid.north_m/cell_m),1.e-12,0};
    }
    if (!still) return false;
    // 仅查询四周实际相交的水力端口。干岸两侧均在槛下时不触发。
    for (const auto &c:contacts) {
        const auto &r=interfaces[c.iface].exchange;
        const auto &f=faces[r.link];
        const auto &profile=f.link->profile;
        const auto &z=*c.outer;
        const double eta=z.bed->storage.level(z.next).stage_m;
        for (auto j=c.begin;j<c.end;++j) {
            const auto &band=profile.bands()[j];
            const double h=profile.local(r.fine_on_positive_side,band,eta);
            if (std::max(h,plane)<=band.sill_m) continue;
            if (field.triggered(std::abs(h-plane)) || f.q!=0 || z.velocity.vx()!=0 || z.velocity.vz()!=0) {
                quiet_guard.update(1.,0);
                level_checked=still=false;
                return false;
            }
        }
    }
    quiet_guard.update(0,dt);
    return quiet_guard.can_refold();
}

void TiledPatch::plan_sources(SourcePlan &plan) {
    planned_hydro=planned_in=0.;
    double correction=0.;
    for (size_t i=0;i<parts.size();++i) {
        const auto &p=parts[i];
        const double v=plan.claim(uint32_t(p.index),p.lake?0.:p.area,p.lake?p.area:0.,owners.empty()?2:4);
        sources[i].flow_m3s=v/plan.dt;
        accumulate_volume(planned_hydro,correction,v);
    }
    for (size_t i=0;i<forcing.entries_.size();++i) {
        const auto &e=forcing.entries_[i];
        const double v=plan.works.at(e.id)*e.fraction;
        forcing.rates_[i].flow_m3s=v/plan.dt;
        if (v>0.) planned_in+=v;
    }
}

void TiledPatch::subcycle(double dt,JobPool &pool,std::vector<Face> &faces,
                          std::vector<TileInterface> &interfaces,std::vector<RimOutlet> &outlets,
                          MacroBudget &next,Totals &sums) {
    const auto before=solver->audit();
    releases.clear();
    for (const auto &r:rims) for (size_t j=r.first;j<r.end;++j)
        outlets[faces[r.face].outlet+j].flow_m3s=0.;
    const double supplied=planned_hydro;
    accumulate_volume(next.artificial_in_m3,sums.artificial,planned_in);
    accumulate_volume(artificial,roundoff,planned_in);
    for (size_t i = natural_count; i < sources.size(); ++i)
        if (sources[i].flow_m3s > 0.0) accumulate_volume(next.artificial_in_m3,sums.artificial,sources[i].flow_m3s*dt);
    const bool forcing_active=supplied!=0 || sources.size()!=natural_count ||
        (works && !works->sources.empty());
    if (!forcing_active && stationary(dt,faces,interfaces)) {
        for (auto &r:interfaces) {
            r.exchange.step_m3=0.;
            faces[r.exchange.link].q=0.;
        }
        for (const auto &i:interior) faces[i.face].q=0.;
        for (const auto &r:rims) faces[r.face].q=0.;
        std::fill(solver->discharges_.begin(),solver->discharges_.end(),Solver::Discharge{});
        next.fine_current_m3=before.current_m3;
        solver->audit_.elapsed_s+=dt;
        return;
    }
    if (forcing_active && still) {
        quiet_guard.update(1.,0.);
        level_checked=still=false;
    }
    for (auto *outer : neighbors) outer->available = outer->next;
    for (auto &f : interfaces) f.exchange.step_m3 = 0.0;
    for (const auto &inside : interior) faces[inside.face].trial = 0.0;
    for (auto &rim : rims) rim.volume = 0.0;
    std::vector<double> accepted(interfaces.size());
    std::vector<double> cross(interfaces.size());
    double remaining = dt;
    while (remaining > 0.0) {
        for (auto *z : neighbors) {
            // 供方限额用扣除本区间其他承诺后的可用量。压力只推进到本子步起点，
            // 不能让 L0 的上游入量提前一个整步出现在 L1，而对应的排量还没发生。
            const double stage_volume=z->available-(remaining/dt)*(z->next-z->volume);
            z->stage = stage_volume>0.?z->bed->storage.level(stage_volume).stage_m:z->bed->storage.floor();
            z->wet_area = 0.0;
        }
        std::fill(cross.begin(),cross.end(),0.);
        for (auto &c : contacts) {
            const auto &r=interfaces[c.iface].exchange;
            const auto &profile = faces[r.link].link->profile;
            auto &ghost = *c.port;
            auto &z = *c.outer;
            const double stage=profile.local(r.fine_on_positive_side,profile.bands()[c.begin],z.stage);
            ghost.head_m=stage;
            ghost.state={std::max(0.,ghost.head_m-ghost.bed.bed_y)};
            c.area = 0.0;
            for (size_t i = c.begin; i < c.end; ++i) {
                const auto &band = profile.bands()[i];
                c.area += band.width_m*std::max(0.0,stage-band.sill_m);
            }
            z.wet_area += c.area;
            cross[c.iface]+=c.area;
        }
        for (const auto &c : contacts) {
            const auto &r = interfaces[c.iface].exchange;
            const auto &f = faces[r.link];
            auto &ghost=c.port->state;
            if (c.area>0. && ghost.h>0.) {
                const double cap=2.*std::sqrt(gravity*ghost.h);
                const double raw=f.q/cross[c.iface];
                // 常规流速保留 Q/A，浅水极限平滑收敛到两倍重力波速。
                const double velocity=raw*cap/std::sqrt(std::hypot(raw*raw,cap*cap));
                const auto &motion=c.outer->velocity;
                const double normal=f.link->along_x?motion.vx():motion.vz();
                const double tangent=f.link->along_x?motion.vz():motion.vx();
                // 库区的入射特征取本期宏观水头。把已泄出的 Q/A 当入射速度会令长波反射增能。
                const double incoming=c.outer->bed->river || c.outer->basin>=0?normal:velocity;
                (f.link->along_x?ghost.hu:ghost.hv)=ghost.h*incoming;
                (f.link->along_x?ghost.hv:ghost.hu)=ghost.h*tangent;
            }
            const double mobile = c.outer->available-(r.fine_on_positive_side ? f.held_a : f.held_b);
            c.port->max_in_m3s = c.area > 0.0 && mobile > 0.0 ?
                (0.9*mobile/remaining)*(c.area/c.outer->wet_area) : 0.0;
        }
        const auto begin=std::chrono::steady_clock::now();
        const double sub=solver->step(remaining,sources,&boundary,&pool,
            [&](double)->const std::vector<Source>& {return forcing.rates_;});
        if (sub<remaining) last_cfl_s=sub;
        const double cost=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();
        substep_ms=std::max(cost,.9*substep_ms);
        for (auto &d:solver->shafts_) d.integrated_scale+=sub*.5*(d.first_scale+d.scale);
        if (gauge.edge>=0) {
            double q=0.;
            for (int j=gauge.begin;j<gauge.end;++j)
                q+=gauge.along_x ? solver->discharges()[j*n+gauge.edge].east :
                                    solver->discharges()[gauge.edge*n+j].south;
            gauge.volume_m3+=q*sub;
            if (std::abs(q)>std::abs(gauge.peak_m3s)) gauge.peak_m3s=q;
        }
        for (auto &rim : rims) {
            const double previous=rim.volume;
            if (rim.port) rim.volume += rim.port->rim_m3;
            else {
                const auto &f = faces[rim.face];
                const auto &q = solver->discharges()[rim.site];
                rim.volume += sub*(f.a ? 1 : -1)*(f.link->along_x ? q.east : q.south);
            }
            if (rim.volume>previous) {
                const auto &f=faces[rim.face];
                const auto &bands=f.link->profile.bands();
                const auto &o=outlets[f.outlet+rim.first];
                const auto &water=solver->cells()[index(o.x-o.nx,o.z-o.nz)];
                double width=0.;
                for (auto j=rim.first;j<rim.end;++j) width+=bands[j].width_m;
                releases.push_back({f.outlet+rim.first,width,water.h,water.h>0?water.hu/water.h:0.,
                    water.h>0?water.hv/water.h:0.,next.elapsed_s+(dt-remaining),sub,rim.volume-previous});
            }
        }
        for (const auto &i : interior) {
            const auto &q = solver->discharges()[i.site];
            auto &f = faces[i.face];
            f.trial += sub*(f.link->along_x ? q.east : q.south);
        }
        std::fill(accepted.begin(),accepted.end(),0.0);
        for (const auto &c : contacts) {
            const double v = c.port->volume_m3;
            c.outer->available -= v;
            auto &r = interfaces[c.iface].exchange;
            const bool x=faces[r.link].link->along_x;
            c.outer->mx-=x?c.port->normal_m4_s:c.port->tangent_m4_s;
            c.outer->mz-=x?c.port->tangent_m4_s:c.port->normal_m4_s;
            accepted[c.iface] += r.fine_on_positive_side ? v : -v;
            r.peak_fine_face_m3s = std::max(r.peak_fine_face_m3s,std::abs(v)/sub);
        }
        for (size_t i = 0; i < interfaces.size(); ++i) {
            auto &r = interfaces[i].exchange;
            const double v = accepted[i];
            r.step_m3 += v;
            r.peak_abs_m3s = std::max(r.peak_abs_m3s,std::abs(v)/sub);
            if (v > 0) r.positive_m3 += v;
            else r.negative_m3 -= v;
            const double into = r.fine_on_positive_side ? v : -v;
            if (into > 0) next.reflux_in_m3 += into;
            else next.reflux_out_m3 -= into;
        }
        // 只有多子步区间需要额外归约。发布的面流量与孔口、L0 一样是同一接受区间的均值。
        if (sub<dt) {
            if (remaining==dt) integrated.assign(n*n,{});
            const double weight=sub/dt;
            for (size_t k=0;k<integrated.size();++k) {
                const auto &face=solver->discharges_[k];
                integrated[k].east+=weight*face.east;
                integrated[k].south+=weight*face.south;
            }
            if (sub==remaining) integrated.swap(solver->discharges_);
        }
        if (remaining-sub == remaining) throw std::domain_error("SWE: no fine progress");
        remaining -= sub;
    }
    // available 仅用于预测。宏观接收端只消费一次 HLL 已接受的真实净体积。
    for (const auto &f : interfaces) {
        const auto &r = f.exchange;
        auto &face = faces[r.link];
        const double into = r.fine_on_positive_side ? r.step_m3 : -r.step_m3;
        (r.fine_on_positive_side ? face.a : face.b)->next -= into;
        face.q = r.step_m3/dt;
        accumulate_volume(next.reflux_net_m3,sums.reflux,into);
    }
    for (const auto &i : interior) faces[i.face].q = faces[i.face].trial/dt;
    // 细侧每个 2 m 面已合并亚格槽肩，出口按同面各条带宽度分摊，不再次求通量。
    for (const auto &rim:rims) faces[rim.face].q=0.;
    for (const auto &rim : rims) {
        auto &f = faces[rim.face];
        f.q+=(f.a?1.:-1.)*rim.volume/dt;
        const auto &bands = f.link->profile.bands();
        double width = 0.0;
        for (size_t j=rim.first; j<rim.end; ++j) width += bands[j].width_m;
        for (size_t j=rim.first; j<rim.end; ++j) {
            auto &o = outlets[f.outlet+j];
            const double volume = rim.volume*(bands[j].width_m/width);
            o.measured=true;
            o.volume_m3 += volume;
            o.flow_m3s = volume/dt;
        }
    }
    const auto &after = solver->audit();
    hydro += supplied;
    next.fine_current_m3 = after.current_m3;
    accumulate_volume(next.hydro_supply_m3,sums.hydro,supplied);
    accumulate_volume(next.pumped_m3,sums.pump,after.pumped_m3-before.pumped_m3);
    // 各子步离床量由 releases 交给在途库存。离岛由实际撞击结算。
    if (after.negative_depth_events || after.nan_inf_events || after.clamped_volume_m3 != 0.0 ||
            after.residual_m3() >= mass_tolerance*std::max(1.0,after.initial_m3+after.injected_m3+after.out_m3()+std::abs(after.exchange_m3)))
    {
        std::ostringstream detail;
        detail<<std::setprecision(17)<<"SWE: fine ledger failed west="<<grid.west_m<<" north="<<grid.north_m
              <<" guard="<<!owners.empty()<<" dt="<<dt<<" initial="<<after.initial_m3
              <<" prior="<<before.current_m3<<" prior_error="<<before.residual_m3()
              <<" stored="<<after.current_m3<<" sources="<<after.injected_m3
              <<" exchange="<<after.exchange_m3<<" out="<<after.out_m3()
              <<" error="<<after.residual_m3()<<" negative="<<after.negative_depth_events
              <<" clamped="<<after.clamped_volume_m3<<" nonfinite="<<after.nan_inf_events;
        throw std::domain_error(detail.str());
    }
}

void TiledMacroWater::watch_section(int edge,int begin,int end,bool along_x) {
    if (!domain_->patch || edge<0 || edge>=n-1 || begin<0 || begin>=end || end>n)
        throw std::invalid_argument("SWE: invalid section");
    domain_->patch->gauge={edge,begin,end,along_x};
}

TiledMacroWater::Gauge TiledMacroWater::section() const {
    return domain_->patch?domain_->patch->gauge:Gauge{};
}

const Solver *TiledMacroWater::fine() const {
    return domain_->patch ? domain_->patch->solver.get() : nullptr;
}

const std::vector<double> &TiledMacroWater::natural_bed() const { return domain_->patch->natural_y; }

double TiledMacroWater::fine_supply_area() const { return domain_->patch ? domain_->patch->supply_area : 0.0; }
double TiledMacroWater::fine_hydro_supply() const { return domain_->patch ? domain_->patch->hydro : 0.0; }
double TiledMacroWater::fine_artificial_in() const { return domain_->patch ? domain_->patch->artificial : 0.0; }

double TiledMacroWater::seam_difference() const {
    if (!fine()) return 0.0;
    double maximum = 0.0;
    for (auto &c : domain_->patch->contacts) {
        const auto &f = *fine();
        const double h = f.cells()[c.inside].h;
        const auto &r=domain_->interfaces[c.iface].exchange;
        const auto &profile=domain_->faces[r.link].link->profile;
        const double stage=profile.local(r.fine_on_positive_side,profile.bands()[c.begin],c.outer->level.stage_m);
        if (h <= 0.0 || stage<=c.port->bed.bed_y) continue;
        maximum = std::max(maximum,std::abs(f.bed()[c.inside].bed_y+h-stage));
    }
    return maximum;
}

} // namespace swe
