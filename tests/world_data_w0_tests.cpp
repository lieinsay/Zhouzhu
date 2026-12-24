// 世界数据管理系统 · W0 现状基准与核心缺陷反例（纯 C++17，不链接 godot-cpp）
// 本文件固化 2026-12-25 接手时的实际持久化行为、缓存边界与已知缺陷反例，
// 所有文件读写均在隔离临时目录内进行，不触碰正式发布包 game/planet/seed42 与旧存档。

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "construction/ground_works.h"
#include "generation/gen_config.h"
#include "generation/gen_core.h"
#include "human/genesis/world_event_queue.h"
#include "items/crops.h"
#include "kernel/world_kernel.h"
#include "settlement/world_ledger.h"
#include "world/group_memory.h"
#include "world/visit_cache.h"
#include "world_data/legacy_importer.h"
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
#include <windows.h>
#include <process.h>
#endif

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void fail_check(const char *p_expr, int p_line, const std::string &p_detail) {
    ++g_failures;
    std::cerr << "[FAIL] 行 " << p_line << ": " << p_expr;
    if (!p_detail.empty()) {
        std::cerr << " | " << p_detail;
    }
    std::cerr << "\n";
}

#define W0_CHECK(cond, msg)                                                                          \
    do {                                                                                             \
        if (!(cond)) {                                                                               \
            fail_check(#cond, __LINE__, (msg));                                                      \
            return false;                                                                            \
        }                                                                                            \
    } while (0)

struct TempDir {
    fs::path path;

    explicit TempDir(const std::string &p_tag) {
        const auto now_ns = std::chrono::steady_clock::now().time_since_epoch().count();
#ifdef _WIN32
        const unsigned long pid = static_cast<unsigned long>(_getpid());
#else
        const unsigned long pid = 0ul;
#endif
        path = fs::temp_directory_path() / ("zhouzhu_w0_" + p_tag + "_" + std::to_string(pid) + "_" + std::to_string(now_ns));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }

    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }

    TempDir(const TempDir &) = delete;
    TempDir &operator=(const TempDir &) = delete;
};

bool write_bytes_file(const fs::path &p_path, const std::string &p_bytes) {
    std::error_code ec;
    fs::create_directories(p_path.parent_path(), ec);
    std::ofstream ofs(p_path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        return false;
    }
    ofs.write(p_bytes.data(), static_cast<std::streamsize>(p_bytes.size()));
    return ofs.good();
}

void write_minimal_visit_pack(const fs::path &p_dir, int p_node, size_t p_payload_bytes) {
    std::error_code ec;
    fs::remove_all(p_dir, ec);
    fs::create_directories(p_dir / "watershed", ec);
    const std::string id_text = "ZIB5 " + std::to_string(p_node) + " 1\n";
    if (!write_bytes_file(p_dir / "visit.id", id_text)) {
        throw std::runtime_error("写入 visit.id 失败");
    }
    const std::vector<std::string> files = {
        "stamp.json", "terrain.bin", "world.json", "sites.tsv", "resources.tsv",
        "weather.tsv", "lakes.tsv", "rivers.bin", "lod.bin", "lod.wx",
        "watershed/config.tsv", "watershed/weather.bin", "watershed/island-0.zib"
    };
    const size_t per_file = p_payload_bytes / files.size();
    const size_t tail = p_payload_bytes - per_file * files.size();
    for (size_t i = 0; i < files.size(); ++i) {
        const size_t sz = per_file + (i + 1 == files.size() ? tail : 0);
        if (!write_bytes_file(p_dir / files[i], std::string(sz, static_cast<char>('A' + (i % 26))))) {
            throw std::runtime_error("写入走访包文件失败: " + files[i]);
        }
    }
}

double elapsed_us(std::chrono::steady_clock::time_point p_t0, std::chrono::steady_clock::time_point p_t1) {
    return std::chrono::duration<double, std::micro>(p_t1 - p_t0).count();
}

// ---------------------------------------------------------------- 1. GroupMemory 基准

