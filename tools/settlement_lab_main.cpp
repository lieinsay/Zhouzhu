#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "human/building/building_mesh_gen.h"
#include "human/building_settlement_service.h"
#include "kernel/terrain_surface_view.h"
#include "kernel/world_service_registry.h"
#include "resources/resource_sites.h"
#include "settlement/world_sites.h"
#include "sim/fold_observability.h"
#include "terrain/world_grid.h"
#include "terrain/world_river.h"
#include "terrain/world_terrain.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#endif

namespace {

using namespace zhouzhu::kernel;
using namespace human;
using namespace human::building;
using namespace human::cluster;
using namespace human::economy;
using namespace human::genesis;
using namespace human::service;
using namespace human::surface;

std::atomic<bool> g_stop_requested{ false };

#ifdef _WIN32
BOOL WINAPI console_ctrl_handler(DWORD ctrl_type) {
    if (ctrl_type == CTRL_C_EVENT || ctrl_type == CTRL_BREAK_EVENT || ctrl_type == CTRL_CLOSE_EVENT) {
        g_stop_requested.store(true);
        return TRUE;
    }
    return FALSE;
}
#endif

// ---------------- 极简工具：文件、JSON 编码与递归下降 JSON 解析 ----------------

std::string read_file_bytes(const std::string &path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        return {};
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

std::string resolve_existing_path(const std::string &rel_or_abs) {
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

void json_num(std::string &out, double v, int precision = 3) {
    if (!std::isfinite(v)) {
        out += "null";
        return;
    }
    char fmt[16];
    std::snprintf(fmt, sizeof(fmt), "%%.%df", std::clamp(precision, 0, 9));
    char buf[64];
    std::snprintf(buf, sizeof(buf), fmt, v);
    // 消除 -0.000
    if (buf[0] == '-') {
        bool all_zero = true;
        for (size_t i = 1; buf[i] != '\0'; ++i) {
            if (buf[i] != '0' && buf[i] != '.') {
                all_zero = false;
                break;
            }
        }
        if (all_zero) {
            out += (buf + 1);
            return;
        }
    }
    out += buf;
}

void json_bool(std::string &out, bool v) {
    out += (v ? "true" : "false");
}

struct JsonVal {
    enum Type { Null, Bool, Number, String, Array, Object };
    Type type = Null;
    bool b = false;
    double n = 0.0;
    std::string s;
    std::vector<JsonVal> arr;
    std::map<std::string, JsonVal> obj;

    const JsonVal *get(const std::string &k) const {
        if (type != Object) return nullptr;
        const auto it = obj.find(k);
        return it == obj.end() ? nullptr : &it->second;
    }
    bool get_bool(const std::string &k, bool def = false) const {
        const JsonVal *v = get(k);
        return (v && v->type == Bool) ? v->b : def;
    }
    double get_num(const std::string &k, double def = 0.0) const {
        const JsonVal *v = get(k);
        return (v && v->type == Number) ? v->n : def;
    }
    int64_t get_i64(const std::string &k, int64_t def = 0) const {
        const JsonVal *v = get(k);
        return (v && v->type == Number) ? static_cast<int64_t>(std::llround(v->n)) : def;
    }
    std::string get_str(const std::string &k, const std::string &def = {}) const {
        const JsonVal *v = get(k);
        return (v && v->type == String) ? v->s : def;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string &src) : s_(src) {}

    bool parse(JsonVal &out) {
        skip_ws();
        if (!parse_value(out)) return false;
        skip_ws();
        return pos_ == s_.size();
    }

private:
    const std::string &s_;
    size_t pos_ = 0;

    void skip_ws() {
        while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
            ++pos_;
        }
    }

    bool match(const char *lit) {
        const size_t len = std::strlen(lit);
        if (s_.compare(pos_, len, lit) == 0) {
            pos_ += len;
            return true;
        }
        return false;
    }

    bool parse_value(JsonVal &out) {
        skip_ws();
        if (pos_ >= s_.size()) return false;
        const char ch = s_[pos_];
        if (ch == 'n') {
            if (!match("null")) return false;
            out = JsonVal{};
            return true;
        }
        if (ch == 't') {
            if (!match("true")) return false;
            out.type = JsonVal::Bool;
            out.b = true;
            return true;
        }
        if (ch == 'f') {
            if (!match("false")) return false;
            out.type = JsonVal::Bool;
            out.b = false;
            return true;
        }
        if (ch == '"') {
            out.type = JsonVal::String;
            return parse_string(out.s);
        }
        if (ch == '[') {
            ++pos_;
            out.type = JsonVal::Array;
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == ']') {
                ++pos_;
                return true;
            }
            while (pos_ < s_.size()) {
                JsonVal item;
                if (!parse_value(item)) return false;
                out.arr.push_back(std::move(item));
                skip_ws();
                if (pos_ < s_.size() && s_[pos_] == ',') {
                    ++pos_;
                    continue;
                }
                if (pos_ < s_.size() && s_[pos_] == ']') {
                    ++pos_;
                    return true;
                }
                return false;
            }
            return false;
        }
        if (ch == '{') {
            ++pos_;
            out.type = JsonVal::Object;
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == '}') {
                ++pos_;
                return true;
            }
            while (pos_ < s_.size()) {
                skip_ws();
                std::string key;
                if (!parse_string(key)) return false;
                skip_ws();
                if (pos_ >= s_.size() || s_[pos_] != ':') return false;
                ++pos_;
                JsonVal val;
                if (!parse_value(val)) return false;
                out.obj[std::move(key)] = std::move(val);
                skip_ws();
                if (pos_ < s_.size() && s_[pos_] == ',') {
                    ++pos_;
                    continue;
                }
                if (pos_ < s_.size() && s_[pos_] == '}') {
                    ++pos_;
                    return true;
                }
                return false;
            }
            return false;
        }
        if (ch == '-' || (ch >= '0' && ch <= '9')) {
            const char *start = s_.c_str() + pos_;
            char *end = nullptr;
            const double val = std::strtod(start, &end);
            if (end == start || !std::isfinite(val)) return false;
            pos_ = static_cast<size_t>(end - s_.c_str());
            out.type = JsonVal::Number;
            out.n = val;
            return true;
        }
        return false;
    }

    bool parse_string(std::string &out) {
        if (pos_ >= s_.size() || s_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            const char ch = s_[pos_++];
            if (ch == '"') return true;
            if (ch == '\\') {
                if (pos_ >= s_.size()) return false;
                const char esc = s_[pos_++];
                switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (pos_ + 4 > s_.size()) return false;
                    char hex[5] = { s_[pos_], s_[pos_ + 1], s_[pos_ + 2], s_[pos_ + 3], 0 };
                    pos_ += 4;
                    const unsigned long cp = std::strtoul(hex, nullptr, 16);
                    if (cp < 0x80) out.push_back(static_cast<char>(cp));
                    else if (cp < 0x800) {
                        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    } else {
                        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    }
                    break;
                }
                default: return false;
                }
            } else {
                out.push_back(ch);
            }
        }
        return false;
    }
};

// ---------------- 地形底片包装模块与数据包加载 ----------------

class LabTerrainModule final : public IWorldModule {
public:
    explicit LabTerrainModule(std::shared_ptr<ITerrainSurfaceView> p_view) : view_(std::move(p_view)) {}
    ModuleDescriptor descriptor() const override { return make_terrain_geology_descriptor(); }
    const void *export_view(const std::string &p_contract_name) const override {
        if (p_contract_name == CONTRACT_TERRAIN_SURFACE && view_) {
            return view_.get();
        }
        return nullptr;
    }
    const ITerrainSurfaceView *view() const noexcept { return view_.get(); }

private:
    std::shared_ptr<ITerrainSurfaceView> view_;
};

struct LoadedIslandPack {
    std::string dir;
    bool loaded = false;
    int32_t group_node = 6068;
    std::unique_ptr<WorldGrid> grid;
    std::unique_ptr<WorldSites> sites;
    std::unique_ptr<ResourceData> resources;
    std::unique_ptr<WorldTerrain> terrain;
    std::string error;

    bool load(const std::string &p_dir) {
        dir = resolve_existing_path(p_dir);
        loaded = false;
        error.clear();

        // 从目录名提取群号（默认 6068）
        const std::string tail = std::filesystem::path(dir).filename().string();
        if (!tail.empty()) {
            char *end = nullptr;
            const long v = std::strtol(tail.c_str(), &end, 10);
            if (end && *end == '\0' && v > 0) {
                group_node = static_cast<int32_t>(v);
            }
        }

        const std::string raw_terrain = read_file_bytes(dir + "/terrain.bin");
        if (raw_terrain.empty()) {
            error = "无法读取 terrain.bin: " + dir;
            return false;
        }
        grid = std::make_unique<WorldGrid>();
        if (!parse_world_grid(reinterpret_cast<const uint8_t *>(raw_terrain.data()),
                              raw_terrain.size(), *grid, error)) {
            return false;
        }
        restore_natural_landcover(*grid);

        const std::string raw_rivers = read_file_bytes(dir + "/rivers.tsv");
        if (!raw_rivers.empty()) {
            std::string rerr;
            parse_source_rivers(raw_rivers, *grid, rerr);
        }

        resources = std::make_unique<ResourceData>();
        const std::string raw_res = read_file_bytes(dir + "/resources.tsv");
        if (!raw_res.empty()) {
            std::string rerr;
            parse_resources(raw_res, *resources, rerr);
        }

        sites = std::make_unique<WorldSites>();
        const std::string raw_sites = read_file_bytes(dir + "/sites.tsv");
        if (raw_sites.empty() || !parse_world_sites(raw_sites, *sites, error)) {
            error = "无法解析 sites.tsv: " + error;
            return false;
        }

        terrain = std::make_unique<WorldTerrain>(*grid, sites->terrain_islands(), static_cast<uint64_t>(group_node));
        loaded = terrain->valid();
        if (!loaded) {
            error = "WorldTerrain 构建无效";
        }
        return loaded;
    }
};

const char *fold_state_zh(sim::FoldState s) noexcept {
    switch (s) {
    case sim::FoldState::Unfolded: return "Unfolded";
    case sim::FoldState::Periodic: return "Periodic";
    case sim::FoldState::Steady:   return "Steady";
    case sim::FoldState::Dormant:  return "Dormant";
    }
    return "Unknown";
}

