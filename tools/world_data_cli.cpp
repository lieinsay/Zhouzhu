// 州渚世界数据管理独立命令行入口（纯 C++17，仅链接 zhouzhu_world_data）。
// 正常/业务结果输出单行 JSON 到 stdout，诊断信息输出 stderr。
// 退出码：0=成功，1=运行/业务/IO 错误，2=参数错误。

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include "world_data/crypto_json.h"
#include "world_data/legacy_importer.h"
#include "world_data/world_data_service.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;
using namespace zhouzhu::world_data;

namespace {

void emit_json(const JsonValue &j) {
    std::cout << dump_json(j, false) << "\n";
}

void emit_error(const std::string &msg, int code) {
    JsonValue j = JsonValue::make_object();
    j["ok"] = JsonValue::make_bool(false);
    j["error"] = JsonValue::make_string(msg);
    j["exit_code"] = JsonValue::make_int(code);
    std::cerr << msg << "\n";
    emit_json(j);
}

std::map<std::string, std::string> parse_flags(int argc, char **argv, int start, std::string &r_err) {
    std::map<std::string, std::string> flags;
    for (int i = start; i < argc; ++i) {
        std::string key = argv[i];
        if (key.rfind("--", 0) != 0 || key.size() <= 2) {
            r_err = "非法参数: " + key;
            return {};
        }
        if (i + 1 >= argc) {
            r_err = "参数缺少取值: " + key;
            return {};
        }
        flags[key.substr(2)] = argv[++i];
    }
    return flags;
}

bool need_flag(const std::map<std::string, std::string> &flags, const std::string &k, std::string &out, std::string &err) {
    auto it = flags.find(k);
    if (it == flags.end() || it->second.empty()) {
        err = "缺少必填参数 --" + k;
        return false;
    }
    out = it->second;
    return true;
}

std::string opt_flag(const std::map<std::string, std::string> &flags, const std::string &k, const std::string &fallback = "") {
    auto it = flags.find(k);
    return it == flags.end() ? fallback : it->second;
}

IslandKey parse_island_obj(const JsonValue &j, const char *key, IslandKey fallback) {
    const JsonValue *v = j.find(key);
    if (!v || !v->is_object()) return fallback;
    IslandKey out = fallback;
    std::string err;
    IslandKey::from_json(*v, out, err);
    return out;
}

int cmd_create(const std::map<std::string, std::string> &flags) {
    std::string dir, name, err;
    if (!need_flag(flags, "dir", dir, err) || !need_flag(flags, "name", name, err)) {
        emit_error(err, 2);
        return 2;
    }
    NaturalBaselineSpec spec;
    const std::string seed_str = opt_flag(flags, "seed", "42");
    try {
        spec.seed = std::stoull(seed_str);
    } catch (...) {
        emit_error("非法 seed: " + seed_str, 2);
        return 2;
    }
    spec.generator_version = opt_flag(flags, "gen-ver", "absorbed-modular");
    try {
        spec.layout_revision = std::stoi(opt_flag(flags, "layout-rev", "3"));
    } catch (...) {
        emit_error("非法 layout-rev", 2);
        return 2;
    }
    spec.config_sha1 = opt_flag(flags, "config-sha1", "");
    spec.island_sha1 = opt_flag(flags, "island-sha1", "");
    spec.planet_digest = opt_flag(flags, "planet-digest", sha256_hex("seed:" + seed_str + "|ver:" + spec.generator_version));
    spec.natural_format = opt_flag(flags, "format", "zib1_v5");

    WorldManifest m;
    m.schema_version = 1;
    m.genesis = GenesisId::from_spec(spec);
    m.world.id = generate_world_instance_id(name);
    m.world.display_name = name;
    m.world.runtime_rules_version = "world_data_v1";

    std::unique_ptr<WorldDataService> svc;
    if (!WorldDataService::create_world(fs::u8path(dir), m, svc, err)) {
        emit_error(err, 1);
        return 1;
    }
    JsonValue out = svc->inspect_json(true);
    out["ok"] = JsonValue::make_bool(true);
    emit_json(out);
    return 0;
}

int cmd_inspect(const std::map<std::string, std::string> &flags) {
    std::string dir, err;
    if (!need_flag(flags, "dir", dir, err)) {
        emit_error(err, 2);
        return 2;
    }
    std::unique_ptr<WorldDataService> svc;
    OpenRecoveryReport rec;
    if (!WorldDataService::open_world(fs::u8path(dir), svc, rec, err)) {
        emit_error(err, 1);
        return 1;
    }
    JsonValue out = svc->inspect_json(true);
    out["ok"] = JsonValue::make_bool(true);
    out["recovery"] = rec.to_json();
    emit_json(out);
    return 0;
}

int cmd_history(const std::map<std::string, std::string> &flags) {
    std::string dir, err;
    if (!need_flag(flags, "dir", dir, err)) {
        emit_error(err, 2);
        return 2;
    }
    std::unique_ptr<WorldDataService> svc;
    OpenRecoveryReport rec;
    if (!WorldDataService::open_world(fs::u8path(dir), svc, rec, err)) {
        emit_error(err, 1);
        return 1;
    }
    std::vector<CommitSummary> commits;
    if (!svc->list_commits(commits, err)) {
        emit_error(err, 1);
        return 1;
    }
    JsonValue out = JsonValue::make_object();
    out["ok"] = JsonValue::make_bool(true);
    out["current_revision"] = JsonValue::make_int(static_cast<int64_t>(svc->current_revision()));
    JsonValue arr = JsonValue::make_array();
    for (const auto &c : commits) arr.array_val.push_back(c.to_json());
    out["commits"] = std::move(arr);
    out["recovery"] = rec.to_json();
    emit_json(out);
    return 0;
}

int cmd_op(const std::map<std::string, std::string> &flags) {
    std::string dir, kind, err;
    if (!need_flag(flags, "dir", dir, err) || !need_flag(flags, "kind", kind, err)) {
        emit_error(err, 2);
        return 2;
    }
    JsonValue params = JsonValue::make_object();
    const std::string json_arg = opt_flag(flags, "json", "{}");
    if (!parse_json(json_arg, params, err) || !params.is_object()) {
        emit_error("参数 --json 无效: " + err, 2);
        return 2;
    }

    std::unique_ptr<WorldDataService> svc;
    OpenRecoveryReport rec;
    if (!WorldDataService::open_world(fs::u8path(dir), svc, rec, err)) {
        emit_error(err, 1);
        return 1;
    }

    WorldTransaction tx;
    params.get_string("note", tx.note);
    if (tx.note.empty()) tx.note = "op:" + kind;

    if (kind == "set_stock") {
        IslandKey island = parse_island_obj(params, "island", IslandKey{ 6068, 0 });
        std::string item = "millet";
        int64_t delta = 0;
        params.get_string("item_id", item);
        if (!params.get_i64("delta", delta)) {
            emit_error("set_stock 需要整数 delta", 2);
            return 2;
        }
        tx.island_stock_deltas.push_back({ island, item, delta });
    } else if (kind == "add_forward_rule") {
        ForwardingRule rule;
        if (!params.get_string("rule_id", rule.rule_id) || rule.rule_id.empty()) {
            rule.rule_id = "rule_" + std::to_string(svc->state().forwarding_rules.size() + 1);
        }
        rule.hub = parse_island_obj(params, "hub", IslandKey{ 6068, 1 });
        rule.next_dest = parse_island_obj(params, "next_dest", IslandKey{ 6068, 2 });
        if (!params.get_string("item_id", rule.item_id) || rule.item_id.empty()) rule.item_id = "millet";
        params.get_i64("keep_amount", rule.keep_amount);
        int64_t leg_s = 86400;
        params.get_i64("leg_seconds", leg_s);
        if (leg_s < 0) {
            emit_error("leg_seconds 不能为负", 2);
            return 2;
        }
        rule.leg_duration_us = leg_s * kUsPerSecond;
        tx.add_forwarding_rules.push_back(std::move(rule));
    } else if (kind == "ship_cargo") {
        WorldTransaction::ShipCargoOp sc;
        sc.origin = parse_island_obj(params, "origin", IslandKey{ 6068, 0 });
        sc.dest = parse_island_obj(params, "dest", IslandKey{ 6068, 1 });
        if (!params.get_string("item_id", sc.item_id) || sc.item_id.empty()) sc.item_id = "millet";
        if (!params.get_i64("amount", sc.amount) || sc.amount <= 0) {
            emit_error("ship_cargo 需要正整数 amount", 2);
            return 2;
        }
        int64_t leg_s = 86400;
        params.get_i64("leg_seconds", leg_s);
        sc.leg_duration_us = leg_s * kUsPerSecond;
        tx.ship_cargos.push_back(std::move(sc));
    } else if (kind == "mine_and_store") {
        // 原子演示：扣减矿点岛库存，并向指定容器/玩家实体入库
        IslandKey island = parse_island_obj(params, "island", IslandKey{ 6068, 0 });
        std::string item = "iron_ore";
        int64_t amount = 5;
        params.get_string("item_id", item);
        params.get_i64("amount", amount);
        if (amount <= 0) {
            emit_error("mine_and_store 需要正整数 amount", 2);
            return 2;
        }
        uint64_t chest_id = 0;
        params.get_u64("entity_id", chest_id);
        tx.island_stock_deltas.push_back({ island, item, -amount });
        if (chest_id == 0) {
            EntityRecord chest;
            chest.kind = "chest";
            chest.location = SpatialAddress{ island.group_node, island.island_id, 12.0, 4.5, -8.0 };
            chest.stocks[item] = amount;
            chest.payload = "miner_chest";
            tx.create_entities.push_back(std::move(chest));
        } else {
            tx.entity_stock_deltas.push_back({ chest_id, item, amount });
        }
    } else if (kind == "move_entity") {
        WorldTransaction::MoveEntityOp mv;
        if (!params.get_u64("entity_id", mv.entity_id) || mv.entity_id == 0) {
            emit_error("move_entity 需要 entity_id", 2);
            return 2;
        }
        const IslandKey target = parse_island_obj(params, "island", IslandKey{ 6068, 1 });
        mv.new_location.group_node = target.group_node;
        mv.new_location.island_id = target.island_id;
        params.get_double("x", mv.new_location.x);
        params.get_double("y", mv.new_location.y);
        params.get_double("z", mv.new_location.z);
        uint64_t holder = 0;
        if (params.get_u64("holder_entity_id", holder)) {
            mv.update_holder = true;
            mv.new_holder_entity_id = holder;
        }
        tx.move_entities.push_back(std::move(mv));
    } else if (kind == "mark_visited") {
        RegionClockState reg;
        reg.key = parse_island_obj(params, "island", IslandKey{ 6068, 1 });
        reg.natural_detail_generated = true;
        reg.scene_loaded = true;
        params.get_bool("natural_detail_generated", reg.natural_detail_generated);
        params.get_bool("scene_loaded", reg.scene_loaded);
        reg.settled_at_us = svc->state().world_time_us;
        reg.valid_until_us = svc->state().world_time_us;
        tx.upsert_regions.push_back(reg);
    } else if (kind == "write_partition") {
        std::string pkey, payload;
        if (!params.get_string("key", pkey) || pkey.empty() || !params.get_string("payload", payload)) {
            emit_error("write_partition 需要 key 和 payload 字符串", 2);
            return 2;
        }
        tx.put_partitions[pkey] = std::move(payload);
    } else {
        emit_error("不支持的操作类型: " + kind, 2);
        return 2;
    }

    uint64_t new_rev = 0;
    if (!svc->commit_transaction(tx, new_rev, err)) {
        emit_error(err, 1);
        return 1;
    }
    JsonValue out = svc->inspect_json(true);
    out["ok"] = JsonValue::make_bool(true);
    out["committed_revision"] = JsonValue::make_int(static_cast<int64_t>(new_rev));
    emit_json(out);
    return 0;
}

int cmd_advance(const std::map<std::string, std::string> &flags) {
    std::string dir, err;
    if (!need_flag(flags, "dir", dir, err)) {
        emit_error(err, 2);
        return 2;
    }
    int64_t delta_us = 0;
    if (flags.count("days")) {
        try {
            delta_us = static_cast<int64_t>(std::llround(std::stod(flags.at("days")) * double(kUsPerDay)));
        } catch (...) {
            emit_error("非法 --days 参数", 2);
            return 2;
        }
    } else if (flags.count("seconds")) {
        try {
            delta_us = static_cast<int64_t>(std::llround(std::stod(flags.at("seconds")) * double(kUsPerSecond)));
        } catch (...) {
            emit_error("非法 --seconds 参数", 2);
            return 2;
        }
    } else {
        emit_error("需要指定 --seconds 或 --days", 2);
        return 2;
    }
    if (delta_us < 0) {
        emit_error("推进时长不能为负", 2);
        return 2;
    }

    std::unique_ptr<WorldDataService> svc;
    OpenRecoveryReport rec;
    if (!WorldDataService::open_world(fs::u8path(dir), svc, rec, err)) {
        emit_error(err, 1);
        return 1;
    }
    AdvanceStats stats;
    if (!svc->advance_time_to(svc->state().world_time_us + delta_us, stats, err, true)) {
        emit_error(err, 1);
        return 1;
    }
    JsonValue out = svc->inspect_json(true);
    out["ok"] = JsonValue::make_bool(true);
    out["advance"] = stats.to_json();
    emit_json(out);
    return 0;
}

int cmd_fork(const std::map<std::string, std::string> &flags) {
    std::string src, dst, err;
    if (!need_flag(flags, "src", src, err) || !need_flag(flags, "dst", dst, err)) {
        emit_error(err, 2);
        return 2;
    }
    uint64_t rev = 0;
    if (flags.count("rev")) {
        try {
            rev = std::stoull(flags.at("rev"));
        } catch (...) {
            emit_error("非法 --rev 参数", 2);
            return 2;
        }
    }
    const std::string name = opt_flag(flags, "name", "");

    std::unique_ptr<WorldDataService> src_svc;
    OpenRecoveryReport rec;
    if (!WorldDataService::open_world(fs::u8path(src), src_svc, rec, err)) {
        emit_error(err, 1);
        return 1;
    }
    std::unique_ptr<WorldDataService> forked;
    if (!src_svc->fork_experiment(fs::u8path(dst), rev, name, forked, err)) {
        emit_error(err, 1);
        return 1;
    }
    JsonValue out = forked->inspect_json(true);
    out["ok"] = JsonValue::make_bool(true);
    emit_json(out);
    return 0;
}

int cmd_inspect_planet(const std::map<std::string, std::string> &flags) {
    std::string pdir, err;
    if (!need_flag(flags, "planet-dir", pdir, err)) {
        emit_error(err, 2);
        return 2;
    }
    NaturalBaselineSpec spec;
    if (!inspect_planet_package_baseline(fs::u8path(pdir), spec, err)) {
        emit_error(err, 1);
        return 1;
    }
    GenesisId gid = GenesisId::from_spec(spec);
    JsonValue out = JsonValue::make_object();
    out["ok"] = JsonValue::make_bool(true);
    out["planet_dir"] = JsonValue::make_string(pdir);
    out["genesis"] = gid.to_json();
    emit_json(out);
    return 0;
}

int cmd_verify_source(const std::map<std::string, std::string> &flags) {
    std::string dir, pdir, err;
    if (!need_flag(flags, "dir", dir, err) || !need_flag(flags, "planet-dir", pdir, err)) {
        emit_error(err, 2);
        return 2;
    }
    std::unique_ptr<WorldDataService> svc;
    OpenRecoveryReport rec;
    if (!WorldDataService::open_world(fs::u8path(dir), svc, rec, err)) {
        emit_error(err, 1);
        return 1;
    }
    NaturalBaselineSpec candidate;
    if (!inspect_planet_package_baseline(fs::u8path(pdir), candidate, err)) {
        emit_error(err, 1);
        return 1;
    }
    std::string reason;
    const bool ok = svc->verify_natural_source(candidate, reason);
    JsonValue out = JsonValue::make_object();
    out["ok"] = JsonValue::make_bool(true);
    out["compatible"] = JsonValue::make_bool(ok);
    out["reason"] = JsonValue::make_string(reason);
    out["world_genesis"] = JsonValue::make_string(svc->manifest().genesis.fingerprint);
    out["candidate_genesis"] = JsonValue::make_string(GenesisId::from_spec(candidate).fingerprint);
    emit_json(out);
    return ok ? 0 : 1;
}

int cmd_migrate_legacy(const std::map<std::string, std::string> &flags) {
    std::string src, dst, err;
    if (!need_flag(flags, "src", src, err) || !need_flag(flags, "dst", dst, err)) {
        emit_error(err, 2);
        return 2;
    }
    LegacyMigrationReport report;
    if (!import_legacy_world_copy(fs::u8path(src), fs::u8path(dst), report, err)) {
        emit_error(err, 1);
        return 1;
    }
    JsonValue out = report.to_json();
    out["ok"] = JsonValue::make_bool(true);
    emit_json(out);
    return 0;
}

int cmd_check_equivalence(const std::map<std::string, std::string> &flags) {
    std::string wdir, err;
    if (!need_flag(flags, "work-dir", wdir, err)) {
        emit_error(err, 2);
        return 2;
    }
    CrossIslandEquivalenceReport report;
    if (!run_cross_island_equivalence_check(fs::u8path(wdir), report, err)) {
        emit_error(err, 1);
        return 1;
    }
    JsonValue out = report.to_json();
    out["ok"] = JsonValue::make_bool(report.consistent);
    emit_json(out);
    return report.consistent ? 0 : 1;
}

int cmd_check_faults(const std::map<std::string, std::string> &flags) {
    std::string wdir, err;
    if (!need_flag(flags, "work-dir", wdir, err)) {
        emit_error(err, 2);
        return 2;
    }
    FaultInjectionSuiteReport report;
    if (!run_fault_injection_suite(fs::u8path(wdir), report, err)) {
        emit_error(err, 1);
        return 1;
    }
    JsonValue out = report.to_json();
    out["ok"] = JsonValue::make_bool(report.all_passed);
    emit_json(out);
    return report.all_passed ? 0 : 1;
}

int cmd_check_module_persistence(const std::map<std::string, std::string> &flags) {
    std::string wdir, err;
    if (!need_flag(flags, "work-dir", wdir, err)) {
        emit_error(err, 2);
        return 2;
    }
    ModulePersistenceCheckReport report;
    if (!run_module_persistence_check(fs::u8path(wdir), report, err)) {
        emit_error(err, 1);
        return 1;
    }
    JsonValue out = report.to_json();
    out["ok"] = JsonValue::make_bool(report.all_passed);
    emit_json(out);
    return report.all_passed ? 0 : 1;
}

int run_cli_utf8(int argc, char **argv) {
    if (argc < 2) {
        emit_error("用法: zhouzhu_world_data_cli <create|inspect|history|op|advance|fork|inspect-planet|verify-source|migrate-legacy|check-equivalence|check-faults|check-module-persistence> [选项]", 2);
        return 2;
    }
    const std::string cmd = argv[1];
    std::string ferr;
    const auto flags = parse_flags(argc, argv, 2, ferr);
    if (!ferr.empty()) {
        emit_error(ferr, 2);
        return 2;
    }

    if (cmd == "create") return cmd_create(flags);
    if (cmd == "inspect") return cmd_inspect(flags);
    if (cmd == "history") return cmd_history(flags);
    if (cmd == "op") return cmd_op(flags);
    if (cmd == "advance") return cmd_advance(flags);
    if (cmd == "fork") return cmd_fork(flags);
    if (cmd == "inspect-planet") return cmd_inspect_planet(flags);
    if (cmd == "verify-source") return cmd_verify_source(flags);
    if (cmd == "migrate-legacy") return cmd_migrate_legacy(flags);
    if (cmd == "check-equivalence") return cmd_check_equivalence(flags);
    if (cmd == "check-faults") return cmd_check_faults(flags);
    if (cmd == "check-module-persistence") return cmd_check_module_persistence(flags);

    emit_error("未知子命令: " + cmd, 2);
    return 2;
}

#ifdef _WIN32
std::string wide_to_utf8(const wchar_t *p_wstr) {
    if (!p_wstr || !*p_wstr) return {};
    const int need = WideCharToMultiByte(CP_UTF8, 0, p_wstr, -1, nullptr, 0, nullptr, nullptr);
    if (need <= 1) return {};
    std::string out(static_cast<size_t>(need - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, p_wstr, -1, out.data(), need, nullptr, nullptr);
    return out;
}
#endif

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t **wargv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> utf8_args;
    utf8_args.reserve(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        utf8_args.push_back(wide_to_utf8(wargv[i]));
    }
    std::vector<char *> argv;
    argv.reserve(static_cast<size_t>(argc));
    for (auto &s : utf8_args) {
        argv.push_back(s.data());
    }
    return run_cli_utf8(argc, argv.data());
}
#else
int main(int argc, char **argv) {
    return run_cli_utf8(argc, argv);
}
#endif
