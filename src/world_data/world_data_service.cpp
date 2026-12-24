#include "world_data/world_data_service.h"

#include <algorithm>
#include <cstdio>
#include <queue>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace zhouzhu::world_data {

namespace {

constexpr uint32_t COMMIT_SCHEMA = 1;

std::string format_rev_file(uint64_t p_rev) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "commits/rev-%08llu.json", static_cast<unsigned long long>(p_rev));
    return buf;
}

bool parse_rev_from_filename(const std::string &p_name, uint64_t &r_rev) {
    if (p_name.rfind("rev-", 0) != 0 || p_name.size() < 10) return false;
    const size_t dot = p_name.rfind(".json");
    if (dot != p_name.size() - 5) return false;
    const std::string num = p_name.substr(4, dot - 4);
    if (num.empty()) return false;
    uint64_t v = 0;
    for (char c : num) {
        if (c < '0' || c > '9') return false;
        v = v * 10u + uint64_t(c - '0');
    }
    if (v == 0) return false;
    r_rev = v;
    return true;
}

bool parse_commit_summary(const JsonValue &cj, CommitSummary &out, std::string &r_error) {
    if (!cj.is_object()) {
        r_error = "提交清单必须是 JSON 对象";
        return false;
    }
    uint32_t schema = 0;
    if (!cj.get_u32("schema_version", schema) || schema != COMMIT_SCHEMA) {
        r_error = "提交清单 schema_version 不支持";
        return false;
    }
    if (!cj.get_u64("revision", out.revision) || out.revision == 0 ||
            !cj.get_u64("parent_revision", out.parent_revision) ||
            !cj.get_i64("world_time_us", out.world_time_us) ||
            !cj.get_string("state_blob_sha256", out.state_blob_sha256) ||
            out.state_blob_sha256.size() != 64u) {
        r_error = "提交清单关键字段缺失或损坏";
        return false;
    }
    cj.get_string("logical_digest", out.logical_digest);
    cj.get_string("commit_note", out.commit_note);
    uint64_t ec = 0, tc = 0, evc = 0, pc = 0;
    cj.get_u64("entity_count", ec);
    cj.get_u64("transit_count", tc);
    cj.get_u64("event_count", evc);
    cj.get_u64("partition_count", pc);
    out.entity_count = static_cast<size_t>(ec);
    out.transit_count = static_cast<size_t>(tc);
    out.event_count = static_cast<size_t>(evc);
    out.partition_count = static_cast<size_t>(pc);
    return true;
}

void append_event(WorldSnapshotState &r_state, const std::string &p_kind,
        WorldTimeUs p_occurred_us, WorldTimeUs p_deliver_us,
        const IslandKey &p_source, const IslandKey &p_target,
        const std::string &p_item, int64_t p_amount, const std::string &p_detail) {
    WorldEventRecord ev;
    ev.event_id = r_state.next_event_id++;
    ev.seq = r_state.next_event_seq++;
    ev.kind = p_kind;
    ev.occurred_us = p_occurred_us;
    ev.deliver_us = p_deliver_us;
    ev.source = p_source;
    ev.target = p_target;
    ev.item_id = p_item;
    ev.amount = p_amount;
    ev.detail = p_detail;
    r_state.event_log.push_back(std::move(ev));
}

bool apply_forwarding_rules(WorldSnapshotState &r_state, const IslandKey &p_hub,
        const std::string &p_item, WorldTimeUs p_now_us, uint64_t &r_forwards) {
    // 规则键有序，保证确定性执行
    std::vector<const ForwardingRule *> matched;
    for (const auto &kv : r_state.forwarding_rules) {
        if (kv.second.hub == p_hub && kv.second.item_id == p_item) {
            matched.push_back(&kv.second);
        }
    }
    for (const ForwardingRule *rule : matched) {
        const int64_t cur = r_state.get_stock(p_hub, p_item);
        if (cur > rule->keep_amount) {
            const int64_t send_qty = cur - rule->keep_amount;
            r_state.island_stocks[p_hub][p_item] = rule->keep_amount;
            TransitShipment sh;
            sh.transit_id = r_state.next_transit_id++;
            sh.origin = p_hub;
            sh.dest = rule->next_dest;
            sh.item_id = p_item;
            sh.amount = send_qty;
            sh.depart_us = p_now_us;
            sh.arrive_us = p_now_us + rule->leg_duration_us;
            sh.seq = r_state.next_event_seq++;
            r_state.transits[sh.transit_id] = sh;

            append_event(r_state, "shipment_forward", p_now_us, sh.arrive_us, p_hub, rule->next_dest,
                    p_item, send_qty, "rule:" + rule->rule_id);
            ++r_forwards;
        }
    }
    return true;
}

bool step_simulation_in_memory(WorldSnapshotState &r_state, WorldTimeUs p_target_us,
        AdvanceStats &r_stats, std::string &r_error) {
    if (p_target_us < r_state.world_time_us) {
        r_error = "权威世界时间不允许倒退";
        return false;
    }
    r_stats = AdvanceStats{};
    r_stats.from_us = r_state.world_time_us;
    r_stats.to_us = p_target_us;

    struct QueueKey {
        WorldTimeUs arrive_us = 0;
        uint64_t seq = 0;
        uint64_t transit_id = 0;
        bool operator>(const QueueKey &o) const noexcept {
            if (arrive_us != o.arrive_us) return arrive_us > o.arrive_us;
            if (seq != o.seq) return seq > o.seq;
            return transit_id > o.transit_id;
        }
    };

    std::priority_queue<QueueKey, std::vector<QueueKey>, std::greater<QueueKey>> pq;
    for (const auto &kv : r_state.transits) {
        if (kv.second.arrive_us <= p_target_us) {
            pq.push(QueueKey{ kv.second.arrive_us, kv.second.seq, kv.first });
        }
    }

    while (!pq.empty()) {
        const QueueKey key = pq.top();
        pq.pop();
        auto it = r_state.transits.find(key.transit_id);
        if (it == r_state.transits.end()) continue;
        const TransitShipment sh = it->second;
        r_state.transits.erase(it);

        r_state.world_time_us = std::max(r_state.world_time_us, sh.arrive_us);
        r_state.island_stocks[sh.dest][sh.item_id] += sh.amount;

        // 逻辑结算时刻推进，绝不修改 scene_loaded / natural_detail_generated
        auto &reg = r_state.regions[sh.dest];
        reg.key = sh.dest;
        reg.settled_at_us = std::max(reg.settled_at_us, sh.arrive_us);

        append_event(r_state, "shipment_arrive", sh.depart_us, sh.arrive_us,
                sh.origin, sh.dest, sh.item_id, sh.amount,
                "transit:" + std::to_string(sh.transit_id));
        ++r_stats.arrivals_processed;

        const uint64_t before_fw = r_stats.forwards_emitted;
        const uint64_t prev_next_transit = r_state.next_transit_id;
        apply_forwarding_rules(r_state, sh.dest, sh.item_id, sh.arrive_us, r_stats.forwards_emitted);
        if (r_stats.forwards_emitted > before_fw) {
            for (uint64_t tid = prev_next_transit; tid < r_state.next_transit_id; ++tid) {
                auto nit = r_state.transits.find(tid);
                if (nit != r_state.transits.end() && nit->second.arrive_us <= p_target_us) {
                    pq.push(QueueKey{ nit->second.arrive_us, nit->second.seq, tid });
                }
            }
        }
    }

    r_state.world_time_us = p_target_us;
    for (auto &kv : r_state.regions) {
        kv.second.settled_at_us = std::max(kv.second.settled_at_us, p_target_us);
        int64_t next_due = -1;
        for (const auto &tkv : r_state.transits) {
            if (tkv.second.dest == kv.first) {
                if (next_due < 0 || tkv.second.arrive_us < next_due) {
                    next_due = tkv.second.arrive_us;
                }
            }
        }
        kv.second.next_event_due_us = next_due;
    }
    return true;
}

} // namespace

