// 同步宿主示例。实岛与合成槽只有输入不同，工程、水账、折叠和存读走同一条路径。
#include "water_host.h"

namespace {
using namespace water_host;
constexpr auto usage =
    "zhouzhu_water_check --tank OUT_DIR\n"
    "zhouzhu_water_check --island GROUP_DIR SEED NODE ISLAND CALENDAR_DAY CONFIG_SHA1 ISLAND_SHA1 ZWW1|ZWW2 OUT_DIR";

void check(const Scene &scene, const fs::path &out) {
    const auto &id = scene.opening.identity;
    JobPool pool;
    pool.start(4);
    auto live = scene.opening.start(pool, budget, scene.x, scene.z, 0.);
    const auto initial = sample(*live, scene);
    require(live->fine() && live->audit().elapsed_s == 0 && live->audit().hydro_supply_m3 == 0,
            "水窗开局时刻或供水无效");
    advance(*live, .05);
    const auto natural = sample(*live, scene);

    WaterWorks works;
    WaterWorkSource source{scene.x, scene.z, 0., 4., 4., 1.};
    source.start_s = live->audit().elapsed_s;
    works.sources.emplace(works.next_id++, source);
    ++works.revision;
    live->install(works);
    advance(*live, .125);
    require(live->audit().artificial_in_m3 > 0, "工程没有实际注水");
    const auto injected = sample(*live, scene);

    // 同步宿主在完成步之后撤窗，按已接管库存导出。连续轨不经过读档或回滚。
    live->sleep();
    const auto frame = live->snapshot();
    const auto bytes = encode_water_state(frame.export_state(id, false));
    DynamicWaterState saved;
    std::string error;
    if (!try_read_water_state(bytes, id, saved, error)) throw std::runtime_error(error);
    auto wrong = id;
    wrong.hydro_version ^= 1;
    require(!try_read_water_state(bytes, wrong, saved, error) && !error.empty(), "未拒绝 ZHWS 身份错配");
    auto corrupt = bytes;
    corrupt.back() ^= 1;
    require(!try_read_water_state(corrupt, id, saved, error) && !error.empty(), "未拒绝 ZHWS 损坏");
    require(encode_water_state(saved) == bytes, "拒绝后已接受的存档发生变化");
    if (!try_read_water_state(bytes, id, saved, error)) throw std::runtime_error(error);
    TiledMacroWater restored(scene.opening.terrain, pool, budget, 0.);
    restored.import_state(saved, id, false);
    require(saved.works.sources.size() == 1 && live->audit().elapsed_s == restored.audit().elapsed_s &&
            live->audit().current_m3 == restored.audit().current_m3, "ZHWS 恢复不一致");
    live->catchup_macro(1.);
    restored.catchup_macro(1.);
    const auto continuous = sample(*live, scene);
    const auto resumed = sample(restored, scene);
    require(live->audit().artificial_in_m3 > saved.budget.artificial_in_m3, "工程未持续供水");
    const double delta = resumed.stock - continuous.stock;
    if (continuous.readings() != resumed.readings() ||
            !(std::abs(delta) / std::max(1., continuous.stock) < mass_tolerance)) {
        std::ostringstream message;
        message << "续算差异 continuous=" << continuous << " resumed=" << resumed;
        throw std::runtime_error(message.str());
    }

    require(fs::create_directory(out), "输出目录已存在");
    const auto path = out / "accepted.tmp";
    std::ofstream file(path, std::ios::binary);
    file.write(bytes.data(), bytes.size());
    file.close();
    require(file.good() && read(path) == bytes, "ZHWS 写入或读回失败");
    fs::rename(path, out / "accepted.zhws");
    std::cout << std::setprecision(17) << R"({"ok":true,"input":")" << scene.weather
              << R"(","seed":")" << id.seed << R"(","node":)" << id.node << R"(,"island":)" << id.island
              << R"(,"day":)" << id.opening_day << R"(,"terrain_version":")" << id.terrain_version
              << R"(","hydro_version":")" << id.hydro_version << R"(","x":)" << scene.x << R"(,"z":)" << scene.z
              << R"(,"opening":)" << initial << R"(,"natural":)" << natural << R"(,"injected":)" << injected
              << R"(,"zhws_bytes":)" << bytes.size() << R"(,"saved_s":)" << saved.budget.elapsed_s
              << R"(,"saved_m3":)" << saved.budget.current_m3 << R"(,"rejected_mismatch":true,"rejected_crc":true)"
              << R"(,"stock_delta_m3":)" << delta
              << R"(,"continuous":)" << continuous << R"(,"resumed":)" << resumed << "}\n";
}
} // namespace

int main(int argc, char **argv) try {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage << '\n';
        return 0;
    }
    const bool synthetic = argc == 3 && std::string_view(argv[1]) == "--tank";
    if (!synthetic && !(argc == 11 && std::string_view(argv[1]) == "--island")) {
        std::cerr << usage << '\n';
        return 2;
    }
    const auto out = fs::u8path(argv[argc - 1]);
    require(!fs::exists(out), "请指定全新的输出目录");
    check(synthetic ? tank() : island(argv), out);
    return 0;
} catch (const std::exception &e) {
    std::cerr << "water_check " << e.what() << '\n';
    std::cout << "{\"ok\":false}\n";
    return 1;
}
