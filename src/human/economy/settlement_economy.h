#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "human/building/building_world.h"
#include "human/shared/focus_window.h"
#include "human/surface/human_surface.h"
#include "local_resource_pool.h"
#include "npc_context.h"
#include "sim/fold_contract.h"
#include "sim/fold_observability.h"
#include "supply_index.h"

namespace human::economy {

struct WeatherForcing {
    bool is_raining = false;
    double ambient_temp_c = 18.0;
};

struct EconomyRules {
    double day_seconds = 86400.0;
    double walk_speed_mps = 1.45;
    double max_carry_walk_m = 72.0;
    double daytime_duty_ratio = 14.0 / 24.0; // 日常入夜打烊固定占空比（折叠态跨多日直接积分，天黑天亮 0 事件触发！）
    double food_per_agent_per_day = 1.2;     // 每名居民每日口粮消耗（从聚落储粮设施真实扣减，无虚空粮库）
    double expand_food_threshold = 90.0;     // 余粮与木材充沛触发有机扩建新房的阈值
    double expand_timber_threshold = 24.0;
    double expand_food_cost = 35.0;
    double expand_timber_cost = 14.0;
    double abandon_starve_days = 6.0;        // 连续断粮满此天数触发弃屋荒废退化
    size_t inner_npc_cap = 48;               // 近景小内环最多投影激活的同屏精细 NPC 数
};

struct FacilityRuntimeState {
    building::FacilityId facility_id = 0;
    sim::FoldState fold_state = sim::FoldState::Dormant;
    double cycle_accumulator_s = 0.0; // 连续工作进度秒数（展开逐帧与折叠长步长严格共用同一积分器，保障双轨对拍零误差！）
    double effective_cycle_s = 60.0;  // 含搬运步程折算后的单周期真实耗时
    uint64_t completed_cycles = 0;
    bool starved_input = false;
    bool blocked_output_full = false;
    std::string wait_reason;
};

struct EconomyStepReport {
    double advanced_seconds = 0.0;
    uint32_t guard_substeps = 0;
    uint32_t cycles_completed = 0;
    uint32_t job_shifts = 0;
    uint32_t rooms_expanded = 0;
    uint32_t households_abandoned = 0;
    double spoiled_amount = 0.0;
    sim::FoldState settlement_fold_state = sim::FoldState::Dormant;
    sim::GuardSet next_guards{};
};

// 聚落统一设施控制体经济、情境 NPC 与事件折叠器（纯 C++17 核心，实现 sim::IFoldProvider 只读可观测契约）：
// - 严格遵守 ΔStock = Flux_in - Flux_out + Reaction_internal（含护盾失效淋雨霉变）；
// - 缺料贴条进入 Dormant 零轮询休眠，新货入账或硬锁门解锁即时唤醒；
// - 砍光林木 -> 伐木场断料休眠 -> 工人自动转职 / 口粮耗尽弃屋荒废；余粮木料盈余 -> 自动扩建新房闭环；
// - 逐帧展开（Unfolded）与远方守卫跳跃折叠（Periodic / Steady / Dormant）双轨对拍守恒一致。
class SettlementEconomy final : public sim::IFoldProvider {
    uint32_t settlement_id_ = 1;
    std::string scope_path_ = "/human/settlement/1";
    double center_x_ = 0.0;
    double center_z_ = 0.0;
    double extent_m_ = 40.0;

    EconomyRules rules_;
    SpatialFoldGate fold_gate_;
    sim::FoldState fold_state_ = sim::FoldState::Dormant;
    sim::FoldStateReason fold_reason_ = sim::FoldStateReason::IdleZeroFlux;
    sim::GuardSet guards_;

    double sim_time_s_ = 0.0;
    uint64_t revision_ = 0;
    uint64_t last_substeps_ = 0;
    double last_step_us_ = 0.0;

    std::map<ResourcePoolId, LocalResourcePool> resource_pools_;
    std::map<building::FacilityId, FacilityRuntimeState> facility_states_;
    std::map<AgentId, AgentRecord> agents_;
    SupplyIndex supply_index_;

    double consecutive_starve_days_ = 0.0;
    double expansion_check_accum_s_ = 0.0;
    uint32_t total_expansions_ = 0;
    uint32_t total_abandonments_ = 0;
    uint32_t total_job_shifts_ = 0;

    // 近景小内环（60 m）当前帧 O(1) 相位直投出的活跃情境 NPC 快照
    std::vector<ProjectedNpcPose> active_npc_poses_;

