#include "services/planet_climate/planet_climate_service.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>

namespace zhouzhu::services::climate {

PlanetClimateService::PlanetClimateService() :
        fold_provider_(std::make_unique<ServiceFoldProvider>(*this)) {}

sim::ProviderFoldSnapshot PlanetClimateService::ServiceFoldProvider::collect_fold_snapshot() const {
    sim::ProviderFoldSnapshot snap;
    snap.provider_id = provider_id();
    snap.system = system_name();
    snap.revision = owner_.fold_revision_;

    size_t cached_years = 0;
    {
        std::lock_guard<std::mutex> lock(owner_.cache_mutex_);
        cached_years = owner_.weather_cache_.size();
    }

    sim::FoldUnitRecord u;
    u.scope_path = "/world/planet_climate";
    u.system = system_name();
    u.representation = owner_.generated_ ? "annual_climate_forcing" : "uninitialized";
    u.fold_layer = owner_.generated_ ? sim::FoldLayer::Exact : sim::FoldLayer::None;
    u.fold_state = owner_.fold_state_;
    u.state_reason = owner_.fold_reason_;
    u.reason_detail = owner_.fold_detail_;
    u.cpu_us_ema = owner_.last_step_us_;
    u.active_elements = static_cast<uint64_t>(owner_.generated_ ? (owner_.group_summaries_.size() + cached_years) : 0);
    u.metrics.emplace_back("groups", static_cast<double>(owner_.group_summaries_.size()));
    u.metrics.emplace_back("cached_weather_years", static_cast<double>(cached_years));
    u.metrics.emplace_back("sim_time_s", owner_.sim_time_s_);
    snap.units.push_back(std::move(u));
    return snap;
}

const sim::IFoldProvider *PlanetClimateService::fold_provider() const {
    return fold_provider_.get();
}

void PlanetClimateService::set_fold_observation(sim::FoldState state, sim::FoldStateReason reason, const std::string &detail) {
    if (fold_state_ != state || fold_reason_ != reason || fold_detail_ != detail) {
        fold_state_ = state;
        fold_reason_ = reason;
        fold_detail_ = detail;
        ++fold_revision_;
    }
}

zhouzhu::kernel::ModuleDescriptor PlanetClimateService::descriptor() const {
    return zhouzhu::kernel::make_planet_climate_descriptor();
}

const void *PlanetClimateService::export_view(const std::string &contract_name) const {
    if (contract_name == zhouzhu::kernel::CONTRACT_CLIMATE_FORCING) {
        return static_cast<const zhouzhu::kernel::IClimateForcingView *>(this);
    }
    return nullptr;
}

void PlanetClimateService::bind_context(const zhouzhu::kernel::KernelContext &ctx) {
    terrain_connected_ = ctx.has_module(zhouzhu::kernel::MOD_TERRAIN_GEOLOGY);
    terrain_view_ = ctx.view_as<zhouzhu::kernel::ITerrainSurfaceView>(
            zhouzhu::kernel::MOD_TERRAIN_GEOLOGY, zhouzhu::kernel::CONTRACT_TERRAIN_SURFACE);
    if (terrain_view_ == nullptr) {
        terrain_view_ = ctx.view_as<zhouzhu::kernel::ITerrainSurfaceView>(
                zhouzhu::kernel::CONTRACT_TERRAIN_SURFACE);
    }
}

void PlanetClimateService::set_config(uint64_t seed, gen_base::Config planet_cfg, gen_base::Config island_cfg) {
    seed_ = seed;
    planet_cfg_ = std::move(planet_cfg);
    island_cfg_ = std::move(island_cfg);
    has_config_ = true;
}

bool PlanetClimateService::load_config_tsv(uint64_t seed, const std::string &tsv_text, std::string &r_error) {
    ClimateConfigBundle bundle;
    if (!parse_climate_config_tsv(tsv_text, bundle, r_error)) {
        return false;
    }
    set_config(seed, std::move(bundle.planet), std::move(bundle.island));
    return true;
}

bool PlanetClimateService::load_config_tsv_file(uint64_t seed, const std::string &file_path, std::string &r_error) {
    ClimateConfigBundle bundle;
    if (!load_climate_config_tsv_file(file_path, bundle, r_error)) {
        return false;
    }
    set_config(seed, std::move(bundle.planet), std::move(bundle.island));
    return true;
}

void PlanetClimateService::set_group_rim_m(int64_t group_node, double rim_m) {
    std::lock_guard<std::mutex> lock(cache_mutex_);
    group_rim_overrides_[group_node] = rim_m;
    for (auto it = weather_cache_.begin(); it != weather_cache_.end();) {
        if (it->first.group_node == group_node) {
            it = weather_cache_.erase(it);
        } else {
            ++it;
        }
    }
}

void PlanetClimateService::clear_group_rim_m(int64_t group_node) {
    std::lock_guard<std::mutex> lock(cache_mutex_);
    group_rim_overrides_.erase(group_node);
    for (auto it = weather_cache_.begin(); it != weather_cache_.end();) {
        if (it->first.group_node == group_node) {
            it = weather_cache_.erase(it);
        } else {
            ++it;
        }
    }
}

void PlanetClimateService::clear_weather_cache() {
    std::lock_guard<std::mutex> lock(cache_mutex_);
    base_cache_.clear();
    weather_cache_.clear();
}

bool PlanetClimateService::genesis_step(std::string &r_error) {
    r_error.clear();
    if (!has_config_) {
        r_error = "planet_climate 尚未装载配置（需先调用 set_config / load_config_tsv）";
        return false;
    }
    try {
        const auto t0 = std::chrono::steady_clock::now();
        // 仅运行纯自然行星阶段 ①–④，严禁运行旧 ⑤–⑨ 政治文明阶段
        World w = run(planet_cfg_, seed_);
        PlanetClimateSlice sl = make_planet_slice(w.planet, w.islands, w.climate, planet_cfg_);

        zhouzhu::kernel::VerticalAtmosphereSpec vs;
        const Vertical &v = w.planet.vert;
        vs.present = v.present;
        vs.datum_pressure_atm = v.datum_pressure_atm;
        vs.scale_height_km = v.scale_height_km;
        vs.o2_fraction = v.o2_fraction;
        vs.sea_level_m = v.sea_level_m;
        vs.cloud_base_m = v.cloud_base_m;
        vs.cloud_top_m = v.cloud_top_m;
        vs.keel_gap_m = v.keel_gap_m;
        vs.keel_floor_m = v.keel_floor_m;
        vs.sea_pressure_atm = v.sea_pressure_atm;
        vs.sea_o2_atm = v.sea_o2_atm;
        vs.lapse_c_per_km = planet_cfg_.get("s04.climate.lapse_c_per_km", 6.0);

        const size_t n = w.islands.n();
        std::vector<zhouzhu::kernel::GroupClimateSummary> summaries(n);
        for (size_t q = 0; q < n; ++q) {
            zhouzhu::kernel::GroupClimateSummary gs;
            gs.group_node = static_cast<int64_t>(q);
            gs.lat_deg = w.islands.lat[q];
            gs.lon_deg = w.islands.lon[q];
            gs.height_m = w.islands.height[q];
            gs.land_area_km2 = w.islands.area[q];
            gs.main_area_km2 = w.islands.main_area[q];
            gs.precip_rel = w.climate.i_precip[q];
            gs.precip_mm = !w.climate.i_precip_mm.empty() ? w.climate.i_precip_mm[q] : precip_mm(gs.precip_rel, planet_cfg_);
            gs.precip_share.fill(0.0);
            const int ns = std::min(4, w.climate.n_seasons);
            if (!w.climate.i_precip_share.empty() && ns > 0) {
                for (int s = 0; s < ns; ++s) {
                    gs.precip_share[static_cast<size_t>(s)] = w.climate.i_precip_share[static_cast<size_t>(s) * n + q];
                }
            } else {
                gs.precip_share.fill(0.25);
            }
            gs.temp_datum_c = w.climate.i_temp_sea[q];
            gs.season_range_datum_c = w.climate.i_season_range_sea[q];
            gs.temp_surface_c = w.climate.i_temp[q];
            gs.season_range_surface_c = w.climate.i_season_range[q];
            gs.storm = w.climate.i_storm[q];
            gs.natural_v2 = w.planet.natural;
            if (gs.natural_v2) {
                gs.catchment_m3_year = w.climate.catchment_m3_year[q];
            } else {
                gs.precip_eff_mm = w.climate.i_precip_eff_mm[q];
                gs.window = w.climate.i_window[q];
                gs.arable_frac_eff = w.climate.i_arable_frac_eff[q];
                gs.has_river = w.climate.i_has_river[q] != 0;
            }
            summaries[q] = gs;
        }

        world_ = std::move(w);
        slice_ = std::move(sl);
        vertical_spec_ = vs;
        group_summaries_ = std::move(summaries);
        lapse_c_per_km_ = vs.lapse_c_per_km;
        snow_temp_c_ = island_cfg_.get("weather.snow_temp_c", 0.5);
        generated_ = true;
        sim_time_s_ = 0.0;
        clear_weather_cache();
        last_step_us_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        set_fold_observation(sim::FoldState::Periodic, sim::FoldStateReason::PeriodicLocked, "season_calendar_table");
        return true;
    } catch (const std::exception &e) {
        r_error = std::string("planet_climate 创世生成失败: ") + e.what();
        return false;
    }
}

void PlanetClimateService::runtime_step(double dt_s) {
    const auto t0 = std::chrono::steady_clock::now();
    if (std::isfinite(dt_s) && dt_s > 0.0) {
        sim_time_s_ += dt_s;
    }
    last_step_us_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    ++fold_revision_;
}

double PlanetClimateService::year_days() const {
    return generated_ ? slice_.cal.year_days : 336.0;
}

double PlanetClimateService::day_seconds() const {
    return generated_ ? slice_.day_seconds : 86400.0;
}

int PlanetClimateService::seasons() const {
    return generated_ ? slice_.cal.seasons : 4;
}

zhouzhu::kernel::VerticalAtmosphereSpec PlanetClimateService::vertical_atmosphere() const {
    return vertical_spec_;
}

size_t PlanetClimateService::group_count() const {
    return generated_ ? group_summaries_.size() : 0;
}

bool PlanetClimateService::query_group_summary(int64_t group_node, zhouzhu::kernel::GroupClimateSummary &r_out) const {
    if (!generated_ || group_node < 0 || static_cast<size_t>(group_node) >= group_summaries_.size()) {
        return false;
    }
    r_out = group_summaries_[static_cast<size_t>(group_node)];
    return true;
}

double PlanetClimateService::resolve_rim_m(int64_t group_node, double fallback_surface_m, double override_val) const {
    if (std::isfinite(override_val)) {
        return override_val;
    }
    std::lock_guard<std::mutex> lock(cache_mutex_);
    const auto it = group_rim_overrides_.find(group_node);
    if (it != group_rim_overrides_.end() && std::isfinite(it->second)) {
        return it->second;
    }
    return fallback_surface_m;
}

std::shared_ptr<const PlanetClimateService::GroupBaseClimate> PlanetClimateService::get_or_build_group_base(int64_t group_node) const {
    if (!generated_ || group_node < 0 || static_cast<size_t>(group_node) >= group_summaries_.size()) {
        return nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(cache_mutex_);
        const auto it = base_cache_.find(group_node);
        if (it != base_cache_.end()) {
            return it->second;
        }
    }
    auto base = std::make_shared<GroupBaseClimate>();
    base->inputs = make_node_climate_inputs(world_.islands, world_.climate, group_node, seed_, planet_cfg_);
    base->climate = build_climate(base->inputs, slice_, island_cfg_);
    base->daily = daily_curves(base->climate, base->inputs);
    base->params = season_params(base->climate, island_cfg_);

    std::lock_guard<std::mutex> lock(cache_mutex_);
    auto [it, inserted] = base_cache_.emplace(group_node, base);
    return inserted ? base : it->second;
}

std::shared_ptr<const CachedGroupWeather> PlanetClimateService::get_or_build_weather_year(
        int64_t group_node, int32_t year, double rim_m_override) const {
    const auto base = get_or_build_group_base(group_node);
    if (!base) {
        return nullptr;
    }
    const double rim_m = resolve_rim_m(group_node, base->inputs.height_m, rim_m_override);
    const bool use_cache = !std::isfinite(rim_m_override);
    const WeatherCacheKey key{ group_node, year };

    if (use_cache) {
        std::lock_guard<std::mutex> lock(cache_mutex_);
        const auto it = weather_cache_.find(key);
        if (it != weather_cache_.end() && std::abs(it->second->rim_m - rim_m) <= 1e-12) {
            return it->second;
        }
    }

    auto entry = std::make_shared<CachedGroupWeather>();
    entry->group_node = group_node;
    entry->year = year;
    entry->rim_m = rim_m;
    entry->surface_m = base->inputs.height_m;
    entry->inputs = base->inputs;
    entry->climate = base->climate;
    entry->daily = base->daily;
    entry->season_params = base->params;
    auto rng = skyisle::island::part_rng(base->inputs, "weather:" + std::to_string(year));
    entry->weather = simulate_year(rng, base->climate, base->daily, base->params,
                                   base->inputs.height_m, island_cfg_, rim_m, base->inputs.lapse_c_per_km);

    if (use_cache) {
        std::lock_guard<std::mutex> lock(cache_mutex_);
        weather_cache_[key] = entry;
    }
    return entry;
}

bool PlanetClimateService::get_or_build_weather_with_antecedent(
        int64_t group_node, int32_t year, WeatherYearWithAntecedent &r_out, double rim_m_override) const {
    if (year == std::numeric_limits<int32_t>::min()) {
        return false;
    }
    const auto cur = get_or_build_weather_year(group_node, year, rim_m_override);
    const auto prev = get_or_build_weather_year(group_node, year - 1, rim_m_override);
    if (!cur || !prev) {
        return false;
    }
    r_out.year = year;
    r_out.current = cur->weather;
    r_out.antecedent_rain_mm = prev->weather.precip_mm;
    r_out.antecedent_temp_c = prev->weather.temp_c;
    return true;
}

double PlanetClimateService::reconstruct_rain_intensity_mm_h(
        double prev_mm, double cur_mm, double next_mm,
        double time_of_day_01, double day_hours) noexcept {
    if (!(cur_mm > 0.0) || !(day_hours > 0.0) || !std::isfinite(cur_mm)) {
        return 0.0;
    }
    const double t = std::clamp(std::isfinite(time_of_day_01) ? time_of_day_01 : 0.5, 0.0, 1.0);
    const double p0 = std::max(0.0, std::min(prev_mm, cur_mm));
    const double p1 = std::max(0.0, std::min(cur_mm, next_mm));
    // 两段梯形积分 = 0.25*(p0 + mid) + 0.25*(mid + p1) = 0.5*mid + 0.25*(p0 + p1) = cur_mm
    const double mid = std::max(0.0, 2.0 * cur_mm - 0.5 * (p0 + p1));
    const double rate_mm_day = (t <= 0.5)
            ? (p0 + (mid - p0) * (t * 2.0))
            : (mid + (p1 - mid) * ((t - 0.5) * 2.0));
    return std::max(0.0, rate_mm_day / day_hours);
}

void PlanetClimateService::floor_div_mod(int32_t day, int32_t year_len, int32_t &r_year, int32_t &r_doy) noexcept {
    if (day >= 0) {
        r_year = day / year_len;
        r_doy = day % year_len;
    } else {
        const int64_t d = static_cast<int64_t>(day);
        const int64_t yl = static_cast<int64_t>(year_len);
        const int64_t y = -((-d + yl - 1) / yl);
        r_year = static_cast<int32_t>(y);
        r_doy = static_cast<int32_t>(d - y * yl);
    }
}

bool PlanetClimateService::sample_daily_weather(
        int64_t group_node, int32_t calendar_day, double time_of_day_01,
        double elevation_m, zhouzhu::kernel::DailyWeatherSample &r_out) const {
    r_out = {};
    if (!generated_ || group_node < 0 || static_cast<size_t>(group_node) >= group_summaries_.size()) {
        return false;
    }
    const int32_t year_len = std::max<int32_t>(1, static_cast<int32_t>(std::llround(slice_.cal.year_days)));
    int32_t y = 0, doy = 0;
    floor_div_mod(calendar_day, year_len, y, doy);

    const auto wy = get_or_build_weather_year(group_node, y);
    if (!wy || doy < 0 || static_cast<size_t>(doy) >= wy->weather.precip_mm.size()) {
        return false;
    }

    const size_t idx = static_cast<size_t>(doy);
    const double cur_mm = wy->weather.precip_mm[idx];
    double prev_mm = cur_mm;
    double next_mm = cur_mm;
    if (cur_mm > 0.0) {
        if (idx > 0) {
            prev_mm = wy->weather.precip_mm[idx - 1];
        } else if (y > std::numeric_limits<int32_t>::min()) {
            const auto prev_wy = get_or_build_weather_year(group_node, y - 1);
            if (prev_wy && !prev_wy->weather.precip_mm.empty()) {
                prev_mm = prev_wy->weather.precip_mm.back();
            }
        }
        if (idx + 1 < wy->weather.precip_mm.size()) {
            next_mm = wy->weather.precip_mm[idx + 1];
        } else if (y < std::numeric_limits<int32_t>::max()) {
            const auto next_wy = get_or_build_weather_year(group_node, y + 1);
            if (next_wy && !next_wy->weather.precip_mm.empty()) {
                next_mm = next_wy->weather.precip_mm.front();
            }
        }
    }

    const double day_hours = slice_.day_seconds / 3600.0;
    const double ref_temp = wy->weather.temp_c[idx];
    const double eff_ref_m = std::max(0.0, wy->surface_m);
    const double eff_elev_m = std::isfinite(elevation_m) ? std::max(0.0, elevation_m) : eff_ref_m;
    const double elev_temp = ref_temp - lapse_c_per_km_ * ((eff_elev_m - eff_ref_m) / 1000.0);

    const double intensity = reconstruct_rain_intensity_mm_h(prev_mm, cur_mm, next_mm, time_of_day_01, day_hours);
    const bool snowy = (cur_mm > 0.0) && (elev_temp <= snow_temp_c_);
    const double snow_frac = snowy ? 1.0 : 0.0;

    const double speed = wy->weather.wind_ms[idx];
    const double from_deg = wy->weather.wind_from_deg[idx];
    const double from_rad = from_deg * (skyisle::PI / 180.0);

    r_out.valid = true;
    r_out.calendar_day = calendar_day;
    r_out.year = y;
    r_out.day_of_year = doy;
    r_out.season = wy->weather.season[idx];
    r_out.month = wy->weather.month[idx];
    r_out.day_of_month = wy->weather.day_of_month[idx];
    r_out.weather_type = wy->weather.type[idx];
    r_out.precip_mm = cur_mm;
    r_out.rain_intensity_mm_h = intensity;
    r_out.ref_temp_c = ref_temp;
    r_out.temp_c = elev_temp;
    r_out.snow_fraction = snow_frac;
    r_out.is_raining = (cur_mm > 0.0) && (intensity > 0.0) && (snow_frac < 1.0);
    r_out.wind_speed_ms = speed;
    r_out.wind_from_deg = from_deg;
    r_out.wind_x = -speed * std::sin(from_rad);
    r_out.wind_z = speed * std::cos(from_rad);
    r_out.sailable = wy->weather.sailable[idx] != 0;
    return true;
}

} // namespace zhouzhu::services::climate
