#include "human/building_settlement_service.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <sstream>

namespace human::service {

// ---------------- SurfaceViewTerrainProbe ----------------

SurfaceViewTerrainProbe::SurfaceViewTerrainProbe(
        const zhouzhu::kernel::ITerrainSurfaceView &p_base_view,
        const surface::HumanSurface *p_surface,
        bool p_apply_grading,
        double p_grad_eps_m,
        const zhouzhu::kernel::IWaterSurfaceView *p_water_view) :
        base_view_(&p_base_view),
        water_view_(p_water_view),
        surface_(p_surface),
        overlay_snap_(p_surface ? p_surface->snapshot() : nullptr),
        apply_grading_(p_apply_grading),
        grad_eps_m_(std::max(0.25, p_grad_eps_m)) {}

double SurfaceViewTerrainProbe::sample_ground_y(
        const zhouzhu::kernel::ITerrainSurfaceView &p_base_view,
        const surface::HumanSurface *p_surface,
        double p_x, double p_z, bool p_apply_grading) {
    const zhouzhu::kernel::TerrainSurfaceSample s = p_base_view.sample(p_x, p_z);
    if (!s.land) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    if (!p_apply_grading) {
        return std::isfinite(s.raw_elevation_m) ? s.raw_elevation_m : std::numeric_limits<double>::quiet_NaN();
    }
    double y = std::isfinite(s.effective_elevation_m) ? s.effective_elevation_m : s.raw_elevation_m;
    if (p_surface != nullptr) {
        const auto snap = p_surface->snapshot();
        if (snap && snap->active_near(p_x, p_z, 0.0)) {
            // 若 HumanSurface 已有 PlatformGrading 修正，直接以 raw_elevation_m 为基底叠加一次，避免与已叠层底片重复混算
            const double base_y = std::isfinite(s.raw_elevation_m) ? s.raw_elevation_m : y;
            y = snap->shape_height(p_x, p_z, base_y, 0.0f);
        }
    }
    return std::isfinite(y) ? y : std::numeric_limits<double>::quiet_NaN();
}

building::TerrainHeightFn SurfaceViewTerrainProbe::make_height_fn(
        const zhouzhu::kernel::ITerrainSurfaceView &p_base_view,
        const surface::HumanSurface *p_surface,
        bool p_apply_grading) {
    return [&p_base_view, p_surface, p_apply_grading](double p_x, double p_z) -> double {
        return sample_ground_y(p_base_view, p_surface, p_x, p_z, p_apply_grading);
    };
}

cluster::NaturalSiteSample SurfaceViewTerrainProbe::sample(double p_x, double p_z) const {
    cluster::NaturalSiteSample out;
    if (base_view_ == nullptr) {
        return out;
    }
    const zhouzhu::kernel::TerrainSurfaceSample s = base_view_->sample(p_x, p_z);
    if (!s.land) {
        return out;
    }

    const bool has_overlay_here = apply_grading_ && overlay_snap_ && overlay_snap_->active_near(p_x, p_z, grad_eps_m_ + 0.5);
    double h = apply_grading_ ? s.effective_elevation_m : s.raw_elevation_m;
    if (apply_grading_ && overlay_snap_ && overlay_snap_->active_near(p_x, p_z, 0.0)) {
        const double base_y = std::isfinite(s.raw_elevation_m) ? s.raw_elevation_m : h;
        h = overlay_snap_->shape_height(p_x, p_z, base_y, 0.0f);
    }
    if (!std::isfinite(h)) {
        return out;
    }

    out.land = true;
    out.water = s.water;
    out.height_m = h;
    out.shore_dist_m = s.shore_dist_m;
    out.water_depth_m = s.water ? 0.8 : 0.0;
    out.water_surface_y_m = s.water ? (h + 0.8) : std::numeric_limits<double>::quiet_NaN();
    if (water_view_ != nullptr) {
        const zhouzhu::kernel::WaterPointSample ws = water_view_->sample_water(p_x, p_z);
        out.floodplain_risk_01 = std::clamp(ws.floodplain_risk_01, 0.0, 1.0);
        out.available_stream_power_kw = std::max(0.0, ws.available_stream_power_kw);
        if (ws.has_water) {
            out.water = true;
            out.water_depth_m = std::max(0.0, ws.water_depth_m);
            out.water_surface_y_m = std::isfinite(ws.water_surface_y_m)
                    ? ws.water_surface_y_m
                    : (h + out.water_depth_m);
        } else if (std::isfinite(ws.water_surface_y_m) && ws.floodplain_risk_01 > 0.0) {
            out.water_surface_y_m = ws.water_surface_y_m;
        }
    }
    out.dominant_cover = 6; // 默认草坡（当上游生态服务未挂载时）

    if (has_overlay_here) {
        auto samp_eff = [&](double nx, double nz, bool &ok) -> double {
            const zhouzhu::kernel::TerrainSurfaceSample ns = base_view_->sample(nx, nz);
            if (!ns.land) {
                ok = false;
                return h;
            }
            double ny = std::isfinite(ns.raw_elevation_m) ? ns.raw_elevation_m : ns.effective_elevation_m;
            if (overlay_snap_->active_near(nx, nz, 0.0)) {
                ny = overlay_snap_->shape_height(nx, nz, ny, 0.0f);
            } else {
                ny = ns.effective_elevation_m;
            }
            if (!std::isfinite(ny)) {
                ok = false;
                return h;
            }
            ok = true;
            return ny;
        };
        bool ok_px = false, ok_mx = false, ok_pz = false, ok_mz = false;
        const double hx1 = samp_eff(p_x + grad_eps_m_, p_z, ok_px);
        const double hx0 = samp_eff(p_x - grad_eps_m_, p_z, ok_mx);
        const double hz1 = samp_eff(p_x, p_z + grad_eps_m_, ok_pz);
        const double hz0 = samp_eff(p_x, p_z - grad_eps_m_, ok_mz);
        const double dx_span = (ok_px ? grad_eps_m_ : 0.0) + (ok_mx ? grad_eps_m_ : 0.0);
        const double dz_span = (ok_pz ? grad_eps_m_ : 0.0) + (ok_mz ? grad_eps_m_ : 0.0);
        out.grad_x = dx_span > 0.0 ? (hx1 - hx0) / dx_span : 0.0;
        out.grad_z = dz_span > 0.0 ? (hz1 - hz0) / dz_span : 0.0;
        out.slope = std::hypot(out.grad_x, out.grad_z);
    } else {
        out.grad_x = s.grad_x;
        out.grad_z = s.grad_z;
        out.slope = s.slope();
    }
    return out;
}

// ---------------- BuildingSettlementService::AggregateFoldProvider ----------------

sim::ProviderFoldSnapshot BuildingSettlementService::AggregateFoldProvider::collect_fold_snapshot() const {
    sim::ProviderFoldSnapshot agg;
    agg.provider_id = provider_id();
    agg.system = system_name();
    agg.revision = owner_.buildings_.revision() + owner_.surface_.revision();

    for (const auto &kv : owner_.economies_) {
        const sim::ProviderFoldSnapshot sub = kv.second.collect_fold_snapshot();
        agg.revision += sub.revision;
        for (const sim::FoldUnitRecord &u : sub.units) {
            agg.units.push_back(u);
        }
    }
    if (agg.units.empty()) {
        sim::FoldUnitRecord u;
        u.scope_path = "/human/settlement/surface";
        u.system = system_name();
        u.representation = "empty_service";
        u.fold_layer = sim::FoldLayer::Exact;
        u.fold_state = owner_.surface_.fold_state();
        u.state_reason = sim::FoldStateReason::IdleZeroFlux;
        u.active_elements = owner_.surface_.mark_count();
        agg.units.push_back(std::move(u));
    }
    return agg;
}

// ---------------- BuildingSettlementService ----------------

BuildingSettlementService::BuildingSettlementService() :
        fold_provider_(std::make_unique<AggregateFoldProvider>(*this)) {
    sync_overlay_view();
}

zhouzhu::kernel::ModuleDescriptor BuildingSettlementService::descriptor() const {
    return zhouzhu::kernel::make_building_settlement_descriptor();
}

const void *BuildingSettlementService::export_view(const std::string &p_contract_name) const {
    if (p_contract_name == zhouzhu::kernel::CONTRACT_SETTLEMENT_OVERLAY) {
        return static_cast<const zhouzhu::kernel::ISettlementOverlayProvider *>(&overlay_view_);
    }
    return nullptr;
}

void BuildingSettlementService::bind_context(const zhouzhu::kernel::KernelContext &p_ctx) {
    terrain_view_ = p_ctx.view_as<zhouzhu::kernel::ITerrainSurfaceView>(
            zhouzhu::kernel::MOD_TERRAIN_GEOLOGY, zhouzhu::kernel::CONTRACT_TERRAIN_SURFACE);
    if (terrain_view_ == nullptr) {
        terrain_view_ = p_ctx.view_as<zhouzhu::kernel::ITerrainSurfaceView>(
                zhouzhu::kernel::CONTRACT_TERRAIN_SURFACE);
    }
    water_connected_ = p_ctx.has_module(zhouzhu::kernel::MOD_WATER_HYDROLOGY);
    water_view_ = p_ctx.view_as<zhouzhu::kernel::IWaterSurfaceView>(
            zhouzhu::kernel::MOD_WATER_HYDROLOGY, zhouzhu::kernel::CONTRACT_WATER_SURFACE);
    if (water_view_ == nullptr) {
        water_view_ = p_ctx.view_as<zhouzhu::kernel::IWaterSurfaceView>(
                zhouzhu::kernel::CONTRACT_WATER_SURFACE);
    }
    ecology_connected_ = p_ctx.has_module(zhouzhu::kernel::MOD_ECOLOGY_RESOURCES);
    ecology_view_ = p_ctx.view_as<zhouzhu::kernel::IEcologyResourceView>(
            zhouzhu::kernel::MOD_ECOLOGY_RESOURCES, zhouzhu::kernel::CONTRACT_ECOLOGY_RESOURCE);
    if (ecology_view_ == nullptr) {
        ecology_view_ = p_ctx.view_as<zhouzhu::kernel::IEcologyResourceView>(
                zhouzhu::kernel::CONTRACT_ECOLOGY_RESOURCE);
    }
    climate_connected_ = p_ctx.has_module(zhouzhu::kernel::MOD_PLANET_CLIMATE);
    climate_view_ = p_ctx.view_as<zhouzhu::kernel::IClimateForcingView>(
            zhouzhu::kernel::MOD_PLANET_CLIMATE, zhouzhu::kernel::CONTRACT_CLIMATE_FORCING);
    if (climate_view_ == nullptr) {
        climate_view_ = p_ctx.view_as<zhouzhu::kernel::IClimateForcingView>(
                zhouzhu::kernel::CONTRACT_CLIMATE_FORCING);
    }
    if (climate_view_ != nullptr && climate_view_->day_seconds() > 0.0) {
        day_seconds_ = climate_view_->day_seconds();
    }
    sync_overlay_view();
}

void BuildingSettlementService::set_genesis_config(SettlementGenesisConfig p_cfg) {
    config_ = std::move(p_cfg);
}

double BuildingSettlementService::available_water_power_at(double x_m, double z_m, double search_radius_m) const {
    if (water_view_ == nullptr) {
        return 0.0;
    }
    const zhouzhu::kernel::WaterPointSample ws = water_view_->sample_water(x_m, z_m);
    if (ws.available_stream_power_kw > 0.0) {
        return ws.available_stream_power_kw;
    }
    if (search_radius_m > 0.0) {
        zhouzhu::kernel::NearestChannelHit hit;
        if (water_view_->find_nearest_channel(x_m, z_m, search_radius_m, hit)) {
            return std::max(0.0, hit.available_stream_power_kw);
        }
    }
    return 0.0;
}

SurfaceViewTerrainProbe BuildingSettlementService::make_terrain_probe(bool p_apply_grading) const {
    if (terrain_view_ == nullptr) {
        static const zhouzhu::kernel::SyntheticTerrainSurface empty_flat =
                zhouzhu::kernel::SyntheticTerrainSurface::make_flat(0.0, 0.0);
        return SurfaceViewTerrainProbe(empty_flat, &surface_, p_apply_grading, 1.0, water_view_);
    }
    return SurfaceViewTerrainProbe(*terrain_view_, &surface_, p_apply_grading, 1.0, water_view_);
}

building::TerrainHeightFn BuildingSettlementService::make_terrain_height_fn(bool p_apply_grading) const {
    if (terrain_view_ == nullptr) {
        return {};
    }
    return SurfaceViewTerrainProbe::make_height_fn(*terrain_view_, &surface_, p_apply_grading);
}

void BuildingSettlementService::sync_overlay_view() {
    overlay_view_.surface = &surface_;
    overlay_view_.buildings = &buildings_;
    overlay_view_.surface_overlay = surface_.snapshot();
    overlay_view_.surface_revision = surface_.revision();
    overlay_view_.building_revision = buildings_.revision();
    overlay_view_.settlement_count = grown_clusters_.size();
}

void BuildingSettlementService::clear_world_data() {
    surface_.apply(surface::SurfaceCommand::clear_all());
    buildings_.apply(building::BuildingCommand::clear_all(), true);
    world_sim_.clear();
    economies_.clear();
    grown_clusters_.clear();
    candidates_.clear();
    sim_time_s_ = 0.0;
    sync_overlay_view();
}

bool BuildingSettlementService::genesis_step(std::string &r_error) {
    r_error.clear();
    if (terrain_view_ == nullptr) {
        r_error = "building_settlement 缺少必须硬依赖 ITerrainSurfaceView";
        return false;
    }

    if (config_.natural_grid != nullptr && config_.natural_terrain != nullptr) {
        return apply_recipe(config_.recipe_id, config_.seed, config_.history_days, r_error);
    }

    double bmin_x = 0.0, bmin_z = 0.0, bmax_x = 0.0, bmax_z = 0.0;
    if (!config_.spawn_default_on_synthetic && terrain_view_->query_bounds(bmin_x, bmin_z, bmax_x, bmax_z)) {
        return apply_recipe(config_.recipe_id, config_.seed, config_.history_days, r_error);
    }

    if (config_.spawn_default_on_synthetic) {
        clear_world_data();
        const cluster::GrownClusterResult grown = spawn_custom_cluster(config_.synthetic_spec, true);
        if (!grown.ok) {
            r_error = "在人造地形底片上生长默认测试聚落失败";
            return false;
        }
    }
    sync_overlay_view();
    return true;
}

bool BuildingSettlementService::apply_recipe(const std::string &p_recipe_id, uint64_t p_seed,
        double p_history_days, std::string &r_error) {
    r_error.clear();
    if (terrain_view_ == nullptr) {
        r_error = "尚未绑定地形底片 ITerrainSurfaceView";
        return false;
    }
    const genesis::GenesisRecipe *recipe = genesis::find_builtin_recipe(p_recipe_id);
    if (recipe == nullptr) {
        r_error = "未知创世配方 ID: " + p_recipe_id;
        return false;
    }

    config_.recipe_id = p_recipe_id;
    config_.seed = p_seed;
    config_.history_days = std::max(0.0, p_history_days);

    clear_world_data();

    double bmin_x = 0.0, bmin_z = 0.0, bmax_x = 0.0, bmax_z = 0.0;
    const bool has_view_bounds = terrain_view_->query_bounds(bmin_x, bmin_z, bmax_x, bmax_z);

    if ((config_.natural_grid == nullptr || config_.natural_terrain == nullptr) && !has_view_bounds) {
        // 人造试块下切换配方：按配方特征在 (0, 0) 附近直接生成一座代表聚落
        if (!recipe->inhabited) {
            sync_overlay_view();
            return true;
        }
        cluster::ClusterDemandSpec spec;
        spec.cluster_id = 1;
        spec.seed = p_seed;
        spec.anchor_x = 0.0;
        spec.anchor_z = 0.0;
        spec.circulation_tier = recipe->circulation_tier;
        spec.earthwork_policy = recipe->earthwork_policy;
        spec.condition = cluster::ClusterCondition::Intact;
        const int hh = std::max(2, std::min(4, recipe->min_households));
        for (int h = 0; h < hh; ++h) {
            cluster::CompoundDemand cd;
            cd.household_id = static_cast<uint32_t>(h + 1);
            cd.indoor_rooms = (h == 0) ? 3 : 2;
            cd.want_porch = true;
            cd.want_courtyard = recipe->prefer_courtyard && (h % 2 == 0);
            cd.allow_split_level = true;
            cd.material = recipe->primary_material;
            cd.facilities.push_back({ "hearth", 16.0, "firewood", 8.0, 0.0 });
            cd.facilities.push_back({ "wooden_chest", 80.0, "millet", recipe->initial_food_per_household, 0.06 });
            spec.compounds.push_back(std::move(cd));
        }
        spec.standalone_facilities.push_back({
            recipe->primary_industry_facility.empty() ? "granary_silo" : recipe->primary_industry_facility,
            recipe->cultivated_plots > 0, 2, 2, 240.0,
            recipe->export_commodity.empty() ? "millet" : recipe->export_commodity,
            hh * recipe->initial_food_per_household,
            recipe->primary_material
        });
        const cluster::GrownClusterResult res = spawn_custom_cluster(spec, true);
        if (!res.ok) {
            r_error = "人造试块按配方生长聚落失败";
            return false;
        }
        sync_overlay_view();
        return true;
    }

    auto apply_ecology_to_candidates = [&](std::vector<genesis::NaturalCandidateFeatures> &r_cands) {
        if (ecology_view_ == nullptr) {
            return;
        }
        std::vector<std::pair<double, double>> spring_pts;
        for (const auto &d : ecology_view_->deposits()) {
            if (d.kind == "spring" || d.kind == "hotspring") {
                spring_pts.emplace_back(d.x_m, d.z_m);
            }
        }
        for (auto &f : r_cands) {
            const zhouzhu::kernel::EcologyPointSample es = ecology_view_->sample_ecology(f.x, f.z);
            if (es.valid) {
                f.forest_timber_score = std::clamp(es.forest_01, 0.0, 1.0);
                const double mineral = std::max({
                    es.ore_01,
                    es.stone_01 * 0.85,
                    es.clay_01 * 0.75,
                    es.sulfur_01 * 0.90,
                });
                f.mineral_ore_score = std::clamp(mineral * 1.25, 0.0, 1.0);
            }
            for (const auto &sp : spring_pts) {
                if (std::hypot(sp.first - f.x, sp.second - f.z) <= 180.0) {
                    f.freshwater_flood_safe = std::max(f.freshwater_flood_safe, 0.82);
                    break;
                }
            }
        }
    };

    auto apply_water_to_candidates = [&](std::vector<genesis::NaturalCandidateFeatures> &r_cands) {
        if (water_view_ == nullptr) {
            return;
        }
        for (auto &f : r_cands) {
            const zhouzhu::kernel::WaterPointSample ws = water_view_->sample_water(f.x, f.z);
            zhouzhu::kernel::NearestChannelHit hit;
            const bool near_ch = water_view_->find_nearest_channel(f.x, f.z, 260.0, hit);
            if (near_ch) {
                const double prox = std::clamp(1.0 - hit.distance_m / 260.0, 0.0, 1.0);
                // 靠近淡水河道但位于行洪风险较低的高河阶得分最高；直接落入河心或重漫滩则压低
                const double flood_penalty = std::clamp(ws.floodplain_risk_01, 0.0, 1.0);
                const double safe_score = prox * (1.0 - 0.75 * flood_penalty);
                f.freshwater_flood_safe = std::clamp(std::max(f.freshwater_flood_safe * (1.0 - 0.6 * flood_penalty), safe_score), 0.0, 1.0);
            } else if (ws.floodplain_risk_01 > 0.0) {
                f.freshwater_flood_safe *= std::clamp(1.0 - 0.75 * ws.floodplain_risk_01, 0.0, 1.0);
            }
        }
    };

    if (config_.natural_grid != nullptr && config_.natural_terrain != nullptr) {
        candidates_ = genesis::survey_natural_island_candidates(
                *config_.natural_grid, *config_.natural_terrain, config_.natural_resources,
                config_.sample_stride_cells);
        apply_ecology_to_candidates(candidates_);
        apply_water_to_candidates(candidates_);
    } else {
        // 原生四服务联调管线：直接经薄地形契约 ITerrainSurfaceView 扫描候选落点并借用 IEcologyResourceView
        candidates_.clear();
        const double span = std::max(bmax_x - bmin_x, bmax_z - bmin_z);
        const double step_m = std::max(150.0, std::min(600.0, span / 32.0));
        double max_elev = 100.0;
        for (double z = bmin_z + step_m; z < bmax_z - step_m; z += step_m) {
            for (double x = bmin_x + step_m; x < bmax_x - step_m; x += step_m) {
                const auto s = terrain_view_->sample(x, z);
                if (s.land && std::isfinite(s.raw_elevation_m)) {
                    max_elev = std::max(max_elev, s.raw_elevation_m);
                }
            }
        }
        for (double z = bmin_z + step_m; z < bmax_z - step_m; z += step_m) {
            for (double x = bmin_x + step_m; x < bmax_x - step_m; x += step_m) {
                const auto s = terrain_view_->sample(x, z);
                const double sl = s.slope();
                if (!s.land || s.water || s.shore_dist_m < 24.0 || sl > 0.42) {
                    continue;
                }
                genesis::NaturalCandidateFeatures f;
                f.x = x;
                f.z = z;
                f.y = s.raw_elevation_m;
                f.island_id = 0;
                f.slope = sl;
                f.shore_dist_m = s.shore_dist_m;
                const double shore_band = 1.0 - std::abs(s.shore_dist_m - 95.0) / 140.0;
                f.berth_reachability = std::clamp(shore_band, 0.0, 1.0) * std::clamp(1.0 - sl / 0.28, 0.0, 1.0);
                f.freshwater_flood_safe = 0.25;
                f.arable_terrace_score = 0.85 * std::clamp(1.0 - sl / 0.24, 0.0, 1.0);
                f.forest_timber_score = 0.0;
                f.mineral_ore_score = 0.0;
                const double elev_norm = std::clamp(s.raw_elevation_m / std::max(200.0, max_elev * 0.85), 0.0, 1.0);
                const double cliff_guard = (s.shore_dist_m >= 30.0 && s.shore_dist_m <= 120.0) ? 0.35 : 0.0;
                f.defensive_vantage_score = std::clamp(0.65 * elev_norm + cliff_guard + 0.35 * std::clamp(sl / 0.35, 0.0, 1.0), 0.0, 1.0);
                candidates_.push_back(f);
            }
        }
        apply_ecology_to_candidates(candidates_);
        apply_water_to_candidates(candidates_);
    }

    if (!recipe->inhabited) {
        sync_overlay_view();
        return true;
    }

    const std::vector<genesis::SelectedSettlementSite> selected =
            genesis::select_sites_for_recipe(candidates_, *recipe, p_seed, 1);

    for (const genesis::SelectedSettlementSite &site : selected) {
        genesis::CompactSettlementTruth st;
        st.settlement_id = site.settlement_id;
        st.group_node = config_.group_node;
        st.island_id = site.features.island_id;
        st.recipe_id = recipe->recipe_id;
        st.seed = site.cluster_demand.seed;
        st.x = site.features.x;
        st.y = site.features.y;
        st.z = site.features.z;
        st.households = static_cast<uint16_t>(site.cluster_demand.compounds.size());
        st.population = static_cast<uint16_t>(st.households * 2);
        st.food_stock = st.households * recipe->initial_food_per_household;
        st.timber_stock = st.households * recipe->initial_timber_per_household;
        st.ore_stock = recipe->initial_ore_stock;
        if (ecology_view_ != nullptr) {
            const auto resv = ecology_view_->query_reserves_in_radius(st.x, st.z, 260.0);
            st.local_forest_stock = std::max(40.0, resv.timber_reserve > 0.0 ? resv.timber_reserve : 120.0 * site.features.forest_timber_score);
            const double min_sum = resv.ore_reserve + resv.stone_reserve + resv.clay_reserve + resv.sulfur_reserve;
            st.local_mineral_stock = std::max(20.0, min_sum > 0.0 ? min_sum : 120.0 * site.features.mineral_ore_score);
        } else {
            st.local_forest_stock = 160.0 + 80.0 * site.features.forest_timber_score;
            st.local_mineral_stock = 120.0 + 120.0 * site.features.mineral_ore_score;
        }
        world_sim_.register_settlement(std::move(st));
    }

    world_sim_.auto_pair_complementary_trade_routes(120000.0, 18.0);
    if (config_.history_days > 0.0) {
        world_sim_.fast_forward_days(config_.history_days);
        sim_time_s_ = world_sim_.current_time_s();
    }

    const SurfaceViewTerrainProbe probe = make_terrain_probe(true);
    for (const auto &kv : world_sim_.settlements()) {
        const uint32_t sid = kv.first;
        auto [it, inserted] = economies_.emplace(sid, economy::SettlementEconomy(sid));
        (void)inserted;
        if (ecology_view_ != nullptr) {
            const auto &st = kv.second;
            const auto resv = ecology_view_->query_reserves_in_radius(st.x, st.z, 260.0);
            if (resv.timber_reserve > 0.0) {
                economy::LocalResourcePool fp;
                fp.id = 10;
                fp.item = "standing_tree";
                fp.x = st.x + 28.0;
                fp.z = st.z + 24.0;
                fp.current_stock = resv.timber_reserve;
                fp.max_stock = std::max(resv.timber_reserve * 1.4, 120.0);
                fp.regrowth_per_day = 1.2;
                it->second.upsert_resource_pool(fp);
            }
            const double min_stock = resv.ore_reserve + resv.stone_reserve + resv.clay_reserve;
            if (min_stock > 0.0) {
                economy::LocalResourcePool mp;
                mp.id = 11;
                mp.item = (resv.ore_reserve >= resv.stone_reserve && resv.ore_reserve > 0.0) ? "iron_ore" : "stone";
                mp.x = st.x - 32.0;
                mp.z = st.z - 20.0;
                mp.current_stock = min_stock;
                mp.max_stock = min_stock;
                mp.regrowth_per_day = 0.0;
                it->second.upsert_resource_pool(mp);
            }
        }
        cluster::GrownClusterResult grown = world_sim_.materialize_settlement_3d(
                sid, probe, surface_, buildings_, it->second);
        grown_clusters_[sid] = std::move(grown);
    }

    sync_overlay_view();
    return true;
}

cluster::GrownClusterResult BuildingSettlementService::spawn_custom_cluster(
        const cluster::ClusterDemandSpec &p_spec, bool p_replace_existing) {
    if (p_replace_existing) {
        surface_.apply(surface::SurfaceCommand::clear_all());
        buildings_.apply(building::BuildingCommand::clear_all(), true);
        world_sim_.clear();
        economies_.clear();
        grown_clusters_.clear();
    }

    cluster::ClusterDemandSpec spec = p_spec;
    if (spec.cluster_id == 0 || grown_clusters_.count(spec.cluster_id) > 0) {
        while (grown_clusters_.count(next_custom_cluster_id_) > 0) {
            ++next_custom_cluster_id_;
        }
        spec.cluster_id = next_custom_cluster_id_++;
    }

    const bool apply_grading = (spec.earthwork_policy != cluster::EarthworkPolicy::ZeroEarthworkStilts);
    const SurfaceViewTerrainProbe probe = make_terrain_probe(apply_grading);
    const cluster::GrownClusterResult grown = cluster::grow_building_cluster(probe, spec, surface_, buildings_);
    if (!grown.ok) {
        return grown;
    }

    genesis::CompactSettlementTruth st;
    st.settlement_id = spec.cluster_id;
    st.group_node = config_.group_node;
    st.island_id = 0;
    st.recipe_id = (spec.earthwork_policy == cluster::EarthworkPolicy::ZeroEarthworkStilts)
            ? "forest_zero_earthwork_stilt"
            : (config_.recipe_id.empty() ? "river_valley_agrarian" : config_.recipe_id);
    st.seed = spec.seed;
    st.x = grown.hub_x;
    st.y = grown.hub_y;
    st.z = grown.hub_z;
    st.households = static_cast<uint16_t>(grown.compounds.size());
    st.population = static_cast<uint16_t>(st.households * 2);
    st.condition = spec.condition;
    st.food_stock = st.households * 32.0;
    st.timber_stock = st.households * 16.0;
    world_sim_.register_settlement(std::move(st));

    economy::SettlementEconomy econ(spec.cluster_id);
    econ.set_bounds(grown.hub_x, grown.hub_z, 52.0);
    economy::LocalResourcePool forest;
    forest.id = 1;
    forest.item = "standing_tree";
    forest.x = grown.hub_x + 24.0;
    forest.z = grown.hub_z + 20.0;
    if (ecology_view_ != nullptr) {
        const auto resv = ecology_view_->query_reserves_in_radius(grown.hub_x, grown.hub_z, 260.0);
        forest.current_stock = resv.timber_reserve > 0.0 ? resv.timber_reserve : 180.0;
        forest.max_stock = std::max(300.0, forest.current_stock * 1.35);
        forest.regrowth_per_day = 1.2;
        econ.upsert_resource_pool(forest);
        const double min_stock = resv.ore_reserve + resv.stone_reserve + resv.clay_reserve;
        if (min_stock > 0.0) {
            economy::LocalResourcePool mp;
            mp.id = 2;
            mp.item = (resv.ore_reserve >= resv.stone_reserve && resv.ore_reserve > 0.0) ? "iron_ore" : "stone";
            mp.x = grown.hub_x - 28.0;
            mp.z = grown.hub_z - 18.0;
            mp.current_stock = min_stock;
            mp.max_stock = min_stock;
            mp.regrowth_per_day = 0.0;
            econ.upsert_resource_pool(mp);
        }
    } else {
        forest.current_stock = 180.0;
        forest.max_stock = 300.0;
        forest.regrowth_per_day = 1.2;
        econ.upsert_resource_pool(forest);
    }

    uint32_t aid = 1;
    for (size_t i = 0; i < grown.compounds.size(); ++i) {
        economy::AgentRecord ag;
        ag.id = aid++;
        ag.role_tag = "villager";
        ag.home_suite_id = grown.compounds[i].suite_id;
        ag.home_cell = grown.compounds[i].main_room_cell;
        ag.assigned_facility_id = grown.facility_ids.empty() ? 0 : grown.facility_ids[i % grown.facility_ids.size()];
        ag.cycle_epoch_s = static_cast<double>(ag.id * 17);
        econ.upsert_agent(std::move(ag));
    }

    // 触发一次 0 秒同步以建立经济体各设施运行态与折叠快照
    econ.advance(0.0, focus_windows_, weather_, surface_, buildings_);
    economies_.emplace(spec.cluster_id, std::move(econ));
    grown_clusters_[spec.cluster_id] = grown;
    sync_overlay_view();
    return grown;
}

void BuildingSettlementService::set_focus_windows(FocusWindows p_focus) {
    focus_windows_ = std::move(p_focus);
    surface_.advance(0.0, focus_windows_, day_seconds_);
    for (auto &kv : economies_) {
        kv.second.advance(0.0, focus_windows_, weather_, surface_, buildings_);
    }
}

void BuildingSettlementService::runtime_step(double p_dt_s) {
    if (!std::isfinite(p_dt_s) || p_dt_s < 0.0) {
        return;
    }

    const bool use_climate = auto_climate_driving_ && (climate_view_ != nullptr) && (climate_view_->group_count() > 0);
    if (!use_climate) {
        sim_time_s_ += p_dt_s;
        if (p_dt_s > 0.0) {
            world_sim_.advance_to(world_sim_.current_time_s() + p_dt_s);
        }
        surface_.advance(p_dt_s, focus_windows_, day_seconds_);
        for (auto &kv : economies_) {
            kv.second.advance(p_dt_s, focus_windows_, weather_, surface_, buildings_);
        }
        sync_overlay_view();
        return;
    }

    const double ds = (climate_view_->day_seconds() > 0.0) ? climate_view_->day_seconds() : day_seconds_;
    day_seconds_ = ds;
    const int64_t gnode = active_climate_group();

    double elev_m = 0.0;
    if (!grown_clusters_.empty() && std::isfinite(grown_clusters_.begin()->second.hub_y)) {
        elev_m = grown_clusters_.begin()->second.hub_y;
    } else {
        zhouzhu::kernel::GroupClimateSummary gs;
        if (climate_view_->query_group_summary(gnode, gs) && std::isfinite(gs.height_m)) {
            elev_m = gs.height_m;
        }
    }

    auto sample_at_sim_time = [&](double t_s) -> bool {
        const double abs_day_f = static_cast<double>(start_calendar_day_) + t_s / ds;
        const double day_floor = std::floor(abs_day_f);
        const int32_t cal_day = static_cast<int32_t>(day_floor);
        const double tod01 = std::clamp(abs_day_f - day_floor, 0.0, 1.0);
        zhouzhu::kernel::DailyWeatherSample sample;
        if (!climate_view_->sample_daily_weather(gnode, cal_day, tod01, elev_m, sample) || !sample.valid) {
            return false;
        }
        weather_.is_raining = sample.is_raining;
        weather_.ambient_temp_c = sample.temp_c;
        return true;
    };

    if (p_dt_s == 0.0) {
        sample_at_sim_time(sim_time_s_);
        surface_.advance(0.0, focus_windows_, ds);
        for (auto &kv : economies_) {
            kv.second.advance(0.0, focus_windows_, weather_, surface_, buildings_);
        }
        sync_overlay_view();
        return;
    }

    // 按自然日界切分推进，取每段中点采样 IClimateForcingView，保证整日快进或零点起步均不漏雨日
    double remained = p_dt_s;
    while (remained > 1e-9) {
        const double cur_day_idx = std::floor(sim_time_s_ / ds);
        const double next_boundary_s = (cur_day_idx + 1.0) * ds;
        const double to_boundary = next_boundary_s - sim_time_s_;
        const double seg_dt = (to_boundary > 1e-9) ? std::min(remained, to_boundary) : std::min(remained, ds);
        const double mid_t = sim_time_s_ + 0.5 * seg_dt;

        sample_at_sim_time(mid_t);
        sim_time_s_ += seg_dt;
        remained -= seg_dt;
        world_sim_.advance_to(world_sim_.current_time_s() + seg_dt);
        surface_.advance(seg_dt, focus_windows_, ds);
        for (auto &kv : economies_) {
            kv.second.advance(seg_dt, focus_windows_, weather_, surface_, buildings_);
        }
    }
    sync_overlay_view();
}

void BuildingSettlementService::fast_forward_days(double p_days) {
    if (!(p_days > 0.0)) {
        return;
    }
    runtime_step(p_days * day_seconds_);
}

uint32_t BuildingSettlementService::dispatch_food_ship_to(uint32_t p_settlement_id, double p_amount) {
    if (p_settlement_id == 0 && !grown_clusters_.empty()) {
        p_settlement_id = grown_clusters_.begin()->first;
    }
    const auto git = grown_clusters_.find(p_settlement_id);
    if (git == grown_clusters_.end()) {
        return 0;
    }
    // 查找该聚落最合适的储粮设施注入脉冲补货并触发唤醒
    building::FacilityId target_fid = 0;
    for (building::FacilityId fid : git->second.facility_ids) {
        const building::Facility *f = buildings_.find_facility(fid);
        if (!f) continue;
        if (f->kind_key == "bulk_granary" || f->kind_key == "granary_silo" || f->kind_key == "wooden_chest") {
            target_fid = fid;
            break;
        }
    }
    if (target_fid == 0 && !git->second.facility_ids.empty()) {
        target_fid = git->second.facility_ids.front();
    }
    if (auto *st = world_sim_.find_settlement_mut(p_settlement_id)) {
        st->food_stock += p_amount;
    }
    if (target_fid != 0) {
        auto eit = economies_.find(p_settlement_id);
        if (eit != economies_.end()) {
            eit->second.inject_stock_and_wake(buildings_, target_fid, "millet", p_amount);
            buildings_.flush_dirty();
        } else {
            buildings_.apply(building::BuildingCommand::adjust_stock(target_fid, "millet", p_amount), true);
        }
    }
    // 若存在至少两座聚落，顺便在全星离散事件队列登记一条跨岛脉冲航班供展示
    uint32_t flight_id = 0;
    if (world_sim_.settlement_count() >= 2) {
        uint32_t origin_id = 0;
        for (const auto &kv : world_sim_.settlements()) {
            if (kv.first != p_settlement_id) {
                origin_id = kv.first;
                break;
            }
        }
        if (origin_id != 0) {
            flight_id = world_sim_.establish_trade_route(origin_id, p_settlement_id, 14400.0, p_amount);
        }
    }
    sync_overlay_view();
    return flight_id != 0 ? flight_id : target_fid;
}

building::BuildingFlushReport BuildingSettlementService::edit_wall_or_door(const building::BuildingCommand &p_cmd) {
    const building::BuildingFlushReport rep = buildings_.apply(p_cmd, true);
    if (!rep.lock_changed_portals.empty()) {
        for (auto &kv : economies_) {
            kv.second.on_portal_locks_changed(buildings_, rep.lock_changed_portals);
        }
    }
    sync_overlay_view();
    return rep;
}

const sim::IFoldProvider *BuildingSettlementService::fold_provider() const {
    return fold_provider_.get();
}

building::GroundingAuditReport BuildingSettlementService::audit_grounding(bool p_apply_grading) const {
    return building::audit_building_grounding(buildings_, make_terrain_height_fn(p_apply_grading));
}

DoorAccessAuditReport BuildingSettlementService::audit_doors() const {
    DoorAccessAuditReport rep;
    for (const auto &kv : grown_clusters_) {
        const cluster::GrownClusterResult &g = kv.second;
        for (const cluster::PlacedCompoundRecord &c : g.compounds) {
            ++rep.checked_compounds;
            const building::PortalRouteResult route =
                    buildings_.find_walk_route(c.front_door_outside_cell, c.main_room_cell, 25.0);
            if (!route.reachable) {
                ++rep.unreachable_compounds;
                std::ostringstream oss;
                oss << "settlement=" << kv.first << " household=" << c.household_id << " door_unreachable";
                rep.issues.push_back(oss.str());
            }
        }
    }
    return rep;
}

ShadowDualTrackReport BuildingSettlementService::run_shadow_dual_track_check(
        double p_duration_s, bool p_is_raining) const {
    ShadowDualTrackReport out;
    out.duration_s = std::max(100.0, p_duration_s);
    out.is_raining = p_is_raining;

    // 构造隔离的双轨微缩工坊镜像（展开逐帧 0.5s vs 折叠一步跳跃），零污染当前活跃世界！
    auto build_mirror = [](surface::HumanSurface &r_surf, building::BuildingWorld &r_bld,
                                economy::SettlementEconomy &r_econ) {
        using namespace building;
        std::vector<BuildingCommand> cmds;
        CellPiece c0;
        c0.cell = { 0, 0, 0 };
        c0.roof = RoofKind::GableNS;
        cmds.push_back(BuildingCommand::set_cell(c0));
        for (CardinalDir s : { CardinalDir::North, CardinalDir::East, CardinalDir::South, CardinalDir::West }) {
            EdgeWallPiece w;
            w.key = edge_of_cell_side(c0.cell, s);
            w.kind = (s == CardinalDir::South) ? WallKind::Doorway : WallKind::SolidWall;
            cmds.push_back(BuildingCommand::set_wall(w));
        }
        CellPiece c1;
        c1.cell = { 3, 0, 0 };
        c1.roof = RoofKind::GableNS;
        cmds.push_back(BuildingCommand::set_cell(c1));
        for (CardinalDir s : { CardinalDir::North, CardinalDir::East, CardinalDir::South, CardinalDir::West }) {
            EdgeWallPiece w;
            w.key = edge_of_cell_side(c1.cell, s);
            w.kind = (s == CardinalDir::South) ? WallKind::Doorway : WallKind::SolidWall;
            cmds.push_back(BuildingCommand::set_wall(w));
        }

        Facility raw_box;
        raw_box.id = 1;
        raw_box.kind_key = "raw_chest";
        raw_box.form = FacilityForm::IndoorPlaced;
        raw_box.anchor_cell = { 0, 0, 0 };
        raw_box.base_capacity = 200.0;
        raw_box.stocks["iron_ore"] = 40.0;
        raw_box.stocks["firewood"] = 40.0;
        cmds.push_back(BuildingCommand::upsert_facility(raw_box));

        Facility furnace;
        furnace.id = 2;
        furnace.kind_key = "blast_furnace";
        furnace.form = FacilityForm::IndoorPlaced;
        furnace.anchor_cell = { 3, 0, 0 };
        furnace.base_capacity = 50.0;
        furnace.process.recipe_tag = "smelt_iron";
        furnace.process.inputs = { { "iron_ore", 2.0 }, { "firewood", 2.0 } };
        furnace.process.outputs = { { "iron_ingot", 1.0 } };
        furnace.process.cycle_seconds = 30.0;
        furnace.process.requires_operator = true;
        cmds.push_back(BuildingCommand::upsert_facility(furnace));

        Facility out_box;
        out_box.id = 3;
        out_box.kind_key = "ingot_chest";
        out_box.form = FacilityForm::IndoorPlaced;
        out_box.anchor_cell = { 3, 0, 0 };
        out_box.base_capacity = 100.0;
        cmds.push_back(BuildingCommand::upsert_facility(out_box));

        Facility exposed_grain;
        exposed_grain.id = 4;
        exposed_grain.kind_key = "open_grain_bin";
        exposed_grain.form = FacilityForm::IndoorPlaced;
        exposed_grain.anchor_cell = { 6, 3, 0 };
        exposed_grain.base_capacity = 120.0;
        exposed_grain.stocks["dried_grain"] = 50.0;
        exposed_grain.process.rain_spoilage_per_day = 0.24;
        exposed_grain.process.spoiled_item = "spoiled_organic";
        cmds.push_back(BuildingCommand::upsert_facility(exposed_grain));

        r_bld.apply_batch(cmds, true);
        economy::EconomyRules rules;
        rules.day_seconds = 3600.0;
        rules.food_per_agent_per_day = 0.0;
        r_econ.set_rules(rules);
        r_econ.set_bounds(4.0, 2.0, 25.0);

        economy::AgentRecord smith;
        smith.id = 1;
        smith.role_tag = "smith";
        smith.home_cell = { 3, 0, 0 };
        smith.home_suite_id = r_bld.find_room(r_bld.room_at({ 3, 0, 0 }))->suite_id;
        smith.assigned_facility_id = 2;
        r_econ.upsert_agent(smith);
        (void)r_surf;
    };

    surface::HumanSurface s_fine, s_fold;
    building::BuildingWorld b_fine, b_fold;
    economy::SettlementEconomy e_fine(9001), e_fold(9001);
    build_mirror(s_fine, b_fine, e_fine);
    build_mirror(s_fold, b_fold, e_fold);

    FocusWindow near_player;
    near_player.viewer_id = 1;
    near_player.x = 4.0;
    near_player.z = 2.0;
    near_player.grounded = true;
    const economy::WeatherForcing wx{ p_is_raining, 16.0 };

    constexpr double STEP_S = 0.5;
    const int n_steps = static_cast<int>(std::ceil(out.duration_s / STEP_S));
    double remained = out.duration_s;
    for (int i = 0; i < n_steps; ++i) {
        const double dt = std::min(STEP_S, remained);
        remained -= dt;
        const auto r = e_fine.advance(dt, { near_player }, wx, s_fine, b_fine);
        out.fine_cycles += r.cycles_completed;
    }
    const auto rf = e_fold.advance(out.duration_s, {}, wx, s_fold, b_fold);
    out.fold_cycles = rf.cycles_completed;

    out.fine_ingot = b_fine.find_facility(3)->stock_of("iron_ingot") + b_fine.find_facility(2)->stock_of("iron_ingot");
    out.fold_ingot = b_fold.find_facility(3)->stock_of("iron_ingot") + b_fold.find_facility(2)->stock_of("iron_ingot");
    out.fine_dry_grain = b_fine.find_facility(4)->stock_of("dried_grain");
    out.fold_dry_grain = b_fold.find_facility(4)->stock_of("dried_grain");
    out.fine_spoil = b_fine.find_facility(4)->stock_of("spoiled_organic");
    out.fold_spoil = b_fold.find_facility(4)->stock_of("spoiled_organic");

    const double r_ingot = std::abs(out.fine_ingot - out.fold_ingot);
    const double r_dry = std::abs(out.fine_dry_grain - out.fold_dry_grain);
    const double r_spoil = std::abs(out.fine_spoil - out.fold_spoil);
    const double r_mass = std::abs((out.fine_dry_grain + out.fine_spoil) - 50.0);
    out.max_residual = std::max({ r_ingot, r_dry, r_spoil, r_mass });
    out.ok = (out.fine_cycles == out.fold_cycles) && (out.max_residual < 1e-9);
    out.note = out.ok ? "展开逐帧与折叠长步长质量严格守恒" : "检测到双轨对拍残差超限";
    return out;
}

} // namespace human::service