    void sync_facility_roster(const building::BuildingWorld &p_buildings);
    double compute_effective_cycle_seconds(const building::Facility &p_fac, double p_haul_dist_m) const noexcept;
    void refresh_facility_bindings_and_rates(building::BuildingWorld &r_buildings,
            const std::set<building::FacilityId> *p_subset = nullptr);
    void compute_next_guards(const building::BuildingWorld &p_buildings, const WeatherForcing &p_weather) noexcept;
    void advance_substep_exact(double p_dt_s, const WeatherForcing &p_weather,
            surface::HumanSurface &r_surface, building::BuildingWorld &r_buildings,
            EconomyStepReport &r_rep);
    void try_shift_idle_workers(const building::BuildingWorld &p_buildings, EconomyStepReport &r_rep);
    void evaluate_organic_expansion_or_abandonment(double p_dt_s,
            surface::HumanSurface &r_surface, building::BuildingWorld &r_buildings,
            EconomyStepReport &r_rep);
    double total_settlement_stock_of(const building::BuildingWorld &p_buildings, const std::string &p_item) const;
    double deduct_settlement_stock(building::BuildingWorld &r_buildings, const std::string &p_item, double p_amount);
    void rebuild_near_npc_projections(const FocusWindows &p_focus, const WeatherForcing &p_weather,
            const building::BuildingWorld &p_buildings);

public:
    explicit SettlementEconomy(uint32_t p_settlement_id = 1,
            const EconomyRules &p_rules = EconomyRules(),
            const FocusRules &p_focus_rules = FocusRules());

    void set_bounds(double p_center_x, double p_center_z, double p_extent_m) noexcept {
        center_x_ = p_center_x;
        center_z_ = p_center_z;
        extent_m_ = std::max(8.0, p_extent_m);
    }

    uint32_t settlement_id() const noexcept { return settlement_id_; }
    uint64_t revision() const noexcept { return revision_; }
    double sim_time_s() const noexcept { return sim_time_s_; }
    const EconomyRules &rules() const noexcept { return rules_; }
    void set_rules(const EconomyRules &p_rules) noexcept { rules_ = p_rules; }

    sim::FoldState fold_state() const noexcept { return fold_state_; }
    sim::GuardSet next_guards() const noexcept { return guards_; }
    bool is_unfolded() const noexcept { return fold_gate_.unfolded(); }

    // 自然资源池、居民与外部脉冲补货接口
    void upsert_resource_pool(LocalResourcePool p_pool);
    bool deplete_resource_pool(ResourcePoolId p_pool_id, double p_amount);
    const std::map<ResourcePoolId, LocalResourcePool> &resource_pools() const noexcept { return resource_pools_; }
    const LocalResourcePool *find_resource_pool(ResourcePoolId p_id) const noexcept;

    void upsert_agent(AgentRecord p_agent);
    const std::map<AgentId, AgentRecord> &agents() const noexcept { return agents_; }

    const std::map<building::FacilityId, FacilityRuntimeState> &facility_states() const noexcept { return facility_states_; }
    const FacilityRuntimeState *find_facility_state(building::FacilityId p_id) const noexcept;
    const SupplyIndex &supply_index() const noexcept { return supply_index_; }
    const std::vector<ProjectedNpcPose> &active_npc_poses() const noexcept { return active_npc_poses_; }

    uint32_t total_expansions() const noexcept { return total_expansions_; }
    uint32_t total_abandonments() const noexcept { return total_abandonments_; }
    uint32_t total_job_shifts() const noexcept { return total_job_shifts_; }

    // 向某储物设施注入外部物资（如玩家供货或跨岛商船脉冲抵港），自动触发 32 m 贴条休眠设施即时唤醒！
    double inject_stock_and_wake(building::BuildingWorld &r_buildings,
            building::FacilityId p_target_facility, const std::string &p_item, double p_amount);

    // 远方或近处门锁变更通知：在折叠态下原地执行微秒级代数重绑与守卫重算（绝不展开 3D 场景！）
    void on_portal_locks_changed(building::BuildingWorld &r_buildings,
            const std::vector<building::PortalId> &p_changed_portals);

    // 推进经济仿真（兼容近景 16ms 逐帧推进与远方跨数日一步折叠推进）
    EconomyStepReport advance(double p_dt_seconds,
            const FocusWindows &p_focus,
            const WeatherForcing &p_weather,
            surface::HumanSurface &r_surface,
            building::BuildingWorld &r_buildings);

    // sim::IFoldProvider 只读可观测接口（严禁修改状态或唤醒 Dormant 设施）
    std::string provider_id() const override { return scope_path_; }
    std::string system_name() const override { return "human_economy"; }
    sim::ProviderFoldSnapshot collect_fold_snapshot() const override;

    // 紧凑二进制持久化（32 m 物资摘要、供货绑定边、贴条订阅与 NPC 投影快照全部 0 字节落盘！）
    std::vector<uint8_t> encode_state() const;
    bool decode_state(const uint8_t *p_data, size_t p_size, std::string &r_error);
};

} // namespace human::economy
