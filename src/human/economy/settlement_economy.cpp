#include "settlement_economy.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "human/shared/binary_codec.h"

namespace human::economy {

namespace {

constexpr uint32_t ECONOMY_STATE_MAGIC = 0x31534548u; // "HES1"
constexpr double DEMOGRAPHIC_CHECK_DAYS = 0.5;        // 每半个游戏日固定时刻结算一次口粮、扩建与荒废判据

bool is_pure_storage_facility(const building::Facility &p_fac) noexcept {
    return p_fac.process.inputs.empty() && p_fac.process.outputs.empty();
}

} // namespace

SettlementEconomy::SettlementEconomy(uint32_t p_settlement_id,
        const EconomyRules &p_rules,
        const FocusRules &p_focus_rules) :
        settlement_id_(p_settlement_id),
        scope_path_("/human/settlement/" + std::to_string(p_settlement_id)),
        rules_(p_rules),
        fold_gate_(p_focus_rules) {}

void SettlementEconomy::upsert_resource_pool(LocalResourcePool p_pool) {
    if (p_pool.id == 0) {
        p_pool.id = static_cast<ResourcePoolId>(resource_pools_.size() + 1);
    }
    p_pool.current_stock = std::clamp(p_pool.current_stock, 0.0, std::max(0.0, p_pool.max_stock));
    resource_pools_[p_pool.id] = std::move(p_pool);
    ++revision_;
}

bool SettlementEconomy::deplete_resource_pool(ResourcePoolId p_pool_id, double p_amount) {
    const auto it = resource_pools_.find(p_pool_id);
    if (it == resource_pools_.end() || !(p_amount > 0.0)) {
        return false;
    }
    const double before = it->second.current_stock;
    it->second.current_stock = std::max(0.0, before - p_amount);
    if (std::abs(it->second.current_stock - before) > 1e-9) {
        ++revision_;
        return true;
    }
    return false;
}

const LocalResourcePool *SettlementEconomy::find_resource_pool(ResourcePoolId p_id) const noexcept {
    const auto it = resource_pools_.find(p_id);
    return it != resource_pools_.end() ? &it->second : nullptr;
}

void SettlementEconomy::upsert_agent(AgentRecord p_agent) {
    if (p_agent.id == 0) {
        p_agent.id = static_cast<AgentId>(agents_.size() + 1);
    }
    agents_[p_agent.id] = std::move(p_agent);
    ++revision_;
}

const FacilityRuntimeState *SettlementEconomy::find_facility_state(building::FacilityId p_id) const noexcept {
    const auto it = facility_states_.find(p_id);
    return it != facility_states_.end() ? &it->second : nullptr;
}

double SettlementEconomy::compute_effective_cycle_seconds(
        const building::Facility &p_fac, double p_haul_dist_m) const noexcept {
    const double base_s = std::max(1.0, p_fac.process.cycle_seconds);
    const double walk_v = std::max(0.3, rules_.walk_speed_mps);
    const double haul_s = (2.0 * std::max(0.0, p_haul_dist_m)) / walk_v;
    // 有人值守设施将昼夜打烊固定占空比折入周期常量，使天黑天亮在折叠态 0 事件触发且展开/折叠双轨积分完全一致！
    const double duty = p_fac.process.requires_operator
            ? std::clamp(rules_.daytime_duty_ratio, 0.1, 1.0)
            : 1.0;
    return (base_s + haul_s) / duty;
}

void SettlementEconomy::sync_facility_roster(const building::BuildingWorld &p_buildings) {
    for (auto it = facility_states_.begin(); it != facility_states_.end();) {
        if (!p_buildings.find_facility(it->first)) {
            supply_index_.invalidate_facility(it->first);
            it = facility_states_.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto &kv : p_buildings.facilities()) {
        auto &rt = facility_states_[kv.first];
        if (rt.facility_id == 0) {
            rt.facility_id = kv.first;
            rt.effective_cycle_s = compute_effective_cycle_seconds(kv.second, 0.0);
        }
    }
}

void SettlementEconomy::refresh_facility_bindings_and_rates(
        building::BuildingWorld &r_buildings,
        const std::set<building::FacilityId> *p_subset) {
    sync_facility_roster(r_buildings);
    supply_index_.rebuild_summaries(r_buildings, resource_pools_);

    auto has_assigned_worker = [&](building::FacilityId fid) -> bool {
        for (const auto &akv : agents_) {
            if (akv.second.assigned_facility_id == fid) {
                return true;
            }
        }
        return false;
    };

    for (auto &kv : facility_states_) {
        if (p_subset && !p_subset->count(kv.first)) {
            continue;
        }
        const building::Facility *fac = r_buildings.find_facility(kv.first);
        FacilityRuntimeState &rt = kv.second;
        if (!fac || fac->health <= 0.05f) {
            rt.fold_state = sim::FoldState::Dormant;
            rt.wait_reason = "damaged";
            continue;
        }
        if (is_pure_storage_facility(*fac)) {
            // 纯储物箱/粮囤/体容积粮仓无主动化学/生产循环：静态守恒 Steady（遇雨且护盾失效时在天气推进中结算霉变）
            rt.fold_state = (fac->total_stock() > 1e-9) ? sim::FoldState::Steady : sim::FoldState::Dormant;
            rt.starved_input = false;
            rt.blocked_output_full = false;
            rt.wait_reason.clear();
            continue;
        }
        if (fac->process.requires_operator && !has_assigned_worker(fac->id)) {
            rt.fold_state = sim::FoldState::Dormant;
            rt.wait_reason = "no_operator";
            continue;
        }

        // 检查产出容积是否已满且周边无可用归仓箱
        double out_batch = 0.0;
        std::string first_out_item;
        for (const auto &oa : fac->process.outputs) {
            out_batch += oa.amount;
            if (first_out_item.empty()) first_out_item = oa.item;
        }
        if (out_batch > 0.0 && fac->free_capacity() + 1e-9 < out_batch) {
            const SupplyBinding sink = supply_index_.resolve_output_sink(
                    fac->id, first_out_item, out_batch, r_buildings, rules_.max_carry_walk_m);
            if (!sink.valid) {
                rt.fold_state = sim::FoldState::Steady;
                rt.blocked_output_full = true;
                rt.starved_input = false;
                rt.wait_reason = "output_full";
                continue;
            }
        }
        rt.blocked_output_full = false;

        // 检查全部输入原料（优先同屋/同套间，不足查 32 m 摘要并沿门户图绑定；缺料则贴条切入 Dormant！）
        double max_haul_m = 0.0;
        bool all_inputs_ready = true;
        for (const auto &ia : fac->process.inputs) {
            if (ia.amount <= 0.0) continue;
            const SupplyBinding bind = supply_index_.resolve_input_binding(
                    fac->id, ia.item, ia.amount, r_buildings, resource_pools_, rules_.max_carry_walk_m);
            if (!bind.valid) {
                all_inputs_ready = false;
                rt.wait_reason = "missing:" + ia.item;
                break;
            }
            max_haul_m = std::max(max_haul_m, bind.walk_distance_m);
        }

        if (!all_inputs_ready) {
            rt.starved_input = true;
            rt.fold_state = sim::FoldState::Dormant;
            continue;
        }

        rt.starved_input = false;
        rt.wait_reason.clear();
        rt.effective_cycle_s = compute_effective_cycle_seconds(*fac, max_haul_m);
        rt.fold_state = sim::FoldState::Periodic;
    }
}

double SettlementEconomy::inject_stock_and_wake(building::BuildingWorld &r_buildings,
        building::FacilityId p_target_facility, const std::string &p_item, double p_amount) {
    const building::Facility *before_f = r_buildings.find_facility(p_target_facility);
    if (!before_f || !(p_amount > 0.0) || p_item.empty()) {
        return 0.0;
    }
    const double before_amt = before_f->stock_of(p_item);
    r_buildings.apply(building::BuildingCommand::adjust_stock(p_target_facility, p_item, p_amount), false);
    const building::Facility *after_f = r_buildings.find_facility(p_target_facility);
    const double added = after_f ? std::max(0.0, after_f->stock_of(p_item) - before_amt) : 0.0;
    if (added > 1e-9) {
        const building::Chunk2 ch = building::chunk_of_cell(after_f->anchor_cell.gx, after_f->anchor_cell.gz);
        const std::vector<building::FacilityId> woken = supply_index_.notify_stock_added(ch, p_item, added);
        if (!woken.empty()) {
            const std::set<building::FacilityId> subset(woken.begin(), woken.end());
            refresh_facility_bindings_and_rates(r_buildings, &subset);
        }
        ++revision_;
    }
    return added;
}

void SettlementEconomy::on_portal_locks_changed(building::BuildingWorld &r_buildings,
        const std::vector<building::PortalId> &p_changed_portals) {
    // 铁律 3.2.2：远方锁门/解锁在折叠态原地执行微秒级代数重绑与守卫重算，绝不触发展开（is_unfolded 保持原样）！
    std::set<building::FacilityId> affected_set;
    building::VisitorContext public_probe{ 0, 0, 0, false };
    for (building::PortalId pid : p_changed_portals) {
        const bool blocked = !r_buildings.can_pass_portal(public_probe, pid, 12.0);
        const std::vector<building::FacilityId> list = supply_index_.notify_portal_lock_changed(pid, blocked);
        affected_set.insert(list.begin(), list.end());
    }
    if (!affected_set.empty()) {
        refresh_facility_bindings_and_rates(r_buildings, &affected_set);
    }
    compute_next_guards(r_buildings, WeatherForcing{});
    ++revision_;
}

void SettlementEconomy::compute_next_guards(
        const building::BuildingWorld &p_buildings, const WeatherForcing &p_weather) noexcept {
    (void)p_weather;
    guards_ = sim::GuardSet{};
    double earliest_s = sim::GuardSet::never;
    bool any_periodic = false;
    bool any_steady = false;

    for (const auto &kv : facility_states_) {
        const FacilityRuntimeState &rt = kv.second;
        if (rt.fold_state == sim::FoldState::Periodic) {
            any_periodic = true;
            const double rem = std::max(0.0, rt.effective_cycle_s - rt.cycle_accumulator_s);
            earliest_s = std::min(earliest_s, rem);
        } else if (rt.fold_state == sim::FoldState::Steady) {
            any_steady = true;
        }
    }

    // 自然资源池再生唤醒守卫：若林木正在长回且有休眠伐木设施等待，预估长够 1 份原料的精确唤醒秒数
    for (const auto &pkv : resource_pools_) {
        const LocalResourcePool &pool = pkv.second;
        if (pool.regrowth_per_day <= 1e-9 || pool.current_stock >= pool.max_stock - 1e-6) {
            continue;
        }
        const double rate_per_s = pool.regrowth_per_day / std::max(1.0, rules_.day_seconds);
        // 找到等待该资源池物资的最小单周期需求量
        double min_need = sim::GuardSet::never;
        for (const auto &fkv : p_buildings.facilities()) {
            const auto st_it = facility_states_.find(fkv.first);
            if (st_it == facility_states_.end() || !st_it->second.starved_input) continue;
            for (const auto &ia : fkv.second.process.inputs) {
                if (ia.item == pool.item && ia.amount > pool.current_stock) {
                    min_need = std::min(min_need, ia.amount);
                }
            }
        }
        if (std::isfinite(min_need)) {
            const double wake_s = (min_need - pool.current_stock) / rate_per_s;
            earliest_s = std::min(earliest_s, std::max(0.1, wake_s));
            any_periodic = true;
        }
    }

    // 居民口粮与扩建/荒废定检守卫
    if (!agents_.empty()) {
        const double check_period_s = std::max(10.0, rules_.day_seconds * DEMOGRAPHIC_CHECK_DAYS);
        const double rem_check_s = std::max(0.0, check_period_s - expansion_check_accum_s_);
        earliest_s = std::min(earliest_s, rem_check_s);
        any_periodic = true;
    }

    guards_.threshold = earliest_s;

    if (fold_gate_.unfolded()) {
        fold_state_ = sim::FoldState::Unfolded;
        fold_reason_ = fold_gate_.active_inside_ring()
                ? sim::FoldStateReason::ForcedFineNearPlayer
                : sim::FoldStateReason::CooldownWaiting;
    } else if (any_periodic) {
        fold_state_ = sim::FoldState::Periodic;
        fold_reason_ = sim::FoldStateReason::PeriodicLocked;
    } else if (any_steady) {
        fold_state_ = sim::FoldState::Steady;
        fold_reason_ = sim::FoldStateReason::SteadyConverged;
    } else {
        fold_state_ = sim::FoldState::Dormant;
        fold_reason_ = sim::FoldStateReason::IdleZeroFlux;
    }
}

void SettlementEconomy::try_shift_idle_workers(
        const building::BuildingWorld &p_buildings, EconomyStepReport &r_rep) {
    // 找出缺操作员但原料齐全的设施，让绑定在断料休眠（starved_input）设施上的闲置居民自动转职！
    for (auto &akv : agents_) {
        AgentRecord &ag = akv.second;
        const FacilityRuntimeState *cur_st = find_facility_state(ag.assigned_facility_id);
        if (!cur_st || !cur_st->starved_input) {
            continue;
        }
        for (const auto &fkv : p_buildings.facilities()) {
            const building::Facility &cand = fkv.second;
            if (cand.id == ag.assigned_facility_id || !cand.process.requires_operator || is_pure_storage_facility(cand)) {
                continue;
            }
            const FacilityRuntimeState *cand_st = find_facility_state(cand.id);
            if (!cand_st || cand_st->wait_reason != "no_operator") {
                continue;
            }
            ag.assigned_facility_id = cand.id;
            ag.role_tag = cand.process.recipe_tag.empty() ? cand.kind_key : cand.process.recipe_tag;
            ag.cycle_epoch_s = sim_time_s_;
            ++total_job_shifts_;
            ++r_rep.job_shifts;
            break;
        }
    }
}

double SettlementEconomy::total_settlement_stock_of(
        const building::BuildingWorld &p_buildings, const std::string &p_item) const {
    double sum = 0.0;
    for (const auto &kv : p_buildings.facilities()) {
        sum += kv.second.stock_of(p_item);
    }
    return sum;
}

double SettlementEconomy::deduct_settlement_stock(
        building::BuildingWorld &r_buildings, const std::string &p_item, double p_amount) {
    double left = std::max(0.0, p_amount);
    for (const auto &kv : r_buildings.facilities()) {
        if (left <= 1e-9) break;
        const double avail = kv.second.stock_of(p_item);
        if (avail <= 1e-9) continue;
        const double take = std::min(left, avail);
        r_buildings.apply(building::BuildingCommand::adjust_stock(kv.first, p_item, -take), false);
        left -= take;
    }
    return p_amount - left;
}

void SettlementEconomy::evaluate_organic_expansion_or_abandonment(
        double p_dt_s,
        surface::HumanSurface &r_surface,
        building::BuildingWorld &r_buildings,
        EconomyStepReport &r_rep) {
    if (agents_.empty()) {
        return;
    }
    const double check_period_s = std::max(10.0, rules_.day_seconds * DEMOGRAPHIC_CHECK_DAYS);
    expansion_check_accum_s_ += p_dt_s;
    if (expansion_check_accum_s_ + 1e-9 < check_period_s) {
        return;
    }
    while (expansion_check_accum_s_ + 1e-9 >= check_period_s) {
        expansion_check_accum_s_ -= check_period_s;
        const double elapsed_days = check_period_s / std::max(1.0, rules_.day_seconds);

        // 1. 居民真实口粮消耗（优先吃 millet，其次 dried_grain）
        const double food_need = static_cast<double>(agents_.size()) * rules_.food_per_agent_per_day * elapsed_days;
        double eaten = deduct_settlement_stock(r_buildings, "millet", food_need);
        if (eaten + 1e-6 < food_need) {
            eaten += deduct_settlement_stock(r_buildings, "dried_grain", food_need - eaten);
        }

        if (eaten + 1e-6 < food_need * 0.5) {
            consecutive_starve_days_ += elapsed_days;
            for (auto &akv : agents_) {
                akv.second.satiety = std::max(0.0f, akv.second.satiety - 0.2f);
            }
        } else {
            consecutive_starve_days_ = 0.0;
            for (auto &akv : agents_) {
                akv.second.satiety = std::min(1.0f, akv.second.satiety + 0.2f);
            }
        }

        // 2. 连续断粮超限 -> 真实弃屋荒废闭环（迁走一户居民、地表留痕进入荒废自然演替、房屋风化破损）
        if (consecutive_starve_days_ >= rules_.abandon_starve_days && !agents_.empty()) {
            const AgentRecord leaving = agents_.begin()->second;
            agents_.erase(agents_.begin());
            consecutive_starve_days_ = 0.0;
            ++total_abandonments_;
            ++r_rep.households_abandoned;

            // 将该户屋顶风化破损，若全村彻底迁空则全部地表路迹农田进入荒废演替恢复山林
            r_buildings.apply(building::BuildingCommand::damage_cell(leaving.home_cell, 0.85f, true), true);
            if (agents_.empty()) {
                std::vector<surface::SurfaceCommand> ab_cmds;
                for (const auto &mkv : r_surface.marks()) {
                    ab_cmds.push_back(surface::SurfaceCommand::set_abandoned(mkv.first, true, 1.0));
                }
                if (!ab_cmds.empty()) {
                    r_surface.apply_batch(ab_cmds);
                }
            }
            refresh_facility_bindings_and_rates(r_buildings);
            continue;
        }

        // 3. 余粮与木材盈余充沛 -> 真实消耗库存有机扩建一间新储物/居住单间！
        const double food_stock = total_settlement_stock_of(r_buildings, "millet") +
                total_settlement_stock_of(r_buildings, "dried_grain");
        const double timber_stock = total_settlement_stock_of(r_buildings, "timber");
        if (food_stock >= rules_.expand_food_threshold && timber_stock >= rules_.expand_timber_threshold) {
            // 在已有建筑格旁寻找一处空邻格扩建 2m×2m 附属厢房并增设新木箱
            building::GridCell3 build_spot{};
            double spot_base_y = 0.0;
            building::CardinalDir attach_from = building::CardinalDir::North;
            bool found_spot = false;
            for (const auto &ckv : r_buildings.cells()) {
                if (ckv.first.story != 0) continue;
                static const std::pair<building::CardinalDir, std::pair<int32_t, int32_t>> OFFSETS[4] = {
                    { building::CardinalDir::South, { 0, -1 } },
                    { building::CardinalDir::North, { 0, 1 } },
                    { building::CardinalDir::West, { 1, 0 } },
                    { building::CardinalDir::East, { -1, 0 } },
                };
                for (const auto & item : OFFSETS) {
                    const building::GridCell3 cand{
                        ckv.first.gx + item.second.first,
                        ckv.first.gz + item.second.second,
                        0
                    };
                    if (!r_buildings.find_cell(cand) && r_buildings.room_at(cand) == 0) {
                        build_spot = cand;
                        spot_base_y = ckv.second.base_y_m;
                        attach_from = item.first;
                        found_spot = true;
                        break;
                    }
                }
                if (found_spot) break;
            }

            if (found_spot) {
                double need_f = rules_.expand_food_cost;
                const double took_m = deduct_settlement_stock(r_buildings, "millet", need_f);
                if (took_m < need_f) {
                    deduct_settlement_stock(r_buildings, "dried_grain", need_f - took_m);
                }
                deduct_settlement_stock(r_buildings, "timber", rules_.expand_timber_cost);

                std::vector<building::BuildingCommand> exp_cmds;
                building::CellPiece ncp;
                ncp.cell = build_spot;
                ncp.base_y_m = spot_base_y;
                ncp.foundation = building::FoundationKind::StiltPiers;
                ncp.roof = building::RoofKind::LeanToS;
                ncp.material = building::BuildMaterial::Timber;
                exp_cmds.push_back(building::BuildingCommand::set_cell(ncp));

                for (building::CardinalDir side : { building::CardinalDir::North, building::CardinalDir::East,
                             building::CardinalDir::South, building::CardinalDir::West }) {
                    building::EdgeWallPiece wp;
                    wp.key = building::edge_of_cell_side(build_spot, side);
                    wp.base_y_m = spot_base_y;
                    wp.kind = (side == attach_from) ? building::WallKind::Doorway : building::WallKind::SolidWall;
                    wp.material = building::BuildMaterial::Timber;
                    exp_cmds.push_back(building::BuildingCommand::set_wall(wp));
                }

                building::Facility new_chest;
                new_chest.id = r_buildings.facilities().empty() ? 9001 : (r_buildings.facilities().rbegin()->first + 1);
                new_chest.kind_key = "wooden_chest";
                new_chest.form = building::FacilityForm::IndoorPlaced;
                new_chest.anchor_cell = build_spot;
                new_chest.base_y_m = spot_base_y;
                new_chest.base_capacity = 60.0;
                exp_cmds.push_back(building::BuildingCommand::upsert_facility(std::move(new_chest)));

                r_buildings.apply_batch(exp_cmds, true);
                ++total_expansions_;
                ++r_rep.rooms_expanded;
                refresh_facility_bindings_and_rates(r_buildings);
            }
        }
    }
}

void SettlementEconomy::advance_substep_exact(
        double p_dt_s,
        const WeatherForcing &p_weather,
        surface::HumanSurface &r_surface,
        building::BuildingWorld &r_buildings,
        EconomyStepReport &r_rep) {
    const double day_s = std::max(1.0, rules_.day_seconds);
    const double dt_days = p_dt_s / day_s;

    // 1. 自然资源池再生；若从枯竭恢复有量，即时通知对应 32 m 区块贴条唤醒休眠采伐设施！
    std::set<building::FacilityId> woken_facilities;
    for (auto &pkv : resource_pools_) {
        LocalResourcePool &pool = pkv.second;
        if (pool.regrowth_per_day > 0.0 && pool.current_stock < pool.max_stock) {
            const double before = pool.current_stock;
            pool.current_stock = std::min(pool.max_stock, before + pool.regrowth_per_day * dt_days);
            const double added = pool.current_stock - before;
            if (added > 1e-9) {
                const auto w = supply_index_.notify_stock_added(pool.chunk(), pool.item, added);
                woken_facilities.insert(w.begin(), w.end());
            }
        }
    }

    // 2. 淋雨霉变解析精确解（指数衰减满足 f(dt1 + dt2) == f(dt2) ∘ f(dt1)，展开逐帧与折叠大步严格零偏差！）
    if (p_weather.is_raining && dt_days > 0.0) {
        for (const auto &fkv : r_buildings.facilities()) {
            const building::Facility &fac = fkv.second;
            if (fac.process.rain_spoilage_per_day <= 0.0 || fac.effective_shield.rain_shield >= 0.5f) {
                continue;
            }
            const double factor = 1.0 - std::exp(-fac.process.rain_spoilage_per_day * dt_days);
            if (factor <= 1e-12) continue;
            const std::string &spoil_key = fac.process.spoiled_item;
            std::vector<std::pair<std::string, double>> losses;
            for (const auto &sk : fac.stocks) {
                if (sk.first != spoil_key && sk.second > 1e-9) {
                    losses.emplace_back(sk.first, sk.second * factor);
                }
            }
            double total_spoil = 0.0;
            for (const auto &ls : losses) {
                r_buildings.apply(building::BuildingCommand::adjust_stock(fac.id, ls.first, -ls.second), false);
                total_spoil += ls.second;
            }
            if (total_spoil > 1e-9 && !spoil_key.empty()) {
                r_buildings.apply(building::BuildingCommand::adjust_stock(fac.id, spoil_key, total_spoil), false);
                r_rep.spoiled_amount += total_spoil;
            }
        }
    }

    // 3. 推进所有 Periodic 设施的控制体生产积分器并在到钟时刻执行原子物质守恒转化
    bool need_rebind = !woken_facilities.empty();
    for (auto &kv : facility_states_) {
        FacilityRuntimeState &rt = kv.second;
        if (rt.fold_state != sim::FoldState::Periodic) {
            continue;
        }
        rt.cycle_accumulator_s += p_dt_s;
        while (rt.cycle_accumulator_s + 1e-9 >= rt.effective_cycle_s) {
            const building::Facility *fac = r_buildings.find_facility(rt.facility_id);
            if (!fac) {
                rt.cycle_accumulator_s = 0.0;
                need_rebind = true;
                break;
            }

            // 校验并锁定全部输入源够扣一个批次
            struct DeductOp {
                bool from_pool = false;
                building::FacilityId fac_id = 0;
                ResourcePoolId pool_id = 0;
                std::string item;
                double amount = 0.0;
            };
            std::vector<DeductOp> deductions;
            bool inputs_ok = true;
            for (const auto &ia : fac->process.inputs) {
                if (ia.amount <= 0.0) continue;
                const SupplyBinding bind = supply_index_.resolve_input_binding(
                        fac->id, ia.item, ia.amount, r_buildings, resource_pools_, rules_.max_carry_walk_m);
                if (!bind.valid) {
                    inputs_ok = false;
                    break;
                }
                deductions.push_back(DeductOp{
                        bind.bound_to_resource_pool,
                        bind.source_facility_id,
                        bind.source_pool_id,
                        ia.item,
                        ia.amount,
                });
            }
            if (!inputs_ok) {
                rt.cycle_accumulator_s = 0.0;
                need_rebind = true;
                break;
            }

            // 校验产出存放目标（优先存入外部绑定储物箱/粮仓，否则存自身）
            double out_total = 0.0;
            std::string first_out;
            for (const auto &oa : fac->process.outputs) {
                out_total += oa.amount;
                if (first_out.empty()) first_out = oa.item;
            }
            building::FacilityId out_target_id = fac->id;
            if (out_total > 0.0) {
                const SupplyBinding sink = supply_index_.resolve_output_sink(
                        fac->id, first_out, out_total, r_buildings, rules_.max_carry_walk_m);
                if (sink.valid) {
                    out_target_id = sink.source_facility_id;
                } else if (fac->free_capacity() + 1e-9 < out_total) {
                    rt.cycle_accumulator_s = 0.0;
                    need_rebind = true;
                    break;
                }
            }

            // 执行控制体守恒扣减与产出入账：ΔStock = Flux_in - Flux_out + Reaction_internal
            rt.cycle_accumulator_s = std::max(0.0, rt.cycle_accumulator_s - rt.effective_cycle_s);
            for (const DeductOp &op : deductions) {
                if (op.from_pool) {
                    auto pit = resource_pools_.find(op.pool_id);
                    if (pit != resource_pools_.end()) {
                        pit->second.current_stock = std::max(0.0, pit->second.current_stock - op.amount);
                        if (pit->second.depleted()) {
                            need_rebind = true;
                        }
                    }
                } else {
                    r_buildings.apply(building::BuildingCommand::adjust_stock(op.fac_id, op.item, -op.amount), false);
                    const building::Facility *sf = r_buildings.find_facility(op.fac_id);
                    if (!sf || sf->stock_of(op.item) < op.amount) {
                        need_rebind = true;
                    }
                }
            }

            for (const auto &oa : fac->process.outputs) {
                if (oa.amount <= 0.0) continue;
                r_buildings.apply(building::BuildingCommand::adjust_stock(out_target_id, oa.item, oa.amount), false);
                if (const building::Facility *tf = r_buildings.find_facility(out_target_id)) {
                    const building::Chunk2 tch = building::chunk_of_cell(tf->anchor_cell.gx, tf->anchor_cell.gz);
                    const auto w = supply_index_.notify_stock_added(tch, oa.item, oa.amount);
                    if (!w.empty()) {
                        woken_facilities.insert(w.begin(), w.end());
                        need_rebind = true;
                    }
                }
            }

            ++rt.completed_cycles;
            ++r_rep.cycles_completed;
        }
    }

    // 4. 居民口粮、余粮扩建与断供荒废定检
    evaluate_organic_expansion_or_abandonment(p_dt_s, r_surface, r_buildings, r_rep);

    if (need_rebind) {
        refresh_facility_bindings_and_rates(r_buildings);
        try_shift_idle_workers(r_buildings, r_rep);
        if (r_rep.job_shifts > 0) {
            refresh_facility_bindings_and_rates(r_buildings);
        }
    }
}

void SettlementEconomy::rebuild_near_npc_projections(
        const FocusWindows &p_focus,
        const WeatherForcing &p_weather,
        const building::BuildingWorld &p_buildings) {
    active_npc_poses_.clear();
    if (!fold_gate_.unfolded() || agents_.empty()) {
        return;
    }
    // 恒定小内环渐进展开：仅对靠近非飞掠观察窗的居民做 O(1) 相位直投，受 inner_npc_cap 封顶
    const double inner_r = fold_gate_.rules().exit_radius_m + 30.0;
    for (const auto &akv : agents_) {
        if (active_npc_poses_.size() >= rules_.inner_npc_cap) {
            break;
        }
        const AgentRecord &ag = akv.second;
        const double hx = building::cell_center_x(ag.home_cell.gx);
        const double hz = building::cell_center_z(ag.home_cell.gz);
        bool near_viewer = p_focus.empty();
        for (const FocusWindow &fw : p_focus) {
            if (!fw.is_flyby(fold_gate_.rules()) && std::hypot(fw.x - hx, fw.z - hz) <= inner_r) {
                near_viewer = true;
                break;
            }
        }
        if (!near_viewer) {
            continue;
        }
        const FacilityRuntimeState *rt = find_facility_state(ag.assigned_facility_id);
        const bool dormant = !rt || rt->fold_state == sim::FoldState::Dormant;
        const double period = rt ? rt->effective_cycle_s : 60.0;

        SupplyBinding primary_bind;
        if (!dormant) {
            if (const building::Facility *fac = p_buildings.find_facility(ag.assigned_facility_id);
                    fac && !fac->process.inputs.empty()) {
                primary_bind = const_cast<SupplyIndex &>(supply_index_).resolve_input_binding(
                        fac->id, fac->process.inputs.front().item, fac->process.inputs.front().amount,
                        p_buildings, resource_pools_, rules_.max_carry_walk_m);
            }
        }
        active_npc_poses_.push_back(project_npc_pose_o1(
                ag, sim_time_s_, rules_.day_seconds, p_weather.is_raining, p_weather.ambient_temp_c,
                dormant, period, primary_bind.valid ? &primary_bind : nullptr, p_buildings));
    }
}

EconomyStepReport SettlementEconomy::advance(
        double p_dt_seconds,
        const FocusWindows &p_focus,
        const WeatherForcing &p_weather,
        surface::HumanSurface &r_surface,
        building::BuildingWorld &r_buildings) {
    const auto wall_t0 = std::chrono::steady_clock::now();
    EconomyStepReport rep;
    const double dt_total = (std::isfinite(p_dt_seconds) && p_dt_seconds > 0.0) ? p_dt_seconds : 0.0;

    // 首次同步设施名册与供货绑定边
    if (facility_states_.size() != r_buildings.facilities().size()) {
        refresh_facility_bindings_and_rates(r_buildings);
        try_shift_idle_workers(r_buildings, rep);
        if (rep.job_shifts > 0) {
            refresh_facility_bindings_and_rates(r_buildings);
        }
    }

    // 更新多玩家观察窗空间回滞（60 m 进 / 90 m 退 + 15 s 保活冷却 + 空艇高速/高空飞掠门限）
    fold_gate_.update(center_x_, center_z_, extent_m_, p_focus, dt_total);
    compute_next_guards(r_buildings, p_weather);

    // 按精确守卫事件跳跃推进（展开态单帧 16ms 一步到位，远方折叠态跨数日从守卫跳到守卫，两条路径积分完全同构！）
    double remaining = dt_total;
    constexpr uint32_t MAX_GUARD_JUMPS = 4096;
    while (remaining > 1e-9 && rep.guard_substeps < MAX_GUARD_JUMPS) {
        const double guard_span = guards_.span(remaining);
        const double step = std::min(remaining, std::max(1e-4, guard_span));
        sim_time_s_ += step;
        remaining -= step;
        ++rep.guard_substeps;
        rep.advanced_seconds += step;
        advance_substep_exact(step, p_weather, r_surface, r_buildings, rep);
        compute_next_guards(r_buildings, p_weather);
    }
    if (remaining > 1e-9) {
        sim_time_s_ += remaining;
        rep.advanced_seconds += remaining;
        advance_substep_exact(remaining, p_weather, r_surface, r_buildings, rep);
        compute_next_guards(r_buildings, p_weather);
    }

    rebuild_near_npc_projections(p_focus, p_weather, r_buildings);

    last_substeps_ = rep.guard_substeps;
    last_step_us_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - wall_t0).count();
    ++revision_;
    rep.settlement_fold_state = fold_state_;
    rep.next_guards = guards_;
    return rep;
}

sim::ProviderFoldSnapshot SettlementEconomy::collect_fold_snapshot() const {
    sim::ProviderFoldSnapshot snap;
    snap.provider_id = scope_path_;
    snap.system = "human_economy";
    snap.revision = revision_;
    snap.has_clock = true;
    snap.clock.sim_time_s = sim_time_s_;

    sim::FoldUnitRecord unit;
    unit.scope_path = scope_path_;
    unit.system = "human_economy";
    unit.representation = fold_gate_.unfolded() ? "fine_npc_and_boxes" : "folded_control_volumes";
    unit.is_aggregate = true;
    unit.aggregated_count = std::max<uint64_t>(1, facility_states_.size());
    unit.fold_layer = fold_gate_.unfolded() ? sim::FoldLayer::None : sim::FoldLayer::Exact;
    unit.fold_state = fold_state_;
    unit.state_reason = fold_reason_;
    unit.next_event_s = guards_.span(sim::GuardSet::never);
    unit.tightest_guard = guards_.tightest();
    unit.guard_margin = unit.next_event_s;
    unit.cooldown_remaining_s = fold_gate_.cooldown_remaining_s();
    unit.cpu_us_ema = last_step_us_;
    unit.substeps_last_frame = last_substeps_;

    uint64_t active_periodic = 0, dormant_count = 0;
    for (const auto &kv : facility_states_) {
        if (kv.second.fold_state == sim::FoldState::Periodic) ++active_periodic;
        else if (kv.second.fold_state == sim::FoldState::Dormant) ++dormant_count;
    }
    unit.active_elements = fold_gate_.unfolded() ? (active_periodic + active_npc_poses_.size()) : active_periodic;
    unit.cluster_id = settlement_id_;
    unit.has_bounds = true;
    unit.bounds_min = { center_x_ - extent_m_, -1000.0, center_z_ - extent_m_ };
    unit.bounds_max = { center_x_ + extent_m_, 5000.0, center_z_ + extent_m_ };
    unit.metrics = {
        { "agents", static_cast<double>(agents_.size()) },
        { "periodic_facilities", static_cast<double>(active_periodic) },
        { "dormant_facilities", static_cast<double>(dormant_count) },
        { "sleeping_subscriptions", static_cast<double>(supply_index_.sleeping_subscription_count()) },
    };
    snap.units.push_back(std::move(unit));
    return snap;
}

std::vector<uint8_t> SettlementEconomy::encode_state() const {
    // 铁律 3.4：仅持久化真实人口、自然资源余量与各设施连续周期积分器；
    // 32 m 物资摘要、供货绑定边、缺料贴条名单与 NPC 相位投影全部 0 字节落盘！
    ByteWriter w;
    w.u32(ECONOMY_STATE_MAGIC);
    w.u32(1u);
    w.u32(settlement_id_);
    w.u64(revision_);
    w.f64(sim_time_s_);
    w.f64(center_x_);
    w.f64(center_z_);
    w.f64(extent_m_);
    w.f64(consecutive_starve_days_);
    w.f64(expansion_check_accum_s_);
    w.u32(total_expansions_);
    w.u32(total_abandonments_);
    w.u32(total_job_shifts_);

    w.u32(static_cast<uint32_t>(resource_pools_.size()));
    for (const auto &kv : resource_pools_) {
        w.u32(kv.second.id);
        w.str(kv.second.item);
        w.f64(kv.second.x);
        w.f64(kv.second.z);
        w.f64(kv.second.current_stock);
        w.f64(kv.second.max_stock);
        w.f64(kv.second.regrowth_per_day);
    }

    w.u32(static_cast<uint32_t>(agents_.size()));
    for (const auto &kv : agents_) {
        w.u32(kv.second.id);
        w.str(kv.second.role_tag);
        w.u32(kv.second.home_suite_id);
        w.i32(kv.second.home_cell.gx);
        w.i32(kv.second.home_cell.gz);
        w.i32(kv.second.home_cell.story);
        w.u64(kv.second.assigned_facility_id);
        w.f64(kv.second.cycle_epoch_s);
        w.f32(kv.second.satiety);
        w.f32(kv.second.stamina);
    }

    w.u32(static_cast<uint32_t>(facility_states_.size()));
    for (const auto &kv : facility_states_) {
        w.u64(kv.second.facility_id);
        w.f64(kv.second.cycle_accumulator_s);
        w.u64(kv.second.completed_cycles);
    }
    return w.take();
}

bool SettlementEconomy::decode_state(const uint8_t *p_data, size_t p_size, std::string &r_error) {
    ByteReader r(p_data, p_size);
    uint32_t magic = 0, ver = 0;
    if (!r.u32(magic) || magic != ECONOMY_STATE_MAGIC || !r.u32(ver) || ver != 1u) {
        r_error = "聚落经济账本魔数或版本不支持";
        return false;
    }
    SettlementEconomy staging(settlement_id_, rules_, fold_gate_.rules());
    if (!r.u32(staging.settlement_id_) || !r.u64(staging.revision_) || !r.f64(staging.sim_time_s_) ||
            !r.f64(staging.center_x_) || !r.f64(staging.center_z_) || !r.f64(staging.extent_m_) ||
            !r.f64(staging.consecutive_starve_days_) || !r.f64(staging.expansion_check_accum_s_) ||
            !r.u32(staging.total_expansions_) || !r.u32(staging.total_abandonments_) || !r.u32(staging.total_job_shifts_)) {
        r_error = "聚落经济账本头部截断";
        return false;
    }
    staging.scope_path_ = "/human/settlement/" + std::to_string(staging.settlement_id_);

    uint32_t pool_n = 0;
    if (!r.u32(pool_n) || pool_n > 16384u) {
        r_error = "聚落资源池计数越界";
        return false;
    }
    for (uint32_t i = 0; i < pool_n; ++i) {
        LocalResourcePool p;
        if (!r.u32(p.id) || !r.str(p.item) || !r.f64(p.x) || !r.f64(p.z) ||
                !r.f64(p.current_stock) || !r.f64(p.max_stock) || !r.f64(p.regrowth_per_day) ||
                !std::isfinite(p.current_stock) || !std::isfinite(p.max_stock)) {
            r_error = "聚落资源池记录损坏";
            return false;
        }
        staging.resource_pools_.emplace(p.id, std::move(p));
    }

    uint32_t agent_n = 0;
    if (!r.u32(agent_n) || agent_n > 65536u) {
        r_error = "聚落居民计数越界";
        return false;
    }
    for (uint32_t i = 0; i < agent_n; ++i) {
        AgentRecord ag;
        int32_t story = 0;
        if (!r.u32(ag.id) || !r.str(ag.role_tag) || !r.u32(ag.home_suite_id) ||
                !r.i32(ag.home_cell.gx) || !r.i32(ag.home_cell.gz) || !r.i32(story) ||
                !r.u64(ag.assigned_facility_id) || !r.f64(ag.cycle_epoch_s) ||
                !r.f32(ag.satiety) || !r.f32(ag.stamina)) {
            r_error = "聚落居民记录损坏";
            return false;
        }
        ag.home_cell.story = static_cast<int16_t>(story);
        staging.agents_.emplace(ag.id, std::move(ag));
    }

    uint32_t fac_n = 0;
    if (!r.u32(fac_n) || fac_n > 131072u) {
        r_error = "聚落设施运行态计数越界";
        return false;
    }
    for (uint32_t i = 0; i < fac_n; ++i) {
        FacilityRuntimeState st;
        if (!r.u64(st.facility_id) || !r.f64(st.cycle_accumulator_s) || !r.u64(st.completed_cycles) ||
                !std::isfinite(st.cycle_accumulator_s) || st.cycle_accumulator_s < 0.0) {
            r_error = "聚落设施运行态记录损坏";
            return false;
        }
        staging.facility_states_.emplace(st.facility_id, st);
    }
    if (!r.eof()) {
        r_error = "聚落经济账本存在多余尾字节";
        return false;
    }
    *this = std::move(staging);
    return true;
}

} // namespace human::economy
