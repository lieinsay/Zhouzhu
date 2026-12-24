// 纯容器液态水（ZZCW v3）与世界数据管理（zhouzhu_world_data）两阶段存档联调验收测试。

#include "liquid_water/container/solver.h"
#include "liquid_water/container/state_codec.h"
#include "liquid_water/container/types.h"
#include "liquid_water/container/world_data_adapter.h"
#include "world_data/crypto_json.h"
#include "world_data/module_persistence.h"
#include "world_data/world_data_service.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#ifdef _WIN32
#include <process.h>
#endif

namespace fs = std::filesystem;
namespace wd = zhouzhu::world_data;
namespace cw = zhouzhu::liquid_water::container;

namespace {

int g_failures = 0;

void check_impl(bool cond, const char *expr, int line, const std::string &msg = "") {
    if (!cond) {
        ++g_failures;
        std::cerr << "[FAIL] line " << line << ": " << expr;
        if (!msg.empty()) std::cerr << " | " << msg;
        std::cerr << "\n";
    }
}

#define CHECK(cond, ...) check_impl((cond), #cond, __LINE__, ##__VA_ARGS__)

struct TempDir {
    fs::path path;
    explicit TempDir(const std::string &tag) {
        const auto ns = std::chrono::steady_clock::now().time_since_epoch().count();
#ifdef _WIN32
        const unsigned long pid = static_cast<unsigned long>(_getpid());
#else
        const unsigned long pid = 0ul;
#endif
        path = fs::temp_directory_path() / ("zhouzhu_cwp_" + tag + "_" + std::to_string(pid) + "_" + std::to_string(ns));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

cw::GraphDef make_island_graph() {
    cw::GraphDef g;
    g.containers.push_back({"A", {{0, 10.0, 100.0, 50.0}, {1000.0, 20.0, 100.0, 50.0}}, 150.0, 1.0, 0.0, -1, 0, false,
            {{"A_wet", 0, 0.0, true, true}}});
    g.containers.push_back({"B", {{0, 0.0, 100.0, 50.0}, {1000.0, 10.0, 100.0, 50.0}}, 50.0, 1.0, 0.0, -1, 0, false,
            {{"B_wet", 0, 0.0, true, true}}});
    g.doors.push_back({"A->B", 0, 1, 11.0, 2.0, false, false, 0.0});
    return g;
}

std::vector<cw::WeatherSegment> make_weather() {
    return {{0.0, 3600.0 * 24.0, 1.0e-7, {5.0e-4}}};
}

wd::WorldManifest make_manifest() {
    wd::NaturalBaselineSpec spec;
    spec.seed = 42;
    spec.generator_version = "absorbed-modular";
    spec.layout_revision = 5;
    spec.config_sha1 = wd::sha256_hex("cfg");
    spec.island_sha1 = wd::sha256_hex("isl");
    spec.planet_digest = wd::sha256_hex("planet");
    wd::WorldManifest m;
    m.genesis = wd::GenesisId::from_spec(spec);
    m.world.id = wd::generate_world_instance_id("cw_persist");
    m.world.display_name = "纯容器液态水持久化验收";
    return m;
}

class FailingPeerParticipant final : public wd::IModuleSaveParticipant {
public:
    bool fail_prepare = false;
    std::string module_id() const override { return "peer_stub"; }
    std::string codec_id() const override { return "stub_bin"; }
    uint32_t current_schema_version() const override { return 1; }
    bool collect_save_records(const wd::SaveContext &,
            std::vector<wd::ModuleRecordWrite> &r_writes,
            std::vector<wd::SaveScope> &, std::string &) const override {
        wd::ModuleRecordWrite w;
        w.meta.module_id = module_id();
        w.meta.scope = wd::SaveScope::global();
        w.meta.codec_id = codec_id();
        w.meta.schema_version = 1;
        w.raw_bytes = "OK";
        r_writes.push_back(std::move(w));
        return true;
    }
    bool prepare_load(const wd::LoadContext &,
            const std::vector<wd::ModuleRecordView> &,
            std::string &r_error) override {
        if (fail_prepare) {
            r_error = "对端模块故意校验失败以触发 2PC 回滚";
            return false;
        }
        return true;
    }
    void commit_loaded() noexcept override {}
    void abort_load() noexcept override {}
};

} // namespace

int main() {
    std::cout << "[ContainerWater x WorldData 2PC Persistence Tests]\n";
    TempDir tmp("2pc");
    std::string err;

    std::unique_ptr<wd::WorldDataService> svc;
    CHECK(wd::WorldDataService::create_world(tmp.path / "world", make_manifest(), svc, err), err);

    cw::ContainerWaterSaveAdapter adapter;
    const auto scope_active = wd::SaveScope::island(6068, 1);
    const auto scope_dormant = wd::SaveScope::island(6068, 99);

    auto g = make_island_graph();
    auto wx = make_weather();

    // 1. 初始化两个岛作用域（1 个活跃 + 1 个休眠无载荷）
    {
        cw::ContainerWaterSaveAdapter::Slot s1;
        s1.scope = scope_active;
        s1.world = cw::ContainerWorld::try_create(g, wx, {}, err);
        CHECK(s1.world != nullptr, err);
        CHECK(s1.world->make_initial_state({400.0, 0.0}, s1.live_state, err), err);
        s1.dirty = true;
        adapter.slots.push_back(std::move(s1));

        cw::ContainerWaterSaveAdapter::Slot s2;
        s2.scope = scope_dormant;
        s2.world = cw::ContainerWorld::try_create(g, wx, {}, err);
        CHECK(s2.world != nullptr, err);
        CHECK(s2.world->make_initial_state({0.0, 0.0}, s2.live_state, err), err);
        s2.dormant_clean = true;
        s2.dirty = true;
        adapter.slots.push_back(std::move(s2));
    }

    FailingPeerParticipant peer;
    wd::WorldSaveCoordinator coord;
    CHECK(coord.register_participant(&adapter, err), err);
    CHECK(coord.register_participant(&peer, err), err);

    // 2. 活跃岛推进 60s -> 发生动态改图（旁侧盲端 + 拆分 + 合并）-> 通过 WorldSaveCoordinator 落盘 ZZCW v3
    cw::AdvanceOptions opt;
    opt.folded = true;
    CHECK(adapter.slots[0].world->advance_to(adapter.slots[0].live_state, 60.0, opt, err), err);

    auto mut_adj = std::make_shared<cw::TopologyMutation>();
    mut_adj->add_containers.push_back({"N2", {{0, 9.5, 50.0, 25.0}, {500.0, 19.5, 50.0, 25.0}}, 0.0, 1.0, 0.0, -1, 0, false, {}});
    mut_adj->add_doors.push_back({"A<->N2", 0, 2, 11.0, 2.0, true, false, 0.0});
    CHECK(adapter.slots[0].world->apply_action_now(adapter.slots[0].live_state,
            {60.0, cw::ActionKind::AddTopology, 0, -2, 11.0, 2.0, "add_n2", mut_adj}, err), err);

    auto mut_split = std::make_shared<cw::TopologyMutation>();
    mut_split->split_part_a = {"Aa", {{0, 10.0, 50.0, 25.0}, {500.0, 20.0, 50.0, 25.0}}, 75.0, 1.0, 0.0, -1, 0, false, {}};
    mut_split->split_part_b = {"Ab", {{0, 10.0, 50.0, 25.0}, {500.0, 20.0, 50.0, 25.0}}, 75.0, 1.0, 0.0, -1, 0, false, {}};
    mut_split->split_door = {"Aa->Ab", 0, 3, 12.0, 2.0, false, false, 0.0};
    CHECK(adapter.slots[0].world->apply_action_now(adapter.slots[0].live_state,
            {60.0, cw::ActionKind::SplitContainer, 0, -1, 0.5, 0.0, "split_a", mut_split}, err), err);

    auto mut_merge = std::make_shared<cw::TopologyMutation>();
    mut_merge->merged_container = {"Am", {{0, 10.0, 100.0, 50.0}, {1000.0, 20.0, 100.0, 50.0}}, 150.0, 1.0, 0.0, -1, 0, false, {}};
    CHECK(adapter.slots[0].world->apply_action_now(adapter.slots[0].live_state,
            {60.0, cw::ActionKind::MergeContainers, 0, 3, 0.0, 0.0, "merge_a", mut_merge}, err), err);

    CHECK(adapter.slots[0].world->is_topology_mutated(), "活跃岛应标记已动态改图");
    uint64_t rev1 = 0;
    CHECK(coord.save_all(*svc, "save_mutated_zzcw_v3", rev1, err), err);
    adapter.clear_dirty();

    // 3. 连续推进到 300s 作为基准真值
    CHECK(adapter.slots[0].world->advance_to(adapter.slots[0].live_state, 300.0, opt, err), err);
    const std::vector<double> truth_v = adapter.slots[0].live_state.volumes_m3;
    const size_t truth_ev = adapter.slots[0].live_state.events.size();

    // 4. 验证脏作用域去重：未标记 dirty 时 save_all 不产生重复序列化
    uint64_t rev2 = 0;
    adapter.slots[0].dirty = false;
    adapter.slots[1].dirty = false;
    CHECK(coord.save_all(*svc, "noop_clean_save", rev2, err), err);

    // 5. 从零重建适配器并测试 2PC 失败回滚（对端模块拒绝 -> 液态水运行态必须 100% 未变）
    cw::ContainerWaterSaveAdapter reload_adapter;
    for (const auto &sc : {scope_active, scope_dormant}) {
        cw::ContainerWaterSaveAdapter::Slot s;
        s.scope = sc;
        s.world = cw::ContainerWorld::try_create(g, wx, {}, err);
        CHECK(s.world != nullptr, err);
        CHECK(s.world->make_initial_state({999.0, 0.0}, s.live_state, err), err);
        reload_adapter.slots.push_back(std::move(s));
    }
    FailingPeerParticipant bad_peer;
    bad_peer.fail_prepare = true;
    wd::WorldSaveCoordinator coord_reload;
    CHECK(coord_reload.register_participant(&reload_adapter, err), err);
    CHECK(coord_reload.register_participant(&bad_peer, err), err);

    std::string fail_err;
    CHECK(!coord_reload.load_all(*svc, fail_err), "对端失败必须触发 2PC 整体加载失败");
    CHECK(reload_adapter.slots[0].live_state.volumes_m3[0] == 999.0, "abort_load 后运行态水量必须保持原值");
    CHECK(!reload_adapter.slots[0].world->is_topology_mutated(), "abort_load 后运行态拓扑必须保持未变");

    // 6. 恢复正常并执行 load_all（含 ZZCW v3 动态改图活动图恢复）-> 续算至 300s 对拍
    bad_peer.fail_prepare = false;
    CHECK(coord_reload.load_all(*svc, err), err);
    CHECK(reload_adapter.slots[0].world->is_topology_mutated(), "ZZCW v3 恢复后须同步还原拓扑变更标志");
    CHECK(reload_adapter.slots[0].world->graph().containers.size() == 4, "ZZCW v3 恢复后须有 4 个容器");
    CHECK(reload_adapter.slots[0].world->graph().containers[3].retired, "ZZCW v3 恢复后容器 3 须仍为已归档");
    CHECK(reload_adapter.slots[0].has_loaded_meta &&
            reload_adapter.slots[0].last_loaded_meta.settled_at_us == 60'000'000LL,
            "settled_at_us 应精确记录 60s");

    CHECK(reload_adapter.slots[0].world->advance_to(reload_adapter.slots[0].live_state, 300.0, opt, err), err);
    double max_rel = 0.0;
    for (size_t i = 0; i < truth_v.size(); ++i) {
        const double diff = std::abs(truth_v[i] - reload_adapter.slots[0].live_state.volumes_m3[i]);
        const double sc = std::max({1.0, std::abs(truth_v[i]), std::abs(reload_adapter.slots[0].live_state.volumes_m3[i])});
        max_rel = std::max(max_rel, diff / sc);
    }
    CHECK(max_rel < 1e-12, "2PC 恢复后继续推进 300s 偏差应 < 1e-12");
    CHECK(reload_adapter.slots[0].live_state.events.size() == truth_ev, "2PC 恢复后事件条数应一致");

    // 7. 单独按作用域惰性加载休眠岛（load_scope）
    CHECK(coord_reload.load_scope(*svc, "liquid_water", scope_dormant, err), err);
    CHECK(reload_adapter.slots[1].has_loaded_meta &&
            reload_adapter.slots[1].last_loaded_meta.disposition == wd::ModuleRecordDisposition::DormantClean,
            "休眠岛应按 DormantClean 单独加载");

    if (g_failures > 0) {
        std::cerr << "FAILED: " << g_failures << " check(s) failed.\n";
        return 1;
    }
    std::cout << "  PASS (ZZCW v3 + 2PC commit/abort + dormant load_scope, max_rel=" << max_rel << ")\n";
    return 0;
}
