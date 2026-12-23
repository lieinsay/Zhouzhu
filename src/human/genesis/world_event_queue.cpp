#include "world_event_queue.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <zlib.h>

#include "human/shared/binary_codec.h"
#include "support/inflate.h"

namespace human::genesis {

namespace {

constexpr uint32_t WORLD_TRUTH_MAGIC = 0x31545748u;   // "HWT1"
constexpr uint32_t WORLD_ARCHIVE_MAGIC = 0x315A5748u; // "HWZ1"

double take_stock_field(CompactSettlementTruth &st, const std::string &item, double want) noexcept {
    double *slot = nullptr;
    if (item == "millet" || item == "dried_grain") slot = &st.food_stock;
    else if (item == "timber" || item == "firewood") slot = &st.timber_stock;
    else if (item == "iron_ore" || item == "stone") slot = &st.ore_stock;
    else if (item == "iron_ingot" || item == "tools") slot = &st.ingot_stock;
    if (!slot || *slot <= 0.0) return 0.0;
    const double took = std::min(*slot, std::max(0.0, want));
    *slot -= took;
    return took;
}

void add_stock_field(CompactSettlementTruth &st, const std::string &item, double amt) noexcept {
    if (!(amt > 0.0)) return;
    if (item == "millet" || item == "dried_grain") st.food_stock += amt;
    else if (item == "timber" || item == "firewood") st.timber_stock += amt;
    else if (item == "iron_ore" || item == "stone") st.ore_stock += amt;
    else if (item == "iron_ingot" || item == "tools") st.ingot_stock += amt;
}

} // namespace

void WorldHumanSimulation::clear() {
    current_time_s_ = 0.0;
    next_event_seq_ = 1;
    next_flight_id_ = 1;
    settlements_.clear();
    flights_.clear();
    event_heap_ = {};
}

const CompactSettlementTruth *WorldHumanSimulation::find_settlement(uint32_t p_id) const noexcept {
    const auto it = settlements_.find(p_id);
    return it != settlements_.end() ? &it->second : nullptr;
}

CompactSettlementTruth *WorldHumanSimulation::find_settlement_mut(uint32_t p_id) noexcept {
    const auto it = settlements_.find(p_id);
    return it != settlements_.end() ? &it->second : nullptr;
}

void WorldHumanSimulation::schedule_event(double p_due_s, GlobalEventKind p_kind, uint32_t p_target_id) {
    GlobalSimEvent ev;
    ev.due_time_s = std::max(current_time_s_, p_due_s);
    ev.seq = next_event_seq_++;
    ev.kind = p_kind;
    ev.target_id = p_target_id;
    event_heap_.push(ev);
}

double WorldHumanSimulation::compute_next_settlement_guard_s(const CompactSettlementTruth &p_st) const noexcept {
    if (p_st.population == 0 || p_st.condition == cluster::ClusterCondition::RuinedWalls) {
        return std::numeric_limits<double>::infinity(); // 彻底荒废无人口的废墟镇进入 Dormant 零事件静默态！
    }
    // 根据口粮余量与产能节拍自适应长步长守卫（最快 1 天一跳，粮足稳态 5 天一跳，绝不逐帧空转）
    const double daily_food = std::max(0.5, static_cast<double>(p_st.population) * 0.9);
    const double days_of_food = p_st.food_stock / daily_food;
    const double step_days = std::clamp(days_of_food * 0.45, 1.0, 5.0);
    return p_st.last_settled_time_s + step_days * day_seconds_;
}

void WorldHumanSimulation::register_settlement(CompactSettlementTruth p_truth) {
    if (p_truth.settlement_id == 0) {
        p_truth.settlement_id = settlements_.empty() ? 1u : (settlements_.rbegin()->first + 1u);
    }
    p_truth.last_settled_time_s = current_time_s_;
    const uint32_t sid = p_truth.settlement_id;
    const double due = compute_next_settlement_guard_s(p_truth);
    settlements_[sid] = std::move(p_truth);
    if (std::isfinite(due)) {
        schedule_event(due, GlobalEventKind::SettlementGuardDue, sid);
    }
}

uint32_t WorldHumanSimulation::establish_trade_route(
        uint32_t p_origin_id, uint32_t p_dest_id, double p_leg_duration_s, double p_hold_capacity) {
    CompactSettlementTruth *orig = find_settlement_mut(p_origin_id);
    const CompactSettlementTruth *dest = find_settlement(p_dest_id);
    if (!orig || !dest || p_origin_id == p_dest_id) {
        return 0;
    }
    const GenesisRecipe *r_orig = find_builtin_recipe(orig->recipe_id);
    const std::string export_item = r_orig && !r_orig->export_commodity.empty() ? r_orig->export_commodity : "timber";

    TradeFlightPulse fp;
    fp.flight_id = next_flight_id_++;
    fp.origin_settlement_id = p_origin_id;
    fp.dest_settlement_id = p_dest_id;
    fp.leg_duration_s = std::max(600.0, p_leg_duration_s);
    fp.max_hold_capacity = std::max(5.0, p_hold_capacity);
    fp.departure_time_s = current_time_s_;
    fp.arrival_time_s = current_time_s_ + fp.leg_duration_s;
    fp.cargo_item = export_item;
    // 起航时仅装走超出本镇安全底线的真实盈余库存（绝不无中生有刷物资！）
    const double reserve = (export_item == "millet") ? 45.0 : 12.0;
    double *src_slot = (export_item == "millet") ? &orig->food_stock
            : (export_item == "iron_ingot")      ? &orig->ingot_stock
                                                 : &orig->timber_stock;
    const double surplus = std::max(0.0, *src_slot - reserve);
    fp.cargo_amount = std::min(fp.max_hold_capacity, surplus);
    *src_slot -= fp.cargo_amount;

    flights_[fp.flight_id] = fp;
    schedule_event(fp.arrival_time_s, GlobalEventKind::TradeFlightArrival, fp.flight_id);
    return fp.flight_id;
}

size_t WorldHumanSimulation::auto_pair_complementary_trade_routes(double p_max_distance_m, double p_cruise_speed_mps) {
    size_t created = 0;
    const double speed = std::max(4.0, p_cruise_speed_mps);
    for (const auto &akv : settlements_) {
        const CompactSettlementTruth &a = akv.second;
        const GenesisRecipe *ra = find_builtin_recipe(a.recipe_id);
        if (!ra || !ra->inhabited || ra->export_commodity.empty()) continue;

        uint32_t best_partner = 0;
        double best_dist = p_max_distance_m;
        for (const auto &bkv : settlements_) {
            if (bkv.first <= akv.first) continue;
            const CompactSettlementTruth &b = bkv.second;
            const GenesisRecipe *rb = find_builtin_recipe(b.recipe_id);
            if (!rb || !rb->inhabited) continue;
            const bool complementary = (ra->export_commodity == rb->import_commodity) ||
                    (rb->export_commodity == ra->import_commodity);
            if (!complementary) continue;
            const double d = std::hypot(a.x - b.x, a.z - b.z) + std::abs(a.group_node - b.group_node) * 8000.0;
            if (d <= best_dist) {
                best_dist = d;
                best_partner = bkv.first;
            }
        }
        if (best_partner != 0) {
            const double leg_s = std::max(1800.0, best_dist / speed);
            if (establish_trade_route(akv.first, best_partner, leg_s, 45.0) != 0) {
                ++created;
            }
        }
    }
    return created;
}

void WorldHumanSimulation::settle_folded_settlement_to(
        CompactSettlementTruth &r_st, double p_now_s, HistoryFastForwardStats *p_stats) {
    if (p_now_s <= r_st.last_settled_time_s + 1e-6) {
        return;
    }
    const double dt_days = (p_now_s - r_st.last_settled_time_s) / std::max(1.0, day_seconds_);
    r_st.last_settled_time_s = p_now_s;
    if (r_st.population == 0 || r_st.condition == cluster::ClusterCondition::RuinedWalls) {
        // 无人废墟林木自然恢复
        r_st.local_forest_stock = std::min(300.0, r_st.local_forest_stock + 2.5 * dt_days);
        return;
    }

    const GenesisRecipe *recipe = find_builtin_recipe(r_st.recipe_id);
    const double workers = static_cast<double>(r_st.population);

    // 1. 按聚落产业配方与当地自然资源真实存量结算控制体产出（资源枯竭则真停产！）
    r_st.local_forest_stock = std::min(300.0, r_st.local_forest_stock + 1.2 * dt_days);
    if (recipe) {
        if (recipe->cultivated_plots > 0) {
            // 农耕产出随农庄耕地片数与在耕户数共同增长（无耕地矿寨此项严格为 0）
            const double effective_plots = static_cast<double>(recipe->cultivated_plots) + 0.5 * static_cast<double>(r_st.households);
            r_st.food_stock += std::min(workers * 1.65, effective_plots * 3.6) * dt_days;
        }
        if (recipe->primary_industry_facility == "lumber_camp" || recipe->primary_industry_facility == "trade_warehouse") {
            const double cut = std::min(r_st.local_forest_stock, workers * 0.9 * dt_days);
            r_st.local_forest_stock -= cut;
            r_st.timber_stock += cut;
        } else if (recipe->primary_industry_facility == "bulk_granary") {
            // 农庄农闲兼顾就近采樵备料，用于修缮与有机扩建新房
            const double cut = std::min(r_st.local_forest_stock, workers * 0.25 * dt_days);
            r_st.local_forest_stock -= cut;
            r_st.timber_stock += cut;
        } else if (recipe->primary_industry_facility == "blast_furnace") {
            // 炼铁高炉必须同时消耗真实矿石余量与木炭燃料！
            const double mine = std::min(r_st.local_mineral_stock, workers * 0.8 * dt_days);
            r_st.local_mineral_stock -= mine;
            r_st.ore_stock += mine;
            const double fuel = std::min(r_st.local_forest_stock, workers * 0.4 * dt_days);
            r_st.local_forest_stock -= fuel;
            r_st.timber_stock += fuel;

            const double batches = std::min({ r_st.ore_stock * 0.5, r_st.timber_stock * 0.5, workers * 0.5 * dt_days });
            if (batches > 0.0) {
                r_st.ore_stock -= batches * 2.0;
                r_st.timber_stock -= batches * 1.0;
                r_st.ingot_stock += batches;
            }
        }
    }

    // 2. 居民口粮消耗
    const double food_need = workers * 0.85 * dt_days;
    const double eaten = std::min(r_st.food_stock, food_need);
    r_st.food_stock -= eaten;

    if (eaten + 1e-6 < food_need * 0.6) {
        r_st.starve_days += dt_days;
    } else {
        r_st.starve_days = std::max(0.0, r_st.starve_days - dt_days);
    }

    // 3. 长期断粮 -> 人口流失乃至整镇废弃化为残垣断壁（RuinedWalls）！
    if (r_st.starve_days >= 6.0) {
        r_st.starve_days = 2.0;
        if (r_st.households > 1) {
            --r_st.households;
            r_st.population = static_cast<uint16_t>(std::max<int>(0, int(r_st.population) - 2));
            r_st.condition = cluster::ClusterCondition::Weathered;
        } else {
            r_st.households = 0;
            r_st.population = 0;
            r_st.condition = cluster::ClusterCondition::RuinedWalls;
        }
        if (p_stats) ++p_stats->abandonments;
        return;
    }

    // 4. 余粮与木材充沛 -> 真实扣除建材余粮并扩建新房与人口！
    if (r_st.food_stock >= 95.0 + r_st.households * 12.0 && r_st.timber_stock >= 28.0 && r_st.households < 18) {
        r_st.food_stock -= 35.0;
        r_st.timber_stock -= 16.0;
        ++r_st.households;
        r_st.population = static_cast<uint16_t>(r_st.population + 2);
        ++r_st.expanded_rooms;
        r_st.condition = cluster::ClusterCondition::Intact;
        if (p_stats) ++p_stats->expansions;
    }
}

void WorldHumanSimulation::process_trade_arrival(
        uint32_t p_flight_id, double p_now_s, HistoryFastForwardStats *p_stats) {
    auto fit = flights_.find(p_flight_id);
    if (fit == flights_.end()) {
        return;
    }
    TradeFlightPulse &fp = fit->second;
    CompactSettlementTruth *dest = find_settlement_mut(fp.dest_settlement_id);
    CompactSettlementTruth *orig = find_settlement_mut(fp.origin_settlement_id);
    if (!dest || !orig) {
        flights_.erase(fit);
        return;
    }

    // 先把目的镇折叠推进到商船抵港这一秒，再交接货物（因果时序 100% 精确！）
    settle_folded_settlement_to(*dest, p_now_s, p_stats);

    if (fp.cargo_amount > 1e-6 && !fp.cargo_item.empty()) {
        add_stock_field(*dest, fp.cargo_item, fp.cargo_amount);
        if (p_stats) ++p_stats->trade_deliveries;
    }

    // 若两镇均已彻底荒废无人，商船停航撤线；否则装上目的镇的出口特产返航！
    if (dest->population == 0 && orig->population == 0) {
        flights_.erase(fit);
        return;
    }

    std::swap(fp.origin_settlement_id, fp.dest_settlement_id);
    CompactSettlementTruth *new_orig = dest;
    CompactSettlementTruth *new_dest = orig;
    const GenesisRecipe *r_new_orig = find_builtin_recipe(new_orig->recipe_id);
    fp.cargo_item = (r_new_orig && !r_new_orig->export_commodity.empty()) ? r_new_orig->export_commodity : "millet";
    const double reserve = (fp.cargo_item == "millet")
            ? std::max(45.0, 18.0 * static_cast<double>(new_orig->households))
            : 10.0;
    const double avail = (fp.cargo_item == "millet") ? std::max(0.0, new_orig->food_stock - reserve)
            : (fp.cargo_item == "iron_ingot")        ? std::max(0.0, new_orig->ingot_stock - reserve)
                                                     : std::max(0.0, new_orig->timber_stock - reserve);
    const double dest_stock = (fp.cargo_item == "millet") ? new_dest->food_stock
            : (fp.cargo_item == "iron_ingot")             ? new_dest->ingot_stock
                                                          : new_dest->timber_stock;
    const double dest_cap = (fp.cargo_item == "millet")
            ? std::max(40.0, 28.0 * static_cast<double>(new_dest->households))
            : 220.0;
    const double dest_demand_room = std::max(0.0, dest_cap - dest_stock);
    fp.cargo_amount = take_stock_field(*new_orig, fp.cargo_item, std::min({ fp.max_hold_capacity, avail, dest_demand_room }));
    fp.departure_time_s = p_now_s;
    fp.arrival_time_s = p_now_s + fp.leg_duration_s;
    schedule_event(fp.arrival_time_s, GlobalEventKind::TradeFlightArrival, fp.flight_id);
}

HistoryFastForwardStats WorldHumanSimulation::advance_to(double p_target_time_s) {
    const auto wall_t0 = std::chrono::steady_clock::now();
    HistoryFastForwardStats stats;
    if (!(p_target_time_s > current_time_s_)) {
        return stats;
    }
    const double start_s = current_time_s_;

    while (!event_heap_.empty() && event_heap_.top().due_time_s <= p_target_time_s) {
        const GlobalSimEvent ev = event_heap_.top();
        event_heap_.pop();
        current_time_s_ = std::max(current_time_s_, ev.due_time_s);
        ++stats.events_processed;

        if (ev.kind == GlobalEventKind::SettlementGuardDue) {
            if (CompactSettlementTruth *st = find_settlement_mut(ev.target_id)) {
                settle_folded_settlement_to(*st, current_time_s_, &stats);
                const double next_due = compute_next_settlement_guard_s(*st);
                if (std::isfinite(next_due)) {
                    schedule_event(next_due, GlobalEventKind::SettlementGuardDue, st->settlement_id);
                }
            }
        } else if (ev.kind == GlobalEventKind::TradeFlightArrival) {
            process_trade_arrival(ev.target_id, current_time_s_, &stats);
        }
    }

    current_time_s_ = p_target_time_s;
    for (auto &kv : settlements_) {
        settle_folded_settlement_to(kv.second, current_time_s_, &stats);
    }

    stats.simulated_days = (current_time_s_ - start_s) / std::max(1.0, day_seconds_);
    stats.wall_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wall_t0).count();
    return stats;
}

