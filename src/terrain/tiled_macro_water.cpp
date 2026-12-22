#include "island_body_view.h"
#include "tiled_macro_state.h"
#include "macro_flow.h"
#include "swe_parallel.h"
#include "skyisle/island/hydro_input.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace swe {
using namespace tiled;
namespace {
// 大域只并行无共享写的逐面/逐区计算。邻接、供方限额及水账归约仍按稳定键序。
template<class T,class F>
void independent(JobPool &pool,const std::vector<T *> &items,F visit) {
    parallel_ranges(items.size()>=8192?&pool:nullptr,int(items.size()),[&](int first,int end) {
        for (int i=first;i<end;++i) visit(*items[i]);
    });
}
}

double MacroBudget::lake_exchange_m3() const {
    double v=0.,err=0.;
    for (const auto &[id,s]:lake_stock) accumulate_volume(v,err,s.exchange);
    return v;
}

double MacroBudget::residual_m3() const {
    return std::abs((initial_m3+initial_flight_m3+hydro_supply_m3+artificial_in_m3+conduit.initial_m3+lake_exchange_m3())-
        (pumped_m3+rim_outflow_m3+current_m3+flight_m3+terrain_removed_m3+conduit.current_m3+conduit.removed_m3));
}

// 竖向柱塞已计入 flight。改地列转交地表的水是域内交换，仅核销一次。
double MacroBudget::relative_mass(const ColumnAudit &col,double *difference) const {
    double sum=0.,err=0.;
    for (double v:{initial_m3,initial_flight_m3,conduit.initial_m3,col.initial_m3,
            hydro_supply_m3,-col.supplied_m3,col.rain_m3,artificial_in_m3})
        accumulate_volume(sum,err,v);
    const double scale=std::max(1.,sum);
    accumulate_volume(sum,err,lake_exchange_m3());
    for (double v:{current_m3,flight_m3,conduit.current_m3,col.current_m3,pumped_m3,
            rim_outflow_m3,terrain_removed_m3,conduit.removed_m3,col.loss_m3,
            col.terrain_removed_snow_m3,col.terrain_removed_subsurface_m3,col.returned_m3})
        accumulate_volume(sum,err,-v);
    if (difference) *difference=sum;
    return std::abs(sum)/scale;
}

std::string MacroBudget::inventory(const ColumnAudit &col) const {
    double difference;
    const double relative=relative_mass(col,&difference);
    std::ostringstream out;
    out<<std::setprecision(17)<<" t="<<elapsed_s<<" relative="<<relative<<" delta_m3="<<difference
       <<" initial="<<initial_m3<<" initial_flight="<<initial_flight_m3<<" initial_pipe="<<conduit.initial_m3
       <<" initial_columns="<<col.initial_m3<<" hydro="<<hydro_supply_m3<<" columns_to_surface="<<col.supplied_m3
       <<" rain="<<col.rain_m3<<" artificial="<<artificial_in_m3<<" surface="<<current_m3
       <<" fine="<<fine_current_m3<<" macro="<<macro_current_m3<<" flight="<<flight_m3
       <<" remote_lake_exchange="<<lake_exchange_m3()
       <<" pipe="<<conduit.current_m3<<" columns="<<col.current_m3<<" pumped="<<pumped_m3
       <<" rim="<<rim_outflow_m3<<" removed="<<terrain_removed_m3<<" pipe_removed="<<conduit.removed_m3
       <<" losses="<<col.loss_m3<<" snow_removed="<<col.terrain_removed_snow_m3
       <<" ground_removed="<<col.terrain_removed_subsurface_m3<<" returned="<<col.returned_m3;
    return out.str();
}

void TiledMacroWater::Domain::connect(Block &left,Block &right,const std::vector<HydraulicLink> &links) {
    for (const auto &e : links) {
        Face f{&e,e.a < 0 ? nullptr : &left.zones[e.a],e.b < 0 ? nullptr : &right.zones[e.b]};
        if (f.a) f.held_a = f.a->bed->storage.volume(e.profile.opening(true));
        if (f.b) f.held_b = f.b->bed->storage.volume(e.profile.opening(false));
        if (f.a && f.b && f.a->volume>f.held_a && f.b->volume>f.held_b && cache.terrain().initial_column) {
            const auto section=e.profile.at(f.a->level.stage_m,f.b->level.stage_m);
            const auto speed=[&](const Zone &z){return e.along_x ? z.velocity.vx() : z.velocity.vz();};
            f.q=.5*(speed(*f.a)+speed(*f.b))*std::min(section.wet_a_m2,section.wet_b_m2);
        }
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
        f.dynamic=(f.a && f.a->bed->river) || (f.b && f.b->bed->river);
        if (f.dynamic && f.a && f.b && (!f.a->bed->river || !f.b->bed->river)) {
            const auto &z=*(f.a->bed->river ? f.a : f.b);
            const auto &r=*z.bed->river;
            const double normal=(e.along_x ? -r.tz : r.tx)*(&z==f.a?1.:-1.);
            f.bank.crest={z.key.tx,z.key.tz,e.profile.opening(&z==f.a),uint32_t(r.reach)};
            f.bank.side=normal>=0?1:-1;
        }
        const auto index = faces.size();
        if (f.bank.side) bank_faces.push_back(index);
        faces.push_back(f);
        for (auto *z : {f.a,f.b}) if (z) {
            z->incident.push_back(index);
            if (z->opened) watch(index);
        }
    }
}