const char *foundation_key(FoundationKind k) noexcept {
    switch (k) {
    case FoundationKind::None:       return "none";
    case FoundationKind::StiltPiers: return "stilt_piers";
    case FoundationKind::PlinthBase: return "plinth_base";
    }
    return "none";
}

const char *room_kind_key(RoomKind k) noexcept {
    switch (k) {
    case RoomKind::Exterior:       return "exterior";
    case RoomKind::EnclosedIndoor: return "indoor";
    case RoomKind::CoveredPorch:   return "porch";
    case RoomKind::OpenCourtyard:  return "courtyard";
    }
    return "exterior";
}

const char *wall_kind_key(WallKind k) noexcept {
    switch (k) {
    case WallKind::None:                return "none";
    case WallKind::SolidWall:           return "solid";
    case WallKind::Doorway:             return "door";
    case WallKind::Window:              return "window";
    case WallKind::Fence:               return "fence";
    case WallKind::BreachHole:          return "breach";
    case WallKind::FacilityPassThrough: return "passthrough";
    }
    return "none";
}

const char *condition_key(ClusterCondition c) noexcept {
    switch (c) {
    case ClusterCondition::Intact:      return "intact";
    case ClusterCondition::Weathered:   return "weathered";
    case ClusterCondition::RuinedWalls: return "ruined";
    }
    return "intact";
}

void append_audit_json(std::string &out, const GroundingAuditReport &rep) {
    out += "{\"ok\":";
    json_bool(out, rep.ok());
    out += ",\"checked_cells\":" + std::to_string(rep.checked_cells);
    out += ",\"checked_supports\":" + std::to_string(rep.checked_supports);
    out += ",\"floating_support_count\":" + std::to_string(rep.floating_support_count);
    out += ",\"buried_floor_count\":" + std::to_string(rep.buried_floor_count);
    out += ",\"missing_terrain_samples\":" + std::to_string(rep.missing_terrain_samples);
    out += ",\"max_embed_depth_m\":";
    json_num(out, rep.max_embed_depth_m, 4);
    out += ",\"max_pillar_length_m\":";
    json_num(out, rep.max_pillar_length_m, 4);
    out += ",\"min_floor_clearance_m\":";
    if (rep.has_floor_clearance) json_num(out, rep.min_floor_clearance_m, 4);
    else out += "null";
    out += ",\"issues\":[";
    for (size_t i = 0; i < rep.issues.size(); ++i) {
        if (i > 0) out.push_back(',');
        json_str(out, rep.issues[i]);
    }
    out += "]}";
}

void append_shadow_json(std::string &out, const ShadowDualTrackReport &sh) {
    out += "{\"ok\":";
    json_bool(out, sh.ok);
    out += ",\"duration_s\":";
    json_num(out, sh.duration_s, 1);
    out += ",\"is_raining\":";
    json_bool(out, sh.is_raining);
    out += ",\"fine_cycles\":" + std::to_string(sh.fine_cycles);
    out += ",\"fold_cycles\":" + std::to_string(sh.fold_cycles);
    out += ",\"fine_ingot\":";
    json_num(out, sh.fine_ingot, 6);
    out += ",\"fold_ingot\":";
    json_num(out, sh.fold_ingot, 6);
    out += ",\"fine_dry_grain\":";
    json_num(out, sh.fine_dry_grain, 6);
    out += ",\"fold_dry_grain\":";
    json_num(out, sh.fold_dry_grain, 6);
    out += ",\"fine_spoil\":";
    json_num(out, sh.fine_spoil, 6);
    out += ",\"fold_spoil\":";
    json_num(out, sh.fold_spoil, 6);
    out += ",\"max_residual\":";
    json_num(out, sh.max_residual, 9);
    out += ",\"note\":";
    json_str(out, sh.note);
    out += "}";
}

ClusterDemandSpec make_demo_cluster_spec(uint32_t cluster_id, uint64_t seed, double ax, double az,
        int households, CirculationTier tier, EarthworkPolicy policy,
        ClusterCondition cond = ClusterCondition::Intact, BuildMaterial mat = BuildMaterial::Timber) {
    ClusterDemandSpec spec;
    spec.cluster_id = cluster_id;
    spec.seed = seed;
    spec.anchor_x = ax;
    spec.anchor_z = az;
    spec.circulation_tier = tier;
    spec.earthwork_policy = policy;
    spec.condition = cond;
    const int hh = std::clamp(households, 1, 8);
    for (int h = 0; h < hh; ++h) {
        CompoundDemand cd;
        cd.household_id = static_cast<uint32_t>(h + 1);
        cd.indoor_rooms = (h == 0) ? 3 : 2;
        cd.want_porch = true;
        cd.want_courtyard = (policy == EarthworkPolicy::AdaptiveTerrace && tier != CirculationTier::Tier0_Trackless && h % 2 == 0);
        cd.allow_split_level = true;
        cd.material = mat;
        cd.facilities.push_back({ "hearth", 16.0, "firewood", 8.0, 0.0 });
        cd.facilities.push_back({ "wooden_chest", 80.0, "millet", 36.0, 0.06 });
        spec.compounds.push_back(std::move(cd));
    }
    spec.standalone_facilities.push_back({ "granary_silo", false, 2, 2, 240.0, "millet", 120.0, mat });
    spec.standalone_facilities.push_back({ "bulk_granary", true, 2, 2, 320.0, "millet", 180.0, BuildMaterial::BrickStone });
    return spec;
}

void build_explicit_plinth_test_house(BuildingSettlementService &svc, double base_x, double base_z) {
    const auto hfn = svc.make_terrain_height_fn(true);
    const int32_t gx0 = world_to_cell(base_x);
    const int32_t gz0 = world_to_cell(base_z);
    double max_gy = -1e18;
    for (int32_t gz = gz0; gz < gz0 + 2; ++gz) {
        for (int32_t gx = gx0; gx < gx0 + 2; ++gx) {
            const double x0 = gx * CELL_M, z0 = gz * CELL_M;
            for (double px : { x0, x0 + 1.0, x0 + CELL_M }) {
                for (double pz : { z0, z0 + 1.0, z0 + CELL_M }) {
                    const double y = hfn(px, pz);
                    if (std::isfinite(y)) max_gy = std::max(max_gy, y);
                }
            }
        }
    }
    const double base_y = max_gy + FLOOR_CLEARANCE_PLINTH_M;
    for (int32_t gz = gz0; gz < gz0 + 2; ++gz) {
        for (int32_t gx = gx0; gx < gx0 + 2; ++gx) {
            CellPiece cp;
            cp.cell = { gx, gz, 0 };
            cp.base_y_m = base_y;
            cp.foundation = FoundationKind::PlinthBase;
            cp.roof = RoofKind::GableNS;
            cp.material = BuildMaterial::BrickStone;
            svc.edit_wall_or_door(BuildingCommand::set_cell(cp));
        }
    }
}

// ---------------- CLI 自动化审计模式 (--audit) ----------------

