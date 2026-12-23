#include "services/water_hydrology/water_hydrology_service.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

#include "services/planet_climate/planet_climate_service.h"
#include "services/terrain_geology/terrain_geology_service.h"
#include "skyisle/island/build.hpp"
#include "skyisle/island/climate.hpp"
#include "skyisle/island/rivernet.hpp"
#include "terrain/world_grid.h"
#include "terrain/world_lakes.h"
#include "terrain/world_river.h"
#include "terrain/world_terrain.h"

namespace zhouzhu::services::water {

namespace {

constexpr double RHO_G_KW = 9.80665; // kN/m^3 -> P_kW = 9.80665 * Q_m3s * head_m
constexpr double MANNING_N_NATURAL = 0.035;

double compute_stream_power_kw(double discharge_m3s, double slope) noexcept {
    if (!(discharge_m3s > 0.0) || !std::isfinite(discharge_m3s)) {
        return 0.0;
    }
    const double s = std::clamp(std::isfinite(slope) ? slope : 0.002, 0.0005, 0.5);
    // 按约 25 m 天然水车引水落差估算毛水力功率（kW），保持单调与物理量纲清晰
    const double head_m = std::clamp(s * 25.0, 0.15, 6.0);
    return RHO_G_KW * discharge_m3s * head_m;
}

double compute_manning_speed_mps(double depth_m, double slope) noexcept {
    if (!(depth_m > 0.0) || !std::isfinite(depth_m)) {
        return 0.0;
    }
    const double s = std::clamp(std::isfinite(slope) ? slope : 0.002, 0.0005, 0.5);
    const double v = (1.0 / MANNING_N_NATURAL) * std::pow(depth_m, 2.0 / 3.0) * std::sqrt(s);
    return std::clamp(v, 0.05, 6.0);
}

skyisle::Config to_skyisle_config(const gen_base::Config &src) {
    skyisle::Config dst;
    dst.num = src.num;
    dst.vec = src.vec;
    dst.str = src.str;
    return dst;
}

template <class DstGrid, class SrcGrid>
DstGrid copy_grid(const SrcGrid &src) {
    DstGrid dst;
    dst.H = src.H;
    dst.W = src.W;
    dst.v = src.v;
    return dst;
}

skyisle::island::Calendar to_skyisle_calendar(const climate::Calendar &c) {
    skyisle::island::Calendar out;
    out.seasons = c.seasons;
    out.months_per_season = c.months_per_season;
    out.days_per_month = c.days_per_month;
    out.days_per_season = c.days_per_season;
    out.year_days = c.year_days;
    out.offset = c.offset;
    return out;
}

skyisle::island::NodeInputs to_skyisle_node_inputs(const terrain::NodeTerrainInputs &src) {
    skyisle::island::NodeInputs out;
    out.node = src.node;
    out.seed = src.seed;
    out.lat = src.lat;
    out.lon = src.lon;
    out.area_km2 = src.area_km2;
    out.main_area_km2 = src.main_area_km2;
    out.height_m = src.height_m;
    out.age = src.age;
    out.layered = src.layered;
    out.keel_clearance_m = src.keel_clearance_m;
    out.area_median_km2 = src.area_median_km2;
    out.precip = src.precip;
    out.temp_sea = src.temp_sea;
    out.lapse_c_per_km = src.lapse_c_per_km;
    out.arable_frac = 0.0; // 纯自然水文服务不注入旧预设耕地份额
    out.river_size = src.river_size;
    out.precip_mm_ref = src.precip_mm_ref;
    out.precip_share = src.precip_share;
    out.has_river = src.has_river;
    out.temp = src.temp;
    out.storm = src.storm;
    out.window = src.window;
    out.season_range = src.season_range;
    out.season_range_sea = src.season_range_sea;
    out.temp_winter = src.temp_winter;
    out.temp_summer = src.temp_summer;
    out.pop = 0.0;
    return out;
}

skyisle::island::PlanetView to_skyisle_planet_view(const climate::PlanetClimateSlice &src) {
    skyisle::island::PlanetView out;
    out.radius_km = src.radius_km;
    out.surface_radius_km = src.surface_radius_km;
    out.land_frac_cap = src.land_frac_cap;
    out.year_s = src.year_s;
    out.plate_grid = { src.plate_grid.lat0, src.plate_grid.dlat, src.plate_grid.lon0, src.plate_grid.dlon, src.plate_grid.nlat, src.plate_grid.nlon };
    out.plate_K = src.plate_K;
    out.plate_btype = src.plate_btype;
    out.plate_lats = src.plate_lats;
    out.plate_lons = src.plate_lons;
    out.isl_lat = src.isl_lat;
    out.isl_lon = src.isl_lon;
    out.isl_area = src.isl_area;
    out.wind_grid = { src.wind_grid.lat0, src.wind_grid.dlat, src.wind_grid.lon0, src.wind_grid.dlon, src.wind_grid.nlat, src.wind_grid.nlon };
    out.wind_u = src.wind_u;
    out.wind_v = src.wind_v;
    out.cg_grid = { src.cg_grid.lat0, src.cg_grid.dlat, src.cg_grid.lon0, src.cg_grid.dlon, src.cg_grid.nlat, src.cg_grid.nlon };
    out.cg_precip = src.cg_precip;
    out.cg_storm = src.cg_storm;
    out.cg_window = src.cg_window;
    out.cg_cont = src.cg_cont;
    out.band_lons = src.band_lons;
    out.band_eq_n = src.band_eq_n;
    out.band_eq_s = src.band_eq_s;
    out.tilt_deg = src.tilt_deg;
    out.tau_land = src.tau_land;
    out.tau_ocean = src.tau_ocean;
    out.alt_cont = src.alt_cont;
    out.season_shift = src.season_shift;
    out.band_shift_k = src.band_shift_k;
    out.cal = to_skyisle_calendar(src.cal);
    return out;
}

skyisle::island::StratRec to_skyisle_strat(const terrain::StratRec &s) {
    skyisle::island::StratRec out;
    out.on = s.on;
    out.t_cap = s.t_cap;
    out.t_sed = s.t_sed;
    out.t_gab = s.t_gab;
    out.bed_lime = s.bed_lime;
    out.bed_marl = s.bed_marl;
    out.bed_phase = s.bed_phase;
    out.exhume = s.exhume;
    out.scale = s.scale;
    return out;
}

std::shared_ptr<skyisle::island::Group> convert_terrain_group(const terrain::TerrainGroup &tg) {
    auto g = std::make_shared<skyisle::island::Group>();
    g->inp = to_skyisle_node_inputs(tg.inp);
    g->layout_changed = tg.layout_changed;
    g->layout_fingerprint = tg.layout_fingerprint;
    g->proposed_fingerprint = tg.proposed_fingerprint;
    g->H = tg.H;
    g->W = tg.W;
    g->res_km = tg.res_km;
    g->x0 = tg.x0;
    g->y0 = tg.y0;
    g->origin_x = tg.origin_x;
    g->origin_y = tg.origin_y;
    g->height = copy_grid<skyisle::GridD>(tg.height);
    g->island_id = copy_grid<skyisle::Grid<int16_t>>(tg.island_id);
    g->cliff = copy_grid<skyisle::Mask>(tg.cliff);
    g->strat_top = copy_grid<skyisle::GridD>(tg.strat_top);
    g->skel_top = copy_grid<skyisle::GridD>(tg.skel_top);
    g->lith = copy_grid<skyisle::Grid<uint8_t>>(tg.lith);
    g->loose0 = copy_grid<skyisle::GridD>(tg.loose0);
    g->loose = copy_grid<skyisle::GridD>(tg.loose);
    g->slide_dep = copy_grid<skyisle::GridD>(tg.slide_dep);
    g->surface_bed_flux = copy_grid<skyisle::GridD>(tg.surface_bed_flux);
    g->surface_fluvial_cut = copy_grid<skyisle::GridD>(tg.surface_fluvial_cut);
    g->surface_ground = copy_grid<skyisle::GridD>(tg.surface_ground);
    g->surface_loose = copy_grid<skyisle::GridD>(tg.surface_loose);
    g->karst = copy_grid<skyisle::Grid<uint8_t>>(tg.karst);
    g->karst_out = copy_grid<skyisle::GridD>(tg.karst_out);
    g->rockwall_m = copy_grid<skyisle::GridD>(tg.rockwall_m);
    g->rockwall_dir = copy_grid<skyisle::Grid<uint8_t>>(tg.rockwall_dir);
    g->coast_dist = copy_grid<skyisle::GridD>(tg.coast_dist);
    g->rims = tg.rims;
    g->axis = tg.axis;
    g->kernel = tg.kernel;
    g->btype = tg.btype;
    g->node_kind = static_cast<skyisle::island::AgeKind>(tg.node_kind);
    g->n = tg.n;
    g->sec_layout = tg.sec_layout;
    g->sec_paste = tg.sec_paste;
    g->sec_total = tg.sec_total;

    g->islands.reserve(tg.islands.size());
    for (const auto &ir : tg.islands) {
        skyisle::island::IslandRec dst;
        dst.id = ir.id;
        dst.cores.reserve(ir.cores.size());
        for (const auto &cr : ir.cores) {
            dst.cores.push_back({ cr.seed_x, cr.seed_y, cr.strength, cr.cells, cr.peak, cr.load, cr.load_x, cr.load_y, cr.mean_above });
        }
        dst.gcx = ir.gcx;
        dst.gcy = ir.gcy;
        dst.area_cells = ir.area_cells;
        dst.area_target = ir.area_target;
        dst.cx = ir.cx;
        dst.cy = ir.cy;
        dst.surface = ir.surface;
        dst.relief_target = ir.relief_target;
        dst.rim = ir.rim;
        dst.peak = ir.peak;
        dst.keel = ir.keel;
        dst.age = ir.age;
        dst.fl = ir.fl;
        dst.kind = static_cast<skyisle::island::AgeKind>(ir.kind);
        dst.strat = to_skyisle_strat(ir.strat);
        dst.r0 = ir.r0;
        dst.c0 = ir.c0;
        dst.m = ir.m;
        dst.rim_j = ir.rim_j;
        dst.keel_j = ir.keel_j;
        dst.age_j = ir.age_j;
        dst.peak_j = ir.peak_j;
        dst.cliff_j = ir.cliff_j;
        dst.area_j = ir.area_j;
        dst.cx_j = ir.cx_j;
        dst.cy_j = ir.cy_j;
        dst.cap_ran = ir.cap_ran;
        dst.captures = ir.captures;
        g->islands.push_back(std::move(dst));
    }
    g->links.reserve(tg.links.size());
    for (const auto &lk : tg.links) {
        g->links.push_back({ lk.a, lk.b, lk.gap, lk.dh, lk.fallback });
    }
    g->masks_pos.reserve(tg.masks_pos.size());
    for (const auto &mp : tg.masks_pos) {
        g->masks_pos.push_back({ copy_grid<skyisle::Mask>(mp.mask), mp.r0, mp.c0 });
    }
    g->lim.reserve(tg.lim.size());
    for (const auto &lm : tg.lim) {
        g->lim.push_back({ lm.node, lm.dist_km, lm.ux, lm.uy, lm.limit_km });
    }
    return g;
}

} // namespace

WaterHydrologyService::WaterHydrologyService() :
        fold_provider_(std::make_unique<ServiceFoldProvider>(*this)) {}

sim::ProviderFoldSnapshot WaterHydrologyService::ServiceFoldProvider::collect_fold_snapshot() const {
    sim::ProviderFoldSnapshot snap;
    snap.provider_id = provider_id();
    snap.system = system_name();
    snap.revision = owner_.fold_revision_;

    const char *repr = "synthetic_channel";
    if (owner_.mode_ == SourceMode::NativeGenesis) repr = "native_rivernet";
    else if (owner_.mode_ == SourceMode::NaturalPack) repr = "natural_pack_rivers";

    sim::FoldUnitRecord u;
    u.scope_path = "/world/water_hydrology";
    u.system = system_name();
    u.representation = owner_.generated_ ? repr : "uninitialized";
    u.fold_layer = owner_.generated_ ? sim::FoldLayer::Bounded : sim::FoldLayer::None;
    u.fold_state = owner_.fold_state_;
    u.state_reason = owner_.fold_reason_;
    u.reason_detail = owner_.fold_detail_;
    u.cpu_us_ema = owner_.last_step_us_;
    u.active_elements = owner_.active_water_elements_;
    u.metrics.emplace_back("calendar_day", owner_.calendar_day_);
    u.metrics.emplace_back("climate_connected", owner_.climate_connected_ ? 1.0 : 0.0);
    u.metrics.emplace_back("sim_time_s", owner_.sim_time_s_);
    snap.units.push_back(std::move(u));
    return snap;
}

const sim::IFoldProvider *WaterHydrologyService::fold_provider() const {
    return fold_provider_.get();
}

void WaterHydrologyService::set_fold_observation(sim::FoldState state, sim::FoldStateReason reason, const std::string &detail) {
    if (fold_state_ != state || fold_reason_ != reason || fold_detail_ != detail) {
        fold_state_ = state;
        fold_reason_ = reason;
        fold_detail_ = detail;
        ++fold_revision_;
    }
}

zhouzhu::kernel::ModuleDescriptor WaterHydrologyService::descriptor() const {
    return zhouzhu::kernel::make_water_hydrology_descriptor();
}

const void *WaterHydrologyService::export_view(const std::string &contract_name) const {
    if (contract_name == zhouzhu::kernel::CONTRACT_WATER_SURFACE) {
        return static_cast<const zhouzhu::kernel::IWaterSurfaceView *>(this);
    }
    return nullptr;
}

void WaterHydrologyService::bind_context(const zhouzhu::kernel::KernelContext &ctx) {
    terrain_view_ = ctx.view_as<zhouzhu::kernel::ITerrainSurfaceView>(
            zhouzhu::kernel::MOD_TERRAIN_GEOLOGY, zhouzhu::kernel::CONTRACT_TERRAIN_SURFACE);
    if (terrain_view_ == nullptr) {
        terrain_view_ = ctx.view_as<zhouzhu::kernel::ITerrainSurfaceView>(
                zhouzhu::kernel::CONTRACT_TERRAIN_SURFACE);
    }
    terrain_service_ = dynamic_cast<const terrain::TerrainGeologyService *>(terrain_view_);

    climate_connected_ = ctx.has_module(zhouzhu::kernel::MOD_PLANET_CLIMATE);
    climate_view_ = ctx.view_as<zhouzhu::kernel::IClimateForcingView>(
            zhouzhu::kernel::MOD_PLANET_CLIMATE, zhouzhu::kernel::CONTRACT_CLIMATE_FORCING);
    if (climate_view_ == nullptr) {
        climate_view_ = ctx.view_as<zhouzhu::kernel::IClimateForcingView>(
                zhouzhu::kernel::CONTRACT_CLIMATE_FORCING);
    }
    climate_service_ = dynamic_cast<const climate::PlanetClimateService *>(climate_view_);

    settlement_connected_ = ctx.has_module(zhouzhu::kernel::MOD_BUILDING_SETTLEMENT);
}

void WaterHydrologyService::set_synthetic_channel(SyntheticWaterChannelSpec spec) {
    mode_ = SourceMode::Synthetic;
    synthetic_channel_ = std::move(spec);
    has_synthetic_channel_ = true;
    generated_ = false;
    group_.reset();
    pack_grid_ = nullptr;
    pack_terrain_ = nullptr;
    pack_lakes_ = nullptr;
}

void WaterHydrologyService::set_native_config(gen_base::Config island_cfg, int threads, bool build_rivernet) {
    set_native_config(to_skyisle_config(island_cfg), threads, build_rivernet);
}

void WaterHydrologyService::set_native_config(skyisle::Config island_cfg, int threads, bool build_rivernet) {
    mode_ = SourceMode::NativeGenesis;
    island_cfg_ = std::move(island_cfg);
    has_island_cfg_ = true;
    threads_ = std::max(1, threads);
    run_rivernet_ = build_rivernet;
    generated_ = false;
    group_.reset();
    pack_grid_ = nullptr;
    pack_terrain_ = nullptr;
    pack_lakes_ = nullptr;
}

void WaterHydrologyService::bind_natural_pack(const WorldGrid &natural_grid,
                                              const WorldTerrain &natural_terrain,
                                              const WorldLakes *natural_lakes,
                                              double calendar_day) {
    mode_ = SourceMode::NaturalPack;
    pack_grid_ = &natural_grid;
    pack_terrain_ = &natural_terrain;
    pack_lakes_ = natural_lakes;
    calendar_day_ = calendar_day;
    generated_ = false;
    group_.reset();
}

bool WaterHydrologyService::genesis_step(std::string &r_error) {
    const auto t0 = std::chrono::steady_clock::now();
    r_error.clear();
    if (terrain_view_ == nullptr) {
        r_error = "water_hydrology 缺少必须硬依赖 ITerrainSurfaceView";
        set_fold_observation(sim::FoldState::Dormant, sim::FoldStateReason::IdleZeroFlux, "missing_terrain");
        return false;
    }

    if (mode_ == SourceMode::Synthetic) {
        generated_ = true;
        active_water_elements_ = has_synthetic_channel_ ? 1 : 0;
        last_step_us_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        set_fold_observation(sim::FoldState::Steady, sim::FoldStateReason::ExactCompiled, "synthetic_channel");
        return true;
    }

    if (mode_ == SourceMode::NaturalPack) {
        if (pack_grid_ == nullptr || pack_grid_->empty() || pack_terrain_ == nullptr || !pack_terrain_->valid()) {
            r_error = "water_hydrology 实岛包模式未绑定有效的 WorldGrid / WorldTerrain";
            set_fold_observation(sim::FoldState::Dormant, sim::FoldStateReason::IdleZeroFlux, "pack_invalid");
            return false;
        }
        uint64_t water_elems = 0;
        if (pack_terrain_->has_rivers()) {
            water_elems += static_cast<uint64_t>(pack_terrain_->get_rivers().get_stems().size());
        }
        if (pack_lakes_ != nullptr) {
            water_elems += static_cast<uint64_t>(pack_lakes_->lakes.size());
        }
        active_water_elements_ = water_elems > 0 ? water_elems : 1;
        generated_ = true;
        last_step_us_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        set_fold_observation(sim::FoldState::Periodic, sim::FoldStateReason::PeriodicLocked, "natural_stage_curve");
        return true;
    }

    // NativeGenesis 模式：在 TerrainGeologyService 生成的纯自然地形栅格上运行 build_hydro + build_rivernet
    if (terrain_service_ == nullptr || !terrain_service_->has_generated_group()) {
        r_error = "water_hydrology 原生水文模式需要 TerrainGeologyService 完成原生造山";
        return false;
    }
    if (!has_island_cfg_) {
        island_cfg_ = to_skyisle_config(terrain_service_->island_config());
        has_island_cfg_ = !island_cfg_.num.empty();
    }
    if (!has_island_cfg_ || island_cfg_.num.empty()) {
        r_error = "water_hydrology 原生水文模式缺少 island 配置表";
        return false;
    }

    try {
        std::shared_ptr<skyisle::island::Group> g = convert_terrain_group(terrain_service_->generated_group());
        skyisle::island::PlanetView pv;
        if (climate_service_ != nullptr && climate_service_->is_generated()) {
            pv = to_skyisle_planet_view(climate_service_->slice());
        } else {
            // 安全降级：未挂载 planet_climate 时使用最小物理默认值驱动纯自然水文
            pv.radius_km = 6371.0;
            pv.year_s = 336.0 * 86400.0;
            pv.wind_grid = { -90.0, 180.0, -180.0, 180.0, 2, 2 };
            pv.wind_u.assign(4, 2.0);
            pv.wind_v.assign(4, 0.0);
            pv.cal.seasons = 4;
            pv.cal.months_per_season = 3;
            pv.cal.days_per_month = 28.0;
            pv.cal.days_per_season = 84.0;
            pv.cal.year_days = 336.0;
            pv.cal.offset = 126.0;
            if (g->inp.precip_share.empty()) {
                g->inp.precip_share = { 0.25, 0.25, 0.25, 0.25 };
            }
        }

        skyisle::island::build_hydro(*g, pv, island_cfg_, threads_);
        skyisle::island::finalize_islands(*g);

        if (run_rivernet_ && climate_service_ != nullptr && climate_service_->is_generated()) {
            g->clim = skyisle::island::build_climate(g->inp, pv, island_cfg_);
            g->daily = skyisle::island::daily_curves(g->clim, g->inp);
            g->has_climate = true;
            g->wparams = skyisle::island::season_params(g->clim, island_cfg_);
            const double rim_m = !g->islands.empty() ? g->islands[0].rim_j : g->inp.height_m;
            skyisle::Rng rng = skyisle::island::part_rng(g->inp, "weather:0");
            g->weather = skyisle::island::simulate_year(rng, g->clim, g->daily, g->wparams,
                    g->inp.height_m, island_cfg_, rim_m, g->inp.lapse_c_per_km);
            g->year = 0;
            g->has_weather = true;
            skyisle::island::build_rivernet(*g, island_cfg_);
        }

        group_ = std::move(g);
        uint64_t wet_cells = 0;
        if (group_) {
            for (size_t k = 0; k < group_->river.v.size(); ++k) {
                if (group_->river.v[k] || (!group_->stream.v.empty() && group_->stream.v[k]) ||
                    (!group_->lake.v.empty() && group_->lake.v[k])) {
                    ++wet_cells;
                }
            }
        }
        active_water_elements_ = wet_cells;
        generated_ = true;
        last_step_us_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        set_fold_observation(sim::FoldState::Periodic, sim::FoldStateReason::PeriodicLocked, "native_hydro_rivernet");
        return true;
    } catch (const std::exception &e) {
        r_error = std::string("water_hydrology 原生水文与河网构建失败: ") + e.what();
        return false;
    }
}

void WaterHydrologyService::runtime_step(double dt_s) {
    const auto t0 = std::chrono::steady_clock::now();
    if (!std::isfinite(dt_s) || dt_s < 0.0) {
        return;
    }
    sim_time_s_ += dt_s;
    const double day_s = (climate_view_ != nullptr && climate_view_->day_seconds() > 0.0)
            ? climate_view_->day_seconds()
            : 86400.0;
    if (dt_s > 0.0 && mode_ == SourceMode::NaturalPack) {
        calendar_day_ += dt_s / day_s;
    }
    last_step_us_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    ++fold_revision_;
}

zhouzhu::kernel::WaterPointSample WaterHydrologyService::sample_synthetic(double x_m, double z_m) const {
    zhouzhu::kernel::WaterPointSample out;
    if (has_synthetic_channel_) {
        const auto &ch = synthetic_channel_;
        if (z_m < ch.min_z_m || z_m > ch.max_z_m) {
            return out;
        }
        const double hw = std::max(0.5, ch.channel_half_width_m);
        const double fp = std::max(0.0, ch.floodplain_half_width_m);
        const double d = std::abs(x_m - ch.channel_center_x);
        const double dir_len = std::hypot(ch.flow_dir_x, ch.flow_dir_z);
        const double fx = dir_len > 1e-9 ? ch.flow_dir_x / dir_len : 0.0;
        const double fz = dir_len > 1e-9 ? ch.flow_dir_z / dir_len : 1.0;
        const double surf_y = std::isfinite(ch.water_surface_y_m)
                ? ch.water_surface_y_m
                : (ch.bed_elevation_m + std::max(0.0, ch.water_depth_m));

        if (d <= hw && ch.water_depth_m > 0.0) {
            const double t = d / hw;
            const double profile = std::max(0.0, 1.0 - t * t);
            const double depth = ch.water_depth_m * (0.25 + 0.75 * profile);
            out.has_water = true;
            out.water_surface_y_m = surf_y;
            out.water_depth_m = depth;
            out.flow_speed_mps = std::max(0.0, ch.flow_speed_mps) * (0.4 + 0.6 * profile);
            out.flow_dir_x = fx;
            out.flow_dir_z = fz;
            out.floodplain_risk_01 = 1.0;
            out.available_stream_power_kw = compute_stream_power_kw(ch.discharge_m3s, ch.channel_slope);
            return out;
        }
        if (fp > 0.0 && d <= hw + fp) {
            const double u = (d - hw) / fp;
            out.floodplain_risk_01 = 0.85 * (1.0 - u);
            out.water_surface_y_m = surf_y;
            return out;
        }
        return out;
    }

    if (terrain_view_ != nullptr) {
        const auto ts = terrain_view_->sample(x_m, z_m);
        if (ts.land && ts.water) {
            out.has_water = true;
            out.water_depth_m = 0.8;
            out.water_surface_y_m = ts.raw_elevation_m + out.water_depth_m;
            out.floodplain_risk_01 = 1.0;
        }
    }
    return out;
}

zhouzhu::kernel::WaterPointSample WaterHydrologyService::sample_native(double x_m, double z_m) const {
    zhouzhu::kernel::WaterPointSample out;
    if (!group_ || !group_->has_hydro || group_->H <= 0 || group_->W <= 0) {
        return out;
    }
    const auto &g = *group_;
    const double res_m = g.res_km * 1000.0;
    const double x0_m = 1000.0 * g.origin_x + 0.5 * res_m;
    const double z0_m = -1000.0 * g.origin_y + 0.5 * res_m;
    const int c = static_cast<int>(std::llround((x_m - x0_m) / res_m));
    const int r = static_cast<int>(std::llround((z_m - z0_m) / res_m));
    if (r < 0 || r >= g.H || c < 0 || c >= g.W) {
        return out;
    }
    const size_t k = static_cast<size_t>(r) * static_cast<size_t>(g.W) + static_cast<size_t>(c);
    if (g.island_id.v[k] < 0) {
        return out;
    }

    const bool is_lake = (!g.lake.v.empty() && g.lake.v[k] != 0);
    const bool is_river = (!g.river.v.empty() && g.river.v[k] != 0);
    const bool is_stream = (!g.stream.v.empty() && g.stream.v[k] != 0);
    const bool is_fp = (!g.floodplain.v.empty() && g.floodplain.v[k] != 0);
    const double h = std::isfinite(g.height.v[k]) ? g.height.v[k] : 0.0;
    const double w_m = (!g.width_m.v.empty() && std::isfinite(g.width_m.v[k])) ? std::max(0.0, g.width_m.v[k]) : 0.0;
    const double d_m = (!g.depth_m.v.empty() && std::isfinite(g.depth_m.v[k])) ? std::max(0.0, g.depth_m.v[k]) : 0.0;
    const double slope = (!g.chan_slope.v.empty() && std::isfinite(g.chan_slope.v[k]))
            ? g.chan_slope.v[k]
            : ((!g.slope.v.empty() && std::isfinite(g.slope.v[k])) ? std::tan(g.slope.v[k] * (3.141592653589793 / 180.0)) : 0.004);

    if (is_lake) {
        out.has_water = true;
        out.water_depth_m = std::max(0.6, d_m);
        out.water_surface_y_m = h;
        out.floodplain_risk_01 = 0.95;
        return out;
    }

    if (is_river || is_stream) {
        out.has_water = true;
        out.water_depth_m = (d_m > 0.0) ? d_m : (is_river ? 0.8 : 0.35);
        out.water_surface_y_m = h;
        out.floodplain_risk_01 = 1.0;

        if (!g.recv_i.v.empty() && !g.recv_j.v.empty()) {
            const int ni = g.recv_i.v[k];
            const int nj = g.recv_j.v[k];
            if (ni >= 0 && nj >= 0) {
                const double dx = static_cast<double>(nj - c);
                const double dz = static_cast<double>(ni - r);
                const double len = std::hypot(dx, dz);
                if (len > 1e-9) {
                    out.flow_dir_x = dx / len;
                    out.flow_dir_z = dz / len;
                }
            }
        }
        out.flow_speed_mps = compute_manning_speed_mps(out.water_depth_m, slope);
        const double eff_w = (w_m > 0.0) ? w_m : (is_river ? 6.0 : 2.5);
        double q_m3s = out.flow_speed_mps * eff_w * out.water_depth_m * 0.65;
        if (!g.runoff_acc.v.empty() && g.year_s > 0.0 && g.runoff_acc.v[k] > 0.0) {
            const double q_mean = g.runoff_acc.v[k] * 1000.0 / g.year_s; // mm*km2 = 1000 m^3
            q_m3s = std::max(q_m3s, q_mean);
        }
        out.available_stream_power_kw = compute_stream_power_kw(q_m3s, slope);
        return out;
    }

    if (is_fp) {
        out.floodplain_risk_01 = 0.70;
        out.water_surface_y_m = h;
    }
    return out;
}

zhouzhu::kernel::WaterPointSample WaterHydrologyService::sample_pack(double x_m, double z_m) const {
    zhouzhu::kernel::WaterPointSample out;
    if (pack_grid_ == nullptr || pack_grid_->empty() || pack_terrain_ == nullptr || !pack_terrain_->valid()) {
        return out;
    }

    // 1. 优先查询精细源河网 WorldRivers（rivers.tsv）
    if (pack_terrain_->has_rivers()) {
        const WorldRivers &rivers = pack_terrain_->get_rivers();
        RiverHit hit;
        if (rivers.nearest(x_m, z_m, rivers.max_reach(), hit) && hit.stem >= 0 && hit.segment >= 0) {
            const RiverStage st = rivers.stage(hit.at, calendar_day_);
            const double half_w = std::max(hit.at.half(), st.half_width);
            const double core_w = std::max(half_w + 2.0, hit.at.core(hit.side));
            if (st.wet && hit.distance <= half_w) {
                out.has_water = true;
                out.water_depth_m = std::max(0.05, st.depth);
                out.water_surface_y_m = st.level;
                out.floodplain_risk_01 = 1.0;

                const auto &stem = rivers.get_stems()[static_cast<size_t>(hit.stem)];
                const auto &va = stem.v[static_cast<size_t>(hit.segment)];
                const auto &vb = stem.v[static_cast<size_t>(hit.segment + 1)];
                const double dx = vb.x - va.x;
                const double dz = vb.z - va.z;
                const double len = std::hypot(dx, dz);
                if (len > 1e-9) {
                    out.flow_dir_x = dx / len;
                    out.flow_dir_z = dz / len;
                }
                const double slope = (len > 1e-6) ? std::max(0.0005, (va.surface - vb.surface) / len) : 0.003;
                out.flow_speed_mps = compute_manning_speed_mps(out.water_depth_m, slope);
                const double q_m3s = (hit.at.q_mean > 0.0)
                        ? hit.at.q_mean * std::max(0.1, st.flow)
                        : (out.flow_speed_mps * std::max(1.5, 2.0 * st.half_width) * out.water_depth_m * 0.65);
                out.available_stream_power_kw = compute_stream_power_kw(q_m3s, slope);
                return out;
            }
            if (hit.distance <= core_w) {
                const double u = std::clamp((hit.distance - half_w) / std::max(1.0, core_w - half_w), 0.0, 1.0);
                out.floodplain_risk_01 = 0.85 * (1.0 - u);
                out.water_surface_y_m = st.wet ? st.level : hit.at.surface;
            }
        }
    }

    // 2. 查询湖塘表 WorldLakes（lakes.tsv）
    if (pack_lakes_ != nullptr && !pack_lakes_->empty()) {
        const double cell_pad = pack_lakes_->cell_m;
        for (const WorldLake &lk : pack_lakes_->lakes) {
            if (!lk.drawn()) {
                continue;
            }
            if (x_m < lk.min_x - cell_pad || x_m > lk.max_x + cell_pad ||
                z_m < lk.min_z - cell_pad || z_m > lk.max_z + cell_pad) {
                continue;
            }
            bool inside_cell = false;
            for (size_t i = 0; i < lk.cell_x.size(); ++i) {
                if (std::abs(x_m - lk.cell_x[i]) <= 0.6 * cell_pad &&
                    std::abs(z_m - lk.cell_z[i]) <= 0.6 * cell_pad) {
                    inside_cell = true;
                    break;
                }
            }
            if (!inside_cell) {
                continue;
            }
            const TerrainSample ts = pack_terrain_->sample_raw(x_m, z_m, false);
            if (ts.land && std::isfinite(ts.top) && lk.level_z > ts.top) {
                out.has_water = true;
                out.water_surface_y_m = lk.level_z;
                out.water_depth_m = lk.level_z - ts.top;
                out.floodplain_risk_01 = 0.95;
                out.flow_speed_mps = 0.0;
                out.available_stream_power_kw = 0.0;
                return out;
            }
        }
    }

    // 3. 兜底查询 WorldGrid 栅格河湖标记（兼容无 WorldRivers 的简化包）
    const size_t k = pack_grid_->nearest_cell(x_m, z_m);
    const int r = static_cast<int>(k / static_cast<size_t>(pack_grid_->cols));
    const int c = static_cast<int>(k % static_cast<size_t>(pack_grid_->cols));
    if (k < pack_grid_->height.size() && pack_grid_->shore[k] >= 0.0f) {
        const uint8_t lc = pack_grid_->landcover[k];
        const bool is_river_cell = (!pack_grid_->river_width.empty() && pack_grid_->river_width[k] > 0.0f) ||
                (!pack_grid_->stream.empty() && pack_grid_->stream[k] != 0) || (lc == 10);
        const bool is_lake_cell = (lc == 11);
        if (is_river_cell || is_lake_cell) {
            const double bed_y = static_cast<double>(pack_grid_->height[k]);
            const double d_m = (!pack_grid_->river_depth.empty() && pack_grid_->river_depth[k] > 0.0f)
                    ? static_cast<double>(pack_grid_->river_depth[k])
                    : (is_lake_cell ? 1.2 : 0.6);
            out.has_water = true;
            out.water_depth_m = d_m;
            out.water_surface_y_m = bed_y + (is_lake_cell ? 0.0 : d_m);
            out.floodplain_risk_01 = 0.95;
            if (is_river_cell && !pack_grid_->flow.empty()) {
                const uint8_t fcode = pack_grid_->flow[k];
                const int dir_idx = int(fcode & 0x0Fu) - 1;
                if (dir_idx >= 0 && dir_idx < 8) {
                    const double dr = static_cast<double>(WorldGrid::FLOW_OFFSETS[dir_idx][0]);
                    const double dc = static_cast<double>(WorldGrid::FLOW_OFFSETS[dir_idx][1]);
                    const double len = std::hypot(dr, dc);
                    if (len > 1e-9) {
                        out.flow_dir_x = dc / len;
                        out.flow_dir_z = dr / len;
                    }
                    const int nr = r + WorldGrid::FLOW_OFFSETS[dir_idx][0];
                    const int nc = c + WorldGrid::FLOW_OFFSETS[dir_idx][1];
                    double slope = 0.004;
                    if (nr >= 0 && nr < pack_grid_->rows && nc >= 0 && nc < pack_grid_->cols) {
                        const double nh = pack_grid_->height[pack_grid_->index(nr, nc)];
                        slope = std::max(0.0005, (bed_y - nh) / (len * pack_grid_->res));
                    }
                    out.flow_speed_mps = compute_manning_speed_mps(d_m, slope);
                    const double w_m = (!pack_grid_->river_width.empty() && pack_grid_->river_width[k] > 0.0f)
                            ? static_cast<double>(pack_grid_->river_width[k])
                            : 4.0;
                    out.available_stream_power_kw = compute_stream_power_kw(out.flow_speed_mps * w_m * d_m * 0.65, slope);
                }
            }
        }
    }
    return out;
}

zhouzhu::kernel::WaterPointSample WaterHydrologyService::sample_water(double x_m, double z_m) const {
    switch (mode_) {
    case SourceMode::Synthetic:
        return sample_synthetic(x_m, z_m);
    case SourceMode::NativeGenesis:
        return sample_native(x_m, z_m);
    case SourceMode::NaturalPack:
        return sample_pack(x_m, z_m);
    }
    return {};
}

bool WaterHydrologyService::find_nearest_synthetic(double x_m, double z_m, double radius_m,
                                                   zhouzhu::kernel::NearestChannelHit &r_out) const {
    r_out = {};
    if (!has_synthetic_channel_ || radius_m < 0.0) {
        return false;
    }
    const auto &ch = synthetic_channel_;
    const double cz = std::clamp(z_m, ch.min_z_m, ch.max_z_m);
    const double dist = std::hypot(x_m - ch.channel_center_x, z_m - cz);
    if (dist > radius_m + std::max(0.0, ch.channel_half_width_m)) {
        return false;
    }
    const double surf_y = std::isfinite(ch.water_surface_y_m)
            ? ch.water_surface_y_m
            : (ch.bed_elevation_m + std::max(0.0, ch.water_depth_m));
    r_out.found = true;
    r_out.channel_x_m = ch.channel_center_x;
    r_out.channel_z_m = cz;
    r_out.distance_m = dist;
    r_out.water_surface_y_m = surf_y;
    r_out.water_depth_m = std::max(0.0, ch.water_depth_m);
    r_out.width_m = 2.0 * std::max(0.5, ch.channel_half_width_m);
    r_out.flow_speed_mps = std::max(0.0, ch.flow_speed_mps);
    r_out.available_stream_power_kw = compute_stream_power_kw(ch.discharge_m3s, ch.channel_slope);
    r_out.is_lake = false;
    return true;
}

bool WaterHydrologyService::find_nearest_native(double x_m, double z_m, double radius_m,
                                                zhouzhu::kernel::NearestChannelHit &r_out) const {
    r_out = {};
    if (!group_ || !group_->has_hydro || radius_m < 0.0) {
        return false;
    }
    const auto &g = *group_;
    const double res_m = g.res_km * 1000.0;
    const double x0_m = 1000.0 * g.origin_x + 0.5 * res_m;
    const double z0_m = -1000.0 * g.origin_y + 0.5 * res_m;
    const int cr = static_cast<int>(std::llround((z_m - z0_m) / res_m));
    const int cc = static_cast<int>(std::llround((x_m - x0_m) / res_m));
    const int span = std::max(1, static_cast<int>(std::ceil(radius_m / res_m)));
    const int r0 = std::max(0, cr - span);
    const int r1 = std::min(g.H - 1, cr + span);
    const int c0 = std::max(0, cc - span);
    const int c1 = std::min(g.W - 1, cc + span);

    double best_d = std::numeric_limits<double>::infinity();
    for (int r = r0; r <= r1; ++r) {
        for (int c = c0; c <= c1; ++c) {
            const size_t k = static_cast<size_t>(r) * static_cast<size_t>(g.W) + static_cast<size_t>(c);
            if (g.island_id.v[k] < 0) continue;
            const bool is_lake = (!g.lake.v.empty() && g.lake.v[k] != 0);
            const bool is_river = (!g.river.v.empty() && g.river.v[k] != 0);
            const bool is_stream = (!g.stream.v.empty() && g.stream.v[k] != 0);
            if (!is_lake && !is_river && !is_stream) continue;
            const double px = x0_m + c * res_m;
            const double pz = z0_m + r * res_m;
            const double d = std::hypot(px - x_m, pz - z_m);
            if (d <= radius_m && d < best_d) {
                best_d = d;
                const auto ws = sample_native(px, pz);
                r_out.found = true;
                r_out.channel_x_m = px;
                r_out.channel_z_m = pz;
                r_out.distance_m = d;
                r_out.water_surface_y_m = ws.water_surface_y_m;
                r_out.water_depth_m = ws.water_depth_m;
                r_out.width_m = (!g.width_m.v.empty() && g.width_m.v[k] > 0.0) ? g.width_m.v[k] : (is_river ? 6.0 : 2.5);
                r_out.flow_speed_mps = ws.flow_speed_mps;
                r_out.available_stream_power_kw = ws.available_stream_power_kw;
                r_out.is_lake = is_lake && !is_river && !is_stream;
            }
        }
    }
    return r_out.found;
}

bool WaterHydrologyService::find_nearest_pack(double x_m, double z_m, double radius_m,
                                              zhouzhu::kernel::NearestChannelHit &r_out) const {
    r_out = {};
    if (pack_grid_ == nullptr || pack_grid_->empty() || pack_terrain_ == nullptr || !pack_terrain_->valid() || radius_m < 0.0) {
        return false;
    }

    double best_d = std::numeric_limits<double>::infinity();
    if (pack_terrain_->has_rivers()) {
        const WorldRivers &rivers = pack_terrain_->get_rivers();
        RiverHit hit;
        if (rivers.nearest(x_m, z_m, std::min(radius_m, rivers.max_reach()), hit) && hit.stem >= 0 && hit.segment >= 0) {
            const RiverStage st = rivers.stage(hit.at, calendar_day_);
            const auto &stem = rivers.get_stems()[static_cast<size_t>(hit.stem)];
            const auto &va = stem.v[static_cast<size_t>(hit.segment)];
            const auto &vb = stem.v[static_cast<size_t>(hit.segment + 1)];
            const double len = std::hypot(vb.x - va.x, vb.z - va.z);
            const double slope = (len > 1e-6) ? std::max(0.0005, (va.surface - vb.surface) / len) : 0.003;
            const double depth = st.wet ? std::max(0.05, st.depth) : std::max(0.1, hit.at.depth);
            const double speed = compute_manning_speed_mps(depth, slope);
            const double q_m3s = (hit.at.q_mean > 0.0)
                    ? hit.at.q_mean * std::max(0.1, st.wet ? st.flow : 0.2)
                    : (speed * std::max(1.5, hit.at.width) * depth * 0.65);
            best_d = hit.distance;
            r_out.found = true;
            r_out.channel_x_m = hit.at.x;
            r_out.channel_z_m = hit.at.z;
            r_out.distance_m = hit.distance;
            r_out.water_surface_y_m = st.wet ? st.level : hit.at.surface;
            r_out.water_depth_m = st.wet ? st.depth : 0.0;
            r_out.width_m = hit.at.width;
            r_out.flow_speed_mps = st.wet ? speed : 0.0;
            r_out.available_stream_power_kw = st.wet ? compute_stream_power_kw(q_m3s, slope) : 0.0;
            r_out.is_lake = false;
        }
    }

    if (pack_lakes_ != nullptr && !pack_lakes_->empty()) {
        for (const WorldLake &lk : pack_lakes_->lakes) {
            if (!lk.drawn()) continue;
            const double dx_box = std::max({ 0.0, lk.min_x - x_m, x_m - lk.max_x });
            const double dz_box = std::max({ 0.0, lk.min_z - z_m, z_m - lk.max_z });
            if (std::hypot(dx_box, dz_box) > radius_m || std::hypot(dx_box, dz_box) >= best_d) continue;
            for (size_t i = 0; i < lk.cell_x.size(); ++i) {
                const double d = std::hypot(lk.cell_x[i] - x_m, lk.cell_z[i] - z_m);
                if (d <= radius_m && d < best_d) {
                    best_d = d;
                    r_out.found = true;
                    r_out.channel_x_m = lk.cell_x[i];
                    r_out.channel_z_m = lk.cell_z[i];
                    r_out.distance_m = d;
                    r_out.water_surface_y_m = lk.level_z;
                    r_out.water_depth_m = std::max(0.0, lk.level_z - lk.cell_h[i]);
                    r_out.width_m = pack_lakes_->cell_m;
                    r_out.flow_speed_mps = 0.0;
                    r_out.available_stream_power_kw = 0.0;
                    r_out.is_lake = true;
                }
            }
        }
    }

    return r_out.found;
}

bool WaterHydrologyService::find_nearest_channel(double x_m, double z_m, double radius_m,
                                                 zhouzhu::kernel::NearestChannelHit &r_out) const {
    switch (mode_) {
    case SourceMode::Synthetic:
        return find_nearest_synthetic(x_m, z_m, radius_m, r_out);
    case SourceMode::NativeGenesis:
        return find_nearest_native(x_m, z_m, radius_m, r_out);
    case SourceMode::NaturalPack:
        return find_nearest_pack(x_m, z_m, radius_m, r_out);
    }
    r_out = {};
    return false;
}

std::string WaterHydrologyService::view_name() const {
    switch (mode_) {
    case SourceMode::Synthetic:
        return has_synthetic_channel_ ? "WaterHydrologyService(SyntheticChannel)" : "WaterHydrologyService(Synthetic)";
    case SourceMode::NativeGenesis:
        return "WaterHydrologyService(NativeGenesis)";
    case SourceMode::NaturalPack:
        return "WaterHydrologyService(NaturalPack)";
    }
    return "WaterHydrologyService";
}

} // namespace zhouzhu::services::water