bool test_w0_group_memory_baseline() {
    GroupMemory default_mem;
    W0_CHECK(default_mem.empty(), "默认构造 GroupMemory 应为空（对应普通模式 restore_home 清空磁盘账本风险锚点）");

    GroupMemory mem;
    mem.ledgers_at = 12345.5;
    mem.ledgers[0] = "village=0\nfood=120.5\nnote=alpha\nline2";
    mem.ledgers[1] = "village=1\nfood=88.25\nnote=beta";
    mem.has_world = true;
    mem.plots_at = 12340.0;
    Plot p0;
    p0.state = PlotState::GROWING;
    p0.growth = 0.375;
    p0.crop = catalog::crop("millet");
    Plot p1;
    p1.state = PlotState::RIPE;
    p1.growth = 1.0;
    p1.crop = catalog::crop("bean");
    W0_CHECK(p0.crop != nullptr && p1.crop != nullptr, "作物定义 millet/bean 必须存在");
    mem.plots.push_back({ 1001ull, p0 });
    mem.plots.push_back({ 2002ull, p1 });
    mem.stocks.push_back(ResourceStock{ 12.5, 3.25 });
    mem.stocks.push_back(ResourceStock{ 0.0, 7.5 });
    mem.scatter.put(scatter_key(ScatterChunkKey{ 3, -4 }, 7), ResourceStock{ 0.0, 9.75 }, true);

    const auto t0 = std::chrono::steady_clock::now();
    const std::string saved = save_group_memory(mem);
    GroupMemory loaded;
    std::string err;
    const bool ok = load_group_memory(saved, loaded, err);
    const auto t1 = std::chrono::steady_clock::now();

    W0_CHECK(ok, "load_group_memory 失败: " + err);
    W0_CHECK(loaded.ledgers_at == mem.ledgers_at, "ledgers_at 不一致");
    W0_CHECK(loaded.ledgers == mem.ledgers, "ledgers 文本不一致");
    W0_CHECK(loaded.has_world, "has_world 应为 true");
    W0_CHECK(loaded.plots_at == mem.plots_at, "plots_at 不一致");
    W0_CHECK(loaded.plots.size() == 2 && loaded.plots[0].second.crop == p0.crop && loaded.plots[1].second.state == PlotState::RIPE,
            "plots 往返不一致");
    W0_CHECK(loaded.stocks.size() == 2 && loaded.stocks[0].amount == 12.5 && loaded.stocks[1].hour == 7.5, "stocks 往返不一致");
    W0_CHECK(loaded.scatter.size() == 1, "scatter 往返条数不一致");

    // 截断一半文本：应拒绝并返回中文错误
    GroupMemory bad;
    std::string bad_err;
    const bool bad_ok = load_group_memory(saved.substr(0, saved.size() / 2), bad, bad_err);
    W0_CHECK(!bad_ok && !bad_err.empty(), "截断的 GroupMemory 文本应解析失败且给出错误信息");

    std::cout << "[BENCH] group_memory: bytes=" << saved.size()
              << " roundtrip_us=" << std::fixed << std::setprecision(1) << elapsed_us(t0, t1)
              << " truncated_rejected=true"
              << " empty_clears_file_anchor=src/world/group_provider.cpp:290,529\n";
    return true;
}

// ---------------------------------------------------------------- 2. GroundWorks 基准