int run_cli_audit(const std::string &pack_dir) {
    LoadedIslandPack pack;
    const bool pack_ok = pack.load(pack_dir);

    struct ScenarioResult {
        std::string name;
        bool registry_valid = false;
        size_t settlement_count = 0;
        GroundingAuditReport grounding;
        DoorAccessAuditReport doors;
        ShadowDualTrackReport shadow;
        bool has_shadow = false;
        bool ok = false;
        std::string error;
    };
    std::vector<ScenarioResult> results;

    auto run_synthetic_scenario = [&](const std::string &name, std::shared_ptr<ITerrainSurfaceView> surf,
                                      EarthworkPolicy policy, CirculationTier tier, bool explicit_plinth) {
        ScenarioResult sr;
        sr.name = name;
        auto tmod = std::make_shared<LabTerrainModule>(surf);
        auto svc = std::make_shared<BuildingSettlementService>();
        WorldServiceRegistry reg;
        std::string err;
        reg.register_module(tmod, err);
        reg.register_module(svc, err);
        ResolvedDependencyGraph graph;
        sr.registry_valid = reg.resolve_and_validate(graph, err) && reg.run_genesis_all(err);
        if (!sr.registry_valid) {
            sr.error = err;
            sr.ok = false;
            results.push_back(std::move(sr));
            return;
        }
        if (explicit_plinth) {
            build_explicit_plinth_test_house(*svc, 0.0, 0.0);
            sr.settlement_count = 1;
        } else {
            ClusterDemandSpec spec = make_demo_cluster_spec(1, 20261223, 0.0, 0.0, 4, tier, policy);
            if (name.find("v_valley") != std::string::npos) {
                spec.anchor_x = -12.0;
                spec.anchor_z = 0.0;
                spec.mandatory_targets.push_back({ 14.0, 0.0 });
            }
            const GrownClusterResult g = svc->spawn_custom_cluster(spec, true);
            sr.settlement_count = g.ok ? 1 : 0;
            if (!g.ok) sr.error = "聚落生成失败";
        }
        sr.grounding = svc->audit_grounding(true);
        sr.doors = svc->audit_doors();
        sr.ok = sr.registry_valid && sr.settlement_count > 0 && sr.grounding.checked_cells > 0 &&
                sr.grounding.ok() && sr.doors.ok();
        results.push_back(std::move(sr));
    };

    run_synthetic_scenario("slope_15_stilts",
            std::make_shared<SyntheticTerrainSurface>(SyntheticTerrainSurface::make_slope_plane(15.0, 20.0, 0.35, 180.0)),
            EarthworkPolicy::ZeroEarthworkStilts, CirculationTier::Tier1_TroddenPath, false);
    run_synthetic_scenario("slope_15_adaptive",
            std::make_shared<SyntheticTerrainSurface>(SyntheticTerrainSurface::make_slope_plane(15.0, 20.0, 0.35, 180.0)),
            EarthworkPolicy::AdaptiveTerrace, CirculationTier::Tier2_GradedStreet, false);
    run_synthetic_scenario("slope_15_explicit_plinth",
            std::make_shared<SyntheticTerrainSurface>(SyntheticTerrainSurface::make_slope_plane(15.0, 20.0, 0.35, 180.0)),
            EarthworkPolicy::AdaptiveTerrace, CirculationTier::Tier2_GradedStreet, true);
    run_synthetic_scenario("slope_25_stilts",
            std::make_shared<SyntheticTerrainSurface>(SyntheticTerrainSurface::make_slope_plane(25.0, 30.0, 0.42, 180.0)),
            EarthworkPolicy::ZeroEarthworkStilts, CirculationTier::Tier1_TroddenPath, false);
    run_synthetic_scenario("slope_25_adaptive",
            std::make_shared<SyntheticTerrainSurface>(SyntheticTerrainSurface::make_slope_plane(25.0, 30.0, 0.42, 180.0)),
            EarthworkPolicy::AdaptiveTerrace, CirculationTier::Tier2_GradedStreet, false);
    run_synthetic_scenario("slope_25_explicit_plinth",
            std::make_shared<SyntheticTerrainSurface>(SyntheticTerrainSurface::make_slope_plane(25.0, 30.0, 0.42, 180.0)),
            EarthworkPolicy::AdaptiveTerrace, CirculationTier::Tier2_GradedStreet, true);
    run_synthetic_scenario("v_valley_bridge",
            std::make_shared<SyntheticTerrainSurface>(SyntheticTerrainSurface::make_v_valley(15.0, 4.0, 0.28, 1.2, 0.0, 180.0)),
            EarthworkPolicy::AdaptiveTerrace, CirculationTier::Tier3_PierAndBridge, false);

    bool shadow_all_ok = true;
    double shadow_max_residual = 0.0;
    bool fold_ok = false;

    if (!pack_ok) {
        ScenarioResult sr;
        sr.name = "pack_load";
        sr.ok = false;
        sr.error = pack.error;
        results.push_back(std::move(sr));
    } else {
        auto adapter = std::make_shared<WorldTerrainSurfaceAdapter>(*pack.terrain);
        auto tmod = std::make_shared<LabTerrainModule>(adapter);
        auto svc = std::make_shared<BuildingSettlementService>();
        SettlementGenesisConfig cfg;
        cfg.recipe_id = "uninhabited_wilderness";
        cfg.seed = 42;
        cfg.group_node = pack.group_node;
        cfg.natural_grid = pack.grid.get();
        cfg.natural_terrain = pack.terrain.get();
        cfg.natural_resources = pack.resources.get();
        svc->set_genesis_config(cfg);

        WorldServiceRegistry reg;
        std::string err;
        reg.register_module(tmod, err);
        reg.register_module(svc, err);
        ResolvedDependencyGraph graph;
        const bool reg_valid = reg.resolve_and_validate(graph, err) && reg.run_genesis_all(err);

        sim::FoldRegistry fold_reg;
        const size_t n_fold = reg.register_fold_providers(fold_reg);
        fold_ok = (n_fold == 1 && fold_reg.provider_count() == 1);
        reg.unregister_fold_providers();

        // 检查无人荒野配方产出 0 聚落
        {
            ScenarioResult sr;
            sr.name = "pack_" + std::to_string(pack.group_node) + "_uninhabited_wilderness";
            sr.registry_valid = reg_valid;
            sr.settlement_count = svc->grown_clusters().size();
            sr.ok = reg_valid && sr.settlement_count == 0;
            results.push_back(std::move(sr));
        }

        const char *recipes[] = {
            "river_valley_agrarian",
            "harbor_ferry_market",
            "cliffside_mining_fort",
            "forest_zero_earthwork_stilt",
        };
        for (const char *rid : recipes) {
            ScenarioResult sr;
            sr.name = "pack_" + std::to_string(pack.group_node) + "_" + rid;
            sr.registry_valid = reg_valid;
            if (!svc->apply_recipe(rid, 42, 0.0, err)) {
                sr.error = err;
                sr.ok = false;
            } else {
                sr.settlement_count = svc->grown_clusters().size();
                sr.grounding = svc->audit_grounding(true);
                sr.doors = svc->audit_doors();
                sr.ok = reg_valid && sr.settlement_count > 0 && sr.grounding.checked_cells > 0 &&
                        sr.grounding.ok() && sr.doors.ok();
            }
            results.push_back(std::move(sr));
        }

        const ShadowDualTrackReport sh = svc->run_shadow_dual_track_check(2000.0, true);
        shadow_all_ok = sh.ok;
        shadow_max_residual = sh.max_residual;
    }

    size_t total_floating = 0, total_buried = 0, total_missing = 0, total_door_fail = 0;
    size_t total_cells = 0, total_supports = 0;
    bool all_ok = shadow_all_ok && fold_ok;
    for (const auto &sr : results) {
        total_cells += sr.grounding.checked_cells;
        total_supports += sr.grounding.checked_supports;
        total_floating += sr.grounding.floating_support_count;
        total_buried += sr.grounding.buried_floor_count;
        total_missing += sr.grounding.missing_terrain_samples;
        total_door_fail += sr.doors.unreachable_compounds;
        if (!sr.ok) all_ok = false;
    }

    std::string out;
    out.reserve(4096);
    out += "{\n  \"ok\": ";
    json_bool(out, all_ok);
    out += ",\n  \"pack_dir\": ";
    json_str(out, pack.dir);
    out += ",\n  \"fold_registry_ok\": ";
    json_bool(out, fold_ok);
    out += ",\n  \"shadow_dual_track_ok\": ";
    json_bool(out, shadow_all_ok);
    out += ",\n  \"shadow_max_residual\": ";
    json_num(out, shadow_max_residual, 9);
    out += ",\n  \"total_checked_cells\": " + std::to_string(total_cells);
    out += ",\n  \"total_checked_supports\": " + std::to_string(total_supports);
    out += ",\n  \"total_floating_supports\": " + std::to_string(total_floating);
    out += ",\n  \"total_buried_floors\": " + std::to_string(total_buried);
    out += ",\n  \"total_missing_terrain\": " + std::to_string(total_missing);
    out += ",\n  \"total_door_failures\": " + std::to_string(total_door_fail);
    out += ",\n  \"scenarios\": [\n";
    for (size_t i = 0; i < results.size(); ++i) {
        const auto &sr = results[i];
        if (i > 0) out += ",\n";
        out += "    {\"name\":";
        json_str(out, sr.name);
        out += ",\"ok\":";
        json_bool(out, sr.ok);
        out += ",\"registry_valid\":";
        json_bool(out, sr.registry_valid);
        out += ",\"settlements\":" + std::to_string(sr.settlement_count);
        out += ",\"doors_checked\":" + std::to_string(sr.doors.checked_compounds);
        out += ",\"doors_unreachable\":" + std::to_string(sr.doors.unreachable_compounds);
        out += ",\"grounding\":";
        append_audit_json(out, sr.grounding);
        out += ",\"error\":";
        json_str(out, sr.error);
        out += "}";
    }
    out += "\n  ]\n}\n";
    std::fwrite(out.data(), 1, out.size(), stdout);
    std::fflush(stdout);
    return all_ok ? 0 : 1;
}

// ---------------- 在线网页解剖台状态与 HTTP API (--serve) ----------------

struct LabSession {
    LoadedIslandPack pack;
    std::string terrain_mode = "pack_6068";
    std::string recipe_id = "river_valley_agrarian";
    uint64_t seed = 42;
    uint32_t selected_settlement_id = 0;
    double min_x = -200.0, max_x = 200.0, min_z = -200.0, max_z = 200.0;

    FocusWindow focus{};
    double focus_radius_m = 60.0;
    bool has_shadow = false;
    ShadowDualTrackReport last_shadow{};
    std::string last_message;

    std::shared_ptr<ITerrainSurfaceView> terrain_view;
    std::shared_ptr<LabTerrainModule> terrain_mod;
    std::shared_ptr<BuildingSettlementService> settlement_svc;
    std::unique_ptr<WorldServiceRegistry> registry;
    sim::FoldRegistry fold_registry;

    bool init(const std::string &pack_dir) {
        if (!pack.load(pack_dir)) {
            std::fprintf(stderr, "[Lab] 警告：未加载实岛包 (%s)，将回退到 15° 斜坡试块。\n", pack.error.c_str());
            return rebuild_mode("slope_15", recipe_id, seed, 0.0, last_message);
        }
        return rebuild_mode("pack_6068", recipe_id, seed, 0.0, last_message);
    }

    std::string terrain_label_zh() const {
        if (terrain_mode == "pack_6068") return "#" + std::to_string(pack.group_node) + " 真实岛群";
        if (terrain_mode == "slope_15") return "15° 人造斜坡试块";
        if (terrain_mode == "slope_25") return "25° 人造陡坡试块";
        if (terrain_mode == "v_valley") return "V 字河谷与浅溪试块";
        return terrain_mode;
    }

