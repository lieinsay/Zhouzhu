#include "tiled_macro_state.h"
#include "macro_flow.h"
#include "skyisle/island/hydro_input.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>

namespace swe {
using namespace tiled;

double MacroBudget::residual_m3() const {
    return std::abs((initial_m3+hydro_supply_m3+artificial_in_m3+conduit.initial_m3)-
        (pumped_m3+rim_outflow_m3+current_m3+terrain_removed_m3+conduit.current_m3+conduit.removed_m3));
}

void TiledMacroWater::Domain::connect(Block &left,Block &right,const std::vector<HydraulicLink> &links) {
    for (const auto &e : links) {
        Face f{&e,e.a < 0 ? nullptr : &left.zones[e.a],e.b < 0 ? nullptr : &right.zones[e.b]};
        if (f.a) f.held_a = f.a->bed->storage.volume(e.profile.sill());
        if (f.b) f.held_b = f.b->bed->storage.volume(e.profile.sill());
        if (!f.a || !f.b) {
            const auto &grid = left.tile->grid();
            f.outlet = outlets.size();
            for (const auto &band : e.profile.bands()) {
                const int k = f.a ? band.a : band.b;
                const double sign = f.a ? 0.5 : -0.5;
                const double x = grid.west_m+(k%n+0.5+(e.along_x ? sign : 0))*dx;
                const double z = grid.north_m+(k/n+0.5+(e.along_x ? 0 : sign))*dx;
                const int8_t normal=f.a ? 1 : -1;
                outlets.push_back({x,z,band.sill_m,0.,0.,int8_t(e.along_x ? normal : 0),int8_t(e.along_x ? 0 : normal)});
            }
        }
        const auto index = faces.size();
        faces.push_back(f);
        for (auto *z : {f.a,f.b}) if (z) {
            z->incident.push_back(index);
            if (z->opened) watch(index);
        }
    }
}

void TiledMacroWater::Domain::load(TileKey key) {
    if (blocks.count(key)) return;
    const MacroTile &tile = cache.load(key);
    auto &block = blocks.try_emplace(key,tile).first->second;
    order.push_back(key);
    conduits.visit(key);
    audit.conduit=conduits.state.audit();
    for (auto &z : block.zones) {
        z.key = key;
        z.awake = !sparse;
        if (z.volume > 0.0 && z.awake) open(z);
        else if (z.volume > 0.0) include(z);
        else if (z.bed->receives()) include(z);
    }
    connect(block,block,tile.links());
    for (Side s : sides) {
        const auto other = neighbor(key,s);
        auto it = blocks.find(other);
        if (it == blocks.end()) continue;
        const bool x = s == Side::east || s == Side::west;
        const bool first = s == Side::east || s == Side::south;
        auto &l = first ? block : it->second;
        auto &r = first ? it->second : block;
        auto &links = seams[{first ? key : other,x}];
        links = l.tile->stitch(*r.tile,x);
        connect(l,r,links);
    }
    accumulate_volume(audit.initial_m3,correction.initial,tile.initial_m3());
    audit.loaded_initial_m3 = audit.initial_m3;
    accumulate_volume(audit.current_m3,correction.current,tile.initial_m3());
    audit.macro_current_m3 += tile.initial_m3();
}

// 一步只在已知所有可能出流的陆地共享面均有对侧所有者后才可接受。
// 等待期间不扣库存、不吃掉脉冲时间。预取成功本身不激活一个求解区。
MacroStep TiledMacroWater::Domain::prepare(const std::vector<WaterPoint> &points,
                                           const std::vector<WaterRegion> &regions) {
    cache.poll();
    // 改地控格的 2 m 足迹可能跨页。所有接收方均就绪后才推进该列一次。
    std::set<TileKey> required;
    for (auto k:column_tiles) if (!blocks.count(k)) required.insert(k);
    for (const auto &p : points) {
        if (!std::isfinite(p.flow_m3s)) throw std::invalid_argument("SWE: invalid source");
        required.insert(TileKey::at(p.x,p.z));
    }
    for (const auto &r : regions) {
        if (!(r.east > r.west && r.south > r.north && std::isfinite(r.flow_m3s)))
            throw std::invalid_argument("SWE: invalid source region");
        const auto first = TileKey::at(r.west,r.north);
        auto last = TileKey::at(r.east,r.south);
        if (last.west() == r.east) --last.tx;
        if (last.north() == r.south) --last.tz;
        for (int z = first.tz; z <= last.tz; ++z)
            for (int x = first.tx; x <= last.tx; ++x) required.insert({x,z});
    }
    MacroStep result;
    for (;;) {
        // 新接管页本身可能命中另一条管道。缺任何一端时不推进、不扣库存。
        for (auto k:conduits.required()) if (!blocks.count(k)) required.insert(k);
        for (const auto &[key,b] : blocks) for (const auto &f : b.tile->fronts()) {
            const auto &zone = b.zones[f.zone];
            if (zone.awake && !zone.fine && zone.volume > 0.0 && zone.level.stage_m > f.sill_m) {
                const auto other = neighbor(key,f.side);
                if (!blocks.count(other)) required.insert(other);
            }
        }
        for (auto k : required) {
            if (blocks.count(k)) continue;
            cache.request(k,true);
            if (!cache.find(k)) result.missing.push_back(k);
        }
        if (!result.missing.empty()) break;
        // 同一批缺块全部到齐后按全局键序拼接，浮点累加顺序不依赖工作线程完成时间。
        const auto count = blocks.size();
        for (auto k : required) load(k);
        if (blocks.size() == count) break;
        required.clear(); // 新块的天然库存可能刚好也压在另一条陆地边上
    }
    result.waiting_for_tiles = !result.missing.empty();
    if (result.waiting_for_tiles) ++audit.waiting_steps;
    return result;
}

void TiledMacroWater::Domain::sources(const std::vector<WaterPoint> &points,
                                      const std::vector<WaterRegion> &regions) {
    for (auto *zone : active) {
        auto &z = *zone;
        z.stiffness = z.demand = z.supply = z.pump = 0.0;
        z.next = z.volume;
    }
    if (patch) patch->sources.resize(patch->natural_count);
    auto add = [&](Zone &z,double q) {
        if (!z.awake) seed(z);
        include(z);
        if (q > 0.0) z.supply += q;
        else z.pump -= q;
    };
    for (const auto &p : points) {
        auto &b = blocks.at(TileKey::at(p.x,p.z));
        const int index = b.tile->zone_at(p.x,p.z);
        if (index < 0) throw std::invalid_argument("SWE: source outside land");
        if (b.zones[index].fine) patch->add(p.x,p.z,p.flow_m3s);
        else add(b.zones[index],p.flow_m3s);
    }
    for (const auto &r : regions) {
        std::map<Zone*,double> areas;
        std::vector<Source::Cell> inside;
        double fine_area = 0.0;
        double total = 0.0;
        for (auto &[key,b] : blocks) {
            const double west = std::max(key.west(),r.west), north = std::max(key.north(),r.north);
            const double east = std::min(key.west()+span,r.east), south = std::min(key.north()+span,r.south);
            if (west >= east || north >= south) continue;
            for (double z = dx*std::floor(north/dx); z < south; z += dx)
                for (double x = dx*std::floor(west/dx); x < east; x += dx) {
                    const int i = b.tile->zone_at(x+dx/2,z+dx/2);
                    if (i < 0) continue;
                    const double area = (std::min(east,x+dx)-std::max(west,x))*
                                        (std::min(south,z+dx)-std::max(north,z));
                    if (b.zones[i].fine) {
                        const int k = patch->index(x+dx/2,z+dx/2);
                        inside.push_back({k%n,k/n,area});
                        fine_area += area;
                    } else areas[&b.zones[i]] += area;
                    total += area;
                }
        }
        if (total == 0.0) throw std::invalid_argument("SWE: empty source region");
        if (fine_area > 0.0)
            patch->sources.push_back({r.flow_m3s*(fine_area/total),std::move(inside)});
        for (const auto &part : areas) add(*part.first,r.flow_m3s*(part.second/total));
    }
}

// 在尚未到达块边之前，按实际重力波速加流速给出前瞻半径。顺流和最低控制槛优先，
// 横向两岸也参与排序，不用当前流向截断回水或越鞍路径。
void TiledMacroWater::Domain::prefetch(double dt) {
    if (horizon == 0.0 || cache.stats().pressure) return;
    std::vector<std::pair<double,TileKey>> candidates;
    for (const auto &[key,b] : blocks) {
        for (Side side : sides) {
            const double sill = b.sills[size_t(side)];
            const auto other = neighbor(key,side);
            if (!std::isfinite(sill) || blocks.count(other) || cache.find(other)) continue;
            double best = std::numeric_limits<double>::infinity();
            for (const auto &z : b.zones) {
                if (!z.awake || z.fine || (z.volume <= 0.0 && z.supply == 0.0)) continue;
                const int i = z.bed->cell%cells, j = z.bed->cell/cells;
                const double vx = z.velocity.vx(), vz = z.velocity.vz();
                const double h = z.supply > 0.0 ? z.bed->storage.level(z.volume+dt*z.supply).stage_m : z.level.stage_m;
                const double wave = std::sqrt(gravity*(h-z.bed->storage.floor()));
                const double speed = std::hypot(vx,vz)+wave;
                const double distance = cell_m*(0.5+(side == Side::east ? cells-1-i : side == Side::west ? i :
                                                     side == Side::south ? cells-1-j : j));
                if (speed <= 0.0 || speed*horizon < distance) continue;
                const double toward = side == Side::east ? vx : side == Side::west ? -vx :
                                      side == Side::south ? vz : -vz;
                best = std::min(best,(distance+std::max(0.0,sill-h))/(speed+std::max(0.0,toward)));
            }
            if (std::isfinite(best)) candidates.emplace_back(best,other);
        }
    }
    std::sort(candidates.begin(),candidates.end());
    for (const auto &p : candidates) if (!cache.request(p.second)) break;
}

double TiledMacroWater::Domain::advance(double limit) {
    auto invalid = [&]() {
        ++audit.nan_inf_events;
        throw std::domain_error("SWE: non-finite tiled state");
    };
    wet_faces.clear();
    for (auto i : watched) {
        auto &f = faces[i];
        if ((f.a && f.a->fine) || (f.b && f.b->fine)) continue;
        const auto &e = *f.link;
        const double head = !f.a ? f.b->level.stage_m : !f.b ? f.a->level.stage_m :
                            std::max(f.a->level.stage_m,f.b->level.stage_m);
        // 上一步有流量的面也要结清，包含外排由湿变干时的逐出口归零。
        if (head <= e.profile.sill() && f.q == 0.0) continue;
        wet_faces.push_back(&f);
        f.head = head;
        f.p = e.profile.at(head);
        f.trial = 0.0;
        if (f.p.area_m2 == 0.0) continue;
        const double stiffness = gravity*f.p.area_m2/e.distance_m;
        for (auto *z : {f.a,f.b}) if (z) {
            include(*z);
            z->stiffness += stiffness;
        }
    }
    double dt = limit;
    for (auto *z : active)
        if (z->stiffness > 0.0) dt = std::min(dt,cfl*std::sqrt(z->level.surface_m2/z->stiffness));
    for (const auto &share:shares) {
        const auto &s=*share.source;
        if (!s.enabled || s.ramp_s<=0 || (s.start_flow_m3s<0)==(s.flow_m3s<0)) continue;
        const double zero=s.start_s+s.ramp_s*s.start_flow_m3s/(s.start_flow_m3s-s.flow_m3s);
        if (zero>audit.elapsed_s) dt=std::min(dt,zero-audit.elapsed_s);
    }
    for (const auto &share:shares) {
        const double rate=share.source->volume(audit.elapsed_s,dt)*share.fraction/dt;
        if (share.zone->fine) throw std::logic_error("SWE: duplicate work owner");
        if (rate>0) share.zone->supply+=rate;
        else share.zone->pump-=rate;
    }
    if (!(audit.elapsed_s+dt > audit.elapsed_s && std::isfinite(audit.elapsed_s+dt))) invalid();
    prefetch(dt);

    // 所有内部面与共享面都只产生一次候选体积。同一供方的全部面合并排空限额。
    for (auto face : wet_faces) {
        auto &f = *face;
        if (f.p.area_m2 == 0.0) continue;
        const auto &e = *f.link;
        const double q = macro_flux(e,f.p,f.a ? f.a->level.stage_m : 0.0,f.b ? f.b->level.stage_m : 0.0,
                                    f.q,dt,gravity);
        if (!std::isfinite(q)) invalid();
        Zone *donor = q > 0.0 ? f.a : f.b;
        if (!donor || donor->level.stage_m <= e.profile.sill()) continue;
        const double mobile = donor->volume - (q > 0.0 ? f.held_a : f.held_b);
        if (mobile <= 0.0) continue;
        const double amount = std::min(std::abs(q)*dt,mobile);
        f.trial = std::copysign(amount,q);
        donor->demand += amount;
    }
    for (auto *z : active)
        z->scale = z->demand > 0.0 ? std::min(1.0,0.9*z->volume/z->demand) : 1.0;

    auto next = audit;
    auto sums = correction;
    for (auto face : wet_faces) {
        auto &f = *face;
        if (f.trial == 0.0) continue;
        f.trial *= (f.trial > 0.0 ? f.a : f.b)->scale;
        if (f.a) f.a->next -= f.trial;
        if (f.b) f.b->next += f.trial;
        if (!f.a || !f.b) accumulate_volume(next.rim_outflow_m3,sums.rim,std::abs(f.trial));
    }

    // A0 各格共享日内积分核。径流按有效面积，湖雨按湖面交集，均只取接受的半开时间段。
    double runoff = 0.0, rain = 0.0;
    std::optional<ColumnState> trial;
    double supplied=0.,distributed=0.;
    if (const auto &input = cache.terrain().hydro) {
        const auto &id = input->identity();
        const double start = id.start_day*input->day_seconds + id.start_seconds;
        const auto &reference=cache.terrain().reference_s;
        const double t=reference.value_or(audit.elapsed_s);
        const auto water = input->integrate(start+t,start+(t+(reference ? 1.0 : dt)));
        const double fraction=reference ? dt : 1.0;
        if (input->area().effective_m2 > 0) runoff = water.runoff_m3()*fraction/input->area().effective_m2;
        rain = water.rain_mm*0.001*fraction;
        if (const auto &overlay=cache.terrain().overlay) {
            trial=columns;
            supplied=trial->advance(*input,*overlay,start+audit.elapsed_s,start+(audit.elapsed_s+dt),local_flux);
        }
    }

    for (auto *zone : active) {
        auto &z = *zone;
        if (z.fine) continue;
        if (z.next == 0.0 && z.supply == 0.0 && !z.bed->receives()) continue;
        double hydro = runoff*z.bed->effective_m2 + rain*z.bed->lake_m2;
        if (trial) for (const auto &part:z.bed->local) {
            const auto &q=local_flux.at(part.index);
            const double v=q.volume(part.land,false)+q.volume(part.lake,true);
            hydro+=v;
            distributed+=v;
        }
        const double in = dt*z.supply;
        z.next += hydro+in;
        const double pump = std::min(z.next,dt*z.pump);
        z.next -= pump;
        if (z.next < 0.0 || pump < 0.0) {
            ++audit.negative_volume_events;
            throw std::domain_error("SWE: negative tiled storage");
        }
        if (!std::isfinite(z.next)) invalid();
        accumulate_volume(next.hydro_supply_m3,sums.hydro,hydro);
        accumulate_volume(next.artificial_in_m3,sums.artificial,in);
        accumulate_volume(next.pumped_m3,sums.pump,pump);
    }
    if (patch) patch->subcycle(dt,pool,cache.terrain(),faces,interfaces,outlets,next,sums,local_flux,distributed);
    if (trial && std::abs(supplied-distributed)>1.e-10*std::max(1.,supplied))
        throw std::domain_error("B1 incomplete or duplicate surface transfer");
    if (!conduits.state.active.empty()) exchange_conduits(dt,next);
    next.macro_current_m3 = 0.0;
    double correction_now = 0.0;
    for (const auto *z : active) {
        if (z->next < 0.0) {
            ++audit.negative_volume_events;
            throw std::domain_error("SWE: negative reflux donor");
        }
        if (z->fine && z->next != 0.0) throw std::logic_error("SWE: duplicate water owner");
        accumulate_volume(next.macro_current_m3,correction_now,z->next);
    }
    next.current_m3 = next.macro_current_m3+next.fine_current_m3;
    sums.current = 0.0;
    next.elapsed_s += dt;
    ++next.steps;
    if (!std::isfinite(next.residual_m3())) invalid();
    commit(dt,next,sums);
    if (trial) columns=std::move(*trial);
    return dt;
}

void TiledMacroWater::Domain::exchange_conduits(double dt,MacroBudget &next) {
    // 通量与回流均已结算。只修改该接受步唯一的接收者，不登记为水工或 A0 供水。
    const auto owner=[&](const ConduitPortal &p)->Zone & {
        auto &b=blocks.at(TileKey::at(p.x,p.z));
        return b.zones.at(b.tile->zone_at(p.x,p.z));
    };
    // 同一宏分区或同一精细水柱上的多口可能同时求解。分摊供方可动上限，
    // 避免每个断口都把同一份库存当成独占库存。
    const auto owner_id=[&](const ConduitPortal &p)->const void * {
        auto &z=owner(p);
        if (!z.fine) return &z;
        return &patch->solver->cells().at(patch->index(p.x,p.z));
    };
    std::map<const void *,int> sharing;
    for (const auto &[id,c]:conduits.state.active)
        for (const auto &p:c.portals) if (!p.drain) ++sharing[owner_id(p)];
    DamBedSampler bed(*cache.terrain().bed,*works);
    const auto read=[&](const ConduitPortal &p,double invert) {
        const double count=sharing.at(owner_id(p));
        auto &z=owner(p);
        if (z.fine) {
            const auto k=patch->index(p.x,p.z);
            const double bottom=patch->solver->bed().at(k).bed_y;
            const double h=patch->solver->cells().at(k).h;
            return SurfacePort{bottom,bottom+h,dx*dx*std::max(0.,h-std::max(0.,invert-bottom))/count};
        }
        const auto center=[](double v){return dx*(std::floor(v/dx)+.5);};
        const double bottom=bed.sample_cell(center(p.x),center(p.z),dx).bed_y;
        const double stage=z.bed->storage.level(z.next).stage_m;
        return SurfacePort{bottom,std::max(stage,bottom),
            std::max(0.,z.next-z.bed->storage.volume(std::max(invert,bottom)))/count};
    };
    const auto write=[&](const ConduitPortal &p,double volume) {
        auto &z=owner(p);
        if (z.fine) {
            auto &solver=*patch->solver;
            auto &s=solver.cells_.at(patch->index(p.x,p.z));
            const double h=s.h+volume/(dx*dx);
            if (!(h>=0 && std::isfinite(h))) throw std::domain_error("CND1 invalid fine transfer");
            if (volume<0 && s.h>0) { s.hu*=h/s.h; s.hv*=h/s.h; }
            s.h=h;
            solver.audit_.current_m3+=volume;
            solver.audit_.exchange_m3+=volume;
            next.fine_current_m3=solver.audit_.current_m3;
        } else {
            seed(z);
            z.next+=volume;
            if (!(z.next>=0 && std::isfinite(z.next))) throw std::domain_error("CND1 invalid macro transfer");
        }
    };
    conduits.step(dt,read,write);
    next.conduit=conduits.state.audit();
}

void TiledMacroWater::Domain::commit(double dt,MacroBudget next,Totals sums) {
    for (auto *zone : active) {
        auto &z = *zone;
        if (z.fine) continue;
        if (z.awake && z.next > 0.0 && !z.opened) open(z);
        z.evolved |= z.volume != z.next;
        z.volume = z.next;
        z.velocity = {};
        if (z.volume > 0.0 || z.level.stage_m != z.bed->storage.floor()) z.level = z.bed->storage.level(z.volume);
    }
    for (auto face : wet_faces) {
        auto &f = *face;
        const auto &e = *f.link;
        f.q = f.trial/dt;
        if (f.q != 0.0 && sparse) for (auto *z : {f.a,f.b}) if (z && !z->awake)
            z->distance_m = z->distance_m > 0.0 ? std::min(z->distance_m,e.distance_m) : e.distance_m;
        for (auto z : {f.a,f.b}) if (z && z->level.stage_m > e.profile.sill())
            z->velocity.add(e.along_x,f.q,f.p.area_m2);
        if (f.a && f.b) continue;
        // 同一水力断面的条带共享法向流速，用实际淹没面积分解已限流的外排。
        size_t k = f.outlet;
        const double head = f.head;
        for (const auto &band : e.profile.bands()) {
            auto &o = outlets[k++];
            const double area = band.width_m*std::max(0.0,head-band.sill_m);
            o.flow_m3s = f.p.area_m2 > 0.0 ? std::abs(f.q)*area/f.p.area_m2 : 0.0;
            o.volume_m3 += o.flow_m3s*dt;
        }
    }
    for (const auto &r : interfaces) {
        auto &f = faces[r.exchange.link];
        auto *outer = r.exchange.fine_on_positive_side ? f.a : f.b;
        if (!outer->awake && f.q != 0.0) seed(*outer);
        if (outer->level.stage_m > f.link->profile.sill()) {
            const double a = f.link->profile.at(outer->level.stage_m).area_m2;
            outer->velocity.add(f.link->along_x,f.q,a);
        }
    }
    // 远端天然区按特征波传播距离逐区唤醒。相邻面已参与本步交换，库存与
    // A0 照常结算。不能每个细小 CFL 步都让背景产流把计算前沿推出 32 m。
    if (sparse) for (auto *z : active) if (!z->awake && !z->fine && z->distance_m > 0.0) {
        const double h = z->level.stage_m-z->bed->storage.floor();
        z->signal_m += dt*(std::hypot(z->velocity.vx(),z->velocity.vz())+std::sqrt(gravity*h));
        if (z->signal_m >= z->distance_m) seed(*z);
    }
    audit = next;
    correction = sums;
}

TiledMacroWater::TiledMacroWater(MacroTerrain t,JobPool &p,size_t bytes,double horizon,unsigned limit)
    : domain_(std::make_unique<Domain>(std::move(t),p,bytes,horizon,limit)) {
    const auto &terrain=domain_->cache.terrain();
    domain_->conduits.configure(terrain);
    domain_->audit.conduit=domain_->conduits.state.audit();
    if (const auto &overlay=terrain.overlay) {
        const auto &input=*terrain.hydro;
        const auto &id=input.identity();
        domain_->columns.replace(input,id.start_day*input.day_seconds+id.start_seconds,nullptr,overlay.get());
        const auto &g=input.grid();
        const double r=g.spacing_m*.5;
        for (const auto &[i,col]:overlay->cells) {
            const int k=input.cells().at(i).grid;
            const double x=g.x0_m+(k%g.cols)*g.spacing_m,z=g.z0_m+(k/g.cols)*g.spacing_m;
            const auto first=TileKey::at(x-r,z-r);
            for (int j=first.tz;j*512.<z+r;++j) for (int l=first.tx;l*512.<x+r;++l)
                domain_->column_tiles.insert({l,j});
        }
    }
}
TiledMacroWater::~TiledMacroWater() = default;

void TiledMacroWater::load(TileKey key) {
    if (!domain_->blocks.count(key)) wake();
    domain_->load(key);
}

MacroStep TiledMacroWater::step(double limit, const std::vector<WaterPoint> &points,
                               const std::vector<WaterRegion> &regions) {
    if (!(limit > 0.0 && std::isfinite(limit))) throw std::invalid_argument("SWE: invalid time limit");
    if (domain_->dormant && (domain_->cache.terrain().overlay || !domain_->conduits.state.active.empty())) wake();
    if (domain_->dormant) {
        // 新的天然供水、外来水工或非平衡外域均要求解，绝不跳过未结算的外部收支。
        bool idle=points.empty() && regions.empty() && domain_->passive;
        const auto &input=domain_->cache.terrain().hydro;
        if (idle && input) {
            const auto &id=input->identity();
            const double begin=id.start_day*input->day_seconds+id.start_seconds+domain_->audit.elapsed_s;
            idle=input->integrate(begin,begin+limit).supply_m3()==0.0;
        }
        if (idle) {
            auto &a=domain_->audit;
            auto &f=domain_->patch->solver->audit_;
            if (!std::isfinite(a.elapsed_s+limit) || a.elapsed_s+limit<=a.elapsed_s)
                throw std::domain_error("SWE: invalid idle interval");
            a.elapsed_s+=limit;
            f.elapsed_s+=limit;
            return {limit,false,{},true};
        }
        wake();
    }
    auto result = domain_->prepare(points,regions);
    if (!result.waiting_for_tiles) {
        domain_->sources(points,regions);
        result.dt = domain_->advance(limit);
    }
    return result;
}

const MacroBudget &TiledMacroWater::audit() const { return domain_->audit; }
const ConduitState &TiledMacroWater::conduits() const { return domain_->conduits.state; }
const ColumnState &TiledMacroWater::hydro_columns() const { return domain_->columns; }
const MacroTileCache &TiledMacroWater::cache() const { return domain_->cache; }
void TiledMacroWater::set_budget(size_t bytes) { domain_->cache.set_budget(bytes); }
void TiledMacroWater::cancel_prefetch() { domain_->cache.cancel_pending(); }

std::vector<TileKey> TiledMacroWater::loaded() const {
    std::vector<TileKey> keys;
    for (const auto &item : domain_->blocks) keys.push_back(item.first);
    return keys;
}

const MacroTile *TiledMacroWater::tile(TileKey key) const {
    const auto it = domain_->blocks.find(key);
    return it == domain_->blocks.end() ? nullptr : it->second.tile;
}

double TiledMacroWater::volume(TileKey key,int zone) const {
    return domain_->blocks.at(key).zones.at(zone).volume;
}

std::optional<MacroReading> TiledMacroWater::read(double x,double z) const {
    const auto key = TileKey::at(x,z);
    auto it = domain_->blocks.find(key);
    if (it == domain_->blocks.end()) return {};
    const int i = it->second.tile->zone_at(x,z);
    if (i < 0) return {};
    const auto &zone = it->second.zones[i];
    if (zone.fine) {
        const auto &patch = *domain_->patch;
        const auto k = patch.index(x,z);
        const auto &s = patch.solver->cells()[k];
        const double y = patch.solver->bed()[k].bed_y;
        return MacroReading{key,i,zone.bed->cell,y,y+s.h,s.h,s.h>0 ? s.hu/s.h : 0.0,s.h>0 ? s.hv/s.h : 0.0};
    }
    const auto &sampler = *domain_->cache.terrain().bed;
    if (sampler.terrain_version() != it->second.tile->terrain_version())
        throw std::runtime_error("SWE: stale terrain query");
    const auto bed = DamBedSampler(sampler,*domain_->works).sample_cell(dx*std::floor(x/dx)+dx/2,dx*std::floor(z/dx)+dx/2,dx);
    const double stage = zone.level.stage_m;
    const double h = std::max(0.0,stage-bed.bed_y);
    return MacroReading{key,i,zone.bed->cell,bed.bed_y,stage,h,h > 0 ? zone.velocity.vx() : 0.0,
                        h > 0 ? zone.velocity.vz() : 0.0};
}

const std::vector<RimOutlet> &TiledMacroWater::outlets() const { return domain_->outlets; }
bool TiledMacroWater::owned_by_fine(TileKey key,int cell) const {
    return domain_->blocks.at(key).owned_by_fine.test(cell);
}
const std::vector<TileInterface> &TiledMacroWater::interfaces() const { return domain_->interfaces; }

} // namespace swe