bool test_w0_ground_works_baseline() {
    EditGrid grid;
    grid.x0 = -128.0;
    grid.z0 = -64.0;
    std::vector<EditCellStep> steps = {
        { 0, 0, 2 }, { 0, 1, -1 }, { 1, 0, 3 }, { 1, 1, -2 },
        { 16, 16, 1 }, { 16, 17, 2 }, { 17, 16, -3 }, { 17, 17, 4 }
    };
    const TerrainEdits edits = TerrainEdits(grid).with_steps(steps);
    W0_CHECK(edits.chunk_count() == 2 && edits.cell_count() == 8, "应跨 2 个 16x16 块且共修改 8 格");

    GroundWorks gw;
    gw.edits = std::make_shared<const TerrainEdits>(edits);

    PiecePlan plan;
    plan.ok = true;
    plan.structure = -1;
    plan.frame.x = 12.0;
    plan.frame.y = 4.5;
    plan.frame.z = -8.0;
    plan.frame.yaw = 0.0;
    plan.spot.slot = PieceSlot::CELL;
    plan.spot.x = 0;
    plan.spot.z = 0;
    plan.spot.level = 0;
    plan.bottom = -0.75;
    const auto added_piece = gw.structures.add("foundation", plan);
    W0_CHECK(added_piece.first > 0 && added_piece.second > 0, "添加 foundation 搭建件失败");

    PlaceCheck place;
    place.ok = true;
    place.x = 14.0;
    place.y = 4.5;
    place.z = -6.0;
    place.low = 4.25;
    place.quarter = 1;
    const int prop_id = gw.props.add("chest", place);
    W0_CHECK(prop_id > 0, "添加 chest 摆放物失败");
    if (PlacedProp *cp = gw.props.find(prop_id)) {
        cp->contents = ItemSlots(18);
        cp->contents.put("millet", 12);
    }

    const auto t0 = std::chrono::steady_clock::now();
    const std::string saved = save_ground_works(gw);
    GroundWorks loaded;
    std::string err;
    const bool ok = load_ground_works(saved, loaded, err);
    const auto t1 = std::chrono::steady_clock::now();

    W0_CHECK(ok, "load_ground_works 失败: " + err);
    W0_CHECK(loaded.edits != nullptr, "loaded.edits 不应为空");
    W0_CHECK(loaded.edits->get_grid().x0 == grid.x0 && loaded.edits->get_grid().z0 == grid.z0, "EditGrid 原点不一致");
    W0_CHECK(loaded.edits->cell_count() == 8 && loaded.edits->chunk_count() == 2, "TerrainEdits 块/格数不一致");
    for (const auto &s : steps) {
        W0_CHECK(loaded.edits->step_at(s.i, s.j) == s.step, "格点台阶往返不一致");
    }
    W0_CHECK(loaded.structures.size() == 1 && loaded.structures.piece_count() == 1, "Structures 往返数量不一致");
    W0_CHECK(loaded.props.size() == 1, "Placements 往返数量不一致");
    W0_CHECK(loaded.props.get_props()[0].item == "chest" && loaded.props.get_props()[0].contents.count("millet") == 12,
            "木箱内容物往返不一致");

    // 损坏文本检测
    GroundWorks bad;
    std::string bad_err;
    const bool bad_ok = load_ground_works(saved + "\nbroken_row\t1\n", bad, bad_err);
    W0_CHECK(!bad_ok && !bad_err.empty(), "附加非法行的 GroundWorks 文本应解析失败");

    std::cout << "[BENCH] ground_works: bytes=" << saved.size()
              << " roundtrip_us=" << std::fixed << std::setprecision(1) << elapsed_us(t0, t1)
              << " chunks=" << loaded.edits->chunk_count()
              << " cells=" << loaded.edits->cell_count()
              << " has_world_identity=false"
              << " origin_mismatch_anchor=src/world/world.cpp:2818\n";
    return true;
}

// ---------------------------------------------------------------- 3. VisitCache 基准

bool test_w0_visit_cache_baseline() {
    TempDir tmp("visit_cache");
    const fs::path groups_dir = tmp.path / "groups";
    constexpr size_t pack_bytes = 4096;
    constexpr uint64_t budget = 10000; // 大于 2 个包（~8.2 KB），小于 3 个包（~12.3 KB）

    VisitCache cache;
    cache.open(groups_dir.u8string(), budget);

    std::vector<int> removed;
    write_minimal_visit_pack(fs::u8path(cache.incoming()), 1001, pack_bytes);
    cache.publish(1001, [](int) { return false; }, removed);
    W0_CHECK(removed.empty(), "发布第 1 个包不应淘汰任何节点");

    write_minimal_visit_pack(fs::u8path(cache.incoming()), 1002, pack_bytes);
    cache.publish(1002, [](int) { return false; }, removed);
    W0_CHECK(removed.empty(), "发布第 2 个包不应淘汰任何节点");

    // 发布第 3 个包时固定 1001，应淘汰未被固定的最旧节点 1002
    write_minimal_visit_pack(fs::u8path(cache.incoming()), 1003, pack_bytes);
    cache.publish(1003, [](int n) { return n == 1001; }, removed);
    W0_CHECK(removed.size() == 1 && removed[0] == 1002, "应优先淘汰未固定最旧节点 1002");

    const std::vector<int> kept = cache.nodes();
    W0_CHECK(kept.size() == 2 && kept[0] == 1001 && kept[1] == 1003, "缓存中应仅保留 1001 和 1003");
    W0_CHECK(cache.bytes() <= budget && cache.peak_bytes() >= cache.bytes(), "缓存字节计数超出预算或峰值异常");

    // 混入未登记外来文件应抛异常拒收
    bool rejected_foreign = false;
    write_minimal_visit_pack(fs::u8path(cache.incoming()), 1004, pack_bytes);
    write_bytes_file(fs::u8path(cache.incoming()) / "rogue.txt", "foreign");
    try {
        cache.publish(1004, [](int) { return false; }, removed);
    } catch (const std::exception &) {
        rejected_foreign = true;
    }
    W0_CHECK(rejected_foreign, "混入外来文件的走访包必须拒收");

    std::cout << "[BENCH] visit_cache: budget=" << budget
              << " used=" << cache.bytes()
              << " peak=" << cache.peak_bytes()
              << " evicted=1002"
              << " foreign_rejected=true\n";
    return true;
}