    bool rebuild_mode(const std::string &mode, const std::string &recipe, uint64_t p_seed,
                      double history_days, std::string &msg) {
        terrain_mode = mode;
        recipe_id = recipe;
        seed = p_seed;

        if (registry) {
            registry->unregister_fold_providers();
        }
        registry = std::make_unique<WorldServiceRegistry>();
        settlement_svc = std::make_shared<BuildingSettlementService>();

        if (terrain_mode == "pack_6068" && pack.loaded) {
            terrain_view = std::make_shared<WorldTerrainSurfaceAdapter>(*pack.terrain);
            min_x = pack.grid->x0;
            max_x = pack.grid->x0 + pack.grid->cols * pack.grid->res;
            min_z = pack.grid->z0;
            max_z = pack.grid->z0 + pack.grid->rows * pack.grid->res;
            SettlementGenesisConfig cfg;
            cfg.recipe_id = recipe_id;
            cfg.seed = seed;
            cfg.history_days = history_days;
            cfg.group_node = pack.group_node;
            cfg.natural_grid = pack.grid.get();
            cfg.natural_terrain = pack.terrain.get();
            cfg.natural_resources = pack.resources.get();
            settlement_svc->set_genesis_config(cfg);
        } else {
            min_x = -160.0;
            max_x = 160.0;
            min_z = -160.0;
            max_z = 160.0;
            if (terrain_mode == "slope_25") {
                terrain_view = std::make_shared<SyntheticTerrainSurface>(
                        SyntheticTerrainSurface::make_slope_plane(25.0, 30.0, 0.35, 180.0));
            } else if (terrain_mode == "v_valley") {
                terrain_view = std::make_shared<SyntheticTerrainSurface>(
                        SyntheticTerrainSurface::make_v_valley(15.0, 4.0, 0.28, 1.2, 0.0, 180.0));
            } else {
                terrain_mode = "slope_15";
                terrain_view = std::make_shared<SyntheticTerrainSurface>(
                        SyntheticTerrainSurface::make_slope_plane(15.0, 20.0, 0.35, 180.0));
            }
            SettlementGenesisConfig cfg;
            cfg.recipe_id = recipe_id;
            cfg.seed = seed;
            cfg.spawn_default_on_synthetic = true;
            const auto *rcp = find_builtin_recipe(recipe_id);
            const auto tier = (terrain_mode == "v_valley") ? CirculationTier::Tier3_PierAndBridge
                    : (rcp ? rcp->circulation_tier : CirculationTier::Tier1_TroddenPath);
            const auto policy = rcp ? rcp->earthwork_policy : EarthworkPolicy::AdaptiveTerrace;
            const auto mat = rcp ? rcp->primary_material : BuildMaterial::Timber;
            const double ax = (terrain_mode == "v_valley") ? -12.0 : 0.0;
            cfg.synthetic_spec = make_demo_cluster_spec(1, seed, ax, 0.0, 4, tier, policy, ClusterCondition::Intact, mat);
            if (terrain_mode == "v_valley") {
                cfg.synthetic_spec.mandatory_targets.push_back({ 14.0, 0.0 });
            }
            if (rcp && !rcp->inhabited) {
                cfg.spawn_default_on_synthetic = false;
            }
            settlement_svc->set_genesis_config(cfg);
        }

        terrain_mod = std::make_shared<LabTerrainModule>(terrain_view);
        std::string err;
        registry->register_module(terrain_mod, err);
        registry->register_module(settlement_svc, err);
        ResolvedDependencyGraph graph;
        if (!registry->resolve_and_validate(graph, err) || !registry->run_genesis_all(err)) {
            msg = "总服务初始化失败: " + err;
            return false;
        }
        registry->register_fold_providers(fold_registry);

        selected_settlement_id = settlement_svc->grown_clusters().empty()
                ? 0
                : settlement_svc->grown_clusters().begin()->first;
        if (selected_settlement_id != 0) {
            const auto &g = settlement_svc->grown_clusters().at(selected_settlement_id);
            focus.viewer_id = 1;
            focus.x = g.hub_x;
            focus.z = g.hub_z;
            focus.y = g.hub_y;
            focus.ground_y = g.hub_y;
            focus.grounded = true;
            focus.horizontal_speed_mps = 0.0;
            settlement_svc->set_focus_windows({ focus });
        } else {
            focus = FocusWindow{};
            focus.viewer_id = 1;
            focus.x = 0.5 * (min_x + max_x);
            focus.z = 0.5 * (min_z + max_z);
            focus.grounded = true;
            settlement_svc->set_focus_windows({});
        }
        msg = "已切换为 " + terrain_label_zh() + " / " + recipe_id;
        return true;
    }

    std::string build_state_json() const {
        std::string out;
        out.reserve(32768);
        out += "{\"terrain_mode\":";
        json_str(out, terrain_mode);
        out += ",\"terrain_label_zh\":";
        json_str(out, terrain_label_zh());
        out += ",\"recipe_id\":";
        json_str(out, recipe_id);
        out += ",\"seed\":" + std::to_string(seed);
        out += ",\"last_message\":";
        json_str(out, last_message);
        out += ",\"bounds\":{\"min_x\":";
        json_num(out, min_x, 1);
        out += ",\"max_x\":";
        json_num(out, max_x, 1);
        out += ",\"min_z\":";
        json_num(out, min_z, 1);
        out += ",\"max_z\":";
        json_num(out, max_z, 1);
        out += "}";

        out += ",\"sim_time_s\":";
        json_num(out, settlement_svc->sim_time_s(), 1);
        out += ",\"day_seconds\":";
        json_num(out, settlement_svc->day_seconds(), 1);
        out += ",\"sim_days\":";
        json_num(out, settlement_svc->sim_time_s() / settlement_svc->day_seconds(), 2);
        out += ",\"is_raining\":";
        json_bool(out, settlement_svc->weather().is_raining);
        out += ",\"ambient_temp_c\":";
        json_num(out, settlement_svc->weather().ambient_temp_c, 1);

        out += ",\"focus_window\":{\"x\":";
        json_num(out, focus.x, 2);
        out += ",\"z\":";
        json_num(out, focus.z, 2);
        out += ",\"y\":";
        json_num(out, focus.y, 2);
        out += ",\"speed_mps\":";
        json_num(out, focus.horizontal_speed_mps, 2);
        out += ",\"grounded\":";
        json_bool(out, focus.grounded);
        out += ",\"radius_m\":";
        json_num(out, focus_radius_m, 1);
        out += "}";

        // 5 套内置配方
        out += ",\"recipes\":[";
        const auto &cat = builtin_genesis_recipes();
        for (size_t i = 0; i < cat.size(); ++i) {
            if (i > 0) out.push_back(',');
            const auto &r = cat[i];
            out += "{\"id\":";
            json_str(out, r.recipe_id);
            out += ",\"name\":";
            json_str(out, r.display_name_zh);
            out += ",\"inhabited\":";
            json_bool(out, r.inhabited);
            out += ",\"tier\":" + std::to_string(static_cast<int>(r.circulation_tier));
            out += ",\"zero_earthwork\":";
            json_bool(out, r.earthwork_policy == EarthworkPolicy::ZeroEarthworkStilts);
            out += ",\"export_item\":";
            json_str(out, r.export_commodity);
            out += ",\"import_item\":";
            json_str(out, r.import_commodity);
            out += "}";
        }
        out += "]";

        // 总服务实时依赖图（JSON + Mermaid）
        out += ",\"registry\":{\"graph\":" + registry->export_dependency_graph_json();
        out += ",\"mermaid\":";
        json_str(out, registry->export_dependency_graph_mermaid());
        out += "}";

        // 候选落点打分（最多返回 120 个高分样本以免 payload 过大）
        out += ",\"candidates\":[";
        const auto &cands = settlement_svc->candidates();
        const auto *active_rcp = find_builtin_recipe(recipe_id);
        const size_t step = cands.size() > 120 ? (cands.size() / 120) : 1;
        bool first_c = true;
        for (size_t i = 0; i < cands.size(); i += step) {
            if (!first_c) out.push_back(',');
            first_c = false;
            const auto &c = cands[i];
            const double suit = (active_rcp && active_rcp->inhabited) ? active_rcp->evaluate_suitability(c) : 0.0;
            out += "{\"x\":";
            json_num(out, c.x, 1);
            out += ",\"z\":";
            json_num(out, c.z, 1);
            out += ",\"y\":";
            json_num(out, c.y, 1);
            out += ",\"slope\":";
            json_num(out, c.slope, 3);
            out += ",\"suit\":";
            json_num(out, suit, 3);
            out += "}";
        }
        out += "]";

        // 聚落列表
        out += ",\"selected_settlement_id\":" + std::to_string(selected_settlement_id);
        out += ",\"settlements\":[";
        bool first_s = true;
        for (const auto &kv : settlement_svc->grown_clusters()) {
            if (!first_s) out.push_back(',');
            first_s = false;
            const uint32_t sid = kv.first;
            const auto &g = kv.second;
            const CompactSettlementTruth *st = settlement_svc->world_sim().find_settlement(sid);
            const auto eit = settlement_svc->economies().find(sid);
            const sim::FoldState fs = (eit != settlement_svc->economies().end()) ? eit->second.fold_state() : sim::FoldState::Dormant;
            const bool unfolded = (eit != settlement_svc->economies().end()) ? eit->second.is_unfolded() : false;
            int doors_ok = 0;
            for (const auto &comp : g.compounds) {
                if (settlement_svc->buildings().find_walk_route(comp.front_door_outside_cell, comp.main_room_cell, 25.0).reachable) {
                    ++doors_ok;
                }
            }
            out += "{\"id\":" + std::to_string(sid);
            out += ",\"recipe_id\":";
            json_str(out, st ? st->recipe_id : recipe_id);
            out += ",\"x\":";
            json_num(out, g.hub_x, 2);
            out += ",\"y\":";
            json_num(out, g.hub_y, 2);
            out += ",\"z\":";
            json_num(out, g.hub_z, 2);
            out += ",\"households\":" + std::to_string(st ? st->households : static_cast<uint16_t>(g.compounds.size()));
            out += ",\"population\":" + std::to_string(st ? st->population : static_cast<uint16_t>(g.compounds.size() * 2));
            out += ",\"condition\":";
            json_str(out, condition_key(st ? st->condition : ClusterCondition::Intact));
            out += ",\"fold_state\":";
            json_str(out, fold_state_zh(fs));
            out += ",\"unfolded\":";
            json_bool(out, unfolded);
            out += ",\"food\":";
            json_num(out, st ? st->food_stock : 0.0, 1);
            out += ",\"timber\":";
            json_num(out, st ? st->timber_stock : 0.0, 1);
            out += ",\"ore\":";
            json_num(out, st ? st->ore_stock : 0.0, 1);
            out += ",\"ingot\":";
            json_num(out, st ? st->ingot_stock : 0.0, 1);
            out += ",\"forest_stock\":";
            json_num(out, st ? st->local_forest_stock : 0.0, 1);
            out += ",\"mineral_stock\":";
            json_num(out, st ? st->local_mineral_stock : 0.0, 1);
            out += ",\"compounds\":" + std::to_string(g.compounds.size());
            out += ",\"doors_ok\":" + std::to_string(doors_ok);
            out += ",\"facility_count\":" + std::to_string(g.facility_ids.size());
            out += ",\"npcs_active\":" + std::to_string(eit != settlement_svc->economies().end() ? eit->second.active_npc_poses().size() : 0);
            out += "}";
        }
        out += "]";

        // 接地体检账单 + 门户校验
        const GroundingAuditReport grep = settlement_svc->audit_grounding(true);
        const DoorAccessAuditReport drep = settlement_svc->audit_doors();
        out += ",\"grounding_audit\":";
        append_audit_json(out, grep);
        out += ",\"door_audit\":{\"checked\":" + std::to_string(drep.checked_compounds) +
               ",\"unreachable\":" + std::to_string(drep.unreachable_compounds) +
               ",\"ok\":" + (drep.ok() ? "true" : "false") + "}";

        // 设施库存账单
        out += ",\"facilities\":[";
        bool first_f = true;
        const auto eit_sel = settlement_svc->economies().find(selected_settlement_id);
        for (const auto &kv : settlement_svc->buildings().facilities()) {
            const Facility &fac = kv.second;
            if (!first_f) out.push_back(',');
            first_f = false;
            sim::FoldState ffs = sim::FoldState::Dormant;
            std::string wreason;
            if (eit_sel != settlement_svc->economies().end()) {
                if (const auto *rt = eit_sel->second.find_facility_state(fac.id)) {
                    ffs = rt->fold_state;
                    wreason = rt->wait_reason;
                }
            }
            out += "{\"id\":" + std::to_string(fac.id);
            out += ",\"kind\":";
            json_str(out, fac.kind_key);
            out += ",\"form\":" + std::to_string(static_cast<int>(fac.form));
            out += ",\"gx\":" + std::to_string(fac.anchor_cell.gx);
            out += ",\"gz\":" + std::to_string(fac.anchor_cell.gz);
            out += ",\"story\":" + std::to_string(fac.anchor_cell.story);
            out += ",\"room_id\":" + std::to_string(fac.bound_room_id);
            out += ",\"rain_shield\":";
            json_num(out, fac.effective_shield.rain_shield, 2);
            out += ",\"containment_intact\":";
            json_bool(out, fac.volume_containment_intact);
            out += ",\"capacity\":";
            json_num(out, fac.effective_capacity(), 1);
            out += ",\"total_stock\":";
            json_num(out, fac.total_stock(), 1);
            out += ",\"fold_state\":";
            json_str(out, fold_state_zh(ffs));
            out += ",\"wait_reason\":";
            json_str(out, wreason);
            out += ",\"stocks\":{";
            bool first_st = true;
            for (const auto &skv : fac.stocks) {
                if (!first_st) out.push_back(',');
                first_st = false;
                json_str(out, skv.first);
                out.push_back(':');
                json_num(out, skv.second, 2);
            }
            out += "}}";
        }
        out += "]";

        // 废墟散落堆
        out += ",\"debris_piles\":[";
        bool first_d = true;
        for (const auto &kv : settlement_svc->buildings().debris_piles()) {
            const DebrisPile &dp = kv.second;
            if (!first_d) out.push_back(',');
            first_d = false;
            out += "{\"id\":" + std::to_string(dp.id) +
                   ",\"gx\":" + std::to_string(dp.cell.gx) +
                   ",\"gz\":" + std::to_string(dp.cell.gz) +
                   ",\"total\":";
            json_num(out, dp.total_amount(), 2);
            out += "}";
        }
        out += "]";

        // 跨岛脉冲航班
        out += ",\"flights\":[";
        bool first_fl = true;
        for (const auto &kv : settlement_svc->world_sim().flights()) {
            const auto &fl = kv.second;
            if (!first_fl) out.push_back(',');
            first_fl = false;
            out += "{\"id\":" + std::to_string(fl.flight_id) +
                   ",\"from\":" + std::to_string(fl.origin_settlement_id) +
                   ",\"to\":" + std::to_string(fl.dest_settlement_id) +
                   ",\"cargo\":";
            json_str(out, fl.cargo_item);
            out += ",\"amount\":";
            json_num(out, fl.cargo_amount, 1);
            out += ",\"eta_s\":";
            json_num(out, std::max(0.0, fl.arrival_time_s - settlement_svc->world_sim().current_time_s()), 0);
            out += "}";
        }
        out += "]";

        // FoldRegistry 汇总
        const sim::FoldSummary fsum = fold_registry.summarize(16);
        out += ",\"fold_summary\":{\"provider_count\":" + std::to_string(fsum.provider_count) +
               ",\"total_units\":" + std::to_string(fsum.total_units) +
               ",\"unfolded\":" + std::to_string(fsum.state_unit_counts[0]) +
               ",\"periodic\":" + std::to_string(fsum.state_unit_counts[1]) +
               ",\"steady\":" + std::to_string(fsum.state_unit_counts[2]) +
               ",\"dormant\":" + std::to_string(fsum.state_unit_counts[3]) + "}";

        // 最近一次影子双轨对拍
        out += ",\"last_shadow_check\":";
        if (has_shadow) append_shadow_json(out, last_shadow);
        else out += "null";

        // 全岛/试块底图高程缩略网格（64×64）
        constexpr int HM_N = 64;
        out += ",\"heightmap_preview\":{\"n\":" + std::to_string(HM_N) + ",\"min_y\":";
        std::vector<float> hvals;
        std::vector<int> flags;
        hvals.reserve(HM_N * HM_N);
        flags.reserve(HM_N * HM_N);
        float min_y = 1e9f, max_y = -1e9f;
        for (int iz = 0; iz < HM_N; ++iz) {
            const double wz = min_z + (static_cast<double>(iz) + 0.5) / HM_N * (max_z - min_z);
            for (int ix = 0; ix < HM_N; ++ix) {
                const double wx = min_x + (static_cast<double>(ix) + 0.5) / HM_N * (max_x - min_x);
                const TerrainSurfaceSample s = terrain_view->sample(wx, wz);
                if (!s.land) {
                    hvals.push_back(0.0f);
                    flags.push_back(0);
                } else {
                    const float y = static_cast<float>(s.effective_elevation_m);
                    hvals.push_back(y);
                    flags.push_back(s.water ? 2 : 1);
                    min_y = std::min(min_y, y);
                    max_y = std::max(max_y, y);
                }
            }
        }
        if (min_y > max_y) { min_y = 0.0f; max_y = 1.0f; }
        json_num(out, min_y, 1);
        out += ",\"max_y\":";
        json_num(out, max_y, 1);
        out += ",\"heights\":[";
        for (size_t i = 0; i < hvals.size(); ++i) {
            if (i > 0) out.push_back(',');
            if (flags[i] == 0) out += "null";
            else json_num(out, hvals[i], 1);
        }
        out += "],\"flags\":[";
        for (size_t i = 0; i < flags.size(); ++i) {
            if (i > 0) out.push_back(',');
            out += std::to_string(flags[i]);
        }
        out += "]}}";
        return out;
    }

