#include "world_data/world_identity.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <random>
#include <sstream>

namespace fs = std::filesystem;

namespace zhouzhu::world_data {

namespace {

std::string canonical_spec_json_str(const NaturalBaselineSpec &s) {
    JsonValue j = s.to_json();
    return dump_json(j, false);
}

bool same_exact_double(double a, double b) noexcept {
    return double_to_bits(a) == double_to_bits(b);
}

bool read_small_text(const fs::path &p_path, std::string &r_text) {
    std::ifstream ifs(p_path, std::ios::binary);
    if (!ifs) return false;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    r_text = oss.str();
    return true;
}

} // namespace

JsonValue NaturalBaselineSpec::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["seed"] = JsonValue::make_string(u64_to_hex(seed));
    j["seed_dec"] = JsonValue::make_string(std::to_string(seed));
    j["generator_version"] = JsonValue::make_string(generator_version);
    j["layout_revision"] = JsonValue::make_int(layout_revision);
    j["config_sha1"] = JsonValue::make_string(config_sha1);
    j["island_sha1"] = JsonValue::make_string(island_sha1);
    j["planet_digest"] = JsonValue::make_string(planet_digest);
    j["natural_format"] = JsonValue::make_string(natural_format);
    j["calendar_id"] = JsonValue::make_string(calendar_id);
    j["day_duration_us"] = JsonValue::make_int(day_duration_us);
    j["origin_epoch_us"] = JsonValue::make_int(origin_epoch_us);
    j["grid_origin_x_bits"] = JsonValue::make_string(u64_to_hex(double_to_bits(grid_origin_x)));
    j["grid_origin_z_bits"] = JsonValue::make_string(u64_to_hex(double_to_bits(grid_origin_z)));
    j["grid_step_m_bits"] = JsonValue::make_string(u64_to_hex(double_to_bits(grid_step_m)));
    j["grid_origin_x"] = JsonValue::make_double(grid_origin_x);
    j["grid_origin_z"] = JsonValue::make_double(grid_origin_z);
    j["grid_step_m"] = JsonValue::make_double(grid_step_m);
    return j;
}

bool NaturalBaselineSpec::from_json(const JsonValue &p_json, NaturalBaselineSpec &r_out, std::string &r_error) {
    if (!p_json.is_object()) {
        r_error = "NaturalBaselineSpec 必须是 JSON 对象";
        return false;
    }
    NaturalBaselineSpec s;
    if (!p_json.get_u64("seed", s.seed)) {
        r_error = "NaturalBaselineSpec 缺少合法 seed";
        return false;
    }
    if (!p_json.get_string("generator_version", s.generator_version) || s.generator_version.empty()) {
        r_error = "NaturalBaselineSpec 缺少合法 generator_version";
        return false;
    }
    if (!p_json.get_i32("layout_revision", s.layout_revision)) {
        r_error = "NaturalBaselineSpec 缺少合法 layout_revision";
        return false;
    }
    p_json.get_string("config_sha1", s.config_sha1);
    p_json.get_string("island_sha1", s.island_sha1);
    p_json.get_string("planet_digest", s.planet_digest);
    p_json.get_string("natural_format", s.natural_format);
    p_json.get_string("calendar_id", s.calendar_id);
    if (!p_json.get_i64("day_duration_us", s.day_duration_us) || s.day_duration_us <= 0) {
        r_error = "NaturalBaselineSpec day_duration_us 必须为正整数";
        return false;
    }
    p_json.get_i64("origin_epoch_us", s.origin_epoch_us);

    auto read_precise = [&](const char *bits_key, const char *num_key, double &target) -> bool {
        std::string hx;
        if (p_json.get_string(bits_key, hx)) {
            uint64_t bits = 0;
            if (!hex_to_u64(hx, bits)) {
                r_error = std::string("NaturalBaselineSpec 位模式字段损坏: ") + bits_key;
                return false;
            }
            target = bits_to_double(bits);
            return std::isfinite(target);
        }
        return p_json.get_double(num_key, target);
    };
    if (!read_precise("grid_origin_x_bits", "grid_origin_x", s.grid_origin_x) ||
            !read_precise("grid_origin_z_bits", "grid_origin_z", s.grid_origin_z) ||
            !read_precise("grid_step_m_bits", "grid_step_m", s.grid_step_m) || s.grid_step_m <= 0.0) {
        if (r_error.empty()) r_error = "NaturalBaselineSpec 网格原点或步长无效";
        return false;
    }
    r_out = std::move(s);
    return true;
}

GenesisId GenesisId::from_spec(const NaturalBaselineSpec &p_spec) {
    GenesisId g;
    g.spec = p_spec;
    g.fingerprint = "gen_" + sha256_hex(canonical_spec_json_str(p_spec));
    return g;
}

