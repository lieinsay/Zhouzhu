// 进程内生成的命令行版（行星计划 P6e）：与游戏里跑的是同一份代码（src/generation/gen_core.*、src/generation/gen_export.*，生成器的 C++ 核心库），
// 不要 Godot、不要 Python。拿来与 Python 那条路（tools/zhouzhu_gen.py）逐字节对照、量速度、离线补包。
//
//   zhouzhu_gen group --config <config.tsv> --seed N --node N --out <岛群包目录> [--lod-dir <粗版目录>] [--calendar-day <含日内小数的实际历日>]
//   zhouzhu_gen group --config <config.tsv> --seed N --nodes a,b,c --out-root <目录> [--lod-dir <粗版目录>]   （一批：行星层只算一回，包在 <目录>/<节点>/）
//   group 加 --lod-layout <已有 lods.bin>，按每群原有的远景档位从成熟床面重采样。未给 --lod-dir 时，远景随岛群包保存。
//   单群可用 --watershed-island N --watershed-checkpoint <state-N.bin> 从匹配的床面、天气和历日继续制包。
//   group --visit-bytes N 在空输出路径生成逐岛 ZIB1 v5、内置粗版和前期天气，限制整包逻辑字节。
//   加 --hydro-island I|all 为指定岛或全群生成 ZHY1。--calendar-day D 指定首年开局历日（含小数，默认 0）。
//   group --previous-weather-year 1 用同群前一年的降水与温度初始化积雪及快、慢产流库存。
//   compact-watershed --config <config.tsv> --node N --watershed-island I --source <watershed目录> --out <新目录>
//   zhouzhu_gen lods  --config <config.tsv> --seed N --nodes a,b,c --lod-dir <粗版目录>
//   zhouzhu_gen world --config <config.tsv> --seed N --world <世界目录> [--calendar-day <出生群的历日>]
//   zhouzhu_gen planet --config <config.tsv> --seed N --out <目录>   （只写 planet.bin / lods.bin / weather.bin，同新建世界时的行星包）
//   planet 加 --atlas 2 使用自然世界规则。--atlas 1 仅供历史配置对照。种子与 ZZPL 头一致为 uint32。
//   nature-group --config 组合配置 --planet 原行星包 --seed N --node N --out 新目录
//   nature-view --config 群配置 --source 供水目录 --seed N --node N --island 岛号 --mode whole|window|section|point|inspect --out 文件
//     window / section / point 使用 --x --z --span（群坐标米），overview 模式的 --island 参数为本群岛数。
//   zhouzhu_gen near-lods --config <config.tsv> --seed N --lods <lods.bin> --near N [--near-res 500] [--near-radius 600] [--out <lods.bin>]
//     （换行星包里「开局周围那一圈」的细一档粗版（D11）：留下每群的第一条（全行星那一档），丢掉后面的（旧的一圈），
//       再给 --near 那一群 --near-radius km 内（群心之间的大圆距离）的每一群生成 --near-res 米一档、按节点排在后面——
//       同 tools/export_planet.py --near N --near-res 500 --near-radius 600 写出的 lods.bin；--out 缺省就地改写）
// 输出（stdout）一行一件：节点、各段用时（秒）。
#include "world/start_location.h"
#include "planet_cache.h"
#include "nature/body_group.h"
#include "nature/body_view.h"
#include "nature/body_overview.h"
#include <chrono>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iostream>
#include <filesystem>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "generation/gen_core.h"
#include "generation/gen_export.h"
#include "generation/py_format.h"
#include "generation/scipy_edt.h"
#include "generation/watershed_archive.h"
#include "skyisle/grid.hpp"