    std::string build_profile_json(double x0, double z0, double x1, double z1, int samples) const {
        const int n = std::clamp(samples, 8, 512);
        const double len = std::hypot(x1 - x0, z1 - z0);
        const auto hfn_eff = settlement_svc->make_terrain_height_fn(true);
        const auto hfn_raw = settlement_svc->make_terrain_height_fn(false);

        std::string out;
        out.reserve(static_cast<size_t>(n) * 140 + 256);
        out += "{\"x0\":";
        json_num(out, x0, 2);
        out += ",\"z0\":";
        json_num(out, z0, 2);
        out += ",\"x1\":";
        json_num(out, x1, 2);
        out += ",\"z1\":";
        json_num(out, z1, 2);
        out += ",\"length_m\":";
        json_num(out, len, 2);
        out += ",\"samples\":" + std::to_string(n) + ",\"points\":[";

        for (int i = 0; i < n; ++i) {
            if (i > 0) out.push_back(',');
            const double t = (n > 1) ? static_cast<double>(i) / (n - 1) : 0.0;
            const double x = x0 + t * (x1 - x0);
            const double z = z0 + t * (z1 - z0);
            const double d = t * len;
            const TerrainSurfaceSample ts = terrain_view->sample(x, z);
            const double raw_y = hfn_raw ? hfn_raw(x, z) : std::numeric_limits<double>::quiet_NaN();
            const double eff_y = hfn_eff ? hfn_eff(x, z) : std::numeric_limits<double>::quiet_NaN();
            const BuildingProfileColumn col = sample_building_profile_at(settlement_svc->buildings(), hfn_eff, x, z);

            out += "{\"d\":";
            json_num(out, d, 2);
            out += ",\"x\":";
            json_num(out, x, 2);
            out += ",\"z\":";
            json_num(out, z, 2);
            out += ",\"land\":";
            json_bool(out, ts.land);
            out += ",\"water\":";
            json_bool(out, ts.water);
            out += ",\"raw_y\":";
            json_num(out, raw_y, 3);
            out += ",\"eff_y\":";
            json_num(out, eff_y, 3);
            out += ",\"has_building\":";
            json_bool(out, col.has_building);
            out += ",\"has_floor\":";
            json_bool(out, col.has_floor);
            out += ",\"floor_y\":";
            if (col.has_floor) json_num(out, col.floor_y, 3); else out += "null";
            out += ",\"roof_y\":";
            if (col.has_building) json_num(out, col.roof_y, 3); else out += "null";
            out += ",\"has_support\":";
            json_bool(out, col.has_support);
            out += ",\"support_top_y\":";
            if (col.has_support) json_num(out, col.support_top_y, 3); else out += "null";
            out += ",\"support_bot_y\":";
            if (col.has_support) json_num(out, col.support_bottom_y, 3); else out += "null";
            out += ",\"foundation\":";
            json_str(out, col.standalone_facility ? "standalone" : foundation_key(col.foundation));
            out += "}";
        }
        out += "]}";
        return out;
    }