bool GenesisId::compatible_with(const NaturalBaselineSpec &p_candidate, std::string &r_reason) const {
    if (spec.seed != p_candidate.seed) {
        r_reason = "种子不匹配：世界=" + std::to_string(spec.seed) + "，候选=" + std::to_string(p_candidate.seed);
        return false;
    }
    if (spec.generator_version != p_candidate.generator_version) {
        r_reason = "生成器版本不匹配：世界=" + spec.generator_version + "，候选=" + p_candidate.generator_version;
        return false;
    }
    if (spec.layout_revision != p_candidate.layout_revision) {
        r_reason = "布局版本不匹配：世界=" + std::to_string(spec.layout_revision) + "，候选=" + std::to_string(p_candidate.layout_revision);
        return false;
    }
    if (spec.config_sha1 != p_candidate.config_sha1) {
        r_reason = "全量配置摘要(config_sha1)不匹配";
        return false;
    }
    if (spec.island_sha1 != p_candidate.island_sha1) {
        r_reason = "岛群配置摘要(island_sha1)不匹配";
        return false;
    }
    if (spec.planet_digest != p_candidate.planet_digest) {
        r_reason = "行星包摘要(planet_digest)不匹配";
        return false;
    }
    if (spec.natural_format != p_candidate.natural_format) {
        r_reason = "天然数据格式不匹配：世界=" + spec.natural_format + "，候选=" + p_candidate.natural_format;
        return false;
    }
    if (spec.calendar_id != p_candidate.calendar_id || spec.day_duration_us != p_candidate.day_duration_us ||
            spec.origin_epoch_us != p_candidate.origin_epoch_us) {
        r_reason = "历法或开局时刻契约不匹配";
        return false;
    }
    if (!same_exact_double(spec.grid_origin_x, p_candidate.grid_origin_x) ||
            !same_exact_double(spec.grid_origin_z, p_candidate.grid_origin_z) ||
            !same_exact_double(spec.grid_step_m, p_candidate.grid_step_m)) {
        r_reason = "网格原点或步长不匹配，拒绝将已有改地/实体套用到错误坐标系";
        return false;
    }
    r_reason.clear();
    return true;
}

JsonValue GenesisId::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["fingerprint"] = JsonValue::make_string(fingerprint);
    j["spec"] = spec.to_json();
    return j;
}

bool GenesisId::from_json(const JsonValue &p_json, GenesisId &r_out, std::string &r_error) {
    if (!p_json.is_object()) {
        r_error = "GenesisId 必须是 JSON 对象";
        return false;
    }
    std::string declared_fp;
    if (!p_json.get_string("fingerprint", declared_fp) || declared_fp.empty()) {
        r_error = "GenesisId 缺少 fingerprint";
        return false;
    }
    const JsonValue *spec_j = p_json.find("spec");
    if (!spec_j) {
        r_error = "GenesisId 缺少 spec";
        return false;
    }
    NaturalBaselineSpec spec;
    if (!NaturalBaselineSpec::from_json(*spec_j, spec, r_error)) {
        return false;
    }
    GenesisId recomputed = GenesisId::from_spec(spec);
    if (recomputed.fingerprint != declared_fp) {
        r_error = "GenesisId 指纹校验失败：声明=" + declared_fp + "，重算=" + recomputed.fingerprint;
        return false;
    }
    r_out = std::move(recomputed);
    return true;
}

JsonValue WorldId::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["id"] = JsonValue::make_string(id);
    j["display_name"] = JsonValue::make_string(display_name);
    j["runtime_rules_version"] = JsonValue::make_string(runtime_rules_version);
    j["is_experiment"] = JsonValue::make_bool(is_experiment);
    j["parent_world_id"] = JsonValue::make_string(parent_world_id);
    j["parent_revision"] = JsonValue::make_int(static_cast<int64_t>(parent_revision));
    return j;
}

bool WorldId::from_json(const JsonValue &p_json, WorldId &r_out, std::string &r_error) {
    if (!p_json.is_object()) {
        r_error = "WorldId 必须是 JSON 对象";
        return false;
    }
    WorldId w;
    if (!p_json.get_string("id", w.id) || w.id.empty()) {
        r_error = "WorldId 缺少 id";
        return false;
    }
    p_json.get_string("display_name", w.display_name);
    p_json.get_string("runtime_rules_version", w.runtime_rules_version);
    p_json.get_bool("is_experiment", w.is_experiment);
    p_json.get_string("parent_world_id", w.parent_world_id);
    int64_t pr = 0;
    if (p_json.get_i64("parent_revision", pr) && pr >= 0) {
        w.parent_revision = static_cast<uint64_t>(pr);
    }
    r_out = std::move(w);
    return true;
}

JsonValue WorldManifest::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["schema_version"] = JsonValue::make_int(schema_version);
    j["genesis"] = genesis.to_json();
    j["world"] = world.to_json();
    JsonValue missing = JsonValue::make_array();
    for (const auto &m : missing_fields) {
        missing.array_val.push_back(JsonValue::make_string(m));
    }
    j["missing_fields"] = std::move(missing);
    return j;
}