// ---------------------------------------------------------------- Report JSON

JsonValue CommitSummary::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["revision"] = JsonValue::make_int(static_cast<int64_t>(revision));
    j["parent_revision"] = JsonValue::make_int(static_cast<int64_t>(parent_revision));
    j["world_time_us"] = JsonValue::make_int(world_time_us);
    j["world_time_days"] = JsonValue::make_double(double(world_time_us) / double(kUsPerDay));
    j["state_blob_sha256"] = JsonValue::make_string(state_blob_sha256);
    j["logical_digest"] = JsonValue::make_string(logical_digest);
    j["commit_note"] = JsonValue::make_string(commit_note);
    j["entity_count"] = JsonValue::make_int(static_cast<int64_t>(entity_count));
    j["transit_count"] = JsonValue::make_int(static_cast<int64_t>(transit_count));
    j["event_count"] = JsonValue::make_int(static_cast<int64_t>(event_count));
    j["partition_count"] = JsonValue::make_int(static_cast<int64_t>(partition_count));
    return j;
}

JsonValue OpenRecoveryReport::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["rolled_back"] = JsonValue::make_bool(rolled_back);
    j["recovered_revision"] = JsonValue::make_int(static_cast<int64_t>(recovered_revision));
    JsonValue cf = JsonValue::make_array();
    for (const auto &s : corrupted_files) cf.array_val.push_back(JsonValue::make_string(s));
    j["corrupted_files"] = std::move(cf);
    JsonValue qf = JsonValue::make_array();
    for (const auto &s : quarantined_files) qf.array_val.push_back(JsonValue::make_string(s));
    j["quarantined_files"] = std::move(qf);
    j["message"] = JsonValue::make_string(message);
    return j;
}

JsonValue AdvanceStats::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["from_us"] = JsonValue::make_int(from_us);
    j["to_us"] = JsonValue::make_int(to_us);
    j["arrivals_processed"] = JsonValue::make_int(static_cast<int64_t>(arrivals_processed));
    j["forwards_emitted"] = JsonValue::make_int(static_cast<int64_t>(forwards_emitted));
    j["new_revision"] = JsonValue::make_int(static_cast<int64_t>(new_revision));
    return j;
}

JsonValue EquivalenceCheckpoint::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["label"] = JsonValue::make_string(label);
    j["time_us"] = JsonValue::make_int(time_us);
    j["time_days"] = JsonValue::make_double(double(time_us) / double(kUsPerDay));
    j["stock_a"] = JsonValue::make_int(stock_a);
    j["stock_b"] = JsonValue::make_int(stock_b);
    j["stock_c"] = JsonValue::make_int(stock_c);
    j["in_transit"] = JsonValue::make_int(in_transit);
    j["digest_continuous"] = JsonValue::make_string(digest_continuous);
    j["digest_folded"] = JsonValue::make_string(digest_folded);
    j["digest_restarted"] = JsonValue::make_string(digest_restarted);
    j["match"] = JsonValue::make_bool(match);
    return j;
}

JsonValue CrossIslandEquivalenceReport::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["consistent"] = JsonValue::make_bool(consistent);
    j["first_divergence"] = JsonValue::make_string(first_divergence);
    JsonValue arr = JsonValue::make_array();
    for (const auto &c : checkpoints) arr.array_val.push_back(c.to_json());
    j["checkpoints"] = std::move(arr);
    j["summary"] = JsonValue::make_string(summary);
    return j;
}

JsonValue FaultCaseResult::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["fault_name"] = JsonValue::make_string(fault_name);
    j["commit_rejected"] = JsonValue::make_bool(commit_rejected);
    j["memory_preserved"] = JsonValue::make_bool(memory_preserved);
    j["recovery_ok"] = JsonValue::make_bool(recovery_ok);
    j["rolled_back_to_prev"] = JsonValue::make_bool(rolled_back_to_prev);
    j["recovered_to_new_complete"] = JsonValue::make_bool(recovered_to_new_complete);
    j["digest_exact_match"] = JsonValue::make_bool(digest_exact_match);
    j["quarantine_recorded"] = JsonValue::make_bool(quarantine_recorded);
    j["readonly_reopen_untouched"] = JsonValue::make_bool(readonly_reopen_untouched);
    j["passed"] = JsonValue::make_bool(passed);
    j["note"] = JsonValue::make_string(note);
    return j;
}

JsonValue FaultInjectionSuiteReport::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["all_passed"] = JsonValue::make_bool(all_passed);
    j["passed_count"] = JsonValue::make_int(passed_count);
    j["total_count"] = JsonValue::make_int(total_count);
    JsonValue arr = JsonValue::make_array();
    for (const auto &c : cases) arr.array_val.push_back(c.to_json());
    j["cases"] = std::move(arr);
    return j;
}

// ---------------------------------------------------------------- WorldDataService

WorldDataService::WorldDataService(fs::path p_dir,
        std::unique_ptr<IStorageBackend> p_storage,
        FaultInjector *p_injector,
        WorldManifest p_manifest,
        uint64_t p_rev,
        WorldSnapshotState p_state,
        uint64_t p_cache_budget_bytes) :
        dir_(std::move(p_dir)),
        storage_(std::move(p_storage)),
        injector_(p_injector),
        manifest_(std::move(p_manifest)),
        current_revision_(p_rev),
        state_(std::move(p_state)),
        cache_(std::make_unique<RebuildableCache>(dir_ / "cache", p_cache_budget_bytes)) {}