// ---------------------------------------------------------------- 4. 缺陷反例：resume_clock 24h 截断

bool test_w0_defect_resume_clock_truncation() {
    constexpr double one_day = 86400.0;
    const double saved_26h = 1000.0;
    const double now_26h = saved_26h + 26.0 * 3600.0;
    const double resumed_26h = resume_clock(saved_26h, now_26h, one_day);
    const double dropped_26h = resumed_26h - saved_26h;
    W0_CHECK(std::abs(resumed_26h - (now_26h - one_day)) < 1e-9, "26 小时离岛应被截断到 now-86400");
    W0_CHECK(std::abs(dropped_26h - 7200.0) < 1e-9, "26 小时离岛实际丢弃时长应为 7200s");

    const double saved_10y = 0.0;
    const double now_10y = 10.0 * 365.0 * one_day;
    const double resumed_10y = resume_clock(saved_10y, now_10y, one_day);
    const double dropped_10y_days = (resumed_10y - saved_10y) / one_day;
    W0_CHECK(std::abs(dropped_10y_days - 3649.0) < 1e-9, "10 年离岛实际丢弃应为 3649 天");

    std::cout << "[DEFECT] resume_clock_truncation: gap_26h_dropped_s=" << std::fixed << std::setprecision(1)
              << dropped_26h << " gap_10y_dropped_days=" << dropped_10y_days
              << " anchors=src/settlement/world_ledger.cpp:50,src/farming/farm.cpp:342,src/settlement/hinterland.cpp:114\n";
    return true;
}

// ---------------------------------------------------------------- 5. 缺陷反例：WorldHumanSimulation 分段推进分歧

bool test_w0_defect_human_sim_step_splitting() {
    auto make_sim = []() {
        human::genesis::WorldHumanSimulation sim(86400.0);
        human::genesis::CompactSettlementTruth st;
        st.settlement_id = 1;
        st.group_node = 6068;
        st.island_id = 0;
        st.recipe_id = "river_valley_agrarian";
        st.seed = 42;
        st.households = 5;
        st.population = 10;
        st.food_stock = 230.0;
        st.timber_stock = 55.0;
        st.last_settled_time_s = 0.0;
        sim.register_settlement(std::move(st));
        return sim;
    };

    auto sim_a = make_sim();
    const auto st_a = sim_a.advance_to(3600.0);
    const auto *a = sim_a.find_settlement(1);

    auto sim_b = make_sim();
    const auto st_b1 = sim_b.advance_to(1800.0);
    const auto st_b2 = sim_b.advance_to(3600.0);
    const auto *b = sim_b.find_settlement(1);

    W0_CHECK(a != nullptr && b != nullptr, "未找到聚落 1");
    std::cout << "[DEFECT] human_sim_step_splitting:"
              << " single_3600=(hh=" << a->households << ",pop=" << a->population
              << ",exp_rooms=" << a->expanded_rooms << ",food=" << std::setprecision(4) << a->food_stock
              << ",timber=" << a->timber_stock << ",events=" << st_a.events_processed
              << ",expansions=" << st_a.expansions << ")"
              << " split_1800x2=(hh=" << b->households << ",pop=" << b->population
              << ",exp_rooms=" << b->expanded_rooms << ",food=" << b->food_stock
              << ",timber=" << b->timber_stock << ",events=" << (st_b1.events_processed + st_b2.events_processed)
              << ",expansions=" << (st_b1.expansions + st_b2.expansions) << ")\n";

    // 按 world_event_queue.cpp:237,326 现状分析，一次推进 3600s 仅扩建 1 次（6 户），分两次各 1800s 扩建 2 次（7 户）
    W0_CHECK(a->households != b->households, "分段推进与单次推进结果应当出现分歧");
    W0_CHECK(a->households == 6 && b->households == 7, "实测户数与源码推演（6 vs 7）不符，需复核 world_event_queue.cpp");
    return true;
}