cluster::GrownClusterResult WorldHumanSimulation::materialize_settlement_3d(
        uint32_t p_settlement_id,
        const cluster::NaturalTerrainProbe &p_terrain,
        surface::HumanSurface &r_surface,
        building::BuildingWorld &r_buildings,
        economy::SettlementEconomy &r_economy) const {
    cluster::GrownClusterResult empty_res;
    const CompactSettlementTruth *truth = find_settlement(p_settlement_id);
    if (!truth) {
        return empty_res;
    }
    const GenesisRecipe *recipe = find_builtin_recipe(truth->recipe_id);
    if (!recipe || !recipe->inhabited) {
        return empty_res;
    }

    // 1. 按历史演化后的真实户数、扩建房间数与完好/残垣状态构建模块 3 空间生长需求单
    cluster::ClusterDemandSpec spec;
    spec.cluster_id = truth->settlement_id;
    spec.seed = truth->seed;
    spec.anchor_x = truth->x;
    spec.anchor_z = truth->z;
    spec.circulation_tier = recipe->circulation_tier;
    spec.earthwork_policy = recipe->earthwork_policy;
    spec.condition = truth->condition;

    const int visual_hh = std::max<int>(1, truth->households > 0 ? truth->households : recipe->min_households);
    const double food_each = (truth->households > 0) ? (truth->food_stock / (visual_hh + 1.0)) : 0.0;
    for (int h = 0; h < visual_hh; ++h) {
        cluster::CompoundDemand cd;
        cd.household_id = static_cast<uint32_t>(h + 1);
        cd.indoor_rooms = (h < int(truth->expanded_rooms)) ? 3 : 2;
        cd.want_porch = true;
        cd.want_courtyard = recipe->prefer_courtyard && (h % 2 == 0);
        cd.allow_split_level = true;
        cd.material = recipe->primary_material;
        cd.facilities.push_back({ "hearth", 16.0, "firewood", 5.0, 0.0 });
        cd.facilities.push_back({ "wooden_chest", 80.0, "millet", food_each, 0.06 });
        spec.compounds.push_back(std::move(cd));
    }

    if (recipe->primary_industry_facility == "blast_furnace") {
        spec.standalone_facilities.push_back({ "blast_furnace", false, 2, 2, 240.0, "iron_ore",
                truth->ore_stock, building::BuildMaterial::BrickStone });
        spec.standalone_facilities.push_back({ "ingot_store", false, 2, 2, 240.0, "iron_ingot",
                truth->ingot_stock, building::BuildMaterial::BrickStone });
    } else if (recipe->primary_industry_facility == "trade_warehouse") {
        spec.standalone_facilities.push_back({ "trade_warehouse", true, 3, 2, 480.0, "timber",
                truth->timber_stock, building::BuildMaterial::BrickStone });
    } else {
        spec.standalone_facilities.push_back({ "bulk_granary", recipe->cultivated_plots > 0, 2, 2, 360.0, "millet",
                food_each, recipe->primary_material });
        spec.standalone_facilities.push_back({ "timber_yard", false, 2, 2, 240.0, "timber",
                truth->timber_stock, building::BuildMaterial::Timber });
    }
    for (int p = 0; p < recipe->cultivated_plots; ++p) {
        spec.cultivated_plots.push_back({ 9.5, 7.5, true });
    }

    cluster::GrownClusterResult grown = cluster::grow_building_cluster(p_terrain, spec, r_surface, r_buildings);

    // 2. 叠加玩家曾在此镇留下的紧凑二进制构件/地表增量差值（若有：按命令序列重放于程序化生长基底之上）
    std::string ignore_err;
    if (!truth->player_surface_delta.empty()) {
        surface::SurfaceDeltaBatch sbatch;
        if (surface::decode_surface_delta_batch(
                    truth->player_surface_delta.data(), truth->player_surface_delta.size(), sbatch, ignore_err)) {
            for (const surface::SurfaceDeltaRecord &rec : sbatch.records) {
                r_surface.apply(rec.command);
            }
        }
    }
    if (!truth->player_building_delta.empty()) {
        building::BuildingDeltaBatch bbatch;
        if (building::decode_building_delta_batch(
                    truth->player_building_delta.data(), truth->player_building_delta.size(), bbatch, ignore_err)) {
            std::vector<building::BuildingCommand> cmds;
            cmds.reserve(bbatch.records.size());
            for (const building::BuildingDeltaRecord &rec : bbatch.records) {
                cmds.push_back(rec.command);
            }
            r_buildings.apply_batch(cmds, true);
        }
    }

    // 3. 同步真实人口与周边自然资源池到模块 4 经济折叠器
    r_economy.set_bounds(grown.hub_x, grown.hub_z, 52.0);
    economy::LocalResourcePool forest_pool;
    forest_pool.id = 1;
    forest_pool.item = "standing_tree";
    forest_pool.x = grown.hub_x + 28.0;
    forest_pool.z = grown.hub_z + 24.0;
    forest_pool.current_stock = truth->local_forest_stock;
    forest_pool.max_stock = 300.0;
    forest_pool.regrowth_per_day = 1.2;
    r_economy.upsert_resource_pool(forest_pool);

    economy::LocalResourcePool mineral_pool;
    mineral_pool.id = 2;
    mineral_pool.item = "iron_ore";
    mineral_pool.x = grown.hub_x - 26.0;
    mineral_pool.z = grown.hub_z + 20.0;
    mineral_pool.current_stock = truth->local_mineral_stock;
    mineral_pool.max_stock = 300.0;
    mineral_pool.regrowth_per_day = 0.0;
    r_economy.upsert_resource_pool(mineral_pool);

    uint32_t aid = 1;
    for (size_t i = 0; i < grown.compounds.size() && aid <= truth->population; ++i) {
        const auto &comp = grown.compounds[i];
        const building::FacilityId work_fid = !grown.facility_ids.empty()
                ? grown.facility_ids[i % grown.facility_ids.size()]
                : 0;
        for (int m = 0; m < 2 && aid <= truth->population; ++m) {
            economy::AgentRecord ag;
            ag.id = aid++;
            ag.role_tag = recipe->primary_industry_facility;
            ag.home_suite_id = comp.suite_id;
            ag.home_cell = comp.main_room_cell;
            ag.assigned_facility_id = work_fid;
            ag.cycle_epoch_s = static_cast<double>(ag.id * 13);
            r_economy.upsert_agent(std::move(ag));
        }
    }

    return grown;
}