std::string WorldDataService::commit_rel_path(uint64_t p_rev) {
    return format_rev_file(p_rev);
}

std::string WorldDataService::blob_rel_path(const std::string &p_sha256) {
    return "blobs/" + p_sha256 + ".bin";
}

void WorldDataService::set_fault_injector(FaultInjector *p_injector) noexcept {
    injector_ = p_injector;
    if (auto *local = dynamic_cast<LocalFsStorage *>(storage_.get())) {
        local->set_fault_injector(p_injector);
    }
}

bool WorldDataService::try_read_commit_manifest(const std::string &p_rel, JsonValue &r_commit_json,
        std::string &r_sha256, std::string &r_error) const {
    std::string bytes;
    if (!storage_->read_all(p_rel, bytes, r_error)) return false;
    r_sha256 = sha256_hex(bytes);
    return parse_json(bytes, r_commit_json, r_error);
}

bool WorldDataService::load_commit_and_verify(uint64_t p_rev, const std::string &p_expected_sha256,
        WorldSnapshotState &r_state, CommitSummary &r_summary, std::string &r_error) const {
    const std::string cpath = commit_rel_path(p_rev);
    JsonValue cj;
    std::string actual_sha;
    if (!try_read_commit_manifest(cpath, cj, actual_sha, r_error)) {
        return false;
    }
    if (!p_expected_sha256.empty() && actual_sha != p_expected_sha256) {
        r_error = "提交清单 SHA-256 校验失败: " + cpath;
        return false;
    }
    CommitSummary summary;
    if (!parse_commit_summary(cj, summary, r_error)) return false;
    if (summary.revision != p_rev) {
        r_error = "提交清单内部 revision 与文件名不符: " + cpath;
        return false;
    }

    // 读取并校验状态块
    std::string state_bytes;
    if (!storage_->read_all(blob_rel_path(summary.state_blob_sha256), state_bytes, r_error)) {
        return false;
    }
    if (sha256_hex(state_bytes) != summary.state_blob_sha256) {
        r_error = "状态数据块 SHA-256 校验失败: " + summary.state_blob_sha256;
        return false;
    }
    JsonValue sj;
    if (!parse_json(state_bytes, sj, r_error)) {
        r_error = "状态数据块 JSON 损坏: " + r_error;
        return false;
    }
    WorldSnapshotState st;
    if (!WorldSnapshotState::from_json(sj, st, r_error)) return false;

    // 校验所有引用的分区 blob 完整且摘要匹配
    for (const auto &kv : st.partition_blobs) {
        std::string pbytes;
        if (!storage_->read_all(blob_rel_path(kv.second), pbytes, r_error)) {
            r_error = "分区数据块缺失 (" + kv.first + "): " + r_error;
            return false;
        }
        if (sha256_hex(pbytes) != kv.second) {
            r_error = "分区数据块 SHA-256 校验失败 (" + kv.first + "): " + kv.second;
            return false;
        }
    }

    r_state = std::move(st);
    r_summary = std::move(summary);
    return true;
}

bool WorldDataService::persist_commit_internal(const WorldSnapshotState &p_next_state,
        const std::map<std::string, std::string> &p_new_partition_payloads,
        const std::string &p_note,
        uint64_t &r_new_revision,
        std::string &r_error) {
    const uint64_t next_rev = current_revision_ + 1;

    auto write_and_verify_blob = [&](const std::string &p_sha, std::string_view p_bytes) -> bool {
        const std::string brel = blob_rel_path(p_sha);
        if (storage_->exists(brel)) {
            std::string existing;
            if (storage_->read_all(brel, existing, r_error) && sha256_hex(existing) == p_sha) {
                return true; // 内容寻址去重复用
            }
        }
        if (!storage_->write_atomic(brel, p_bytes,
                    FaultPoint::BeforeBlobWrite, FaultPoint::TruncateBlob, FaultPoint::CorruptBlobByte, r_error)) {
            return false;
        }
        std::string verify_bytes;
        if (!storage_->read_all(brel, verify_bytes, r_error) || sha256_hex(verify_bytes) != p_sha) {
            r_error = "新写入数据块回读校验失败: " + brel;
            return false;
        }
        return true;
    };

    // 1. 写入新分区内容块并回读校验
    for (const auto &kv : p_new_partition_payloads) {
        const std::string sha = sha256_hex(kv.second);
        if (!write_and_verify_blob(sha, kv.second)) return false;
    }

    // 2. 序列化并写入状态快照块
    const std::string state_bytes = dump_json(p_next_state.to_json(true), false);
    const std::string state_sha = sha256_hex(state_bytes);
    if (!write_and_verify_blob(state_sha, state_bytes)) return false;

    // 3. 写入提交清单并回读校验
    JsonValue cj = JsonValue::make_object();
    cj["schema_version"] = JsonValue::make_int(COMMIT_SCHEMA);
    cj["revision"] = JsonValue::make_int(static_cast<int64_t>(next_rev));
    cj["parent_revision"] = JsonValue::make_int(static_cast<int64_t>(current_revision_));
    cj["world_time_us"] = JsonValue::make_int(p_next_state.world_time_us);
    cj["state_blob_sha256"] = JsonValue::make_string(state_sha);
    cj["logical_digest"] = JsonValue::make_string(p_next_state.logical_canonical_digest());
    cj["commit_note"] = JsonValue::make_string(p_note);
    cj["entity_count"] = JsonValue::make_int(static_cast<int64_t>(p_next_state.entities.size()));
    cj["transit_count"] = JsonValue::make_int(static_cast<int64_t>(p_next_state.transits.size()));
    cj["event_count"] = JsonValue::make_int(static_cast<int64_t>(p_next_state.event_log.size()));
    cj["partition_count"] = JsonValue::make_int(static_cast<int64_t>(p_next_state.partition_blobs.size()));

    const std::string commit_bytes = dump_json(cj, true);
    const std::string commit_sha = sha256_hex(commit_bytes);
    const std::string crel = commit_rel_path(next_rev);
    if (!storage_->write_atomic(crel, commit_bytes,
                FaultPoint::BeforeCommitManifestWrite, FaultPoint::TruncateCommitManifest, FaultPoint::CorruptCommitManifest, r_error)) {
        return false;
    }
    std::string verify_commit;
    if (!storage_->read_all(crel, verify_commit, r_error) || sha256_hex(verify_commit) != commit_sha) {
        r_error = "提交清单回读校验失败: " + crel;
        return false;
    }

    // 4. 原子更新 CURRENT 指针（唯一发布点）
    JsonValue cur = JsonValue::make_object();
    cur["revision"] = JsonValue::make_int(static_cast<int64_t>(next_rev));
    cur["commit_file"] = JsonValue::make_string(crel);
    cur["commit_sha256"] = JsonValue::make_string(commit_sha);
    const std::string cur_bytes = dump_json(cur, true);
    if (!storage_->write_atomic("CURRENT", cur_bytes,
                FaultPoint::BeforeCurrentPointerUpdate, FaultPoint::TruncateCurrentPointer, FaultPoint::None, r_error)) {
        return false;
    }

    // 5. 所有落盘与校验均成功后才切换内存权威状态
    current_revision_ = next_rev;
    state_ = p_next_state;
    r_new_revision = next_rev;
    return true;
}

