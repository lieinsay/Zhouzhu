#pragma once

// 仅由 planet --atlas 2 使用的本机可再生缓存。只存本机程序的阶段数据，不作为导入格式。
// 三维操作台按生成器可执行文件 SHA-256 隔离缓存树，阶段键再绑定规则和直接输入。
#include "generation/gen_core.h"
#include "generation/py_format.h"

#include <cstring>
#include <stdexcept>
#include <type_traits>

namespace planet_cache {
namespace pl = skyisle::planet;

struct Keys {
    std::string planet, winds, islands, climate;
    Keys(const skyisle::Config &cfg, uint64_t seed) {
        std::string a, b, c, d;
        auto field = [&](const std::string &key, const std::string &value) {
            const std::string line = key + "=" + value + "\n";
            // ②只使用带界和自转缩放，③依赖②与半径。轴倾角不改变它们。
            if (key.find("s01.") == 0 || (key.find("s02.") == 0 && key.find("_top_deg") != std::string::npos)) a += line;
            if (key.find("s02.") == 0 || key == "shared.grid_res_deg" || key == "s01.planet.rotation_period_hr" ||
                    key == "s01.planet.held_hou_scaling") b += line;
            if (key.find("s03.") == 0 || key == "shared.scale.total_land_km2" || key == "s01.planet.radius_km") c += line;
            if (key.find("s04.") == 0) d += line;
        };
        for (const auto &kv : cfg.num) field(kv.first, pyfmt::repr(kv.second));
        for (const auto &kv : cfg.str) field(kv.first, kv.second);
        for (const auto &kv : cfg.vec) {
            std::string v;
            for (double x : kv.second) v += pyfmt::repr(x) + ",";
            field(kv.first, v);
        }
        planet = pyfmt::sha1_hex("natural2/1\n" + a);
        winds = pyfmt::sha1_hex("natural2/2\n" + b);
        islands = pyfmt::sha1_hex("natural2/3\n" + winds + std::to_string(seed) + "\n" + c);
        climate = pyfmt::sha1_hex("natural2/4\n" + planet + islands + d);
    }
};

// 只按已知结构和配置长度读写标量和向量，不从缓存取尺寸分配内存。
class Archive {
    std::string &bytes;
    size_t offset = 0;
    bool loading;

    void transfer(void *ptr, size_t n) {
        if (loading) {
            if (n > bytes.size() - offset) throw std::runtime_error("缓存长度不符");
            std::memcpy(ptr, bytes.data() + offset, n);
            offset += n;
        } else bytes.append(static_cast<const char *>(ptr), n);
    }
public:
    Archive(std::string &data, bool load) : bytes(data), loading(load) {}
    template<class... T> void numbers(T&... fields) {
        static_assert((std::is_arithmetic_v<T> && ...));
        (transfer(&fields, sizeof(T)), ...);
    }
    template<class T> void array(size_t n, std::vector<T> &v) {
        static_assert(std::is_arithmetic_v<T>);
        if (loading) v.resize(n);
        if (n != v.size()) throw std::runtime_error("缓存向量长度异常");
        transfer(v.data(), n * sizeof(T));
    }
    template<class... T> void arrays(size_t n, T&... fields) { (array(n, fields), ...); }
    void finish() {
        if (loading && offset != bytes.size()) throw std::runtime_error("缓存有多余字节");
    }
};

// ①的历法推导很小，每次重新执行。②③保留原生双精度，不能用 ZZPL 舍入后的网页列续算。
inline void winds(Archive &ar, pl::Winds &w) {
    ar.numbers(w.g.lat, w.g.lon, w.g.radius_deg);
    ar.arrays(w.ax.size(), w.u, w.v, w.band);
}

inline void islands(Archive &ar, pl::Islands &i, int n, int plates) {
    ar.arrays(n, i.lat, i.lon, i.area, i.height, i.territory, i.land_frac, i.main_frac, i.main_area, i.wall,
              i.age, i.density_at, i.plate, i.layered, i.in_stack, i.nearest_km, i.spacing_km, i.separation, i.geometry);
    ar.arrays(n * 3, i.xyz);
    ar.arrays(plates * 3, i.seeds_xyz);
    ar.arrays(i.ax.size(), i.plate_id, i.btype, i.boundary_kernel, i.conv_kernel, i.plate_age, i.factor, i.density);
    ar.numbers(i.f0);
}

class Cache {
    std::string folder;
    std::string path(const std::string &key) const { return folder + "/" + key + ".stage"; }
public:
    explicit Cache(std::string directory) : folder(std::move(directory)) {}

