#include "kernel/world_kernel.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "human/building/building_mesh_gen.h"
#include "human/building_settlement_service.h"
#include "resources/resource_sites.h"
#include "services/ecology_resources/ecology_resources_service.h"
#include "services/planet_climate/config_tsv.h"
#include "services/planet_climate/planet_climate_service.h"
#include "services/terrain_geology/terrain_geology_service.h"
#include "services/water_hydrology/water_hydrology_service.h"
#include "settlement/world_sites.h"
#include "terrain/world_grid.h"
#include "terrain/world_lakes.h"
#include "terrain/world_river.h"
#include "terrain/world_terrain.h"

namespace zhouzhu::kernel {

namespace {

void json_str(std::string &out, const std::string &s) {
    out.push_back('"');
    for (unsigned char ch : s) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (ch < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(ch));
                out += buf;
            } else {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    out.push_back('"');
}

void json_num(std::string &out, double v, int precision = 4) {
    if (!std::isfinite(v)) {
        out += "null";
        return;
    }
    if (std::abs(v) < 1e-12) {
        v = 0.0;
    }
    char fmt[16];
    std::snprintf(fmt, sizeof(fmt), "%%.%df", std::clamp(precision, 0, 12));
    char buf[64];
    std::snprintf(buf, sizeof(buf), fmt, v);
    out += buf;
}

void json_bool(std::string &out, bool v) {
    out += v ? "true" : "false";
}

std::string read_file_bytes(const std::string &path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        return {};
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

std::string resolve_path(const std::string &rel_or_abs) {
    std::error_code ec;
    if (std::filesystem::exists(rel_or_abs, ec)) {
        return rel_or_abs;
    }
#ifdef ZHOUZHU_SOURCE_DIR
    const std::string alt = std::string(ZHOUZHU_SOURCE_DIR) + "/" + rel_or_abs;
    if (std::filesystem::exists(alt, ec)) {
        return alt;
    }
#endif
    return rel_or_abs;
}

const char *room_kind_key(human::building::RoomKind k) noexcept {
    switch (k) {
    case human::building::RoomKind::Exterior: return "exterior";
    case human::building::RoomKind::EnclosedIndoor: return "indoor";
    case human::building::RoomKind::CoveredPorch: return "porch";
    case human::building::RoomKind::OpenCourtyard: return "courtyard";
    }
    return "exterior";
}

const char *foundation_kind_key(human::building::FoundationKind k) noexcept {
    switch (k) {
    case human::building::FoundationKind::None: return "none";
    case human::building::FoundationKind::StiltPiers: return "stilt_piers";
    case human::building::FoundationKind::PlinthBase: return "plinth_base";
    }
    return "none";
}

const char *exported_contract_for_module(const std::string &module_id) noexcept {
    if (module_id == MOD_PLANET_CLIMATE) return CONTRACT_CLIMATE_FORCING;
    if (module_id == MOD_TERRAIN_GEOLOGY) return CONTRACT_TERRAIN_SURFACE;
    if (module_id == MOD_WATER_HYDROLOGY) return CONTRACT_WATER_SURFACE;
    if (module_id == MOD_ECOLOGY_RESOURCES) return CONTRACT_ECOLOGY_RESOURCE;
    if (module_id == MOD_BUILDING_SETTLEMENT) return CONTRACT_SETTLEMENT_OVERLAY;
    return "";
}

std::vector<ModuleDescriptor> standard_module_descriptors() {
    return {
        make_planet_climate_descriptor(),
        make_terrain_geology_descriptor(),
        make_water_hydrology_descriptor(),
        make_ecology_resources_descriptor(),
        make_building_settlement_descriptor(),
    };
}

std::string mermaid_node_id(const std::string &id) {
    std::string out = "mod_";
    for (unsigned char ch : id) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '_';
        out.push_back(ok ? static_cast<char>(ch) : '_');
    }
    return out;
}

human::cluster::ClusterDemandSpec make_synthetic_valley_settlement_spec(uint64_t seed) {
    human::cluster::ClusterDemandSpec spec;
    spec.cluster_id = 1;
    spec.seed = seed;
    spec.anchor_x = -12.0;
    spec.anchor_z = 0.0;
    spec.circulation_tier = human::cluster::CirculationTier::Tier3_PierAndBridge;
    spec.earthwork_policy = human::cluster::EarthworkPolicy::AdaptiveTerrace;
    spec.condition = human::cluster::ClusterCondition::Intact;
    spec.mandatory_targets = { { 12.0, 0.0 } };

    for (int h = 0; h < 2; ++h) {
        human::cluster::CompoundDemand cd;
        cd.household_id = static_cast<uint32_t>(h + 1);
        cd.indoor_rooms = (h == 0) ? 3 : 2;
        cd.want_porch = true;
        cd.want_courtyard = (h == 0);
        cd.allow_split_level = true;
        cd.material = human::building::BuildMaterial::Timber;
        cd.facilities.push_back({ "hearth", 16.0, "firewood", 8.0, 0.0 });
        cd.facilities.push_back({ "wooden_chest", 80.0, "millet", 36.0, 0.06 });
        spec.compounds.push_back(std::move(cd));
    }
    spec.standalone_facilities.push_back({
        "granary_silo", false, 2, 2, 240.0, "millet", 120.0, human::building::BuildMaterial::Timber
    });
    return spec;
}

} // namespace

// ---------------- WorldKernelModuleMask & WorldBaseMode ----------------

bool WorldKernelModuleMask::is_enabled(const std::string &module_id) const noexcept {
    if (module_id == MOD_PLANET_CLIMATE) return planet_climate;
    if (module_id == MOD_TERRAIN_GEOLOGY) return terrain_geology;
    if (module_id == MOD_WATER_HYDROLOGY) return water_hydrology;
    if (module_id == MOD_ECOLOGY_RESOURCES) return ecology_resources;
    if (module_id == MOD_BUILDING_SETTLEMENT) return building_settlement;
    return false;
}

bool WorldKernelModuleMask::set_enabled(const std::string &module_id, bool enabled) noexcept {
    if (module_id == MOD_PLANET_CLIMATE) { planet_climate = enabled; return true; }
    if (module_id == MOD_TERRAIN_GEOLOGY) { terrain_geology = enabled; return true; }
    if (module_id == MOD_WATER_HYDROLOGY) { water_hydrology = enabled; return true; }
    if (module_id == MOD_ECOLOGY_RESOURCES) { ecology_resources = enabled; return true; }
    if (module_id == MOD_BUILDING_SETTLEMENT) { building_settlement = enabled; return true; }
    return false;
}

int WorldKernelModuleMask::enabled_count() const noexcept {
    return (planet_climate ? 1 : 0) + (terrain_geology ? 1 : 0) + (water_hydrology ? 1 : 0) +
           (ecology_resources ? 1 : 0) + (building_settlement ? 1 : 0);
}

const char *world_base_mode_name(WorldBaseMode mode) noexcept {
    switch (mode) {
    case WorldBaseMode::SyntheticValley: return "SyntheticValley";
    case WorldBaseMode::NativeGenesis: return "NativeGenesis";
    case WorldBaseMode::NaturalPack: return "NaturalPack";
    }
    return "NaturalPack";
}

bool parse_world_base_mode(const std::string &text, WorldBaseMode &r_out) noexcept {
    if (text == "SyntheticValley" || text == "synthetic_valley" || text == "synthetic") {
        r_out = WorldBaseMode::SyntheticValley;
        return true;
    }
    if (text == "NativeGenesis" || text == "native_genesis" || text == "native") {
        r_out = WorldBaseMode::NativeGenesis;
        return true;
    }
    if (text == "NaturalPack" || text == "natural_pack" || text == "pack") {
        r_out = WorldBaseMode::NaturalPack;
        return true;
    }
    return false;
}

// ---------------- NaturalPackData ----------------

struct WorldKernel::NaturalPackData {
    std::unique_ptr<WorldGrid> grid;
    std::unique_ptr<WorldLakes> lakes;
    std::unique_ptr<ResourceData> resources;
    std::unique_ptr<WorldSites> sites;
    std::unique_ptr<WorldTerrain> terrain;
    int64_t group_node = 6068;
};

// ---------------- WorldKernel ----------------

WorldKernel::WorldKernel(WorldKernelConfig cfg) :
        config_(std::move(cfg)),
        fold_registry_(std::make_unique<sim::FoldRegistry>(1024, sim::FoldThrashConfig{ 10.0, 5.0, 4 })) {
    human::FocusRules rules;
    rules.enter_radius_m = 60.0;
    rules.exit_radius_m = 90.0;
    rules.refold_cooldown_s = 15.0;
    focus_gate_.set_rules(rules);
}

WorldKernel::~WorldKernel() {
    teardown();
}

void WorldKernel::set_config(WorldKernelConfig cfg) {
    config_ = std::move(cfg);
}

void WorldKernel::teardown() {
    // 严格逆序销毁：先注销折叠提供者，再销毁注册表，再释放服务，最后释放只读自然包
    if (registry_) {
        registry_->unregister_fold_providers();
        registry_.reset();
    }
    settlement_svc_.reset();
    ecology_svc_.reset();
    water_svc_.reset();
    terrain_svc_.reset();
    climate_svc_.reset();
    pack_.reset();
    booted_ = false;
    last_graph_valid_ = false;
    sim_time_s_ = 0.0;
    focus_active_ = false;
    focus_windows_.clear();
    last_settlement_states_.clear();
}

bool WorldKernel::load_natural_pack(std::string &r_error) {
    r_error.clear();
    const std::string dir = resolve_path(config_.pack_dir);
    auto data = std::make_unique<NaturalPackData>();
    data->group_node = config_.group_node;

    const std::string tail = std::filesystem::path(dir).filename().string();
    if (!tail.empty()) {
        char *end = nullptr;
        const long v = std::strtol(tail.c_str(), &end, 10);
        if (end && *end == '\0' && v > 0) {
            data->group_node = static_cast<int64_t>(v);
        }
    }

    const std::string tbytes = read_file_bytes(dir + "/terrain.bin");
    if (tbytes.empty()) {
        r_error = "无法读取自然包 terrain.bin: " + dir;
        return false;
    }
    data->grid = std::make_unique<WorldGrid>();
    if (!parse_world_grid(reinterpret_cast<const uint8_t *>(tbytes.data()), tbytes.size(), *data->grid, r_error)) {
        r_error = "解析 terrain.bin 失败: " + r_error;
        return false;
    }
    restore_natural_landcover(*data->grid);

    const std::string rvbytes = read_file_bytes(dir + "/rivers.tsv");
    if (!rvbytes.empty()) {
        std::string rerr;
        parse_source_rivers(rvbytes, *data->grid, rerr);
    }

    data->lakes = std::make_unique<WorldLakes>();
    const std::string lkbytes = read_file_bytes(dir + "/lakes.tsv");
    if (!lkbytes.empty()) {
        std::string rerr;
        parse_lakes(lkbytes, data->grid->res, *data->lakes, rerr);
    }

    data->resources = std::make_unique<ResourceData>();
    const std::string rsbytes = read_file_bytes(dir + "/resources.tsv");
    if (!rsbytes.empty()) {
        std::string rerr;
        parse_resources(rsbytes, *data->resources, rerr);
    }

    data->sites = std::make_unique<WorldSites>();
    const std::string stbytes = read_file_bytes(dir + "/sites.tsv");
    if (stbytes.empty() || !parse_world_sites(stbytes, *data->sites, r_error)) {
        r_error = "无法解析自然包 sites.tsv: " + r_error;
        return false;
    }

    data->terrain = std::make_unique<WorldTerrain>(*data->grid, data->sites->terrain_islands(),
                                                   static_cast<uint64_t>(data->group_node));
    if (!data->lakes->empty()) {
        data->terrain->set_calm_cells(lake_ground_mask(*data->grid, *data->lakes));
    }
    if (!data->terrain->valid()) {
        r_error = "自然包 WorldTerrain 初始化无效";
        return false;
    }

    pack_ = std::move(data);
    return true;
}

bool WorldKernel::assemble_and_boot(std::string &r_error) {
    r_error.clear();
    teardown();
    last_error_.clear();
    fold_registry_->clear_events();

    registry_ = std::make_unique<WorldServiceRegistry>();

    // 1. 先实例化勾选的模块并注册进内部 WorldServiceRegistry，确保缺硬依赖时也能生成完整依赖图供诊断标红
    if (config_.modules.planet_climate) {
        climate_svc_ = std::make_shared<services::climate::PlanetClimateService>();
        if (!registry_->register_module(climate_svc_, r_error)) {
            last_error_ = r_error;
            return false;
        }
    }
    if (config_.modules.terrain_geology) {
        terrain_svc_ = std::make_shared<services::terrain::TerrainGeologyService>();
        if (!registry_->register_module(terrain_svc_, r_error)) {
            last_error_ = r_error;
            return false;
        }
    }
    if (config_.modules.water_hydrology) {
        water_svc_ = std::make_shared<services::water::WaterHydrologyService>();
        if (!registry_->register_module(water_svc_, r_error)) {
            last_error_ = r_error;
            return false;
        }
    }
    if (config_.modules.ecology_resources) {
        ecology_svc_ = std::make_shared<services::ecology::EcologyResourcesService>();
        if (!registry_->register_module(ecology_svc_, r_error)) {
            last_error_ = r_error;
            return false;
        }
    }
    if (config_.modules.building_settlement) {
        settlement_svc_ = std::make_shared<human::service::BuildingSettlementService>();
        if (!registry_->register_module(settlement_svc_, r_error)) {
            last_error_ = r_error;
            return false;
        }
    }

    if (registry_->module_count() == 0) {
        r_error = "未启用任何世界服务模块，无法启动 WorldKernel";
        last_error_ = r_error;
        return false;
    }

    // 2. 执行硬依赖校验与拓扑排序（缺失必须硬依赖立刻拦截并返回清晰中文诊断）
    ResolvedDependencyGraph graph;
    if (!registry_->resolve_and_validate(graph, r_error)) {
        last_graph_valid_ = false;
        last_error_ = r_error;
        return false;
    }
    last_graph_valid_ = true;

    // 3. 按世界底座模式准备数据源（不改变依赖门禁结果）
    const std::string cfg_path = resolve_path(config_.config_tsv_path);
    const std::string cfg_text = read_file_bytes(cfg_path);

    if (climate_svc_) {
        if (cfg_text.empty()) {
            r_error = "planet_climate 无法读取配置文件: " + cfg_path;
            last_error_ = r_error;
            return false;
        }
        if (!climate_svc_->load_config_tsv(config_.seed, cfg_text, r_error)) {
            last_error_ = r_error;
            return false;
        }
    }

    if (config_.base_mode == WorldBaseMode::SyntheticValley) {
        const double hw = std::max(1.0, config_.synthetic_channel_half_width_m);
        const double slope = std::max(0.01, config_.valley_bank_slope);
        const double depth = std::max(0.2, config_.synthetic_water_depth_m);
        const double ext = std::max(40.0, config_.synthetic_half_extent_m);

        if (terrain_svc_) {
            terrain_svc_->set_synthetic_surface(SyntheticTerrainSurface::make_v_valley(
                    config_.valley_base_elevation_m, hw, slope, depth, 0.0, ext));
        }
        if (water_svc_) {
            services::water::SyntheticWaterChannelSpec ch;
            ch.channel_center_x = 0.0;
            ch.channel_half_width_m = hw;
            ch.bed_elevation_m = config_.valley_base_elevation_m - depth;
            ch.water_depth_m = depth;
            ch.water_surface_y_m = config_.valley_base_elevation_m;
            ch.floodplain_half_width_m = 10.0;
            ch.flow_speed_mps = 1.25;
            ch.flow_dir_x = 0.0;
            ch.flow_dir_z = 1.0;
            ch.discharge_m3s = std::max(0.5, config_.synthetic_discharge_m3s);
            ch.channel_slope = 0.01;
            ch.min_z_m = -ext;
            ch.max_z_m = ext;
            water_svc_->set_synthetic_channel(ch);
        }
        if (ecology_svc_) {
            ecology_svc_->set_synthetic_mode();
        }
        if (settlement_svc_) {
            human::service::SettlementGenesisConfig scfg;
            scfg.recipe_id = config_.settlement_recipe;
            scfg.seed = config_.seed;
            scfg.history_days = config_.history_days;
            scfg.group_node = static_cast<int32_t>(config_.group_node);
            scfg.spawn_default_on_synthetic = config_.auto_spawn_synthetic_settlement;
            scfg.synthetic_spec = make_synthetic_valley_settlement_spec(config_.seed);
            settlement_svc_->set_genesis_config(scfg);
            settlement_svc_->set_start_calendar_day(config_.start_calendar_day);
            settlement_svc_->set_active_climate_group(config_.group_node);
        }
    } else if (config_.base_mode == WorldBaseMode::NativeGenesis) {
        if (cfg_text.empty()) {
            r_error = "NativeGenesis 底座无法读取配置文件: " + cfg_path;
            last_error_ = r_error;
            return false;
        }
        services::climate::ClimateConfigBundle cfg_bundle;
        if (!services::climate::parse_climate_config_tsv(cfg_text, cfg_bundle, r_error)) {
            last_error_ = r_error;
            return false;
        }
        // 关闭高耗时微尺度流域离线重演，保持毫秒～秒级联调
        cfg_bundle.island.num["watershed.enabled"] = 0.0;

        if (terrain_svc_) {
            // 若气候服务已启用则先取切片，否则临时计算一次切片以支持 NativeGenesis 下的任意裁剪子集
            std::shared_ptr<services::climate::PlanetClimateService> slice_src = climate_svc_;
            if (!slice_src) {
                slice_src = std::make_shared<services::climate::PlanetClimateService>();
                if (!slice_src->load_config_tsv(config_.seed, cfg_text, r_error) || !slice_src->genesis_step(r_error)) {
                    last_error_ = r_error;
                    return false;
                }
            } else if (!slice_src->is_generated()) {
                if (!slice_src->genesis_step(r_error)) {
                    last_error_ = r_error;
                    return false;
                }
            }
            const auto ci = services::climate::make_node_climate_inputs(
                    slice_src->world().islands, slice_src->world().climate,
                    config_.group_node, config_.seed, cfg_bundle.planet);
            terrain_svc_->set_native_climate_slice(slice_src->slice(), ci, cfg_bundle.island);
        }
        if (water_svc_) {
            water_svc_->set_native_config(cfg_bundle.island, 1, true);
        }
        if (ecology_svc_) {
            ecology_svc_->set_native_config(cfg_bundle.island);
        }
        if (settlement_svc_) {
            human::service::SettlementGenesisConfig scfg;
            scfg.recipe_id = config_.settlement_recipe;
            scfg.seed = config_.seed;
            scfg.history_days = config_.history_days;
            scfg.group_node = static_cast<int32_t>(config_.group_node);
            settlement_svc_->set_genesis_config(scfg);
            settlement_svc_->set_start_calendar_day(config_.start_calendar_day);
            settlement_svc_->set_active_climate_group(config_.group_node);
        }
    } else {
        // NaturalPack 真实自然岛包模式
        if (terrain_svc_ || water_svc_ || ecology_svc_ || settlement_svc_) {
            if (!load_natural_pack(r_error)) {
                last_error_ = r_error;
                return false;
            }
            config_.group_node = pack_->group_node;
        }
        if (terrain_svc_) {
            terrain_svc_->bind_natural_pack(*pack_->grid, *pack_->terrain);
        }
        if (water_svc_) {
            water_svc_->bind_natural_pack(*pack_->grid, *pack_->terrain,
                                          pack_->lakes && !pack_->lakes->empty() ? pack_->lakes.get() : nullptr,
                                          static_cast<double>(config_.start_calendar_day));
        }
        if (ecology_svc_) {
            ecology_svc_->bind_natural_pack(*pack_->grid,
                                            pack_->resources && !pack_->resources->deposits.empty() ? pack_->resources.get() : nullptr);
        }
        if (settlement_svc_) {
            human::service::SettlementGenesisConfig scfg;
            scfg.recipe_id = config_.settlement_recipe;
            scfg.seed = config_.seed;
            scfg.history_days = config_.history_days;
            scfg.group_node = static_cast<int32_t>(config_.group_node);
            scfg.natural_grid = pack_->grid.get();
            scfg.natural_terrain = pack_->terrain.get();
            scfg.natural_resources = (pack_->resources && !pack_->resources->deposits.empty()) ? pack_->resources.get() : nullptr;
            settlement_svc_->set_genesis_config(scfg);
            settlement_svc_->set_start_calendar_day(config_.start_calendar_day);
            settlement_svc_->set_active_climate_group(config_.group_node);
        }
    }

    // 4. 严格按 bind_all -> register_fold_providers -> run_genesis_all 启动
    if (!registry_->bind_all(r_error)) {
        last_error_ = r_error;
        return false;
    }
    registry_->register_fold_providers(*fold_registry_);
    if (!registry_->run_genesis_all(r_error)) {
        last_error_ = r_error;
        return false;
    }

    if (settlement_svc_) {
        settlement_svc_->sync_overlay_view();
    }

    booted_ = true;
    sim_time_s_ = 0.0;
    compute_suggested_anchor();
    snapshot_settlement_fold_states();
    focus_active_ = false;
    focus_gate_ = human::SpatialFoldGate(focus_gate_.rules());
    return true;
}

void WorldKernel::compute_suggested_anchor() {
    anchor_x_ = 0.0;
    anchor_z_ = 0.0;
    if (settlement_svc_ && !settlement_svc_->grown_clusters().empty()) {
        const auto &gc = settlement_svc_->grown_clusters().begin()->second;
        if (std::isfinite(gc.hub_x) && std::isfinite(gc.hub_z)) {
            anchor_x_ = gc.hub_x;
            anchor_z_ = gc.hub_z;
            return;
        }
    }
    if (pack_ && pack_->terrain && pack_->terrain->has_rivers()) {
        for (const auto &stem : pack_->terrain->get_rivers().get_stems()) {
            if (stem.v.size() >= 4) {
                const auto &pt = stem.v[stem.v.size() / 2];
                anchor_x_ = pt.x;
                anchor_z_ = pt.z;
                return;
            }
        }
    }
    double min_x = 0.0, min_z = 0.0, max_x = 0.0, max_z = 0.0;
    if (query_world_bounds(min_x, min_z, max_x, max_z)) {
        anchor_x_ = 0.5 * (min_x + max_x);
        anchor_z_ = 0.5 * (min_z + max_z);
    }
}

bool WorldKernel::query_world_bounds(double &r_min_x, double &r_min_z, double &r_max_x, double &r_max_z) const {
    if (config_.base_mode == WorldBaseMode::SyntheticValley) {
        const double ext = std::max(40.0, config_.synthetic_half_extent_m);
        r_min_x = -ext;
        r_max_x = ext;
        r_min_z = -ext;
        r_max_z = ext;
        return true;
    }
    if (terrain_svc_ && terrain_svc_->query_bounds(r_min_x, r_min_z, r_max_x, r_max_z)) {
        return true;
    }
    if (pack_ && pack_->grid && !pack_->grid->empty()) {
        r_min_x = pack_->grid->min_x();
        r_max_x = pack_->grid->max_x();
        r_min_z = pack_->grid->min_z();
        r_max_z = pack_->grid->max_z();
        return true;
    }
    return false;
}

int32_t WorldKernel::current_calendar_day() const noexcept {
    double day_s = 86400.0;
    if (climate_svc_ && climate_svc_->day_seconds() > 0.0) {
        day_s = climate_svc_->day_seconds();
    }
    return config_.start_calendar_day + static_cast<int32_t>(std::floor(sim_time_s_ / day_s));
}

WorldPointInspection WorldKernel::inspect_point(double x_m, double z_m) const {
    WorldPointInspection out;
    out.x_m = x_m;
    out.z_m = z_m;

    // 1. 地形与岩土
    double elev_for_climate = 0.0;
    if (terrain_svc_) {
        out.has_terrain = true;
        const TerrainSurfaceSample ts = terrain_svc_->sample(x_m, z_m);
        out.land = ts.land;
        out.terrain_water = ts.water;
        out.raw_elevation_m = ts.raw_elevation_m;
        out.effective_elevation_m = ts.effective_elevation_m;
        out.slope = ts.slope();
        out.grad_x = ts.grad_x;
        out.grad_z = ts.grad_z;
        out.shore_dist_m = ts.shore_dist_m;
        out.rock_hardness_01 = ts.rock_hardness_01;
        out.soil_thickness_m = ts.soil_thickness_m;
        if (ts.land && std::isfinite(ts.effective_elevation_m)) {
            elev_for_climate = ts.effective_elevation_m;
        }
    }

    // 2. 气候
    if (climate_svc_ && climate_svc_->is_generated()) {
        out.has_climate = true;
        const double ds = climate_svc_->day_seconds() > 0.0 ? climate_svc_->day_seconds() : 86400.0;
        const double abs_day = static_cast<double>(config_.start_calendar_day) + sim_time_s_ / ds;
        const double day_floor = std::floor(abs_day);
        const double tod01 = std::clamp(abs_day - day_floor, 0.0, 1.0);
        DailyWeatherSample ws;
        if (climate_svc_->sample_daily_weather(config_.group_node, static_cast<int32_t>(day_floor),
                                               tod01, elev_for_climate, ws) && ws.valid) {
            out.climate_valid = true;
            out.calendar_day = ws.calendar_day;
            out.season = ws.season;
            out.weather_type = ws.weather_type;
            out.temp_c = ws.temp_c;
            out.ref_temp_c = ws.ref_temp_c;
            out.precip_mm = ws.precip_mm;
            out.rain_intensity_mm_h = ws.rain_intensity_mm_h;
            out.is_raining = ws.is_raining;
            out.wind_speed_ms = ws.wind_speed_ms;
            out.wind_from_deg = ws.wind_from_deg;
        }
    }

    // 3. 水系与水动力
    if (water_svc_ && water_svc_->is_generated()) {
        out.has_water = true;
        const WaterPointSample ws = water_svc_->sample_water(x_m, z_m);
        out.water_present = ws.has_water;
        out.water_depth_m = ws.water_depth_m;
        out.water_surface_y_m = ws.water_surface_y_m;
        out.flow_speed_mps = ws.flow_speed_mps;
        out.flow_dir_x = ws.flow_dir_x;
        out.flow_dir_z = ws.flow_dir_z;
        out.floodplain_risk_01 = ws.floodplain_risk_01;
        out.available_stream_power_kw = ws.available_stream_power_kw;
    }

    // 4. 生态与天然矿脉
    if (ecology_svc_ && ecology_svc_->is_generated()) {
        out.has_ecology = true;
        const EcologyPointSample es = ecology_svc_->sample_ecology(x_m, z_m);
        out.ecology_valid = es.valid;
        out.landcover_code = es.landcover_code;
        out.forest_01 = es.forest_01;
        out.shrub_01 = es.shrub_01;
        out.grass_01 = es.grass_01;
        out.ore_01 = es.ore_01;
        out.stone_01 = es.stone_01;
        out.clay_01 = es.clay_01;
        out.gravel_01 = es.gravel_01;
        out.placer_01 = es.placer_01;
        out.sulfur_01 = es.sulfur_01;
        out.salt_01 = es.salt_01;
    }

    // 5. 建筑群与聚落
    if (settlement_svc_) {
        out.has_settlement = true;
        const int32_t gx = human::building::world_to_cell(x_m);
        const int32_t gz = human::building::world_to_cell(z_m);
        out.grid_x = gx;
        out.grid_z = gz;

        const auto ov = settlement_svc_->surface().snapshot();
        if (ov && ov->active_near(x_m, z_m, 0.0)) {
            out.surface_graded = true;
        }

        const auto &bw = settlement_svc_->buildings();
        const human::building::GridCell3 key0{ gx, gz, 0 };
        const auto hfn = settlement_svc_->make_terrain_height_fn(true);
        const auto col = human::building::sample_building_profile_at(bw, hfn, x_m, z_m);
        if (col.has_building) {
            out.in_building = true;
            out.story = 0;
            out.foundation_kind = foundation_kind_key(col.foundation);
            out.floor_y_m = col.floor_y;
            out.roof_y_m = col.roof_y;
            out.support_bottom_y_m = col.has_support ? col.support_bottom_y : col.floor_y;
        }
        const auto rid = bw.room_at(key0);
        if (const auto *rm = bw.find_room(rid)) {
            out.in_building = true;
            out.room_id = rm->id;
            out.room_kind = room_kind_key(rm->kind);
            out.suite_id = rm->suite_id;
            out.shelter_rain = rm->shield.rain_shield;
            out.thermal_insulation = rm->shield.thermal_shield;
            out.lock_security = rm->shield.security_shield;
        }
    }

    return out;
}

std::string WorldKernel::inspect_point_json(double x_m, double z_m) const {
    const WorldPointInspection p = inspect_point(x_m, z_m);
    std::string out;
    out.reserve(1024);
    out += "{\"x_m\":"; json_num(out, p.x_m, 2);
    out += ",\"z_m\":"; json_num(out, p.z_m, 2);

    out += ",\"climate\":{\"enabled\":"; json_bool(out, p.has_climate);
    out += ",\"valid\":"; json_bool(out, p.climate_valid);
    out += ",\"calendar_day\":" + std::to_string(p.calendar_day);
    out += ",\"season\":" + std::to_string(p.season);
    out += ",\"weather_type\":" + std::to_string(static_cast<int>(p.weather_type));
    out += ",\"temp_c\":"; json_num(out, p.temp_c, 2);
    out += ",\"ref_temp_c\":"; json_num(out, p.ref_temp_c, 2);
    out += ",\"precip_mm\":"; json_num(out, p.precip_mm, 3);
    out += ",\"rain_intensity_mm_h\":"; json_num(out, p.rain_intensity_mm_h, 4);
    out += ",\"is_raining\":"; json_bool(out, p.is_raining);
    out += ",\"wind_speed_ms\":"; json_num(out, p.wind_speed_ms, 2);
    out += ",\"wind_from_deg\":"; json_num(out, p.wind_from_deg, 1);
    out += "}";

    out += ",\"terrain\":{\"enabled\":"; json_bool(out, p.has_terrain);
    out += ",\"land\":"; json_bool(out, p.land);
    out += ",\"water\":"; json_bool(out, p.terrain_water);
    out += ",\"raw_elevation_m\":"; json_num(out, p.raw_elevation_m, 3);
    out += ",\"effective_elevation_m\":"; json_num(out, p.effective_elevation_m, 3);
    out += ",\"slope\":"; json_num(out, p.slope, 4);
    out += ",\"grad_x\":"; json_num(out, p.grad_x, 4);
    out += ",\"grad_z\":"; json_num(out, p.grad_z, 4);
    out += ",\"shore_dist_m\":"; json_num(out, p.shore_dist_m, 2);
    out += ",\"rock_hardness_01\":"; json_num(out, p.rock_hardness_01, 3);
    out += ",\"soil_thickness_m\":"; json_num(out, p.soil_thickness_m, 3);
    out += "}";

    out += ",\"water\":{\"enabled\":"; json_bool(out, p.has_water);
    out += ",\"has_water\":"; json_bool(out, p.water_present);
    out += ",\"water_depth_m\":"; json_num(out, p.water_depth_m, 3);
    out += ",\"water_surface_y_m\":"; json_num(out, p.water_surface_y_m, 3);
    out += ",\"flow_speed_mps\":"; json_num(out, p.flow_speed_mps, 3);
    out += ",\"flow_dir_x\":"; json_num(out, p.flow_dir_x, 3);
    out += ",\"flow_dir_z\":"; json_num(out, p.flow_dir_z, 3);
    out += ",\"floodplain_risk_01\":"; json_num(out, p.floodplain_risk_01, 3);
    out += ",\"available_stream_power_kw\":"; json_num(out, p.available_stream_power_kw, 3);
    out += "}";

    out += ",\"ecology\":{\"enabled\":"; json_bool(out, p.has_ecology);
    out += ",\"valid\":"; json_bool(out, p.ecology_valid);
    out += ",\"landcover_code\":" + std::to_string(static_cast<int>(p.landcover_code));
    out += ",\"forest_01\":"; json_num(out, p.forest_01, 3);
    out += ",\"shrub_01\":"; json_num(out, p.shrub_01, 3);
    out += ",\"grass_01\":"; json_num(out, p.grass_01, 3);
    out += ",\"ore_01\":"; json_num(out, p.ore_01, 3);
    out += ",\"stone_01\":"; json_num(out, p.stone_01, 3);
    out += ",\"clay_01\":"; json_num(out, p.clay_01, 3);
    out += ",\"gravel_01\":"; json_num(out, p.gravel_01, 3);
    out += ",\"placer_01\":"; json_num(out, p.placer_01, 3);
    out += ",\"sulfur_01\":"; json_num(out, p.sulfur_01, 3);
    out += ",\"salt_01\":"; json_num(out, p.salt_01, 3);
    out += "}";

    out += ",\"settlement\":{\"enabled\":"; json_bool(out, p.has_settlement);
    out += ",\"in_building\":"; json_bool(out, p.in_building);
    out += ",\"surface_graded\":"; json_bool(out, p.surface_graded);
    out += ",\"grid_x\":" + std::to_string(p.grid_x);
    out += ",\"grid_z\":" + std::to_string(p.grid_z);
    out += ",\"story\":" + std::to_string(p.story);
    out += ",\"room_id\":" + std::to_string(p.room_id);
    out += ",\"room_kind\":"; json_str(out, p.room_kind);
    out += ",\"suite_id\":" + std::to_string(p.suite_id);
    out += ",\"shelter_rain\":"; json_num(out, p.shelter_rain, 3);
    out += ",\"thermal_insulation\":"; json_num(out, p.thermal_insulation, 3);
    out += ",\"lock_security\":"; json_num(out, p.lock_security, 3);
    out += ",\"foundation_kind\":"; json_str(out, p.foundation_kind);
    out += ",\"floor_y_m\":"; json_num(out, p.floor_y_m, 3);
    out += ",\"roof_y_m\":"; json_num(out, p.roof_y_m, 3);
    out += ",\"support_bottom_y_m\":"; json_num(out, p.support_bottom_y_m, 3);
    out += "}}";
    return out;
}

CombinedProfileResult WorldKernel::sample_combined_profile(
        double x0, double z0, double x1, double z1, int samples) const {
    CombinedProfileResult res;
    res.x0 = x0;
    res.z0 = z0;
    res.x1 = x1;
    res.z1 = z1;
    res.length_m = std::hypot(x1 - x0, z1 - z0);
    const int n = std::clamp(samples, 2, 512);
    res.samples.reserve(static_cast<size_t>(n));

    human::building::TerrainHeightFn hfn;
    if (settlement_svc_) {
        hfn = settlement_svc_->make_terrain_height_fn(true);
    }

    for (int i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(n - 1);
        const double x = x0 + (x1 - x0) * t;
        const double z = z0 + (z1 - z0) * t;

        CombinedProfileSample sp;
        sp.s_m = res.length_m * t;
        sp.x_m = x;
        sp.z_m = z;

        if (terrain_svc_) {
            const TerrainSurfaceSample ts = terrain_svc_->sample(x, z);
            sp.land = ts.land;
            sp.raw_ground_y_m = ts.raw_elevation_m;
            sp.effective_ground_y_m = ts.effective_elevation_m;
            if (settlement_svc_ && ts.land) {
                const double gy = human::service::SurfaceViewTerrainProbe::sample_ground_y(
                        *terrain_svc_, &settlement_svc_->surface(), x, z, true);
                if (std::isfinite(gy)) {
                    sp.effective_ground_y_m = gy;
                }
            }
        }

        if (water_svc_ && water_svc_->is_generated()) {
            const WaterPointSample ws = water_svc_->sample_water(x, z);
            sp.has_water = ws.has_water;
            sp.water_surface_y_m = ws.water_surface_y_m;
            sp.water_depth_m = ws.water_depth_m;
            sp.floodplain_risk_01 = ws.floodplain_risk_01;
        }

        if (settlement_svc_) {
            const auto col = human::building::sample_building_profile_at(
                    settlement_svc_->buildings(), hfn, x, z);
            sp.has_building = col.has_building;
            sp.has_floor = col.has_floor;
            sp.has_support = col.has_support;
            sp.foundation_kind = foundation_kind_key(col.foundation);
            sp.standalone_facility = col.standalone_facility;
            sp.floor_y_m = col.floor_y;
            sp.roof_y_m = col.roof_y;
            sp.support_top_y_m = col.support_top_y;
            sp.support_bottom_y_m = col.support_bottom_y;
        }

        res.samples.push_back(std::move(sp));
    }
    return res;
}

std::string WorldKernel::combined_profile_json(double x0, double z0, double x1, double z1, int samples) const {
    const CombinedProfileResult prof = sample_combined_profile(x0, z0, x1, z1, samples);
    std::string out;
    out.reserve(prof.samples.size() * 140 + 128);
    out += "{\"x0\":"; json_num(out, prof.x0, 2);
    out += ",\"z0\":"; json_num(out, prof.z0, 2);
    out += ",\"x1\":"; json_num(out, prof.x1, 2);
    out += ",\"z1\":"; json_num(out, prof.z1, 2);
    out += ",\"length_m\":"; json_num(out, prof.length_m, 2);
    out += ",\"samples\":[";
    for (size_t i = 0; i < prof.samples.size(); ++i) {
        if (i > 0) out.push_back(',');
        const auto &s = prof.samples[i];
        out += "{\"s\":"; json_num(out, s.s_m, 2);
        out += ",\"x\":"; json_num(out, s.x_m, 2);
        out += ",\"z\":"; json_num(out, s.z_m, 2);
        out += ",\"land\":"; json_bool(out, s.land);
        out += ",\"raw_y\":"; json_num(out, s.raw_ground_y_m, 3);
        out += ",\"eff_y\":"; json_num(out, s.effective_ground_y_m, 3);
        out += ",\"has_water\":"; json_bool(out, s.has_water);
        out += ",\"water_y\":"; json_num(out, s.water_surface_y_m, 3);
        out += ",\"water_depth\":"; json_num(out, s.water_depth_m, 3);
        out += ",\"flood_risk\":"; json_num(out, s.floodplain_risk_01, 3);
        out += ",\"has_b\":"; json_bool(out, s.has_building);
        out += ",\"has_floor\":"; json_bool(out, s.has_floor);
        out += ",\"has_sup\":"; json_bool(out, s.has_support);
        out += ",\"foundation\":"; json_str(out, s.foundation_kind);
        out += ",\"floor_y\":"; json_num(out, s.floor_y_m, 3);
        out += ",\"roof_y\":"; json_num(out, s.roof_y_m, 3);
        out += ",\"sup_top_y\":"; json_num(out, s.support_top_y_m, 3);
        out += ",\"sup_bot_y\":"; json_num(out, s.support_bottom_y_m, 3);
        out.push_back('}');
    }
    out += "]}";
    return out;
}

void WorldKernel::snapshot_settlement_fold_states() {
    last_settlement_states_.clear();
    if (!settlement_svc_ || !settlement_svc_->fold_provider()) {
        return;
    }
    const sim::ProviderFoldSnapshot snap = settlement_svc_->fold_provider()->collect_fold_snapshot();
    for (const auto &u : snap.units) {
        last_settlement_states_[u.scope_path] = u.fold_state;
    }
}

void WorldKernel::record_module_fold_change(const std::string &scope_path, const std::string &system,
                                            sim::FoldState from_state, sim::FoldState to_state,
                                            const char *from_repr, const char *to_repr,
                                            sim::FoldStateReason reason, const std::string &guard_name,
                                            double transition_us) {
    if (from_state == to_state) {
        return;
    }
    sim::FoldTransitionEvent ev;
    ev.sim_time_s = sim_time_s_;
    ev.scope_path = scope_path;
    ev.system = system;
    ev.from_state = from_state;
    ev.to_state = to_state;
    ev.from_repr = from_repr;
    ev.to_repr = to_repr;
    ev.reason = reason;
    ev.guard_name = guard_name;
    ev.transition_us = transition_us;
    fold_registry_->record_transition(std::move(ev));
}

void WorldKernel::step_world(double dt_s, const human::FocusWindows &focus) {
    if (!booted_ || !registry_) {
        return;
    }
    const double safe_dt = (std::isfinite(dt_s) && dt_s >= 0.0) ? dt_s : 0.0;
    focus_windows_ = focus;

    if (settlement_svc_) {
        settlement_svc_->set_focus_windows(focus_windows_);
    }

    const auto t0 = std::chrono::steady_clock::now();
    registry_->step_runtime_all(safe_dt);
    sim_time_s_ += safe_dt;
    const double step_us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();

    // 依多焦点窗口空间回滞门控同步四大自然服务的观测折叠态并记录真实状态切换事件
    const bool near_focus = focus_gate_.update(anchor_x_, anchor_z_, 48.0, focus_windows_, safe_dt);
    if (near_focus != focus_active_) {
        focus_active_ = near_focus;
        const auto reason = near_focus ? sim::FoldStateReason::ForcedFineNearPlayer
                                       : sim::FoldStateReason::FarDistanceFolded;
        const char *guard = near_focus ? "focus_enter_ring" : "focus_exit_cooldown";

        if (water_svc_ && water_svc_->is_generated()) {
            const sim::FoldState prev = water_svc_->fold_state();
            const sim::FoldState next = near_focus ? sim::FoldState::Unfolded : sim::FoldState::Periodic;
            water_svc_->set_fold_observation(next, reason, near_focus ? "near_focus_active" : "far_stage_curve");
            record_module_fold_change("/world/water_hydrology", "water_hydrology", prev, next,
                                      "periodic_hydro", "unfolded_hydro", reason, guard, step_us * 0.25);
        }
        if (terrain_svc_) {
            const sim::FoldState prev = terrain_svc_->fold_state();
            const sim::FoldState next = near_focus ? sim::FoldState::Unfolded : sim::FoldState::Steady;
            terrain_svc_->set_fold_observation(next, reason, near_focus ? "near_focus_grading" : "far_static_dem");
            record_module_fold_change("/world/terrain_geology", "terrain_geology", prev, next,
                                      "static_dem", "active_dem", reason, guard, step_us * 0.20);
        }
        if (ecology_svc_ && ecology_svc_->is_generated()) {
            const sim::FoldState prev = ecology_svc_->fold_state();
            const sim::FoldState next = near_focus ? sim::FoldState::Unfolded : sim::FoldState::Steady;
            ecology_svc_->set_fold_observation(next, reason, near_focus ? "near_focus_canopy" : "far_static_eco");
            record_module_fold_change("/world/ecology_resources", "ecology_resources", prev, next,
                                      "static_eco", "active_eco", reason, guard, step_us * 0.20);
        }
        if (climate_svc_ && climate_svc_->is_generated()) {
            const sim::FoldState prev = climate_svc_->fold_state();
            const sim::FoldState next = near_focus ? sim::FoldState::Unfolded : sim::FoldState::Periodic;
            climate_svc_->set_fold_observation(next, reason, near_focus ? "near_focus_forcing" : "season_calendar_table");
            record_module_fold_change("/world/planet_climate", "planet_climate", prev, next,
                                      "season_table", "live_forcing", reason, guard, step_us * 0.15);
        }
    }

    // 同步捕获 building_settlement 内部经济/地表折叠态切换事件
    if (settlement_svc_ && settlement_svc_->fold_provider()) {
        const sim::ProviderFoldSnapshot snap = settlement_svc_->fold_provider()->collect_fold_snapshot();
        for (const auto &u : snap.units) {
            const auto it = last_settlement_states_.find(u.scope_path);
            if (it != last_settlement_states_.end() && it->second != u.fold_state) {
                record_module_fold_change(u.scope_path, u.system, it->second, u.fold_state,
                                          u.representation.c_str(), u.representation.c_str(),
                                          u.state_reason, u.tightest_guard.empty() ? "focus_gate" : u.tightest_guard,
                                          u.cpu_us_ema);
            }
            last_settlement_states_[u.scope_path] = u.fold_state;
        }
    }
}

size_t WorldKernel::simulate_boundary_thrash(int toggles) {
    const int count = std::clamp(toggles, 4, 32);
    const std::string target_scope = water_svc_ ? "/world/water_hydrology"
                                                : (terrain_svc_ ? "/world/terrain_geology" : "/world/kernel_probe");
    const std::string target_sys = water_svc_ ? "water_hydrology"
                                              : (terrain_svc_ ? "terrain_geology" : "world_kernel");

    sim::FoldState cur = sim::FoldState::Periodic;
    for (int i = 0; i < count; ++i) {
        sim_time_s_ += 0.5;
        const bool expand = (i % 2 == 0);
        const sim::FoldState next = expand ? sim::FoldState::Unfolded : sim::FoldState::Periodic;
        if (water_svc_) {
            water_svc_->set_fold_observation(next,
                    expand ? sim::FoldStateReason::GuardTripped : sim::FoldStateReason::CooldownWaiting,
                    "boundary_thrash_sim");
        }
        record_module_fold_change(target_scope, target_sys, cur, next,
                expand ? "periodic_stage" : "unfolded_local",
                expand ? "unfolded_local" : "periodic_stage",
                expand ? sim::FoldStateReason::GuardTripped : sim::FoldStateReason::CooldownWaiting,
                "focus_ring_jitter", 42.0 + i * 3.0);
        cur = next;
    }

    const sim::FoldSummary sum = fold_registry_->summarize(8);
    return sum.thrashing_alerts.size();
}

void WorldKernel::clear_fold_events() {
    if (fold_registry_) {
        fold_registry_->clear_events();
    }
}

std::string WorldKernel::fold_summary_json(size_t top_k) const {
    return fold_registry_->summary_json(top_k);
}

std::string WorldKernel::fold_events_json(uint64_t since_seq, size_t limit) const {
    return fold_registry_->events_json(since_seq, limit);
}

WorldShadowParityReport WorldKernel::run_shadow_parity_check(double duration_s, bool is_raining) const {
    WorldShadowParityReport rep;
    rep.duration_s = std::max(100.0, duration_s);
    rep.is_raining = is_raining;

    // 1. 建筑聚落经济/仓储双轨对拍（隔离镜像，零污染当前活跃世界）
    human::service::BuildingSettlementService temp_settlement;
    const human::service::BuildingSettlementService &target = settlement_svc_ ? *settlement_svc_ : temp_settlement;
    const auto sh = target.run_shadow_dual_track_check(rep.duration_s, is_raining);
    rep.settlement_checked = true;
    rep.settlement_ok = sh.ok;
    rep.fine_cycles = sh.fine_cycles;
    rep.fold_cycles = sh.fold_cycles;
    rep.fine_ingot = sh.fine_ingot;
    rep.fold_ingot = sh.fold_ingot;
    rep.fine_dry_grain = sh.fine_dry_grain;
    rep.fold_dry_grain = sh.fold_dry_grain;
    rep.fine_spoil = sh.fine_spoil;
    rep.fold_spoil = sh.fold_spoil;
    rep.settlement_residual = sh.max_residual;

    // 2. 气候两段梯形雨强积分守恒对拍（精细 240 步梯形积分 vs 当日降水量真值）
    if (climate_svc_ && climate_svc_->is_generated()) {
        rep.climate_checked = true;
        const double prev_mm = 4.2;
        const double cur_mm = is_raining ? 12.6 : 0.0;
        const double next_mm = 2.8;
        constexpr int STEPS = 240;
        double sum_mm = 0.0;
        const double dh = 24.0 / static_cast<double>(STEPS);
        for (int i = 0; i < STEPS; ++i) {
            const double t0 = static_cast<double>(i) / STEPS;
            const double t1 = static_cast<double>(i + 1) / STEPS;
            const double r0 = services::climate::PlanetClimateService::reconstruct_rain_intensity_mm_h(
                    prev_mm, cur_mm, next_mm, t0, 24.0);
            const double r1 = services::climate::PlanetClimateService::reconstruct_rain_intensity_mm_h(
                    prev_mm, cur_mm, next_mm, t1, 24.0);
            sum_mm += 0.5 * (r0 + r1) * dh;
        }
        rep.climate_precip_ref_mm = cur_mm;
        rep.climate_precip_integrated_mm = sum_mm;
        rep.climate_residual = std::abs(sum_mm - cur_mm);
        rep.climate_ok = rep.climate_residual < 1e-9;
    }

    rep.max_residual = std::max(rep.settlement_residual, rep.climate_residual);
    rep.ok = rep.settlement_ok && rep.climate_ok && (rep.max_residual < 1e-9);
    rep.note = rep.ok ? "展开逐帧轨与守卫折叠跳跃轨双轨严格守恒（残差 < 1e-9）" : "双轨对拍检测到守恒残差超限";
    return rep;
}

std::string WorldKernel::shadow_parity_json(double duration_s, bool is_raining) const {
    const WorldShadowParityReport r = run_shadow_parity_check(duration_s, is_raining);
    std::string out;
    out.reserve(512);
    out += "{\"ok\":"; json_bool(out, r.ok);
    out += ",\"duration_s\":"; json_num(out, r.duration_s, 1);
    out += ",\"is_raining\":"; json_bool(out, r.is_raining);
    out += ",\"settlement_checked\":"; json_bool(out, r.settlement_checked);
    out += ",\"settlement_ok\":"; json_bool(out, r.settlement_ok);
    out += ",\"fine_cycles\":" + std::to_string(r.fine_cycles);
    out += ",\"fold_cycles\":" + std::to_string(r.fold_cycles);
    out += ",\"fine_ingot\":"; json_num(out, r.fine_ingot, 6);
    out += ",\"fold_ingot\":"; json_num(out, r.fold_ingot, 6);
    out += ",\"fine_dry_grain\":"; json_num(out, r.fine_dry_grain, 6);
    out += ",\"fold_dry_grain\":"; json_num(out, r.fold_dry_grain, 6);
    out += ",\"fine_spoil\":"; json_num(out, r.fine_spoil, 6);
    out += ",\"fold_spoil\":"; json_num(out, r.fold_spoil, 6);
    out += ",\"settlement_residual\":"; json_num(out, r.settlement_residual, 12);
    out += ",\"climate_checked\":"; json_bool(out, r.climate_checked);
    out += ",\"climate_ok\":"; json_bool(out, r.climate_ok);
    out += ",\"climate_precip_ref_mm\":"; json_num(out, r.climate_precip_ref_mm, 6);
    out += ",\"climate_precip_integrated_mm\":"; json_num(out, r.climate_precip_integrated_mm, 12);
    out += ",\"climate_residual\":"; json_num(out, r.climate_residual, 12);
    out += ",\"max_residual\":"; json_num(out, r.max_residual, 12);
    out += ",\"note\":"; json_str(out, r.note);
    out += "}";
    return out;
}

std::string WorldKernel::export_dependency_matrix_json() const {
    const auto all_descs = standard_module_descriptors();
    std::unordered_map<std::string, int> exec_pos;
    std::vector<std::string> exec_order;
    std::unordered_map<std::string, bool> edge_feedback_map;

    if (registry_) {
        const auto &g = registry_->resolved_graph();
        exec_order = g.execution_order;
        for (size_t i = 0; i < exec_order.size(); ++i) {
            exec_pos[exec_order[i]] = static_cast<int>(i);
        }
        for (const auto &e : g.edges) {
            edge_feedback_map[e.from_module_id + "->" + e.to_module_id + ":" + e.contract_name] = e.is_feedback_edge;
        }
    }

    auto fold_state_of = [&](const std::string &mod_id) -> const char * {
        if (mod_id == MOD_PLANET_CLIMATE && climate_svc_) return sim::fold_state_name(climate_svc_->fold_state());
        if (mod_id == MOD_TERRAIN_GEOLOGY && terrain_svc_) return sim::fold_state_name(terrain_svc_->fold_state());
        if (mod_id == MOD_WATER_HYDROLOGY && water_svc_) return sim::fold_state_name(water_svc_->fold_state());
        if (mod_id == MOD_ECOLOGY_RESOURCES && ecology_svc_) return sim::fold_state_name(ecology_svc_->fold_state());
        if (mod_id == MOD_BUILDING_SETTLEMENT && settlement_svc_) return sim::fold_state_name(settlement_svc_->surface().fold_state());
        return "Disabled";
    };

    std::string out;
    out.reserve(4096);
    out += "{\"booted\":"; json_bool(out, booted_);
    out += ",\"valid\":"; json_bool(out, last_graph_valid_);
    out += ",\"base_mode\":"; json_str(out, world_base_mode_name(config_.base_mode));
    out += ",\"error\":"; json_str(out, last_error_);

    out += ",\"execution_order\":[";
    for (size_t i = 0; i < exec_order.size(); ++i) {
        if (i > 0) out.push_back(',');
        json_str(out, exec_order[i]);
    }
    out += "],\"modules\":[";

    for (size_t i = 0; i < all_descs.size(); ++i) {
        if (i > 0) out.push_back(',');
        const auto &d = all_descs[i];
        const bool enabled = config_.modules.is_enabled(d.module_id);
        const auto pit = exec_pos.find(d.module_id);
        out += "{\"module_id\":"; json_str(out, d.module_id);
        out += ",\"display_name_zh\":"; json_str(out, d.display_name_zh);
        out += ",\"exported_contract\":"; json_str(out, exported_contract_for_module(d.module_id));
        out += ",\"enabled\":"; json_bool(out, enabled);
        out += ",\"execution_index\":" + std::to_string(pit == exec_pos.end() ? -1 : pit->second);
        out += ",\"fold_state\":"; json_str(out, enabled ? fold_state_of(d.module_id) : "Disabled");

        out += ",\"hard_deps\":[";
        bool first = true;
        for (const auto &dep : d.dependencies) {
            if (!dep.required) continue;
            if (!first) out.push_back(',');
            first = false;
            json_str(out, dep.target_module_id);
        }
        out += "],\"optional_borrows\":[";
        first = true;
        for (const auto &dep : d.dependencies) {
            if (dep.required) continue;
            if (!first) out.push_back(',');
            first = false;
            out += "{\"target\":"; json_str(out, dep.target_module_id);
            out += ",\"contract\":"; json_str(out, dep.contract_name);
            out += ",\"connected\":"; json_bool(out, enabled && config_.modules.is_enabled(dep.target_module_id));
            out += ",\"is_feedback\":"; json_bool(out, dep.is_feedback);
            out += ",\"purpose_zh\":"; json_str(out, dep.purpose_zh);
            out.push_back('}');
        }
        out += "],\"missing_hard_deps\":[";
        first = true;
        for (const auto &dep : d.dependencies) {
            if (!dep.required || !enabled || config_.modules.is_enabled(dep.target_module_id)) continue;
            if (!first) out.push_back(',');
            first = false;
            json_str(out, dep.target_module_id);
        }
        out += "]}";
    }

    out += "],\"edges\":[";
    bool first_edge = true;
    for (const auto &d : all_descs) {
        const bool from_en = config_.modules.is_enabled(d.module_id);
        for (const auto &dep : d.dependencies) {
            if (!first_edge) out.push_back(',');
            first_edge = false;
            const bool to_en = config_.modules.is_enabled(dep.target_module_id);
            const bool connected = from_en && to_en;
            const bool missing_hard = from_en && dep.required && !to_en;
            const char *status = "inactive";
            if (missing_hard) status = "missing_required";
            else if (connected) status = "connected";
            else if (from_en && !dep.required && !to_en) status = "degraded_optional";

            const auto fit = edge_feedback_map.find(d.module_id + "->" + dep.target_module_id + ":" + dep.contract_name);
            const bool is_fb = (fit != edge_feedback_map.end()) ? fit->second : dep.is_feedback;

            out += "{\"from\":"; json_str(out, d.module_id);
            out += ",\"to\":"; json_str(out, dep.target_module_id);
            out += ",\"contract\":"; json_str(out, dep.contract_name);
            out += ",\"purpose_zh\":"; json_str(out, dep.purpose_zh);
            out += ",\"required\":"; json_bool(out, dep.required);
            out += ",\"from_enabled\":"; json_bool(out, from_en);
            out += ",\"to_enabled\":"; json_bool(out, to_en);
            out += ",\"connected\":"; json_bool(out, connected);
            out += ",\"missing_hard_dep\":"; json_bool(out, missing_hard);
            out += ",\"is_feedback\":"; json_bool(out, is_fb);
            out += ",\"status\":"; json_str(out, status);
            out.push_back('}');
        }
    }
    out += "],\"registry_graph\":";
    out += registry_ ? registry_->export_dependency_graph_json() : "{}";
    out += "}";
    return out;
}

std::string WorldKernel::export_dependency_graph_mermaid() const {
    if (registry_ && last_graph_valid_) {
        return registry_->export_dependency_graph_mermaid();
    }
    // 缺硬依赖拦截时也生成包含红标缺失边的诊断 Mermaid
    const auto all_descs = standard_module_descriptors();
    std::string out = "flowchart TD\n";
    out += "    world_kernel[\"总服务 WorldKernel\"]\n";
    for (const auto &d : all_descs) {
        const bool en = config_.modules.is_enabled(d.module_id);
        out += "    " + mermaid_node_id(d.module_id) + "[\"" + d.display_name_zh + "\\n(" +
               d.module_id + (en ? "·启用" : "·停用") + ")\"]\n";
        if (en) {
            out += "    world_kernel --> " + mermaid_node_id(d.module_id) + "\n";
        }
    }
    for (const auto &d : all_descs) {
        const bool from_en = config_.modules.is_enabled(d.module_id);
        if (!from_en) continue;
        for (const auto &dep : d.dependencies) {
            const bool to_en = config_.modules.is_enabled(dep.target_module_id);
            const std::string tag = dep.required ? (to_en ? "已接通" : "缺失硬依赖!")
                                                 : (to_en ? "已接通" : "未挂载·降级");
            if (dep.required) {
                out += "    " + mermaid_node_id(d.module_id) + " ==>|\"" + dep.contract_name + " [" + tag + "]\"" +
                       "| " + mermaid_node_id(dep.target_module_id) + "\n";
            } else {
                out += "    " + mermaid_node_id(d.module_id) + " -.->|\"" + dep.contract_name + " [" + tag + "]\"" +
                       "| " + mermaid_node_id(dep.target_module_id) + "\n";
            }
        }
    }
    return out;
}

const WorldGrid *WorldKernel::natural_grid() const noexcept {
    return pack_ ? pack_->grid.get() : nullptr;
}

const WorldTerrain *WorldKernel::natural_terrain() const noexcept {
    return pack_ ? pack_->terrain.get() : nullptr;
}

const WorldLakes *WorldKernel::natural_lakes() const noexcept {
    return pack_ ? pack_->lakes.get() : nullptr;
}

const ResourceData *WorldKernel::natural_resources() const noexcept {
    return pack_ ? pack_->resources.get() : nullptr;
}

} // namespace zhouzhu::kernel