namespace {

double now_s() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

std::vector<int64_t> parse_nodes(const std::string &p_s) {
    std::vector<int64_t> out;
    size_t a = 0;
    while (a < p_s.size()) {
        size_t b = p_s.find(',', a);
        if (b == std::string::npos) {
            b = p_s.size();
        }
        if (b > a) {
            out.push_back(std::atoll(p_s.substr(a, b - a).c_str()));
        }
        a = b + 1;
    }
    return out;
}

int usage() {
    std::fprintf(stderr, "zhouzhu_gen group|lods|world|planet|near-lods|compact-watershed --config <config.tsv> ...（见 tools/zhouzhu_gen.cpp 开头）\n");
    std::fprintf(stderr, "group --node N --out DIR --visit-bytes BYTES [--hydro-island I|all [--calendar-day D]]\n");
    return 2;
}

template<class T>
bool parse_id(const std::string &text, T &value) {
    const auto r = std::from_chars(text.data(), text.data() + text.size(), value);
    return r.ec == std::errc{} && r.ptr == text.data() + text.size() && value >= 0;
}

int compact_watershed(const std::map<std::string,std::string>& args,const GenConfig& cfg) {
    namespace fs=std::filesystem;
    const auto node_arg=args.find("--node"),island_arg=args.find("--watershed-island");
    if(node_arg==args.end() || island_arg==args.end() || !args.count("--source") || !args.count("--out"))return usage();
    int64_t node;int island;
    if(!parse_id(node_arg->second,node)||!parse_id(island_arg->second,island))return usage();
    const fs::path source=fs::u8path(args.at("--source")),target=fs::absolute(fs::u8path(args.at("--out")));
    if(source.empty() || fs::exists(target))throw std::invalid_argument("水文转码需要一个新的输出目录");
    const std::string suffix=std::to_string(island)+".bin",bed_file="bed-"+suffix,state_file="state-"+suffix;
    auto read=[&](const std::string& file){
        std::string bytes;
        if(!gen_core::read_file((source/file).u8string(),bytes))throw std::runtime_error("无法读取 "+file);
        return bytes;
    };
    auto data=[](const std::string& bytes){return reinterpret_cast<const uint8_t*>(bytes.data());};
    auto crc=[&](const std::string& bytes){return gen_export::watershed_checksum(data(bytes),bytes.size());};
    const auto original=read(bed_file),weather=read("weather.bin"),checkpoint=read(state_file);
    const auto bed=gen_export::read_watershed_bed(data(original),original.size(),node,island,cfg);
    gen_export::read_watershed_weather(data(weather),weather.size(),node,cfg);
    const auto at=skyisle::island::watershed_moment(cfg.island,0,0.);
    auto state=skyisle::island::prepare_watershed_replay(bed.terrain,bed.forming_config,at);
    gen_export::restore_watershed_checkpoint(state,data(checkpoint),checkpoint.size(),node,cfg,crc(original),crc(weather));
    auto encoding=cfg;
    encoding.island.num["watershed.predictive_archive"]=1.;
    const auto smaller=gen_export::watershed_bed_bin(bed,node,encoding);
    const auto bound=gen_export::watershed_checkpoint_bin(state,node,cfg,crc(smaller),crc(weather));
    fs::create_directories(target.parent_path());
    fs::path pending=target;
    pending+=std::string(".pending-")+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    if(!fs::create_directory(pending))throw std::runtime_error("无法建立独立的转码暂存目录");
    try {
        std::string error;
        for(const auto& file:std::vector<std::pair<std::string,const std::string*>>{
                {bed_file,&smaller},{state_file,&bound},{"weather.bin",&weather},{"config.tsv",&cfg.text}}) {
            if(!gen_core::write_file((pending/file.first).u8string(),*file.second,error))throw std::runtime_error(error);
        }
        fs::rename(pending,target);
    } catch(...) {
        std::error_code ignored;
        for(const auto& name:{bed_file,state_file,std::string("weather.bin"),std::string("config.tsv")})fs::remove(pending/name,ignored);
        fs::remove(pending,ignored);
        throw;
    }
    return 0;
}

// lods.bin（export_planet.write_lods / gen_export::lods_bin 的格式）读回成一条条；格距、左上角是 f32，读回再写逐位不变
bool parse_lods(const std::string &p_bytes, std::vector<gen_export::LodEntry> &r_entries, std::string &r_error) {
    auto get = [&](size_t p_at, auto &r_value) {
        std::memcpy(&r_value, p_bytes.data() + p_at, sizeof(r_value));
    };
    if (p_bytes.size() < 12 || p_bytes.compare(0, 4, "ZZLD") != 0) {
        r_error = "不是 lods.bin";
        return false;
    }
    uint32_t version = 0, count = 0;
    get(4, version);
    get(8, count);
    constexpr size_t ROW = 4 + 4 * 3 + 2 * 4 + 8 + 4;
    if (version != 1 || p_bytes.size() < 12 + size_t(count) * ROW) {
        r_error = "lods.bin 版本不对或索引不全";
        return false;
    }
    r_entries.clear();
    for (uint32_t k = 0; k < count; k++) {
        const size_t at = 12 + size_t(k) * ROW;
        uint32_t node = 0, bytes = 0;
        float res = 0.0f, ox = 0.0f, oy = 0.0f;
        uint16_t rows = 0, cols = 0, n_islands = 0;
        uint64_t off = 0;
        get(at, node);
        get(at + 4, res);
        get(at + 8, ox);
        get(at + 12, oy);
        get(at + 16, rows);
        get(at + 18, cols);
        get(at + 20, n_islands);
        get(at + 24, off);
        get(at + 32, bytes);
        if (off + bytes > p_bytes.size()) {
            r_error = "lods.bin 第 " + std::to_string(k) + " 条的数据越界";
            return false;
        }
        gen_export::LodEntry e;
        e.node = node;
        e.res_m = res;
        e.origin_x = ox;
        e.origin_y = oy;
        e.rows = rows;
        e.cols = cols;
        e.n_islands = n_islands;
        e.blob = p_bytes.substr(size_t(off), bytes);
        r_entries.push_back(std::move(e));
    }
    return true;
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 2) {
        return usage();
    }
    const std::string cmd = argv[1];
    if (cmd == "repr" && argc == 4) {
        // 对照 Python 的写法用：输入一行一个 double 的 64 位十六进制，输出 repr / format(x, "g") / repr(round(x, 1)) / repr(round(x, 3))
        std::string in, out;
        if (!gen_core::read_file(argv[2], in)) {
            return 2;
        }
        size_t a = 0;
        while (a < in.size()) {
            size_t b = in.find('\n', a);
            if (b == std::string::npos) {
                b = in.size();
            }
            const std::string line = in.substr(a, b - a);
            a = b + 1;
            if (line.empty()) {
                continue;
            }
            const uint64_t bits = std::strtoull(line.c_str(), nullptr, 16);
            double x;
            std::memcpy(&x, &bits, 8);
            out += pyfmt::repr(x) + "\t" + pyfmt::fmt_g(x) + "\t" + pyfmt::repr(skyisle::pyround(x, 1)) + "\t" + pyfmt::repr(skyisle::pyround(x, 3)) + "\n";
        }
        std::string error;
        return gen_core::write_file(argv[3], out, error) ? 0 : 1;
    }
    if (cmd == "edt" && argc == 4) {
        // 对照 scipy 用：输入 u32 H、u32 W、H·W 个字节（非 0 = 不是特征），输出最近特征的行、列（int32 各 H·W 个）
        std::string in;
        if (!gen_core::read_file(argv[2], in) || in.size() < 8) {
            return 2;
        }
        uint32_t h = 0, w = 0;
        std::memcpy(&h, in.data(), 4);
        std::memcpy(&w, in.data() + 4, 4);
        std::vector<int32_t> fr, fc;
        scipy_nd::feature_transform(reinterpret_cast<const uint8_t *>(in.data() + 8), int(h), int(w), fr, fc);
        std::string out(reinterpret_cast<const char *>(fr.data()), fr.size() * 4);
        out.append(reinterpret_cast<const char *>(fc.data()), fc.size() * 4);
        std::string error;
        return gen_core::write_file(argv[3], out, error) ? 0 : 1;
    }
    std::map<std::string, std::string> a;
    if (argc % 2 != 0) return usage();
    for (int k = 2; k + 1 < argc; k += 2) {
        if (!a.emplace(argv[k], argv[k + 1]).second) return usage();
    }
    std::optional<int> hydro_island;
    if (a.count("--hydro-island")) {
        int island = -1;
        int64_t node;
        if (cmd != "group" || !a.count("--visit-bytes") || !a.count("--node") || a.count("--nodes") ||
                !parse_id(a.at("--node"), node) || a.count("--watershed-island") || a.count("--previous-weather-year") ||
                a.count("--out") == a.count("--out-root") ||
                a.at(a.count("--out") ? "--out" : "--out-root").empty() ||
                (a.at("--hydro-island") != "all" && !parse_id(a.at("--hydro-island"), island))) return usage();
        hydro_island = island;
    }
    if (a.count("--watershed-checkpoint") && (cmd != "group" || !a.count("--node") || a.count("--nodes") ||
            !a.count("--watershed-island") || a["--watershed-checkpoint"].empty())) return usage();
    if (a.count("--previous-weather-year") && (cmd != "group" || a["--previous-weather-year"] != "1")) return usage();
    std::string text;
    if (!a.count("--config") || !gen_core::read_file(a["--config"], text)) {
        std::fprintf(stderr, "读不了配置 %s\n", a.count("--config") ? a["--config"].c_str() : "（没给 --config）");
        return 2;
    }
    GenConfig cfg;
    std::string error;
    if (!parse_gen_config(text, cfg, error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 2;
    }
    if(cmd=="compact-watershed") {
        try {return compact_watershed(a,cfg);}
        catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
    }
    int64_t parsed_seed = 42;
    if (a.count("--seed")) {
        const auto &value = a.at("--seed");
        const auto r = std::from_chars(value.data(), value.data() + value.size(), parsed_seed);
        if (r.ec != std::errc{} || r.ptr != value.data() + value.size()) return usage();
    }
    const uint64_t seed = uint64_t(parsed_seed);
    if (cmd=="nature-view") {
        int node,id;
        if (!parse_id(a["--node"],node) || !parse_id(a["--island"],id) || !a.count("--source") ||
            !a.count("--seed") || !a.count("--out") || !a.count("--mode")) return usage();
        try {
            auto number=[&](const std::string &key) {
                if (!a.count(key)) return 0.;
                const auto &v=a.at(key);
                size_t pos;
                const double value=std::stod(v,&pos);
                if (pos!=v.size() || !std::isfinite(value)) throw std::invalid_argument("坐标或跨度无效");
                return value;
            };
            if (a["--mode"]=="overview") nature::overview(cfg,seed,node,id,a["--source"],a["--out"]);
            else nature::view(cfg,seed,node,id,a["--source"],a["--out"],a["--mode"],number("--x"),number("--z"),number("--span"));
            return 0;
        } catch(const std::exception &e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
    }
    if (cmd=="nature-batch") {
        // 服务从 .groups 启动。进程内只复用相同行星和群界，逐行接收群号和独立运行目录编号。
        const auto &version=a["--version"];
        constexpr const char *hex="0123456789abcdef";
        if(!a.count("--seed") || version.size()!=32 || version.find_first_not_of(hex)!=std::string::npos)return usage();
        try {
            std::string line;
            auto cache=a["--cache"];
            while(std::getline(std::cin,line)) {
                const auto pos=line.find(' ');
                int node;
                if(pos==std::string::npos || !parse_id(line.substr(0,pos),node) || node<0)return usage();
                const auto run=line.substr(pos+1);
                if(run.size()!=36 || run.find_first_not_of("0123456789abcdef-")!=std::string::npos)return usage();
                const auto dir=version+"-"+std::to_string(node)+"/"+run+"/";
                if(nature::read(dir+"input.tsv")!=cfg.text)throw std::runtime_error("批次内岛群配置发生变化");
                nature::group(cfg,seed,node,dir+"planet.bin",dir+"group",cache);
                cache.clear(); // 后续群使用进程内同一份已核对的群界。
                nature::event("complete",node,0);
            }
            return 0;
        } catch(const std::exception &e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
    }
    if (cmd=="nature-group") {
        int node;
        if (!parse_id(a["--node"],node) || !a.count("--planet") || !a.count("--seed") || !a.count("--out")) return usage();
        try {
            nature::group(cfg,seed,node,a["--planet"],a["--out"],a["--cache"]);
            return 0;
        } catch(const std::exception &e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
    }
    const double t0 = now_s();
    const bool natural = skyisle::planet::natural_v2(cfg.planet);
    if (natural || a.count("--atlas")) {
        if (cmd != "planet" || (a.count("--atlas") && a["--atlas"] != (natural ? "2" : "1")) ||
                a["--out"].empty() || seed > UINT32_MAX) {
            std::fprintf(stderr, "请核对行星命令和规则版本，atlas 2 仅接受 natural.version=2 的行星配置\n");
            return 2;
        }
        // 和 planet::run 同一组纯计算。单次导出无需创建游戏缓存或准备单岛视图。
        auto stage = [t0](int index) {
            std::printf("atlas %d %.3f\n", index, now_s() - t0);
            std::fflush(stdout);
        };
        try {
            namespace pl = skyisle::planet;
            if (natural) {
                const std::string bytes = planet_cache::run(cfg.planet, seed, a["--cache"],
                    [t0](int index, const std::string &state, const std::string &key) {
                        std::printf("atlas %d %.3f %s %s\n", index, now_s()-t0, state.c_str(), key.c_str());
                        std::fflush(stdout);
                    });
                if (!gen_core::write_file(a["--out"] + "/planet.bin", bytes, error)) throw std::runtime_error(error);
                return 0;
            }
            pl::World w;
            stage(1);
            w.planet = pl::stage1(cfg.planet);
            stage(2);
            w.winds = pl::stage2(cfg.planet, w.planet);
            stage(3);
            w.islands = pl::stage3(cfg.planet, seed, w.planet, w.winds);
            stage(4);
            w.climate = pl::stage4(cfg.planet, seed, w.planet, w.winds, w.islands);
            stage(5);
            const std::string source = "seed" + std::to_string(seed) + " " + gen_core::generator_commit();
            if (!gen_core::write_file(a["--out"] + "/planet.bin", gen_export::planet_bin(w, seed, source, &cfg.planet), error)) {
                std::fprintf(stderr, "%s\n", error.c_str());
                return 1;
            }
            return 0;
        } catch (const std::exception &e) {
            std::fprintf(stderr, "%s\n", e.what());
            return 1;
        }
    }
    double calendar_day = 0.0;
    if ((cmd == "group" || cmd == "world") && a.count("--calendar-day")) {
        const std::string &value = a["--calendar-day"];
        char *end = nullptr;
        calendar_day = std::strtod(value.c_str(), &end);
        if (end == value.c_str() || *end || !(calendar_day >= 0 && calendar_day < std::numeric_limits<int>::max())) return usage();
    }
    if (cmd == "world") {
        gen_core::WorldResult r;
        if (!gen_core::make_world(cfg, seed, a["--world"], nullptr, r, error, calendar_day, world_start::choose)) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 1;
        }
        std::printf("world seed %llu spawn %lld", static_cast<unsigned long long>(seed), static_cast<long long>(r.spawn));
        for (const auto &kv : r.seconds) {
            std::printf(" %s %.2f", kv.first.c_str(), kv.second);
        }
        std::printf("\n");
        return 0;
    }
    const std::shared_ptr<const gen_core::PlanetState> ps = gen_core::planet_state(cfg, seed);
    std::printf("planet seed %llu %.2f s\n", static_cast<unsigned long long>(seed), ps->seconds);
    if (cmd == "planet") {
        const std::string out = a["--out"];
        const std::string source = ps->run + " " + gen_core::generator_commit();
        if (!gen_core::write_file(out + "/planet.bin", gen_export::planet_bin(ps->world, seed, source), error) ||
                !gen_core::write_file(out + "/lods.bin", gen_export::lods_bin({}), error) ||
                !gen_core::write_file(out + "/weather.bin",
                        gen_export::weather_bin({}, { cfg.island.get("climate.precip_mm_min", 150.0), cfg.island.get("climate.precip_mm_max", 4000.0),
                                                            cfg.island.get("climate.precip_mm_exp", 1.3) },
                                source),
                        error)) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 1;
        }
        return 0;
    }
    if (cmd == "group") {
        std::vector<int64_t> nodes = a.count("--nodes") ? parse_nodes(a["--nodes"]) : std::vector<int64_t>{ std::atoll(a["--node"].c_str()) };
        std::map<int64_t,std::vector<double>> layout;
        if (a.count("--lod-layout")) {
            std::string bytes;
            std::vector<gen_export::LodEntry> entries;
            if (!gen_core::read_file(a["--lod-layout"],bytes) || !parse_lods(bytes,entries,error)) {
                std::fprintf(stderr,"读不了粗版档位 %s：%s\n",a["--lod-layout"].c_str(),error.c_str());
                return 1;
            }
            for (const auto &entry:entries) layout[entry.node].push_back(entry.res_m);
        }
        int failed = 0;
        uint64_t visit_bytes=0;
        if (a.count("--visit-bytes")) {
            const auto &value=a["--visit-bytes"];
            const auto parsed=std::from_chars(value.data(),value.data()+value.size(),visit_bytes);
            if (parsed.ec!=std::errc{} || parsed.ptr!=value.data()+value.size() || !visit_bytes ||
                (a.count("--calendar-day") && !hydro_island) || a.count("--lod-dir")) return usage();
        }
        int selected_island=-1;
        if (a.count("--watershed-island")) {
            const auto& value=a["--watershed-island"];
            const auto parsed=std::from_chars(value.data(),value.data()+value.size(),selected_island);
            if (nodes.size()!=1 || parsed.ec!=std::errc{} || parsed.ptr!=value.data()+value.size() || selected_island<0) return usage();
        }
        for (int64_t node : nodes) {
            const std::string out = a.count("--out-root") ? a["--out-root"] + "/" + std::to_string(node) : a["--out"];
            gen_core::GroupTimes t;
            auto &resolutions=layout[node];
            if (a.count("--lod-layout") && resolutions.empty()) resolutions.push_back(2000.);
            auto generate = [&](gen_core::GenStatus *status) {
                return gen_core::make_group(*ps, node, out, a.count("--lod-dir") ? a["--lod-dir"] : std::string(),
                    a["--config"], status, 0.0, 1.0, t, error, resolutions, calendar_day, selected_island,
                    a.count("--watershed-checkpoint") ? a["--watershed-checkpoint"] : std::string(), a.count("--previous-weather-year")!=0,
                    visit_bytes, hydro_island);
            };
            bool ok;
            if (selected_island>=0) {
                gen_core::GenStatus status;
                auto job=std::async(std::launch::async,generate,&status);
                std::string previous;
                while (job.wait_for(std::chrono::seconds(2))!=std::future_status::ready) {
                    const auto update=status.take();
                    if (update.text.empty() || update.text==previous) continue;
                    previous=update.text;
                    std::fprintf(stderr,"%s\n",previous.c_str());
                }
                ok=job.get();
            } else ok=generate(nullptr);
            if (!ok) {
                std::fprintf(stderr, "#%lld: %s\n", static_cast<long long>(node), error.c_str());
                failed++;
                continue;
            }
            std::printf("group %lld generate %.3f write %.3f lod %.3f total %.3f\n", static_cast<long long>(node), t.generate, t.write, t.lod, t.total);
            std::fflush(stdout);
        }
        std::printf("done %.2f s\n", now_s() - t0);
        return failed ? 1 : 0;
    }
    if (cmd == "near-lods") {
        const std::string in_path = a["--lods"];
        const std::string out_path = a.count("--out") ? a["--out"] : in_path;
        const int64_t near = std::atoll(a["--near"].c_str());
        const double near_res = a.count("--near-res") ? std::atof(a["--near-res"].c_str()) : 500.0;
        const double radius_km = a.count("--near-radius") ? std::atof(a["--near-radius"].c_str()) : 600.0;
        std::string bytes;
        std::vector<gen_export::LodEntry> old_entries;
        if (!gen_core::read_file(in_path, bytes) || !parse_lods(bytes, old_entries, error)) {
            std::fprintf(stderr, "读不了 %s：%s\n", in_path.c_str(), error.c_str());
            return 2;
        }
        const auto &I = ps->world.islands;
        if (near < 0 || size_t(near) >= I.n()) {
            std::fprintf(stderr, "没有岛群 #%lld\n", static_cast<long long>(near));
            return 2;
        }
        // 每群的第一条是全行星那一档（export_planet 先写全行星、再写近邻），后面的是旧的一圈
        std::vector<gen_export::LodEntry> entries;
        std::vector<char> seen(I.n(), 0);
        size_t dropped = 0, dropped_bytes = 0;
        for (gen_export::LodEntry &e : old_entries) {
            if (e.node >= 0 && size_t(e.node) < seen.size() && !seen[size_t(e.node)]) {
                seen[size_t(e.node)] = 1;
                entries.push_back(std::move(e));
            } else {
                dropped++;
                dropped_bytes += e.blob.size();
            }
        }
        // 近邻：群心之间的大圆距离（同 export_planet：R · arccos(clip(sin φ0 sin φ + cos φ0 cos φ cos(λ − λ0))）
        const double deg = 3.14159265358979323846 / 180.0;
        const double R = ps->world.planet.radius_km;
        const double la0 = I.lat[size_t(near)] * deg, lo0 = I.lon[size_t(near)] * deg;
        std::vector<int64_t> nodes;
        for (size_t k = 0; k < I.n(); k++) {
            const double la = I.lat[k] * deg, lo = I.lon[k] * deg;
            double c = std::sin(la0) * std::sin(la) + std::cos(la0) * std::cos(la) * std::cos(lo - lo0);
            c = c < -1.0 ? -1.0 : (c > 1.0 ? 1.0 : c);
            const double d = R * std::acos(c);
            if (d <= radius_km) {
                nodes.push_back(int64_t(k));
                if (radius_km - d < 1.0) {
                    std::printf("注意：#%zu 离 #%lld %.3f km，贴着 %.0f km 的线\n", k, static_cast<long long>(near), d, radius_km);
                }
            }
        }
        size_t added_bytes = 0;
        for (int64_t node : nodes) {
            const double t = now_s();
            gen_export::LodEntry lod;
            gen_export::WeatherEntry wx;
            gen_core::lod_only(*ps, node, lod, wx, near_res);
            added_bytes += lod.blob.size();
            std::printf("near %lld res %.0f %dx%d %zu B %.2f s\n", static_cast<long long>(node), lod.res_m, lod.rows, lod.cols, lod.blob.size(), now_s() - t);
            std::fflush(stdout);
            entries.push_back(std::move(lod));
        }
        if (!gen_core::write_file(out_path, gen_export::lods_bin(entries), error)) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 1;
        }
        std::printf("near-lods #%lld：丢掉旧的一圈 %zu 条 %.2f MB，加 %zu 条 %.2f MB（%.0f km 内、%.0f m）；共 %zu 条 → %s，%.2f s\n",
                static_cast<long long>(near), dropped, dropped_bytes / 1e6, nodes.size(), added_bytes / 1e6, radius_km, near_res, entries.size(),
                out_path.c_str(), now_s() - t0);
        return 0;
    }
    if (cmd == "lods") {
        int failed = 0;
        for (int64_t node : parse_nodes(a["--nodes"])) {
            double s = 0.0;
            if (!gen_core::make_lod(*ps, node, a["--lod-dir"], s, error)) {
                std::fprintf(stderr, "#%lld: %s\n", static_cast<long long>(node), error.c_str());
                failed++;
                continue;
            }
            std::printf("lod %lld %.3f\n", static_cast<long long>(node), s);
            std::fflush(stdout);
        }
        return failed ? 1 : 0;
    }
    return usage();
}
