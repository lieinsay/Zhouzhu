#include "tiled_macro_water.h"
#include "macro_flow.h"
#include "skyisle/island/hydro_input.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>

namespace swe {
namespace {
constexpr Side sides[] = {Side::west,Side::east,Side::north,Side::south};
constexpr double gravity = Grid{}.gravity_m_s2, cfl = Grid{}.cfl;
constexpr double cell_m = HydraulicTable::coarse_m, dx = HydraulicTable::fine_m;
constexpr int cells = MacroTile::cells, n = MacroTile::sites;
constexpr double span = n*dx;

struct Motion {
    double qx = 0.0, qz = 0.0, ax = 0.0, az = 0.0;
    double vx() const { return ax > 0 ? qx/ax : 0.0; }
    double vz() const { return az > 0 ? qz/az : 0.0; }
    void add(bool x,double q,double a) {
        (x ? qx : qz) += q;
        (x ? ax : az) += a;
    }
};

struct Zone {
    const MacroZone *bed;
    double volume;
    MacroCurve::Level level;
    Motion velocity;
    std::vector<size_t> incident;
    bool listed = false, opened = false;
    double supply = 0.0, pump = 0.0;
    double stiffness = 0.0, demand = 0.0, scale = 1.0, next = 0.0;
};

struct Block {
    const MacroTile *tile;
    std::vector<Zone> zones;
    std::array<double,4> sills;
    std::bitset<cells*cells> owned_by_fine;
    explicit Block(const MacroTile &t) : tile(&t) {
        zones.reserve(t.zones().size());
        for (const auto &z : t.zones()) zones.push_back({&z,z.initial_m3,z.storage.level(z.initial_m3)});
        sills.fill(std::numeric_limits<double>::infinity());
        for (const auto &f : t.fronts()) sills[size_t(f.side)] = std::min(sills[size_t(f.side)],f.sill_m);
    }
};

struct Face {
    const HydraulicLink *link;
    Zone *a, *b;
    double q = 0.0;
    double held_a = 0.0, held_b = 0.0; // 槛下不可用库存
    size_t outlet = 0;
    bool listed = false;
    FaceProperty p;
    double trial = 0.0, head = 0.0;
};

struct Totals {
    double initial = 0.0, hydro = 0.0, artificial = 0.0, pump = 0.0, rim = 0.0;
};
} // namespace

double MacroBudget::residual_m3() const {
    return std::abs((initial_m3+hydro_supply_m3+artificial_in_m3)-(pumped_m3+rim_outflow_m3+current_m3));
}

struct TiledMacroWater::Domain {
    MacroTileCache cache;
    double horizon;
    MacroBudget audit;
    Totals correction;
    // map 节点和已接管表不迁移。分区数组只在建块时一次分配，面只借用这些稳定地址。
    std::map<TileKey,Block> blocks;
    std::map<std::pair<TileKey,bool>,std::vector<HydraulicLink>> seams;
    std::vector<Face> faces;
    std::vector<Zone *> active;
    std::vector<size_t> watched;
    std::vector<Face *> wet_faces; // 仅单步内有效，接纳新块后重新收集
    std::vector<RimOutlet> outlets;
    std::vector<TileInterface> interfaces;

    Domain(MacroTerrain t,JobPool &p,size_t bytes,double seconds,unsigned limit)
        : cache(std::move(t),p,bytes,limit),horizon(seconds) {
        if (!(seconds >= 0.0 && std::isfinite(seconds))) throw std::invalid_argument("SWE: invalid lookahead");
    }

