#include "world_data/world_data_service.h"

#include <algorithm>
#include <cstdio>
#include <queue>
#include <set>
#include <sstream>

#include "world_data/binary_codec.h"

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
    uint64_t ec = 0, tc = 0, evc = 0, pc = 0, mrc = 0;
    cj.get_u64("entity_count", ec);
    cj.get_u64("transit_count", tc);
    cj.get_u64("event_count", evc);
    cj.get_u64("partition_count", pc);
    cj.get_u64("module_record_count", mrc);
    out.entity_count = static_cast<size_t>(ec);
    out.transit_count = static_cast<size_t>(tc);
    out.event_count = static_cast<size_t>(evc);
    out.partition_count = static_cast<size_t>(pc);
    out.module_record_count = static_cast<size_t>(mrc);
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
    j["module_record_count"] = JsonValue::make_int(static_cast<int64_t>(module_record_count));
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

    // 校验所有通用模块存档引用的原生二进制 blob 完整且摘要匹配
    for (const auto &kv : st.module_records) {
        if (kv.second.payload_bytes == 0 && kv.second.payload_sha256.empty()) continue;
        std::string mbytes;
        if (!storage_->read_all(blob_rel_path(kv.second.payload_sha256), mbytes, r_error)) {
            r_error = "模块存档数据块缺失 (" + kv.first + "): " + r_error;
            return false;
        }
        if (mbytes.size() != kv.second.payload_bytes || sha256_hex(mbytes) != kv.second.payload_sha256) {
            r_error = "模块存档数据块校验失败 (" + kv.first + "): " + kv.second.payload_sha256;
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
    cj["module_record_count"] = JsonValue::make_int(static_cast<int64_t>(p_next_state.module_records.size()));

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

    // 通用模块存档记录变更（原生二进制 blob 写入与内容寻址去重，未提及记录原样保留）
    for (const auto &mw : p_tx.put_module_records) {
        ModuleRecordMeta meta = mw.meta;
        if (meta.module_id.empty() || meta.codec_id.empty() || meta.schema_version == 0) {
            r_error = "模块存档元数据不完整（module_id / codec_id / schema_version 必填）";
            return false;
        }
        const std::string rkey = meta.record_key();
        if (mw.raw_bytes.empty() && meta.disposition == ModuleRecordDisposition::DormantClean) {
            meta.payload_sha256.clear();
            meta.payload_bytes = 0;
        } else {
            const std::string sha = sha256_hex(mw.raw_bytes);
            meta.payload_sha256 = sha;
            meta.payload_bytes = static_cast<uint64_t>(mw.raw_bytes.size());
            new_payloads["__mod__:" + rkey] = mw.raw_bytes;
        }
        next.module_records[rkey] = std::move(meta);
    }
    for (const auto &rk : p_tx.delete_module_records) {
        next.module_records.erase(rk);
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

bool WorldDataService::read_module_record(const std::string &p_module_id, const SaveScope &p_scope,
        ModuleRecordView &r_view, std::string &r_error) const {
    const std::string rkey = ModuleRecordMeta::make_record_key(p_module_id, p_scope);
    auto it = state_.module_records.find(rkey);
    if (it == state_.module_records.end()) {
        r_error = "模块存档记录不存在: " + rkey;
        return false;
    }
    ModuleRecordView view;
    view.meta = it->second;
    if (view.meta.payload_bytes == 0 && view.meta.payload_sha256.empty()) {
        r_view = std::move(view);
        return true;
    }
    if (!storage_->read_all(blob_rel_path(view.meta.payload_sha256), view.raw_bytes, r_error)) {
        return false;
    }
    if (view.raw_bytes.size() != view.meta.payload_bytes || sha256_hex(view.raw_bytes) != view.meta.payload_sha256) {
        r_error = "模块存档数据块 SHA-256 校验失败: " + rkey;
        return false;
    }
    r_view = std::move(view);
    return true;
}

std::vector<ModuleRecordMeta> WorldDataService::list_module_records(const std::string &p_module_id_filter) const {
    std::vector<ModuleRecordMeta> out;
    for (const auto &kv : state_.module_records) {
        if (p_module_id_filter.empty() || kv.second.module_id == p_module_id_filter) {
            out.push_back(kv.second);
        }
    }
    return out;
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

    // 复制 base_state 引用的所有分区块与模块存档块
    std::map<std::string, std::string> payloads;
    for (const auto &kv : base_state.partition_blobs) {
        std::string pbytes;
        if (!storage_->read_all(blob_rel_path(kv.second), pbytes, r_error)) {
            return false;
        }
        payloads[kv.first] = std::move(pbytes);
    }
    for (const auto &kv : base_state.module_records) {
        if (kv.second.payload_bytes == 0 && kv.second.payload_sha256.empty()) continue;
        std::string mbytes;
        if (!storage_->read_all(blob_rel_path(kv.second.payload_sha256), mbytes, r_error)) {
            return false;
        }
        payloads["__mod__:" + kv.first] = std::move(mbytes);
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

// ---------------------------------------------------------------- 内置验收：全系统通用模块持久化与 2PC

namespace {

// 模拟纯容器液态水适配器（使用 ZZCW 魔数 + v2 小端二进制 + 拓扑指纹 + IEEE CRC32 + 休眠欠账 settled_at_us）
class MockLiquidWaterParticipant final : public IModuleSaveParticipant {
public:
    static constexpr char kMagic[4] = { 'Z', 'Z', 'C', 'W' };
    struct IslandWater {
        double volume_m3 = 0.0;
        double head_m = 0.0;
        std::string graph_digest;
        WorldTimeUs settled_at_us = 0;
        bool dirty = true;
    };

    std::map<SaveScope, IslandWater> live;
    std::map<SaveScope, IslandWater> staging;
    std::string expected_graph_digest;

    std::string module_id() const override { return "liquid_water"; }
    std::string codec_id() const override { return "zzcw"; }
    uint32_t current_schema_version() const override { return 2; }

    static std::string encode_v2(const IslandWater &iw) {
        BinaryWriter w;
        w.write_header(kMagic, 2);
        w.str(iw.graph_digest);
        w.f64(iw.volume_m3);
        w.f64(iw.head_m);
        w.i64(iw.settled_at_us);
        // 含 '\0' 的原始二进制尾段，验证零 JSON 转义破坏
        const uint8_t zero_tag[4] = { 0x00u, 0xFFu, 0x00u, 0xA5u };
        w.raw(zero_tag, 4);
        w.append_crc32();
        return w.take();
    }

    static bool decode_v2(std::string_view bytes, IslandWater &out, std::string &r_error) {
        BinaryReader r(bytes);
        if (!r.verify_trailing_crc32(r_error)) return false;
        BinaryHeader hdr;
        if (!r.read_header(kMagic, hdr, r_error)) return false;
        if (hdr.format_version != 2) {
            r_error = "液态水 ZZCW 格式版本不是 v2";
            return false;
        }
        uint8_t tag[4] = {};
        if (!r.str(out.graph_digest) ||
                !r.f64_finite(out.volume_m3, r_error) ||
                !r.f64_finite(out.head_m, r_error) ||
                !r.i64(out.settled_at_us) ||
                !r.raw(tag, 4) ||
                !r.expect_eof(r_error)) {
            if (r_error.empty()) r_error = "液态水 ZZCW 载荷截断";
            return false;
        }
        if (tag[0] != 0x00u || tag[1] != 0xFFu || tag[2] != 0x00u || tag[3] != 0xA5u) {
            r_error = "液态水原生二进制含零字节校验失败";
            return false;
        }
        out.dirty = false;
        return true;
    }

    bool collect_save_records(const SaveContext &, std::vector<ModuleRecordWrite> &r_writes,
            std::vector<SaveScope> &, std::string &) const override {
        for (const auto &kv : live) {
            if (!kv.second.dirty) continue;
            ModuleRecordWrite w;
            w.meta.module_id = module_id();
            w.meta.scope = kv.first;
            w.meta.codec_id = codec_id();
            w.meta.schema_version = current_schema_version();
            w.meta.dependency_digest = kv.second.graph_digest;
            w.meta.settled_at_us = kv.second.settled_at_us;
            w.meta.disposition = ModuleRecordDisposition::AuthoritativeSnapshot;
            w.raw_bytes = encode_v2(kv.second);
            r_writes.push_back(std::move(w));
        }
        return true;
    }

    bool prepare_load(const LoadContext &, const std::vector<ModuleRecordView> &p_records,
            std::string &r_error) override {
        staging.clear();
        for (const auto &rv : p_records) {
            IslandWater iw;
            if (!decode_v2(rv.raw_bytes, iw, r_error)) return false;
            if (!expected_graph_digest.empty() && iw.graph_digest != expected_graph_digest) {
                r_error = "液态水拓扑依赖指纹不匹配，拒绝套用存档";
                return false;
            }
            staging[rv.meta.scope] = std::move(iw);
        }
        return true;
    }

    void commit_loaded() noexcept override {
        for (auto &kv : staging) live[kv.first] = std::move(kv.second);
        staging.clear();
    }

    void abort_load() noexcept override { staging.clear(); }
};

class MockSimpleModuleParticipant final : public IModuleSaveParticipant {
public:
    std::string id;
    std::string codec;
    std::string live_payload;
    std::string staging_payload;
    bool dirty = true;

    MockSimpleModuleParticipant(std::string p_id, std::string p_codec, std::string p_payload) :
            id(std::move(p_id)), codec(std::move(p_codec)), live_payload(std::move(p_payload)) {}

    std::string module_id() const override { return id; }
    std::string codec_id() const override { return codec; }
    uint32_t current_schema_version() const override { return 1; }

    bool collect_save_records(const SaveContext &p_ctx, std::vector<ModuleRecordWrite> &r_writes,
            std::vector<SaveScope> &, std::string &) const override {
        if (!dirty) return true;
        ModuleRecordWrite w;
        w.meta.module_id = id;
        w.meta.scope = SaveScope::global();
        w.meta.codec_id = codec;
        w.meta.schema_version = 1;
        w.meta.settled_at_us = p_ctx.world_time_us;
        w.raw_bytes = live_payload;
        r_writes.push_back(std::move(w));
        return true;
    }

    bool prepare_load(const LoadContext &, const std::vector<ModuleRecordView> &p_records,
            std::string &) override {
        staging_payload.clear();
        if (!p_records.empty()) staging_payload = p_records.back().raw_bytes;
        return true;
    }

    void commit_loaded() noexcept override {
        live_payload = std::move(staging_payload);
        staging_payload.clear();
        dirty = false;
    }

    void abort_load() noexcept override { staging_payload.clear(); }
};

} // namespace

bool run_module_persistence_check(const fs::path &p_work_dir,
        ModulePersistenceCheckReport &r_report, std::string &r_error) {
    r_report = ModulePersistenceCheckReport{};
    std::error_code ec;
    fs::remove_all(p_work_dir, ec);
    fs::create_directories(p_work_dir, ec);

    auto record = [&](const std::string &name, bool ok, const std::string &detail) {
        r_report.items.push_back(ModulePersistenceCheckItem{ name, ok, detail });
        if (ok) ++r_report.passed_count;
    };

    NaturalBaselineSpec spec;
    spec.seed = 42;
    spec.planet_digest = sha256_hex("mod_persist_planet");
    WorldManifest m;
    m.genesis = GenesisId::from_spec(spec);
    m.world.id = generate_world_instance_id("mod_persist");
    m.world.display_name = "多模块持久化验收世界";

    std::unique_ptr<WorldDataService> svc;
    if (!WorldDataService::create_world(p_work_dir / "world", m, svc, r_error)) return false;

    const std::string graph_fp = sha256_hex("graph_6068_v2");
    const SaveScope isl0 = SaveScope::island(6068, 0);
    const SaveScope isl1 = SaveScope::island(6068, 1);

    MockLiquidWaterParticipant water;
    water.expected_graph_digest = graph_fp;
    water.live[isl0] = { 728500.123456789, 26.015625, graph_fp, 0, true };
    water.live[isl1] = { 12345.678901234, 14.5, graph_fp, 0, true };
    MockSimpleModuleParticipant solid("solid_mechanics", "zsol", std::string("SOLID\0V1", 8));
    MockSimpleModuleParticipant settle("settlement", "zset", "SETTLE_V1");

    WorldSaveCoordinator coord;
    if (!coord.register_participant(&water, r_error) ||
            !coord.register_participant(&solid, r_error) ||
            !coord.register_participant(&settle, r_error)) {
        return false;
    }

    // 1. 多模块原子提交 + 原生含 '\0' 二进制 0 ULP 往返 + 未改 blob 去重
    uint64_t rev2 = 0;
    const bool s1_ok = coord.save_all(*svc, "多模块初始快照", rev2, r_error);
    const std::string water_sha_before = svc->state().module_records.at("liquid_water::island/6068/0").payload_sha256;
    const std::string solid_sha_before = svc->state().module_records.at("solid_mechanics::global").payload_sha256;
    water.live[isl0].dirty = false;
    water.live[isl1].dirty = false;
    solid.dirty = false;
    settle.live_payload = "SETTLE_V2";
    uint64_t rev3 = 0;
    const bool s2_ok = s1_ok && coord.save_all(*svc, "仅聚落增量保存", rev3, r_error);
    const bool dedup_ok = s2_ok &&
            svc->state().module_records.at("liquid_water::island/6068/0").payload_sha256 == water_sha_before &&
            svc->state().module_records.at("solid_mechanics::global").payload_sha256 == solid_sha_before;

    MockLiquidWaterParticipant w_reload;
    w_reload.expected_graph_digest = graph_fp;
    MockSimpleModuleParticipant s_reload("solid_mechanics", "zsol", "");
    MockSimpleModuleParticipant p_reload("settlement", "zset", "");
    WorldSaveCoordinator c_reload;
    std::string lerr;
    c_reload.register_participant(&w_reload, lerr);
    c_reload.register_participant(&s_reload, lerr);
    c_reload.register_participant(&p_reload, lerr);
    const bool load_ok = c_reload.load_all(*svc, lerr);
    const bool exact_0ulp = load_ok &&
            double_to_bits(w_reload.live[isl0].volume_m3) == double_to_bits(728500.123456789) &&
            s_reload.live_payload == std::string("SOLID\0V1", 8) &&
            p_reload.live_payload == "SETTLE_V2";
    record("multi_module_atomic_0ulp_and_dedup", dedup_ok && exact_0ulp,
            exact_0ulp ? "3 模块原子提交、0 ULP 含零字节往返、未改块去重复用均通过" : lerr);

    // 2. 2PC 原子回滚：液态水依赖指纹错配 -> solid/settlement 运行态零污染
    MockLiquidWaterParticipant w_bad;
    w_bad.expected_graph_digest = sha256_hex("WRONG_GRAPH");
    MockSimpleModuleParticipant s_keep("solid_mechanics", "zsol", "KEEP_SOLID");
    MockSimpleModuleParticipant p_keep("settlement", "zset", "KEEP_SETTLE");
    WorldSaveCoordinator c_bad;
    c_bad.register_participant(&s_keep, lerr);
    c_bad.register_participant(&p_keep, lerr);
    c_bad.register_participant(&w_bad, lerr);
    const bool bad_rejected = !c_bad.load_all(*svc, lerr);
    const bool no_partial_apply = bad_rejected &&
            s_keep.live_payload == "KEEP_SOLID" && p_keep.live_payload == "KEEP_SETTLE";
    record("two_phase_load_rollback", no_partial_apply,
            no_partial_apply ? "液态水指纹错配导致全员 abort，其余模块运行态零污染" : lerr);

    // 3. 未挂载模块记录保全：仅注册 settlement 并提交新版本，liquid_water/solid 记录不丢
    MockSimpleModuleParticipant p_only("settlement", "zset", "SETTLE_V3");
    WorldSaveCoordinator c_only;
    c_only.register_participant(&p_only, lerr);
    uint64_t rev4 = 0;
    const bool partial_save_ok = c_only.save_all(*svc, "仅聚落参与者保存", rev4, lerr);
    const bool unmounted_preserved = partial_save_ok &&
            svc->state().module_records.count("liquid_water::island/6068/0") == 1 &&
            svc->state().module_records.count("solid_mechanics::global") == 1 &&
            svc->state().module_records.at("liquid_water::island/6068/0").payload_sha256 == water_sha_before;
    record("unmounted_modules_preserved", unmounted_preserved,
            unmounted_preserved ? "未挂载模块记录及原生二进制 blob 完整保留" : lerr);

    // 4. 休眠欠账 + 第十年按需单岛 load_scope
    AdvanceStats adv;
    const WorldTimeUs t10y = 3650LL * kUsPerDay;
    const bool adv_ok = svc->advance_time_to(t10y, adv, lerr, true);
    MockLiquidWaterParticipant w_lazy;
    w_lazy.expected_graph_digest = graph_fp;
    WorldSaveCoordinator c_lazy;
    c_lazy.register_participant(&w_lazy, lerr);
    const bool lazy_ok = adv_ok && c_lazy.load_scope(*svc, "liquid_water", isl1, lerr) &&
            w_lazy.live.count(isl1) == 1 && w_lazy.live.count(isl0) == 0 &&
            w_lazy.live[isl1].settled_at_us == 0 && svc->state().world_time_us == t10y;
    if (lazy_ok) {
        // 模拟模块快进 10 年后回存 settled_at_us = t10y
        w_lazy.live[isl1].settled_at_us = t10y;
        w_lazy.live[isl1].dirty = true;
        uint64_t rev_caught = 0;
        c_lazy.save_all(*svc, "乙岛补演10年后落账", rev_caught, lerr);
    }
    const bool caught_ok = lazy_ok &&
            svc->state().module_records.at("liquid_water::island/6068/1").settled_at_us == t10y;
    record("dormant_island_lazy_load_scope", caught_ok,
            caught_ok ? "10年零写入休眠岛按需单岛加载读回欠账 t=0，补演后落账 t=10y" : lerr);

    // 5. 格式版本链式迁移 (v1 -> v2) 与未知高版本 (v99) 拒收
    BinaryWriter v1w;
    v1w.write_header(MockLiquidWaterParticipant::kMagic, 1);
    v1w.str(graph_fp);
    v1w.f64(500.25);
    v1w.f64(3.5);
    v1w.append_crc32();
    const SaveScope isl2 = SaveScope::island(6068, 2);
    WorldTransaction v1_tx;
    v1_tx.note = "写入旧版 v1 液态水记录";
    ModuleRecordWrite mw_v1;
    mw_v1.meta.module_id = "liquid_water";
    mw_v1.meta.scope = isl2;
    mw_v1.meta.codec_id = "zzcw";
    mw_v1.meta.schema_version = 1;
    mw_v1.meta.dependency_digest = graph_fp;
    mw_v1.raw_bytes = v1w.take();
    v1_tx.put_module_records.push_back(std::move(mw_v1));
    uint64_t rev_v1 = 0;
    const bool w_v1_ok = svc->commit_transaction(v1_tx, rev_v1, lerr);

    MockLiquidWaterParticipant w_mig;
    w_mig.expected_graph_digest = graph_fp;
    WorldSaveCoordinator c_mig;
    c_mig.register_participant(&w_mig, lerr);
    c_mig.migrations().register_migration("liquid_water", "zzcw", 1, 2,
            [](std::string_view old_b, std::string &new_b, std::string &err) -> bool {
                BinaryReader r(old_b);
                if (!r.verify_trailing_crc32(err)) return false;
                BinaryHeader hdr;
                if (!r.read_header(MockLiquidWaterParticipant::kMagic, hdr, err) || hdr.format_version != 1) return false;
                MockLiquidWaterParticipant::IslandWater iw;
                if (!r.str(iw.graph_digest) || !r.f64_finite(iw.volume_m3, err) ||
                        !r.f64_finite(iw.head_m, err) || !r.expect_eof(err)) {
                    return false;
                }
                iw.settled_at_us = 0;
                new_b = MockLiquidWaterParticipant::encode_v2(iw);
                return true;
            });
    const bool mig_ok = w_v1_ok && c_mig.load_scope(*svc, "liquid_water", isl2, lerr) &&
            double_to_bits(w_mig.live[isl2].volume_m3) == double_to_bits(500.25);

    // 写入未知高版本 v99 并验证拒收
    WorldTransaction v99_tx;
    ModuleRecordWrite mw_v99;
    mw_v99.meta.module_id = "liquid_water";
    mw_v99.meta.scope = SaveScope::island(6068, 99);
    mw_v99.meta.codec_id = "zzcw";
    mw_v99.meta.schema_version = 99;
    mw_v99.raw_bytes = "future";
    v99_tx.put_module_records.push_back(std::move(mw_v99));
    uint64_t rev_v99 = 0;
    svc->commit_transaction(v99_tx, rev_v99, lerr);
    const bool v99_rejected = !c_mig.load_scope(*svc, "liquid_water", SaveScope::island(6068, 99), lerr);
    record("schema_migration_and_future_reject", mig_ok && v99_rejected,
            (mig_ok && v99_rejected) ? "v1->v2 内存无损升级通过，未知高版本 v99 严格拒收" : lerr);

    // 6. fork_experiment 完整复制模块二进制 blob 且互不污染
    std::unique_ptr<WorldDataService> forked;
    const bool fork_ok = svc->fork_experiment(p_work_dir / "forked", rev3, "模块分支", forked, lerr);
    ModuleRecordView fview;
    const bool fork_blob_ok = fork_ok &&
            forked->read_module_record("liquid_water", isl0, fview, lerr) &&
            fview.meta.payload_sha256 == water_sha_before;
    record("fork_copies_module_blobs", fork_blob_ok,
            fork_blob_ok ? "实验分支完整复制所有原生二进制模块块且与原世界隔离" : lerr);

    r_report.total_count = static_cast<int>(r_report.items.size());
    r_report.all_passed = (r_report.passed_count == r_report.total_count);
    return true;
}

} // namespace zhouzhu::world_data
