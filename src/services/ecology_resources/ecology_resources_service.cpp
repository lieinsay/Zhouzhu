#include "services/ecology_resources/ecology_resources_service.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "resources/resource_sites.h"
#include "services/ecology_resources/landform_detect.h"
#include "services/gen_base/grid.h"
#include "services/terrain_geology/landform_pass.h"
#include "terrain/world_grid.h"

namespace zhouzhu::services::ecology {

namespace {

enum { LC_VOID = 0, LC_CLIFF = 1, LC_ROCK = 2, LC_ALPINE = 3, LC_FOREST = 4, LC_SHRUB = 5, LC_GRASS = 6, LC_ARABLE = 7, LC_TERRACE = 8, LC_WET = 9, LC_RIVER = 10, LC_LAKE = 11 };

double grade_key_to_01(const std::string &gk) noexcept {
    if (gk == "hi") return 0.85;
    if (gk == "mid") return 0.55;
    if (gk == "lo") return 0.25;
    return 0.50;
}

double grade_int_to_01(int g) noexcept {
    if (g == deposits::GRADE_HIGH) return 0.85;
    if (g == deposits::GRADE_MID) return 0.55;
    if (g == deposits::GRADE_LOW) return 0.25;
    return 0.50;
}

const char *grade_int_to_key(int g) noexcept {
    if (g == deposits::GRADE_HIGH) return "hi";
    if (g == deposits::GRADE_MID) return "mid";
    return "lo";
}

void fill_cover_densities(uint8_t lc, double &r_forest, double &r_shrub, double &r_grass) noexcept {
    r_forest = 0.0;
    r_shrub = 0.0;
    r_grass = 0.0;
    switch (lc) {
    case LC_FOREST:
        r_forest = 0.90;
        r_shrub = 0.15;
        r_grass = 0.10;
        break;
    case LC_SHRUB:
        r_forest = 0.12;
        r_shrub = 0.82;
        r_grass = 0.25;
        break;
    case LC_GRASS:
        r_forest = 0.04;
        r_shrub = 0.10;
        r_grass = 0.88;
        break;
    case LC_ALPINE:
        r_grass = 0.38;
        break;
    case LC_WET:
        r_shrub = 0.22;
        r_grass = 0.55;
        break;
    default:
        break;
    }
}

double sample_u8_grid_bilinear(const Grid<uint8_t> &g, double row_f, double col_f) noexcept {
    if (g.v.empty() || g.H <= 0 || g.W <= 0) {
        return 0.0;
    }
    if (col_f < -0.5 || row_f < -0.5 || col_f > g.W - 0.5 || row_f > g.H - 0.5) {
        return 0.0;
    }
    const int c0 = std::clamp(static_cast<int>(std::floor(col_f)), 0, g.W - 1);
    const int r0 = std::clamp(static_cast<int>(std::floor(row_f)), 0, g.H - 1);
    const int c1 = std::min(c0 + 1, g.W - 1);
    const int r1 = std::min(r0 + 1, g.H - 1);
    const double tx = std::clamp(col_f - c0, 0.0, 1.0);
    const double tz = std::clamp(row_f - r0, 0.0, 1.0);
    const double v00 = g(r0, c0) / 255.0;
    const double v01 = g(r0, c1) / 255.0;
    const double v10 = g(r1, c0) / 255.0;
    const double v11 = g(r1, c1) / 255.0;
    const double x0 = v00 + (v01 - v00) * tx;
    const double x1 = v10 + (v11 - v10) * tx;
    return x0 + (x1 - x0) * tz;
}

} // namespace

EcologyResourcesService::EcologyResourcesService() :
        fold_provider_(std::make_unique<ServiceFoldProvider>(*this)) {}

sim::ProviderFoldSnapshot EcologyResourcesService::ServiceFoldProvider::collect_fold_snapshot() const {
    sim::ProviderFoldSnapshot snap;
    snap.provider_id = provider_id();
    snap.system = system_name();
    snap.revision = owner_.fold_revision_;

    sim::FoldUnitRecord u;
    u.scope_path = "/world/ecology_resources";
    u.system = system_name();
    u.representation = owner_.generated_
            ? (owner_.mode_ == SourceMode::NaturalPack ? "natural_pack_ecology" : "native_ecology_deposits")
            : "uninitialized";
    u.fold_layer = owner_.generated_ ? sim::FoldLayer::Exact : sim::FoldLayer::None;
    u.fold_state = owner_.fold_state_;
    u.state_reason = owner_.fold_reason_;
    u.reason_detail = owner_.fold_detail_;
    u.cpu_us_ema = owner_.last_step_us_;
    u.active_elements = owner_.active_eco_cells_ + static_cast<uint64_t>(owner_.deposit_records_.size());
    u.metrics.emplace_back("deposits", static_cast<double>(owner_.deposit_records_.size()));
    u.metrics.emplace_back("eco_cells", static_cast<double>(owner_.active_eco_cells_));
    u.metrics.emplace_back("sim_time_s", owner_.sim_time_s_);
    snap.units.push_back(std::move(u));
    return snap;
}

const sim::IFoldProvider *EcologyResourcesService::fold_provider() const {
    return fold_provider_.get();
}

void EcologyResourcesService::set_fold_observation(sim::FoldState state, sim::FoldStateReason reason, const std::string &detail) {
    if (fold_state_ != state || fold_reason_ != reason || fold_detail_ != detail) {
        fold_state_ = state;
        fold_reason_ = reason;
        fold_detail_ = detail;
        ++fold_revision_;
    }
}

zhouzhu::kernel::ModuleDescriptor EcologyResourcesService::descriptor() const {
    return zhouzhu::kernel::make_ecology_resources_descriptor();
}

const void *EcologyResourcesService::export_view(const std::string &contract_name) const {
    if (contract_name == zhouzhu::kernel::CONTRACT_ECOLOGY_RESOURCE) {
        return static_cast<const zhouzhu::kernel::IEcologyResourceView *>(this);
    }
    return nullptr;
}

void EcologyResourcesService::bind_context(const zhouzhu::kernel::KernelContext &ctx) {
    terrain_view_ = ctx.view_as<zhouzhu::kernel::ITerrainSurfaceView>(
            zhouzhu::kernel::MOD_TERRAIN_GEOLOGY, zhouzhu::kernel::CONTRACT_TERRAIN_SURFACE);
    if (terrain_view_ == nullptr) {
        terrain_view_ = ctx.view_as<zhouzhu::kernel::ITerrainSurfaceView>(
                zhouzhu::kernel::CONTRACT_TERRAIN_SURFACE);
    }
    terrain_service_ = dynamic_cast<const terrain::TerrainGeologyService *>(terrain_view_);

    water_connected_ = ctx.has_module(zhouzhu::kernel::MOD_WATER_HYDROLOGY);
    climate_connected_ = ctx.has_module(zhouzhu::kernel::MOD_PLANET_CLIMATE);
    climate_view_ = ctx.view_as<zhouzhu::kernel::IClimateForcingView>(
            zhouzhu::kernel::MOD_PLANET_CLIMATE, zhouzhu::kernel::CONTRACT_CLIMATE_FORCING);
    if (climate_view_ == nullptr) {
        climate_view_ = ctx.view_as<zhouzhu::kernel::IClimateForcingView>(
                zhouzhu::kernel::CONTRACT_CLIMATE_FORCING);
    }
    settlement_connected_ = ctx.has_module(zhouzhu::kernel::MOD_BUILDING_SETTLEMENT);
}

void EcologyResourcesService::set_native_config(Config island_cfg) {
    mode_ = SourceMode::NativeGenesis;
    island_cfg_ = std::move(island_cfg);
    has_explicit_config_ = true;
}

void EcologyResourcesService::set_native_hydro_input(NaturalHydroInput hydro) {
    mode_ = SourceMode::NativeGenesis;
    explicit_hydro_ = std::move(hydro);
    has_explicit_hydro_ = true;
}

void EcologyResourcesService::bind_natural_pack(const WorldGrid &natural_grid, const ResourceData *natural_resources) {
    mode_ = SourceMode::NaturalPack;
    pack_grid_ = &natural_grid;
    pack_resources_ = natural_resources;
    pack_rows_ = natural_grid.rows;
    pack_cols_ = natural_grid.cols;
    pack_res_m_ = natural_grid.res;
    pack_x0_m_ = natural_grid.x0;
    pack_z0_m_ = natural_grid.z0;

    // 复制一份 landcover 并执行纯自然恢复，绝不改动调用方只读磁盘资产内存
    WorldGrid copy;
    copy.rows = natural_grid.rows;
    copy.cols = natural_grid.cols;
    copy.island = natural_grid.island;
    copy.landcover = natural_grid.landcover;
    restore_natural_landcover(copy);
    pack_natural_landcover_ = std::move(copy.landcover);

    uint64_t valid_lc = 0;
    for (uint8_t lc : pack_natural_landcover_) {
        if (lc != LC_VOID) ++valid_lc;
    }
    active_eco_cells_ = valid_lc;
    rebuild_deposit_records_from_pack(natural_grid, natural_resources);
    generated_ = !natural_grid.empty();
    set_fold_observation(generated_ ? sim::FoldState::Steady : sim::FoldState::Dormant,
                         generated_ ? sim::FoldStateReason::SteadyConverged : sim::FoldStateReason::IdleZeroFlux,
                         generated_ ? "natural_pack_static" : "empty_pack");
}

NaturalHydroInput EcologyResourcesService::build_baseline_hydro_from_terrain(const terrain::TerrainGroup &tg) const {
    const int H = tg.H;
    const int W = tg.W;
    const size_t N = static_cast<size_t>(H) * static_cast<size_t>(W);
    NaturalHydroInput h;
    h.has_hydro = false;
    h.year_s = 336.0 * 24.0 * 3600.0;

    Mask land(H, W, 0);
    for (size_t k = 0; k < N; ++k) {
        land.v[k] = (tg.island_id.v[k] >= 0 && std::isfinite(tg.height.v[k])) ? 1 : 0;
    }
    h.slope = zhouzhu::gen_base::slope_deg(tg.height, land, tg.res_km * 1000.0);
    h.acc_km2 = GridD(H, W, tg.res_km * tg.res_km);
    h.cut_m = GridD(H, W, 0.0);
    h.river = Grid<uint8_t>(H, W, 0);
    h.stream = Grid<uint8_t>(H, W, 0);
    h.lake = Grid<uint8_t>(H, W, 0);
    h.floodplain = Grid<uint8_t>(H, W, 0);
    h.arable = Grid<uint8_t>(H, W, 0);
    h.route_h = tg.height;
    h.recv_i = GridI(H, W, -1);
    h.recv_j = GridI(H, W, -1);
    h.landcover = Grid<uint8_t>(H, W, LC_VOID);

    double precip_mm = tg.inp.precip_mm_ref * clip(tg.inp.precip, 0.0, 1.0);
    double temp_datum = tg.inp.temp_sea;
    double lapse = tg.inp.lapse_c_per_km;
    if (climate_view_ != nullptr) {
        zhouzhu::kernel::GroupClimateSummary gs;
        if (climate_view_->query_group_summary(tg.inp.node, gs)) {
            precip_mm = gs.precip_mm;
            temp_datum = gs.temp_datum_c;
        }
        lapse = climate_view_->vertical_atmosphere().lapse_c_per_km;
    }

    for (size_t k = 0; k < N; ++k) {
        if (!land.v[k]) continue;
        if (!tg.cliff.v.empty() && tg.cliff.v[k]) {
            h.landcover.v[k] = LC_CLIFF;
            continue;
        }
        const double elev = std::max(0.0, tg.height.v[k]);
        const double sl = h.slope.v[k];
        const double temp_c = temp_datum - lapse * (elev / 1000.0);
        const uint8_t li = (!tg.lith.v.empty() && k < tg.lith.v.size()) ? tg.lith.v[k] : terrain::LI_GABBRO;
        if (sl >= 36.0) {
            h.landcover.v[k] = LC_ROCK;
        } else if (temp_c <= 2.0) {
            h.landcover.v[k] = LC_ALPINE;
        } else if (li == terrain::LI_SERP) {
            h.landcover.v[k] = (sl >= 20.0) ? LC_ROCK : LC_SHRUB;
        } else if (precip_mm >= 650.0 && temp_c >= 4.0 && sl < 28.0) {
            h.landcover.v[k] = LC_FOREST;
        } else if (precip_mm >= 320.0 && sl < 32.0) {
            h.landcover.v[k] = LC_SHRUB;
        } else {
            h.landcover.v[k] = LC_GRASS;
        }
    }
    return h;
}

void EcologyResourcesService::rebuild_deposit_records_from_native(const terrain::TerrainGroup &tg) {
    deposit_records_.clear();
    deposit_records_.reserve(state_.res.deposits.size());
    for (const Deposit &d : state_.res.deposits) {
        zhouzhu::kernel::NaturalDepositRecord rec;
        rec.id = d.id;
        rec.kind = res_key(d.kind);
        rec.subtype = d.subtype;
        rec.island_id = d.island;
        rec.x_m = d.kx * 1000.0;
        rec.z_m = -d.ky * 1000.0;
        rec.elev_m = d.elev_m;
        rec.grade_key = d.grade;
        rec.grade_01 = grade_key_to_01(d.grade);
        rec.area_km2 = d.area_km2;
        deposit_records_.push_back(std::move(rec));
    }
    (void)tg;
}

void EcologyResourcesService::rebuild_deposit_records_from_pack(const WorldGrid &grid, const ResourceData *resources) {
    deposit_records_.clear();
    if (resources == nullptr) {
        return;
    }
    deposit_records_.reserve(resources->deposits.size());
    for (const ResourceDeposit &d : resources->deposits) {
        zhouzhu::kernel::NaturalDepositRecord rec;
        rec.id = d.id;
        rec.kind = d.kind;
        rec.subtype = d.subtype;
        rec.island_id = d.island;
        rec.x_m = d.x;
        rec.z_m = d.z;
        rec.elev_m = !grid.empty() ? grid.height_at(d.x, d.z) : 0.0;
        rec.grade_key = grade_int_to_key(d.grade);
        rec.grade_01 = grade_int_to_01(d.grade);
        rec.area_km2 = d.area_km2;
        deposit_records_.push_back(std::move(rec));
    }
}

void EcologyResourcesService::set_synthetic_mode() {
    mode_ = SourceMode::Synthetic;
    pack_grid_ = nullptr;
    pack_resources_ = nullptr;
    pack_natural_landcover_.clear();
    deposit_records_.clear();
    active_eco_cells_ = 0;
    generated_ = false;
    set_fold_observation(sim::FoldState::Steady, sim::FoldStateReason::ExactCompiled, "synthetic_ecology");
}

bool EcologyResourcesService::genesis_step(std::string &r_error) {
    const auto t0 = std::chrono::steady_clock::now();
    r_error.clear();
    if (terrain_view_ == nullptr) {
        r_error = "ecology_resources 缺少必须硬依赖 ITerrainSurfaceView (terrain_geology)";
        set_fold_observation(sim::FoldState::Dormant, sim::FoldStateReason::IdleZeroFlux, "missing_terrain");
        return false;
    }

    if (mode_ == SourceMode::Synthetic) {
        deposit_records_.clear();
        active_eco_cells_ = 1;
        generated_ = true;
        last_step_us_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        set_fold_observation(sim::FoldState::Steady, sim::FoldStateReason::ExactCompiled, "synthetic_ecology");
        return true;
    }

    if (mode_ == SourceMode::NaturalPack) {
        if (pack_grid_ == nullptr || pack_grid_->empty()) {
            r_error = "ecology_resources 实岛包模式未绑定有效 WorldGrid";
            set_fold_observation(sim::FoldState::Dormant, sim::FoldStateReason::IdleZeroFlux, "pack_invalid");
            return false;
        }
        generated_ = true;
        last_step_us_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        set_fold_observation(sim::FoldState::Steady, sim::FoldStateReason::SteadyConverged, "natural_pack_static");
        return true;
    }

    // NativeGenesis 模式
    if (terrain_service_ == nullptr || !terrain_service_->has_generated_group()) {
        r_error = "ecology_resources 原生生态矿脉模式需要 terrain_geology 已完成原生岛群造山";
        return false;
    }

    const Config &cfg = has_explicit_config_ ? island_cfg_ : terrain_service_->island_config();
    if (cfg.num.empty()) {
        r_error = "ecology_resources 缺少 island 配置表（res.* / landform.*）";
        return false;
    }

    try {
        native_terrain_copy_ = terrain_service_->generated_group();
        if (native_terrain_copy_.lith.v.empty() && !native_terrain_copy_.strat_top.v.empty()) {
            terrain::compute_lith(native_terrain_copy_);
        }
        hydro_ = has_explicit_hydro_ ? explicit_hydro_ : build_baseline_hydro_from_terrain(native_terrain_copy_);
        state_ = ResourceState{};
        build_resources(native_terrain_copy_, hydro_, state_, cfg);
        detect_landforms(native_terrain_copy_, hydro_, state_, cfg);
        native_terrain_snap_ptr_ = &native_terrain_copy_;
        uint64_t valid_lc = 0;
        for (uint8_t lc : hydro_.landcover.v) {
            if (lc != LC_VOID) ++valid_lc;
        }
        active_eco_cells_ = valid_lc;
        rebuild_deposit_records_from_native(native_terrain_copy_);
        generated_ = true;
        last_step_us_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        set_fold_observation(sim::FoldState::Steady, sim::FoldStateReason::SteadyConverged, "native_ecology_static");
        return true;
    } catch (const std::exception &e) {
        r_error = std::string("ecology_resources 原生生态矿脉生成失败: ") + e.what();
        return false;
    }
}

void EcologyResourcesService::runtime_step(double dt_s) {
    const auto t0 = std::chrono::steady_clock::now();
    if (std::isfinite(dt_s) && dt_s > 0.0) {
        sim_time_s_ += dt_s;
    }
    last_step_us_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    ++fold_revision_;
}

zhouzhu::kernel::EcologyPointSample EcologyResourcesService::sample_ecology(double x_m, double z_m) const {
    zhouzhu::kernel::EcologyPointSample out;
    if (!generated_) {
        return out;
    }

    if (mode_ == SourceMode::Synthetic) {
        if (terrain_view_ == nullptr) {
            return out;
        }
        const auto ts = terrain_view_->sample(x_m, z_m);
        if (!ts.land) {
            return out;
        }
        out.valid = true;
        if (ts.water) {
            out.landcover_code = LC_RIVER;
        } else if (ts.slope() > 0.50) {
            out.landcover_code = LC_ROCK;
        } else if (ts.shore_dist_m >= 0.0 && ts.shore_dist_m < 6.0 && ts.slope() < 0.25) {
            out.landcover_code = LC_WET;
        } else if (ts.slope() < 0.16 && std::abs(x_m) > 22.0) {
            out.landcover_code = LC_FOREST;
        } else {
            out.landcover_code = LC_GRASS;
        }
        fill_cover_densities(out.landcover_code, out.forest_01, out.shrub_01, out.grass_01);
        // 人造试块不补造虚假矿脉品位；仅反映地表覆被梯度
        return out;
    }

    if (mode_ == SourceMode::NaturalPack) {
        if (pack_grid_ == nullptr || pack_grid_->empty()) {
            return out;
        }
        const double col_f = (x_m - pack_x0_m_) / pack_res_m_;
        const double row_f = (z_m - pack_z0_m_) / pack_res_m_;
        if (col_f < -0.5 || row_f < -0.5 || col_f > pack_cols_ - 0.5 || row_f > pack_rows_ - 0.5) {
            return out;
        }
        const size_t k = pack_grid_->nearest_cell(x_m, z_m);
        if (k >= pack_natural_landcover_.size()) {
            return out;
        }
        const uint8_t lc = pack_natural_landcover_[k];
        if (lc == LC_VOID) {
            return out;
        }
        out.valid = true;
        out.landcover_code = lc;
        fill_cover_densities(lc, out.forest_01, out.shrub_01, out.grass_01);
        if (pack_grid_->has_resources()) {
            out.ore_01 = pack_grid_->field_at(WorldGrid::FIELD_ORE, x_m, z_m);
            out.sulfur_01 = pack_grid_->field_at(WorldGrid::FIELD_SULFUR, x_m, z_m);
            out.placer_01 = pack_grid_->field_at(WorldGrid::FIELD_PLACER, x_m, z_m);
            out.clay_01 = pack_grid_->field_at(WorldGrid::FIELD_CLAY, x_m, z_m);
            out.gravel_01 = pack_grid_->field_at(WorldGrid::FIELD_GRAVEL, x_m, z_m);
            out.stone_01 = pack_grid_->field_at(WorldGrid::FIELD_STONE, x_m, z_m);
            out.salt_01 = pack_grid_->field_at(WorldGrid::FIELD_SALT, x_m, z_m);
        }
        return out;
    }

    // NativeGenesis 模式
    if (native_terrain_snap_ptr_ == nullptr || native_terrain_snap_ptr_->H <= 0 || native_terrain_snap_ptr_->W <= 0) {
        return out;
    }
    const auto &tg = *native_terrain_snap_ptr_;
    const double res_m = tg.res_km * 1000.0;
    const double x0_m = 1000.0 * tg.origin_x + 0.5 * res_m;
    const double z0_m = -1000.0 * tg.origin_y + 0.5 * res_m;
    const double col_f = (x_m - x0_m) / res_m;
    const double row_f = (z_m - z0_m) / res_m;
    if (col_f < -0.5 || row_f < -0.5 || col_f > tg.W - 0.5 || row_f > tg.H - 0.5) {
        return out;
    }
    const int nc = std::clamp(static_cast<int>(std::llround(col_f)), 0, tg.W - 1);
    const int nr = std::clamp(static_cast<int>(std::llround(row_f)), 0, tg.H - 1);
    const size_t k = static_cast<size_t>(nr) * static_cast<size_t>(tg.W) + static_cast<size_t>(nc);
    if (tg.island_id.v[k] < 0) {
        return out;
    }
    out.valid = true;
    if (!hydro_.landcover.v.empty() && k < hydro_.landcover.v.size()) {
        out.landcover_code = hydro_.landcover.v[k];
    }
    fill_cover_densities(out.landcover_code, out.forest_01, out.shrub_01, out.grass_01);
    if (state_.has_resources) {
        out.ore_01 = sample_u8_grid_bilinear(state_.res_field[FK_ORE], row_f, col_f);
        out.sulfur_01 = sample_u8_grid_bilinear(state_.res_field[FK_SULFUR], row_f, col_f);
        out.placer_01 = sample_u8_grid_bilinear(state_.res_field[FK_PLACER], row_f, col_f);
        out.clay_01 = sample_u8_grid_bilinear(state_.res_field[FK_CLAY], row_f, col_f);
        out.gravel_01 = sample_u8_grid_bilinear(state_.res_field[FK_GRAVEL], row_f, col_f);
        out.stone_01 = sample_u8_grid_bilinear(state_.res_field[FK_STONE], row_f, col_f);
        out.salt_01 = sample_u8_grid_bilinear(state_.res_field[FK_SALT], row_f, col_f);
    }
    return out;
}

const std::vector<zhouzhu::kernel::NaturalDepositRecord> &EcologyResourcesService::deposits() const {
    return deposit_records_;
}

zhouzhu::kernel::EcologyReserveSummary EcologyResourcesService::query_reserves_in_radius(
        double x_m, double z_m, double radius_m) const {
    zhouzhu::kernel::EcologyReserveSummary sum;
    if (!generated_ || !(radius_m > 0.0) || !std::isfinite(radius_m)) {
        return sum;
    }

    const int rows = (mode_ == SourceMode::NaturalPack) ? pack_rows_ : (native_terrain_snap_ptr_ ? native_terrain_snap_ptr_->H : 0);
    const int cols = (mode_ == SourceMode::NaturalPack) ? pack_cols_ : (native_terrain_snap_ptr_ ? native_terrain_snap_ptr_->W : 0);
    const double res_m = (mode_ == SourceMode::NaturalPack) ? pack_res_m_ : (native_terrain_snap_ptr_ ? native_terrain_snap_ptr_->res_km * 1000.0 : 100.0);
    const double x0_m = (mode_ == SourceMode::NaturalPack) ? pack_x0_m_ : (native_terrain_snap_ptr_ ? 1000.0 * native_terrain_snap_ptr_->origin_x + 0.5 * res_m : 0.0);
    const double z0_m = (mode_ == SourceMode::NaturalPack) ? pack_z0_m_ : (native_terrain_snap_ptr_ ? -1000.0 * native_terrain_snap_ptr_->origin_y + 0.5 * res_m : 0.0);

    if (rows > 0 && cols > 0 && res_m > 0.0) {
        const int r_lo = std::clamp(static_cast<int>(std::floor((z_m - radius_m - z0_m) / res_m)), 0, rows - 1);
        const int r_hi = std::clamp(static_cast<int>(std::ceil((z_m + radius_m - z0_m) / res_m)), 0, rows - 1);
        const int c_lo = std::clamp(static_cast<int>(std::floor((x_m - radius_m - x0_m) / res_m)), 0, cols - 1);
        const int c_hi = std::clamp(static_cast<int>(std::ceil((x_m + radius_m - x0_m) / res_m)), 0, cols - 1);
        const double r2 = radius_m * radius_m;
        for (int r = r_lo; r <= r_hi; ++r) {
            const double cz = z0_m + r * res_m;
            for (int c = c_lo; c <= c_hi; ++c) {
                const double cx = x0_m + c * res_m;
                const double dx = cx - x_m;
                const double dz = cz - z_m;
                if (dx * dx + dz * dz > r2) continue;
                const zhouzhu::kernel::EcologyPointSample ps = sample_ecology(cx, cz);
                if (!ps.valid) continue;
                if (ps.forest_01 > 0.25) {
                    ++sum.forest_cells;
                    sum.timber_reserve += ps.forest_01 * 40.0;
                }
                sum.ore_reserve += ps.ore_01 * 25.0;
                sum.stone_reserve += ps.stone_01 * 30.0;
                sum.clay_reserve += ps.clay_01 * 25.0;
                sum.gravel_reserve += ps.gravel_01 * 25.0;
                sum.placer_reserve += ps.placer_01 * 15.0;
                sum.sulfur_reserve += ps.sulfur_01 * 18.0;
                sum.salt_reserve += ps.salt_01 * 15.0;
            }
        }
    }

    for (const auto &d : deposit_records_) {
        if (std::hypot(d.x_m - x_m, d.z_m - z_m) <= radius_m) {
            ++sum.deposit_count;
        }
    }
    return sum;
}

std::string EcologyResourcesService::view_name() const {
    if (mode_ == SourceMode::Synthetic) return "EcologyResourcesService(Synthetic)";
    return mode_ == SourceMode::NaturalPack ? "EcologyResourcesService(NaturalPack)" : "EcologyResourcesService(NativeGenesis)";
}

} // namespace zhouzhu::services::ecology
