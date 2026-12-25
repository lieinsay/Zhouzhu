// 纯容器液态水（ZZCW v3）与世界数据管理（zhouzhu_world_data）两阶段存档 + 折叠观测适配联调验收测试。

#include "liquid_water/container/fold_adapter.h"
#include "liquid_water/container/solver.h"
#include "liquid_water/container/state_codec.h"
#include "liquid_water/container/types.h"
#include "liquid_water/container/world_data_adapter.h"
#include "sim/fold_observability.h"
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
    g.containers.push_back({"A", {{0, 10.0, 100.0, 50.0}, {1000.0, 20.0, 100.0, 50.0}}, 150.0, 1.0, 0.0, -1, 0,
            {{"A_wet", 0, 0.0, true, true}}});
    g.containers.push_back({"B", {{0, 0.0, 100.0, 50.0}, {1000.0, 10.0, 100.0, 50.0}}, 50.0, 1.0, 0.0, -1, 0,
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
    m.world.display_name = "纯容器液态水持久化与折叠验收";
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

cw::ContainerWaterSaveAdapter::Slot make_slot(const wd::SaveScope &scope,
        const cw::GraphDef &g, const std::vector<cw::WeatherSegment> &wx,
        const std::vector<double> &init_vols, bool dormant_clean = false) {
    std::string err;
    cw::ContainerWaterSaveAdapter::Slot s;
    s.scope = scope;
    s.baseline_volumes_m3 = {0.0, 0.0};
    s.world = wx.empty()
            ? cw::ContainerWorld::try_create(g, err)
            : cw::ContainerWorld::try_create(g, wx, {}, err);
    CHECK(s.world != nullptr, err);
    CHECK(s.world->make_initial_state(init_vols, s.live_state, err), err);
    s.dormant_clean = dormant_clean;
    s.dirty = true;
    return s;
}

} // namespace

int main() {
    std::cout << "[ContainerWater x WorldData 2PC Persistence & FoldAdapter Tests]\n";
    TempDir tmp("2pc");
    std::string err;

    std::unique_ptr<wd::WorldDataService> svc;
    CHECK(wd::WorldDataService::create_world(tmp.path / "world", make_manifest(), svc, err), err);

    cw::ContainerWaterSaveAdapter adapter;
    const auto scope_active = wd::SaveScope::island(6068, 1);
    const auto scope_dormant = wd::SaveScope::island(6068, 99);
    const auto scope_temp = wd::SaveScope::island(6068, 100);

    auto g = make_island_graph();
    auto wx = make_weather();

    // 1. 初始化三个岛作用域（1 个活跃 + 1 个休眠无载荷 + 1 个稍后测试删除）
    auto *s_act = adapter.emplace_slot(make_slot(scope_active, g, wx, {400.0, 0.0}, false));
    adapter.emplace_slot(make_slot(scope_dormant, g, wx, {0.0, 0.0}, true));
    adapter.emplace_slot(make_slot(scope_temp, g, wx, {0.0, 0.0}, true));

    FailingPeerParticipant peer;
    wd::WorldSaveCoordinator coord;
    CHECK(coord.register_participant(&adapter, err), err);
    CHECK(coord.register_participant(&peer, err), err);

    // 2. 活跃岛推进 60s -> 发生动态改图（旁侧盲端 + 拆分 + 合并）-> 通过 WorldSaveCoordinator 落盘 ZZCW v3
    cw::AdvanceOptions opt;
    opt.folded = true;
    CHECK(s_act->world->advance_to(s_act->live_state, 60.0, opt, err), err);

    auto mut_adj = std::make_shared<cw::TopologyMutation>();
    mut_adj->add_containers.push_back({"N2", {{0, 9.5, 50.0, 25.0}, {500.0, 19.5, 50.0, 25.0}}, 0.0, 1.0, 0.0, -1, 0, {}});
    mut_adj->add_doors.push_back({"A<->N2", 0, 2, 11.0, 2.0, true, false, 0.0});
    CHECK(s_act->world->apply_action_now(s_act->live_state,
            {60.0, cw::ActionKind::AddTopology, 0, -2, 11.0, 2.0, "add_n2", mut_adj}, err), err);

    auto mut_split = std::make_shared<cw::TopologyMutation>();
    mut_split->split_part_a = {"Aa", {{0, 10.0, 50.0, 25.0}, {500.0, 20.0, 50.0, 25.0}}, 75.0, 1.0, 0.0, -1, 0, {}};
    mut_split->split_part_b = {"Ab", {{0, 10.0, 50.0, 25.0}, {500.0, 20.0, 50.0, 25.0}}, 75.0, 1.0, 0.0, -1, 0, {}};
    mut_split->split_door = {"Aa->Ab", 0, 3, 12.0, 2.0, false, false, 0.0};
    CHECK(s_act->world->apply_action_now(s_act->live_state,
            {60.0, cw::ActionKind::SplitContainer, 0, -1, 0.5, 0.0, "split_a", mut_split}, err), err);

    auto mut_merge = std::make_shared<cw::TopologyMutation>();
    mut_merge->merged_container = {"Am", {{0, 10.0, 100.0, 50.0}, {1000.0, 20.0, 100.0, 50.0}}, 150.0, 1.0, 0.0, -1, 0, {}};
    CHECK(s_act->world->apply_action_now(s_act->live_state,
            {60.0, cw::ActionKind::MergeContainers, 0, 3, 0.0, 0.0, "merge_a", mut_merge}, err), err);

    CHECK(s_act->world->is_topology_mutated(), "活跃岛应标记已动态改图");
    uint64_t rev1 = 0;
    CHECK(coord.save_all(*svc, "save_mutated_zzcw_v3", rev1, err), err);
    adapter.clear_dirty();

    // 3. 连续推进到 300s 作为基准真值
    CHECK(s_act->world->advance_to(s_act->live_state, 300.0, opt, err), err);
    const std::vector<double> truth_v = s_act->live_state.volumes_m3;
    const size_t truth_ev = s_act->live_state.events.size();

    // 4. 验证脏作用域去重与删除传播（r_deletes）
    uint64_t rev2 = 0;
    CHECK(coord.save_all(*svc, "noop_clean_save", rev2, err), err);
    adapter.mark_deleted(scope_temp);
    uint64_t rev3 = 0;
    CHECK(coord.save_all(*svc, "delete_temp_scope", rev3, err), err);
    adapter.clear_dirty();
    CHECK(svc->list_module_records("liquid_water").size() == 2, "mark_deleted 后存档中只应剩余 2 个作用域");

    // 5. 严格 2PC 失败回滚验证：先成功加载一次让 last_loaded_meta 生效，再注入脏状态 + 对端失败
    cw::ContainerWaterSaveAdapter reload_adapter;
    reload_adapter.emplace_slot(make_slot(scope_active, g, wx, {999.0, 0.0}, false));
    reload_adapter.emplace_slot(make_slot(scope_dormant, g, wx, {555.0, 123.0}, false));
    FailingPeerParticipant bad_peer;
    wd::WorldSaveCoordinator coord_reload;
    CHECK(coord_reload.register_participant(&reload_adapter, err), err);
    CHECK(coord_reload.register_participant(&bad_peer, err), err);

    CHECK(coord_reload.load_all(*svc, err), err);
    auto *r_act = reload_adapter.find_slot(scope_active);
    auto *r_dorm = reload_adapter.find_slot(scope_dormant);
    CHECK(r_act && r_dorm, "两个作用域均应在内存中");
    const uint64_t saved_settled_us = r_act->last_loaded_meta.settled_at_us;
    CHECK(r_act->has_loaded_meta && saved_settled_us == 60'000'000LL, "settled_at_us 应精确记录 60s");
    CHECK(r_dorm->live_state.volumes_m3[0] == 0.0 && r_dorm->live_state.volumes_m3[1] == 0.0,
            "DormantClean 加载必须彻底清除脏运行态水量 555/123 并回到基线 0/0");
    CHECK(!r_dorm->world->is_topology_mutated(), "DormantClean 加载须重置为干净基准拓扑");

    // 验证对端失败触发 abort_load 时：live_state 与先前已生效的 last_loaded_meta 必须 100% 完好
    r_act->live_state.volumes_m3[0] = 777.0;
    bad_peer.fail_prepare = true;
    std::string fail_err;
    CHECK(!coord_reload.load_all(*svc, fail_err), "对端失败必须触发 2PC 整体加载失败");
    CHECK(r_act->live_state.volumes_m3[0] == 777.0, "abort_load 后运行态水量必须保持原值");
    CHECK(r_act->has_loaded_meta && r_act->last_loaded_meta.settled_at_us == saved_settled_us,
            "abort_load 后先前已生效的 last_loaded_meta 不得被覆盖或清空");

    // 6. 恢复正常 -> 重新 load_all 续算 300s 对拍
    bad_peer.fail_prepare = false;
    CHECK(coord_reload.load_all(*svc, err), err);
    CHECK(r_act->world->is_topology_mutated(), "ZZCW v3 恢复后须同步还原拓扑变更标志");
    CHECK(r_act->world->graph().containers.size() == 4, "ZZCW v3 恢复后须有 4 个容器");
    CHECK(r_act->world->graph().containers[3].retired, "ZZCW v3 恢复后容器 3 须仍为已归档");

    CHECK(r_act->world->advance_to(r_act->live_state, 300.0, opt, err), err);
    double max_rel = 0.0;
    for (size_t i = 0; i < truth_v.size(); ++i) {
        const double diff = std::abs(truth_v[i] - r_act->live_state.volumes_m3[i]);
        const double sc = std::max({1.0, std::abs(truth_v[i]), std::abs(r_act->live_state.volumes_m3[i])});
        max_rel = std::max(max_rel, diff / sc);
    }
    CHECK(max_rel < 1e-12, "2PC 恢复后继续推进 300s 偏差应 < 1e-12");
    CHECK(r_act->live_state.events.size() == truth_ev, "2PC 恢复后事件条数应一致");

    // 7. 全星尺度按需懒加载验证：全新空适配器 + ScopeFactory，不预建任何 Slot
    cw::ContainerWaterSaveAdapter lazy_adapter;
    int factory_calls = 0;
    lazy_adapter.set_scope_factory([&](const wd::SaveScope &, cw::GraphDef &r_g,
            std::vector<double> &r_vols, std::string &) {
        ++factory_calls;
        r_g = g;
        r_vols = {0.0, 0.0};
        return true;
    });
    wd::WorldSaveCoordinator coord_lazy;
    CHECK(coord_lazy.register_participant(&lazy_adapter, err), err);
    CHECK(lazy_adapter.slot_count() == 0, "初始空适配器零内存预建");
    CHECK(coord_lazy.load_scope(*svc, "liquid_water", scope_dormant, err), err);
    CHECK(lazy_adapter.slot_count() == 1 && factory_calls == 1, "load_scope 应仅按需懒加载 1 个岛");
    CHECK(coord_lazy.load_all(*svc, err), err);
    CHECK(lazy_adapter.slot_count() == 2 && factory_calls == 2, "load_all 应再懒加载其余活跃岛");
    const auto *lazy_act = lazy_adapter.find_slot(scope_active);
    CHECK(lazy_act != nullptr && lazy_act->world->graph().containers.size() == 4,
            "懒加载活跃岛应完整还原 ZZCW v3 动态改图状态");

    // 验证休眠零雨观测目标
    std::string zerr;
    auto zero_world = cw::ContainerWorld::try_create(g, zerr);
    CHECK(zero_world != nullptr, zerr);
    cw::WorldState zero_state;
    CHECK(zero_world->make_initial_state({0.0, 0.0}, zero_state, zerr), zerr);

    // 8. 外置只读 ContainerWaterFoldAdapter 接入 sim::FoldRegistry 验收
    sim::FoldRegistry registry;
    auto fold_provider = std::make_shared<cw::ContainerWaterFoldAdapter>("test.liquid_water");
    fold_provider->add_target({"island/6068/1", r_act->world.get(), &r_act->live_state, 400.0, {}});
    fold_provider->add_target({"island/6068/98", zero_world.get(), &zero_state, 0.0, {}});
    auto reg_guard = registry.register_provider(fold_provider);
    const sim::FoldSummary summary = registry.summarize();
    CHECK(summary.provider_count == 1, "FoldRegistry 应发现 1 个液态水观测提供者");
    CHECK(summary.total_units == 2, "应上报 2 个独立岛分量观测单元");
    CHECK(summary.state_unit_counts[static_cast<size_t>(sim::FoldState::Dormant)] == 1,
            "休眠岛应上报 FoldState::Dormant");
    CHECK(summary.state_unit_counts[static_cast<size_t>(sim::FoldState::Steady)] == 1,
            "活跃平稳岛应上报 FoldState::Steady");
    const std::string report_json = registry.full_report_json();
    CHECK(report_json.find("liquid_water") != std::string::npos &&
            report_json.find("pure_container_blockf") != std::string::npos,
            "观测报告 JSON 应包含液态水系统与表示层信息");

    if (g_failures > 0) {
        std::cerr << "FAILED: " << g_failures << " check(s) failed.\n";
        return 1;
    }
    std::cout << "  PASS (ZZCW v3 + 2PC strict rollback + DormantClean reset + lazy factory + r_deletes + FoldAdapter, max_rel="
              << max_rel << ")\n";
    return 0;
}
