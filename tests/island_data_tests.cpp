// 只链接 zhouzhu_island_data。预期身份取自调用方，严禁从待验证的伴生档自证。
#include "island_data/island_package.h"
#include "generation/island_hydro.h"
#include "generation/watershed_archive.h"

#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <numeric>
#include <stdexcept>

namespace {
namespace fs = std::filesystem;
namespace data = zhouzhu::island_data;
namespace isl = skyisle::island;

void require(bool ok, const char *what) {
    if (!ok) throw std::runtime_error(what);
}

std::string read(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error(path.u8string());
    return {std::istreambuf_iterator<char>(file), {}};
}

template<class T>
T number(std::string_view s) {
    T value{};
    auto result = std::from_chars(s.data(), s.data() + s.size(), value);
    require(result.ec == std::errc{} && result.ptr == s.data() + s.size(), "参数无效");
    return value;
}

struct Files {
    std::string config, body, weather, hydro;

    data::IslandPackage load(const data::PackageIdentity &id) const {
        return data::read_island_package(id, config, body, weather, hydro);
    }
};

void reject(const data::PackageIdentity &id, const Files &files, const char *field) {
    try {
        files.load(id);
    } catch (const std::invalid_argument &) {
        std::cout << "rejected " << field << '\n';
        return;
    }
    throw std::runtime_error(std::string("错误输入被接受 ") + field);
}
} // namespace

int main(int argc, char **argv) try {
    require(argc == 10 || argc == 12,
        "zhouzhu_island_data_tests watershed seed node island day seconds config_sha1 island_sha1 ZWW1|ZWW2 [other.zib other-weather.bin]");
    const fs::path root = fs::u8path(argv[1]);
    const data::PackageIdentity expected{{number<uint64_t>(argv[2]), number<int64_t>(argv[3]),
        number<int32_t>(argv[4]), argv[8], number<int32_t>(argv[5]), number<double>(argv[6])}, argv[7]};
    const auto &id = expected.hydro;
    const auto prefix = "island-" + std::to_string(id.island);
    const Files files{read(root/"config.tsv"), read(root/(prefix+".zib")), read(root/"weather.bin"),
                      read(root/(prefix+".hydro"))};
    const auto package = files.load(expected);
    const auto &w = package.weather;
    GenConfig cfg;
    std::string error;
    if (!parse_gen_config(files.config, cfg, error)) throw std::runtime_error(error);
    const auto separate = gen_export::read_watershed_weather(
            reinterpret_cast<const uint8_t *>(files.weather.data()), files.weather.size(), id.node, cfg);
    require(separate.rain_mm == w.rain_mm && separate.temp_c == w.temp_c &&
            separate.antecedent_rain_mm == w.antecedent_rain_mm && separate.antecedent_temp_c == w.antecedent_temp_c,
            "独立天气读取与整包不一致");
    const auto &h = *package.hydro;
    const auto &b = *package.body;
    const auto magic = files.weather.substr(0, 4);
    require(magic == argv[9] && h.days().size() == w.rain_mm.size(), "天气版本或天数不匹配");
    require(w.antecedent_rain_mm.size() == (magic == "ZWW2" ? h.year_days : 0), "前期天气数量错误");
    const auto stores = h.moment(0, 0.).stores;
    const auto zero = b.solve_water_moment(w, 0, 0.);
    require(stores.snow_mm == zero.snow_mm && stores.fast_mm == zero.fast_mm / h.reference_runoff_ratio() &&
            stores.slow_mm == zero.slow_mm / h.reference_runoff_ratio(), "前期天气未正确建立零点库存");
    const auto moment = b.solve_water_moment(w, id.start_day, id.start_seconds);
    require(moment.day == id.start_day && moment.seconds == id.start_seconds &&
            moment.lake_stage_m.size() == b.lakes.size(), "天然水历初始化失败");
    const double rain = std::accumulate(w.rain_mm.begin(), w.rain_mm.end(), 0.);
    const auto total = h.integrate(0., h.days().size() * h.day_seconds);
    require(std::abs(total.rain_mm - rain) <= 1e-10 * std::max(1., rain), "游戏降水积分不符");
    const auto rebuilt = isl::HydroInput::build(gen_export::read_hydro_source(id, files.body, files.weather)).encode();
    require(std::string_view(reinterpret_cast<const char *>(rebuilt.data()), rebuilt.size()) == files.hydro,
            "按源重建 ZHY1 不一致");
    std::cout << "ZIB1 v5 + " << magic << " + ZHY1 OK, days=" << h.days().size()
              << " prior=" << w.antecedent_rain_mm.size() << " cells=" << h.cells().size()
              << " reaches=" << h.reaches() << " lakes=" << h.lakes() << " terrain=" << package.terrain_version
              << " hydro=" << package.hydro_version << " fast0=" << stores.fast_mm << " slow0=" << stores.slow_mm
              << " initial_river_m3s=" << h.initial().river_out_m3s << " rain_mm=" << rain << '\n';

    auto wrong = expected;
    wrong.hydro.seed ^= 1;
    reject(wrong, files, "seed");
    wrong = expected;
    wrong.hydro.node ^= 1;
    reject(wrong, files, "node");
    wrong = expected;
    wrong.hydro.island ^= 1;
    reject(wrong, files, "island");
    wrong = expected;
    wrong.hydro.island_sha1[0] ^= 1;
    reject(wrong, files, "island_sha1");
    wrong = expected;
    wrong.hydro.start_day ^= 1;
    reject(wrong, files, "day");
    wrong = expected;
    wrong.hydro.start_seconds += 0.25;
    reject(wrong, files, "seconds");
    auto bad = files;
    bad.config += "\n# different configuration\n";
    reject(expected, bad, "config");
    bad = files;
    bad.body[4] ^= 1;
    reject(expected, bad, "ZIB version");
    bad = files;
    bad.weather[3] = '9';
    reject(expected, bad, "ZWW version");
    auto accepted_weather = w;
    require(!gen_export::try_read_watershed_weather(reinterpret_cast<const uint8_t *>(bad.weather.data()),
                bad.weather.size(), id.node, cfg, accepted_weather, error) && !error.empty() &&
            accepted_weather.rain_mm == w.rain_mm && accepted_weather.temp_c == w.temp_c &&
            accepted_weather.antecedent_rain_mm == w.antecedent_rain_mm,
            "宿主拒绝错误天气时应保留已接受的天气");
    bad = files;
    bad.hydro[4] ^= 1;
    reject(expected, bad, "ZHY version");
    bad = files;
    bad.hydro.replace(0, 4, "ZHWS");
    reject(expected, bad, "ZHWS");
    bad = files;
    bad.hydro.back() ^= 1;
    reject(expected, bad, "ZHY CRC");
    auto accepted_body = package.body;
    auto accepted_input = package.hydro;
    error.clear();
    require(!gen_export::try_read_island_hydro(id, bad.body, bad.weather, bad.hydro,
                accepted_body, accepted_input, error) && error.find("CRC32") != std::string::npos &&
            accepted_body == package.body && accepted_input == package.hydro,
            "宿主拒绝错误供水时应保留已接受的岛体和供水");
    if (argc == 12) {
        bad = files;
        bad.body = read(fs::u8path(argv[10]));
        reject(expected, bad, "other terrain");
        bad = files;
        bad.weather = read(fs::u8path(argv[11]));
        reject(expected, bad, "other weather");
    }
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
