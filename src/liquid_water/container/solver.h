#pragma once

#include "liquid_water/container/linear_algebra.h"
#include "liquid_water/container/types.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace zhouzhu::liquid_water::container {

struct AdvanceOptions {
    bool folded = true;           // true: 折叠快进（休眠跳过 + 二进指数跃迁）；false: 持续展开基准
    double unfolded_dt_s = 60.0;  // folded == false 时的固定细步长（秒）
    double breach_dt_s = 1.0;     // 堤坝漫顶冲刷剧变期的规范细步长（展开与折叠共用）
    double dyadic_max_dt_s = 6.0 * kSecPerHour; // 二进缓存最大覆盖步长（默认 6 小时）
    int dyadic_levels = 18;       // 6h / 2^18 ≈ 0.0824 s
    int num_threads = 1;          // > 1 时按独立连通分量并发推进，与单核逐比特一致
    bool collect_diag = false;    // 仅诊断模式打开，收集折点拒绝原因与层数分布（零影响物理结果）
};

struct FoldRejectEntry {
    int32_t container_idx = -1;
    std::string name;
    uint64_t total_rejects = 0;
    uint64_t true_rejects = 0;
    uint64_t env_rejects = 0;
};

struct SolverStats {
    uint64_t linear_steps = 0;
    uint64_t breach_steps = 0;
    uint64_t bisections = 0;
    uint64_t exp_cache_builds = 0;
    uint64_t exp_cache_hits = 0;
    uint64_t dormant_skipped_slots = 0;
    uint64_t taylor_steps = 0;
    uint64_t weather_coalesced = 0;
    uint64_t bound_true_rejects = 0;
    uint64_t bound_env_rejects = 0;
    uint64_t level_hist[20]{};
    double ms_build = 0.0;
    double ms_exp = 0.0;
    double ms_safe = 0.0;
    double ms_mul = 0.0;
    double ms_taylor = 0.0;
    std::vector<FoldRejectEntry> top_rejects;
    size_t component_count = 0;
};

// 单个物理连通分量当前的只读折展状态摘要（绝不修改物理态）
enum class ComponentFoldMode : uint8_t {
    Dormant = 0,   // 全干无入流无在途，零算力休眠
    Folded = 1,    // 平稳区间，二进指数跃迁快进
    Transient = 2, // 存在激活的可变门槛下切，按细步长推进
};

struct ComponentFoldSummary {
    int32_t comp_id = 0;
    ComponentFoldMode mode = ComponentFoldMode::Dormant;
    uint32_t active_containers = 0;
    uint32_t total_containers = 0;
    double stored_volume_m3 = 0.0;
    double inflight_volume_m3 = 0.0;
    bool has_eroding_boundary = false;
};

// 纯容器液态水多流域求解器（零 Godot 依赖、零旧 2D SWE 耦合）
// 职责：自动按物理连通性切分独立流域，严格维护 Metzler 包络界、守恒总账与三轨等价性。
class ContainerWorld {
public:
    // 无预设天气/无预设动作的轻量化构造（推荐用于外部事件驱动与全星按需懒加载）
    static std::unique_ptr<ContainerWorld> try_create(
            GraphDef graph,
            std::string &r_error);

    // 工厂构造：边界校验图、天气与外部动作，失败返回 nullptr 且填充中文错误
    static std::unique_ptr<ContainerWorld> try_create(
            GraphDef graph,
            std::vector<WeatherSegment> weather,
            std::vector<ActionDef> actions,
            std::string &r_error);

    ~ContainerWorld();
    ContainerWorld(const ContainerWorld &) = delete;
    ContainerWorld &operator=(const ContainerWorld &) = delete;

    // 构造初始零事件规范状态（初始体积长度须等于容器数）
    bool make_initial_state(const std::vector<double> &initial_volumes_m3,
            WorldState &r_out, std::string &r_error) const;

    // 外部只读天气切片推进（推荐：水核心无需囤积 10 年天气表，空切片表示零降雨零蒸发）
    bool advance_to(WorldState &state, double t_target_s,
            WeatherSpan external_weather,
            const AdvanceOptions &options, std::string &r_error);

    // 将给定状态从 state.t_s 推进至 t_target_s；严格无全局隐藏状态，支持随时存读续算
    bool advance_to(WorldState &state, double t_target_s,
            const AdvanceOptions &options, std::string &r_error);

    // 事务式序列化与校验读回（save_state 在发生动态改图时自动携带活动图载荷）
    std::string save_state(const WorldState &state) const;
    bool load_state(std::string_view bytes, WorldState &r_out, std::string &r_error) const;
    // 完整快照事务式恢复：同步恢复动态改图后的活动图、连通分量与世界状态，失败不破坏原对象
    bool load_snapshot(std::string_view bytes, WorldState &r_out, std::string &r_error);

    // 查询辅助
    const GraphDef &base_graph() const { return base_graph_; }
    const GraphDef &graph() const { return graph_; }
    uint64_t base_graph_schema_hash() const;
    bool is_topology_mutated() const { return topology_mutated_; }
    const std::vector<WeatherSegment> &weather() const { return weather_; }
    const std::vector<ActionDef> &actions() const { return actions_; }
    size_t component_count() const;
    int32_t component_of_container(int32_t container_idx) const;
    double head_m(const WorldState &state, int32_t container_idx) const;
    double point_source_m3s(const WorldState &state, int32_t container_idx) const;
    double door_flow_rate_m3s(const WorldState &state, int32_t door_idx) const;
    WeatherSample query_weather_at(double t_s) const;
    double container_capacity_hint_m3(int32_t container_idx) const;
    double total_potential_energy_j(const WorldState &state) const;
    const SolverStats &last_stats() const { return stats_; }
    void reset_stats() { stats_ = SolverStats{}; stats_.component_count = component_count(); }

    // 严格只读的各连通分量折展摘要（供外置 fold_adapter.h 接入 sim::IFoldProvider）
    std::vector<ComponentFoldSummary> inspect_fold_summary(const WorldState &state,
            WeatherSpan external_weather = {}) const;

    // 查询可复用的已归档空槽（无引用且无在途水），无则返回 -1
    int32_t find_reusable_container_slot(const WorldState &state) const;
    int32_t find_reusable_door_slot(const WorldState &state) const;

    // 纯外部事件驱动干预：在 state.t_s 处事务式立即生效，不依赖也不改写 actions_ / next_action_idx
    bool apply_event_now(WorldState &state, const ActionDef &action, std::string &r_error);

    // 运行期事务式外部干预（与双轨重演共用同一套天气与动作机制，失败不污染原状态）
    bool apply_action_now(WorldState &state, const ActionDef &action, std::string &r_error);
    bool set_weather_override(double t0_s, double t1_s, double evap_rate_ms,
            const std::vector<double> &rain_rates_ms, std::string &r_error);
    bool replace_weather_from(double t_from_s, const std::vector<WeatherSegment> &source_weather,
            std::string &r_error);

    // 清理所有分量的矩阵指数缓存（用于测试缓存淘汰不改变物理结果）
    void clear_caches();

private:
    struct Impl;
    ContainerWorld(GraphDef graph, std::vector<WeatherSegment> weather,
            std::vector<ActionDef> actions, std::unique_ptr<Impl> impl);

    GraphDef base_graph_;
    GraphDef graph_;
    bool topology_mutated_ = false;
    std::vector<WeatherSegment> weather_;
    std::vector<ActionDef> actions_;
    SolverStats stats_;
    std::unique_ptr<Impl> impl_;
};

} // namespace zhouzhu::liquid_water::container