bool WorldDataService::create_world(const fs::path &p_dir,
        const WorldManifest &p_manifest,
        std::unique_ptr<WorldDataService> &r_service,
        std::string &r_error,
        FaultInjector *p_injector,
        uint64_t p_cache_budget_bytes) {
    std::error_code ec;
    if (fs::exists(p_dir / "manifest.json", ec)) {
        r_error = "目标目录已存在世界 manifest.json，拒绝覆盖: " + p_dir.u8string();
        return false;
    }
    if (p_manifest.world.id.empty() || p_manifest.genesis.fingerprint.empty()) {
        r_error = "创建世界需要有效的 WorldId 与 GenesisId";
        return false;
    }
    fs::create_directories(p_dir / "commits", ec);
    fs::create_directories(p_dir / "blobs", ec);
    fs::create_directories(p_dir / "quarantine", ec);
    fs::create_directories(p_dir / "cache", ec);

    auto storage = std::make_unique<LocalFsStorage>(p_dir, p_injector);
    const std::string manifest_bytes = dump_json(p_manifest.to_json(), true);
    if (!storage->write_atomic("manifest.json", manifest_bytes,
                FaultPoint::None, FaultPoint::None, FaultPoint::None, r_error)) {
        return false;
    }

    WorldSnapshotState init_state;
    init_state.world_time_us = p_manifest.genesis.spec.origin_epoch_us;
    auto svc = std::make_unique<WorldDataService>(
            p_dir, std::move(storage), p_injector, p_manifest, 0, init_state, p_cache_budget_bytes);
    uint64_t rev = 0;
    if (!svc->persist_commit_internal(init_state, {}, "genesis", rev, r_error)) {
        return false;
    }
    r_service = std::move(svc);
    return true;
}

bool WorldDataService::open_world(const fs::path &p_dir,
        std::unique_ptr<WorldDataService> &r_service,
        OpenRecoveryReport &r_recovery,
        std::string &r_error,
        FaultInjector *p_injector,
        uint64_t p_cache_budget_bytes) {
    r_recovery = OpenRecoveryReport{};
    std::error_code ec;
    if (!fs::exists(p_dir, ec) || !fs::is_directory(p_dir, ec)) {
        r_error = "世界目录不存在: " + p_dir.u8string();
        return false;
    }

    auto storage = std::make_unique<LocalFsStorage>(p_dir, p_injector);
    std::string manifest_bytes;
    if (!storage->read_all("manifest.json", manifest_bytes, r_error)) {
        r_error = "读取 manifest.json 失败: " + r_error;
        return false;
    }
    JsonValue mj;
    if (!parse_json(manifest_bytes, mj, r_error)) {
        r_error = "解析 manifest.json 失败: " + r_error;
        return false;
    }
    WorldManifest manifest;
    if (!WorldManifest::from_json(mj, manifest, r_error)) {
        return false;
    }

    auto svc = std::make_unique<WorldDataService>(
            p_dir, std::move(storage), p_injector, manifest, 0, WorldSnapshotState{}, p_cache_budget_bytes);

    auto quarantine_file = [&](const std::string &p_rel) {
        if (!svc->storage_->exists(p_rel)) return;
        const std::string safe_name = [&]() {
            std::string s = p_rel;
            std::replace(s.begin(), s.end(), '/', '_');
            return s;
        }();
        const std::string qrel = "quarantine/corrupt_" + safe_name;
        std::string qerr;
        if (svc->storage_->quarantine_copy(p_rel, qrel, qerr)) {
            r_recovery.quarantined_files.push_back(qrel);
        }
    };

    // 1. 尝试直接按 CURRENT 打开（只读路径：完全不写磁盘）
    std::string cur_bytes, cur_err;
    if (svc->storage_->read_all("CURRENT", cur_bytes, cur_err)) {
        JsonValue cj;
        if (parse_json(cur_bytes, cj, cur_err)) {
            uint64_t rev = 0;
            std::string expected_sha;
            if (cj.get_u64("revision", rev) && rev > 0 && cj.get_string("commit_sha256", expected_sha)) {
                WorldSnapshotState loaded_state;
                CommitSummary sum;
                if (svc->load_commit_and_verify(rev, expected_sha, loaded_state, sum, cur_err)) {
                    svc->current_revision_ = rev;
                    svc->state_ = std::move(loaded_state);
                    r_recovery.rolled_back = false;
                    r_recovery.recovered_revision = rev;
                    r_recovery.message = "完整校验通过，已打开提交 rev-" + std::to_string(rev);
                    r_service = std::move(svc);
                    return true;
                }
                r_recovery.corrupted_files.push_back(commit_rel_path(rev));
                quarantine_file(commit_rel_path(rev));
            } else {
                r_recovery.corrupted_files.push_back("CURRENT");
                quarantine_file("CURRENT");
            }
        } else {
            r_recovery.corrupted_files.push_back("CURRENT");
            quarantine_file("CURRENT");
        }
    } else {
        r_recovery.corrupted_files.push_back("CURRENT");
    }

    // 2. CURRENT 或最新提交损坏：从高到低回溯 commits/，寻找最近一个完整校验通过的提交
    std::vector<std::string> commit_files;
    if (!svc->storage_->list_files("commits", commit_files, r_error)) {
        return false;
    }
    std::vector<uint64_t> revs;
    for (const auto &name : commit_files) {
        uint64_t r = 0;
        if (parse_rev_from_filename(name, r)) revs.push_back(r);
    }
    std::sort(revs.begin(), revs.end(), std::greater<uint64_t>());

    for (uint64_t r : revs) {
        WorldSnapshotState loaded_state;
        CommitSummary sum;
        std::string verr;
        if (svc->load_commit_and_verify(r, "", loaded_state, sum, verr)) {
            svc->current_revision_ = r;
            svc->state_ = std::move(loaded_state);
            r_recovery.rolled_back = true;
            r_recovery.recovered_revision = r;
            r_recovery.message = "检测到损坏文件，已隔离现场并安全回退至完整提交 rev-" + std::to_string(r);
            r_service = std::move(svc);
            return true;
        }
        const std::string crel = commit_rel_path(r);
        if (std::find(r_recovery.corrupted_files.begin(), r_recovery.corrupted_files.end(), crel) ==
                r_recovery.corrupted_files.end()) {
            r_recovery.corrupted_files.push_back(crel);
            quarantine_file(crel);
        }
    }

    r_error = "世界目录损坏且未找到任何校验通过的完整提交: " + p_dir.u8string();
    return false;
}

