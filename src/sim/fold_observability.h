#pragma once

#include "sim/fold_contract.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace sim {

enum class FoldLayer : uint8_t {
    None,
    Exact,
    Bounded
};

enum class FoldStateReason : uint8_t {
    Unknown,
    IdleZeroFlux,
    SteadyConverged,
    PeriodicLocked,
    ExactCompiled,
    FarDistanceFolded,
    GuardTripped,
    UnconvergedTransient,
    PlayerEditing,
    CooldownWaiting,
    BudgetThrottled,
    ForcedFineNearPlayer
};

enum class RateBottleneckKind : uint8_t {
    None,
    Paused,
    PhysicsUnfoldedBudget,
    SubstepCflCap,
    FoldTransitionSpike,
    WaitingForTiles,
    RenderSyncBackpressure,
    SchedulerBacklogCap
};

const char *fold_state_name(FoldState state) noexcept;
const char *fold_layer_name(FoldLayer layer) noexcept;
const char *fold_reason_name(FoldStateReason reason) noexcept;
const char *rate_bottleneck_name(RateBottleneckKind kind) noexcept;
std::optional<FoldState> parse_fold_state(const std::string &name) noexcept;

struct FoldGuardInfo {
    std::string name;
    double margin = std::numeric_limits<double>::infinity();
    bool tripped = false;
};

struct FoldUnitRecord {
    std::string scope_path;
    std::string system;
    std::string representation;
    bool is_aggregate = false;
    uint64_t aggregated_count = 1;

    FoldLayer fold_layer = FoldLayer::None;
    FoldState fold_state = FoldState::Unfolded;
    FoldStateReason state_reason = FoldStateReason::Unknown;
    std::string reason_detail;
    double state_age_s = 0.0;

    double next_event_s = std::numeric_limits<double>::infinity();
    std::string tightest_guard;
    double guard_margin = std::numeric_limits<double>::infinity();
    double cooldown_remaining_s = 0.0;
    std::vector<FoldGuardInfo> guards;

    double cpu_us_ema = 0.0;
    uint64_t substeps_last_frame = 0;
    uint64_t active_elements = 0;

    bool is_decoupling_buffer = false;
    uint64_t cluster_id = 0;
    bool has_bounds = false;
    std::array<double, 3> bounds_min{0.0, 0.0, 0.0};
    std::array<double, 3> bounds_max{0.0, 0.0, 0.0};

    std::vector<std::pair<std::string, double>> metrics;
};

struct FoldPipelineTiming {
    double physics_solve_ms = 0.0;
    double fold_transition_ms = 0.0;
    double snapshot_sync_ms = 0.0;
    double render_prep_ms = 0.0;
    double render_submit_ms = 0.0;
    double gpu_water_ms = -1.0; // < 0 表示不可采集或无头模式

    double physics_solve_peak_ms = 0.0;
    double fold_transition_peak_ms = 0.0;
    double snapshot_sync_peak_ms = 0.0;
    double render_prep_peak_ms = 0.0;
    double render_submit_peak_ms = 0.0;
};

// 主线程或其他旁路模块补充提交的帧级耗时，不阻塞后台物理线程。
struct FoldSidebandTiming {
    double snapshot_sync_ms = 0.0;
    double render_submit_ms = 0.0;
    double gpu_water_ms = -1.0;
    double snapshot_sync_peak_ms = 0.0;
    double render_submit_peak_ms = 0.0;
    bool has_clock_override = false;
    double target_time_scale = 0.0;
    double actual_time_scale = 0.0;
    double frame_budget_ms = 16.6667;
    bool paused = false;
};

struct FoldClockFrame {
    double sim_time_s = 0.0;
    double target_time_scale = 0.0;
    double actual_time_scale = 0.0;
    double frame_budget_ms = 16.6667;
    bool paused = false;
    bool waiting_for_tiles = false;
    bool scheduler_backlog_capped = false;
    bool asynchronous_render=false;
};

struct FoldTransitionEvent {
    uint64_t seq = 0;
    double sim_time_s = 0.0;
    double wall_time_s = 0.0;
    std::string scope_path;
    std::string system;
    FoldState from_state = FoldState::Unfolded;
    FoldState to_state = FoldState::Unfolded;
    std::string from_repr;
    std::string to_repr;
    FoldStateReason reason = FoldStateReason::Unknown;
    std::string guard_name;
    double transition_us = 0.0;
    double mass_residual_m3 = 0.0;
    double energy_delta_j = 0.0;
};

struct FoldThrashConfig {
    double window_sim_s = 10.0;
    double window_wall_s = 5.0;
    uint32_t threshold_transitions = 4;
};

struct FoldThrashAlert {
    std::string scope_path;
    std::string system;
    uint32_t transitions_in_window = 0;
    double window_sim_s = 0.0;
    double window_wall_s = 0.0;
    FoldState current_state = FoldState::Unfolded;
    std::string last_guard;
};

struct ProviderFoldSnapshot {
    std::string provider_id;
    std::string system;
    uint64_t revision = 0;
    bool has_clock = false;
    FoldClockFrame clock;
    bool has_timing = false;
    FoldPipelineTiming timing;
    std::vector<FoldUnitRecord> units;
};

