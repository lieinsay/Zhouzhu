#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <queue>
#include <string>
#include <vector>

#include "genesis_recipe.h"
#include "human/building/building_world.h"
#include "human/cluster/cluster_grower.h"
#include "human/economy/settlement_economy.h"
#include "human/surface/human_surface.h"

namespace human::genesis {

// 单座聚落的全星球权威紧凑真相记录（单镇二进制 < 150 字节 << 1 KB，0 字节派生缓存落盘！）：
// 飞近该岛时由此紧凑真相按地形确定性展开完整 3D 砖瓦构件与房间；唯有玩家拆改或灾变额外叠存紧凑二进制 Delta。
struct CompactSettlementTruth {
    uint32_t settlement_id = 0;
    int32_t group_node = 0;
    int32_t island_id = 0;
    std::string recipe_id;
    uint64_t seed = 0;
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;

    uint16_t households = 0;
    uint16_t population = 0;
    uint16_t expanded_rooms = 0;
    cluster::ClusterCondition condition = cluster::ClusterCondition::Intact;

    // 核心物资与周边自然资源真实余量（绝不漏算假账）
    double food_stock = 0.0;
    double timber_stock = 0.0;
    double ore_stock = 0.0;
    double ingot_stock = 0.0;
    double local_forest_stock = 120.0;
    double local_mineral_stock = 120.0;

    double last_settled_time_s = 0.0;
    double starve_days = 0.0;

    // 唯有玩家亲手拆改或局部灾变时才非空（未经手改的 NPC 城镇此两项为 0 字节！）
    std::vector<uint8_t> player_surface_delta;
    std::vector<uint8_t> player_building_delta;
};

// 跨岛脉冲商船航班（航行途中两岛 0 耦合、0 CPU；仅在抵港时刻作为离散事件弹出并交接真实库存！）
struct TradeFlightPulse {
    uint32_t flight_id = 0;
    uint32_t origin_settlement_id = 0;
    uint32_t dest_settlement_id = 0;
    double departure_time_s = 0.0;
    double arrival_time_s = 0.0;
    double leg_duration_s = 43200.0; // 单程飞行时长
    std::string cargo_item;
    double cargo_amount = 0.0;
    double max_hold_capacity = 45.0;
};

enum class GlobalEventKind : uint8_t {
    SettlementGuardDue = 0, // 聚落生产/口粮/扩建/荒废守卫到期事件
    TradeFlightArrival = 1, // 跨岛商船脉冲抵港卸货并装返程货事件
};

struct GlobalSimEvent {
    double due_time_s = 0.0;
    uint64_t seq = 0;
    GlobalEventKind kind = GlobalEventKind::SettlementGuardDue;
    uint32_t target_id = 0; // settlement_id 或 flight_id

    bool operator>(const GlobalSimEvent &o) const noexcept {
        return due_time_s != o.due_time_s ? (due_time_s > o.due_time_s) : (seq > o.seq);
    }
};

struct HistoryFastForwardStats {
    double simulated_days = 0.0;
    uint64_t events_processed = 0;
    uint32_t trade_deliveries = 0;
    uint32_t expansions = 0;
    uint32_t abandonments = 0;
    double wall_ms = 0.0;
};

// 全星球聚落与跨岛脉冲航路离散事件演化网络（设计文档 3.4 & 模块 5）：
// - 开局前历史最小堆快进与开局后后台全星 100% 真实演化共用同一套守恒规则；
// - 活跃岛可随时将 CompactSettlementTruth 实例化为 3D HumanSurface + BuildingWorld + SettlementEconomy，卸载时收回；
// - 支持 zlib 高压缩二进制存档读写（万级聚落仅数 MB，0 派生表落盘）。
class WorldHumanSimulation {
    double current_time_s_ = 0.0;
    double day_seconds_ = 86400.0;
    uint64_t next_event_seq_ = 1;
    uint32_t next_flight_id_ = 1;

    std::map<uint32_t, CompactSettlementTruth> settlements_;
    std::map<uint32_t, TradeFlightPulse> flights_;
    std::priority_queue<GlobalSimEvent, std::vector<GlobalSimEvent>, std::greater<GlobalSimEvent>> event_heap_;

    void schedule_event(double p_due_s, GlobalEventKind p_kind, uint32_t p_target_id);
    void settle_folded_settlement_to(CompactSettlementTruth &r_st, double p_now_s, HistoryFastForwardStats *p_stats);
    double compute_next_settlement_guard_s(const CompactSettlementTruth &p_st) const noexcept;
    void process_trade_arrival(uint32_t p_flight_id, double p_now_s, HistoryFastForwardStats *p_stats);

public:
    explicit WorldHumanSimulation(double p_day_seconds = 86400.0) noexcept : day_seconds_(p_day_seconds) {}

    void clear();

    double current_time_s() const noexcept { return current_time_s_; }
    double day_seconds() const noexcept { return day_seconds_; }
    size_t settlement_count() const noexcept { return settlements_.size(); }
    size_t flight_count() const noexcept { return flights_.size(); }
    size_t pending_event_count() const noexcept { return event_heap_.size(); }

    const std::map<uint32_t, CompactSettlementTruth> &settlements() const noexcept { return settlements_; }
    const std::map<uint32_t, TradeFlightPulse> &flights() const noexcept { return flights_; }
    const CompactSettlementTruth *find_settlement(uint32_t p_id) const noexcept;
    CompactSettlementTruth *find_settlement_mut(uint32_t p_id) noexcept;

    // 登记聚落并根据进出口供需互补自动配对建立跨岛脉冲商船航线
    void register_settlement(CompactSettlementTruth p_truth);
    uint32_t establish_trade_route(uint32_t p_origin_id, uint32_t p_dest_id,
            double p_leg_duration_s, double p_hold_capacity = 45.0);
    size_t auto_pair_complementary_trade_routes(double p_max_distance_m = 120000.0, double p_cruise_speed_mps = 18.0);

    // 全局最小堆离散事件推进（用于开局前百年历史快进，或运行期全星后台推进）
    HistoryFastForwardStats advance_to(double p_target_time_s);
    HistoryFastForwardStats fast_forward_days(double p_days) {
        return advance_to(current_time_s_ + std::max(0.0, p_days) * day_seconds_);
    }

    // 活跃岛实例化：将某聚落此刻的真实历史状态（含扩建户数、残垣荒废度、精确库存与玩家增量 Delta）展开进模块 1~4！
    cluster::GrownClusterResult materialize_settlement_3d(
            uint32_t p_settlement_id,
            const cluster::NaturalTerrainProbe &p_terrain,
            surface::HumanSurface &r_surface,
            building::BuildingWorld &r_buildings,
            economy::SettlementEconomy &r_economy) const;

    // 存档编码：未压缩紧凑二进制（验证单镇 < 1 KB）与 zlib 压缩归档（验证万镇 MB 级体量）
    std::vector<uint8_t> encode_raw_truth() const;
    bool decode_raw_truth(const uint8_t *p_data, size_t p_size, std::string &r_error);

    std::vector<uint8_t> encode_zlib_archive(int p_compression_level = 9) const;
    bool decode_zlib_archive(const uint8_t *p_data, size_t p_size, std::string &r_error);
};

} // namespace human::genesis