std::vector<uint8_t> WorldHumanSimulation::encode_raw_truth() const {
    // 紧凑字典表索引 recipe_id，使每座聚落无需重复写长字符串（单镇仅 ~85 字节 << 1 KB！）
    std::vector<std::string> recipe_dict;
    std::map<std::string, uint16_t> recipe_to_idx;
    for (const auto &kv : settlements_) {
        if (!recipe_to_idx.count(kv.second.recipe_id)) {
            const uint16_t idx = static_cast<uint16_t>(recipe_dict.size());
            recipe_to_idx[kv.second.recipe_id] = idx;
            recipe_dict.push_back(kv.second.recipe_id);
        }
    }

    ByteWriter w;
    w.u32(WORLD_TRUTH_MAGIC);
    w.u32(1u);
    w.f64(current_time_s_);
    w.f64(day_seconds_);

    w.u16(static_cast<uint16_t>(recipe_dict.size()));
    for (const std::string &r : recipe_dict) {
        w.str(r);
    }

    w.u32(static_cast<uint32_t>(settlements_.size()));
    for (const auto &kv : settlements_) {
        const CompactSettlementTruth &s = kv.second;
        w.u32(s.settlement_id);
        w.i32(s.group_node);
        w.i32(s.island_id);
        w.u16(recipe_to_idx.at(s.recipe_id));
        w.u64(s.seed);
        w.f32(static_cast<float>(s.x));
        w.f32(static_cast<float>(s.y));
        w.f32(static_cast<float>(s.z));
        w.u16(s.households);
        w.u16(s.population);
        w.u16(s.expanded_rooms);
        w.u8(static_cast<uint8_t>(s.condition));
        w.f32(static_cast<float>(s.food_stock));
        w.f32(static_cast<float>(s.timber_stock));
        w.f32(static_cast<float>(s.ore_stock));
        w.f32(static_cast<float>(s.ingot_stock));
        w.f32(static_cast<float>(s.local_forest_stock));
        w.f32(static_cast<float>(s.local_mineral_stock));
        w.f32(static_cast<float>(s.starve_days));

        w.u32(static_cast<uint32_t>(s.player_surface_delta.size()));
        if (!s.player_surface_delta.empty()) {
            w.raw(s.player_surface_delta.data(), s.player_surface_delta.size());
        }
        w.u32(static_cast<uint32_t>(s.player_building_delta.size()));
        if (!s.player_building_delta.empty()) {
            w.raw(s.player_building_delta.data(), s.player_building_delta.size());
        }
    }

    w.u32(static_cast<uint32_t>(flights_.size()));
    for (const auto &kv : flights_) {
        const TradeFlightPulse &f = kv.second;
        w.u32(f.flight_id);
        w.u32(f.origin_settlement_id);
        w.u32(f.dest_settlement_id);
        w.f64(f.departure_time_s);
        w.f64(f.arrival_time_s);
        w.f64(f.leg_duration_s);
        w.str(f.cargo_item);
        w.f32(static_cast<float>(f.cargo_amount));
        w.f32(static_cast<float>(f.max_hold_capacity));
    }
    return w.take();
}