    std::string build_local_scene_json(uint32_t req_sid) const {
        uint32_t sid = req_sid;
        if (sid == 0 || settlement_svc->grown_clusters().count(sid) == 0) {
            sid = selected_settlement_id;
        }
        double cx = focus.x, cz = focus.z;
        const GrownClusterResult *grown = nullptr;
        if (const auto it = settlement_svc->grown_clusters().find(sid); it != settlement_svc->grown_clusters().end()) {
            grown = &it->second;
            cx = grown->hub_x;
            cz = grown->hub_z;
        }
        constexpr double HALF_M = 80.0; // 160m x 160m 局部窗
        constexpr int GRID_N = 41;      // 4m 间距
        const double step_m = (HALF_M * 2.0) / (GRID_N - 1);
        const double gx_start = cx - HALF_M;
        const double gz_start = cz - HALF_M;
        const auto hfn = settlement_svc->make_terrain_height_fn(true);

        std::string out;
        out.reserve(131072);
        out += "{\"settlement_id\":" + std::to_string(sid);
        out += ",\"center_x\":";
        json_num(out, cx, 2);
        out += ",\"center_z\":";
        json_num(out, cz, 2);
        out += ",\"half_size_m\":";
        json_num(out, HALF_M, 1);

        // 局部地形三角网格高程矩阵
        out += ",\"terrain_mesh\":{\"nx\":" + std::to_string(GRID_N) + ",\"nz\":" + std::to_string(GRID_N) +
               ",\"x0\":";
        json_num(out, gx_start, 2);
        out += ",\"z0\":";
        json_num(out, gz_start, 2);
        out += ",\"step\":";
        json_num(out, step_m, 2);
        out += ",\"heights\":[";
        std::vector<int> water_mask;
        water_mask.reserve(GRID_N * GRID_N);
        for (int iz = 0; iz < GRID_N; ++iz) {
            const double wz = gz_start + iz * step_m;
            for (int ix = 0; ix < GRID_N; ++ix) {
                if (iz > 0 || ix > 0) out.push_back(',');
                const double wx = gx_start + ix * step_m;
                const TerrainSurfaceSample ts = terrain_view->sample(wx, wz);
                const double gy = hfn ? hfn(wx, wz) : ts.effective_elevation_m;
                if (ts.land && std::isfinite(gy)) {
                    json_num(out, gy, 2);
                    water_mask.push_back(ts.water ? 2 : 1);
                } else {
                    out += "null";
                    water_mask.push_back(0);
                }
            }
        }
        out += "],\"flags\":[";
        for (size_t i = 0; i < water_mask.size(); ++i) {
            if (i > 0) out.push_back(',');
            out += std::to_string(water_mask[i]);
        }
        out += "]}";

        // 建筑三维构件三角网格（按构件类别标记：0地板 1台基木桩 2墙 3屋顶 4楼梯 5设施 6废墟）
        const int32_t c_x0 = world_to_cell(gx_start);
        const int32_t c_z0 = world_to_cell(gz_start);
        const int32_t c_x1 = world_to_cell(cx + HALF_M);
        const int32_t c_z1 = world_to_cell(cz + HALF_M);
        const Chunk2 ch0 = chunk_of_cell(c_x0, c_z0);
        const Chunk2 ch1 = chunk_of_cell(c_x1, c_z1);

        std::vector<float> pos, nrm, col;
        std::vector<int32_t> idx;
        std::vector<uint8_t> cats;
        for (int32_t chz = ch0.cz; chz <= ch1.cz; ++chz) {
            for (int32_t chx = ch0.cx; chx <= ch1.cx; ++chx) {
                const ChunkBuildingMesh cm = build_chunk_building_mesh(settlement_svc->buildings(), Chunk2{ chx, chz }, hfn, true);
                if (cm.empty()) continue;
                const int32_t vo = static_cast<int32_t>(pos.size() / 3);
                pos.insert(pos.end(), cm.positions.begin(), cm.positions.end());
                nrm.insert(nrm.end(), cm.normals.begin(), cm.normals.end());
                col.insert(col.end(), cm.colors.begin(), cm.colors.end());
                cats.insert(cats.end(), cm.tri_categories.begin(), cm.tri_categories.end());
                for (int32_t id : cm.indices) idx.push_back(vo + id);
            }
        }
        out += ",\"building_mesh\":{\"positions\":[";
        for (size_t i = 0; i < pos.size(); ++i) {
            if (i > 0) out.push_back(',');
            json_num(out, pos[i], 2);
        }
        out += "],\"colors\":[";
        for (size_t i = 0; i < col.size(); i += 4) {
            if (i > 0) out.push_back(',');
            json_num(out, col[i], 2); out.push_back(',');
            json_num(out, col[i + 1], 2); out.push_back(',');
            json_num(out, col[i + 2], 2);
        }
        out += "],\"indices\":[";
        for (size_t i = 0; i < idx.size(); ++i) {
            if (i > 0) out.push_back(',');
            out += std::to_string(idx[i]);
        }
        out += "],\"tri_categories\":[";
        for (size_t i = 0; i < cats.size(); ++i) {
            if (i > 0) out.push_back(',');
            out += std::to_string(cats[i]);
        }
        out += "]}";

        // 接地支撑点（木桩四角/台基四角）用于高亮显示扎入土层 15cm
        out += ",\"grounding_supports\":[";
        bool first_sp = true;
        for (const auto &kv : settlement_svc->buildings().cells()) {
            const CellPiece &cp = kv.second;
            if (cp.cell.story != 0 || cp.foundation == FoundationKind::None) continue;
            const double wx = human::building::cell_center_x(cp.cell.gx), wz = human::building::cell_center_z(cp.cell.gz);
            if (std::abs(wx - cx) > HALF_M || std::abs(wz - cz) > HALF_M) continue;
            for (const auto &s : compute_cell_foundation_supports(cp, hfn)) {
                if (!first_sp) out.push_back(',');
                first_sp = false;
                out += "{\"x\":"; json_num(out, s.x, 2);
                out += ",\"z\":"; json_num(out, s.z, 2);
                out += ",\"top_y\":"; json_num(out, s.top_y, 2);
                out += ",\"bot_y\":"; json_num(out, s.bottom_y, 2);
                out += ",\"ground_y\":"; json_num(out, s.ground_y, 2);
                out += ",\"embed_m\":"; json_num(out, s.embed_depth_m, 3);
                out += ",\"kind\":"; json_str(out, foundation_key(s.foundation));
                out += "}";
            }
        }
        out += "]";

        // 2D 掀顶户型网格与门户墙边
        int32_t min_gx = world_to_cell(cx) - 10, max_gx = world_to_cell(cx) + 10;
        int32_t min_gz = world_to_cell(cz) - 10, max_gz = world_to_cell(cz) + 10;
        bool has_local_cell = false;
        for (const auto &kv : settlement_svc->buildings().cells()) {
            const CellPiece &cp = kv.second;
            const double wx = human::building::cell_center_x(cp.cell.gx), wz = human::building::cell_center_z(cp.cell.gz);
            if (std::abs(wx - cx) > 65.0 || std::abs(wz - cz) > 65.0) continue;
            if (!has_local_cell) {
                min_gx = max_gx = cp.cell.gx;
                min_gz = max_gz = cp.cell.gz;
                has_local_cell = true;
            } else {
                min_gx = std::min(min_gx, cp.cell.gx);
                max_gx = std::max(max_gx, cp.cell.gx);
                min_gz = std::min(min_gz, cp.cell.gz);
                max_gz = std::max(max_gz, cp.cell.gz);
            }
        }
        min_gx -= 2; max_gx += 2; min_gz -= 2; max_gz += 2;

        out += ",\"floorplan\":{\"gx0\":" + std::to_string(min_gx) +
               ",\"gz0\":" + std::to_string(min_gz) +
               ",\"w\":" + std::to_string(max_gx - min_gx + 1) +
               ",\"d\":" + std::to_string(max_gz - min_gz + 1) + ",\"cells\":[";
        bool first_fc = true;
        for (const auto &kv : settlement_svc->buildings().cells()) {
            const CellPiece &cp = kv.second;
            if (cp.cell.story != 0) continue;
            if (cp.cell.gx < min_gx || cp.cell.gx > max_gx || cp.cell.gz < min_gz || cp.cell.gz > max_gz) continue;
            if (!first_fc) out.push_back(',');
            first_fc = false;
            const RoomId rid = settlement_svc->buildings().room_at(cp.cell);
            const RecognizedRoom *rm = settlement_svc->buildings().find_room(rid);
            out += "{\"gx\":" + std::to_string(cp.cell.gx) +
                   ",\"gz\":" + std::to_string(cp.cell.gz) +
                   ",\"room_id\":" + std::to_string(rid) +
                   ",\"suite_id\":" + std::to_string(rm ? rm->suite_id : 0) +
                   ",\"kind\":";
            json_str(out, rm ? room_kind_key(rm->kind) : "exterior");
            out += ",\"rain_shield\":";
            json_num(out, rm ? rm->shield.rain_shield : 0.0, 2);
            out += ",\"has_breach\":";
            json_bool(out, rm ? rm->has_breach : false);
            out += ",\"foundation\":";
            json_str(out, foundation_key(cp.foundation));
            out += ",\"has_roof\":";
            json_bool(out, cp.intact_roof());
            out += ",\"floor_y\":";
            json_num(out, cp.floor_y(), 2);
            out += "}";
        }
        out += "],\"walls\":[";
        bool first_w = true;
        for (const auto &kv : settlement_svc->buildings().walls()) {
            const EdgeWallPiece &wp = kv.second;
            if (wp.key.story != 0) continue;
            if (wp.key.gx < min_gx || wp.key.gx > max_gx + 1 || wp.key.gz < min_gz || wp.key.gz > max_gz + 1) continue;
            if (!first_w) out.push_back(',');
            first_w = false;
            out += "{\"gx\":" + std::to_string(wp.key.gx) +
                   ",\"gz\":" + std::to_string(wp.key.gz) +
                   ",\"story\":" + std::to_string(wp.key.story) +
                   ",\"axis\":" + std::to_string(static_cast<int>(wp.key.axis)) +
                   ",\"kind\":";
            json_str(out, wall_kind_key(wp.kind));
            out += ",\"effective_kind\":";
            json_str(out, wall_kind_key(wp.effective_kind()));
            out += ",\"lock_mode\":" + std::to_string(static_cast<int>(wp.lock_mode)) +
                   ",\"health\":";
            json_num(out, wp.health, 2);
            out += "}";
        }
        out += "],\"facilities\":[";
        bool first_ff = true;
        for (const auto &kv : settlement_svc->buildings().facilities()) {
            const Facility &fac = kv.second;
            if (fac.anchor_cell.gx < min_gx || fac.anchor_cell.gx > max_gx ||
                fac.anchor_cell.gz < min_gz || fac.anchor_cell.gz > max_gz) continue;
            if (!first_ff) out.push_back(',');
            first_ff = false;
            out += "{\"id\":" + std::to_string(fac.id) +
                   ",\"kind\":";
            json_str(out, fac.kind_key);
            out += ",\"form\":" + std::to_string(static_cast<int>(fac.form)) +
                   ",\"gx\":" + std::to_string(fac.anchor_cell.gx) +
                   ",\"gz\":" + std::to_string(fac.anchor_cell.gz) +
                   ",\"span_x\":" + std::to_string(fac.span_x) +
                   ",\"span_z\":" + std::to_string(fac.span_z) +
                   ",\"stock\":";
            json_num(out, fac.total_stock(), 1);
            out += ",\"rain_shield\":";
            json_num(out, fac.effective_shield.rain_shield, 2);
            out += "}";
        }
        out += "],\"debris\":[";
        bool first_db = true;
        for (const auto &kv : settlement_svc->buildings().debris_piles()) {
            const DebrisPile &dp = kv.second;
            if (dp.cell.gx < min_gx || dp.cell.gx > max_gx || dp.cell.gz < min_gz || dp.cell.gz > max_gz) continue;
            if (!first_db) out.push_back(',');
            first_db = false;
            out += "{\"gx\":" + std::to_string(dp.cell.gx) + ",\"gz\":" + std::to_string(dp.cell.gz) +
                   ",\"total\":";
            json_num(out, dp.total_amount(), 1);
            out += "}";
        }
        out += "]}";

        // 推荐 A—B 剖面切线：穿过首户正房与坡向梯度
        double px0 = cx - 12.0, pz0 = cz, px1 = cx + 12.0, pz1 = cz;
        if (grown && !grown->compounds.empty()) {
            const double hx = human::building::cell_center_x(grown->compounds[0].main_room_cell.gx);
            const double hz = human::building::cell_center_z(grown->compounds[0].main_room_cell.gz);
            const TerrainSurfaceSample hs = terrain_view->sample(hx, hz);
            double ux = 1.0, uz = 0.0;
            const double sl = hs.slope();
            if (sl > 1e-3) {
                ux = hs.grad_x / sl;
                uz = hs.grad_z / sl;
            }
            px0 = hx - ux * 11.0;
            pz0 = hz - uz * 11.0;
            px1 = hx + ux * 11.0;
            pz1 = hz + uz * 11.0;
        }
        out += ",\"recommended_profile\":{\"x0\":";
        json_num(out, px0, 2);
        out += ",\"z0\":";
        json_num(out, pz0, 2);
        out += ",\"x1\":";
        json_num(out, px1, 2);
        out += ",\"z1\":";
        json_num(out, pz1, 2);
        out += "}}";
        return out;
    }