bool WorldDataService::commit_transaction(const WorldTransaction &p_tx, uint64_t &r_new_revision, std::string &r_error) {
    WorldSnapshotState next = state_;

    if (p_tx.advance_time) {
        if (p_tx.new_world_time_us < next.world_time_us) {
            r_error = "事务时间不能早于当前权威世界时间";
            return false;
        }
        next.world_time_us = p_tx.new_world_time_us;
    }

    // 分区数据变更（仅对传入项计算 SHA-256，其余自动复用旧块）
    std::map<std::string, std::string> new_payloads;
    for (const auto &kv : p_tx.put_partitions) {
        if (kv.first.empty()) {
            r_error = "分区键不能为空";
            return false;
        }
        new_payloads[kv.first] = kv.second;
        next.partition_blobs[kv.first] = sha256_hex(kv.second);
    }
    for (const auto &dk : p_tx.delete_partitions) {
        next.partition_blobs.erase(dk);
    }

    // 实体创建
    for (const auto &raw_e : p_tx.create_entities) {
        EntityRecord e = raw_e;
        if (e.kind.empty()) {
            r_error = "实体 kind 不能为空";
            return false;
        }
        if (e.is_natural && !e.natural_key.empty()) {
            auto existing = next.natural_key_index.find(e.natural_key);
            if (existing != next.natural_key_index.end()) {
                const auto eit = next.entities.find(existing->second);
                if (eit != next.entities.end() && eit->second.tombstoned) {
                    r_error = "天然对象已被墓碑标记，禁止重新生成复生: " + e.natural_key;
                    return false;
                }
                r_error = "天然对象键已存在: " + e.natural_key;
                return false;
            }
        }
        if (e.entity_id == 0) {
            e.entity_id = next.next_entity_id++;
        } else if (next.entities.count(e.entity_id) > 0) {
            r_error = "实体 ID 重复: " + std::to_string(e.entity_id);
            return false;
        } else if (e.entity_id >= next.next_entity_id) {
            next.next_entity_id = e.entity_id + 1;
        }
        for (const auto &skv : e.stocks) {
            if (skv.second < 0) {
                r_error = "实体库存不能为负: " + skv.first;
                return false;
            }
        }
        if (e.is_natural && !e.natural_key.empty()) {
            next.natural_key_index[e.natural_key] = e.entity_id;
        }
        next.entities[e.entity_id] = std::move(e);
    }

    // 实体移动与持有转移
    for (const auto &mv : p_tx.move_entities) {
        auto it = next.entities.find(mv.entity_id);
        if (it == next.entities.end() || it->second.tombstoned) {
            r_error = "目标实体不存在或已销毁: " + std::to_string(mv.entity_id);
            return false;
        }
        if (mv.update_holder && mv.new_holder_entity_id != 0) {
            auto hit = next.entities.find(mv.new_holder_entity_id);
            if (hit == next.entities.end() || hit->second.tombstoned) {
                r_error = "持有者实体不存在或已销毁: " + std::to_string(mv.new_holder_entity_id);
                return false;
            }
        }
        it->second.location = mv.new_location;
        if (mv.update_holder) {
            it->second.holder_entity_id = mv.new_holder_entity_id;
        }
    }

    // 实体库存增减
    for (const auto &sd : p_tx.entity_stock_deltas) {
        auto it = next.entities.find(sd.entity_id);
        if (it == next.entities.end() || it->second.tombstoned) {
            r_error = "库存目标实体不存在或已销毁: " + std::to_string(sd.entity_id);
            return false;
        }
        const int64_t after = it->second.stocks[sd.item_id] + sd.delta;
        if (after < 0) {
            r_error = "实体库存不足，拒绝变负: entity=" + std::to_string(sd.entity_id) + " item=" + sd.item_id;
            return false;
        }
        it->second.stocks[sd.item_id] = after;
    }

    // 实体墓碑
    for (uint64_t eid : p_tx.tombstone_entities) {
        auto it = next.entities.find(eid);
        if (it == next.entities.end()) {
            r_error = "待销毁实体不存在: " + std::to_string(eid);
            return false;
        }
        it->second.tombstoned = true;
        it->second.holder_entity_id = 0;
        append_event(next, "entity_tombstone", next.world_time_us, next.world_time_us,
                IslandKey{ it->second.location.group_node, it->second.location.island_id },
                IslandKey{ it->second.location.group_node, it->second.location.island_id },
                it->second.natural_key.empty() ? it->second.kind : it->second.natural_key,
                0, "entity:" + std::to_string(eid));
    }

    // 岛屿库存增减
    for (const auto &sd : p_tx.island_stock_deltas) {
        const int64_t after = next.get_stock(sd.island, sd.item_id) + sd.delta;
        if (after < 0) {
            r_error = "岛屿库存不足，拒绝变负: " + sd.island.label() + " " + sd.item_id;
            return false;
        }
        next.island_stocks[sd.island][sd.item_id] = after;
    }

    // 区域状态
    for (const auto &reg : p_tx.upsert_regions) {
        next.regions[reg.key] = reg;
    }

    // 转运规则
    for (const auto &fw : p_tx.add_forwarding_rules) {
        if (fw.rule_id.empty() || fw.item_id.empty() || fw.keep_amount < 0 || fw.leg_duration_us < 0) {
            r_error = "转运规则参数无效: " + fw.rule_id;
            return false;
        }
        next.forwarding_rules[fw.rule_id] = fw;
    }

    // 跨岛发运
    for (const auto &sc : p_tx.ship_cargos) {
        if (sc.amount <= 0 || sc.leg_duration_us < 0 || sc.item_id.empty()) {
            r_error = "发运参数无效: " + sc.item_id;
            return false;
        }
        const int64_t cur = next.get_stock(sc.origin, sc.item_id);
        if (cur < sc.amount) {
            r_error = "出发岛库存不足，无法发运: " + sc.origin.label() + " " + sc.item_id;
            return false;
        }
        next.island_stocks[sc.origin][sc.item_id] = cur - sc.amount;
        TransitShipment sh;
        sh.transit_id = next.next_transit_id++;
        sh.origin = sc.origin;
        sh.dest = sc.dest;
        sh.item_id = sc.item_id;
        sh.amount = sc.amount;
        sh.depart_us = next.world_time_us;
        sh.arrive_us = next.world_time_us + sc.leg_duration_us;
        sh.seq = next.next_event_seq++;
        next.transits[sh.transit_id] = sh;
        append_event(next, "shipment_depart", sh.depart_us, sh.arrive_us,
                sh.origin, sh.dest, sh.item_id, sh.amount,
                "transit:" + std::to_string(sh.transit_id));
    }

    // 附加事件
    for (const auto &raw_ev : p_tx.extra_events) {
        append_event(next, raw_ev.kind, raw_ev.occurred_us, raw_ev.deliver_us,
                raw_ev.source, raw_ev.target, raw_ev.item_id, raw_ev.amount, raw_ev.detail);
    }

    return persist_commit_internal(next, new_payloads, p_tx.note, r_new_revision, r_error);
}