bool WorldHumanSimulation::decode_raw_truth(const uint8_t *p_data, size_t p_size, std::string &r_error) {
    ByteReader r(p_data, p_size);
    uint32_t magic = 0, ver = 0;
    if (!r.u32(magic) || magic != WORLD_TRUTH_MAGIC || !r.u32(ver) || ver != 1u) {
        r_error = "全星聚落真相魔数或版本不匹配";
        return false;
    }
    WorldHumanSimulation staging;
    uint16_t dict_n = 0;
    if (!r.f64(staging.current_time_s_) || !r.f64(staging.day_seconds_) || !r.u16(dict_n) || dict_n > 4096u) {
        r_error = "全星聚落真相头部损坏";
        return false;
    }
    std::vector<std::string> recipe_dict(dict_n);
    for (uint16_t i = 0; i < dict_n; ++i) {
        if (!r.str(recipe_dict[i])) {
            r_error = "全星聚落配方字典损坏";
            return false;
        }
    }

    uint32_t scount = 0;
    if (!r.u32(scount) || scount > 500000u) {
        r_error = "全星聚落数量越界";
        return false;
    }
    for (uint32_t i = 0; i < scount; ++i) {
        CompactSettlementTruth s;
        uint16_t ridx = 0;
        uint8_t cond = 0;
        float fx = 0, fy = 0, fz = 0, ffood = 0, ftim = 0, fore = 0, fing = 0, ffor = 0, fmin = 0, fstarve = 0;
        if (!r.u32(s.settlement_id) || !r.i32(s.group_node) || !r.i32(s.island_id) ||
                !r.u16(ridx) || ridx >= dict_n || !r.u64(s.seed) ||
                !r.f32(fx) || !r.f32(fy) || !r.f32(fz) ||
                !r.u16(s.households) || !r.u16(s.population) || !r.u16(s.expanded_rooms) || !r.u8(cond) ||
                !r.f32(ffood) || !r.f32(ftim) || !r.f32(fore) || !r.f32(fing) ||
                !r.f32(ffor) || !r.f32(fmin) || !r.f32(fstarve) ||
                cond > static_cast<uint8_t>(cluster::ClusterCondition::RuinedWalls)) {
            r_error = "全星聚落真相条目字段截断";
            return false;
        }
        s.recipe_id = recipe_dict[ridx];
        s.x = fx;
        s.y = fy;
        s.z = fz;
        s.condition = static_cast<cluster::ClusterCondition>(cond);
        s.food_stock = ffood;
        s.timber_stock = ftim;
        s.ore_stock = fore;
        s.ingot_stock = fing;
        s.local_forest_stock = ffor;
        s.local_mineral_stock = fmin;
        s.starve_days = fstarve;
        s.last_settled_time_s = staging.current_time_s_;

        uint32_t sd_len = 0, bd_len = 0;
        if (!r.u32(sd_len) || sd_len > r.remaining()) {
            r_error = "地表增量差值越界";
            return false;
        }
        s.player_surface_delta.resize(sd_len);
        if (sd_len > 0 && !r.raw(s.player_surface_delta.data(), sd_len)) return false;

        if (!r.u32(bd_len) || bd_len > r.remaining()) {
            r_error = "建筑增量差值越界";
            return false;
        }
        s.player_building_delta.resize(bd_len);
        if (bd_len > 0 && !r.raw(s.player_building_delta.data(), bd_len)) return false;

        const double due = staging.compute_next_settlement_guard_s(s);
        staging.settlements_[s.settlement_id] = std::move(s);
        if (std::isfinite(due)) {
            staging.schedule_event(due, GlobalEventKind::SettlementGuardDue, staging.settlements_.rbegin()->first);
        }
    }

    uint32_t fcount = 0;
    if (!r.u32(fcount) || fcount > 500000u) {
        r_error = "全星商船航班数越界";
        return false;
    }
    uint32_t max_fid = 0;
    for (uint32_t i = 0; i < fcount; ++i) {
        TradeFlightPulse f;
        float fcargo = 0, fcap = 0;
        if (!r.u32(f.flight_id) || !r.u32(f.origin_settlement_id) || !r.u32(f.dest_settlement_id) ||
                !r.f64(f.departure_time_s) || !r.f64(f.arrival_time_s) || !r.f64(f.leg_duration_s) ||
                !r.str(f.cargo_item) || !r.f32(fcargo) || !r.f32(fcap)) {
            r_error = "全星商船脉冲条目损坏";
            return false;
        }
        f.cargo_amount = fcargo;
        f.max_hold_capacity = fcap;
        max_fid = std::max(max_fid, f.flight_id);
        staging.flights_[f.flight_id] = f;
        staging.schedule_event(f.arrival_time_s, GlobalEventKind::TradeFlightArrival, f.flight_id);
    }
    if (!r.eof()) {
        r_error = "全星聚落真相存在多余尾字节";
        return false;
    }
    staging.next_flight_id_ = max_fid + 1;
    *this = std::move(staging);
    return true;
}

