#pragma once

#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "kernel/climate_forcing_view.h"
#include "kernel/module_contract.h"
#include "kernel/terrain_surface_view.h"
#include "services/planet_climate/config_tsv.h"
#include "services/planet_climate/local_climate.h"
#include "services/planet_climate/planet_slice.h"
#include "services/planet_climate/planet_types.h"
#include "sim/fold_observability.h"

namespace zhouzhu::services::climate {

// 单个岛群某一年份的缓存天气年历
struct CachedGroupWeather {
    int64_t group_node = -1;
    int32_t year = 0;
    double rim_m = 0.0;
    double surface_m = 0.0;
    NodeClimateInputs inputs;
    LocalClimate climate;
    Daily daily;
    std::vector<SeasonParams> season_params;
    WeatherYear weather;
};

// 行星与气候标准世界服务（纯 C++17，零 godot_cpp 头文件，零外部 Python 依赖，零 ⑤–⑨ 政治文明逻辑）：
// - 模块 ID: MOD_PLANET_CLIMATE ("planet_climate")
// - 硬依赖: 无
// - 可选借用: terrain_geology (ITerrainSurfaceView，用于可选海拔温度直减/地形修正)
// - 导出契约: CONTRACT_CLIMATE_FORCING (IClimateForcingView)
// - 支持从 seed + config.tsv 原生运行纯自然阶段 ①–④ 生成全部岛群气候，并按需生成缓存任意群任意年的逐日天气年历。
class PlanetClimateService final : public zhouzhu::kernel::IWorldModule, public zhouzhu::kernel::IClimateForcingView {
public:
    PlanetClimateService();
    ~PlanetClimateService() override = default;

    // IWorldModule
    zhouzhu::kernel::ModuleDescriptor descriptor() const override;
    const void *export_view(const std::string &contract_name) const override;
    void bind_context(const zhouzhu::kernel::KernelContext &ctx) override;
    bool genesis_step(std::string &r_error) override;
    void runtime_step(double dt_s) override;
    const sim::IFoldProvider *fold_provider() const override;

    void set_fold_observation(sim::FoldState state, sim::FoldStateReason reason, const std::string &detail = {});
    sim::FoldState fold_state() const noexcept { return fold_state_; }
    double last_step_us() const noexcept { return last_step_us_; }

    // IClimateForcingView
    double year_days() const override;
    double day_seconds() const override;
    int seasons() const override;
    zhouzhu::kernel::VerticalAtmosphereSpec vertical_atmosphere() const override;
    size_t group_count() const override;
    bool query_group_summary(int64_t group_node, zhouzhu::kernel::GroupClimateSummary &r_out) const override;
    bool sample_daily_weather(int64_t group_node, int32_t calendar_day, double time_of_day_01,
                              double elevation_m, zhouzhu::kernel::DailyWeatherSample &r_out) const override;

    // 配置与状态管理
    void set_config(uint64_t seed, gen_base::Config planet_cfg, gen_base::Config island_cfg);
    bool load_config_tsv(uint64_t seed, const std::string &tsv_text, std::string &r_error);
    bool load_config_tsv_file(uint64_t seed, const std::string &file_path, std::string &r_error);

    // 可选覆盖指定群主岛岸缘高（m），影响天气类型判定中的 rim 温度（若未设置则默认为该群台面高 height_m）
    void set_group_rim_m(int64_t group_node, double rim_m);
    void clear_group_rim_m(int64_t group_node);
    void clear_weather_cache();

    // 按需生成并缓存指定岛群指定年份的逐日天气年历（线程安全）
    std::shared_ptr<const CachedGroupWeather> get_or_build_weather_year(
            int64_t group_node, int32_t year,
            double rim_m_override = std::numeric_limits<double>::quiet_NaN()) const;

    // 生成指定年份的逐日天气及前一年前期天气记忆（antecedent，不计入当年降水）
    bool get_or_build_weather_with_antecedent(
            int64_t group_node, int32_t year, WeatherYearWithAntecedent &r_out,
            double rim_m_override = std::numeric_limits<double>::quiet_NaN()) const;