bool WorldDataService::advance_time_to(WorldTimeUs p_target_us, AdvanceStats &r_stats, std::string &r_error, bool p_commit) {
    WorldSnapshotState next = state_;
    if (!step_simulation_in_memory(next, p_target_us, r_stats, r_error)) {
        return false;
    }
    if (p_commit) {
        uint64_t new_rev = 0;
        if (!persist_commit_internal(next, {}, "advance_to:" + std::to_string(p_target_us), new_rev, r_error)) {
            return false;
        }
        r_stats.new_revision = new_rev;
    } else {
        state_ = std::move(next);
        r_stats.new_revision = current_revision_;
    }
    return true;
}

bool WorldDataService::read_partition_bytes(const std::string &p_key, std::string &r_bytes, std::string &r_error) const {
    auto it = state_.partition_blobs.find(p_key);
    if (it == state_.partition_blobs.end()) {
        r_error = "分区不存在: " + p_key;
        return false;
    }
    if (!storage_->read_all(blob_rel_path(it->second), r_bytes, r_error)) return false;
    if (sha256_hex(r_bytes) != it->second) {
        r_error = "分区数据块 SHA-256 校验失败: " + p_key;
        return false;
    }
    return true;
}

bool WorldDataService::list_commits(std::vector<CommitSummary> &r_commits, std::string &r_error) const {
    r_commits.clear();
    std::vector<std::string> files;
    if (!storage_->list_files("commits", files, r_error)) return false;
    for (const auto &name : files) {
        uint64_t rev = 0;
        if (!parse_rev_from_filename(name, rev)) continue;
        JsonValue cj;
        std::string sha, err;
        if (try_read_commit_manifest(commit_rel_path(rev), cj, sha, err)) {
            CommitSummary sum;
            if (parse_commit_summary(cj, sum, err)) {
                r_commits.push_back(std::move(sum));
            }
        }
    }
    std::sort(r_commits.begin(), r_commits.end(), [](const CommitSummary &a, const CommitSummary &b) {
        return a.revision < b.revision;
    });
    return true;
}

bool WorldDataService::verify_natural_source(const NaturalBaselineSpec &p_candidate, std::string &r_error) const {
    return manifest_.genesis.compatible_with(p_candidate, r_error);
}

bool WorldDataService::fork_experiment(const fs::path &p_dest_dir,
        uint64_t p_from_revision,
        const std::string &p_display_name,
        std::unique_ptr<WorldDataService> &r_forked,
        std::string &r_error) const {
    std::error_code ec;
    if (fs::exists(p_dest_dir / "manifest.json", ec)) {
        r_error = "实验目标目录已存在世界: " + p_dest_dir.u8string();
        return false;
    }
    const uint64_t target_rev = p_from_revision == 0 ? current_revision_ : p_from_revision;
    WorldSnapshotState base_state;
    CommitSummary sum;
    if (!load_commit_and_verify(target_rev, "", base_state, sum, r_error)) {
        return false;
    }

    WorldManifest exp_manifest;
    exp_manifest.schema_version = 1;
    exp_manifest.genesis = manifest_.genesis;
    exp_manifest.world.id = generate_world_instance_id("fork:" + p_display_name);
    exp_manifest.world.display_name = p_display_name.empty() ? (manifest_.world.display_name + "-实验") : p_display_name;
    exp_manifest.world.runtime_rules_version = manifest_.world.runtime_rules_version;
    exp_manifest.world.is_experiment = true;
    exp_manifest.world.parent_world_id = manifest_.world.id;
    exp_manifest.world.parent_revision = target_rev;
    exp_manifest.missing_fields = manifest_.missing_fields;

    std::unique_ptr<WorldDataService> forked;
    if (!create_world(p_dest_dir, exp_manifest, forked, r_error)) {
        return false;
    }

    // 复制 base_state 引用的所有分区块
    std::map<std::string, std::string> payloads;
    for (const auto &kv : base_state.partition_blobs) {
        std::string pbytes;
        if (!storage_->read_all(blob_rel_path(kv.second), pbytes, r_error)) {
            return false;
        }
        payloads[kv.first] = std::move(pbytes);
    }
    uint64_t rev = 0;
    if (!forked->persist_commit_internal(base_state, payloads,
                "fork_from:" + manifest_.world.id + "@rev-" + std::to_string(target_rev), rev, r_error)) {
        return false;
    }
    r_forked = std::move(forked);
    return true;
}

JsonValue WorldDataService::inspect_json(bool p_include_history) const {
    JsonValue j = JsonValue::make_object();
    j["dir"] = JsonValue::make_string(dir_.u8string());
    j["current_revision"] = JsonValue::make_int(static_cast<int64_t>(current_revision_));
    j["world_time_us"] = JsonValue::make_int(state_.world_time_us);
    j["world_time_days"] = JsonValue::make_double(double(state_.world_time_us) / double(kUsPerDay));
    j["logical_digest"] = JsonValue::make_string(state_.logical_canonical_digest());
    j["full_digest"] = JsonValue::make_string(state_.full_digest());
    j["manifest"] = manifest_.to_json();
    j["state"] = state_.to_json(true);
    if (p_include_history) {
        std::vector<CommitSummary> commits;
        std::string err;
        JsonValue arr = JsonValue::make_array();
        if (list_commits(commits, err)) {
            for (const auto &c : commits) arr.array_val.push_back(c.to_json());
        }
        j["commits"] = std::move(arr);
    }
    return j;
}