// 严格纯只读提供者接口。实现严禁修改物理状态或唤醒 Dormant 休眠体。
class IFoldProvider {
public:
    virtual ~IFoldProvider() = default;
    virtual std::string provider_id() const = 0;
    virtual std::string system_name() const = 0;
    virtual ProviderFoldSnapshot collect_fold_snapshot() const = 0;
};

struct FoldUnitQuery {
    std::string system;
    std::optional<FoldState> state;
    std::string representation;
    bool filter_bounds = false;
    std::array<double, 3> bounds_min{0.0, 0.0, 0.0};
    std::array<double, 3> bounds_max{0.0, 0.0, 0.0};
    size_t limit = 64;
};

struct FoldSummary {
    uint64_t snapshot_seq = 0;
    uint64_t provider_count = 0;
    FoldClockFrame clock;
    FoldPipelineTiming timing;

    RateBottleneckKind rate_bottleneck = RateBottleneckKind::None;
    std::string bottleneck_scope;
    std::string bottleneck_detail;

    uint64_t total_units = 0;
    uint64_t total_entities = 0;
    std::array<uint64_t, 4> state_unit_counts{};
    std::array<uint64_t, 4> state_entity_counts{};
    std::array<double, 4> state_cpu_us{};

    std::map<std::string, uint64_t> system_unit_counts;
    std::map<std::string, uint64_t> system_entity_counts;
    std::map<std::string, double> system_cpu_us;
    std::map<std::string, uint64_t> repr_unit_counts;

    std::vector<FoldUnitRecord> top_cpu;
    std::vector<FoldUnitRecord> top_substeps;
    std::vector<FoldUnitRecord> top_unfolded_age;
    std::vector<FoldThrashAlert> thrashing_alerts;

    uint64_t total_transitions = 0;
    uint64_t dropped_events = 0;
    uint64_t latest_event_seq = 0;
};

class FoldRegistry;

class FoldRegistration {
public:
    FoldRegistration() = default;
    FoldRegistration(FoldRegistry *registry, std::string provider_id);
    ~FoldRegistration();
    FoldRegistration(const FoldRegistration &) = delete;
    FoldRegistration &operator=(const FoldRegistration &) = delete;
    FoldRegistration(FoldRegistration &&other) noexcept;
    FoldRegistration &operator=(FoldRegistration &&other) noexcept;

    void reset();
    bool active() const noexcept { return registry_ != nullptr && !provider_id_.empty(); }
    const std::string &provider_id() const noexcept { return provider_id_; }

private:
    FoldRegistry *registry_ = nullptr;
    std::string provider_id_;
};

class FoldRegistry {
public:
    explicit FoldRegistry(size_t event_capacity = 512, FoldThrashConfig thrash = {});
    ~FoldRegistry() = default;
    FoldRegistry(const FoldRegistry &) = delete;
    FoldRegistry &operator=(const FoldRegistry &) = delete;

    static FoldRegistry &global();

    FoldRegistration register_provider(std::shared_ptr<const IFoldProvider> provider);
    void unregister_provider(const std::string &provider_id);
    size_t provider_count() const;

    void update_sideband_timing(const std::string &system, const FoldSidebandTiming &timing);
    void clear_sideband_timing(const std::string &system);

    uint64_t record_transition(FoldTransitionEvent event);
    void clear_events();

    FoldSummary summarize(size_t top_k = 8) const;
    std::vector<FoldTransitionEvent> events_since(uint64_t since_seq = 0, size_t limit = 64,
                                                  uint64_t *dropped_out = nullptr) const;
    std::optional<FoldUnitRecord> find_unit(const std::string &scope_path) const;
    std::vector<FoldUnitRecord> query_units(const FoldUnitQuery &query) const;

    std::string summary_json(size_t top_k = 8) const;
    std::string events_json(uint64_t since_seq = 0, size_t limit = 64) const;
    std::string unit_json(const std::string &scope_path) const;
    std::string query_units_json(const FoldUnitQuery &query) const;
    std::string full_report_json(size_t top_k = 8, size_t event_limit = 128) const;

private:
    std::vector<ProviderFoldSnapshot> collect_all_snapshots() const;
    std::vector<FoldThrashAlert> collect_thrash_alerts_locked(double now_sim_s, double now_wall_s) const;

    struct ThrashEntry {
        double sim_time_s = 0.0;
        double wall_time_s = 0.0;
        FoldState to_state = FoldState::Unfolded;
        std::string guard_name;
    };

    struct ThrashBucket {
        std::string system;
        std::vector<ThrashEntry> entries;
    };

    mutable std::mutex providers_mutex_;
    std::map<std::string, std::shared_ptr<const IFoldProvider>> providers_;
    std::map<std::string, FoldSidebandTiming> sideband_;

    mutable std::mutex events_mutex_;
    size_t event_capacity_ = 512;
    FoldThrashConfig thrash_config_;
    std::vector<FoldTransitionEvent> events_ring_;
    size_t event_head_ = 0;
    size_t event_count_ = 0;
    uint64_t next_event_seq_ = 1;
    uint64_t total_transitions_ = 0;
    uint64_t dropped_events_ = 0;
    std::map<std::string, ThrashBucket> thrash_history_;

    mutable std::mutex seq_mutex_;
    mutable uint64_t snapshot_seq_ = 0;
};

} // namespace sim