    std::string handle_config(const std::string &body, int &status) {
        JsonVal root;
        if (!JsonParser(body).parse(root) || root.type != JsonVal::Object) {
            status = 400;
            return "{\"ok\":false,\"error\":\"无效 JSON 请求体\"}";
        }
        status = 200;

        const bool want_rebuild = (root.get("terrain_mode") != nullptr) || (root.get("recipe_id") != nullptr) ||
                (root.get("seed") != nullptr);
        if (want_rebuild) {
            const std::string nm = root.get_str("terrain_mode", terrain_mode);
            const std::string nr = root.get_str("recipe_id", recipe_id);
            const uint64_t nseed = root.get("seed") ? static_cast<uint64_t>(std::max<int64_t>(1, root.get_i64("seed", 42))) : seed;
            const double hdays = root.get_num("history_days", 0.0);
            if (!rebuild_mode(nm, nr, nseed, hdays, last_message)) {
                status = 500;
                return "{\"ok\":false,\"error\":\"" + last_message + "\"}";
            }
        }

        if (const JsonVal *sel = root.get("select_settlement_id")) {
            if (sel->type == JsonVal::Number) {
                selected_settlement_id = static_cast<uint32_t>(std::max<int64_t>(0, static_cast<int64_t>(sel->n)));
                if (const auto it = settlement_svc->grown_clusters().find(selected_settlement_id);
                        it != settlement_svc->grown_clusters().end()) {
                    last_message = "已选中聚落 #" + std::to_string(selected_settlement_id);
                }
            }
        }

        if (const JsonVal *sc = root.get("spawn_cluster")) {
            if (sc->type == JsonVal::Object) {
                const double sx = sc->get_num("x", focus.x);
                const double sz = sc->get_num("z", focus.z);
                const int hh = static_cast<int>(sc->get_i64("households", 4));
                const int tier_i = std::clamp(static_cast<int>(sc->get_i64("tier", 1)), 0, 3);
                const int pol_i = std::clamp(static_cast<int>(sc->get_i64("earthwork_policy", 1)), 0, 1);
                const int cond_i = std::clamp(static_cast<int>(sc->get_i64("condition", 0)), 0, 2);
                const int mat_i = std::clamp(static_cast<int>(sc->get_i64("material", 1)), 0, 3);
                ClusterDemandSpec spec = make_demo_cluster_spec(
                        0, seed + static_cast<uint64_t>(std::llround(std::abs(sx) * 13 + std::abs(sz) * 7)),
                        sx, sz, hh, static_cast<CirculationTier>(tier_i),
                        static_cast<EarthworkPolicy>(pol_i),
                        static_cast<ClusterCondition>(cond_i),
                        static_cast<BuildMaterial>(mat_i));
                const GrownClusterResult g = settlement_svc->spawn_custom_cluster(spec, false);
                if (!g.ok) {
                    status = 400;
                    return "{\"ok\":false,\"error\":\"该坐标无法试长聚落（可能落海或坡度过陡）\"}";
                }
                selected_settlement_id = g.cluster_id;
                focus.x = g.hub_x;
                focus.z = g.hub_z;
                focus.y = g.hub_y;
                focus.ground_y = g.hub_y;
                focus.grounded = true;
                settlement_svc->set_focus_windows({ focus });
                last_message = "已在 (" + std::to_string(int(std::lround(g.hub_x))) + ", " +
                        std::to_string(int(std::lround(g.hub_z))) + ") 现场试长聚落 #" + std::to_string(g.cluster_id);
            }
        }
        return build_state_json();
    }

    std::string handle_action(const std::string &body, int &status) {
        JsonVal root;
        if (!JsonParser(body).parse(root) || root.type != JsonVal::Object) {
            status = 400;
            return "{\"ok\":false,\"error\":\"无效 JSON 请求体\"}";
        }
        status = 200;
        const std::string act = root.get_str("action");

        if (act == "step_1h") {
            settlement_svc->runtime_step(3600.0);
            last_message = "已推进 +1 小时";
        } else if (act == "step_1d") {
            settlement_svc->fast_forward_days(1.0);
            last_message = "已快进 +1 天";
        } else if (act == "step_30d") {
            settlement_svc->fast_forward_days(30.0);
            last_message = "已快进 +30 天";
        } else if (act == "step") {
            if (root.get("days")) settlement_svc->fast_forward_days(root.get_num("days", 1.0));
            else settlement_svc->runtime_step(root.get_num("seconds", 3600.0));
            last_message = "已推进自定义时间步";
        } else if (act == "move_focus") {
            focus.viewer_id = 1;
            focus.x = root.get_num("x", focus.x);
            focus.z = root.get_num("z", focus.z);
            const auto hfn = settlement_svc->make_terrain_height_fn(true);
            const double gy = hfn ? hfn(focus.x, focus.z) : 0.0;
            focus.ground_y = std::isfinite(gy) ? gy : 0.0;
            focus.grounded = root.get_bool("grounded", true);
            focus.y = root.get("y") ? root.get_num("y", focus.ground_y) : (focus.grounded ? focus.ground_y : focus.ground_y + 65.0);
            focus.horizontal_speed_mps = root.get_num("speed_mps", 0.0);
            settlement_svc->set_focus_windows({ focus });
            last_message = "已更新 FocusWindow（速度 " + std::to_string(int(std::lround(focus.horizontal_speed_mps))) +
                    " m/s，" + (focus.grounded ? "落地" : "高空飞掠") + "）";
        } else if (act == "set_weather") {
            WeatherForcing wx = settlement_svc->weather();
            if (root.get("is_raining")) wx.is_raining = root.get_bool("is_raining", wx.is_raining);
            if (root.get("temp_c")) wx.ambient_temp_c = root.get_num("temp_c", wx.ambient_temp_c);
            settlement_svc->set_weather(wx);
            last_message = wx.is_raining ? "已开启降雨" : "已切回晴朗";
        } else if (act == "dispatch_trade") {
            const uint32_t sid = static_cast<uint32_t>(root.get_i64("settlement_id", selected_settlement_id));
            const double amt = root.get_num("amount", 45.0);
            const uint32_t id = settlement_svc->dispatch_food_ship_to(sid, amt);
            last_message = id != 0 ? ("已向聚落 #" + std::to_string(sid) + " 派发运粮补给 +" + std::to_string(int(amt)))
                                   : "无可用目标聚落";
        } else if (act == "edit_cell") {
            const std::string op = root.get_str("op");
            const int32_t gx = static_cast<int32_t>(root.get_i64("gx", 0));
            const int32_t gz = static_cast<int32_t>(root.get_i64("gz", 0));
            const int16_t story = static_cast<int16_t>(root.get_i64("story", 0));
            const WallAxis axis = (root.get_i64("axis", 0) == 1) ? WallAxis::WestEdge : WallAxis::NorthEdge;
            const WallEdgeKey wk{ gx, gz, story, axis };

            // 自动推导合理 base_y
            double base_y = 0.0;
            if (const auto *existing_w = settlement_svc->buildings().find_wall(wk)) {
                base_y = existing_w->base_y_m;
            } else if (const auto *c0 = settlement_svc->buildings().find_cell({ gx, gz, story })) {
                base_y = c0->base_y_m;
            } else {
                const auto hfn = settlement_svc->make_terrain_height_fn(true);
                const double gy = hfn ? hfn(human::building::cell_center_x(gx), human::building::cell_center_z(gz)) : 0.0;
                base_y = (std::isfinite(gy) ? gy : 0.0) + FLOOR_CLEARANCE_STILTS_M;
            }

            BuildingFlushReport rep;
            if (op == "build_wall") {
                EdgeWallPiece wp;
                wp.key = wk;
                wp.base_y_m = base_y;
                wp.kind = WallKind::SolidWall;
                wp.material = static_cast<BuildMaterial>(std::clamp<int64_t>(root.get_i64("material", 1), 0, 3));
                rep = settlement_svc->edit_wall_or_door(BuildingCommand::set_wall(wp));
                last_message = "已砌墙 (" + std::to_string(gx) + "," + std::to_string(gz) + ")";
            } else if (op == "remove_wall") {
                rep = settlement_svc->edit_wall_or_door(BuildingCommand::remove_wall(wk));
                last_message = "已拆墙 (" + std::to_string(gx) + "," + std::to_string(gz) + ")";
            } else if (op == "breach_wall") {
                rep = settlement_svc->edit_wall_or_door(BuildingCommand::damage_wall(wk, 10.0f));
                last_message = "已砸破墙体（破口外泄废墟堆: " + std::to_string(rep.spilled_debris_piles) + "）";
            } else if (op == "lock_door") {
                const auto lm = static_cast<DoorLockMode>(std::clamp<int64_t>(root.get_i64("lock_mode", 4), 0, 4));
                rep = settlement_svc->edit_wall_or_door(BuildingCommand::set_door_lock(wk, lm));
                last_message = "已锁门（topology_generation=" + std::to_string(rep.topology_generation) + " 不变）";
            } else if (op == "unlock_door") {
                rep = settlement_svc->edit_wall_or_door(BuildingCommand::set_door_lock(wk, DoorLockMode::Open));
                last_message = "已解锁门洞";
            } else {
                status = 400;
                return "{\"ok\":false,\"error\":\"未知 edit_cell op\"}";
            }
        } else if (act == "shadow_check") {
            const double dur = root.get_num("duration_s", 2000.0);
            const bool rain = root.get_bool("is_raining", settlement_svc->weather().is_raining);
            last_shadow = settlement_svc->run_shadow_dual_track_check(dur, rain);
            has_shadow = true;
            last_message = last_shadow.ok ? "影子双轨对拍通过（残差 < 1e-9）" : "影子双轨对拍检测到残差";
            std::string out = "{\"ok\":true,\"shadow\":";
            append_shadow_json(out, last_shadow);
            out += ",\"message\":";
            json_str(out, last_message);
            out += "}";
            return out;
        } else {
            status = 400;
            return "{\"ok\":false,\"error\":\"未知 action\"}";
        }
        return build_state_json();
    }
};