// ---------------------------------------------------------------- 内置验收：跨岛等价对拍

bool run_cross_island_equivalence_check(const fs::path &p_work_dir,
        CrossIslandEquivalenceReport &r_report, std::string &r_error) {
    r_report = CrossIslandEquivalenceReport{};
    std::error_code ec;
    fs::remove_all(p_work_dir, ec);
    fs::create_directories(p_work_dir, ec);

    const IslandKey A{ 6068, 0 };
    const IslandKey B{ 6068, 1 };
    const IslandKey C{ 6068, 2 };
    const std::string item = "millet";
    constexpr WorldTimeUs t_year3 = 1095LL * kUsPerDay;
    constexpr WorldTimeUs t_day1 = t_year3 + kUsPerDay;
    constexpr WorldTimeUs t_day2 = t_year3 + 2LL * kUsPerDay;
    constexpr WorldTimeUs t_year10 = 3650LL * kUsPerDay;

    auto make_manifest = [](const std::string &name) {
        NaturalBaselineSpec spec;
        spec.seed = 42;
        spec.generator_version = "absorbed-modular";
        spec.layout_revision = 3;
        spec.planet_digest = sha256_hex("equiv_demo_planet");
        WorldManifest m;
        m.genesis = GenesisId::from_spec(spec);
        m.world.id = generate_world_instance_id(name);
        m.world.display_name = name;
        return m;
    };

    auto setup_world = [&](const fs::path &dir, const std::string &name, bool b_loaded) -> std::unique_ptr<WorldDataService> {
        std::unique_ptr<WorldDataService> svc;
        if (!WorldDataService::create_world(dir, make_manifest(name), svc, r_error)) return nullptr;
        WorldTransaction tx;
        tx.note = "初始化甲乙丙三岛与转运规则";
        tx.island_stock_deltas.push_back({ A, item, 10 });
        tx.upsert_regions.push_back({ A, true, true, 0, 0, -1 });
        tx.upsert_regions.push_back({ B, b_loaded, b_loaded, 0, 0, -1 });
        tx.upsert_regions.push_back({ C, true, true, 0, 0, -1 });
        tx.add_forwarding_rules.push_back({ "hub_b_forward", B, C, item, 6, kUsPerDay });
        uint64_t rev = 0;
        if (!svc->commit_transaction(tx, rev, r_error)) return nullptr;
        return svc;
    };

    auto w_cont = setup_world(p_work_dir / "continuous", "持续展开", true);
    auto w_fold = setup_world(p_work_dir / "folded", "乙岛折叠", false);
    auto w_rest = setup_world(p_work_dir / "restarted", "中途重启", false);
    if (!w_cont || !w_fold || !w_rest) return false;

    const std::vector<std::pair<std::string, WorldTimeUs>> phases = {
        { "出发前", t_year3 },
        { "第三年发货", t_year3 },
        { "次日乙岛转运", t_day1 },
        { "再过一天丙岛收货", t_day2 },
        { "第十年首访乙岛", t_year10 },
    };

    r_report.consistent = true;
    for (size_t i = 0; i < phases.size(); ++i) {
        const auto &label = phases[i].first;
        const WorldTimeUs target_t = phases[i].second;

        AdvanceStats st;
        if (i == 0) {
            if (!w_cont->advance_time_to(target_t, st, r_error, true) ||
                    !w_fold->advance_time_to(target_t, st, r_error, true) ||
                    !w_rest->advance_time_to(target_t, st, r_error, true)) {
                return false;
            }
        } else if (i == 1) {
            // 第三年甲岛发 10 份货给乙岛，航程 1 天
            auto ship = [&](WorldDataService &s) {
                WorldTransaction tx;
                tx.note = "第三年甲岛发运10份";
                tx.ship_cargos.push_back({ A, B, item, 10, kUsPerDay });
                uint64_t rev = 0;
                return s.commit_transaction(tx, rev, r_error);
            };
            if (!ship(*w_cont) || !ship(*w_fold) || !ship(*w_rest)) return false;
        } else if (i == 2) {
            // 持续展开按 4 小时小步推进；折叠轨直跳；重启轨关闭重开后推进
            for (WorldTimeUs t = w_cont->state().world_time_us + 14400LL * kUsPerSecond; t <= target_t; t += 14400LL * kUsPerSecond) {
                if (!w_cont->advance_time_to(t, st, r_error, false)) return false;
            }
            if (!w_fold->advance_time_to(target_t, st, r_error, true)) return false;
            OpenRecoveryReport rec;
            w_rest.reset();
            if (!WorldDataService::open_world(p_work_dir / "restarted", w_rest, rec, r_error) || rec.rolled_back) {
                return false;
            }
            if (!w_rest->advance_time_to(target_t, st, r_error, true)) return false;
        } else if (i == 3) {
            if (!w_cont->advance_time_to(target_t, st, r_error, true) ||
                    !w_fold->advance_time_to(target_t, st, r_error, true) ||
                    !w_rest->advance_time_to(target_t, st, r_error, true)) {
                return false;
            }
        } else if (i == 4) {
            // 第十年首次加载乙岛场景：必须直接看到留存 6 份，且不得重复转运
            if (!w_cont->advance_time_to(target_t, st, r_error, true) ||
                    !w_fold->advance_time_to(target_t, st, r_error, true)) {
                return false;
            }
            OpenRecoveryReport rec;
            w_rest.reset();
            if (!WorldDataService::open_world(p_work_dir / "restarted", w_rest, rec, r_error) || rec.rolled_back) {
                return false;
            }
            if (!w_rest->advance_time_to(target_t, st, r_error, true)) return false;

            auto mark_visit = [&](WorldDataService &s) {
                WorldTransaction tx;
                tx.note = "第十年首次访问乙岛";
                tx.upsert_regions.push_back({ B, true, true, target_t, target_t, -1 });
                uint64_t rev = 0;
                return s.commit_transaction(tx, rev, r_error);
            };
            if (!mark_visit(*w_fold) || !mark_visit(*w_rest)) return false;
        }

        EquivalenceCheckpoint cp;
        cp.label = label;
        cp.time_us = target_t;
        cp.stock_a = w_cont->state().get_stock(A, item);
        cp.stock_b = w_cont->state().get_stock(B, item);
        cp.stock_c = w_cont->state().get_stock(C, item);
        cp.in_transit = w_cont->state().total_in_transit(item);
        cp.digest_continuous = w_cont->state().logical_canonical_digest();
        cp.digest_folded = w_fold->state().logical_canonical_digest();
        cp.digest_restarted = w_rest->state().logical_canonical_digest();
        cp.match = (cp.digest_continuous == cp.digest_folded) && (cp.digest_continuous == cp.digest_restarted) &&
                (cp.stock_a + cp.stock_b + cp.stock_c + cp.in_transit == 10);
        if (!cp.match && r_report.consistent) {
            r_report.consistent = false;
            r_report.first_divergence = label;
        }
        r_report.checkpoints.push_back(std::move(cp));
    }

    const auto &final_cp = r_report.checkpoints.back();
    if (final_cp.stock_a != 0 || final_cp.stock_b != 6 || final_cp.stock_c != 4 || final_cp.in_transit != 0) {
        r_report.consistent = false;
        r_report.first_divergence = "第十年最终守恒量不符(期望 0/6/4/0)";
    }
    r_report.summary = r_report.consistent
            ? "三路径 5 个关键时刻逻辑摘要与总量守恒(甲0/乙6/丙4/在途0)全部精确一致"
            : ("发现分歧：" + r_report.first_divergence);
    return true;
}