    // 一个初始无水、无源且从未受水的洼地不可能主动越槛。只在接触湿面时
    // 将它加入步长及库存结算；首次接水即展开全部相邻面，不能延后下一步传播。
    void include(Zone &z) {
        if (z.listed) return;
        active.push_back(&z);
        z.listed = true;
    }
    void watch(size_t index) {
        if (faces[index].listed) return;
        watched.push_back(index);
        faces[index].listed = true;
    }
    void open(Zone &z) {
        if (z.opened) return;
        include(z);
        for (size_t i : z.incident) watch(i);
        z.opened = true;
    }
    void connect(Block &left,Block &right,const std::vector<HydraulicLink> &links);
    void load(TileKey key);
    MacroStep prepare(const std::vector<WaterPoint> &points,const std::vector<WaterRegion> &regions);
    void sources(const std::vector<WaterPoint> &points,const std::vector<WaterRegion> &regions);
    void prefetch(double dt);
    double advance(double limit);
    void commit(double dt,MacroBudget next,Totals sums);
};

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
                outlets.push_back({x,z,band.sill_m});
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
    for (auto &z : block.zones) {
        if (z.volume > 0.0) open(z);
        else if (z.bed->effective_m2 > 0.0 || z.bed->lake_m2 > 0.0) include(z);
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
    audit.current_m3 += tile.initial_m3();
}

// 一步只在已知所有可能出流的陆地共享面均有对侧所有者后才可接受。
// 等待期间不扣库存、不吃掉脉冲时间。预取成功本身不激活一个求解区。
MacroStep TiledMacroWater::Domain::prepare(const std::vector<WaterPoint> &points,
                                           const std::vector<WaterRegion> &regions) {
    cache.poll();
    std::set<TileKey> required;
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
        for (const auto &[key,b] : blocks) for (const auto &f : b.tile->fronts()) {
            const auto &zone = b.zones[f.zone];
            if (zone.volume > 0.0 && zone.level.stage_m > f.sill_m) {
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
    auto add = [&](Zone &z,double q) {
        include(z);
        if (q > 0.0) z.supply += q;
        else z.pump -= q;
    };
    for (const auto &p : points) {
        auto &b = blocks.at(TileKey::at(p.x,p.z));
        const int index = b.tile->zone_at(p.x,p.z);
        if (index < 0) throw std::invalid_argument("SWE: source outside land");
        add(b.zones[index],p.flow_m3s);
    }
    for (const auto &r : regions) {
        std::map<Zone*,double> areas;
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
                    areas[&b.zones[i]] += area;
                    total += area;
                }
        }
        if (total == 0.0) throw std::invalid_argument("SWE: empty source region");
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
                if (z.volume <= 0.0 && z.supply == 0.0) continue;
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
    if (const auto &input = cache.terrain().hydro) {
        const auto &id = input->identity();
        const double start = id.start_day*input->day_seconds + id.start_seconds;
        const auto water = input->integrate(start+audit.elapsed_s,start+(audit.elapsed_s+dt));
        if (input->area().effective_m2 > 0) runoff = water.runoff_m3()/input->area().effective_m2;
        rain = water.rain_mm*0.001;
    }
    next.current_m3 = 0.0;
    double correction_now = 0.0;
    for (auto *zone : active) {
        auto &z = *zone;
        if (z.next == 0.0 && z.supply == 0.0 && z.bed->effective_m2 == 0.0 && z.bed->lake_m2 == 0.0) continue;
        const double hydro = runoff*z.bed->effective_m2 + rain*z.bed->lake_m2;
        const double in = dt*z.supply;
        z.next += hydro+in;
        const double pump = std::min(z.next,dt*z.pump);
        z.next -= pump;
        if (z.next < 0.0 || pump < 0.0) {
            ++audit.negative_volume_events;
            throw std::domain_error("SWE: negative tiled storage");
        }
        if (!std::isfinite(z.next)) invalid();
        accumulate_volume(next.current_m3,correction_now,z.next);
        accumulate_volume(next.hydro_supply_m3,sums.hydro,hydro);
        accumulate_volume(next.artificial_in_m3,sums.artificial,in);
        accumulate_volume(next.pumped_m3,sums.pump,pump);
    }
    next.elapsed_s += dt;
    ++next.steps;
    if (!std::isfinite(next.residual_m3())) invalid();
    commit(dt,next,sums);
    return dt;
}

void TiledMacroWater::Domain::commit(double dt,MacroBudget next,Totals sums) {
    for (auto *zone : active) {
        auto &z = *zone;
        if (z.next > 0.0 && !z.opened) open(z);
        z.volume = z.next;
        z.velocity = {};
        if (z.volume > 0.0 || z.level.stage_m != z.bed->storage.floor()) z.level = z.bed->storage.level(z.volume);
    }
    for (auto face : wet_faces) {
        auto &f = *face;
        const auto &e = *f.link;
        f.q = f.trial/dt;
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
    audit = next;
    correction = sums;
}

TiledMacroWater::TiledMacroWater(MacroTerrain t,JobPool &p,size_t bytes,double horizon,unsigned limit)
    : domain_(std::make_unique<Domain>(std::move(t),p,bytes,horizon,limit)) {}
TiledMacroWater::~TiledMacroWater() = default;

void TiledMacroWater::load(TileKey key) { domain_->load(key); }

MacroStep TiledMacroWater::step(double limit, const std::vector<WaterPoint> &points,
                               const std::vector<WaterRegion> &regions) {
    if (!(limit > 0.0 && std::isfinite(limit))) throw std::invalid_argument("SWE: invalid time limit");
    auto result = domain_->prepare(points,regions);
    if (!result.waiting_for_tiles) {
        domain_->sources(points,regions);
        result.dt = domain_->advance(limit);
    }
    return result;
}

const MacroBudget &TiledMacroWater::audit() const { return domain_->audit; }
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
    const auto &sampler = *domain_->cache.terrain().bed;
    if (sampler.terrain_version() != it->second.tile->terrain_version())
        throw std::runtime_error("SWE: stale terrain query");
    const auto bed = sampler.sample_cell(dx*std::floor(x/dx)+dx/2,dx*std::floor(z/dx)+dx/2,dx);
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