// ---------------------------------------------------------------- 6. 缺陷反例：聚落归档 f32 量化与重放

bool test_w0_defect_human_sim_archive_precision_and_replay() {
    human::genesis::WorldHumanSimulation sim(86400.0);
    {
        human::genesis::CompactSettlementTruth s1;
        s1.settlement_id = 1;
        s1.group_node = 6068;
        s1.island_id = 0;
        s1.recipe_id = "river_valley_agrarian";
        s1.seed = 101;
        s1.x = 123456.7890123;
        s1.y = 45.67890123;
        s1.z = -98765.4321098;
        s1.households = 5;
        s1.population = 10;
        s1.food_stock = 180.123456789;
        s1.timber_stock = 90.987654321;
        s1.last_settled_time_s = 0.0;
        sim.register_settlement(std::move(s1));

        human::genesis::CompactSettlementTruth s2;
        s2.settlement_id = 2;
        s2.group_node = 6069;
        s2.island_id = 0;
        s2.recipe_id = "cliffside_mining_fort";
        s2.seed = 202;
        s2.x = 125000.1234567;
        s2.y = 61.23456789;
        s2.z = -96000.8765432;
        s2.households = 4;
        s2.population = 8;
        s2.food_stock = 110.555555555;
        s2.timber_stock = 40.333333333;
        s2.ingot_stock = 60.777777777;
        s2.last_settled_time_s = 0.0;
        sim.register_settlement(std::move(s2));
    }
    const uint32_t flight_id = sim.establish_trade_route(1, 2, 43200.0, 45.0);
    W0_CHECK(flight_id > 0, "建立跨岛贸易航线失败");

    constexpr double t1_s = 10000.0;
    constexpr double t2_s = 200000.0;
    sim.advance_to(t1_s);

    const auto *before = sim.find_settlement(1);
    W0_CHECK(before != nullptr, "存档前找不到聚落 1");
    const double x_before = before->x;
    const double food_before = before->food_stock;
    const double timber_before = before->timber_stock;

    // 路径 A：直接在内存继续推进到 T2
    auto sim_mem = sim;
    const auto stats_mem = sim_mem.advance_to(t2_s);

    // 路径 B：编码 -> 解码恢复后再推进到 T2
    const std::vector<uint8_t> raw = sim.encode_raw_truth();
    const std::vector<uint8_t> zarc = sim.encode_zlib_archive(9);
    human::genesis::WorldHumanSimulation sim_raw;
    human::genesis::WorldHumanSimulation sim_zlib;
    std::string err;
    W0_CHECK(sim_raw.decode_raw_truth(raw.data(), raw.size(), err), "decode_raw_truth 失败: " + err);
    W0_CHECK(sim_zlib.decode_zlib_archive(zarc.data(), zarc.size(), err), "decode_zlib_archive 失败: " + err);

    const auto *after_t1 = sim_raw.find_settlement(1);
    W0_CHECK(after_t1 != nullptr, "读档后找不到聚落 1");
    const double dx_t1 = std::abs(after_t1->x - x_before);
    const double dfood_t1 = std::abs(after_t1->food_stock - food_before);
    const double dtimber_t1 = std::abs(after_t1->timber_stock - timber_before);

    const auto stats_raw = sim_raw.advance_to(t2_s);
    const auto *m1 = sim_mem.find_settlement(1);
    const auto *r1 = sim_raw.find_settlement(1);
    const auto *m2 = sim_mem.find_settlement(2);
    const auto *r2 = sim_raw.find_settlement(2);
    W0_CHECK(m1 && r1 && m2 && r2, "T2 聚落缺失");

    const double dfood_t2 = std::max(std::abs(m1->food_stock - r1->food_stock), std::abs(m2->food_stock - r2->food_stock));
    const double dtimber_t2 = std::max(std::abs(m1->timber_stock - r1->timber_stock), std::abs(m2->timber_stock - r2->timber_stock));
    const bool hh_diff_t2 = (m1->households != r1->households) || (m2->households != r2->households);
    const double ratio = raw.empty() ? 0.0 : (double(zarc.size()) / double(raw.size()));

    std::cout << "[DEFECT] human_sim_archive_precision:"
              << " raw_bytes=" << raw.size()
              << " zlib_bytes=" << zarc.size()
              << " zlib_ratio=" << std::fixed << std::setprecision(3) << ratio
              << " t1_dx=" << std::scientific << std::setprecision(3) << dx_t1
              << " t1_dfood=" << dfood_t1
              << " t1_dtimber=" << dtimber_t1
              << " t2_dfood=" << dfood_t2
              << " t2_dtimber=" << dtimber_t2
              << " t2_hh_diff=" << (hh_diff_t2 ? "true" : "false")
              << " mem_events=" << stats_mem.events_processed
              << " raw_events=" << stats_raw.events_processed
              << " mem_flights=" << sim_mem.flight_count()
              << " raw_flights=" << sim_raw.flight_count()
              << " anchor=src/human/genesis/world_event_queue.cpp:466\n";

    W0_CHECK(dx_t1 > 0.0 || dfood_t1 > 0.0 || dtimber_t1 > 0.0, "应实测到 f32 量化引起的精度漂移");
    return true;
}

