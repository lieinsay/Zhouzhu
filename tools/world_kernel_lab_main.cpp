#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "human/building_settlement_service.h"
#include "kernel/world_kernel.h"
#include "services/ecology_resources/ecology_resources_service.h"
#include "services/planet_climate/planet_climate_service.h"
#include "services/terrain_geology/terrain_geology_service.h"
#include "services/water_hydrology/water_hydrology_service.h"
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

// ---------------- 极简文件、JSON 编解码 ----------------

std::string read_file_bytes(const std::string &path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return {};
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

std::string resolve_existing_path(const std::string &rel_or_abs) {
    std::error_code ec;
    if (std::filesystem::exists(rel_or_abs, ec)) return rel_or_abs;
#ifdef ZHOUZHU_SOURCE_DIR
    const std::string alt = std::string(ZHOUZHU_SOURCE_DIR) + "/" + rel_or_abs;
    if (std::filesystem::exists(alt, ec)) return alt;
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
    if (std::abs(v) < 1e-12) v = 0.0;
    char fmt[16];
    std::snprintf(fmt, sizeof(fmt), "%%.%df", std::clamp(precision, 0, 12));
    char buf[64];
    std::snprintf(buf, sizeof(buf), fmt, v);
    out += buf;
}

void json_bool(std::string &out, bool v) {
    out += v ? "true" : "false";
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
    bool parse_string(std::string &out) {
        if (pos_ >= s_.size() || s_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= s_.size()) return false;
                const char e = s_[pos_++];
                switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }
    bool parse_number(double &out) {
        const char *start = s_.c_str() + pos_;
        char *end = nullptr;
        out = std::strtod(start, &end);
        if (end == start) return false;
        pos_ = static_cast<size_t>(end - s_.c_str());
        return std::isfinite(out);
    }
    bool parse_value(JsonVal &out) {
        skip_ws();
        if (pos_ >= s_.size()) return false;
        const char ch = s_[pos_];
        if (ch == 'n') { if (!match("null")) return false; out = JsonVal{}; return true; }
        if (ch == 't') { if (!match("true")) return false; out.type = JsonVal::Bool; out.b = true; return true; }
        if (ch == 'f') { if (!match("false")) return false; out.type = JsonVal::Bool; out.b = false; return true; }
        if (ch == '"') { out.type = JsonVal::String; return parse_string(out.s); }
        if (ch == '[') {
            ++pos_;
            out.type = JsonVal::Array;
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
            while (pos_ < s_.size()) {
                JsonVal item;
                if (!parse_value(item)) return false;
                out.arr.push_back(std::move(item));
                skip_ws();
                if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
                if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
                return false;
            }
            return false;
        }
        if (ch == '{') {
            ++pos_;
            out.type = JsonVal::Object;
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
            while (pos_ < s_.size()) {
                std::string k;
                if (!parse_string(k)) return false;
                skip_ws();
                if (pos_ >= s_.size() || s_[pos_] != ':') return false;
                ++pos_;
                JsonVal v;
                if (!parse_value(v)) return false;
                out.obj[std::move(k)] = std::move(v);
                skip_ws();
                if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
                if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
                return false;
            }
            return false;
        }
        if (ch == '-' || (ch >= '0' && ch <= '9')) {
            out.type = JsonVal::Number;
            return parse_number(out.n);
        }
        return false;
    }
};

// ---------------- 辅助：从依赖图 JSON 提取拓扑序检查 ----------------

int order_index(const std::vector<std::string> &order, const std::string &id) {
    for (size_t i = 0; i < order.size(); ++i) {
        if (order[i] == id) return static_cast<int>(i);
    }
    return -1;
}

// ---------------- CLI 全自动总验收模式 (--audit) ----------------

int run_cli_audit(const std::string &pack_dir) {
    bool all_ok = true;
    std::string report;
    report.reserve(16384);
    report += "{\"audit\":\"zhouzhu_world_kernel_lab\"";
    report += ",\"pack_dir\":"; json_str(report, pack_dir);

    // 1. 全开依赖图核验
    bool full_graph_ok = false;
    int hard_edge_count = 0;
    int optional_edge_count = 0;
    int connected_edge_count = 0;
    std::vector<std::string> full_order;
    std::string full_err;
    {
        WorldKernelConfig cfg;
        cfg.base_mode = WorldBaseMode::NaturalPack;
        cfg.modules = WorldKernelModuleMask::all();
        cfg.pack_dir = pack_dir;
        WorldKernel k(cfg);
        const bool booted = k.assemble_and_boot(full_err);
        if (booted && k.registry()) {
            const auto &g = k.registry()->resolved_graph();
            full_order = g.execution_order;
            for (const auto &e : g.edges) {
                if (e.required) ++hard_edge_count;
                else ++optional_edge_count;
                if (e.connected) ++connected_edge_count;
            }
            const int pt = order_index(full_order, MOD_TERRAIN_GEOLOGY);
            const int pw = order_index(full_order, MOD_WATER_HYDROLOGY);
            const int pe = order_index(full_order, MOD_ECOLOGY_RESOURCES);
            const int ps = order_index(full_order, MOD_BUILDING_SETTLEMENT);
            const int pc = order_index(full_order, MOD_PLANET_CLIMATE);
            const bool topo_ok = (pt >= 0 && pc >= 0 && pw > pt && pe > pt && ps > pt && ps > pw && ps > pe);
            full_graph_ok = g.valid && topo_ok && hard_edge_count == 3 &&
                            connected_edge_count == (hard_edge_count + optional_edge_count);
        }
    }
    all_ok = all_ok && full_graph_ok;
    report += ",\"full_dependency_graph\":{\"ok\":"; json_bool(report, full_graph_ok);
    report += ",\"hard_edges\":" + std::to_string(hard_edge_count);
    report += ",\"optional_edges\":" + std::to_string(optional_edge_count);
    report += ",\"connected_edges\":" + std::to_string(connected_edge_count);
    report += ",\"execution_order\":[";
    for (size_t i = 0; i < full_order.size(); ++i) {
        if (i > 0) report.push_back(',');
        json_str(report, full_order[i]);
    }
    report += "],\"error\":"; json_str(report, full_err);
    report += "}";

    // 2. 合法裁剪子集核验
    struct SubsetCase {
        const char *name;
        WorldKernelModuleMask mask;
    };
    const std::vector<SubsetCase> valid_cases = {
        { "only_terrain", WorldKernelModuleMask::minimal_terrain() },
        { "terrain_and_water", WorldKernelModuleMask::terrain_and_water() },
        { "terrain_and_settlement", WorldKernelModuleMask::terrain_and_settlement() },
        { "climate_terrain_ecology", WorldKernelModuleMask::climate_terrain_ecology() },
    };
    bool valid_subsets_ok = true;
    report += ",\"valid_subsets\":[";
    for (size_t i = 0; i < valid_cases.size(); ++i) {
        if (i > 0) report.push_back(',');
        WorldKernelConfig cfg;
        cfg.base_mode = WorldBaseMode::SyntheticValley;
        cfg.modules = valid_cases[i].mask;
        WorldKernel k(cfg);
        std::string err;
        const bool ok = k.assemble_and_boot(err) && k.is_booted() && k.last_graph_valid();
        valid_subsets_ok = valid_subsets_ok && ok;
        report += "{\"name\":"; json_str(report, valid_cases[i].name);
        report += ",\"ok\":"; json_bool(report, ok);
        report += ",\"providers\":" + std::to_string(k.fold_registry().provider_count());
        report += ",\"error\":"; json_str(report, err);
        report += "}";
    }
    report += "]";
    all_ok = all_ok && valid_subsets_ok;

    // 3. 非法缺硬依赖子集拦截核验
    const std::vector<SubsetCase> invalid_cases = {
        { "water_without_terrain", { false, false, true, false, false } },
        { "ecology_without_terrain", { false, false, false, true, false } },
        { "settlement_without_terrain", { false, false, false, false, true } },
    };
    bool invalid_subsets_ok = true;
    report += ",\"invalid_subsets_blocked\":[";
    for (size_t i = 0; i < invalid_cases.size(); ++i) {
        if (i > 0) report.push_back(',');
        WorldKernelConfig cfg;
        cfg.base_mode = WorldBaseMode::SyntheticValley;
        cfg.modules = invalid_cases[i].mask;
        WorldKernel k(cfg);
        std::string err;
        const bool booted = k.assemble_and_boot(err);
        const std::string matrix = k.export_dependency_matrix_json();
        const bool blocked_ok = !booted && !k.last_graph_valid() &&
                                err.find("terrain_geology") != std::string::npos &&
                                matrix.find("\"missing_hard_dep\":true") != std::string::npos;
        invalid_subsets_ok = invalid_subsets_ok && blocked_ok;
        report += "{\"name\":"; json_str(report, invalid_cases[i].name);
        report += ",\"blocked_ok\":"; json_bool(report, blocked_ok);
        report += ",\"error\":"; json_str(report, err);
        report += "}";
    }
    report += "]";
    all_ok = all_ok && invalid_subsets_ok;

    // 4. SyntheticValley 五服务同台联合探针、联合剖面、接地零悬空校验
    bool syn_ok = false;
    {
        WorldKernelConfig cfg;
        cfg.base_mode = WorldBaseMode::SyntheticValley;
        cfg.modules = WorldKernelModuleMask::all();
        WorldKernel k(cfg);
        std::string err;
        const bool booted = k.assemble_and_boot(err);
        const auto p_water = k.inspect_point(0.0, 0.0);
        const auto p_bank = k.inspect_point(-12.0, 0.0);
        const auto prof = k.sample_combined_profile(-24.0, 0.0, 24.0, 0.0, 96);
        bool prof_has_water = false, prof_has_bldg = false;
        for (const auto &s : prof.samples) {
            if (s.has_water && s.water_depth_m > 0.0) prof_has_water = true;
            if (s.has_building) prof_has_bldg = true;
        }
        const auto ga = k.settlement_service()
                ? k.settlement_service()->audit_grounding(true)
                : human::building::GroundingAuditReport{};
        syn_ok = booted && p_water.climate_valid && p_water.has_terrain && p_water.water_present &&
                 p_water.available_stream_power_kw > 0.5 && p_water.ecology_valid && p_bank.has_settlement &&
                 prof_has_water && prof_has_bldg &&
                 ga.checked_cells > 0 && ga.floating_support_count == 0 && ga.buried_floor_count == 0;
        all_ok = all_ok && syn_ok;

        report += ",\"synthetic_valley\":{\"ok\":"; json_bool(report, syn_ok);
        report += ",\"water_depth_m\":"; json_num(report, p_water.water_depth_m, 3);
        report += ",\"stream_power_kw\":"; json_num(report, p_water.available_stream_power_kw, 3);
        report += ",\"profile_has_water\":"; json_bool(report, prof_has_water);
        report += ",\"profile_has_building\":"; json_bool(report, prof_has_bldg);
        report += ",\"checked_cells\":" + std::to_string(ga.checked_cells);
        report += ",\"floating\":" + std::to_string(ga.floating_support_count);
        report += ",\"buried\":" + std::to_string(ga.buried_floor_count);
        report += ",\"error\":"; json_str(report, err);
        report += "}";
    }

    // 5. #6068 真实自然岛包五服务联合探针、联合剖面、接地零悬空 + FoldRegistry 全量/焦点切换/乒乓警报/影子双轨
    bool pack_ok = false;
    bool fold_ok = false;
    bool parity_ok = false;
    {
        WorldKernelConfig cfg;
        cfg.base_mode = WorldBaseMode::NaturalPack;
        cfg.modules = WorldKernelModuleMask::all();
        cfg.pack_dir = pack_dir;
        WorldKernel k(cfg);
        std::string err;
        const bool booted = k.assemble_and_boot(err);
        const double ax = k.suggested_focus_x();
        const double az = k.suggested_focus_z();
        const auto p_hub = k.inspect_point(ax, az);

        // 寻一个真实河道点检验水系读数
        double rx = ax, rz = az;
        if (k.natural_terrain() && k.natural_terrain()->has_rivers()) {
            for (const auto &stem : k.natural_terrain()->get_rivers().get_stems()) {
                if (stem.v.size() >= 4) {
                    rx = stem.v[stem.v.size() / 2].x;
                    rz = stem.v[stem.v.size() / 2].z;
                    break;
                }
            }
        }
        const auto p_riv = k.inspect_point(rx, rz);
        const auto prof = k.sample_combined_profile(ax - 30.0, az, ax + 30.0, az, 120);
        bool prof_has_bldg = false;
        for (const auto &s : prof.samples) {
            if (s.has_building) prof_has_bldg = true;
        }
        const auto ga = k.settlement_service()
                ? k.settlement_service()->audit_grounding(true)
                : human::building::GroundingAuditReport{};
        pack_ok = booted && p_hub.climate_valid && p_hub.has_terrain && p_hub.land &&
                  p_hub.ecology_valid && p_hub.has_settlement && p_riv.has_water && p_riv.water_present &&
                  prof_has_bldg && ga.checked_cells > 0 &&
                  ga.floating_support_count == 0 && ga.buried_floor_count == 0;

        // 折叠监控核验：5 大服务全量上报
        const size_t provider_count = k.fold_registry().provider_count();
        const sim::FoldSummary sum0 = k.fold_registry().summarize(8);
        const bool all_5_systems =
                sum0.system_unit_counts.count("planet_climate") > 0 &&
                sum0.system_unit_counts.count("terrain_geology") > 0 &&
                sum0.system_unit_counts.count("water_hydrology") > 0 &&
                sum0.system_unit_counts.count("ecology_resources") > 0 &&
                sum0.system_unit_counts.count("human_economy") > 0;

        // 焦点进入 -> 展开，远离并过冷却 -> 回折
        human::FocusWindow near_fw;
        near_fw.viewer_id = 1;
        near_fw.x = ax;
        near_fw.z = az;
        near_fw.grounded = true;
        k.step_world(1.0, { near_fw });
        const auto ev_after_enter = k.fold_registry().events_since(0, 64);

        human::FocusWindow far_fw;
        far_fw.viewer_id = 1;
        far_fw.x = ax + 500.0;
        far_fw.z = az + 500.0;
        far_fw.grounded = true;
        k.step_world(20.0, { far_fw });
        const auto ev_after_exit = k.fold_registry().events_since(0, 64);

        // 边界高频横跳触发乒乓警报
        const size_t thrash_alerts = k.simulate_boundary_thrash(8);
        fold_ok = (provider_count == 5) && all_5_systems &&
                  !ev_after_enter.empty() && ev_after_exit.size() > ev_after_enter.size() &&
                  thrash_alerts >= 1;

        // 影子双轨守恒对拍
        const auto parity = k.run_shadow_parity_check(2000.0, true);
        parity_ok = parity.ok && parity.max_residual < 1e-9;

        all_ok = all_ok && pack_ok && fold_ok && parity_ok;

        report += ",\"pack_6068\":{\"ok\":"; json_bool(report, pack_ok);
        report += ",\"hub_x\":"; json_num(report, ax, 2);
        report += ",\"hub_z\":"; json_num(report, az, 2);
        report += ",\"hub_temp_c\":"; json_num(report, p_hub.temp_c, 2);
        report += ",\"river_depth_m\":"; json_num(report, p_riv.water_depth_m, 3);
        report += ",\"river_power_kw\":"; json_num(report, p_riv.available_stream_power_kw, 3);
        report += ",\"profile_has_building\":"; json_bool(report, prof_has_bldg);
        report += ",\"checked_cells\":" + std::to_string(ga.checked_cells);
        report += ",\"floating\":" + std::to_string(ga.floating_support_count);
        report += ",\"buried\":" + std::to_string(ga.buried_floor_count);
        report += ",\"error\":"; json_str(report, err);
        report += "}";

        report += ",\"fold_observability\":{\"ok\":"; json_bool(report, fold_ok);
        report += ",\"provider_count\":" + std::to_string(provider_count);
        report += ",\"all_5_systems\":"; json_bool(report, all_5_systems);
        report += ",\"events_after_enter\":" + std::to_string(ev_after_enter.size());
        report += ",\"events_after_exit\":" + std::to_string(ev_after_exit.size());
        report += ",\"thrash_alerts\":" + std::to_string(thrash_alerts);
        report += "}";

        report += ",\"shadow_parity\":{\"ok\":"; json_bool(report, parity_ok);
        report += ",\"max_residual\":"; json_num(report, parity.max_residual, 12);
        report += ",\"settlement_ok\":"; json_bool(report, parity.settlement_ok);
        report += ",\"climate_ok\":"; json_bool(report, parity.climate_ok);
        report += ",\"fine_cycles\":" + std::to_string(parity.fine_cycles);
        report += ",\"fold_cycles\":" + std::to_string(parity.fold_cycles);
        report += "}";
    }

    report += ",\"all_ok\":"; json_bool(report, all_ok);
    report += "}\n";
    std::printf("%s", report.c_str());
    return all_ok ? 0 : 1;
}

// ---------------- HTTP 会话管理 (--serve) ----------------

struct KernelLabSession {
    std::string default_pack_dir;
    std::unique_ptr<WorldKernel> kernel;
    bool focus_enabled = false;
    double focus_x = 0.0;
    double focus_z = 0.0;

    void init(const std::string &pack_dir) {
        default_pack_dir = pack_dir;
        WorldKernelConfig cfg;
        cfg.base_mode = WorldBaseMode::NaturalPack;
        cfg.modules = WorldKernelModuleMask::all();
        cfg.pack_dir = pack_dir;
        kernel = std::make_unique<WorldKernel>(cfg);
        std::string err;
        if (!kernel->assemble_and_boot(err)) {
            // 若自然包不可读则回退合成河谷，保证调试台始终可打开诊断
            cfg.base_mode = WorldBaseMode::SyntheticValley;
            kernel->set_config(cfg);
            kernel->assemble_and_boot(err);
        }
        focus_x = kernel->suggested_focus_x();
        focus_z = kernel->suggested_focus_z();
    }

    std::string build_state_json() const {
        double min_x = -120.0, min_z = -120.0, max_x = 120.0, max_z = 120.0;
        const bool has_bounds = kernel->query_world_bounds(min_x, min_z, max_x, max_z);
        std::string out;
        out.reserve(8192);
        out += "{\"booted\":"; json_bool(out, kernel->is_booted());
        out += ",\"valid\":"; json_bool(out, kernel->last_graph_valid());
        out += ",\"error\":"; json_str(out, kernel->last_error());
        out += ",\"base_mode\":"; json_str(out, world_base_mode_name(kernel->config().base_mode));
        out += ",\"seed\":" + std::to_string(kernel->config().seed);
        out += ",\"group_node\":" + std::to_string(kernel->config().group_node);
        out += ",\"recipe\":"; json_str(out, kernel->config().settlement_recipe);
        out += ",\"sim_time_s\":"; json_num(out, kernel->sim_time_s(), 2);
        out += ",\"calendar_day\":" + std::to_string(kernel->current_calendar_day());
        out += ",\"has_bounds\":"; json_bool(out, has_bounds);
        out += ",\"bounds\":{\"min_x\":"; json_num(out, min_x, 1);
        out += ",\"min_z\":"; json_num(out, min_z, 1);
        out += ",\"max_x\":"; json_num(out, max_x, 1);
        out += ",\"max_z\":"; json_num(out, max_z, 1);
        out += "}";
        out += ",\"anchor\":{\"x\":"; json_num(out, kernel->suggested_focus_x(), 2);
        out += ",\"z\":"; json_num(out, kernel->suggested_focus_z(), 2);
        out += "}";
        out += ",\"focus\":{\"enabled\":"; json_bool(out, focus_enabled);
        out += ",\"x\":"; json_num(out, focus_x, 2);
        out += ",\"z\":"; json_num(out, focus_z, 2);
        out += "}";
        out += ",\"dependency\":"; out += kernel->export_dependency_matrix_json();
        out += ",\"mermaid\":"; json_str(out, kernel->export_dependency_graph_mermaid());
        out += ",\"fold_summary\":"; out += kernel->fold_summary_json(10);
        out += "}";
        return out;
    }

    std::string build_basemap_json(double cx, double cz, double span, int res) const {
        double min_x = -120.0, min_z = -120.0, max_x = 120.0, max_z = 120.0;
        if (!kernel->query_world_bounds(min_x, min_z, max_x, max_z)) {
            min_x = -120.0; max_x = 120.0; min_z = -120.0; max_z = 120.0;
        }
        double bx0 = min_x, bx1 = max_x, bz0 = min_z, bz1 = max_z;
        if (span > 4.0) {
            const double half = 0.5 * span;
            bx0 = cx - half; bx1 = cx + half;
            bz0 = cz - half; bz1 = cz + half;
        }
        const int n = std::clamp(res, 24, 160);
        const auto *ts = kernel->terrain_service();
        const auto *ws = kernel->water_service();
        const auto *es = kernel->ecology_service();
        const auto *ss = kernel->settlement_service();

        double h_min = 1e18, h_max = -1e18;
        std::vector<uint8_t> land(static_cast<size_t>(n * n), 0);
        std::vector<float> elev(static_cast<size_t>(n * n), 0.0f);
        std::vector<float> wdepth(static_cast<size_t>(n * n), 0.0f);
        std::vector<uint8_t> lc(static_cast<size_t>(n * n), 0);

        for (int r = 0; r < n; ++r) {
            const double z = bz0 + (bz1 - bz0) * (r + 0.5) / n;
            for (int c = 0; c < n; ++c) {
                const double x = bx0 + (bx1 - bx0) * (c + 0.5) / n;
                const size_t k = static_cast<size_t>(r * n + c);
                if (ts) {
                    const auto s = ts->sample(x, z);
                    if (s.land && std::isfinite(s.effective_elevation_m)) {
                        land[k] = 1;
                        elev[k] = static_cast<float>(s.effective_elevation_m);
                        h_min = std::min(h_min, s.effective_elevation_m);
                        h_max = std::max(h_max, s.effective_elevation_m);
                    }
                }
                if (ws && ws->is_generated()) {
                    const auto w = ws->sample_water(x, z);
                    if (w.has_water) wdepth[k] = static_cast<float>(std::max(0.0, w.water_depth_m));
                }
                if (es && es->is_generated()) {
                    const auto e = es->sample_ecology(x, z);
                    if (e.valid) lc[k] = e.landcover_code;
                }
            }
        }
        if (h_min > h_max) { h_min = 0.0; h_max = 10.0; }

        std::string out;
        out.reserve(static_cast<size_t>(n * n * 10 + 1024));
        out += "{\"n\":" + std::to_string(n);
        out += ",\"min_x\":"; json_num(out, bx0, 2);
        out += ",\"min_z\":"; json_num(out, bz0, 2);
        out += ",\"max_x\":"; json_num(out, bx1, 2);
        out += ",\"max_z\":"; json_num(out, bz1, 2);
        out += ",\"h_min\":"; json_num(out, h_min, 2);
        out += ",\"h_max\":"; json_num(out, h_max, 2);

        out += ",\"land\":[";
        for (size_t i = 0; i < land.size(); ++i) {
            if (i > 0) out.push_back(',');
            out.push_back(land[i] ? '1' : '0');
        }
        out += "],\"elev\":[";
        for (size_t i = 0; i < elev.size(); ++i) {
            if (i > 0) out.push_back(',');
            if (land[i]) json_num(out, elev[i], 1);
            else out += "null";
        }
        out += "],\"water\":[";
        for (size_t i = 0; i < wdepth.size(); ++i) {
            if (i > 0) out.push_back(',');
            json_num(out, wdepth[i], 2);
        }
        out += "],\"lc\":[";
        for (size_t i = 0; i < lc.size(); ++i) {
            if (i > 0) out.push_back(',');
            out += std::to_string(static_cast<int>(lc[i]));
        }
        out += "],\"settlements\":[";
        if (ss) {
            bool first = true;
            for (const auto &kv : ss->grown_clusters()) {
                if (!first) out.push_back(',');
                first = false;
                out += "{\"id\":" + std::to_string(kv.first);
                out += ",\"x\":"; json_num(out, kv.second.hub_x, 2);
                out += ",\"z\":"; json_num(out, kv.second.hub_z, 2);
                out += ",\"compounds\":" + std::to_string(kv.second.compounds.size());
                out.push_back('}');
            }
        }
        out += "],\"rivers\":[";
        if (kernel->natural_terrain() && kernel->natural_terrain()->has_rivers()) {
            bool first_st = true;
            for (const auto &stem : kernel->natural_terrain()->get_rivers().get_stems()) {
                if (stem.v.size() < 2) continue;
                if (!first_st) out.push_back(',');
                first_st = false;
                out.push_back('[');
                const size_t step = std::max<size_t>(1, stem.v.size() / 40);
                bool first_pt = true;
                for (size_t i = 0; i < stem.v.size(); i += step) {
                    if (!first_pt) out.push_back(',');
                    first_pt = false;
                    out.push_back('[');
                    json_num(out, stem.v[i].x, 1);
                    out.push_back(',');
                    json_num(out, stem.v[i].z, 1);
                    out.push_back(']');
                }
                out.push_back(']');
            }
        }
        out += "]}";
        return out;
    }

    std::string handle_assemble(const std::string &body) {
        JsonVal root;
        if (!JsonParser(body).parse(root) || root.type != JsonVal::Object) {
            return "{\"ok\":false,\"error\":\"JSON 解析失败\"}";
        }
        WorldKernelConfig cfg = kernel->config();
        cfg.pack_dir = default_pack_dir;
        const std::string mode_str = root.get_str("base_mode");
        if (!mode_str.empty()) {
            parse_world_base_mode(mode_str, cfg.base_mode);
        }
        if (const JsonVal *mv = root.get("modules"); mv && mv->type == JsonVal::Object) {
            for (const auto &kv : mv->obj) {
                if (kv.second.type == JsonVal::Bool) {
                    cfg.modules.set_enabled(kv.first, kv.second.b);
                }
            }
        }
        if (const JsonVal *sv = root.get("seed"); sv && sv->type == JsonVal::Number) {
            cfg.seed = static_cast<uint64_t>(std::max<int64_t>(0, static_cast<int64_t>(sv->n)));
        }
        if (const JsonVal *gv = root.get("group_node"); gv && gv->type == JsonVal::Number) {
            cfg.group_node = static_cast<int64_t>(std::llround(gv->n));
        }
        const std::string rec = root.get_str("recipe");
        if (!rec.empty()) {
            cfg.settlement_recipe = rec;
        }
        kernel->set_config(cfg);
        std::string err;
        const bool ok = kernel->assemble_and_boot(err);
        focus_x = kernel->suggested_focus_x();
        focus_z = kernel->suggested_focus_z();
        std::string out = "{\"ok\":";
        json_bool(out, ok);
        out += ",\"error\":"; json_str(out, err);
        out += ",\"state\":"; out += build_state_json();
        out += "}";
        return out;
    }

    std::string handle_step(const std::string &body) {
        JsonVal root;
        if (!JsonParser(body).parse(root) || root.type != JsonVal::Object) {
            return "{\"ok\":false,\"error\":\"JSON 解析失败\"}";
        }
        const double dt_s = std::clamp(root.get_num("dt_s", 1.0), 0.0, 86400.0 * 30.0);
        if (const JsonVal *fv = root.get("focus"); fv && fv->type == JsonVal::Object) {
            focus_enabled = fv->get_bool("enabled", focus_enabled);
            focus_x = fv->get_num("x", focus_x);
            focus_z = fv->get_num("z", focus_z);
        }
        human::FocusWindows fw;
        if (focus_enabled) {
            human::FocusWindow w;
            w.viewer_id = 1;
            w.x = focus_x;
            w.z = focus_z;
            w.grounded = true;
            fw.push_back(w);
        }
        kernel->step_world(dt_s, fw);
        std::string out = "{\"ok\":true,\"sim_time_s\":";
        json_num(out, kernel->sim_time_s(), 2);
        out += ",\"calendar_day\":" + std::to_string(kernel->current_calendar_day());
        out += ",\"fold_summary\":"; out += kernel->fold_summary_json(10);
        out += ",\"events\":"; out += kernel->fold_events_json(0, 80);
        out += "}";
        return out;
    }
};

#ifdef _WIN32

std::map<std::string, std::string> parse_query_params(const std::string &qs) {
    std::map<std::string, std::string> out;
    size_t pos = 0;
    while (pos < qs.size()) {
        const size_t amp = qs.find('&', pos);
        const std::string pair = qs.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
        const size_t eq = pair.find('=');
        if (eq != std::string::npos) {
            out[pair.substr(0, eq)] = pair.substr(eq + 1);
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return out;
}

double q_double(const std::map<std::string, std::string> &q, const std::string &k, double def) {
    const auto it = q.find(k);
    if (it == q.end() || it->second.empty()) return def;
    char *end = nullptr;
    const double v = std::strtod(it->second.c_str(), &end);
    return (end != it->second.c_str() && std::isfinite(v)) ? v : def;
}

int q_int(const std::map<std::string, std::string> &q, const std::string &k, int def) {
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

void send_http(SOCKET s, int status, const char *reason, const char *content_type, const std::string &body) {
    std::ostringstream hdr;
    hdr << "HTTP/1.1 " << status << " " << reason << "\r\n"
        << "Content-Type: " << content_type << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Cache-Control: no-store\r\n"
        << "Connection: close\r\n\r\n";
    const std::string h = hdr.str();
    send_all(s, h.data(), h.size());
    if (!body.empty()) send_all(s, body.data(), body.size());
}

bool read_http(SOCKET s, std::string &method, std::string &target, std::string &body) {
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
    KernelLabSession session;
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
    // 安全红线：仅绑定回环地址 127.0.0.1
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

    std::printf("zhouzhu_world_kernel_lab listening on http://127.0.0.1:%d/ (mode=%s, booted=%d)\n",
                port, world_base_mode_name(session.kernel->config().base_mode), session.kernel->is_booted() ? 1 : 0);
    std::fflush(stdout);

    const std::string html_path = resolve_existing_path("tools/kernel-lab/index.html");

    while (!g_stop_requested.load()) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(listen_sock, &fds);
        timeval tv{};
        tv.tv_sec = 0;
        tv.tv_usec = 250000;
        if (::select(0, &fds, nullptr, nullptr, &tv) <= 0) continue;

        SOCKET client = ::accept(listen_sock, nullptr, nullptr);
        if (client == INVALID_SOCKET) continue;
        DWORD timeout_ms = 2000;
        ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeout_ms), sizeof(timeout_ms));

        std::string method, target, body;
        if (read_http(client, method, target, body)) {
            const size_t qpos = target.find('?');
            const std::string path = (qpos == std::string::npos) ? target : target.substr(0, qpos);
            const auto q = (qpos == std::string::npos) ? std::map<std::string, std::string>{}
                                                       : parse_query_params(target.substr(qpos + 1));

            if (method == "GET" && (path == "/" || path == "/index.html")) {
                const std::string html = read_file_bytes(html_path);
                if (html.empty()) {
                    send_http(client, 404, "Not Found", "text/plain; charset=utf-8",
                              "tools/kernel-lab/index.html 未找到");
                } else {
                    send_http(client, 200, "OK", "text/html; charset=utf-8", html);
                }
            } else if (method == "GET" && path == "/favicon.ico") {
                send_http(client, 204, "No Content", "text/plain", "");
            } else if (method == "GET" && path == "/api/state") {
                send_http(client, 200, "OK", "application/json; charset=utf-8", session.build_state_json());
            } else if (method == "GET" && path == "/api/dependency") {
                std::string out = "{\"dependency\":";
                out += session.kernel->export_dependency_matrix_json();
                out += ",\"mermaid\":";
                json_str(out, session.kernel->export_dependency_graph_mermaid());
                out += "}";
                send_http(client, 200, "OK", "application/json; charset=utf-8", out);
            } else if (method == "GET" && path == "/api/basemap") {
                const double cx = q_double(q, "cx", session.kernel->suggested_focus_x());
                const double cz = q_double(q, "cz", session.kernel->suggested_focus_z());
                const double span = q_double(q, "span", 0.0);
                const int n = q_int(q, "res", 96);
                send_http(client, 200, "OK", "application/json; charset=utf-8",
                          session.build_basemap_json(cx, cz, span, n));
            } else if (method == "POST" && path == "/api/assemble") {
                send_http(client, 200, "OK", "application/json; charset=utf-8", session.handle_assemble(body));
            } else if (method == "GET" && path == "/api/inspect") {
                const double x = q_double(q, "x", session.kernel->suggested_focus_x());
                const double z = q_double(q, "z", session.kernel->suggested_focus_z());
                send_http(client, 200, "OK", "application/json; charset=utf-8",
                          session.kernel->inspect_point_json(x, z));
            } else if (method == "GET" && path == "/api/profile") {
                const double ax = session.kernel->suggested_focus_x();
                const double az = session.kernel->suggested_focus_z();
                const double x0 = q_double(q, "x0", ax - 24.0);
                const double z0 = q_double(q, "z0", az);
                const double x1 = q_double(q, "x1", ax + 24.0);
                const double z1 = q_double(q, "z1", az);
                const int samples = q_int(q, "samples", 160);
                send_http(client, 200, "OK", "application/json; charset=utf-8",
                          session.kernel->combined_profile_json(x0, z0, x1, z1, samples));
            } else if (method == "POST" && path == "/api/step") {
                send_http(client, 200, "OK", "application/json; charset=utf-8", session.handle_step(body));
            } else if (method == "GET" && path == "/api/fold") {
                const uint64_t since_seq = static_cast<uint64_t>(std::max(0, q_int(q, "since_seq", 0)));
                std::string out = "{\"summary\":";
                out += session.kernel->fold_summary_json(10);
                out += ",\"events\":";
                out += session.kernel->fold_events_json(since_seq, 128);
                out += "}";
                send_http(client, 200, "OK", "application/json; charset=utf-8", out);
            } else if (method == "POST" && path == "/api/fold/thrash") {
                const size_t alert_cnt = session.kernel->simulate_boundary_thrash(8);
                std::string out = "{\"ok\":true,\"alert_count\":" + std::to_string(alert_cnt);
                out += ",\"summary\":"; out += session.kernel->fold_summary_json(10);
                out += ",\"events\":"; out += session.kernel->fold_events_json(0, 128);
                out += "}";
                send_http(client, 200, "OK", "application/json; charset=utf-8", out);
            } else if (method == "POST" && path == "/api/fold/clear") {
                session.kernel->clear_fold_events();
                std::string out = "{\"ok\":true,\"summary\":";
                out += session.kernel->fold_summary_json(10);
                out += ",\"events\":";
                out += session.kernel->fold_events_json(0, 64);
                out += "}";
                send_http(client, 200, "OK", "application/json; charset=utf-8", out);
            } else if (method == "POST" && path == "/api/shadow_parity") {
                double dur = 2000.0;
                bool rain = true;
                JsonVal root;
                if (JsonParser(body).parse(root) && root.type == JsonVal::Object) {
                    dur = root.get_num("duration_s", 2000.0);
                    rain = root.get_bool("is_raining", true);
                }
                send_http(client, 200, "OK", "application/json; charset=utf-8",
                          session.kernel->shadow_parity_json(dur, rain));
            } else {
                send_http(client, 404, "Not Found", "application/json; charset=utf-8",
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
    SetErrorMode(0x0001 | 0x0002);
    SetConsoleOutputCP(CP_UTF8);
#endif

    bool mode_audit = false;
    bool mode_serve = false;
    int port = 4190;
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
                        "  zhouzhu_world_kernel_lab --audit [--pack <group_dir>]\n"
                        "  zhouzhu_world_kernel_lab --serve [--port 4190] [--pack <group_dir>]\n");
            return 0;
        }
    }

    if (mode_audit) return run_cli_audit(pack_dir);
    if (mode_serve) {
#ifdef _WIN32
        return run_http_server(port, pack_dir);
#else
        std::fprintf(stderr, "当前平台未实现 Winsock HTTP 服务\n");
        return 1;
#endif
    }
    return run_cli_audit(pack_dir);
}
