// 世界数据管理独立核心服务单元测试（纯 C++17，仅链接 zhouzhu_world_data）。
// 覆盖 W1 身份隔离、W2 原子提交与故障注入、可重建缓存、W4 稳定实体与三路径等价、W5 旧档只读副本迁移。

#include <chrono>
#include <cstdint>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

#include "world_data/binary_codec.h"
#include "world_data/crypto_json.h"
#include "world_data/legacy_importer.h"
#include "world_data/module_persistence.h"
#include "world_data/storage_backend.h"
#include "world_data/world_data_service.h"
#include "world_data/world_identity.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <process.h>
#include <windows.h>
#endif

namespace fs = std::filesystem;
using namespace zhouzhu::world_data;

namespace {

int g_failures = 0;

void fail_check(const char *expr, int line, const std::string &detail) {
    ++g_failures;
    std::cerr << "[FAIL] 行 " << line << ": " << expr;
    if (!detail.empty()) std::cerr << " | " << detail;
    std::cerr << "\n";
}

#define WD_CHECK(cond, msg)                                                                          \
    do {                                                                                             \
        if (!(cond)) {                                                                               \
            fail_check(#cond, __LINE__, (msg));                                                      \
            return false;                                                                            \
        }                                                                                            \
    } while (0)

struct TempDir {
    fs::path path;
    explicit TempDir(const std::string &tag) {
        const auto ns = std::chrono::steady_clock::now().time_since_epoch().count();
#ifdef _WIN32
        const unsigned long pid = static_cast<unsigned long>(_getpid());
#else
        const unsigned long pid = 0ul;
#endif
        path = fs::temp_directory_path() / ("zhouzhu_wd_" + tag + "_" + std::to_string(pid) + "_" + std::to_string(ns));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

bool write_text(const fs::path &p, const std::string &text) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
    return ofs.good();
}

WorldManifest make_test_manifest(const NaturalBaselineSpec &spec, const std::string &name) {
    WorldManifest m;
    m.genesis = GenesisId::from_spec(spec);
    m.world.id = generate_world_instance_id(name);
    m.world.display_name = name;
    return m;
}

// 1. W1 三层身份与双世界隔离 + 跨版本拒收
bool test_w1_identity_and_isolation() {
    TempDir tmp("w1_id");
    NaturalBaselineSpec spec;
    spec.seed = 42;
    spec.generator_version = "absorbed-modular";
    spec.layout_revision = 3;
    spec.config_sha1 = sha256_hex("cfg_v3");
    spec.island_sha1 = sha256_hex("isl_6068");
    spec.planet_digest = sha256_hex("planet_42");
    spec.grid_origin_x = -128.0;
    spec.grid_origin_z = -64.0;
    spec.grid_step_m = 1.0;

    std::unique_ptr<WorldDataService> wa, wb;
    std::string err;
    WD_CHECK(WorldDataService::create_world(tmp.path / "world_a", make_test_manifest(spec, "世界甲"), wa, err), err);
    WD_CHECK(WorldDataService::create_world(tmp.path / "world_b", make_test_manifest(spec, "世界乙"), wb, err), err);

    WD_CHECK(wa->manifest().genesis.fingerprint == wb->manifest().genesis.fingerprint, "同开局 GenesisId 应一致");
    WD_CHECK(wa->manifest().world.id != wb->manifest().world.id, "独立世界 WorldId 必须不同");

    // 互不污染验证
    WorldTransaction tx;
    tx.note = "仅世界甲新增矿石";
    tx.island_stock_deltas.push_back({ IslandKey{ 6068, 0 }, "iron_ore", 99 });
    uint64_t rev = 0;
    WD_CHECK(wa->commit_transaction(tx, rev, err), err);
    WD_CHECK(wa->state().get_stock(IslandKey{ 6068, 0 }, "iron_ore") == 99, "世界甲应为 99");
    WD_CHECK(wb->state().get_stock(IslandKey{ 6068, 0 }, "iron_ore") == 0, "世界乙不得受影响");

    // 目录改名后身份不变
    const std::string id_before = wb->manifest().world.id;
    const std::string gen_before = wb->manifest().genesis.fingerprint;
    wb.reset();
    fs::rename(tmp.path / "world_b", tmp.path / "world_b_renamed");
    OpenRecoveryReport rec;
    WD_CHECK(WorldDataService::open_world(tmp.path / "world_b_renamed", wb, rec, err), err);
    WD_CHECK(wb->manifest().world.id == id_before && wb->manifest().genesis.fingerprint == gen_before, "目录改名不应改变世界身份");

    // 跨版本 / 改配置 / 改网格原点拒收
    std::string reason;
    WD_CHECK(wa->verify_natural_source(spec, reason), "相同天然基线应通过");
    auto bad_ver = spec;
    bad_ver.generator_version = "future-v99";
    WD_CHECK(!wa->verify_natural_source(bad_ver, reason) && !reason.empty(), "不同生成器版本必须拒收");
    auto bad_cfg = spec;
    bad_cfg.config_sha1 = sha256_hex("cfg_other");
    WD_CHECK(!wa->verify_natural_source(bad_cfg, reason), "不同 config_sha1 必须拒收");
    auto bad_origin = spec;
    bad_origin.grid_origin_x = -256.0;
    WD_CHECK(!wa->verify_natural_source(bad_origin, reason), "不同网格原点必须拒收");

    // JSON SHA-256 篡改检测
    std::string mtext;
    std::ifstream ifs(tmp.path / "world_a" / "manifest.json", std::ios::binary);
    mtext.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
    ifs.close();
    const auto pos = mtext.find("\"layout_revision\": 3");
    WD_CHECK(pos != std::string::npos, "manifest 应包含 layout_revision");
    mtext.replace(pos, 20, "\"layout_revision\": 4");
    WD_CHECK(write_text(tmp.path / "world_a" / "manifest.json", mtext), "写入篡改 manifest 失败");
    std::unique_ptr<WorldDataService> tampered;
    WD_CHECK(!WorldDataService::open_world(tmp.path / "world_a", tampered, rec, err), "篡改基线规格必须被指纹校验拒收");
    return true;
}

// 2. W2 原子事务、内容去重与读档永不消费原档
bool test_w2_transactions_dedup_and_readonly_open() {
    TempDir tmp("w2_tx");
    NaturalBaselineSpec spec;
    spec.seed = 7;
    spec.planet_digest = sha256_hex("planet_7");

    std::unique_ptr<WorldDataService> svc;
    std::string err;
    WD_CHECK(WorldDataService::create_world(tmp.path / "w", make_test_manifest(spec, "事务世界"), svc, err), err);

    WorldTransaction tx1;
    tx1.note = "初始分区与矿点";
    tx1.put_partitions["terrain_edits/6068"] = std::string(1024, 'T');
    tx1.put_partitions["works/6068"] = std::string(512, 'W');
    tx1.island_stock_deltas.push_back({ IslandKey{ 6068, 0 }, "iron_ore", 20 });
    uint64_t r2 = 0;
    WD_CHECK(svc->commit_transaction(tx1, r2, err), err);
    const std::string terrain_blob_r2 = svc->state().partition_blobs.at("terrain_edits/6068");

    // 仅改 works/6068，terrain_edits/6068 必须复用原 blob
    WorldTransaction tx2;
    tx2.note = "仅更新营造分区";
    tx2.put_partitions["works/6068"] = std::string(512, 'X');
    uint64_t r3 = 0;
    WD_CHECK(svc->commit_transaction(tx2, r3, err), err);
    WD_CHECK(svc->state().partition_blobs.at("terrain_edits/6068") == terrain_blob_r2, "未变分区应复用相同 blob SHA-256");

    // 负库存事务必须整笔拒绝且不改变状态
    WorldTransaction bad_tx;
    bad_tx.note = "尝试超额扣矿";
    bad_tx.island_stock_deltas.push_back({ IslandKey{ 6068, 0 }, "iron_ore", -100 });
    bad_tx.put_partitions["works/6068"] = "SHOULD_NOT_COMMIT";
    uint64_t r_bad = 0;
    WD_CHECK(!svc->commit_transaction(bad_tx, r_bad, err), "超额扣库存事务必须拒绝");
    WD_CHECK(svc->current_revision() == r3, "拒绝后 revision 必须不变");
    std::string works_now;
    WD_CHECK(svc->read_partition_bytes("works/6068", works_now, err) && works_now == std::string(512, 'X'), "拒绝后分区内容必须不变");

    svc.reset();

    // 连续 5 次只读打开：全目录字节 SHA-256 必须 100% 不变
    std::string tree0;
    WD_CHECK(directory_tree_sha256(tmp.path / "w", tree0, err), err);
    for (int i = 0; i < 5; ++i) {
        std::unique_ptr<WorldDataService> ro;
        OpenRecoveryReport rec;
        WD_CHECK(WorldDataService::open_world(tmp.path / "w", ro, rec, err) && !rec.rolled_back, err);
        ro.reset();
        std::string tree_i;
        WD_CHECK(directory_tree_sha256(tmp.path / "w", tree_i, err), err);
        WD_CHECK(tree_i == tree0, "只读读档严禁修改或清空原存档");
    }
    return true;
}

// 3. W2 6 环节故障注入与断电恢复
bool test_w2_fault_injection_suite() {
    TempDir tmp("w2_faults");
    FaultInjectionSuiteReport report;
    std::string err;
    WD_CHECK(run_fault_injection_suite(tmp.path / "faults", report, err), err);
    WD_CHECK(report.total_count == 6 && report.passed_count == 6 && report.all_passed,
            "6 项故障注入未全部通过: " + dump_json(report.to_json(), false));
    std::cout << "[INFO] fault_injection_suite: " << report.passed_count << "/" << report.total_count << " passed\n";
    return true;
}

// 4. W2 可重建缓存隔离
bool test_w2_rebuildable_cache_isolation() {
    TempDir tmp("w2_cache");
    NaturalBaselineSpec spec;
    spec.seed = 99;
    spec.planet_digest = sha256_hex("planet_99");
    std::unique_ptr<WorldDataService> svc;
    std::string err;
    WD_CHECK(WorldDataService::create_world(tmp.path / "w", make_test_manifest(spec, "缓存隔离"), svc, err, nullptr, 1000), err);

    const std::string auth_digest = svc->state().full_digest();
    std::vector<std::string> evicted;
    WD_CHECK(svc->cache().put("k1", std::string(400, '1'), true, evicted, err), err);
    WD_CHECK(svc->cache().put("k2", std::string(400, '2'), false, evicted, err), err);
    WD_CHECK(svc->cache().put("k3", std::string(400, '3'), false, evicted, err), err);
    WD_CHECK(evicted.size() == 1 && evicted[0] == "k2", "应淘汰未 pinned 的最旧缓存 k2");

    std::string dummy;
    WD_CHECK(svc->cache().get("k1", dummy), "pinned 的 k1 必须保留");
    svc->cache().clear();
    WD_CHECK(svc->cache().entry_count() == 0 && !svc->cache().get("k1", dummy), "清空缓存后缓存项应清空");

    svc.reset();
    std::unique_ptr<WorldDataService> reopened;
    OpenRecoveryReport rec;
    WD_CHECK(WorldDataService::open_world(tmp.path / "w", reopened, rec, err), err);
    WD_CHECK(reopened->state().full_digest() == auth_digest, "清空全部缓存不得影响世界权威状态");
    return true;
}

// 5. W4 实体稳定身份、跨岛移动与天然对象墓碑防复生
bool test_w4_entity_identity_and_tombstone() {
    TempDir tmp("w4_ent");
    NaturalBaselineSpec spec;
    spec.seed = 123;
    spec.planet_digest = sha256_hex("planet_123");
    std::unique_ptr<WorldDataService> svc;
    std::string err;
    WD_CHECK(WorldDataService::create_world(tmp.path / "w", make_test_manifest(spec, "实体测试"), svc, err), err);

    WorldTransaction tx1;
    tx1.note = "创建天然矿脉与木箱";
    EntityRecord vein;
    vein.kind = "iron_vein";
    vein.is_natural = true;
    vein.natural_key = "6068:0:vein:7";
    vein.location = SpatialAddress{ 6068, 0, 12.345678901234567, 5.1, -99.876543210987654 };
    tx1.create_entities.push_back(vein);

    EntityRecord chest;
    chest.kind = "chest";
    chest.location = SpatialAddress{ 6068, 1, 1.0, 2.0, 3.0 };
    tx1.create_entities.push_back(chest);

    EntityRecord ore;
    ore.kind = "ore_chunk";
    ore.location = SpatialAddress{ 6068, 0, 12.3, 5.1, -99.8 };
    ore.stocks["iron_ore"] = 3;
    tx1.create_entities.push_back(ore);

    uint64_t r2 = 0;
    WD_CHECK(svc->commit_transaction(tx1, r2, err), err);

    const uint64_t vein_id = 1, chest_id = 2, ore_id = 3;
    const double exact_x = svc->state().entities.at(vein_id).location.x;

    // 采空天然矿脉打墓碑 + 将矿石移至乙岛并交由木箱持有
    WorldTransaction tx2;
    tx2.note = "采空矿脉并跨岛转移矿石";
    tx2.tombstone_entities.push_back(vein_id);
    tx2.move_entities.push_back({ ore_id, SpatialAddress{ 6068, 1, 1.0, 2.0, 3.0 }, chest_id, true });
    uint64_t r3 = 0;
    WD_CHECK(svc->commit_transaction(tx2, r3, err), err);

    // 尝试重建已墓碑的天然对象必须被拒收
    WorldTransaction revive_tx;
    revive_tx.create_entities.push_back(vein);
    uint64_t r_bad = 0;
    WD_CHECK(!svc->commit_transaction(revive_tx, r_bad, err), "已墓碑天然对象严禁重建复生");

    svc.reset();
    std::unique_ptr<WorldDataService> reopened;
    OpenRecoveryReport rec;
    WD_CHECK(WorldDataService::open_world(tmp.path / "w", reopened, rec, err), err);
    WD_CHECK(reopened->state().entities.at(vein_id).tombstoned, "矿脉墓碑跨重启必须保留");
    WD_CHECK(double_to_bits(reopened->state().entities.at(vein_id).location.x) == double_to_bits(exact_x),
            "双精度坐标必须 0 ULP 无损往返");
    WD_CHECK(reopened->state().entities.at(ore_id).location.island_id == 1 &&
                    reopened->state().entities.at(ore_id).holder_entity_id == chest_id,
            "跨岛转移后的实体位置与持有关系必须延续");
    return true;
}

// 6. W4 第三年跨岛转运 + 第十年首访乙岛三路径任意时刻等价
bool test_w4_cross_island_equivalence() {
    TempDir tmp("w4_eq");
    CrossIslandEquivalenceReport report;
    std::string err;
    WD_CHECK(run_cross_island_equivalence_check(tmp.path / "eq", report, err), err);
    WD_CHECK(report.consistent, "跨岛三路径等价失败: " + report.first_divergence);
    WD_CHECK(report.checkpoints.size() == 5, "应记录 5 个检查点");
    const auto &last = report.checkpoints.back();
    WD_CHECK(last.stock_a == 0 && last.stock_b == 6 && last.stock_c == 4 && last.in_transit == 0,
            "第十年终态应为 甲0/乙6/丙4/在途0");
    std::cout << "[INFO] cross_island_equivalence: consistent=true checkpoints=" << report.checkpoints.size() << "\n";
    return true;
}

// 7. 独立实验副本隔离（从历史提交派生）
bool test_fork_experiment_isolation() {
    TempDir tmp("fork");
    NaturalBaselineSpec spec;
    spec.seed = 42;
    spec.planet_digest = sha256_hex("planet_fork");
    std::unique_ptr<WorldDataService> orig;
    std::string err;
    WD_CHECK(WorldDataService::create_world(tmp.path / "orig", make_test_manifest(spec, "正式世界"), orig, err), err);

    WorldTransaction tx2;
    tx2.island_stock_deltas.push_back({ IslandKey{ 6068, 0 }, "millet", 50 });
    uint64_t r2 = 0;
    WD_CHECK(orig->commit_transaction(tx2, r2, err), err);
    const std::string orig_digest_r2 = orig->state().full_digest();

    WorldTransaction tx3;
    tx3.island_stock_deltas.push_back({ IslandKey{ 6068, 0 }, "millet", 25 });
    uint64_t r3 = 0;
    WD_CHECK(orig->commit_transaction(tx3, r3, err), err);
    const std::string orig_digest_r3 = orig->state().full_digest();

    std::unique_ptr<WorldDataService> exp;
    WD_CHECK(orig->fork_experiment(tmp.path / "exp", r2, "分支实验", exp, err), err);
    WD_CHECK(exp->manifest().world.is_experiment, "派生实例必须标记 is_experiment");
    WD_CHECK(exp->manifest().world.parent_world_id == orig->manifest().world.id &&
                    exp->manifest().world.parent_revision == r2,
            "派生实例必须准确记录父世界与父版本");
    WD_CHECK(exp->state().full_digest() == orig_digest_r2, "派生初态应与 rev-2 一致");

    AdvanceStats adv;
    WD_CHECK(exp->advance_time_to(365LL * kUsPerDay, adv, err, true), err);
    WD_CHECK(orig->state().full_digest() == orig_digest_r3, "实验修改不得影响原世界");
    return true;
}

// 8. W5 旧存档只读副本迁移
bool test_w5_legacy_migration() {
    TempDir tmp("w5_legacy");
    const fs::path legacy = tmp.path / "legacy_save";
    WD_CHECK(write_text(legacy / "world.json", "{\"name\":\"旧世界样本\",\"seed\":42,\"mode\":\"survival\"}"), "写入旧 world.json 失败");
    WD_CHECK(write_text(legacy / "planet" / "config.tsv", "natural.version\t1\n"), "写入旧 config.tsv 失败");
    WD_CHECK(write_text(legacy / "memory" / "6068.txt", "# old memory\nledgers_at\t12.5\nworld\t0\n"), "写入旧 memory 失败");
    WD_CHECK(write_text(legacy / "works" / "6068.txt", "# old works\nstructures\t0\n"), "写入旧 works 失败");

    LegacyMigrationReport report;
    std::string err;
    WD_CHECK(import_legacy_world_copy(legacy, tmp.path / "migrated_world", report, err), err);
    WD_CHECK(report.source_untouched && report.source_tree_sha256_before == report.source_tree_sha256_after,
            "源旧存档目录必须逐字节未变");
    WD_CHECK(!report.missing_fields.empty(), "必须显式标注旧存档缺失字段");
    WD_CHECK(report.imported_partitions.size() == 3, "应迁移 meta/memory/works 3 个分区");

    // 损坏旧档拒收
    const fs::path bad_legacy = tmp.path / "bad_legacy";
    WD_CHECK(write_text(bad_legacy / "world.json", "{broken json"), "写入损坏旧档失败");
    LegacyMigrationReport bad_report;
    WD_CHECK(!import_legacy_world_copy(bad_legacy, tmp.path / "bad_out", bad_report, err), "损坏旧存档必须拒收");
    return true;
}

// 9. 通用二进制编解码底座（0 ULP / 含 '\0' / CRC32 / NaN 拒收 / 越界保护）
bool test_binary_codec_roundtrip_and_bounds() {
    BinaryWriter w;
    const char magic[4] = { 'Z', 'Z', 'C', 'W' };
    w.write_header(magic, 2, 7);
    w.b8(true);
    w.i32(-123456);
    w.u64(0xFEDCBA9876543210ull);
    const double exact_d = 123456.78901234567;
    WD_CHECK(w.f64_finite(exact_d), "有限 double 写入失败");
    WD_CHECK(!w.f64_finite(std::numeric_limits<double>::quiet_NaN()), "应拒绝写入 NaN");
    const std::string bin_payload("abc\0def\xff\0xyz", 11);
    WD_CHECK(w.bytes(bin_payload), "原生含零字节串写入失败");
    w.append_crc32();

    const std::string encoded = w.take();
    BinaryReader r(encoded);
    std::string err;
    WD_CHECK(r.verify_trailing_crc32(err), err);
    BinaryHeader hdr;
    WD_CHECK(r.read_header(magic, hdr, err) && hdr.format_version == 2 && hdr.flags == 7, err);
    bool bv = false;
    int32_t iv = 0;
    uint64_t uv = 0;
    double dv = 0.0;
    std::string out_bin;
    WD_CHECK(r.b8(bv) && bv && r.i32(iv) && iv == -123456 && r.u64(uv) && uv == 0xFEDCBA9876543210ull, "标量读回不一致");
    WD_CHECK(r.f64_finite(dv, err) && double_to_bits(dv) == double_to_bits(exact_d), "f64 必须 0 ULP 精确往返");
    WD_CHECK(r.bytes(out_bin) && out_bin == bin_payload, "原生含零字节串读回不一致");
    WD_CHECK(r.expect_eof(err), err);

    // 位翻转必须被 CRC32 检出
    std::string corrupted = encoded;
    corrupted[corrupted.size() / 2] ^= 0x01;
    BinaryReader rc(corrupted);
    WD_CHECK(!rc.verify_trailing_crc32(err), "CRC32 必须检出字节翻转");

    // 畸形超大长度必须被拒收（防 OOM）
    BinaryWriter badw;
    badw.u32(0xFFFFFFFFu);
    BinaryReader badr(badw.view());
    std::string tmp_s;
    WD_CHECK(!badr.bytes(tmp_s, 1024), "超大长度声明必须被拒收");

    // 尾随多余字节必须被 expect_eof 拒收
    BinaryWriter trail;
    trail.write_header(magic, 2);
    trail.u8(42);
    trail.append_crc32();
    BinaryReader tr(trail.view());
    WD_CHECK(tr.verify_trailing_crc32(err) && tr.read_header(magic, hdr, err), err);
    WD_CHECK(!tr.expect_eof(err), "未解析的尾随字节必须被拒收");
    return true;
}

// 10. 多模块原生二进制序列化、2PC 回滚、休眠欠账按需加载、格式迁移与实验分支隔离
bool test_module_persistence_multi_module_2pc_and_migration() {
    TempDir tmp("mod_persist");
    ModulePersistenceCheckReport report;
    std::string err;
    WD_CHECK(run_module_persistence_check(tmp.path / "mp", report, err), err);
    WD_CHECK(report.total_count == 6 && report.passed_count == 6 && report.all_passed,
            "多模块持久化验收未全过: " + dump_json(report.to_json(), false));
    std::cout << "[INFO] module_persistence_check: " << report.passed_count << "/" << report.total_count << " passed\n";
    return true;
}

struct TestCase {
    const char *name;
    std::function<bool()> fn;
};

} // namespace

int main() {
#ifdef _WIN32
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    SetConsoleOutputCP(CP_UTF8);
#endif
    const std::vector<TestCase> cases = {
        { "w1_identity_and_isolation", test_w1_identity_and_isolation },
        { "w2_transactions_dedup_and_readonly_open", test_w2_transactions_dedup_and_readonly_open },
        { "w2_fault_injection_suite", test_w2_fault_injection_suite },
        { "w2_rebuildable_cache_isolation", test_w2_rebuildable_cache_isolation },
        { "w4_entity_identity_and_tombstone", test_w4_entity_identity_and_tombstone },
        { "w4_cross_island_equivalence", test_w4_cross_island_equivalence },
        { "fork_experiment_isolation", test_fork_experiment_isolation },
        { "w5_legacy_migration", test_w5_legacy_migration },
        { "binary_codec_roundtrip_and_bounds", test_binary_codec_roundtrip_and_bounds },
        { "module_persistence_multi_module_2pc_and_migration", test_module_persistence_multi_module_2pc_and_migration },
    };

    int passed = 0;
    for (const auto &tc : cases) {
        std::cout << "[RUN ] " << tc.name << "\n";
        bool ok = false;
        try {
            ok = tc.fn();
        } catch (const std::exception &e) {
            ++g_failures;
            std::cerr << "[FAIL] " << tc.name << " 抛出异常: " << e.what() << "\n";
        }
        if (ok) {
            ++passed;
            std::cout << "[PASS] " << tc.name << "\n";
        }
    }
    std::cout << "=== 世界数据服务单测汇总: " << passed << "/" << cases.size() << " 通过, 失败项=" << g_failures << " ===\n";
    return (passed == int(cases.size()) && g_failures == 0) ? 0 : 1;
}
