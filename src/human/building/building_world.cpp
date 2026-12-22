#include "building_world.h"

#include <algorithm>
#include <cmath>
#include <queue>
#include <unordered_set>

#include "human/shared/binary_codec.h"

namespace human::building {

namespace {

constexpr uint32_t BUILDING_LEDGER_MAGIC = 0x314C4248u; // "HBL1"
constexpr RegionId EXTERIOR_REGION_BIT = 0x80000000u;

// 室外 32 m 区块的确定性 RegionId（与室内 RoomId [1 .. 0x7FFFFFFF] 互不冲突，无需全局重建编号！）
RegionId make_exterior_region_id(Chunk2 p_chunk) noexcept {
    const uint32_t ux = static_cast<uint32_t>(static_cast<int16_t>(p_chunk.cx)) & 0x7FFFu;
    const uint32_t uz = static_cast<uint32_t>(static_cast<uint16_t>(p_chunk.cz)) & 0xFFFFu;
    return EXTERIOR_REGION_BIT | (ux << 16) | uz;
}

GridCell3 step_cell(GridCell3 p_cell, CardinalDir p_dir) noexcept {
    switch (p_dir) {
        case CardinalDir::North: return GridCell3{ p_cell.gx, p_cell.gz - 1, p_cell.story };
        case CardinalDir::East:  return GridCell3{ p_cell.gx + 1, p_cell.gz, p_cell.story };
        case CardinalDir::South: return GridCell3{ p_cell.gx, p_cell.gz + 1, p_cell.story };
        case CardinalDir::West:  return GridCell3{ p_cell.gx - 1, p_cell.gz, p_cell.story };
    }
    return p_cell;
}

void wall_world_midpoint(WallEdgeKey p_key, double p_base_y, double &r_x, double &r_y, double &r_z) noexcept {
    r_y = p_base_y + static_cast<double>(p_key.story) * STORY_H_M;
    if (p_key.axis == WallAxis::NorthEdge) {
        r_x = (static_cast<double>(p_key.gx) + 0.5) * CELL_M;
        r_z = static_cast<double>(p_key.gz) * CELL_M;
    } else {
        r_x = static_cast<double>(p_key.gx) * CELL_M;
        r_z = (static_cast<double>(p_key.gz) + 0.5) * CELL_M;
    }
}

void adjacent_cells_of_wall(WallEdgeKey p_key, GridCell3 &r_neg, GridCell3 &r_pos) noexcept {
    if (p_key.axis == WallAxis::NorthEdge) {
        r_neg = GridCell3{ p_key.gx, p_key.gz - 1, p_key.story };
        r_pos = GridCell3{ p_key.gx, p_key.gz, p_key.story };
    } else {
        r_neg = GridCell3{ p_key.gx - 1, p_key.gz, p_key.story };
        r_pos = GridCell3{ p_key.gx, p_key.gz, p_key.story };
    }
}

} // namespace

const CellPiece *BuildingWorld::find_cell(GridCell3 p_cell) const noexcept {
    const auto it = cells_.find(p_cell);
    return it != cells_.end() ? &it->second : nullptr;
}

const EdgeWallPiece *BuildingWorld::find_wall(WallEdgeKey p_key) const noexcept {
    const auto it = walls_.find(p_key);
    return it != walls_.end() ? &it->second : nullptr;
}

const EdgeWallPiece *BuildingWorld::find_cell_side_wall(GridCell3 p_cell, CardinalDir p_side) const noexcept {
    return find_wall(edge_of_cell_side(p_cell, p_side));
}

const Facility *BuildingWorld::find_facility(FacilityId p_id) const noexcept {
    const auto it = facilities_.find(p_id);
    return it != facilities_.end() ? &it->second : nullptr;
}

RoomId BuildingWorld::room_at(GridCell3 p_cell) const noexcept {
    const auto it = cell_to_room_.find(p_cell);
    return it != cell_to_room_.end() ? it->second : 0;
}

RegionId BuildingWorld::region_at(GridCell3 p_cell) const noexcept {
    const RoomId rid = room_at(p_cell);
    if (rid != 0) {
        return rid;
    }
    const Chunk2 ch = chunk_of_cell(p_cell.gx, p_cell.gz);
    const RegionId ext = portal_graph_.exterior_region_for_chunk(ch);
    return ext != 0 ? ext : make_exterior_region_id(ch);
}

const RecognizedRoom *BuildingWorld::find_room(RoomId p_id) const noexcept {
    const auto it = rooms_.find(p_id);
    return it != rooms_.end() ? &it->second : nullptr;
}

const RecognizedSuite *BuildingWorld::find_suite(SuiteId p_id) const noexcept {
    const auto it = suites_.find(p_id);
    return it != suites_.end() ? &it->second : nullptr;
}

std::vector<Chunk2> BuildingWorld::take_dirty_mesh_chunks() {
    std::vector<Chunk2> out(dirty_mesh_chunks_.begin(), dirty_mesh_chunks_.end());
    dirty_mesh_chunks_.clear();
    return out;
}

void BuildingWorld::mark_topology_dirty_cell(GridCell3 p_cell) {
    const Chunk2 c = chunk_of_cell(p_cell.gx, p_cell.gz);
    dirty_topology_chunks_.insert(c);
    dirty_mesh_chunks_.insert(c);
}

void BuildingWorld::mark_topology_dirty_wall(WallEdgeKey p_wall) {
    GridCell3 a{}, b{};
    adjacent_cells_of_wall(p_wall, a, b);
    mark_topology_dirty_cell(a);
    mark_topology_dirty_cell(b);
}

void BuildingWorld::spill_items_to_debris(GridCell3 p_cell, double p_base_y, std::map<std::string, double> &r_items,
        double p_keep_cap, BuildingFlushReport &r_report) {
    double total = 0.0;
    for (const auto &kv : r_items) {
        if (kv.second > 0.0) {
            total += kv.second;
        }
    }
    const double keep = std::max(0.0, p_keep_cap);
    if (total <= keep + 1e-9) {
        return;
    }
    const double keep_ratio = total > 1e-12 ? (keep / total) : 0.0;
    DebrisPile pile;
    pile.id = next_debris_id_++;
    pile.cell = p_cell;
    pile.base_y_m = p_base_y;
    for (auto it = r_items.begin(); it != r_items.end();) {
        const double amt = std::max(0.0, it->second);
        const double kept = amt * keep_ratio;
        const double spilled = amt - kept;
        if (spilled > 1e-9) {
            pile.items[it->first] += spilled;
        }
        if (kept <= 1e-9) {
            it = r_items.erase(it);
        } else {
            it->second = kept;
            ++it;
        }
    }
    if (pile.total_amount() > 1e-9) {
        debris_piles_.emplace(pile.id, std::move(pile));
        dirty_mesh_chunks_.insert(chunk_of_cell(p_cell.gx, p_cell.gz));
        ++r_report.spilled_debris_piles;
    }
}

bool BuildingWorld::apply_one_deferred(const BuildingCommand &p_cmd, BuildingFlushReport &r_immediate) {
    switch (p_cmd.kind) {
        case BuildingCommandKind::SetCellPiece: {
            CellPiece incoming = p_cmd.cell_piece;
            incoming.floor_health = std::clamp(incoming.floor_health, 0.0f, 1.0f);
            incoming.roof_health = std::clamp(incoming.roof_health, 0.0f, 1.0f);
            cells_[incoming.cell] = incoming;
            chunk_cells_[chunk_of_cell(incoming.cell.gx, incoming.cell.gz)].insert(incoming.cell);
            mark_topology_dirty_cell(incoming.cell);
            return true;
        }
        case BuildingCommandKind::RemoveCellPiece: {
            const auto it = cells_.find(p_cmd.target_cell);
            if (it == cells_.end()) {
                return false;
            }
            const Chunk2 ch = chunk_of_cell(p_cmd.target_cell.gx, p_cmd.target_cell.gz);
            cells_.erase(it);
            if (auto cit = chunk_cells_.find(ch); cit != chunk_cells_.end()) {
                cit->second.erase(p_cmd.target_cell);
                if (cit->second.empty()) chunk_cells_.erase(cit);
            }
            mark_topology_dirty_cell(p_cmd.target_cell);
            return true;
        }
        case BuildingCommandKind::SetWallPiece: {
            EdgeWallPiece incoming = p_cmd.wall_piece;
            if (incoming.kind == WallKind::None) {
                const auto it = walls_.find(incoming.key);
                if (it == walls_.end()) return false;
                const Chunk2 ch = chunk_of_cell(incoming.key.gx, incoming.key.gz);
                walls_.erase(it);
                if (auto wit = chunk_walls_.find(ch); wit != chunk_walls_.end()) {
                    wit->second.erase(incoming.key);
                    if (wit->second.empty()) chunk_walls_.erase(wit);
                }
                mark_topology_dirty_wall(incoming.key);
                return true;
            }
            incoming.health = std::clamp(incoming.health, 0.0f, 1.0f);
            walls_[incoming.key] = incoming;
            chunk_walls_[chunk_of_cell(incoming.key.gx, incoming.key.gz)].insert(incoming.key);
            mark_topology_dirty_wall(incoming.key);
            return true;
        }
        case BuildingCommandKind::RemoveWallPiece: {
            const auto it = walls_.find(p_cmd.target_wall);
            if (it == walls_.end()) {
                return false;
            }
            const Chunk2 ch = chunk_of_cell(p_cmd.target_wall.gx, p_cmd.target_wall.gz);
            walls_.erase(it);
            if (auto wit = chunk_walls_.find(ch); wit != chunk_walls_.end()) {
                wit->second.erase(p_cmd.target_wall);
                if (wit->second.empty()) chunk_walls_.erase(wit);
            }
            mark_topology_dirty_wall(p_cmd.target_wall);
            return true;
        }
        case BuildingCommandKind::DamageWall: {
            const auto it = walls_.find(p_cmd.target_wall);
            if (it == walls_.end() || !(p_cmd.damage_amount > 0.0f)) {
                return false;
            }
            const WallKind before = it->second.effective_kind();
            it->second.health = std::max(0.0f, it->second.health - p_cmd.damage_amount);
            if (it->second.health <= 0.0f) {
                it->second.kind = WallKind::BreachHole;
            }
            dirty_mesh_chunks_.insert(chunk_of_cell(p_cmd.target_wall.gx, p_cmd.target_wall.gz));
            if (it->second.effective_kind() != before) {
                mark_topology_dirty_wall(p_cmd.target_wall);
            }
            return true;
        }
        case BuildingCommandKind::DamageCell: {
            const auto it = cells_.find(p_cmd.target_cell);
            if (it == cells_.end() || !(p_cmd.damage_amount > 0.0f)) {
                return false;
            }
            if (p_cmd.damage_roof) {
                const bool was_intact = it->second.intact_roof();
                it->second.roof_health = std::max(0.0f, it->second.roof_health - p_cmd.damage_amount);
                if (it->second.intact_roof() != was_intact) {
                    mark_topology_dirty_cell(p_cmd.target_cell);
                }
            } else {
                const bool was_intact = it->second.intact_floor();
                it->second.floor_health = std::max(0.0f, it->second.floor_health - p_cmd.damage_amount);
                if (it->second.intact_floor() != was_intact) {
                    mark_topology_dirty_cell(p_cmd.target_cell);
                }
            }
            dirty_mesh_chunks_.insert(chunk_of_cell(p_cmd.target_cell.gx, p_cmd.target_cell.gz));
            return true;
        }
        case BuildingCommandKind::SetDoorLock: {
            // 铁律 3.2：动态门锁与昼夜打烊绝不修改门户图拓扑、绝不标脏 32 m 房间拓扑！
            const auto it = walls_.find(p_cmd.target_wall);
            if (it == walls_.end() || it->second.lock_mode == p_cmd.lock_mode) {
                return false;
            }
            it->second.lock_mode = p_cmd.lock_mode;
            dirty_mesh_chunks_.insert(chunk_of_cell(p_cmd.target_wall.gx, p_cmd.target_wall.gz));
            pending_lock_changes_.push_back(p_cmd.target_wall);
            return true;
        }
        case BuildingCommandKind::UpsertFacility: {
            Facility incoming = p_cmd.facility;
            if (incoming.id == 0) {
                incoming.id = p_cmd.target_facility_id;
            }
            if (incoming.id == 0) {
                return false;
            }
            if (const auto old = facilities_.find(incoming.id); old != facilities_.end()) {
                const Chunk2 och = chunk_of_cell(old->second.anchor_cell.gx, old->second.anchor_cell.gz);
                if (auto fit = chunk_facilities_.find(och); fit != chunk_facilities_.end()) {
                    fit->second.erase(incoming.id);
                }
                mark_topology_dirty_cell(old->second.anchor_cell);
            }
            const Chunk2 nch = chunk_of_cell(incoming.anchor_cell.gx, incoming.anchor_cell.gz);
            chunk_facilities_[nch].insert(incoming.id);
            mark_topology_dirty_cell(incoming.anchor_cell);
            facilities_[incoming.id] = std::move(incoming);
            return true;
        }
        case BuildingCommandKind::RemoveFacility: {
            const auto it = facilities_.find(p_cmd.target_facility_id);
            if (it == facilities_.end()) {
                return false;
            }
            GridCell3 drop_cell = it->second.anchor_cell;
            double base_y = it->second.base_y_m;
            std::map<std::string, double> remaining = it->second.stocks;
            const Chunk2 ch = chunk_of_cell(drop_cell.gx, drop_cell.gz);
            facilities_.erase(it);
            if (auto fit = chunk_facilities_.find(ch); fit != chunk_facilities_.end()) {
                fit->second.erase(p_cmd.target_facility_id);
                if (fit->second.empty()) chunk_facilities_.erase(fit);
            }
            spill_items_to_debris(drop_cell, base_y, remaining, 0.0, r_immediate);
            mark_topology_dirty_cell(drop_cell);
            return true;
        }
        case BuildingCommandKind::AdjustFacilityStock: {
            const auto it = facilities_.find(p_cmd.target_facility_id);
            if (it == facilities_.end() || p_cmd.stock_item.empty() || !std::isfinite(p_cmd.stock_delta) ||
                    std::abs(p_cmd.stock_delta) < 1e-12) {
                return false;
            }
            Facility &fac = it->second;
            const double cur = fac.stock_of(p_cmd.stock_item);
            if (p_cmd.stock_delta > 0.0) {
                const double add = std::min(p_cmd.stock_delta, fac.free_capacity());
                if (add <= 1e-12) return false;
                fac.stocks[p_cmd.stock_item] = cur + add;
            } else {
                const double next = std::max(0.0, cur + p_cmd.stock_delta);
                if (std::abs(next - cur) <= 1e-12) return false;
                if (next <= 1e-12) fac.stocks.erase(p_cmd.stock_item);
                else fac.stocks[p_cmd.stock_item] = next;
            }
            return true;
        }
        case BuildingCommandKind::ClearDebrisPile: {
            const auto it = debris_piles_.find(p_cmd.target_debris_id);
            if (it == debris_piles_.end()) {
                return false;
            }
            dirty_mesh_chunks_.insert(chunk_of_cell(it->second.cell.gx, it->second.cell.gz));
            debris_piles_.erase(it);
            return true;
        }
        case BuildingCommandKind::ClearAll: {
            if (empty()) {
                return false;
            }
            for (const auto &kv : chunk_cells_) dirty_mesh_chunks_.insert(kv.first);
            for (const auto &kv : chunk_walls_) dirty_mesh_chunks_.insert(kv.first);
            cells_.clear();
            walls_.clear();
            facilities_.clear();
            debris_piles_.clear();
            chunk_cells_.clear();
            chunk_walls_.clear();
            chunk_facilities_.clear();
            chunk_portals_.clear();
            dirty_topology_chunks_.clear();
            pending_lock_changes_.clear();
            chunk_rooms_.clear();
            rooms_.clear();
            cell_to_room_.clear();
            suites_.clear();
            portal_graph_.clear();
            ++topology_generation_;
            return true;
        }
    }
    return false;
}

BuildingFlushReport BuildingWorld::apply(const BuildingCommand &p_cmd, bool p_flush_now) {
    return apply_batch({ p_cmd }, p_flush_now);
}

BuildingFlushReport BuildingWorld::apply_batch(const std::vector<BuildingCommand> &p_cmds, bool p_flush_now) {
    BuildingFlushReport report;
    for (const BuildingCommand &cmd : p_cmds) {
        if (apply_one_deferred(cmd, report)) {
            ++revision_;
            pending_deltas_.push_back(BuildingDeltaRecord{ revision_, cmd });
        }
    }
    report.revision = revision_;
    report.topology_generation = topology_generation_;
    if (p_flush_now) {
        BuildingFlushReport flushed = flush_dirty();
        flushed.spilled_debris_piles += report.spilled_debris_piles;
        return flushed;
    }
    return report;
}

void BuildingWorld::solve_chunks_incremental(const std::set<Chunk2> &p_target_chunks, BuildingFlushReport &r_report) {
    // 1. 脏块局部重判域（active_zone）：默认仅重扫脏块本身；仅当脏块边缘格存在跨块构件或跨块大房间时才按需拉入相邻 32 m 块！
    std::set<Chunk2> active_zone = p_target_chunks;
    for (const Chunk2 &dc : p_target_chunks) {
        const int32_t x_lo = dc.cx * CHUNK_CELLS, x_hi = x_lo + CHUNK_CELLS - 1;
        const int32_t z_lo = dc.cz * CHUNK_CELLS, z_hi = z_lo + CHUNK_CELLS - 1;
        if (const auto cit = chunk_cells_.find(dc); cit != chunk_cells_.end()) {
            for (const GridCell3 &gc : cit->second) {
                if (gc.gx == x_lo) active_zone.insert(Chunk2{ dc.cx - 1, dc.cz });
                if (gc.gx == x_hi) active_zone.insert(Chunk2{ dc.cx + 1, dc.cz });
                if (gc.gz == z_lo) active_zone.insert(Chunk2{ dc.cx, dc.cz - 1 });
                if (gc.gz == z_hi) active_zone.insert(Chunk2{ dc.cx, dc.cz + 1 });
            }
        }
        if (const auto wit = chunk_walls_.find(dc); wit != chunk_walls_.end()) {
            for (const WallEdgeKey &wk : wit->second) {
                if (wk.gx == x_lo) active_zone.insert(Chunk2{ dc.cx - 1, dc.cz });
                if (wk.gx == x_hi) active_zone.insert(Chunk2{ dc.cx + 1, dc.cz });
                if (wk.gz == z_lo) active_zone.insert(Chunk2{ dc.cx, dc.cz - 1 });
                if (wk.gz == z_hi) active_zone.insert(Chunk2{ dc.cx, dc.cz + 1 });
            }
        }
    }

    // 2. 仅驱逐主属区块在 active_zone 内或有任何成员格伸入 active_zone 的旧房间
    std::set<RoomId> evict_rooms;
    for (const Chunk2 &ch : active_zone) {
        if (auto it = chunk_rooms_.find(ch); it != chunk_rooms_.end()) {
            for (RoomId rid : it->second) {
                evict_rooms.insert(rid);
            }
        }
        if (auto cit = chunk_cells_.find(ch); cit != chunk_cells_.end()) {
            for (const GridCell3 &gc : cit->second) {
                if (RoomId rid = room_at(gc); rid != 0) {
                    evict_rooms.insert(rid);
                }
            }
        }
    }
    for (RoomId rid : evict_rooms) {
        const auto rit = rooms_.find(rid);
        if (rit == rooms_.end()) continue;
        const Chunk2 owner = chunk_of_cell(rit->second.cells.front().gx, rit->second.cells.front().gz);
        active_zone.insert(owner); // 确保跨块大房间的主属块也纳入重扫
    }
    for (const Chunk2 &ch : active_zone) {
        if (auto it = chunk_rooms_.find(ch); it != chunk_rooms_.end()) {
            for (RoomId rid : it->second) {
                evict_rooms.insert(rid);
            }
            chunk_rooms_.erase(it);
        }
    }
    for (RoomId rid : evict_rooms) {
        const auto rit = rooms_.find(rid);
        if (rit == rooms_.end()) continue;
        if (rit->second.suite_id != 0) {
            suites_.erase(rit->second.suite_id);
        }
        for (const GridCell3 &gc : rit->second.cells) {
            cell_to_room_.erase(gc);
        }
        portal_graph_.regions_.erase(rid);
        rooms_.erase(rit);
    }

    // 判断一格头顶是否有遮蔽（本层完好屋顶，或正上方 story + 1 有完好楼板）
    auto has_overhead_cover = [&](GridCell3 c, float &r_thermal_bonus) -> bool {
        const CellPiece *cp = find_cell(c);
        if (cp && cp->intact_roof()) {
            r_thermal_bonus = material_thermal_factor(cp->material);
            return true;
        }
        const CellPiece *upper = find_cell(GridCell3{ c.gx, c.gz, static_cast<int16_t>(c.story + 1) });
        if (upper && upper->intact_floor()) {
            r_thermal_bonus = material_thermal_factor(upper->material);
            return true;
        }
        return false;
    };

    // 3. 识别有顶空间（EnclosedIndoor 与 CoveredPorch）：仅扫描 active_zone 内的已建格
    std::set<GridCell3> visited_indoor;
    for (const Chunk2 &ch : active_zone) {
        const auto cit = chunk_cells_.find(ch);
        if (cit == chunk_cells_.end()) continue;
        for (const GridCell3 &seed : cit->second) {
            if (visited_indoor.count(seed) || cell_to_room_.count(seed)) {
                continue;
            }
            const CellPiece *seed_cp = find_cell(seed);
            float seed_th = 0.75f;
            if (!seed_cp || !seed_cp->intact_floor() || !has_overhead_cover(seed, seed_th)) {
                continue;
            }

            // 在有顶且未被实墙/门/窗/篱笆隔断的同层格内连通泛洪
            std::vector<GridCell3> comp;
            std::queue<GridCell3> q;
            q.push(seed);
            visited_indoor.insert(seed);
            bool all_sides_enclosed = true;
            bool has_breach = false;
            bool escaped_limit = false;
            double thermal_acc = 0.0;

            while (!q.empty()) {
                const GridCell3 cur = q.front();
                q.pop();
                comp.push_back(cur);
                if (comp.size() > MAX_INDOOR_ROOM_CELLS) {
                    escaped_limit = true;
                    break;
                }
                float th = 0.75f;
                has_overhead_cover(cur, th);
                thermal_acc += th;

                for (CardinalDir side : { CardinalDir::North, CardinalDir::East, CardinalDir::South, CardinalDir::West }) {
                    const EdgeWallPiece *w = find_cell_side_wall(cur, side);
                    if (w && w->effective_kind() != WallKind::None) {
                        if (w->effective_kind() == WallKind::BreachHole) {
                            has_breach = true;
                            all_sides_enclosed = false;
                        } else if (!w->encloses_indoor()) {
                            // 矮篱笆等不构成全封闭室内墙，降级为半敞廊棚
                            all_sides_enclosed = false;
                        }
                        // 有任何墙/门/窗/篱笆/破墙洞均作为房间分界边，不再跨过门或破洞合为同一房间
                        continue;
                    }
                    const GridCell3 nb = step_cell(cur, side);
                    const CellPiece *nb_cp = find_cell(nb);
                    float nb_th = 0.75f;
                    if (!nb_cp || !nb_cp->intact_floor() || !has_overhead_cover(nb, nb_th)) {
                        // 有顶格向无顶处完全敞开 -> 半敞廊棚（CoveredPorch）
                        all_sides_enclosed = false;
                        continue;
                    }
                    if (!visited_indoor.count(nb) && !cell_to_room_.count(nb)) {
                        visited_indoor.insert(nb);
                        q.push(nb);
                    }
                }
            }

            if (escaped_limit || comp.empty()) {
                continue;
            }
            std::sort(comp.begin(), comp.end());
            const Chunk2 primary_owner = chunk_of_cell(comp.front().gx, comp.front().gz);
            if (!active_zone.count(primary_owner)) {
                continue;
            }

            RecognizedRoom room;
            room.id = next_room_id_++;
            room.kind = all_sides_enclosed ? RoomKind::EnclosedIndoor : RoomKind::CoveredPorch;
            room.story = seed.story;
            room.floor_y_m = seed_cp->floor_y();
            room.has_breach = has_breach;
            const float avg_th = static_cast<float>(thermal_acc / static_cast<double>(comp.size()));
            if (room.kind == RoomKind::EnclosedIndoor) {
                room.shield.rain_shield = 1.0f;
                room.shield.thermal_shield = avg_th;
                room.shield.security_shield = 1.0f;
            } else {
                room.shield.rain_shield = has_breach ? 0.80f : 0.88f;
                room.shield.thermal_shield = has_breach ? (avg_th * 0.35f) : 0.25f;
                room.shield.security_shield = has_breach ? 0.15f : 0.20f;
            }
            for (const GridCell3 &gc : comp) {
                cell_to_room_[gc] = room.id;
            }
            room.cells = std::move(comp);
            chunk_rooms_[primary_owner].push_back(room.id);
            rooms_.emplace(room.id, std::move(room));
            ++r_report.affected_rooms;
        }
    }

    // 4. 识别露天闭合院坪（OpenCourtyard）：仅从院墙/篱笆（WallKind::Fence）紧邻的无顶非室内格出发做有界泛洪，
    //    既杜绝普通房屋间的公共街巷被误判为私院，也使无篱笆区块的院坪扫描 0 开销！
    std::set<GridCell3> courtyard_seeds;
    for (const Chunk2 &ch : active_zone) {
        const auto wit = chunk_walls_.find(ch);
        if (wit == chunk_walls_.end()) continue;
        for (const WallEdgeKey &wk : wit->second) {
            const EdgeWallPiece *wp = find_wall(wk);
            if (!wp || wp->effective_kind() != WallKind::Fence) continue;
            GridCell3 a{}, b{};
            adjacent_cells_of_wall(wk, a, b);
            if (!cell_to_room_.count(a)) courtyard_seeds.insert(a);
            if (!cell_to_room_.count(b)) courtyard_seeds.insert(b);
        }
    }

    std::set<GridCell3> visited_yard;
    std::set<GridCell3> escaped_exterior_cache;
    for (const GridCell3 &seed : courtyard_seeds) {
        if (visited_yard.count(seed) || escaped_exterior_cache.count(seed) || cell_to_room_.count(seed)) {
            continue;
        }
        std::vector<GridCell3> comp;
        std::queue<GridCell3> q;
        q.push(seed);
        visited_yard.insert(seed);
        bool escaped_outside = false;
        bool has_breach = false;
        double base_y_ref = 0.0;
        bool have_base_y = false;

        while (!q.empty()) {
            const GridCell3 cur = q.front();
            q.pop();
            comp.push_back(cur);
            if (comp.size() > MAX_COURTYARD_ROOM_CELLS ||
                    std::abs(cur.gx - seed.gx) > 20 || std::abs(cur.gz - seed.gz) > 20) {
                escaped_outside = true;
                break;
            }
            if (const CellPiece *cp = find_cell(cur); cp && !have_base_y) {
                base_y_ref = cp->floor_y();
                have_base_y = true;
            }
            for (CardinalDir side : { CardinalDir::North, CardinalDir::East, CardinalDir::South, CardinalDir::West }) {
                const EdgeWallPiece *w = find_cell_side_wall(cur, side);
                if (w && w->effective_kind() != WallKind::None) {
                    if (!have_base_y) {
                        base_y_ref = w->base_y_m + static_cast<double>(cur.story) * STORY_H_M;
                        have_base_y = true;
                    }
                    if (w->encloses_courtyard()) {
                        continue; // 被院墙/房墙/院门挡住
                    }
                    if (w->effective_kind() == WallKind::BreachHole) {
                        has_breach = true;
                    }
                }
                const GridCell3 nb = step_cell(cur, side);
                if (escaped_exterior_cache.count(nb)) {
                    escaped_outside = true;
                    break;
                }
                if (const RoomId nb_rid = room_at(nb); nb_rid != 0) {
                    if (!have_base_y) {
                        if (const RecognizedRoom *rr = find_room(nb_rid)) {
                            base_y_ref = rr->floor_y_m;
                            have_base_y = true;
                        }
                    }
                    continue;
                }
                if (!visited_yard.count(nb)) {
                    visited_yard.insert(nb);
                    q.push(nb);
                }
            }
            if (escaped_outside) {
                break;
            }
        }

        if (escaped_outside || comp.empty()) {
            escaped_exterior_cache.insert(comp.begin(), comp.end());
            continue;
        }
        std::sort(comp.begin(), comp.end());
        const Chunk2 primary_owner = chunk_of_cell(comp.front().gx, comp.front().gz);
        if (!active_zone.count(primary_owner)) {
            continue;
        }

        RecognizedRoom yard;
        yard.id = next_room_id_++;
        yard.kind = RoomKind::OpenCourtyard;
        yard.story = seed.story;
        yard.floor_y_m = base_y_ref;
        yard.has_breach = has_breach;
        yard.shield.rain_shield = 0.0f;
        yard.shield.thermal_shield = 0.0f;
        yard.shield.security_shield = has_breach ? 0.25f : 0.65f;
        for (const GridCell3 &gc : comp) {
            cell_to_room_[gc] = yard.id;
        }
        yard.cells = std::move(comp);
        chunk_rooms_[primary_owner].push_back(yard.id);
        rooms_.emplace(yard.id, std::move(yard));
        ++r_report.affected_rooms;
    }

    // 5. 增量刷新 active_zone 内的门户边（PortalEdge）与 RegionNode，避免全岛重扫
    std::set<RegionId> touched_regions;
    auto ensure_room_region = [&](const RecognizedRoom &rm) -> RegionNode & {
        RegionNode &rn = portal_graph_.regions_[rm.id];
        if (rn.id == 0) {
            rn.id = rm.id;
            rn.is_exterior = false;
            rn.room_id = rm.id;
            rn.story = rm.story;
            double sx = 0.0, sz = 0.0;
            for (const GridCell3 &c : rm.cells) {
                sx += cell_center_x(c.gx);
                sz += cell_center_z(c.gz);
            }
            const double inv = rm.cells.empty() ? 0.0 : (1.0 / static_cast<double>(rm.cells.size()));
            rn.center_x = sx * inv;
            rn.center_y = rm.floor_y_m;
            rn.center_z = sz * inv;
        }
        return rn;
    };

    auto ensure_exterior_region = [&](Chunk2 ch) -> RegionNode & {
        const RegionId ext_id = make_exterior_region_id(ch);
        portal_graph_.exterior_chunk_regions_[{ ch.cx, ch.cz }] = ext_id;
        RegionNode &rn = portal_graph_.regions_[ext_id];
        if (rn.id == 0) {
            rn.id = ext_id;
            rn.is_exterior = true;
            rn.ext_chunk = ch;
            rn.center_x = (static_cast<double>(ch.cx) + 0.5) * CHUNK_M;
            rn.center_z = (static_cast<double>(ch.cz) + 0.5) * CHUNK_M;
            rn.center_y = 0.0;
            rn.connected_component_id = 1; // 公共室外地表连通主分量
        }
        return rn;
    };

    for (const Chunk2 &ch : active_zone) {
        if (auto pit = chunk_portals_.find(ch); pit != chunk_portals_.end()) {
            for (PortalId pid : pit->second) {
                const auto pe_it = portal_graph_.portals_.find(pid);
                if (pe_it == portal_graph_.portals_.end()) continue;
                for (RegionId reg_id : { pe_it->second.region_a, pe_it->second.region_b }) {
                    if (auto r_it = portal_graph_.regions_.find(reg_id); r_it != portal_graph_.regions_.end()) {
                        auto &vec = r_it->second.incident_portals;
                        vec.erase(std::remove(vec.begin(), vec.end(), pid), vec.end());
                        touched_regions.insert(reg_id);
                    }
                    if (auto rm_it = rooms_.find(reg_id); rm_it != rooms_.end()) {
                        auto &vec = rm_it->second.portals;
                        vec.erase(std::remove(vec.begin(), vec.end(), pid), vec.end());
                    }
                }
                portal_graph_.portals_.erase(pe_it);
            }
            pit->second.clear();
        }
        if (auto rlist = chunk_rooms_.find(ch); rlist != chunk_rooms_.end()) {
            for (RoomId rid : rlist->second) {
                if (const RecognizedRoom *rm = find_room(rid)) {
                    ensure_room_region(*rm);
                    touched_regions.insert(rid);
                }
            }
        }
    }

    auto region_for_cell_ensure = [&](GridCell3 c) -> RegionId {
        if (const RoomId rid = room_at(c); rid != 0) {
            if (const RecognizedRoom *rm = find_room(rid)) {
                ensure_room_region(*rm);
            }
            return rid;
        }
        return ensure_exterior_region(chunk_of_cell(c.gx, c.gz)).id;
    };

    auto add_portal_edge = [&](Chunk2 owner_ch, PortalEdge edge) {
        if (edge.region_a == 0 || edge.region_b == 0 || edge.region_a == edge.region_b) {
            return;
        }
        edge.id = next_portal_id_++;
        portal_graph_.portals_.emplace(edge.id, edge);
        chunk_portals_[owner_ch].push_back(edge.id);
        for (RegionId reg_id : { edge.region_a, edge.region_b }) {
            if (auto r_it = portal_graph_.regions_.find(reg_id); r_it != portal_graph_.regions_.end()) {
                r_it->second.incident_portals.push_back(edge.id);
                touched_regions.insert(reg_id);
            }
            if (auto rm_it = rooms_.find(reg_id); rm_it != rooms_.end()) {
                rm_it->second.portals.push_back(edge.id);
            }
        }
    };

    // 5a. 墙边门洞与破墙洞门户 + 廊棚无墙敞口门户 + 室外邻块通行边
    for (const Chunk2 &ch : active_zone) {
        ensure_exterior_region(ch);
        // 与四邻室外区块建立 32 m 室外连通边（若邻块也在 active_zone 内仅由较小块建一次避免重边）
        for (Chunk2 nb_ch : { Chunk2{ ch.cx + 1, ch.cz }, Chunk2{ ch.cx, ch.cz + 1 },
                     Chunk2{ ch.cx - 1, ch.cz }, Chunk2{ ch.cx, ch.cz - 1 } }) {
            const bool is_neg = (nb_ch.cx < ch.cx || nb_ch.cz < ch.cz);
            if (is_neg && active_zone.count(nb_ch)) {
                continue;
            }
            if (is_neg && portal_graph_.exterior_region_for_chunk(nb_ch) == 0) {
                continue;
            }
            const RegionNode &ra = ensure_exterior_region(ch);
            const RegionNode &rb = ensure_exterior_region(nb_ch);
            PortalEdge ext_edge;
            ext_edge.kind = PortalKind::OpenPassage;
            ext_edge.region_a = ra.id;
            ext_edge.region_b = rb.id;
            ext_edge.world_x = 0.5 * (ra.center_x + rb.center_x);
            ext_edge.world_z = 0.5 * (ra.center_z + rb.center_z);
            ext_edge.traversal_cost_m = 2.0;
            add_portal_edge(ch, ext_edge);
        }

        if (const auto wit = chunk_walls_.find(ch); wit != chunk_walls_.end()) {
            for (const WallEdgeKey &wk : wit->second) {
                const EdgeWallPiece *wp = find_wall(wk);
                if (!wp) continue;
                const WallKind ek = wp->effective_kind();
                if (ek != WallKind::Doorway && ek != WallKind::BreachHole) {
                    continue;
                }
                GridCell3 ca{}, cb{};
                adjacent_cells_of_wall(wk, ca, cb);
                PortalEdge pe;
                pe.kind = (ek == WallKind::Doorway) ? PortalKind::Doorway : PortalKind::BreachHole;
                pe.region_a = region_for_cell_ensure(ca);
                pe.region_b = region_for_cell_ensure(cb);
                wall_world_midpoint(wk, wp->base_y_m, pe.world_x, pe.world_y, pe.world_z);
                pe.traversal_cost_m = CELL_M;
                pe.has_wall_edge = (ek == WallKind::Doorway);
                pe.wall_edge = wk;
                add_portal_edge(ch, pe);
            }
        }

        // 5b. 跨层楼梯/木梯与廊棚敞口边
        if (const auto cit = chunk_cells_.find(ch); cit != chunk_cells_.end()) {
            std::set<std::pair<RegionId, RegionId>> open_arch_added;
            for (const GridCell3 &gc : cit->second) {
                const CellPiece *cp = find_cell(gc);
                if (!cp) continue;
                if (cp->stair != StairKind::None) {
                    GridCell3 upper{ gc.gx, gc.gz, static_cast<int16_t>(gc.story + 1) };
                    PortalEdge pe;
                    pe.kind = PortalKind::StairOrLadder;
                    pe.region_a = region_for_cell_ensure(gc);
                    pe.region_b = region_for_cell_ensure(upper);
                    pe.world_x = cell_center_x(gc.gx);
                    pe.world_y = cp->floor_y() + 0.5 * STORY_H_M;
                    pe.world_z = cell_center_z(gc.gz);
                    pe.traversal_cost_m = 4.2;
                    add_portal_edge(ch, pe);
                }
                const RoomId my_rm = room_at(gc);
                if (my_rm != 0) {
                    for (CardinalDir side : { CardinalDir::North, CardinalDir::East, CardinalDir::South, CardinalDir::West }) {
                        const EdgeWallPiece *w = find_cell_side_wall(gc, side);
                        if (w && w->effective_kind() != WallKind::None) continue;
                        const GridCell3 nb = step_cell(gc, side);
                        const RegionId reg_a = my_rm;
                        const RegionId reg_b = region_for_cell_ensure(nb);
                        if (reg_a == reg_b) continue;
                        const auto pair = reg_a < reg_b ? std::make_pair(reg_a, reg_b) : std::make_pair(reg_b, reg_a);
                        if (!open_arch_added.insert(pair).second) continue;
                        PortalEdge pe;
                        pe.kind = PortalKind::OpenPassage;
                        pe.region_a = reg_a;
                        pe.region_b = reg_b;
                        wall_world_midpoint(edge_of_cell_side(gc, side), cp->base_y_m, pe.world_x, pe.world_y, pe.world_z);
                        pe.traversal_cost_m = CELL_M;
                        add_portal_edge(ch, pe);
                    }
                }
            }
        }
    }

    // 5c. 仅对 touched_regions 重算同区域门户间预存步行距离（Manhattan 绕障近似，微秒级）
    for (RegionId reg_id : touched_regions) {
        auto r_it = portal_graph_.regions_.find(reg_id);
        if (r_it == portal_graph_.regions_.end()) continue;
        RegionNode &rn = r_it->second;
        rn.intra_portal_dist_m.clear();
        const size_t np = rn.incident_portals.size();
        for (size_t i = 0; i < np; ++i) {
            const PortalEdge *pa = portal_graph_.find_portal(rn.incident_portals[i]);
            if (!pa) continue;
            for (size_t j = i + 1; j < np; ++j) {
                const PortalEdge *pb = portal_graph_.find_portal(rn.incident_portals[j]);
                if (!pb) continue;
                const double dx = std::abs(pa->world_x - pb->world_x);
                const double dz = std::abs(pa->world_z - pb->world_z);
                // 室内房间考虑转角绕家具系数 1.15 * 欧氏（介于欧氏与曼哈顿之间），室外取直线距离
                const double d = rn.is_exterior ? std::hypot(dx, dz) : (0.65 * std::hypot(dx, dz) + 0.35 * (dx + dz));
                rn.intra_portal_dist_m[RegionNode::pair_key(pa->id, pb->id)] = d;
            }
        }
    }

    update_local_suites_and_components(active_zone);
    refresh_local_facilities_and_spills(active_zone, r_report);
}

void BuildingWorld::update_local_suites_and_components(const std::set<Chunk2> &p_active_zone) {
    // 收集 active_zone 内的房间，以及与它们在室内（不经公共室外）直接或间接相连的同宅院房间：
    // 复杂度严格 O(局部受影响宅院房间数)，与全岛 1000+ 其他房间彻底无关！
    std::set<RoomId> seed_rooms;
    for (const Chunk2 &ch : p_active_zone) {
        if (const auto rlist = chunk_rooms_.find(ch); rlist != chunk_rooms_.end()) {
            for (RoomId rid : rlist->second) {
                seed_rooms.insert(rid);
            }
        }
    }

    std::set<RoomId> local_cluster_rooms;
    std::vector<RoomId> q;
    for (RoomId srid : seed_rooms) {
        if (local_cluster_rooms.count(srid)) continue;
        local_cluster_rooms.insert(srid);
        q.push_back(srid);
    }
    for (size_t idx = 0; idx < q.size(); ++idx) {
        const RecognizedRoom *rm = find_room(q[idx]);
        if (!rm) continue;
        if (rm->suite_id != 0) {
            suites_.erase(rm->suite_id);
        }
        for (PortalId pid : rm->portals) {
            const PortalEdge *pe = portal_graph_.find_portal(pid);
            if (!pe) continue;
            const RegionId other = (pe->region_a == rm->id) ? pe->region_b : pe->region_a;
            const RegionNode *orn = portal_graph_.find_region(other);
            if (orn && !orn->is_exterior && !local_cluster_rooms.count(other)) {
                local_cluster_rooms.insert(other);
                q.push_back(other);
            }
        }
    }

    for (RoomId rid : local_cluster_rooms) {
        if (auto it = rooms_.find(rid); it != rooms_.end()) {
            it->second.suite_id = 0;
        }
    }

    std::vector<RoomId> bfs;
    for (RoomId start_rid : local_cluster_rooms) {
        auto start_it = rooms_.find(start_rid);
        if (start_it == rooms_.end() || start_it->second.suite_id != 0) {
            continue;
        }
        const SuiteId sid = next_suite_id_++;
        RecognizedSuite suite;
        suite.id = sid;
        bool touches_exterior = false;

        start_it->second.suite_id = sid;
        bfs.clear();
        bfs.push_back(start_rid);
        for (size_t idx = 0; idx < bfs.size(); ++idx) {
            const RoomId cur_rid = bfs[idx];
            suite.room_ids.push_back(cur_rid);
            const RecognizedRoom *cur_rm = find_room(cur_rid);
            if (!cur_rm) continue;
            for (PortalId pid : cur_rm->portals) {
                auto pit = portal_graph_.portals_.find(pid);
                if (pit == portal_graph_.portals_.end()) continue;
                PortalEdge &pe = pit->second;
                const RegionId other = (pe.region_a == cur_rid) ? pe.region_b : pe.region_a;
                const RegionNode *other_rn = portal_graph_.find_region(other);
                if (!other_rn) continue;
                if (other_rn->is_exterior) {
                    touches_exterior = true;
                    pe.guarded_suite_id = sid;
                    if (std::find(suite.exterior_entry_portals.begin(), suite.exterior_entry_portals.end(), pid) ==
                            suite.exterior_entry_portals.end()) {
                        suite.exterior_entry_portals.push_back(pid);
                    }
                    if (pe.has_wall_edge && suite.explicit_owner == 0) {
                        if (const EdgeWallPiece *wp = find_wall(pe.wall_edge); wp && wp->owner_faction_or_household != 0) {
                            suite.explicit_owner = wp->owner_faction_or_household;
                        }
                    }
                } else {
                    auto other_rm = rooms_.find(other);
                    if (other_rm != rooms_.end() && other_rm->second.suite_id == 0) {
                        other_rm->second.suite_id = sid;
                        bfs.push_back(other);
                    }
                }
            }
        }

        // 与公共室外有任意门洞/廊口/破墙洞相连者归入主物理连通分量 1；四面实墙封死的孤立密室簇分配独立物理分量号
        const uint32_t comp_id = touches_exterior ? 1u : (1000000u + sid);
        for (RoomId member_rid : suite.room_ids) {
            if (auto rnode = portal_graph_.regions_.find(member_rid); rnode != portal_graph_.regions_.end()) {
                rnode->second.connected_component_id = comp_id;
            }
        }
        suites_.emplace(sid, std::move(suite));
    }
}

void BuildingWorld::refresh_local_facilities_and_spills(const std::set<Chunk2> &p_active_zone, BuildingFlushReport &r_report) {
    std::set<FacilityId> target_facs;
    for (const Chunk2 &ch : p_active_zone) {
        if (const auto fit = chunk_facilities_.find(ch); fit != chunk_facilities_.end()) {
            target_facs.insert(fit->second.begin(), fit->second.end());
        }
    }
    for (FacilityId fid : target_facs) {
        auto kv_it = facilities_.find(fid);
        if (kv_it == facilities_.end()) continue;
        Facility &fac = kv_it->second;
        if (fac.form == FacilityForm::IndoorPlaced) {
            const RoomId rid = room_at(fac.anchor_cell);
            fac.bound_room_id = rid;
            if (const RecognizedRoom *rm = find_room(rid)) {
                fac.effective_shield = rm->shield;
            } else {
                // 房间墙塌或摆在露天荒野：护盾归零，但设施本身照常独立工作与折叠！
                fac.effective_shield = RoomShield{};
            }
        } else if (fac.form == FacilityForm::StandaloneStructure) {
            // 独立大构筑物（高脚圆粮囤、大砖窑、水井等）自带防风雨外壳护盾，健康度过低时折减
            fac.bound_room_id = room_at(fac.anchor_cell);
            const float h = std::clamp(fac.health, 0.0f, 1.0f);
            fac.effective_shield.rain_shield = fac.built_in_shield.rain_shield * (h > 0.25f ? 1.0f : h * 2.0f);
            fac.effective_shield.thermal_shield = fac.built_in_shield.thermal_shield * h;
            fac.effective_shield.security_shield = fac.built_in_shield.security_shield * h;
        } else if (fac.form == FacilityForm::EnclosedVolume) {
            // 封闭体容积仓：检查闸口墙边紧邻的封闭无破洞 EnclosedIndoor 房间
            GridCell3 ca{}, cb{};
            adjacent_cells_of_wall(fac.gate_edge, ca, cb);
            RoomId target_rid = 0;
            for (GridCell3 cand : { ca, cb }) {
                if (cand == fac.anchor_cell) continue;
                if (const RoomId rid = room_at(cand); rid != 0) {
                    target_rid = rid;
                    break;
                }
            }
            if (target_rid == 0) {
                target_rid = room_at(ca) != 0 ? room_at(ca) : room_at(cb);
            }
            const RecognizedRoom *rm = find_room(target_rid);
            if (rm && rm->kind == RoomKind::EnclosedIndoor && !rm->has_breach && fac.health > 0.1f) {
                fac.bound_room_id = rm->id;
                fac.volume_containment_intact = true;
                fac.derived_volume_capacity = rm->volume_m3() * BULK_PACKING_UNITS_PER_M3;
                fac.effective_shield = rm->shield;
            } else {
                // 墙体被砸破或顶掀开：体容积密封失效，超出残余底槛（保留 15% 墙角残堆，其余按物理溃口外泄为 DebrisPile）！
                fac.bound_room_id = rm ? rm->id : 0;
                fac.volume_containment_intact = false;
                const double residual_cap = rm ? (rm->area_m2() * 0.35 * BULK_PACKING_UNITS_PER_M3) : 0.0;
                fac.derived_volume_capacity = 0.0;
                fac.effective_shield = rm ? rm->shield : RoomShield{};
                if (fac.total_stock() > 1e-9) {
                    spill_items_to_debris(fac.anchor_cell, fac.base_y_m, fac.stocks, residual_cap, r_report);
                }
            }
        }
    }
}

BuildingFlushReport BuildingWorld::flush_dirty() {
    BuildingFlushReport report;
    report.revision = revision_;
    report.topology_generation = topology_generation_;

    // 处理仅修改门锁的事件：不刷拓扑，仅找出对应 PortalId 供折叠态经济器原地代数重绑
    if (!pending_lock_changes_.empty()) {
        for (const WallEdgeKey &wk : pending_lock_changes_) {
            const Chunk2 ch = chunk_of_cell(wk.gx, wk.gz);
            if (auto pit = chunk_portals_.find(ch); pit != chunk_portals_.end()) {
                for (PortalId pid : pit->second) {
                    const PortalEdge *pe = portal_graph_.find_portal(pid);
                    if (pe && pe->has_wall_edge && pe->wall_edge == wk) {
                        if (std::find(report.lock_changed_portals.begin(), report.lock_changed_portals.end(), pid) ==
                                report.lock_changed_portals.end()) {
                            report.lock_changed_portals.push_back(pid);
                        }
                    }
                }
            }
        }
        pending_lock_changes_.clear();
    }

    if (dirty_topology_chunks_.empty()) {
        return report;
    }

    const std::set<Chunk2> to_flush = std::move(dirty_topology_chunks_);
    dirty_topology_chunks_.clear();
    report.dirty_chunks_flushed = to_flush.size();
    report.flushed_chunks.assign(to_flush.begin(), to_flush.end());
    ++topology_generation_;
    report.topology_generation = topology_generation_;

    solve_chunks_incremental(to_flush, report);
    return report;
}

PortalRouteResult BuildingWorld::find_walk_route(GridCell3 p_from, GridCell3 p_to, double p_max_walk_m,
        const VisitorContext *p_visitor, double p_hour_of_day) const {
    const RegionId ra = region_at(p_from);
    const RegionId rb = region_at(p_to);
    if (ra == rb) {
        PortalRouteResult same;
        same.reachable = true;
        same.walk_distance_m = std::hypot(
                cell_center_x(p_to.gx) - cell_center_x(p_from.gx),
                cell_center_z(p_to.gz) - cell_center_z(p_from.gz));
        if (same.walk_distance_m > p_max_walk_m) {
            same.reachable = false;
            same.walk_distance_m = std::numeric_limits<double>::infinity();
        } else {
            same.region_path.push_back(ra);
        }
        return same;
    }
    return portal_graph_.shortest_route(ra, rb, p_max_walk_m, p_visitor, p_hour_of_day, &walls_,
            cell_center_x(p_from.gx), cell_center_z(p_from.gz));
}

BuildingDeltaBatch BuildingWorld::take_pending_deltas() {
    BuildingDeltaBatch out;
    out.base_revision = pending_base_revision_;
    out.end_revision = revision_;
    out.records = std::move(pending_deltas_);
    pending_deltas_.clear();
    pending_base_revision_ = revision_;
    return out;
}

bool BuildingWorld::apply_delta_batch(const BuildingDeltaBatch &p_batch, BuildingFlushReport &r_report, std::string &r_error) {
    if (p_batch.base_revision != revision_) {
        r_error = "建筑增量指令包基准版本号与当前世界不一致";
        return false;
    }
    if (p_batch.records.empty()) {
        if (p_batch.end_revision != revision_) {
            r_error = "空建筑增量包结束版本号不匹配";
            return false;
        }
        r_report = BuildingFlushReport{};
        r_report.revision = revision_;
        r_report.topology_generation = topology_generation_;
        return true;
    }
    BuildingWorld staging = *this;
    BuildingFlushReport immediate;
    uint64_t last_rev = staging.revision_;
    for (const BuildingDeltaRecord &rec : p_batch.records) {
        if (rec.revision <= last_rev || rec.revision > p_batch.end_revision) {
            r_error = "建筑增量记录版本号非严格单调递增";
            return false;
        }
        if (!staging.apply_one_deferred(rec.command, immediate)) {
            r_error = "建筑增量记录应用失败";
            return false;
        }
        staging.revision_ = rec.revision;
        staging.pending_deltas_.push_back(rec);
        last_rev = rec.revision;
    }
    if (staging.revision_ != p_batch.end_revision) {
        r_error = "建筑增量包结束版本号与最末记录不一致";
        return false;
    }
    r_report = staging.flush_dirty();
    r_report.spilled_debris_piles += immediate.spilled_debris_piles;
    *this = std::move(staging);
    return true;
}

std::vector<uint8_t> BuildingWorld::encode_ledger() const {
    // 铁律 3.4：仅将权威构件、设施与废墟物资堆编码落盘，房间识别、套间与门户连通图 0 字节落盘！
    BuildingDeltaBatch snapshot_as_deltas;
    snapshot_as_deltas.base_revision = 0;
    uint64_t seq = 0;
    for (const auto &kv : cells_) {
        snapshot_as_deltas.records.push_back(BuildingDeltaRecord{ ++seq, BuildingCommand::set_cell(kv.second) });
    }
    for (const auto &kv : walls_) {
        snapshot_as_deltas.records.push_back(BuildingDeltaRecord{ ++seq, BuildingCommand::set_wall(kv.second) });
    }
    for (const auto &kv : facilities_) {
        snapshot_as_deltas.records.push_back(BuildingDeltaRecord{ ++seq, BuildingCommand::upsert_facility(kv.second) });
    }
    snapshot_as_deltas.end_revision = seq;
    const std::vector<uint8_t> delta_blob = encode_building_delta_batch(snapshot_as_deltas);

    ByteWriter w;
    w.u32(BUILDING_LEDGER_MAGIC);
    w.u32(1u);
    w.u64(revision_);
    w.u32(static_cast<uint32_t>(delta_blob.size()));
    w.raw(delta_blob.data(), delta_blob.size());
    w.u32(static_cast<uint32_t>(debris_piles_.size()));
    for (const auto &kv : debris_piles_) {
        w.u64(kv.second.id);
        w.i32(kv.second.cell.gx);
        w.i32(kv.second.cell.gz);
        w.i32(kv.second.cell.story);
        w.f64(kv.second.base_y_m);
        w.u32(static_cast<uint32_t>(kv.second.items.size()));
        for (const auto &item_kv : kv.second.items) {
            w.str(item_kv.first);
            w.f64(item_kv.second);
        }
    }
    return w.take();
}

bool BuildingWorld::decode_ledger(const uint8_t *p_data, size_t p_size, BuildingWorld &r_out, std::string &r_error) {
    ByteReader r(p_data, p_size);
    uint32_t magic = 0, ver = 0;
    if (!r.u32(magic) || magic != BUILDING_LEDGER_MAGIC || !r.u32(ver) || ver != 1u) {
        r_error = "建筑世界账本魔数或版本不支持";
        return false;
    }
    uint64_t saved_rev = 0;
    uint32_t blob_len = 0;
    if (!r.u64(saved_rev) || !r.u32(blob_len) || blob_len > r.remaining()) {
        r_error = "建筑世界账本头部截断";
        return false;
    }
    std::vector<uint8_t> blob(blob_len);
    if (blob_len > 0 && !r.raw(blob.data(), blob_len)) {
        r_error = "建筑世界账本构件段读取失败";
        return false;
    }
    BuildingDeltaBatch batch;
    if (!decode_building_delta_batch(blob.data(), blob.size(), batch, r_error)) {
        return false;
    }
    BuildingWorld staging;
    BuildingFlushReport rep;
    if (!staging.apply_delta_batch(batch, rep, r_error)) {
        return false;
    }
    uint32_t debris_count = 0;
    if (!r.u32(debris_count) || debris_count > 65536u) {
        r_error = "建筑世界账本废墟堆计数异常";
        return false;
    }
    staging.debris_piles_.clear();
    DebrisId max_did = 0;
    for (uint32_t i = 0; i < debris_count; ++i) {
        DebrisPile dp;
        int32_t story = 0;
        uint32_t icount = 0;
        if (!r.u64(dp.id) || !r.i32(dp.cell.gx) || !r.i32(dp.cell.gz) || !r.i32(story) ||
                !r.f64(dp.base_y_m) || !r.u32(icount) || icount > 4096u || !std::isfinite(dp.base_y_m)) {
            r_error = "建筑世界账本废墟堆条目损坏";
            return false;
        }
        dp.cell.story = static_cast<int16_t>(story);
        for (uint32_t k = 0; k < icount; ++k) {
            std::string iname;
            double iamt = 0.0;
            if (!r.str(iname) || !r.f64(iamt) || iname.empty() || !std::isfinite(iamt) || iamt < 0.0) {
                r_error = "建筑世界账本废墟物资项损坏";
                return false;
            }
            dp.items[iname] = iamt;
        }
        max_did = std::max(max_did, dp.id);
        staging.debris_piles_.emplace(dp.id, std::move(dp));
    }
    if (!r.eof()) {
        r_error = "建筑世界账本存在多余尾字节";
        return false;
    }
    staging.next_debris_id_ = max_did + 1;
    staging.revision_ = saved_rev;
    staging.pending_deltas_.clear();
    staging.pending_base_revision_ = saved_rev;
    r_out = std::move(staging);
    return true;
}

} // namespace human::building