    template<class Load> const char *restore(const std::string &key, Load unpack) const {
        if (folder.empty()) return "full";
        std::string bytes;
        if (!gen_core::read_file(path(key), bytes)) return "miss";
        if (bytes.size() < 40 || bytes.substr(0,40) != pyfmt::sha1_hex(key + bytes.substr(40))) return "invalid";
        bytes.erase(0,40);
        try {
            unpack(bytes);
            return "hit";
        } catch (const std::runtime_error &) { return "invalid"; }
    }
    void save(const std::string &key, const std::string &bytes) const {
        if (folder.empty()) return;
        std::string error;
        if (!gen_core::write_file(path(key), pyfmt::sha1_hex(key + bytes) + bytes, error))
            throw std::runtime_error("写阶段缓存失败 " + error);
    }
    template<class Codec, class Compute, class Report>
    void stage(const std::string &key, Codec codec, Compute compute, Report report) const {
        const std::string state = restore(key, [&](std::string &bytes) {
            Archive ar(bytes, true);
            codec(ar);
            ar.finish();
        });
        report(state, key);
        if (state == "hit") return;
        compute();
        if (!folder.empty()) {
            std::string bytes;
            Archive ar(bytes, false);
            codec(ar);
            save(key, bytes);
        }
    }
};

template<class Report>
std::string run(const skyisle::Config &cfg, uint64_t seed, const std::string &directory, Report report) {
    if (!pl::natural_v2(cfg)) throw std::invalid_argument("阶段缓存仅适用于自然世界 v2");
    const auto n = cfg.geti("s03.islands.n_islands"), plates = cfg.geti("s03.plates.n_plates");
    if (n < 17 || n > 20000 || plates < 2 || plates > 512 || cfg.get("shared.grid_res_deg") != 1.)
        throw std::invalid_argument("岛群数、板块数或网格超出自然世界 v2 范围");
    const Cache cache(directory);
    const Keys keys(cfg, seed);
    pl::World world;
    report(1,"derive",keys.planet);
    world.planet = pl::stage1(cfg);
    world.winds.ax = pl::grid_axes(1.);
    cache.stage(keys.winds, [&](Archive &ar) { winds(ar, world.winds); },
        [&] { world.winds = pl::stage2(cfg, world.planet); },
        [&](const auto &state, const auto &key) { report(2,state,key); });
    world.islands.ax = world.winds.ax;
    cache.stage(keys.islands, [&](Archive &ar) { islands(ar, world.islands, n, plates); },
        [&] { world.islands = pl::stage3(cfg, seed, world.planet, world.winds); },
        [&](const auto &state, const auto &key) { report(3,state,key); });
    std::string planet;
    const std::string state = cache.restore(keys.climate, [&](std::string &bytes) { planet.swap(bytes); });
    report(4,state,keys.climate);
    if (state != "hit") world.climate = pl::stage4(cfg, seed, world.planet, world.winds, world.islands);
    report(5,"write","");
    if (state != "hit") {
        planet = gen_export::planet_bin(world, seed, "seed" + std::to_string(seed) + " natural-v2", &cfg);
        cache.save(keys.climate, planet);
    }
    return planet;
}

} // namespace planet_cache
