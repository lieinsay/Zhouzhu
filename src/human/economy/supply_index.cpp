#include "supply_index.h"

#include <algorithm>
#include <cmath>

namespace human::economy {

void SupplyIndex::clear() {
    chunk_item_totals_.clear();
    input_bindings_.clear();
    output_sink_bindings_.clear();
    item_wait_tags_.clear();
    portal_unlock_tags_.clear();
}

void SupplyIndex::rebuild_summaries(const building::BuildingWorld &p_buildings,
        const std::map<ResourcePoolId, LocalResourcePool> &p_pools) {
    chunk_item_totals_.clear();
    for (const auto &kv : p_buildings.facilities()) {
        const building::Facility &fac = kv.second;
        const building::Chunk2 ch = building::chunk_of_cell(fac.anchor_cell.gx, fac.anchor_cell.gz);
        for (const auto &sk : fac.stocks) {
            if (sk.second > 1e-9) {
                chunk_item_totals_[{ ch, sk.first }] += sk.second;
            }
        }
    }
    for (const auto &kv : p_pools) {
        const LocalResourcePool &pool = kv.second;
        if (pool.current_stock > 1e-9 && !pool.item.empty()) {
            chunk_item_totals_[{ pool.chunk(), pool.item }] += pool.current_stock;
        }
    }
}

double SupplyIndex::chunk_stock_of(building::Chunk2 p_chunk, const std::string &p_item) const noexcept {
    const auto it = chunk_item_totals_.find({ p_chunk, p_item });
    return it != chunk_item_totals_.end() ? it->second : 0.0;
}

std::vector<building::FacilityId> SupplyIndex::notify_stock_added(
        building::Chunk2 p_chunk, const std::string &p_item, double p_added) {
    std::vector<building::FacilityId> woken;
    if (!(p_added > 1e-9) || p_item.empty()) {
        return woken;
    }
    chunk_item_totals_[{ p_chunk, p_item }] += p_added;
    const auto it = item_wait_tags_.find({ p_chunk, p_item });
    if (it == item_wait_tags_.end()) {
        return woken;
    }
    woken.assign(it->second.begin(), it->second.end());
    item_wait_tags_.erase(it);
    // 清理这些已唤醒设施挂在其他邻近区块上的同种物资等待贴条
    for (auto map_it = item_wait_tags_.begin(); map_it != item_wait_tags_.end();) {
        if (map_it->first.second == p_item) {
            for (building::FacilityId fid : woken) {
                map_it->second.erase(fid);
            }
        }
        if (map_it->second.empty()) {
            map_it = item_wait_tags_.erase(map_it);
        } else {
            ++map_it;
        }
    }
    return woken;
}

std::vector<building::FacilityId> SupplyIndex::notify_portal_lock_changed(
        building::PortalId p_portal, bool p_now_blocked_for_public) {
    std::vector<building::FacilityId> affected;
    if (p_now_blocked_for_public) {
        // 铁律 3.2.2：远方门突然硬锁死时，仅扫描当前绑定边穿过该门的极少数设施，在折叠态下原地代数重绑！
        for (auto it = input_bindings_.begin(); it != input_bindings_.end();) {
            const auto &path = it->second.portal_path;
            if (std::find(path.begin(), path.end(), p_portal) != path.end()) {
                affected.push_back(it->first.first);
                it = input_bindings_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = output_sink_bindings_.begin(); it != output_sink_bindings_.end();) {
            const auto &path = it->second.portal_path;
            if (std::find(path.begin(), path.end(), p_portal) != path.end()) {
                affected.push_back(it->first);
                it = output_sink_bindings_.erase(it);
            } else {
                ++it;
            }
        }
    } else {
        // 硬锁解除：唤醒所有贴在该门上的休眠设施
        if (const auto it = portal_unlock_tags_.find(p_portal); it != portal_unlock_tags_.end()) {
            affected.assign(it->second.begin(), it->second.end());
            portal_unlock_tags_.erase(it);
        }
    }
    std::sort(affected.begin(), affected.end());
    affected.erase(std::unique(affected.begin(), affected.end()), affected.end());
    return affected;
}

SupplyBinding SupplyIndex::resolve_input_binding(
        building::FacilityId p_consumer_id,
        const std::string &p_item,
        double p_needed_amount,
        const building::BuildingWorld &p_buildings,
        const std::map<ResourcePoolId, LocalResourcePool> &p_pools,
        double p_max_carry_walk_m,
        double p_hour_of_day) {
    using namespace human::building;
    const Facility *consumer = p_buildings.find_facility(p_consumer_id);
    if (!consumer || p_item.empty() || !(p_needed_amount > 0.0)) {
        return SupplyBinding{};
    }

    SuiteId consumer_suite = 0;
    if (const RecognizedRoom *crm = p_buildings.find_room(consumer->bound_room_id)) {
        consumer_suite = crm->suite_id;
    }
    VisitorContext visitor{ static_cast<uint32_t>(p_consumer_id), consumer_suite, 0, false };

    // 1. 先检查既有临时供货绑定边是否仍然有效（有效则 0 搜索直接返回！）
    const auto key = std::make_pair(p_consumer_id, p_item);
    if (const auto existing = input_bindings_.find(key); existing != input_bindings_.end()) {
        const SupplyBinding &b = existing->second;
        bool path_ok = true;
        for (PortalId pid : b.portal_path) {
            if (!p_buildings.can_pass_portal(visitor, pid, p_hour_of_day)) {
                path_ok = false;
                break;
            }
        }
        if (path_ok) {
            if (b.bound_to_resource_pool) {
                const auto pit = p_pools.find(b.source_pool_id);
                if (pit != p_pools.end() && pit->second.item == p_item &&
                        pit->second.current_stock + 1e-9 >= p_needed_amount) {
                    return b;
                }
            } else {
                const Facility *src = p_buildings.find_facility(b.source_facility_id);
                if (src && src->stock_of(p_item) + 1e-9 >= p_needed_amount) {
                    return b;
                }
            }
        }
        input_bindings_.erase(existing);
    }

    // 2. 先看设施自身内部是否已缓存该原料（例如玩家或商队直接投喂进本设施料斗）
    if (consumer->stock_of(p_item) + 1e-9 >= p_needed_amount) {
        SupplyBinding self_bind;
        self_bind.source_facility_id = p_consumer_id;
        self_bind.walk_distance_m = 0.0;
        self_bind.valid = true;
        input_bindings_[key] = self_bind;
        return self_bind;
    }

    const Chunk2 center_ch = chunk_of_cell(consumer->anchor_cell.gx, consumer->anchor_cell.gz);
    const int32_t chunk_reach = static_cast<int32_t>(std::ceil(p_max_carry_walk_m / CHUNK_M)) + 1;

    // 3. 按「同房间优先 -> 同套间优先 -> 32 m 摘要筛选 + 真实门户步程最短」寻找供货设施或自然资源池
    SupplyBinding best;
    double best_priority_score = 1e18;
    PortalId blocking_locked_portal = 0;

    for (const auto &kv : p_buildings.facilities()) {
        const Facility &cand = kv.second;
        if (cand.id == p_consumer_id || cand.stock_of(p_item) + 1e-9 < p_needed_amount) {
            continue;
        }
        const Chunk2 cch = chunk_of_cell(cand.anchor_cell.gx, cand.anchor_cell.gz);
        if (std::abs(cch.cx - center_ch.cx) > chunk_reach || std::abs(cch.cz - center_ch.cz) > chunk_reach) {
            continue;
        }
        // 门户连通图搜索真实步程（受门锁约束）
        const PortalRouteResult route = p_buildings.find_walk_route(
                consumer->anchor_cell, cand.anchor_cell, p_max_carry_walk_m, &visitor, p_hour_of_day);
        if (!route.reachable) {
            // 检查是否仅仅因为某道 HardLocked 门锁死而不可达（若是，记下该门以便挂“解锁唤醒”贴条！）
            VisitorContext ignore_lock_v = visitor;
            ignore_lock_v.ignore_locks = true;
            const PortalRouteResult phys_route = p_buildings.find_walk_route(
                    consumer->anchor_cell, cand.anchor_cell, p_max_carry_walk_m, &ignore_lock_v, p_hour_of_day);
            if (phys_route.reachable) {
                for (PortalId pid : phys_route.portal_path) {
                    if (!p_buildings.can_pass_portal(visitor, pid, p_hour_of_day)) {
                        blocking_locked_portal = pid;
                        break;
                    }
                }
            }
            continue;
        }

        // 房间职责 #2：同房间折扣 -40m，同宅院套间折扣 -20m（天然优先从自家/本车间箱子取料！）
        double score = route.walk_distance_m;
        if (consumer->bound_room_id != 0 && cand.bound_room_id == consumer->bound_room_id) {
            score -= 40.0;
        } else if (consumer_suite != 0) {
            if (const RecognizedRoom *rm = p_buildings.find_room(cand.bound_room_id); rm && rm->suite_id == consumer_suite) {
                score -= 20.0;
            }
        }
        if (score < best_priority_score) {
            best_priority_score = score;
            best.bound_to_resource_pool = false;
            best.source_facility_id = cand.id;
            best.source_pool_id = 0;
            best.walk_distance_m = route.walk_distance_m;
            best.portal_path = route.portal_path;
            best.valid = true;
        }
    }

    // 检查步行圈内的自然资源池（林木、矿点、井水）
    for (const auto &kv : p_pools) {
        const LocalResourcePool &pool = kv.second;
        if (pool.item != p_item || pool.current_stock + 1e-9 < p_needed_amount) {
            continue;
        }
        const GridCell3 pool_cell{ world_to_cell(pool.x), world_to_cell(pool.z), 0 };
        const PortalRouteResult route = p_buildings.find_walk_route(
                consumer->anchor_cell, pool_cell, p_max_carry_walk_m, &visitor, p_hour_of_day);
        if (!route.reachable) {
            continue;
        }
        const double score = route.walk_distance_m + 4.0; // 库存熟料略优先于野外现采
        if (score < best_priority_score) {
            best_priority_score = score;
            best.bound_to_resource_pool = true;
            best.source_facility_id = 0;
            best.source_pool_id = pool.id;
            best.walk_distance_m = route.walk_distance_m;
            best.portal_path = route.portal_path;
            best.valid = true;
        }
    }

    if (best.valid) {
        input_bindings_[key] = best;
        return best;
    }

    // 4. 步程圈内无货：不设轮询定时器！在周边 32 m 区块贴上“有货入账唤醒”订阅标签（若被硬锁门阻挡则同时贴门锁唤醒签）
    for (int32_t dz = -chunk_reach; dz <= chunk_reach; ++dz) {
        for (int32_t dx = -chunk_reach; dx <= chunk_reach; ++dx) {
            item_wait_tags_[{ Chunk2{ center_ch.cx + dx, center_ch.cz + dz }, p_item }].insert(p_consumer_id);
        }
    }
    if (blocking_locked_portal != 0) {
        portal_unlock_tags_[blocking_locked_portal].insert(p_consumer_id);
    }
    return SupplyBinding{};
}

SupplyBinding SupplyIndex::resolve_output_sink(
        building::FacilityId p_producer_id,
        const std::string &p_item,
        double p_amount,
        const building::BuildingWorld &p_buildings,
        double p_max_carry_walk_m,
        double p_hour_of_day) {
    using namespace human::building;
    (void)p_item;
    const Facility *prod = p_buildings.find_facility(p_producer_id);
    if (!prod || !(p_amount > 0.0)) {
        return SupplyBinding{};
    }
    SuiteId prod_suite = 0;
    if (const RecognizedRoom *rm = p_buildings.find_room(prod->bound_room_id)) {
        prod_suite = rm->suite_id;
    }
    VisitorContext visitor{ static_cast<uint32_t>(p_producer_id), prod_suite, 0, false };

    if (const auto it = output_sink_bindings_.find(p_producer_id); it != output_sink_bindings_.end()) {
        const Facility *sink = p_buildings.find_facility(it->second.source_facility_id);
        bool path_ok = true;
        for (PortalId pid : it->second.portal_path) {
            if (!p_buildings.can_pass_portal(visitor, pid, p_hour_of_day)) {
                path_ok = false;
                break;
            }
        }
        if (path_ok && sink && sink->free_capacity() + 1e-9 >= p_amount) {
            return it->second;
        }
        output_sink_bindings_.erase(it);
    }

    SupplyBinding best;
    double best_score = 1e18;
    for (const auto &kv : p_buildings.facilities()) {
        const Facility &cand = kv.second;
        if (cand.id == p_producer_id || !cand.process.inputs.empty() || !cand.process.outputs.empty()) {
            continue; // 仅向纯储物设施（木箱/圆粮囤/体容积散装仓）自动归仓
        }
        if (cand.free_capacity() + 1e-9 < p_amount) {
            continue;
        }
        const PortalRouteResult route = p_buildings.find_walk_route(
                prod->anchor_cell, cand.anchor_cell, p_max_carry_walk_m, &visitor, p_hour_of_day);
        if (!route.reachable) {
            continue;
        }
        double score = route.walk_distance_m;
        if (prod->bound_room_id != 0 && cand.bound_room_id == prod->bound_room_id) {
            score -= 40.0;
        } else if (prod_suite != 0) {
            if (const RecognizedRoom *rm = p_buildings.find_room(cand.bound_room_id); rm && rm->suite_id == prod_suite) {
                score -= 20.0;
            }
        }
        if (score < best_score) {
            best_score = score;
            best.source_facility_id = cand.id;
            best.walk_distance_m = route.walk_distance_m;
            best.portal_path = route.portal_path;
            best.valid = true;
        }
    }

    if (best.valid) {
        output_sink_bindings_[p_producer_id] = best;
    }
    return best;
}

void SupplyIndex::invalidate_facility(building::FacilityId p_id) {
    for (auto it = input_bindings_.begin(); it != input_bindings_.end();) {
        if (it->first.first == p_id || (!it->second.bound_to_resource_pool && it->second.source_facility_id == p_id)) {
            it = input_bindings_.erase(it);
        } else {
            ++it;
        }
    }
    output_sink_bindings_.erase(p_id);
    for (auto it = output_sink_bindings_.begin(); it != output_sink_bindings_.end();) {
        if (it->second.source_facility_id == p_id) {
            it = output_sink_bindings_.erase(it);
        } else {
            ++it;
        }
    }
}

size_t SupplyIndex::sleeping_subscription_count() const noexcept {
    std::set<building::FacilityId> unique_sleepers;
    for (const auto &kv : item_wait_tags_) {
        unique_sleepers.insert(kv.second.begin(), kv.second.end());
    }
    for (const auto &kv : portal_unlock_tags_) {
        unique_sleepers.insert(kv.second.begin(), kv.second.end());
    }
    return unique_sleepers.size();
}

} // namespace human::economy