// ---------------- 极简本机离线 HTTP/1.1 服务（严格绑 127.0.0.1） ----------------

#ifdef _WIN32

std::map<std::string, std::string> parse_query_params(const std::string &query) {
    std::map<std::string, std::string> out;
    size_t pos = 0;
    while (pos < query.size()) {
        const size_t amp = query.find('&', pos);
        const std::string pair = query.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
        const size_t eq = pair.find('=');
        if (eq != std::string::npos) {
            out[pair.substr(0, eq)] = pair.substr(eq + 1);
        } else if (!pair.empty()) {
            out[pair] = "";
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return out;
}

double query_double(const std::map<std::string, std::string> &q, const std::string &k, double def) {
    const auto it = q.find(k);
    if (it == q.end() || it->second.empty()) return def;
    char *end = nullptr;
    const double v = std::strtod(it->second.c_str(), &end);
    return (end != it->second.c_str() && std::isfinite(v)) ? v : def;
}

int query_int(const std::map<std::string, std::string> &q, const std::string &k, int def) {
    const auto it = q.find(k);
    if (it == q.end() || it->second.empty()) return def;
    return static_cast<int>(std::strtol(it->second.c_str(), nullptr, 10));
}

void send_all(SOCKET s, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        const int chunk = static_cast<int>(std::min<size_t>(len - sent, 65536));
        const int n = ::send(s, data + sent, chunk, 0);
        if (n <= 0) break;
        sent += static_cast<size_t>(n);
    }
}

void send_http_response(SOCKET s, int status, const char *reason, const char *content_type, const std::string &body) {
    std::ostringstream hdr;
    hdr << "HTTP/1.1 " << status << " " << reason << "\r\n"
        << "Content-Type: " << content_type << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Cache-Control: no-store\r\n"
        << "Connection: close\r\n\r\n";
    const std::string h = hdr.str();
    send_all(s, h.data(), h.size());
    if (!body.empty()) {
        send_all(s, body.data(), body.size());
    }
}

bool read_http_request(SOCKET s, std::string &method, std::string &target, std::string &body) {
    std::string raw;
    raw.reserve(4096);
    char buf[8192];
    size_t hdr_end = std::string::npos;
    while (hdr_end == std::string::npos) {
        const int n = ::recv(s, buf, sizeof(buf), 0);
        if (n <= 0) return false;
        raw.append(buf, static_cast<size_t>(n));
        if (raw.size() > 65536) return false;
        hdr_end = raw.find("\r\n\r\n");
    }

    const std::string hdrs = raw.substr(0, hdr_end);
    body = raw.substr(hdr_end + 4);
    const size_t line_end = hdrs.find("\r\n");
    const std::string req_line = hdrs.substr(0, line_end);
    const size_t sp1 = req_line.find(' ');
    const size_t sp2 = (sp1 != std::string::npos) ? req_line.find(' ', sp1 + 1) : std::string::npos;
    if (sp1 == std::string::npos || sp2 == std::string::npos) return false;
    method = req_line.substr(0, sp1);
    target = req_line.substr(sp1 + 1, sp2 - sp1 - 1);

    size_t content_len = 0;
    size_t pos = (line_end == std::string::npos) ? hdrs.size() : line_end + 2;
    while (pos < hdrs.size()) {
        const size_t next = hdrs.find("\r\n", pos);
        const std::string line = hdrs.substr(pos, next == std::string::npos ? std::string::npos : next - pos);
        const size_t colon = line.find(':');
        if (colon != std::string::npos) {
            std::string key = line.substr(0, colon);
            std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (key == "content-length") {
                content_len = static_cast<size_t>(std::strtoull(line.c_str() + colon + 1, nullptr, 10));
            }
        }
        if (next == std::string::npos) break;
        pos = next + 2;
    }

    if (content_len > 4 * 1024 * 1024) return false;
    while (body.size() < content_len) {
        const int n = ::recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        body.append(buf, static_cast<size_t>(n));
    }
    if (body.size() > content_len) body.resize(content_len);
    return true;
}

int run_http_server(int port, const std::string &pack_dir) {
    LabSession session;
    session.init(pack_dir);

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::fprintf(stderr, "WSAStartup 失败\n");
        return 1;
    }
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);

    SOCKET listen_sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listen_sock == INVALID_SOCKET) {
        std::fprintf(stderr, "socket 创建失败\n");
        WSACleanup();
        return 1;
    }

    int reuse = 1;
    ::setsockopt(listen_sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&reuse), sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<u_short>(port));
    // 安全红线：严格只绑回环地址 127.0.0.1，严禁绑 0.0.0.0
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (::bind(listen_sock, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        std::fprintf(stderr, "绑定 127.0.0.1:%d 失败（错误码 %d）\n", port, WSAGetLastError());
        ::closesocket(listen_sock);
        WSACleanup();
        return 1;
    }
    if (::listen(listen_sock, 16) == SOCKET_ERROR) {
        std::fprintf(stderr, "listen 失败\n");
        ::closesocket(listen_sock);
        WSACleanup();
        return 1;
    }

    std::printf("zhouzhu_settlement_lab listening on http://127.0.0.1:%d/ (mode=%s, recipe=%s)\n",
            port, session.terrain_mode.c_str(), session.recipe_id.c_str());
    std::fflush(stdout);

    const std::string html_path = resolve_existing_path("tools/settlement-lab/index.html");

    while (!g_stop_requested.load()) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(listen_sock, &fds);
        timeval tv{};
        tv.tv_sec = 0;
        tv.tv_usec = 250000;
        const int sel = ::select(0, &fds, nullptr, nullptr, &tv);
        if (sel <= 0) continue;

        SOCKET client = ::accept(listen_sock, nullptr, nullptr);
        if (client == INVALID_SOCKET) continue;
        DWORD timeout_ms = 2000;
        ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeout_ms), sizeof(timeout_ms));

        std::string method, target, body;
        if (read_http_request(client, method, target, body)) {
            const size_t qpos = target.find('?');
            const std::string path = (qpos == std::string::npos) ? target : target.substr(0, qpos);
            const auto query = (qpos == std::string::npos) ? std::map<std::string, std::string>{}
                                                           : parse_query_params(target.substr(qpos + 1));

            if (method == "GET" && (path == "/" || path == "/index.html")) {
                const std::string html = read_file_bytes(html_path);
                if (html.empty()) {
                    send_http_response(client, 404, "Not Found", "text/plain; charset=utf-8",
                            "tools/settlement-lab/index.html 未找到");
                } else {
                    send_http_response(client, 200, "OK", "text/html; charset=utf-8", html);
                }
            } else if (method == "GET" && path == "/favicon.ico") {
                send_http_response(client, 204, "No Content", "text/plain", "");
            } else if (method == "GET" && path == "/api/state") {
                send_http_response(client, 200, "OK", "application/json; charset=utf-8",
                        session.build_state_json());
            } else if (method == "POST" && path == "/api/config") {
                int st = 200;
                const std::string resp = session.handle_config(body, st);
                send_http_response(client, st, st == 200 ? "OK" : "Bad Request",
                        "application/json; charset=utf-8", resp);
            } else if (method == "POST" && path == "/api/action") {
                int st = 200;
                const std::string resp = session.handle_action(body, st);
                send_http_response(client, st, st == 200 ? "OK" : "Bad Request",
                        "application/json; charset=utf-8", resp);
            } else if (method == "GET" && path == "/api/profile") {
                const double x0 = query_double(query, "x0", session.focus.x - 12.0);
                const double z0 = query_double(query, "z0", session.focus.z);
                const double x1 = query_double(query, "x1", session.focus.x + 12.0);
                const double z1 = query_double(query, "z1", session.focus.z);
                const int samples = query_int(query, "samples", 160);
                send_http_response(client, 200, "OK", "application/json; charset=utf-8",
                        session.build_profile_json(x0, z0, x1, z1, samples));
            } else if (method == "GET" && path == "/api/local_scene") {
                const uint32_t sid = static_cast<uint32_t>(std::max(0, query_int(query, "settlement_id", 0)));
                send_http_response(client, 200, "OK", "application/json; charset=utf-8",
                        session.build_local_scene_json(sid));
            } else {
                send_http_response(client, 404, "Not Found", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"Not Found\"}");
            }
        }
        ::closesocket(client);
    }

    ::closesocket(listen_sock);
    WSACleanup();
    return 0;
}

#endif // _WIN32

} // namespace

int main(int argc, char **argv) {
#ifdef _WIN32
    SetErrorMode(0x0001 | 0x0002); // SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX
    SetConsoleOutputCP(CP_UTF8);
#endif

    bool mode_audit = false;
    bool mode_serve = false;
    int port = 4188;
    std::string pack_dir = "game/planet/seed42/groups/6068";

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--audit") {
            mode_audit = true;
        } else if (arg == "--serve") {
            mode_serve = true;
        } else if (arg == "--port" && i + 1 < argc) {
            port = std::clamp(std::atoi(argv[++i]), 1024, 65535);
        } else if (arg == "--pack" && i + 1 < argc) {
            pack_dir = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            std::printf("用法：\n"
                        "  zhouzhu_settlement_lab --audit [--pack <group_dir>]\n"
                        "  zhouzhu_settlement_lab --serve [--port 4188] [--pack <group_dir>]\n");
            return 0;
        }
    }

    if (mode_audit) {
        return run_cli_audit(pack_dir);
    }
    if (mode_serve) {
#ifdef _WIN32
        return run_http_server(port, pack_dir);
#else
        std::fprintf(stderr, "当前平台未实现 Winsock HTTP 服务\n");
        return 1;
#endif
    }

    // 默认直接运行 CLI 巡检
    return run_cli_audit(pack_dir);
}