    // ZHY1 确定性连续两段梯形雨强重构（单位 mm/h，日积分严格等于 cur_mm）
    static double reconstruct_rain_intensity_mm_h(
            double prev_mm, double cur_mm, double next_mm,
            double time_of_day_01, double day_hours = 24.0) noexcept;

    bool is_generated() const noexcept { return generated_; }
    uint64_t seed() const noexcept { return seed_; }
    bool has_terrain_borrow() const noexcept { return terrain_connected_; }
    bool has_terrain_view() const noexcept { return terrain_view_ != nullptr; }
    const World &world() const noexcept { return world_; }
    const PlanetClimateSlice &slice() const noexcept { return slice_; }
    double sim_time_s() const noexcept { return sim_time_s_; }

private:
    struct WeatherCacheKey {
        int64_t group_node = 0;
        int32_t year = 0;
        bool operator==(const WeatherCacheKey &o) const noexcept {
            return group_node == o.group_node && year == o.year;
        }
    };
    struct WeatherCacheKeyHash {
        size_t operator()(const WeatherCacheKey &k) const noexcept {
            const uint64_t a = static_cast<uint64_t>(k.group_node) * 11400714819323198485ull;
            const uint64_t b = static_cast<uint64_t>(static_cast<uint32_t>(k.year)) * 0x9e3779b97f4a7c15ull;
            return static_cast<size_t>(a ^ (b + 0x9e3779b97f4a7c15ull + (a << 6) + (a >> 2)));
        }
    };
    struct GroupBaseClimate {
        NodeClimateInputs inputs;
        LocalClimate climate;
        Daily daily;
        std::vector<SeasonParams> params;
    };

    std::shared_ptr<const GroupBaseClimate> get_or_build_group_base(int64_t group_node) const;
    double resolve_rim_m(int64_t group_node, double fallback_surface_m, double override_val) const;
    static void floor_div_mod(int32_t day, int32_t year_len, int32_t &r_year, int32_t &r_doy) noexcept;

    uint64_t seed_ = 42;
    bool has_config_ = false;
    gen_base::Config planet_cfg_;
    gen_base::Config island_cfg_;

    bool generated_ = false;
    World world_;
    PlanetClimateSlice slice_;
    zhouzhu::kernel::VerticalAtmosphereSpec vertical_spec_;
    std::vector<zhouzhu::kernel::GroupClimateSummary> group_summaries_;
    double lapse_c_per_km_ = 6.0;
    double snow_temp_c_ = 0.5;
    double sim_time_s_ = 0.0;

    bool terrain_connected_ = false;
    const zhouzhu::kernel::ITerrainSurfaceView *terrain_view_ = nullptr;

    mutable std::mutex cache_mutex_;
    std::unordered_map<int64_t, double> group_rim_overrides_;
    mutable std::unordered_map<int64_t, std::shared_ptr<const GroupBaseClimate>> base_cache_;
    mutable std::unordered_map<WeatherCacheKey, std::shared_ptr<const CachedGroupWeather>, WeatherCacheKeyHash> weather_cache_;

    class ServiceFoldProvider final : public sim::IFoldProvider {
    public:
        explicit ServiceFoldProvider(const PlanetClimateService &owner) : owner_(owner) {}
        std::string provider_id() const override { return "kernel:planet_climate"; }
        std::string system_name() const override { return "planet_climate"; }
        sim::ProviderFoldSnapshot collect_fold_snapshot() const override;

    private:
        const PlanetClimateService &owner_;
    };

    uint64_t fold_revision_ = 0;
    sim::FoldState fold_state_ = sim::FoldState::Dormant;
    sim::FoldStateReason fold_reason_ = sim::FoldStateReason::IdleZeroFlux;
    std::string fold_detail_;
    double last_step_us_ = 0.0;
    std::unique_ptr<ServiceFoldProvider> fold_provider_;
};

} // namespace zhouzhu::services::climate