bool WorldManifest::from_json(const JsonValue &p_json, WorldManifest &r_out, std::string &r_error) {
    if (!p_json.is_object()) {
        r_error = "manifest.json 必须是 JSON 对象";
        return false;
    }
    WorldManifest m;
    if (!p_json.get_u32("schema_version", m.schema_version) || m.schema_version != 1u) {
        r_error = "不支持的 manifest schema_version";
        return false;
    }
    const JsonValue *gj = p_json.find("genesis");
    const JsonValue *wj = p_json.find("world");
    if (!gj || !wj) {
        r_error = "manifest 缺少 genesis 或 world 字段";
        return false;
    }
    if (!GenesisId::from_json(*gj, m.genesis, r_error)) return false;
    if (!WorldId::from_json(*wj, m.world, r_error)) return false;
    if (const JsonValue *mf = p_json.find("missing_fields"); mf && mf->is_array()) {
        for (const auto &e : mf->array_val) {
            if (e.is_string()) m.missing_fields.push_back(e.string_val);
        }
    }
    r_out = std::move(m);
    return true;
}

std::string generate_world_instance_id(const std::string &p_salt) {
    static std::atomic<uint64_t> counter{ 1 };
    const auto now_ns = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    std::random_device rd;
    const uint64_t r1 = (uint64_t(rd()) << 32) ^ uint64_t(rd());
    const uint64_t seq = counter.fetch_add(1, std::memory_order_relaxed);
    std::ostringstream oss;
    oss << now_ns << "|" << r1 << "|" << seq << "|" << p_salt;
    return "w_" + sha256_hex(oss.str()).substr(0, 24);
}

bool inspect_planet_package_baseline(const fs::path &p_planet_dir,
        NaturalBaselineSpec &r_spec, std::string &r_error) {
    std::error_code ec;
    if (!fs::exists(p_planet_dir, ec) || !fs::is_directory(p_planet_dir, ec)) {
        r_error = "行星包目录不存在或不是目录: " + p_planet_dir.u8string();
        return false;
    }

    NaturalBaselineSpec spec;
    spec.natural_format = "planet_pack_v1";
    spec.generator_version = "unknown";

    // 按固定清单只读计算摘要，绝不修改任何文件
    const std::vector<std::string> candidate_files = {
        "config.tsv",
        "planet.bin",
        "world.json",
        "lods.bin",
        "weather.bin",
    };

    std::string combined;
    size_t found_count = 0;
    for (const auto &rel : candidate_files) {
        const fs::path fp = p_planet_dir / rel;
        if (!fs::exists(fp, ec) || !fs::is_regular_file(fp, ec)) continue;
        std::string fhex;
        if (!sha256_file(fp, fhex, r_error)) {
            return false;
        }
        const uint64_t sz = fs::file_size(fp, ec);
        combined += rel + ":" + std::to_string(sz) + ":" + fhex + "\n";
        ++found_count;
        if (rel == "config.tsv") {
            spec.config_sha1 = fhex; // 使用内容确定性摘要标识配置版本
        }
    }
    if (found_count == 0) {
        r_error = "行星包目录未发现任何可识别基线文件(config.tsv/planet.bin/world.json): " + p_planet_dir.u8string();
        return false;
    }

    // 读取可选 world.json 或从目录名提取种子提示（仅作元数据，摘要始终基于真实字节）
    std::string world_json_text;
    if (read_small_text(p_planet_dir / "world.json", world_json_text)) {
        JsonValue wj;
        std::string jerr;
        if (parse_json(world_json_text, wj, jerr) && wj.is_object()) {
            wj.get_u64("seed", spec.seed);
            if (const JsonValue *src = wj.find("source"); src && src->is_object()) {
                src->get_string("commit", spec.generator_version);
            }
        }
    }
    if (spec.seed == 0) {
        const std::string name = p_planet_dir.filename().u8string();
        if (name.rfind("seed", 0) == 0 && name.size() > 4) {
            try {
                spec.seed = std::stoull(name.substr(4));
            } catch (...) {
                spec.seed = 0;
            }
        }
    }
    // 检查 config.tsv 中的 natural.version
    std::string cfg_text;
    if (read_small_text(p_planet_dir / "config.tsv", cfg_text)) {
        if (cfg_text.find("natural.version\t2") != std::string::npos ||
                cfg_text.find("natural.version = 2") != std::string::npos) {
            spec.natural_format = "natural_v2";
            spec.layout_revision = 3;
        } else {
            spec.natural_format = "legacy_seed_pack";
            spec.layout_revision = 1;
        }
    }

    spec.planet_digest = sha256_hex(combined);
    r_spec = std::move(spec);
    return true;
}

} // namespace zhouzhu::world_data