// ---------------------------------------------------------------- 7. 缺陷反例：natural_v2 拒绝与 WorldKernel 时间归零

int64_t dummy_spawn_selector(const gen_core::PlanetState &, std::string &r_reason) {
    r_reason = "w0_dummy";
    return 0;
}

bool test_w0_defect_natural_v2_and_kernel_time_reset() {
    TempDir tmp("natural_v2");

    GenConfig cfg;
    cfg.planet.num["natural.version"] = 2.0;
    W0_CHECK(skyisle::planet::natural_v2(cfg.planet), "GenConfig 应识别为 natural_v2");

    gen_core::WorldResult result;
    std::string gen_err;
    const bool created = gen_core::make_world(cfg, 42, tmp.path.u8string(), nullptr, result, gen_err, 0.0, dummy_spawn_selector);
    W0_CHECK(!created && !gen_err.empty(), "make_world 当前应拒绝 natural_v2 配置并返回原因");

    zhouzhu::kernel::WorldKernelConfig kcfg;
    kcfg.base_mode = zhouzhu::kernel::WorldBaseMode::SyntheticValley;
    kcfg.modules = zhouzhu::kernel::WorldKernelModuleMask::minimal_terrain();
    zhouzhu::kernel::WorldKernel kernel(kcfg);

    std::string kerr;
    W0_CHECK(kernel.assemble_and_boot(kerr), "WorldKernel 首次装配失败: " + kerr);
    kernel.step_world(120.0, {});
    const double t_before_reboot = kernel.sim_time_s();
    W0_CHECK(std::abs(t_before_reboot - 120.0) < 1e-9, "step_world(120.0) 后模拟时间应为 120.0");

    W0_CHECK(kernel.assemble_and_boot(kerr), "WorldKernel 重新装配失败: " + kerr);
    const double t_after_reboot = kernel.sim_time_s();
    W0_CHECK(std::abs(t_after_reboot) < 1e-9, "现状 WorldKernel 重新装配后模拟时间归零");

    std::cout << "[DEFECT] natural_v2_and_kernel_time:"
              << " make_world_rejected=true"
              << " reject_msg=\"" << gen_err << "\""
              << " kernel_time_before=" << std::fixed << std::setprecision(1) << t_before_reboot
              << " kernel_time_after=" << t_after_reboot
              << " anchors=src/generation/gen_core.cpp:800,src/kernel/world_kernel.cpp:347\n";
    return true;
}

// ---------------------------------------------------------------- 8. 与新独立服务联合互操作（旧账本迁移 + seed42 只读检验）