std::vector<uint8_t> WorldHumanSimulation::encode_zlib_archive(int p_compression_level) const {
    const std::vector<uint8_t> raw = encode_raw_truth();
    uLongf bound = compressBound(static_cast<uLong>(raw.size()));
    std::vector<uint8_t> zbuf(bound);
    const int lvl = std::clamp(p_compression_level, 1, 9);
    const int rc = compress2(zbuf.data(), &bound, raw.data(), static_cast<uLong>(raw.size()), lvl);
    if (rc != Z_OK) {
        return {};
    }
    zbuf.resize(bound);

    ByteWriter w;
    w.u32(WORLD_ARCHIVE_MAGIC);
    w.u32(1u);
    w.u32(static_cast<uint32_t>(raw.size()));
    w.u32(static_cast<uint32_t>(zbuf.size()));
    w.raw(zbuf.data(), zbuf.size());
    return w.take();
}

bool WorldHumanSimulation::decode_zlib_archive(const uint8_t *p_data, size_t p_size, std::string &r_error) {
    ByteReader r(p_data, p_size);
    uint32_t magic = 0, ver = 0, raw_len = 0, z_len = 0;
    if (!r.u32(magic) || magic != WORLD_ARCHIVE_MAGIC || !r.u32(ver) || ver != 1u ||
            !r.u32(raw_len) || !r.u32(z_len) || z_len != r.remaining() || raw_len > (256u << 20)) {
        r_error = "全星 zlib 归档头损坏";
        return false;
    }
    std::vector<uint8_t> zbuf(z_len);
    if (z_len > 0 && !r.raw(zbuf.data(), z_len)) {
        r_error = "全星 zlib 压缩流读取失败";
        return false;
    }
    std::vector<uint8_t> raw;
    if (!zlib_inflate(zbuf.data(), zbuf.size(), raw, raw_len, r_error)) {
        return false;
    }
    return decode_raw_truth(raw.data(), raw.size(), r_error);
}

} // namespace human::genesis