void TiledMacroWater::Domain::load(TileKey key) {
    if (blocks.count(key)) return;
    if (!time_model.graph.nodes.empty()) invalidate_time();
    const MacroTile &tile = cache.load(key);
    for (const int k:tile.holes()) {
        const double x=key.west()+dx*(k%n+.5),z=key.north()+dx*(k/n+.5);
        for (int sign:{-1,1}) {
            shaft_tiles.insert(TileKey::at(x+sign*dx,z));
            shaft_tiles.insert(TileKey::at(x,z+sign*dx));
        }
    }
    drains_dirty|=shaft_tiles.count(key)>0;
    auto &block = blocks.try_emplace(key,tile).first->second;
    order.push_back(key);
    lakes_dirty=true;
    conduits.visit(key);
    audit.conduit=conduits.state.audit();
    double delta=0.,dc=0.;
    for (auto &z : block.zones) {
        z.key = key;
        const auto &opening=cache.terrain().opening;
        if (opening && z.bed->lake>=0 && z.bed->initial_m3>0.) {
            const auto lake=z.bed->lake;
            auto &stock=audit.lake_stock[lake];
            const double initial=opening->water.lake_volume_m3.at(lake)-stock.claimed;
            stock.claimed+=z.bed->initial_m3;
            if (stock.exchange!=0.) {
                const double available=initial-stock.exchange;
                if (!(available>=0.)) throw std::domain_error("SWE: exhausted lake storage");
                const double v=std::min(available,z.bed->storage.volume(stock.stage));
                stock.exchange=(opening->water.lake_volume_m3.at(lake)-stock.claimed)-(available-v);
                accumulate_volume(delta,dc,v-z.volume);
                z.volume=z.next=v;z.level=z.bed->storage.level(v);
                z.velocity={stock.vx,stock.vz,1.,1.};
                z.evolved=true;
            } else stock.stage=opening->water.lake_stage_m.at(lake);
        }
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
        l.connected.set(size_t(x?Side::east:Side::south));
        r.connected.set(size_t(x?Side::west:Side::north));
        auto &links = seams[{first ? key : other,x}];
        links = l.tile->stitch(*r.tile,x);
        connect(l,r,links);
    }
    accumulate_volume(audit.initial_m3,correction.initial,tile.initial_m3());
    audit.loaded_initial_m3 = audit.initial_m3;
    accumulate_volume(audit.current_m3,correction.current,tile.initial_m3()+delta);
    audit.macro_current_m3 += tile.initial_m3()+delta;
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
        for (auto k:shaft_tiles) if (!blocks.count(k)) required.insert(k);
        for (const auto &[key,b] : blocks) {
            if (b.connected.all()) continue;
            for (const auto &f : b.tile->fronts()) {
                if (b.connected[size_t(f.side)]) continue;
                const auto &zone = b.zones[f.zone];
                if (zone.awake && !zone.compiled && !zone.detailed() && zone.volume > 0.0 && zone.level.stage_m > f.sill_m)
                    required.insert(neighbor(key,f.side));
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
    if (!result.waiting_for_tiles && drains_dirty) rebuild_drains();
    if (result.waiting_for_tiles) ++audit.waiting_steps;
    return result;
}

void TiledMacroWater::Domain::sources(const std::vector<WaterPoint> &points,
                                      const std::vector<WaterRegion> &regions) {
    independent(pool,active,[](Zone &z) {
        z.net_flow=z.stiffness = z.demand = z.supply = z.pump = 0.0;
        z.next = z.volume;
        z.signal_rate=z.basin_exchange=0;
        z.mx=z.volume*z.velocity.vx();
        z.mz=z.volume*z.velocity.vz();
    });
    if (patch) patch->sources.resize(patch->natural_count);
    for (auto &guard:guards) guard->sources.resize(guard->natural_count);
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
        if (auto *guard=b.zones[index].guarded) guard->add(p.x,p.z,p.flow_m3s);
        else if (b.zones[index].fine) patch->add(p.x,p.z,p.flow_m3s);
        else add(b.zones[index],p.flow_m3s);
    }
    for (const auto &r : regions) {
        std::map<Zone*,double> areas;
        struct Portion { std::vector<Source::Cell> cells; double area=0; };
        std::map<TiledPatch*,Portion> detailed;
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
                    const auto &owner=b.zones[i];
                    if (owner.detailed()) {
                        auto *p=owner.fine?patch.get():owner.guarded;
                        const int k=p->index(x+dx/2,z+dx/2);
                        auto &part=detailed[p];
                        part.cells.push_back({k%n,k/n,area});
                        part.area+=area;
                    } else areas[&b.zones[i]] += area;
                    total += area;
                }
        }
        if (total == 0.0) throw std::invalid_argument("SWE: empty source region");
        for (auto &[p,part]:detailed)
            p->sources.push_back({r.flow_m3s*(part.area/total),std::move(part.cells)});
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
                if (!z.awake || z.detailed() || (z.volume <= 0.0 && z.supply == 0.0)) continue;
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

SourcePlan::SourcePlan(const MacroTerrain &t,const ColumnState &accepted,const WaterWorks &w,double now,double span)
    :terrain(t),start(now),dt(span) {
    for (const auto &[id,s]:w.sources) works[id]=s.volume(start,dt);
    if (!t.hydro) return;
    const auto &input=*t.hydro;
    const auto &id=input.identity();
    const double epoch=id.start_day*input.day_seconds+id.start_seconds;
    const auto from=epoch+t.reference_s.value_or(start);
    const auto q=input.integrate(from,from+(t.reference_s?1.:dt));
    const double scale=t.reference_s?dt:1.;
    if (input.area().effective_m2>0) runoff=q.runoff_m3()*scale/input.area().effective_m2;
    rain=q.rain_mm*.001*scale;
    if (!t.overlay) return;
    columns=accepted;
    columns->advance(input,*t.overlay,epoch+now,epoch+(now+dt),flux);
    for (const auto &[i,c]:t.overlay->cells) {
        const auto &f=flux.at(i);
        auto &r=receipts[i];
        r.supplied=f.volume(c.land_m2,false)+f.volume(c.lake_m2,true);
        r.expected_land=c.land_m2;r.expected_lake=c.lake_m2;
    }
}

double SourcePlan::claim(uint32_t i,double land,double lake,unsigned owner) {
    auto &r=receipts[i];
    const auto it=flux.find(i);
    const double v=it==flux.end()?runoff*terrain.hydro->cells().at(i).runoff_ratio*land+rain*lake:
        it->second.volume(land,false)+it->second.volume(lake,true);
    if (it==flux.end() && !r.owners) {
        const auto p=std::lower_bound(natural->begin(),natural->end(),i,
            [](const auto &a,uint32_t k){return a.index<k;});
        if (p!=natural->end() && p->index==i) {
            (p->lake?r.expected_lake:r.expected_land)=p->expected;
            (p->lake?r.lake:r.land)=p->macro;
            const double rate=p->lake?rain:runoff*p->factor;
            r.supplied=rate*p->expected;
            r.distributed=rate*p->macro;
            if (p->macro>0.) r.owners=1;
        }
    }
    r.land+=land;
    r.lake+=lake;
    r.owners|=owner;
    accumulate_volume(r.distributed,r.error,v);
    return v;
}

double SourcePlan::supply(const Zone &z) {
    double sum=runoff*z.bed->effective_m2+rain*z.bed->lake_m2,error=0.;
    for (const auto &p:z.bed->local) accumulate_volume(sum,error,claim(p.index,p.land,p.lake,1));
    return sum;
}

void SourcePlan::verify() const {
    const auto equal=[](double a,double b){return std::abs(a-b)<=1.e-12*std::max(1.,a);};
    // 没有精细领取的列同样逐列检查。面积和径流系数在接管/换床时编译，
    // 本期供水和实际领取分开乘以本期通量，干期也要核验面积。
    uint32_t i=UINT32_MAX;
    if (natural) for (const auto &p:*natural) {
        const double rate=p.lake?rain:runoff*p.factor;
        if (equal(p.expected,p.macro) && equal(rate*p.expected,rate*p.macro)) continue;
        if (!receipts.count(p.index)) {
            i=p.index;
            break;
        }
    }
    for (const auto &[index,r]:receipts) {
        if (equal(r.supplied,r.distributed) && equal(r.expected_land,r.land) && equal(r.expected_lake,r.lake)) continue;
        i=std::min(i,index);
    }
    if (i!=UINT32_MAX) {
        Receipt missing;
        if (!receipts.count(i)) {
            const auto &a=*std::find_if(natural->begin(),natural->end(),[&](const auto &p){return p.index==i;});
            (a.lake?missing.expected_lake:missing.expected_land)=a.expected;
            (a.lake?missing.lake:missing.land)=a.macro;
            missing.supplied=a.expected*(a.lake?rain:runoff*a.factor);
            missing.distributed=a.macro*(a.lake?rain:runoff*a.factor);
            missing.owners=a.macro>0.?1:0;
        }
        const auto &r=receipts.count(i)?receipts.at(i):missing;
        std::ostringstream error;
        error.precision(17);
        error<<"B1 incomplete or duplicate surface transfer column="<<i<<" owner="
             <<(r.owners&1?"L0 ":"")<<(r.owners&2?"L1 ":"")<<(r.owners&4?"guard ":"")
             <<"["<<start<<","<<start+dt<<") supplied="<<r.supplied<<" distributed="<<r.distributed
             <<" land="<<r.land<<"/"<<r.expected_land<<" lake="<<r.lake<<"/"<<r.expected_lake;
        throw std::domain_error(error.str());
    }
}

double TiledMacroWater::Domain::control_span(double limit) const {
    const double t=audit.elapsed_s;
    const auto event=[&](double at){if (at>t) limit=std::min(limit,at-t);};
    for (const auto &[id,s]:works->sources) {
        event(s.start_s);
        event(s.start_s+s.ramp_s);
        if (s.enabled && s.ramp_s>0 && (s.start_flow_m3s<0)!=(s.flow_m3s<0))
            event(s.start_s+s.ramp_s*s.start_flow_m3s/(s.start_flow_m3s-s.flow_m3s));
    }
    return limit;
}

// 天然列的径流权重与有效面积仅在所有权变化时重新求积。宏区的线性组合
// 与逐列底账分别推导，避免每次细步扫描全岛的全部 2 m 足迹。
void TiledMacroWater::Domain::compile_areas() {
    source_areas.clear();
    const auto &input=cache.terrain().hydro;
    if (!input) return;
    std::unordered_map<uint32_t,size_t> key;
    for (const auto &[id,b]:blocks) {
        std::vector<double> land(b.zones.size()),lake(b.zones.size());
        for (const auto &p:b.tile->natural_parts()) {
            const auto &c=input->cells()[p.index];
            const auto [it,added]=key.emplace(p.index,source_areas.size());
            if (added) source_areas.push_back({p.index,0.,0.,c.runoff_ratio,bool(c.lake_surface)});
            auto &a=source_areas[it->second];
            a.expected+=p.area;
            const auto &z=b.zones[p.zone];
            if (z.detailed()) continue;
            if (z.listed || (!a.lake && !a.factor)) a.macro+=p.area;
            if (a.lake) lake[p.zone]+=p.area;
            else land[p.zone]+=p.area*a.factor;
        }
        for (size_t i=0;i<b.zones.size();++i) {
            const auto &z=b.zones[i];
            if (z.detailed()) continue;
            if (std::abs(land[i]-z.bed->effective_m2)>1.e-12*std::max(1.,land[i]) ||
                    std::abs(lake[i]-z.bed->lake_m2)>1.e-12*std::max(1.,lake[i]))
                throw std::domain_error("B1 invalid zone coefficients");
        }
    }
    std::sort(source_areas.begin(),source_areas.end(),[](auto a,auto b){return a.index<b.index;});
}

SourcePlan TiledMacroWater::Domain::plan_sources(double dt) {
    SourcePlan plan(cache.terrain(),columns,*works,audit.elapsed_s,dt);
    plan.natural=&source_areas;
    if (patch) patch->plan_sources(plan);
    for (auto &g:guards) g->plan_sources(plan);
    return plan;
}

void TiledMacroWater::Domain::accept_sources(SourcePlan &&plan) {
    if (plan.columns) {
        columns=std::move(*plan.columns);
        local_flux=std::move(plan.flux);
    }
}

double TiledMacroWater::Domain::advance(double limit) {
    time_model.restored_steady=false;
    auto invalid = [&]() {
        ++audit.nan_inf_events;
        throw std::domain_error("SWE: non-finite tiled state");
    };
    // 自动时钟下 L1 整窗唤醒不改变窗外 L0 湖泊的物理身份。若换床切断
    // 湿槛，连通分组会重建，宏观受扰成员也会单独解算。纯显式轨保留局部波前。
    group_lakes(event_clock);
    wet_faces.clear();
    for (auto &o:outlets) {o.flow_m3s=0.;o.measured=false;}
    for (const auto &d:drains) for (const auto &b:d.bands) faces[b.face].trial=0.;
    for (auto i : watched) {
        auto &f = faces[i];
        if ((f.a && f.a->detailed()) || (f.b && f.b->detailed())) continue;
        if ((!f.a || f.a->compiled) && (!f.b || f.b->compiled)) continue;
        if (f.a && f.b && f.a->basin>=0 && f.a->basin==f.b->basin &&
                !lakes[f.a->basin].disturbed) {f.q=0.; continue;}
        // 上一步有流量的面也要结清，包含外排由湿变干时的逐出口归零。
        if (f.q==0. && (!f.a || f.a->volume<=f.held_a) && (!f.b || f.b->volume<=f.held_b)) continue;
        wet_faces.push_back(&f);
    }
    independent(pool,wet_faces,[](Face &f) {
        const auto &e=*f.link;
        const double dry=-std::numeric_limits<double>::infinity();
        f.p = e.profile.at(f.a && f.a->volume>0 ? f.a->level.stage_m : dry,
                           f.b && f.b->volume>0 ? f.b->level.stage_m : dry);
        f.head=f.a?f.a->level.stage_m:f.b->level.stage_m;
        if (!f.a || !f.b) {
            const auto &u=(f.a?f.a:f.b)->velocity;
            f.exit_vx=u.vx();f.exit_vz=u.vz();
        }
        f.trial = 0.0;
        if (f.dynamic) f.solve_river();
    });
    for (auto *face:wet_faces) {
        auto &f=*face;
        if (f.dynamic) {
            if (f.flux.wave>0) for (auto *z:{f.a,f.b}) if (z) {
                include(*z);
                z->signal_rate+=f.flux.wave*f.p.width_m;
            }
            continue;
        }
        if (f.p.area_m2 == 0.0) continue;
        const double stiffness = gravity*f.p.area_m2/f.link->distance_m;
        if (f.a) f.a->net_flow-=f.q;
        if (f.b) f.b->net_flow+=f.q;
        for (auto *z : {f.a,f.b}) if (z) {
            include(*z);
            z->stiffness += stiffness;
        }
    }
    double dt = limit;
    for (auto *z : active) {
        if (z->stiffness > 0.0) dt = std::min(dt,cfl*std::sqrt(z->level.surface_m2/z->stiffness));
        if (z->signal_rate>0. && z->volume>0.)
            dt=std::min(dt,2*cfl*z->level.surface_m2/z->signal_rate);
    }
    dt=control_span(dt);
    auto plan=plan_sources(dt);
    for (const auto &share:shares) {
        const double rate=plan.works.at(share.id)*share.fraction/dt;
        if (share.zone->fine) throw std::logic_error("SWE: duplicate work owner");
        if (rate>0) share.zone->supply+=rate;
        else share.zone->pump-=rate;
    }
    if (!(audit.elapsed_s+dt > audit.elapsed_s && std::isfinite(audit.elapsed_s+dt))) invalid();
    prefetch(dt);

    // 所有内部面与共享面都只产生一次候选体积。同一供方的全部面合并排空限额。
    independent(pool,wet_faces,[dt](Face &f) {
        if (f.dynamic) {
            f.trial=f.flux.discharge*dt;
            return;
        }
        if (f.p.area_m2 == 0.0) return;
        const auto &e = *f.link;
        // 对相通的湿区，用已接受通量的散度预估半步压力。均匀流散度为零；
        // 顶托水域的长波随时间衰减，不会在低速 Manning 摩阻下反复来回振荡。
        const bool coupled=f.a && f.b && f.a->volume>f.held_a && f.b->volume>f.held_b;
        const auto pressure=[&](const Zone *z) {
            if (!z) return 0.;
            return z->level.stage_m+(coupled?.5*dt*(z->net_flow+z->supply-z->pump)/z->level.surface_m2:0.);
        };
        const double q = macro_flux(e,f.p,pressure(f.a),pressure(f.b),
                                    f.q,dt,gravity);
        if (!std::isfinite(q)) {f.trial=q;return;}
        Zone *donor = q > 0.0 ? f.a : f.b;
        if (!donor || donor->level.stage_m <= e.profile.opening(q>0.)) return;
        const double mobile = donor->volume - (q > 0.0 ? f.held_a : f.held_b);
        if (mobile <= 0.0) return;
        double rate=std::abs(q);
        // 斜槽尾段受回水顶托时，不可按下游宽水面把上游一整段槽水抽空。
        // 只有面流速和整段排空速度都超过供侧可达波前才限流。斜穿狭口仅有
        // 少量接触湿带时，不把局部断面当成整段平均断面。水平库仍由原水头控制。
        const double wet=q>0.?f.p.wet_a_m2:f.p.wet_b_m2;
        // 亚临界段两侧特征均可越面，原局部惯性压差负责回水。
        // 只有整个断面超临界时，才需要排除收侧水柱对顺坡出流的虚假贡献。
        const double wave2=gravity*std::max(f.p.max_ha,f.p.max_hb);
        if (f.a && f.b && donor->bed->datum && wet<f.p.area_m2 &&
                rate*rate>wave2*f.p.area_m2*f.p.area_m2) {
            const auto *receiver=q>0.?f.b:f.a;
            const double drop=std::max(0.,donor->level.stage_m-std::max(e.profile.opening(q<0.),receiver->level.stage_m));
            const double u=f.q/f.p.area_m2;
            const double speed=std::sqrt(u*u+2.*gravity*drop)+2.*std::sqrt(gravity*(q>0.?f.p.max_ha:f.p.max_hb));
            rate=std::min(rate,std::max(wet,mobile/e.distance_m)*speed);
        }
        const double amount = std::min(rate*dt,mobile);
        f.trial = std::copysign(amount,q);
    });
    if (!drains.empty()) propose_drains(dt);
    for (auto *f:wet_faces) if (f->trial!=0.) {
        if (!std::isfinite(f->trial)) invalid();
        (f->trial>0.?f->a:f->b)->demand+=std::abs(f->trial);
    }
    independent(pool,active,[](Zone &z) {
        z.scale = z.demand > 0.0 ? std::min(1.0,0.9*z.volume/z.demand) : 1.0;
    });

    auto next = audit;
    auto sums = correction;
    for (auto face : wet_faces) {
        auto &f = *face;
        if (f.trial!=0.) f.trial *= (f.trial > 0.0 ? f.a : f.b)->scale;
        if (f.dynamic) f.transport(dt);
        if (f.trial == 0.0) continue;
        if (f.a) f.a->next -= f.trial;
        if (f.b) f.b->next += f.trial;
        if (f.shaft) for (size_t j=0;j<f.link->profile.bands().size();++j)
            outlets[f.outlet+j].flow_m3s*=(f.a?f.a:f.b)->scale;
    }

    if (!drains.empty()) prepare_drains(dt);
    for (auto *zone : active) {
        auto &z = *zone;
        if (z.detailed()) continue;
        if (z.next == 0.0 && z.supply == 0.0 && !z.bed->receives()) continue;
        const double hydro=plan.supply(z);
        const double in = dt*z.supply;
        z.next += hydro+in;
        const double pump = std::min(z.next,dt*z.pump);
        if (pump>0 && z.next>0) {
            const double keep=(z.next-pump)/z.next;
            z.mx*=keep; z.mz*=keep;
        }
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
    plan.verify();
    for (const auto &guard:guards) {
        guard->protected_s+=dt;
        const double fine=next.fine_current_m3;
        guard->subcycle(dt,pool,faces,guard->edges,outlets,next,sums);
        next.fine_current_m3=fine;
    }
    if (patch) patch->subcycle(dt,pool,faces,interfaces,outlets,next,sums);
    if (!drains.empty()) settle_drains(dt);
    if (!conduits.state.active.empty()) exchange_conduits(dt,next);
    for (auto &guard:guards) restrict_guard(*guard);
    for (auto &lake:lakes) lake.project(dt);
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
    advance_flight(dt);
    expire_shapes();
    bool released=false;
    for (size_t i=guards.size();i>0;--i) if (guards[i-1]->settled(dt,audit.elapsed_s,outlets,faces)) {
        release_guard(i-1,true);
        released=true;
    }
    if (released) distribute_works();
    accept_sources(std::move(plan));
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
        if (!z.detailed()) return &z;
        auto *owner_patch=z.fine?patch.get():z.guarded;
        return &owner_patch->solver->cells().at(owner_patch->index(p.x,p.z));
    };
    std::map<const void *,int> sharing;
    for (const auto &[id,c]:conduits.state.active)
        for (const auto &p:c.portals) if (!p.drain) ++sharing[owner_id(p)];
    DamBedSampler bed(*cache.terrain().bed,*works);
    const auto read=[&](const ConduitPortal &p,double invert) {
        const double count=sharing.at(owner_id(p));
        auto &z=owner(p);
        if (z.detailed()) {
            auto *owner_patch=z.fine?patch.get():z.guarded;
            const auto k=owner_patch->index(p.x,p.z);
            const double bottom=owner_patch->solver->bed().at(k).bed_y;
            const double h=owner_patch->solver->cells().at(k).h;
            return SurfacePort{bottom,bottom+h,dx*dx*std::max(0.,h-std::max(0.,invert-bottom))/count};
        }
        const auto center=[](double v){return dx*(std::floor(v/dx)+.5);};
        const double bottom=bed.sample_cell(center(p.x),center(p.z),dx).bed_y;
        const int site=blocks.at(z.key).tile->site_at(p.x,p.z);
        const double stage=z.bed->stage(z.bed->storage.level(z.next).stage_m,site);
        return SurfacePort{bottom,std::max(stage,bottom),
            std::max(0.,z.next-z.bed->storage.volume(z.bed->parameter(std::max(invert,bottom),site)))/count};
    };
    const auto write=[&](const ConduitPortal &p,double volume) {
        auto &z=owner(p);
        if (z.detailed()) {
            auto *owner_patch=z.fine?patch.get():z.guarded;
            owner_patch->level_checked=owner_patch->still=false;
            auto &solver=*owner_patch->solver;
            auto &s=solver.cells_.at(owner_patch->index(p.x,p.z));
            const double h=s.h+volume/(dx*dx);
            if (!(h>=0 && std::isfinite(h))) throw std::domain_error("CND1 invalid fine transfer");
            if (volume<0 && s.h>0) { s.hu*=h/s.h; s.hv*=h/s.h; }
            s.h=h;
            solver.audit_.current_m3+=volume;
            solver.audit_.exchange_m3+=volume;
            if (z.fine) {
                next.fine_current_m3=solver.audit_.current_m3;
                if (!time_model.graph.nodes.empty()) time_model.graph.nodes[z.fold_index].volume+=volume;
            }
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
    for (auto *z:active) if (!z->fine && z->awake && z->next>0. && !z->opened) open(*z);
    independent(pool,active,[this,dt](Zone &z) {
        if (z.detailed()) return;
        if (z.compiled) {
            const double dh=std::abs(z.next-z.volume)/std::max(4.,z.level.surface_m2);
            if (dh>.02) {z.awake=false;z.opened=false;z.compiled=false;z.distance_m=cell_m;}
            if (z.volume!=z.next) {
                z.evolved=true;
                z.volume=z.next;
                z.level=z.bed->storage.level(z.volume);
                if (!z.volume) z.velocity={};
            }
            return;
        }
        z.velocity = {};
        if (const auto &r=z.bed->river; r && z.next>0) {
            const auto &d=z.bed->datum;
            const double weight=d?d->weight(z.level.stage_m):0.;
            // P_s=V u_s=L Q。段内水面坡度与两端压力跳跃分开求积。
            const double impulse=dt*gravity*z.volume*r->slope*weight;
            State p{z.next,z.mx+impulse*r->tx,z.mz+impulse*r->tz};
            r->resist(p,z.level.stage_m,weight,gravity,dt);
            const double u=(p.hu*r->tx+p.hv*r->tz)/z.next;
            z.velocity={u*r->tx,u*r->tz,1.,1.};
        }
        if (z.volume==z.next && z.basin<0) return;
        z.evolved=true;
        z.volume=z.next;
        z.level=z.bed->storage.level(z.volume);
        if (z.basin>=0 && !lakes[z.basin].disturbed && z.volume>0) z.level.stage_m=lakes[z.basin].buffer.stage;
    });
    for (auto face : wet_faces) {
        auto &f = *face;
        const auto &e = *f.link;
        f.q = f.trial/dt;
        if (f.q != 0.0 && sparse) for (auto *z : {f.a,f.b}) if (z && !z->awake)
            z->distance_m = z->distance_m > 0.0 ? std::min(z->distance_m,e.distance_m) : e.distance_m;
        const double area=f.dynamic ? f.flux.area : f.p.area_m2;
        if (area>0) for (auto z : {f.a,f.b}) if (z && !z->bed->river &&
                (z->basin<0 || lakes[z->basin].disturbed) && z->level.stage_m > e.profile.opening(z==f.a))
            z->velocity.add(e.along_x,f.q,area);
        if (f.a && f.b) continue;
        // 用各带临界出流的占比分解已限流的外排。
        size_t k = f.outlet;
        const double head = f.head;
        for (const auto &band : e.profile.bands()) {
            auto &o = outlets[k++];
            const double h=std::max(0.,e.profile.local(f.a!=nullptr,band,head)-band.sill_m);
            if (!f.shaft) o.flow_m3s = f.p.critical_area>0. ? std::abs(f.q)*band.width_m*h*std::sqrt(h)/f.p.critical_area : 0.;
            o.measured=o.flow_m3s>0. || (f.a?f.a:f.b)->bed->modified;
            o.volume_m3 += o.flow_m3s*dt;
            if (o.flow_m3s>0) {
                emit_rim(o,band.width_m,h,f.exit_vx,f.exit_vz,audit.elapsed_s,dt,o.flow_m3s*dt);
            }
        }
    }
    for (const auto &r : interfaces) {
        auto &f = faces[r.exchange.link];
        auto *outer = r.exchange.fine_on_positive_side ? f.a : f.b;
        if (!outer->awake && f.q != 0.0) seed(*outer);
        if (!outer->bed->river && (outer->basin<0 || lakes[outer->basin].disturbed) && outer->level.stage_m > f.link->profile.opening(outer==f.a)) {
            const double dry=-std::numeric_limits<double>::infinity();
            const double a=f.link->profile.at(outer==f.a ? outer->level.stage_m : dry,
                                              outer==f.b ? outer->level.stage_m : dry).area_m2;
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
    if (domain_->drains_dirty) domain_->rebuild_drains();
}

MacroStep TiledMacroWater::step(double limit, const std::vector<WaterPoint> &points,
                               const std::vector<WaterRegion> &regions) {
    if (!(limit > 0.0 && std::isfinite(limit))) throw std::invalid_argument("SWE: invalid time limit");
    // 显式 step 是对拍用全展开入口。不能把观察窗的编译证书带进参考轨。
    if (!domain_->time_model.graph.nodes.empty() || !points.empty() || !regions.empty()) {
        if (!domain_->time_model.graph.nodes.empty()) {
            for (auto &[key,b]:domain_->blocks) for (auto &z:b.zones) z.compiled=false;
        }
        domain_->invalidate_time();
    }
    if (domain_->dormant && (domain_->audit.flight_m3>0 || !domain_->flight.foam.empty() || domain_->cache.terrain().overlay || !domain_->conduits.state.active.empty())) wake();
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
        if (!domain_->drains.empty() && !domain_->guards.empty()) {
            domain_->release_guards();
            domain_->distribute_works();
        }
        domain_->sources(points,regions);
        result.dt = domain_->advance(limit);
    }
    return result;
}

void TiledMacroWater::watch_cells(const std::vector<int> &sites) {
    if (!domain_->patch) throw std::logic_error("no active water window");
    auto &s=*domain_->patch->solver;
    s.meters_.clear();
    for (int i:sites) {
        if (i<0 || size_t(i)>=s.cells_.size()) throw std::out_of_range("water meter");
        s.meters_.push_back({i});
    }
}

// 32 m 控制体包含格内全部洼地。区间净出入使用已限额的面通量，不重复算内部鞍点。
TiledMacroWater::ZoneMeter TiledMacroWater::measure_zone(double x,double z,double dt) const {
    const auto &d=*domain_;
    const auto &b=d.blocks.at(TileKey::at(x,z));
    const int cell=int((z-b.tile->grid().north_m)/cell_m)*cells+int((x-b.tile->grid().west_m)/cell_m);
    const auto ids=b.tile->zone_range(cell);
    const auto &terrain=d.cache.terrain();
    ZoneMeter m;
    double rain=0,runoff=0;
    if (dt>0 && terrain.hydro) {
        const auto &input=*terrain.hydro;
        const auto &id=input.identity();
        const double t=id.start_day*input.day_seconds+id.start_seconds+
            terrain.reference_s.value_or(d.audit.elapsed_s-dt);
        const double span_s=terrain.reference_s ? 1. : dt;
        const auto h=input.integrate(t,t+span_s);
        rain=h.rain_mm*.001*dt/span_s;
        if (input.area().effective_m2>0) runoff=h.runoff_m3()*dt/span_s/input.area().effective_m2;
    }
    for (int i=ids.first;i<ids.second;++i) {
        const auto &a=b.zones[i];
        if (a.fine) throw std::logic_error("fine water has its own meter");
        m.volume+=a.volume;
        if (dt>0) (a.basin_exchange>0?m.in:m.out)+=std::abs(a.basin_exchange);
        m.local+=runoff*a.bed->effective_m2+rain*a.bed->lake_m2;
        for (const auto &part:a.bed->local) if (dt>0) {
            const auto &q=d.local_flux.at(part.index);
            m.local+=q.volume(part.land,false)+q.volume(part.lake,true);
        }
        for (auto j:a.incident) {
            const auto &f=d.faces[j];
            if (f.q==0 || !dt) continue;
            const auto *other=f.a==&a?f.b:f.a;
            const double v=(f.a==&a?f.q:-f.q)*dt;
            if (!other) {m.rim+=v;continue;}
            if (!(other->key==a.key && other->bed->cell==cell))
                (v>0 ? m.out:m.in)+=std::abs(v);
            // 面控制体各侧分摊一半长度。限额后的宏观阻力为等效估计。
            if (other->fine || f.p.area_m2<=0 || f.p.radius_m<=0) continue;
            const double u=f.q/f.p.area_m2,nm=f.p.manning_n;
            const double loss=gravity*nm*nm*std::abs(u)*u/std::pow(f.p.radius_m,4./3.);
            const double impulse=.5*dt*f.link->distance_m*f.p.area_m2*loss;
            (f.link->along_x?m.drag_x:m.drag_z)-=impulse;
            m.dissipation+=impulse*u;
        }
    }
    return m;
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
    if (zone.detailed()) {
        const auto &patch = *(zone.fine?domain_->patch.get():zone.guarded);
        const auto k = patch.index(x,z);
        const auto &s = patch.solver->cells()[k];
        const double y = patch.solver->bed()[k].bed_y;
        return MacroReading{key,i,zone.bed->cell,y,y+s.h,s.h,s.h>0 ? s.hu/s.h : 0.0,s.h>0 ? s.hv/s.h : 0.0};
    }
    const auto &sampler = *domain_->cache.terrain().bed;
    if (sampler.terrain_version() != it->second.tile->terrain_version())
        throw std::runtime_error("SWE: stale terrain query");
    const auto bed = DamBedSampler(sampler,*domain_->works).sample_cell(dx*std::floor(x/dx)+dx/2,dx*std::floor(z/dx)+dx/2,dx);
    if (zone.shape) {
        const auto q=zone.shape->at(ZoneDatum::index(it->second.tile->site_at(x,z)),
                                    zone.volume,zone.velocity.vx(),zone.velocity.vz());
        return MacroReading{key,i,zone.bed->cell,bed.bed_y,bed.bed_y+q.h,q.h,q.h?q.hu/q.h:0.,q.h?q.hv/q.h:0.};
    }
    const double stage=zone.bed->stage(zone.level.stage_m,it->second.tile->site_at(x,z));
    const double h = std::max(0.0,stage-bed.bed_y);
    const auto *d=zone.bed->datum.get();
    return MacroReading{key,i,zone.bed->cell,bed.bed_y,stage,h,h > 0 ? zone.velocity.vx() : 0.0,
                        h > 0 ? zone.velocity.vz() : 0.0,zone.level.stage_m,d?d->weight(zone.level.stage_m):0.,
                        d?d->points[ZoneDatum::index(it->second.tile->site_at(x,z))].delta:0.};
}

const std::vector<RimOutlet> &TiledMacroWater::outlets() const { return domain_->outlets; }
double TiledMacroWater::macro_discharge(double coordinate,bool along_x) const {
    double total=0.;
    for (const auto &f:domain_->faces) {
        if (!f.a || !f.b || f.link->along_x!=along_x || f.link->distance_m!=cell_m) continue;
        const int k=f.link->profile.bands().front().a;
        const double edge=along_x ? f.a->key.west()+dx*(k%n+1) : f.a->key.north()+dx*(k/n+1);
        if (edge==coordinate) total+=f.q;
    }
    return total;
}
bool TiledMacroWater::owned_by_fine(TileKey key,int cell) const {
    return domain_->blocks.at(key).owned_by_fine.test(cell);
}
const std::vector<TileInterface> &TiledMacroWater::interfaces() const { return domain_->interfaces; }

} // namespace swe