bool test_w0_service_interop_legacy_and_seed42() {
    TempDir tmp("interop");
    const fs::path legacy_dir = tmp.path / "legacy";

    GroupMemory mem;
    mem.ledgers_at = 5432.5;
    mem.ledgers[0] = "village=0\nfood=77.5";
    mem.has_world = true;
    mem.plots_at = 5400.0;
    Plot p;
    p.state = PlotState::GROWING;
    p.growth = 0.5;
    p.crop = catalog::crop("millet");
    mem.plots.push_back({ 3003ull, p });
    mem.stocks.push_back(ResourceStock{ 9.5, 4.0 });
    const std::string mem_text = save_group_memory(mem);

    EditGrid grid;
    grid.x0 = -128.0;
    grid.z0 = -64.0;
    GroundWorks gw;
    gw.edits = std::make_shared<const TerrainEdits>(TerrainEdits(grid).with_steps({ { 0, 0, 2 }, { 1, 1, -1 } }));
    const std::string gw_text = save_ground_works(gw);

    W0_CHECK(write_bytes_file(legacy_dir / "world.json", "{\"name\":\"联合迁移样本\",\"seed\":42}"), "写入旧 world.json 失败");
    W0_CHECK(write_bytes_file(legacy_dir / "memory" / "6068.txt", mem_text), "写入旧 memory/6068.txt 失败");
    W0_CHECK(write_bytes_file(legacy_dir / "works" / "6068.txt", gw_text), "写入旧 works/6068.txt 失败");

    zhouzhu::world_data::LegacyMigrationReport report;
    std::string err;
    W0_CHECK(zhouzhu::world_data::import_legacy_world_copy(legacy_dir, tmp.path / "new_world", report, err), err);
    W0_CHECK(report.source_untouched, "源旧档目录不得发生变动");

    std::unique_ptr<zhouzhu::world_data::WorldDataService> svc;
    zhouzhu::world_data::OpenRecoveryReport rec;
    W0_CHECK(zhouzhu::world_data::WorldDataService::open_world(tmp.path / "new_world", svc, rec, err), err);

    std::string read_mem, read_gw;
    W0_CHECK(svc->read_partition_bytes("legacy_memory/6068", read_mem, err), err);
    W0_CHECK(svc->read_partition_bytes("legacy_works/6068", read_gw, err), err);

    GroupMemory loaded_mem;
    GroundWorks loaded_gw;
    W0_CHECK(load_group_memory(read_mem, loaded_mem, err), "迁移后 GroupMemory 解码失败: " + err);
    W0_CHECK(load_ground_works(read_gw, loaded_gw, err), "迁移后 GroundWorks 解码失败: " + err);
    W0_CHECK(loaded_mem.ledgers_at == mem.ledgers_at && loaded_mem.plots.size() == 1, "迁移后 GroupMemory 内容不一致");
    W0_CHECK(loaded_gw.edits && loaded_gw.edits->cell_count() == 2 && loaded_gw.edits->step_at(0, 0) == 2,
            "迁移后 GroundWorks 内容不一致");

    // 只读核验正式发布包 game/planet/seed42
    const fs::path seed42_dir = fs::path(ZHOUZHU_SOURCE_DIR) / "game" / "planet" / "seed42";
    std::string before_seed42, after_seed42;
    zhouzhu::world_data::NaturalBaselineSpec seed42_spec;
    W0_CHECK(zhouzhu::world_data::inspect_planet_package_baseline(seed42_dir, seed42_spec, err),
            "只读检查 seed42 失败: " + err);
    const auto gid = zhouzhu::world_data::GenesisId::from_spec(seed42_spec);
    W0_CHECK(!gid.fingerprint.empty() && !seed42_spec.planet_digest.empty(), "seed42 摘要为空");
    (void)before_seed42;
    (void)after_seed42;

    std::cout << "[INTEROP] legacy_roundtrip_ok=true missing_fields=" << report.missing_fields.size()
              << " seed42_genesis=" << gid.fingerprint.substr(0, 20) << "...\n";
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
        { "w0_group_memory_baseline", test_w0_group_memory_baseline },
        { "w0_ground_works_baseline", test_w0_ground_works_baseline },
        { "w0_visit_cache_baseline", test_w0_visit_cache_baseline },
        { "w0_defect_resume_clock_truncation", test_w0_defect_resume_clock_truncation },
        { "w0_defect_human_sim_step_splitting", test_w0_defect_human_sim_step_splitting },
        { "w0_defect_human_sim_archive_precision_and_replay", test_w0_defect_human_sim_archive_precision_and_replay },
        { "w0_defect_natural_v2_and_kernel_time_reset", test_w0_defect_natural_v2_and_kernel_time_reset },
        { "w0_service_interop_legacy_and_seed42", test_w0_service_interop_legacy_and_seed42 },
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

    std::cout << "=== W0 基准汇总: " << passed << "/" << cases.size() << " 通过, 失败项=" << g_failures << " ===\n";
    return (passed == int(cases.size()) && g_failures == 0) ? 0 : 1;
}