// ---------------------------------------------------------------- 内置验收：6 环节故障注入

bool run_fault_injection_suite(const fs::path &p_work_dir,
        FaultInjectionSuiteReport &r_report, std::string &r_error) {
    r_report = FaultInjectionSuiteReport{};
    std::error_code ec;
    fs::remove_all(p_work_dir, ec);
    fs::create_directories(p_work_dir, ec);

    const std::vector<FaultPoint> points = {
        FaultPoint::BeforeBlobWrite,
        FaultPoint::TruncateBlob,
        FaultPoint::CorruptBlobByte,
        FaultPoint::TruncateCommitManifest,
        FaultPoint::CorruptCommitManifest,
        FaultPoint::TruncateCurrentPointer,
    };

    for (FaultPoint fp : points) {
        FaultCaseResult res;
        res.fault_name = fault_point_name(fp);
        const fs::path wdir = p_work_dir / res.fault_name;

        NaturalBaselineSpec spec;
        spec.seed = 42;
        spec.planet_digest = sha256_hex("fault_test_planet");
        WorldManifest m;
        m.genesis = GenesisId::from_spec(spec);
        m.world.id = generate_world_instance_id(res.fault_name);
        m.world.display_name = "故障演练-" + res.fault_name;

        FaultInjector inj;
        std::unique_ptr<WorldDataService> svc;
        if (!WorldDataService::create_world(wdir, m, svc, r_error, &inj)) return false;

        WorldTransaction base_tx;
        base_tx.note = "建立安全基线 rev-2";
        base_tx.island_stock_deltas.push_back({ IslandKey{ 6068, 0 }, "iron_ore", 50 });
        base_tx.put_partitions["works/6068"] = "safe_baseline_payload_v2";
        uint64_t base_rev = 0;
        if (!svc->commit_transaction(base_tx, base_rev, r_error)) return false;
        const std::string base_digest = svc->state().full_digest();

        // 注入故障并尝试提交 rev-3
        inj.arm(fp);
        WorldTransaction bad_tx;
        bad_tx.note = "触发故障的 rev-3";
        bad_tx.island_stock_deltas.push_back({ IslandKey{ 6068, 0 }, "iron_ore", -20 });
        bad_tx.put_partitions["works/6068"] = "new_payload_should_not_partial_commit_v3";
        // 预计算若 rev-3 完整提交成功时的权威摘要，用于校验 TruncateCurrentPointer 前滚后的完整性
        WorldSnapshotState expected_v3 = svc->state();
        expected_v3.island_stocks[IslandKey{ 6068, 0 }]["iron_ore"] -= 20;
        expected_v3.partition_blobs["works/6068"] = sha256_hex("new_payload_should_not_partial_commit_v3");
        const std::string v3_digest = expected_v3.full_digest();
        uint64_t new_rev = 0;
        std::string ferr;
        res.commit_rejected = !svc->commit_transaction(bad_tx, new_rev, ferr);
        res.memory_preserved = (svc->current_revision() == base_rev) &&
                (svc->state().full_digest() == base_digest);

        inj.clear();
        svc.reset();

        // 重新打开并验证恢复结果：只能是完整的旧提交 rev-2 或全部块校验通过的新提交 rev-3
        OpenRecoveryReport rec;
        std::unique_ptr<WorldDataService> reopened;
        std::string oerr;
        res.recovery_ok = WorldDataService::open_world(wdir, reopened, rec, oerr);
        if (res.recovery_ok) {
            const std::string got_digest = reopened->state().full_digest();
            res.rolled_back_to_prev = (reopened->current_revision() == base_rev);
            res.recovered_to_new_complete = (fp == FaultPoint::TruncateCurrentPointer) &&
                    (reopened->current_revision() == base_rev + 1) && (got_digest == v3_digest);
            res.digest_exact_match = (res.rolled_back_to_prev && got_digest == base_digest) ||
                    res.recovered_to_new_complete;
            const bool expect_quarantine = (fp == FaultPoint::TruncateCurrentPointer);
            res.quarantine_recorded = !expect_quarantine || !rec.quarantined_files.empty();
            res.note = rec.message;
        } else {
            res.note = oerr;
        }
        reopened.reset();

        // 验证只读重开不改动磁盘上任何文件
        std::string tree_before, tree_after, terr;
        if (directory_tree_sha256(wdir, tree_before, terr)) {
            OpenRecoveryReport rec2;
            std::unique_ptr<WorldDataService> ro;
            if (WorldDataService::open_world(wdir, ro, rec2, terr)) {
                ro.reset();
                if (directory_tree_sha256(wdir, tree_after, terr)) {
                    res.readonly_reopen_untouched = (tree_before == tree_after);
                }
            }
        }

        res.passed = res.commit_rejected && res.memory_preserved && res.recovery_ok &&
                (res.rolled_back_to_prev || res.recovered_to_new_complete) &&
                res.digest_exact_match &&
                res.quarantine_recorded && res.readonly_reopen_untouched;
        if (res.passed) ++r_report.passed_count;
        r_report.cases.push_back(std::move(res));
    }

    r_report.total_count = static_cast<int>(r_report.cases.size());
    r_report.all_passed = (r_report.passed_count == r_report.total_count);
    return true;
}

} // namespace zhouzhu::world_data
