#include "services/terrain_geology/terrain_geology_service.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

#include "services/planet_climate/planet_climate_service.h"
#include "services/terrain_geology/landform_pass.h"
#include "terrain/world_grid.h"
#include "terrain/world_terrain.h"

namespace zhouzhu::services::terrain {

TerrainGeologyService::TerrainGeologyService() :
        synthetic_(zhouzhu::kernel::SyntheticTerrainSurface::make_flat(0.0, 120.0)),
        fold_provider_(std::make_unique<ServiceFoldProvider>(*this)) {
    active_land_cells_ = 1;
    fold_detail_ = "synthetic_surface";
}

sim::ProviderFoldSnapshot TerrainGeologyService::ServiceFoldProvider::collect_fold_snapshot() const {
    sim::ProviderFoldSnapshot snap;
    snap.provider_id = provider_id();
    snap.system = system_name();
    snap.revision = owner_.fold_revision_;

    const char *repr = "synthetic_surface";
    if (owner_.mode_ == SourceMode::NativeGenesis) repr = "native_5layer_grid";
    else if (owner_.mode_ == SourceMode::NaturalPack) repr = "natural_pack_readonly";

    sim::FoldUnitRecord u;
    u.scope_path = "/world/terrain_geology";
    u.system = system_name();
    u.representation = repr;
    u.fold_layer = sim::FoldLayer::Exact;
    u.fold_state = owner_.fold_state_;
    u.state_reason = owner_.fold_reason_;
    u.reason_detail = owner_.fold_detail_;
    u.cpu_us_ema = owner_.last_step_us_;
    u.active_elements = owner_.active_land_cells_;
    u.metrics.emplace_back("settlement_overlay_connected", owner_.settlement_overlay_ != nullptr ? 1.0 : 0.0);
    u.metrics.emplace_back("overlay_revision", static_cast<double>(owner_.last_seen_overlay_rev_));
    u.metrics.emplace_back("sim_time_s", owner_.sim_time_s_);
    snap.units.push_back(std::move(u));
    return snap;
}

const sim::IFoldProvider *TerrainGeologyService::fold_provider() const {
    return fold_provider_.get();
}

void TerrainGeologyService::set_fold_observation(sim::FoldState state, sim::FoldStateReason reason, const std::string &detail) {
    if (fold_state_ != state || fold_reason_ != reason || fold_detail_ != detail) {
        fold_state_ = state;
        fold_reason_ = reason;
        fold_detail_ = detail;
        ++fold_revision_;
    }
}

zhouzhu::kernel::ModuleDescriptor TerrainGeologyService::descriptor() const {
    return zhouzhu::kernel::make_terrain_geology_descriptor();
}

const void *TerrainGeologyService::export_view(const std::string &contract_name) const {
    if (contract_name == zhouzhu::kernel::CONTRACT_TERRAIN_SURFACE) {
        return static_cast<const zhouzhu::kernel::ITerrainSurfaceView *>(this);
    }
    return nullptr;
}

void TerrainGeologyService::bind_context(const zhouzhu::kernel::KernelContext &ctx) {
    climate_connected_ = ctx.has_module(zhouzhu::kernel::MOD_PLANET_CLIMATE);
    climate_view_ = ctx.view_as<zhouzhu::kernel::IClimateForcingView>(
            zhouzhu::kernel::MOD_PLANET_CLIMATE, zhouzhu::kernel::CONTRACT_CLIMATE_FORCING);
    if (climate_view_ == nullptr) {
        climate_view_ = ctx.view_as<zhouzhu::kernel::IClimateForcingView>(
                zhouzhu::kernel::CONTRACT_CLIMATE_FORCING);
    }

    water_connected_ = ctx.has_module(zhouzhu::kernel::MOD_WATER_HYDROLOGY);
    settlement_connected_ = ctx.has_module(zhouzhu::kernel::MOD_BUILDING_SETTLEMENT);
    settlement_overlay_ = ctx.view_as<zhouzhu::kernel::ISettlementOverlayProvider>(
            zhouzhu::kernel::MOD_BUILDING_SETTLEMENT, zhouzhu::kernel::CONTRACT_SETTLEMENT_OVERLAY);
    if (settlement_overlay_ == nullptr) {
        settlement_overlay_ = ctx.view_as<zhouzhu::kernel::ISettlementOverlayProvider>(
                zhouzhu::kernel::CONTRACT_SETTLEMENT_OVERLAY);
    }
}

void TerrainGeologyService::set_synthetic_surface(zhouzhu::kernel::SyntheticTerrainSurface surface) {
    mode_ = SourceMode::Synthetic;
    synthetic_ = std::move(surface);
    has_group_ = false;
    pack_grid_ = nullptr;
    pack_terrain_ = nullptr;
    pack_adapter_.reset();
}

void TerrainGeologyService::set_native_genesis_config(NativeGenesisConfig cfg, Config island_cfg) {
    mode_ = SourceMode::NativeGenesis;
    native_cfg_ = std::move(cfg);
    if (!island_cfg.num.empty() || !island_cfg.vec.empty() || !island_cfg.str.empty()) {
        island_cfg_ = std::move(island_cfg);
    }
    pack_grid_ = nullptr;
    pack_terrain_ = nullptr;
    pack_adapter_.reset();
}

void TerrainGeologyService::set_native_inputs(NodeTerrainInputs inp, TerrainPlanetView pv, Config island_cfg) {
    mode_ = SourceMode::NativeGenesis;
    native_cfg_.group_node = inp.node;
    native_cfg_.seed = inp.seed;
    explicit_node_inputs_ = std::move(inp);
    explicit_planet_view_ = std::move(pv);
    island_cfg_ = std::move(island_cfg);
    has_explicit_native_inputs_ = true;
    pack_grid_ = nullptr;
    pack_terrain_ = nullptr;
    pack_adapter_.reset();
}

void TerrainGeologyService::set_native_climate_slice(const climate::PlanetClimateSlice &slice,
                                                     const climate::NodeClimateInputs &node_inputs,
                                                     const Config &island_cfg) {
    set_native_inputs(make_node_terrain_inputs(node_inputs), make_terrain_planet_view(slice), island_cfg);
}

void TerrainGeologyService::bind_natural_pack(const WorldGrid &natural_grid, const WorldTerrain &natural_terrain, double grad_eps_m) {
    mode_ = SourceMode::NaturalPack;
    pack_grid_ = &natural_grid;
    pack_terrain_ = &natural_terrain;
    pack_adapter_ = std::make_unique<zhouzhu::kernel::WorldTerrainSurfaceAdapter>(natural_terrain, grad_eps_m);
    has_group_ = false;
    active_land_cells_ = static_cast<uint64_t>(natural_grid.land_count());
    set_fold_observation(sim::FoldState::Steady, sim::FoldStateReason::SteadyConverged, "natural_pack_static");
}

bool TerrainGeologyService::genesis_step(std::string &r_error) {
    const auto t0 = std::chrono::steady_clock::now();
    r_error.clear();
    if (mode_ == SourceMode::Synthetic) {
        active_land_cells_ = 1;
        last_step_us_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        set_fold_observation(sim::FoldState::Steady, sim::FoldStateReason::ExactCompiled, "synthetic_analytic");
        return true;
    }
    if (mode_ == SourceMode::NaturalPack) {
        if (!pack_adapter_ || !pack_terrain_ || !pack_terrain_->valid()) {
            r_error = "terrain_geology 实岛包模式未绑定有效的 WorldGrid / WorldTerrain";
            set_fold_observation(sim::FoldState::Dormant, sim::FoldStateReason::IdleZeroFlux, "pack_invalid");
            return false;
        }
        active_land_cells_ = pack_grid_ ? static_cast<uint64_t>(pack_grid_->land_count()) : 0;
        last_step_us_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        set_fold_observation(sim::FoldState::Steady, sim::FoldStateReason::SteadyConverged, "natural_pack_static");
        return true;
    }

    // NativeGenesis 模式：优先使用显式传入的输入切片；否则尝试从已借用的 PlanetClimateService 提取
    try {
        NodeTerrainInputs inp;
        TerrainPlanetView pv;
        if (has_explicit_native_inputs_) {
            inp = explicit_node_inputs_;
            pv = explicit_planet_view_;
        } else if (const auto *pc_svc = dynamic_cast<const climate::PlanetClimateService *>(climate_view_)) {
            if (!pc_svc->is_generated()) {
                r_error = "terrain_geology 借用的 planet_climate 尚未完成 genesis_step";
                return false;
            }
            const climate::NodeClimateInputs ci = climate::make_node_climate_inputs(
                    pc_svc->world().islands, pc_svc->world().climate,
                    native_cfg_.group_node, pc_svc->seed(), Config());
            // 注意：make_node_climate_inputs 依赖 planet_cfg，若无显式 config 则要求先装载
            (void)ci;
            r_error = "terrain_geology 需通过 set_native_climate_slice 或 set_native_inputs 提供含 planet_cfg 的切片";
            return false;
        } else {
            r_error = "terrain_geology 原生造山模式缺少气候切片输入（请先调用 set_native_inputs / set_native_climate_slice）";
            return false;
        }

        if (island_cfg_.num.empty()) {
            r_error = "terrain_geology 原生造山模式缺少 island 配置表";
            return false;
        }

        TerrainGroup g = build_terrain(inp, pv, island_cfg_, native_cfg_.res_m, native_cfg_.threads);
        if (native_cfg_.run_finalize) {
            finalize_islands(g, false, 0.0);
        }
        if (native_cfg_.compute_lithology) {
            compute_lith(g);
        }
        group_ = std::move(g);
        has_group_ = true;
        uint64_t land_cells = 0;
        for (int16_t id : group_.island_id.v) {
            if (id >= 0) ++land_cells;
        }
        active_land_cells_ = land_cells;
        last_step_us_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        set_fold_observation(sim::FoldState::Steady, sim::FoldStateReason::SteadyConverged, "native_5layer_static");
        return true;
    } catch (const std::exception &e) {
        r_error = std::string("terrain_geology 原生造山失败: ") + e.what();
        return false;
    }
}

void TerrainGeologyService::runtime_step(double dt_s) {
    const auto t0 = std::chrono::steady_clock::now();
    if (std::isfinite(dt_s) && dt_s > 0.0) {
        sim_time_s_ += dt_s;
    }
    if (settlement_overlay_ != nullptr) {
        const uint64_t rev = settlement_overlay_->overlay_revision();
        if (rev != last_seen_overlay_rev_) {
            last_seen_overlay_rev_ = rev;
            fold_detail_ = "grading_overlay_synced";
        }
    }
    last_step_us_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    ++fold_revision_;
}

double TerrainGeologyService::lith_hardness_01(uint8_t lith) noexcept {
    switch (lith) {
    case LI_LIME: return 0.72;
    case LI_MARL: return 0.38;
    case LI_GABBRO: return 0.90;
    case LI_SERP: return 0.55;
    case LI_PUMICE: return 0.22;
    default: return 0.50;
    }
}

bool TerrainGeologyService::query_bounds(double &r_min_x, double &r_min_z, double &r_max_x, double &r_max_z) const {
    if (mode_ == SourceMode::NativeGenesis && has_group_ && group_.W > 0 && group_.H > 0) {
        const double res_m = group_.res_km * 1000.0;
        r_min_x = 1000.0 * group_.origin_x;
        r_max_x = r_min_x + group_.W * res_m;
        r_min_z = -1000.0 * group_.origin_y;
        r_max_z = r_min_z + group_.H * res_m;
        return true;
    }
    if (mode_ == SourceMode::NaturalPack && pack_grid_ != nullptr && !pack_grid_->empty()) {
        r_min_x = pack_grid_->min_x();
        r_max_x = pack_grid_->max_x();
        r_min_z = pack_grid_->min_z();
        r_max_z = pack_grid_->max_z();
        return true;
    }
    return false;
}

double TerrainGeologyService::sample_native_raw_height(double x_m, double z_m, bool &r_land, int &r_island, size_t &r_nearest) const {
    r_land = false;
    r_island = -1;
    r_nearest = 0;
    if (!has_group_ || group_.H <= 0 || group_.W <= 0) {
        return NaN;
    }
    const double res_m = group_.res_km * 1000.0;
    const double x0_m = 1000.0 * group_.origin_x + 0.5 * res_m;
    const double z0_m = -1000.0 * group_.origin_y + 0.5 * res_m;
    const double col_f = (x_m - x0_m) / res_m;
    const double row_f = (z_m - z0_m) / res_m;
    if (col_f < -0.5 || row_f < -0.5 || col_f > group_.W - 0.5 || row_f > group_.H - 0.5) {
        return NaN;
    }

    const int nc = std::clamp(static_cast<int>(std::llround(col_f)), 0, group_.W - 1);
    const int nr = std::clamp(static_cast<int>(std::llround(row_f)), 0, group_.H - 1);
    r_nearest = static_cast<size_t>(nr) * static_cast<size_t>(group_.W) + static_cast<size_t>(nc);
    const int isl = group_.island_id.v[r_nearest];
    if (isl < 0 || !std::isfinite(group_.height.v[r_nearest])) {
        return NaN;
    }
    r_land = true;
    r_island = isl;

    // 陆地格心双线性插值（虚空邻格回退最近陆地格高程，避免悬崖边拉出 NaN）
    const int c0 = std::clamp(static_cast<int>(std::floor(col_f)), 0, group_.W - 1);
    const int r0 = std::clamp(static_cast<int>(std::floor(row_f)), 0, group_.H - 1);
    const int c1 = std::min(c0 + 1, group_.W - 1);
    const int r1 = std::min(r0 + 1, group_.H - 1);
    const double tx = std::clamp(col_f - c0, 0.0, 1.0);
    const double tz = std::clamp(row_f - r0, 0.0, 1.0);
    const double fallback = group_.height.v[r_nearest];

    auto corner = [&](int r, int c) -> double {
        const size_t k = static_cast<size_t>(r) * static_cast<size_t>(group_.W) + static_cast<size_t>(c);
        return (group_.island_id.v[k] == isl && std::isfinite(group_.height.v[k])) ? group_.height.v[k] : fallback;
    };
    const double h00 = corner(r0, c0);
    const double h01 = corner(r0, c1);
    const double h10 = corner(r1, c0);
    const double h11 = corner(r1, c1);
    const double hx0 = h00 + (h01 - h00) * tx;
    const double hx1 = h10 + (h11 - h10) * tx;
    return hx0 + (hx1 - hx0) * tz;
}

zhouzhu::kernel::TerrainSurfaceSample TerrainGeologyService::sample_native_group(double x_m, double z_m) const {
    zhouzhu::kernel::TerrainSurfaceSample out;
    bool land = false;
    int isl = -1;
    size_t k = 0;
    const double raw_y = sample_native_raw_height(x_m, z_m, land, isl, k);
    if (!land || !std::isfinite(raw_y)) {
        out.land = false;
        out.water = false;
        return out;
    }
    out.land = true;
    out.water = false;
    out.raw_elevation_m = raw_y;
    out.effective_elevation_m = raw_y;

    if (settlement_overlay_ != nullptr) {
        double shaped = raw_y;
        if (settlement_overlay_->shape_grading_elevation(x_m, z_m, raw_y, shaped) && std::isfinite(shaped)) {
            out.effective_elevation_m = shaped;
        }
    }

    if (!group_.coast_dist.v.empty() && k < group_.coast_dist.v.size()) {
        out.shore_dist_m = group_.coast_dist.v[k];
    }
    if (!group_.lith.v.empty() && k < group_.lith.v.size()) {
        out.rock_hardness_01 = lith_hardness_01(group_.lith.v[k]);
    } else if (!group_.strat_top.v.empty() && !group_.skel_top.v.empty() && isl >= 0 && static_cast<size_t>(isl) < group_.islands.size()) {
        const uint8_t li = lith_at(raw_y, group_.strat_top.v[k], group_.skel_top.v[k], group_.islands[static_cast<size_t>(isl)].strat);
        out.rock_hardness_01 = lith_hardness_01(li);
    }

    // 真实覆土厚度：优先取演化后 loose，其次初始 loose0；未启用松散层时诚实返回 -1 表示缺失
    if (!group_.loose.v.empty() && k < group_.loose.v.size() && std::isfinite(group_.loose.v[k])) {
        out.soil_thickness_m = std::max(0.0, group_.loose.v[k]);
    } else if (!group_.loose0.v.empty() && k < group_.loose0.v.size() && std::isfinite(group_.loose0.v[k])) {
        out.soil_thickness_m = std::max(0.0, group_.loose0.v[k]);
    } else {
        out.soil_thickness_m = -1.0;
    }

    // 有限差分坡度（按 effective 高程计算，反映台基挖填后的局部真实坡面）
    const double eps = std::max(1.0, std::min(12.0, group_.res_km * 100.0));
    auto eff_at = [&](double nx, double nz, bool &ok) -> double {
        bool nland = false;
        int nisl = -1;
        size_t nk = 0;
        const double ry = sample_native_raw_height(nx, nz, nland, nisl, nk);
        if (!nland || !std::isfinite(ry)) {
            ok = false;
            return out.effective_elevation_m;
        }
        double ey = ry;
        if (settlement_overlay_ != nullptr) {
            double shaped = ry;
            if (settlement_overlay_->shape_grading_elevation(nx, nz, ry, shaped) && std::isfinite(shaped)) {
                ey = shaped;
            }
        }
        ok = true;
        return ey;
    };
    bool ok_px = false, ok_mx = false, ok_pz = false, ok_mz = false;
    const double hx1 = eff_at(x_m + eps, z_m, ok_px);
    const double hx0 = eff_at(x_m - eps, z_m, ok_mx);
    const double hz1 = eff_at(x_m, z_m + eps, ok_pz);
    const double hz0 = eff_at(x_m, z_m - eps, ok_mz);
    const double dx_span = (ok_px ? eps : 0.0) + (ok_mx ? eps : 0.0);
    const double dz_span = (ok_pz ? eps : 0.0) + (ok_mz ? eps : 0.0);
    out.grad_x = dx_span > 0.0 ? (hx1 - hx0) / dx_span : 0.0;
    out.grad_z = dz_span > 0.0 ? (hz1 - hz0) / dz_span : 0.0;
    return out;
}

zhouzhu::kernel::TerrainSurfaceSample TerrainGeologyService::sample(double x_m, double z_m) const {
    if (mode_ == SourceMode::NativeGenesis) {
        return sample_native_group(x_m, z_m);
    }

    zhouzhu::kernel::TerrainSurfaceSample out;
    if (mode_ == SourceMode::NaturalPack) {
        if (!pack_adapter_) {
            return out;
        }
        out = pack_adapter_->sample(x_m, z_m);
    } else {
        out = synthetic_.sample(x_m, z_m);
    }

    if (out.land && settlement_overlay_ != nullptr) {
        double shaped = out.raw_elevation_m;
        if (settlement_overlay_->shape_grading_elevation(x_m, z_m, out.raw_elevation_m, shaped) && std::isfinite(shaped)) {
            out.effective_elevation_m = shaped;
            // 若叠加了台基挖填，重算局部 effective 坡度（raw_elevation_m 保持 100% 纯自然不变）
            const double eps = 1.0;
            auto raw_at = [&](double nx, double nz, bool &ok) -> double {
                const auto s = (mode_ == SourceMode::NaturalPack && pack_adapter_)
                        ? pack_adapter_->sample(nx, nz)
                        : synthetic_.sample(nx, nz);
                if (!s.land || !std::isfinite(s.raw_elevation_m)) {
                    ok = false;
                    return out.effective_elevation_m;
                }
                double ny = s.raw_elevation_m;
                double sh = ny;
                if (settlement_overlay_->shape_grading_elevation(nx, nz, ny, sh) && std::isfinite(sh)) {
                    ny = sh;
                }
                ok = true;
                return ny;
            };
            bool ok_px = false, ok_mx = false, ok_pz = false, ok_mz = false;
            const double hx1 = raw_at(x_m + eps, z_m, ok_px);
            const double hx0 = raw_at(x_m - eps, z_m, ok_mx);
            const double hz1 = raw_at(x_m, z_m + eps, ok_pz);
            const double hz0 = raw_at(x_m, z_m - eps, ok_mz);
            const double dx_span = (ok_px ? eps : 0.0) + (ok_mx ? eps : 0.0);
            const double dz_span = (ok_pz ? eps : 0.0) + (ok_mz ? eps : 0.0);
            out.grad_x = dx_span > 0.0 ? (hx1 - hx0) / dx_span : out.grad_x;
            out.grad_z = dz_span > 0.0 ? (hz1 - hz0) / dz_span : out.grad_z;
        }
    }
    return out;
}

std::string TerrainGeologyService::view_name() const {
    switch (mode_) {
    case SourceMode::Synthetic:
        return "TerrainGeologyService(" + synthetic_.view_name() + ")";
    case SourceMode::NativeGenesis:
        return "TerrainGeologyService(NativeGenesis)";
    case SourceMode::NaturalPack:
        return "TerrainGeologyService(NaturalPack)";
    }
    return "TerrainGeologyService";
}

} // namespace zhouzhu::services::terrain
