// 纯容器液态水独立调试台后端工作进程（零 Godot 依赖、零旧 2D SWE 依赖）。
// 遵循私有逐行 JSON 协议：一个进程只持有一个实验目录，存档只接受正整数帧序号 {seq}.zzcw。
#include "liquid_water/container/island_adapter.h"
#include "liquid_water/container/solver.h"
#include "liquid_water/container/state_codec.h"
#include "liquid_water/container/types.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using namespace zhouzhu::liquid_water::container;

constexpr double kTenYearsSec = 10.0 * kSecPerYear;
constexpr double kWeatherSegSec = 6.0 * kSecPerHour;
constexpr int kTotalWeatherSegs = static_cast<int>(kTenYearsSec / kWeatherSegSec);
constexpr double kWaterfallDelaySec = 10.1;

void require(bool cond, const std::string &msg) {
    if (!cond) throw std::invalid_argument(msg);
}

double elapsed_ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

std::ostream &write_json_str(std::ostream &out, std::string_view s) {
    return out << '"' << json_escape(s) << '"';
}

std::ostream &write_json_num(std::ostream &out, double v) {
    if (!std::isfinite(v)) {
        out << (v > 0.0 ? "1e300" : "0");
    } else if (std::abs(v) < 1e-300) {
        out << '0';
    } else {
        out << v;
    }
    return out;
}

// ---------------------------------------------------------------------------
// 极简边界 JSON 解析器（仅服务本地 stdin 命令与伴随 .env.json 快照读回）
// ---------------------------------------------------------------------------
struct JsonVal {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool b = false;
    double num = 0.0;
    std::string str;
    std::vector<JsonVal> arr;
    std::map<std::string, JsonVal> obj;

    const JsonVal *find(const std::string &k) const {
        if (type != Object) return nullptr;
        auto it = obj.find(k);
        return it == obj.end() ? nullptr : &it->second;
    }

    std::string get_str(const std::string &k, const std::string &def = "") const {
        const auto *v = find(k);
        if (!v || v->type == Null) return def;
        require(v->type == String, "字段 " + k + " 需要字符串");
        return v->str;
    }

    double get_num(const std::string &k, double def = 0.0) const {
        const auto *v = find(k);
        if (!v || v->type == Null) return def;
        require(v->type == Number && std::isfinite(v->num), "字段 " + k + " 需要有限数值");
        return v->num;
    }

    int32_t get_int(const std::string &k, int32_t def = 0) const {
        const auto *v = find(k);
        if (!v || v->type == Null) return def;
        require(v->type == Number && std::isfinite(v->num), "字段 " + k + " 需要整数");
        const double r = std::round(v->num);
        require(std::abs(v->num - r) <= 1e-9 && r >= -2147483647.0 && r <= 2147483647.0,
                "字段 " + k + " 不是合法 32 位整数");
        return static_cast<int32_t>(r);
    }

    bool get_bool(const std::string &k, bool def = false) const {
        const auto *v = find(k);
        if (!v || v->type == Null) return def;
        require(v->type == Bool, "字段 " + k + " 需要布尔值");
        return v->b;
    }
};

class JsonParser {
public:
    std::string_view src;
    size_t pos = 0;

    explicit JsonParser(std::string_view s) : src(s) {}

    void skip_ws() {
        while (pos < src.size() && std::isspace(static_cast<unsigned char>(src[pos]))) ++pos;
    }

    char peek() {
        skip_ws();
        require(pos < src.size(), "JSON 意外结束");
        return src[pos];
    }

    bool consume_if(char c) {
        skip_ws();
        if (pos < src.size() && src[pos] == c) {
            ++pos;
            return true;
        }
        return false;
    }

    void expect(char c) {
        require(consume_if(c), std::string("JSON 缺少字符 ") + c);
    }

    std::string parse_string() {
        expect('"');
        std::string out;
        while (pos < src.size()) {
            char c = src[pos++];
            if (c == '"') return out;
            if (c == '\\') {
                require(pos < src.size(), "JSON 转义不完整");
                char esc = src[pos++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        require(pos + 4 <= src.size(), "JSON unicode 转义截断");
                        unsigned code = 0;
                        for (int i = 0; i < 4; ++i) {
                            char h = src[pos++];
                            code <<= 4;
                            if (h >= '0' && h <= '9') code |= unsigned(h - '0');
                            else if (h >= 'a' && h <= 'f') code |= unsigned(10 + h - 'a');
                            else if (h >= 'A' && h <= 'F') code |= unsigned(10 + h - 'A');
                            else throw std::invalid_argument("非法 unicode 十六进制位");
                        }
                        if (code < 0x80) out.push_back(static_cast<char>(code));
                        else if (code < 0x800) {
                            out.push_back(static_cast<char>(0xc0 | (code >> 6)));
                            out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
                        } else {
                            out.push_back(static_cast<char>(0xe0 | (code >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
                            out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
                        }
                        break;
                    }
                    default: throw std::invalid_argument("未知 JSON 转义符");
                }
            } else {
                out.push_back(c);
            }
        }
        throw std::invalid_argument("JSON 字符串未闭合");
    }

    JsonVal parse_val(int depth = 0) {
        require(depth < 16, "JSON 嵌套过深");
        char c = peek();
        if (c == '"') {
            JsonVal v;
            v.type = JsonVal::String;
            v.str = parse_string();
            return v;
        }
        if (c == '{') {
            ++pos;
            JsonVal v;
            v.type = JsonVal::Object;
            if (consume_if('}')) return v;
            for (;;) {
                std::string k = parse_string();
                expect(':');
                v.obj[std::move(k)] = parse_val(depth + 1);
                if (consume_if('}')) break;
                expect(',');
            }
            return v;
        }
        if (c == '[') {
            ++pos;
            JsonVal v;
            v.type = JsonVal::Array;
            if (consume_if(']')) return v;
            for (;;) {
                v.arr.push_back(parse_val(depth + 1));
                if (consume_if(']')) break;
                expect(',');
            }
            return v;
        }
        if (src.substr(pos, 4) == "true") {
            pos += 4;
            JsonVal v; v.type = JsonVal::Bool; v.b = true; return v;
        }
        if (src.substr(pos, 5) == "false") {
            pos += 5;
            JsonVal v; v.type = JsonVal::Bool; v.b = false; return v;
        }
        if (src.substr(pos, 4) == "null") {
            pos += 4;
            return JsonVal{};
        }
        // Number
        size_t start = pos;
        if (pos < src.size() && (src[pos] == '-' || src[pos] == '+')) ++pos;
        while (pos < src.size() && (std::isdigit(static_cast<unsigned char>(src[pos])) ||
                src[pos] == '.' || src[pos] == 'e' || src[pos] == 'E' ||
                src[pos] == '+' || src[pos] == '-')) {
            ++pos;
        }
        require(pos > start, "非法 JSON 值");
        std::string token(src.substr(start, pos - start));
        char *endp = nullptr;
        const double val = std::strtod(token.c_str(), &endp);
        require(endp == token.c_str() + token.size() && std::isfinite(val), "非法 JSON 数字: " + token);
        JsonVal v;
        v.type = JsonVal::Number;
        v.num = val;
        return v;
    }
};

JsonVal parse_json(std::string_view text) {
    JsonParser p(text);
    JsonVal v = p.parse_val();
    p.skip_ws();
    require(p.pos == text.size(), "JSON 尾部包含多余字符");
    return v;
}

fs::path zzcw_path(int seq) {
    require(seq > 0 && seq <= 100000, "无效存档序号");
    return fs::path(std::to_string(seq) + ".zzcw");
}

fs::path env_path(int seq) {
    require(seq > 0 && seq <= 100000, "无效存档序号");
    return fs::path(std::to_string(seq) + ".env.json");
}

std::string read_binary_file(const fs::path &p) {
    std::ifstream in(p, std::ios::binary);
    require(in.good(), "无法读取文件: " + p.string());
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void write_binary_file_checked(const fs::path &p, const std::string &bytes) {
    require(!fs::exists(p), "存档帧文件已存在: " + p.string());
    std::ofstream out(p, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    require(out.good() && read_binary_file(p) == bytes, "存档写入或回读核验失败: " + p.string());
}

// ---------------------------------------------------------------------------
// 10 年自然天气生成器（与 container_water_tests 物理口径严格一致）
// ---------------------------------------------------------------------------
std::vector<WeatherSegment> generate_10yr_weather(uint64_t seed = 424242ULL) {
    std::vector<WeatherSegment> w(kTotalWeatherSegs);
    std::mt19937_64 rng(seed);
    std::uniform_real_distribution<double> u01(0.0, 1.0);
    for (int s = 0; s < kTotalWeatherSegs; ++s) {
        const double t0 = s * kWeatherSegSec;
        const double day = t0 / kSecPerDay;
        const int year = static_cast<int>(day / kDaysPerYear);
        const double doy = std::fmod(day, kDaysPerYear);

        const double season = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * (doy - 30.0) / kDaysPerYear);
        const double base_rain_mm_hr = 0.15 + 1.8 * std::pow(season, 2.2);
        const double r = u01(rng);
        double rain_mm_hr = (r < 0.45) ? 0.0 : base_rain_mm_hr * (0.4 + 1.8 * u01(rng));
        double evap_mm_day = std::round(2.0 + 4.0 * (1.0 - 0.5 * season));

        if (year == 6 && doy < 260.0) {
            rain_mm_hr *= 0.05;
            evap_mm_day = 9.0;
        }
        double twin_rain_mm_hr = rain_mm_hr;
        if (year == 0 && doy >= 120.0 && doy < 122.0) {
            twin_rain_mm_hr = 35.0;
            rain_mm_hr = 0.0;
        }
        if (year == 2 && doy >= 195.0 && doy < 195.75) {
            rain_mm_hr = 68.0;
            twin_rain_mm_hr = 55.0;
        }
        if (year == 4 && doy >= 205.0 && doy < 205.5) {
            rain_mm_hr = 38.0;
            twin_rain_mm_hr = 38.0;
        }
        if (year == 7 && doy >= 188.0 && doy < 188.75) {
            rain_mm_hr = 72.0;
            twin_rain_mm_hr = 60.0;
        }
        if (year == 9 && doy >= 170.0 && doy < 170.5) {
            rain_mm_hr = 42.0;
            twin_rain_mm_hr = 42.0;
        }

        w[s].t0_s = t0;
        w[s].t1_s = t0 + kWeatherSegSec;
        w[s].evap_rate_ms = (evap_mm_day * 1e-3) / kSecPerDay;
        w[s].rain_rates_ms = {
            (rain_mm_hr * 1e-3) / kSecPerHour,
            (twin_rain_mm_hr * 1e-3) / kSecPerHour
        };
    }
    return w;
}

// ---------------------------------------------------------------------------
// 5 个纯液态水预设工况定义（严格遵循方案 A：零外部跨模块概念）
// ---------------------------------------------------------------------------
struct PresetRoles {
    int32_t main_boundary_door = -1;
    int32_t bypass_door = -1;
    double bypass_open_conductance = 32.0;
    int32_t tributary_door = -1;
    int32_t cliff_door = -1;
    double cliff_open_conductance = 12.0;
    int32_t inter_island_door = -1;
    double inter_island_open_conductance = 22.0;
    int32_t drive_door = -1;
    double drive_open_conductance = 0.20;

    int32_t upper_lake_container = -1;
    int32_t twin_lake_container = -1;
    int32_t reservoir_container = -1;
    int32_t lowland_container = -1;
    int32_t bucket_container = -1;
    int32_t splash_container = -1;
    int32_t downhill_container = -1;
    int32_t recv_lake_container = -1;
    int32_t upper_tower_container = -1;
    int32_t lower_pool_container = -1;

    bool has_bucket_ops = false;
    bool has_pump_loop = false;
};

struct DoorStubDefaults {
    double erodible_rate = 0.004;
    double erodible_pressure_head_m = 26.8;
    double rigid_pressure_head_m = 33.0;
};

struct PresetBundle {
    std::string id;
    std::string title;
    std::string subtitle;
    double horizon_s = kTenYearsSec;
    double default_compare_s = kTenYearsSec;

    int32_t calendar_year_days = 365;
    int32_t opening_day = 0;
    double opening_seconds = 0.0;
    std::string data_note;
    int32_t num_rain_zones = 2;
    std::vector<double> zone_direct_rain_share;

    GraphDef graph;
    std::vector<WeatherSegment> base_weather;
    std::vector<ActionDef> preset_actions;
    std::vector<double> init_volumes;
    std::vector<DoorStubDefaults> door_stub_defaults;
    std::vector<ContainerGeomMeta> container_geom;
    std::vector<DoorGeomMeta> door_geom;
    PresetRoles roles;
};

PresetBundle build_basin_net_preset(bool rigid_mode) {
    PresetBundle p;
    p.id = rigid_mode ? "basin-net-rigid" : "basin-net-stub";
    p.title = rigid_mode ? "多容器水网 · 刚性边界与侧分流" : "多容器水网 · 边界突发测试桩";
    p.subtitle = rigid_mode
            ? "19 容器 / 18 接触边界 · 刚性主边界 + 侧向分流开启 · 低洼干盆地全程休眠"
            : "19 容器 / 18 接触边界 · 含双向倒流、外部边界冲刷桩、悬崖延迟与移动封闭容器";
    p.horizon_s = kTenYearsSec;
    p.default_compare_s = kTenYearsSec;
    p.base_weather = generate_10yr_weather(424242ULL);

    auto add_c = [&](ContainerDef c) -> int32_t {
        const int32_t id = static_cast<int32_t>(p.graph.containers.size());
        p.graph.containers.push_back(std::move(c));
        return id;
    };
    auto add_d = [&](DoorDef d, DoorStubDefaults stub = {}) -> int32_t {
        const int32_t id = static_cast<int32_t>(p.graph.doors.size());
        p.graph.doors.push_back(std::move(d));
        p.door_stub_defaults.push_back(stub);
        return id;
    };

    const int32_t c_hill = add_c({"高地汇水盆",
            {{0, 60, 0, 0}, {80000, 62, 200000, 200000}, {400000, 68, 500000, 500000}, {2000000, 80, 500000, 500000}},
            2.0e6, 0.35, 1.5e-7, -1, 0, {}});
    const int32_t c_upper = add_c({"上湖",
            {{0, 44, 0, 0}, {150000, 48, 45000, 45000}, {300000, 50.5, 65000, 65000}, {1200000, 58, 120000, 120000}},
            80000, 1.0, 2e-8, -1, 0, {}});
    const int32_t c_tcanal = add_c({"湖间连通槽",
            {{0, 47.5, 0, 0}, {4000, 49.5, 2000, 2000}, {30000, 58, 3500, 3500}},
            2000, 1.0, 0.0, -1, 0, {}});
    const int32_t c_twin = add_c({"姐妹湖",
            {{0, 45, 0, 0}, {100000, 48, 35000, 35000}, {220000, 50.5, 50000, 50000}, {900000, 58, 90000, 90000}},
            250000, 1.0, 2e-8, -1, 1, {}});
    const int32_t c_r1a = add_c({"上游阶梯槽段一",
            {{0, 40, 0, 0}, {8000, 41, 8000, 8000}, {60000, 44.5, 16000, 16000}, {400000, 52, 25000, 25000}},
            12000, 1.0, 5e-8, -1, 0, {}});
    const int32_t c_r1b = add_c({"上游阶梯槽段二",
            {{0, 34, 0, 0}, {8000, 35, 8000, 8000}, {60000, 38.5, 16000, 16000}, {400000, 46, 25000, 25000}},
            12000, 1.0, 5e-8, -1, 0, {}});
    const int32_t c_r1c = add_c({"上游阶梯槽段三",
            {{0, 28, 0, 0}, {8000, 29, 8000, 8000}, {60000, 32.5, 16000, 16000}, {400000, 40, 25000, 25000}},
            12000, 1.0, 5e-8, -1, 0, {}});
    const int32_t c_res = add_c({"主蓄水盆",
            {{0, 18, 0, 0}, {80000, 21.5, 30000, 30000}, {220000, 24.5, 55000, 55000},
             {340000, 26.5, 70000, 70000}, {1200000, 34, 120000, 120000}},
            60000, 1.0, 1e-8, -1, 0, {}});
    const int32_t c_tsoil = add_c({"支流下渗土层",
            {{0, 12, 0, 0}, {50000, 15, 20000, 20000}, {300000, 20, 20000, 20000}},
            0, 0.2, 4e-7, -1, 0, {}});
    const int32_t c_tcan = add_c({"支流渗水通道",
            {{0, 21, 0, 0}, {1500, 22, 1500, 2500}, {15000, 25, 2500, 4000}},
            1500, 1.0, rigid_mode ? 0.0 : 8e-5, c_tsoil, 0, {}});
    const int32_t c_tbasin = add_c({"支流高地盆地",
            {{0, 19, 0, 0}, {5000, 19.5, 10000, 10000}, {40000, 21, 25000, 25000}},
            20000, 1.0, 2e-6, c_tsoil, 0, {}});
    const int32_t c_bypass = add_c({"侧向分流槽",
            {{0, 15, 0, 0}, {12000, 17, 6000, 6000}, {120000, 23, 12000, 12000}},
            0, 1.0, 0.0, -1, 0,
            {{"侧向分流槽过水激活", 0, 0.0, true, false}}});
    const int32_t c_lowr = add_c({"下游河道",
            {{0, 10, 0, 0}, {24000, 12, 12000, 12000}, {42000, 13, 18000, 18000},
             {180000, 16.5, 40000, 40000}, {1000000, 24, 80000, 80000}},
            15000, 1.0, 2e-8, -1, 0, {}});
    const int32_t c_lsoil = add_c({"低洼下渗土层",
            {{0, 8, 0, 0}, {80000, 10, 30000, 30000}, {400000, 14, 30000, 30000}},
            0, 0.2, 5e-7, -1, 0, {}});
    const int32_t c_lowland = add_c({"低洼干盆地",
            {{0, 11.2, 0, 0}, {50, 11.205, 12000, 12000}, {15000, 12.2, 25000, 25000},
             {55000, 13.0, 50000, 50000}, {400000, 17.0, 100000, 100000}},
            0, 1.0, 1.2e-5, c_lsoil, 0,
            {{"低洼干盆地越线", 1, 0.0, true, true}}});
    const int32_t c_bucket = add_c({"封闭移动容器",
            {{0, 100.0, 0.05, 0.0}, {0.02, 100.4, 0.05, 0.0}, {0.05, 101.0, 0.05, 0.0}},
            0, 1.0, 0.0, -1, 0, {}});
    const int32_t c_gsoil = add_c({"坡地下渗土层",
            {{0, 15, 0, 0}, {100, 17, 10, 10}, {1000, 20, 10, 10}},
            0, 0.2, 5e-6, -1, 0, {}});
    const int32_t c_splash = add_c({"干坡浅凹台",
            {{0, 20.0, 10, 10}, {0.05, 20.005, 10, 10}, {5.0, 20.5, 10, 10}},
            0, 1.0, 4e-5, c_gsoil, 0,
            {{"干坡浅凹台退干", 0, 0.0, false, true}}});
    const int32_t c_downhill = add_c({"下坡漫流面",
            {{0, 18.0, 15, 15}, {2.0, 18.1, 20, 20}, {50.0, 19.0, 40, 40}},
            0, 1.0, 4e-5, c_gsoil, 0,
            {{"下坡漫流面漫水", 0, 0.0, true, true}}});

    add_d({"高地汇流口", c_hill, c_upper, 61.5, 6.5, false, false, 0.0});
    add_d({"上湖连通口", c_upper, c_tcanal, 48.0, 8.0, true, false, 0.0});
    add_d({"姐妹湖连通口", c_tcanal, c_twin, 48.0, 8.0, true, false, 0.0});
    add_d({"上湖溢流口", c_upper, c_r1a, 49.0, 4.5, false, false, 0.0});
    add_d({"阶梯河跌水口一", c_r1a, c_r1b, 40.0, 6.0, false, false, 0.0});
    add_d({"阶梯河跌水口二", c_r1b, c_r1c, 34.0, 6.0, false, false, 0.0});
    add_d({"阶梯河入盆口", c_r1c, c_res, 28.0, 6.0, false, false, 0.0});

    DoorDef main_boundary;
    main_boundary.name = "主挡水边界";
    main_boundary.a = c_res;
    main_boundary.b = c_lowr;
    main_boundary.sill_m = 26.0;
    main_boundary.conductance = 12.0;
    main_boundary.erodible_boundary = true;
    main_boundary.base_sill_m = 19.0;
    main_boundary.max_conductance = 75.0;
    main_boundary.pressure_limit_head_m = rigid_mode ? 33.0 : 26.8;
    main_boundary.erode_rate = rigid_mode ? 0.0 : 0.004;
    main_boundary.collapse_wear_frac = 0.30;
    const int32_t id_main_boundary = add_d(main_boundary, {0.004, 26.8, 33.0});

    add_d({"主盆底孔通道", c_res, c_lowr, 20.5, 1.4, false, false, 0.0});
    add_d({"主盆表层溢流口", c_res, c_lowr, 24.5, 10.0, false, false, 0.0});
    const int32_t id_trib = add_d({"支流取水口", c_res, c_tcan, 19.5, 0.35, false, false, 0.0});
    add_d({"支流末端出口", c_tcan, c_tbasin, 21.2, 1.5, false, false, 0.0});
    add_d({"支流高地回流口", c_tbasin, c_lowr, 20.5, 2.0, false, false, 0.0});
    const int32_t id_bypass = add_d({"侧向分流入口", c_res, c_bypass, 23.8, rigid_mode ? 32.0 : 0.0, false, false, 0.0});
    add_d({"分流槽悬崖出口", c_bypass, -1, 15.0, 35.0, false, true, kWaterfallDelaySec});
    add_d({"低洼盆地漫流边", c_lowr, c_lowland, 13.0, 28.0, true, false, 0.0});
    const int32_t id_cliff = add_d({"主河道悬崖出口", c_lowr, -1, 10.2, 12.0, false, true, kWaterfallDelaySec});
    add_d({"干坡浅凹溢流边", c_splash, c_downhill, 20.005, 0.8, false, false, 0.0});

    p.preset_actions.push_back({10.0 * kSecPerDay, ActionKind::SetEvapFactor, c_bucket, -1, 0.0, 0.0, "封闭容器盖盖（零蒸发）"});
    p.preset_actions.push_back({10.0 * kSecPerDay + 1.0, ActionKind::TransferVolume, c_upper, c_bucket, 0.020, 0.0, "封闭容器从上湖装水 20L"});
    p.preset_actions.push_back({210.0 * kSecPerDay, ActionKind::SetEvapFactor, c_bucket, -1, 1.0, 0.0, "封闭容器开盖（恢复蒸发）"});
    p.preset_actions.push_back({220.0 * kSecPerDay, ActionKind::TransferVolume, c_bucket, c_splash, 0.010, 0.0, "向干坡浅凹台泼水 10L"});
    p.preset_actions.push_back({(365.0 + 50.0) * kSecPerDay, ActionKind::InjectExternalVolume, c_splash, -1, 0.500, 0.0, "向干坡浅凹台倾倒 500L"});
    p.preset_actions.push_back({(365.0 + 200.0) * kSecPerDay, ActionKind::SetDoorConductance, id_cliff, -1, 0.0, 0.0, "关闭主河道悬崖出口"});
    p.preset_actions.push_back({(365.0 + 200.0) * kSecPerDay + 30.0, ActionKind::SetDoorConductance, id_cliff, -1, 12.0, 0.0, "重开主河道悬崖出口"});
    p.preset_actions.push_back({(6.0 * 365.0 + 60.0) * kSecPerDay, ActionKind::SetDoorConductance, id_trib, -1, 1.2, 0.0, "调大支流取水口开度至 1.2"});
    std::stable_sort(p.preset_actions.begin(), p.preset_actions.end(),
            [](const ActionDef &x, const ActionDef &y) { return x.t_s < y.t_s; });

    p.init_volumes.assign(p.graph.containers.size(), 0.0);
    p.init_volumes[c_hill] = 100000.0;
    p.init_volumes[c_upper] = 240000.0;
    p.init_volumes[c_tcanal] = 3500.0;
    p.init_volumes[c_twin] = 175000.0;
    p.init_volumes[c_r1a] = 10000.0;
    p.init_volumes[c_r1b] = 10000.0;
    p.init_volumes[c_r1c] = 10000.0;
    p.init_volumes[c_res] = 150000.0;
    p.init_volumes[c_tbasin] = 10000.0;
    p.init_volumes[c_lowr] = 20000.0;

    p.roles.main_boundary_door = id_main_boundary;
    p.roles.bypass_door = id_bypass;
    p.roles.bypass_open_conductance = 32.0;
    p.roles.tributary_door = id_trib;
    p.roles.cliff_door = id_cliff;
    p.roles.cliff_open_conductance = 12.0;
    p.roles.upper_lake_container = c_upper;
    p.roles.twin_lake_container = c_twin;
    p.roles.reservoir_container = c_res;
    p.roles.lowland_container = c_lowland;
    p.roles.bucket_container = c_bucket;
    p.roles.splash_container = c_splash;
    p.roles.downhill_container = c_downhill;
    p.roles.has_bucket_ops = true;
    return p;
}

PresetBundle build_pump_loop_preset() {
    PresetBundle p;
    p.id = "pump-loop";
    p.title = "落水驱动回抽闭环";
    p.subtitle = "高位蓄水塔盆 → 落水驱动槽 → 低位承接水池 + 机械回抽端口 (η=0.55) · 严格单调耗散无永动";
    p.horizon_s = kTenYearsSec;
    p.default_compare_s = 24.0 * kSecPerHour;
    p.base_weather = {{0.0, kTenYearsSec, 0.0, {0.0, 0.0}}};

    p.graph.containers.push_back({"高位蓄水塔盆",
            {{0, 20.0, 0, 0}, {500.0, 25.0, 100.0, 0.0}, {1200.0, 32.0, 120.0, 0.0}},
            800.0, 1.0, 0.0, -1, 0,
            {{"高位塔盆低水位线 (50m³)", -1, 50.0, true, true}}});
    p.graph.containers.push_back({"低位承接水池",
            {{0, 0.0, 0, 0}, {1000.0, 5.0, 200.0, 0.0}, {2400.0, 12.0, 250.0, 0.0}},
            1200.0, 1.0, 0.0, -1, 0, {}});

    p.graph.doors.push_back({"落水驱动槽", 0, 1, 20.0, 0.20, false, false, 0.0});
    p.door_stub_defaults.push_back({});
    p.graph.return_edges.push_back({"水力机械回抽端口 (η=0.55)", 0, 1, 0, 0.55});

    p.init_volumes = {500.0, 200.0};
    p.roles.drive_door = 0;
    p.roles.drive_open_conductance = 0.20;
    p.roles.upper_tower_container = 0;
    p.roles.lower_pool_container = 1;
    p.roles.reservoir_container = 0;
    p.roles.has_pump_loop = true;
    return p;
}

PresetBundle build_stacked_islands_preset() {
    PresetBundle p;
    p.id = "stacked-islands";
    p.title = "上下双浮空岛 · 500m 瀑布串联";
    p.subtitle = "上岛(510~568m) 与下岛(8~28m) 绑定同一因果组 · 上岛主边界突发失稳经 500m 瀑布级联唤醒下岛低洼盆地";
    p.horizon_s = kTenYearsSec;
    p.default_compare_s = kTenYearsSec;
    p.base_weather = generate_10yr_weather(424242ULL);

    auto add_c = [&](ContainerDef c) -> int32_t {
        const int32_t id = static_cast<int32_t>(p.graph.containers.size());
        p.graph.containers.push_back(std::move(c));
        return id;
    };
    auto add_d = [&](DoorDef d, DoorStubDefaults stub = {}) -> int32_t {
        const int32_t id = static_cast<int32_t>(p.graph.doors.size());
        p.graph.doors.push_back(std::move(d));
        p.door_stub_defaults.push_back(stub);
        return id;
    };

    const int32_t c_up_hill = add_c({"上岛高地汇水盆",
            {{0, 560, 0, 0}, {80000, 562, 2e5, 2e5}, {4e5, 568, 5e5, 5e5}, {1.6e6, 578, 5e5, 5e5}},
            2.2e6, 0.35, 1.5e-7, -1, 0, {}});
    const int32_t c_up_res = add_c({"上岛主蓄水盆",
            {{0, 518, 0, 0}, {180000, 521.5, 45000, 45000}, {340000, 526.0, 70000, 70000}, {1.2e6, 534, 1.2e5, 1.2e5}},
            80000, 1.0, 1e-8, -1, 0, {}});
    const int32_t c_up_riv = add_c({"上岛出流槽段",
            {{0, 510, 0, 0}, {20000, 512, 12000, 12000}, {160000, 516, 35000, 35000}, {600000, 522, 60000, 60000}},
            15000, 1.0, 2e-8, -1, 0, {}});
    const int32_t c_dn_recv = add_c({"下岛瀑布承接湖",
            {{0, 20, 0, 0}, {100000, 22, 40000, 40000}, {400000, 28, 80000, 80000}, {1.2e6, 35, 1.2e5, 1.2e5}},
            40000, 1.0, 2e-8, -1, 0, {}});
    const int32_t c_dn_riv = add_c({"下岛主河道",
            {{0, 10, 0, 0}, {30000, 12.5, 15000, 15000}, {50000, 13.5, 20000, 20000}, {250000, 17.5, 50000, 50000}, {900000, 24, 80000, 80000}},
            15000, 1.0, 2e-8, -1, 0, {}});
    const int32_t c_dn_soil = add_c({"下岛下渗土层",
            {{0, 8, 0, 0}, {80000, 10, 30000, 30000}, {4e5, 14, 30000, 30000}},
            0, 0.2, 5e-7, -1, 0, {}});
    const int32_t c_dn_low = add_c({"下岛低洼干盆地",
            {{0, 11.5, 0, 0}, {50, 11.505, 12000, 12000}, {20000, 12.5, 25000, 25000}, {60000, 13.5, 50000, 50000}, {4e5, 17.5, 1e5, 1e5}},
            0, 1.0, 1.2e-5, c_dn_soil, 0,
            {{"下岛低洼干盆地越线", 1, 0.0, true, true}}});

    add_d({"上岛汇流口", c_up_hill, c_up_res, 561.5, 7.0, false, false, 0.0});

    DoorDef hboundary;
    hboundary.name = "上岛主挡水边界";
    hboundary.a = c_up_res;
    hboundary.b = c_up_riv;
    hboundary.sill_m = 526.0;
    hboundary.conductance = 12.0;
    hboundary.erodible_boundary = true;
    hboundary.base_sill_m = 519.0;
    hboundary.max_conductance = 85.0;
    hboundary.pressure_limit_head_m = 526.8;
    hboundary.erode_rate = 0.005;
    hboundary.collapse_wear_frac = 0.30;
    const int32_t id_up_boundary = add_d(hboundary, {0.005, 526.8, 533.0});

    add_d({"上岛底孔通道", c_up_res, c_up_riv, 520.5, 1.5, false, false, 0.0});
    add_d({"上岛溢流口", c_up_res, c_up_riv, 524.8, 7.0, false, false, 0.0});
    const int32_t id_wf = add_d({"跨岛 500m 悬崖瀑布口", c_up_riv, c_dn_recv, 510.2, 22.0, false, false, 0.0});
    add_d({"承接湖出流口", c_dn_recv, c_dn_riv, 21.0, 18.0, false, false, 0.0});
    add_d({"下岛低洼漫流边", c_dn_riv, c_dn_low, 13.5, 30.0, true, false, 0.0});
    const int32_t id_cliff = add_d({"下岛外部悬崖出口", c_dn_riv, -1, 10.2, 14.0, false, true, kWaterfallDelaySec});

    p.graph.causal_links.push_back({c_up_riv, c_dn_recv});
    p.init_volumes = {100000.0, 200000.0, 15000.0, 80000.0, 20000.0, 0.0, 0.0};

    p.roles.main_boundary_door = id_up_boundary;
    p.roles.inter_island_door = id_wf;
    p.roles.inter_island_open_conductance = 22.0;
    p.roles.cliff_door = id_cliff;
    p.roles.cliff_open_conductance = 14.0;
    p.roles.reservoir_container = c_up_res;
    p.roles.recv_lake_container = c_dn_recv;
    p.roles.lowland_container = c_dn_low;
    return p;
}

PresetBundle build_external_6068_1_preset(std::string_view explicit_data_dir) {
    fs::path resolved_dir;
    if (!explicit_data_dir.empty()) {
        resolved_dir = fs::u8path(explicit_data_dir);
    } else {
        std::string env_str;
#ifdef _MSC_VER
        char *env_buf = nullptr;
        size_t env_len = 0;
        if (_dupenv_s(&env_buf, &env_len, "ZHOUZHU_ISLAND_6068_DIR") == 0 && env_buf != nullptr) {
            env_str = env_buf;
            std::free(env_buf);
        }
#else
        if (const char *ep = std::getenv("ZHOUZHU_ISLAND_6068_DIR")) env_str = ep;
#endif
        if (!env_str.empty()) {
            resolved_dir = fs::u8path(env_str);
        } else {
            const std::vector<fs::path> probes = {
                fs::u8path("build/p1-review-20261224/all"),
                fs::u8path("../Zhouzhu/build/p1-review-20261224/all"),
                fs::u8path("../../build/p1-review-20261224/all"),
                fs::u8path("../../../Zhouzhu/build/p1-review-20261224/all"),
            };
            for (const auto &cand : probes) {
                std::error_code ec;
                if (fs::is_regular_file(cand / "watershed" / "island-1.hydro", ec)) {
                    resolved_dir = cand;
                    break;
                }
            }
        }
    }
    require(!resolved_dir.empty(), "未指定或未找到 6068-1 只读数据包目录（请通过 --island-dir 传入）");

    IslandPackageSpec spec;
    spec.dir_path = resolved_dir.u8string();
    spec.seed = 42;
    spec.node = 6068;
    spec.island = 1;
    spec.start_day = 85;
    spec.start_seconds = 27000.0;
    spec.config_sha1 = "852e5c5d867535405c61224c77ee9b9700c730c7";
    spec.island_sha1 = "3cdf401fa9fcd039cbd3ec23219017596e6ed310";

    zhouzhu::island_data::IslandPackage pkg;
    std::string err;
    require(load_island_package_from_dir(spec, pkg, err), err);

    IslandContainerModel model;
    IslandAdapterOptions opts;
    require(build_island_container_model(pkg, opts, model, err), err);

    PresetBundle p;
    p.id = "island-6068-1";
    p.title = "外部实测数据 · 6068-1（只读）";
    p.subtitle = "只读导入 6068-1 标准数据包转译的 181 容器 / 201 接触边界 / 19 独立连通分组水网，支持 10 历年折叠快进与双轨对账";
    p.horizon_s = model.horizon_s;
    p.default_compare_s = 30.0 * kSecPerDay;
    p.calendar_year_days = model.calendar_year_days;
    p.opening_day = model.opening_day;
    p.opening_seconds = model.opening_seconds;
    p.data_note = model.data_note;
    p.num_rain_zones = model.num_rain_zones;

    const int32_t R = pkg.hydro->reaches();
    const int32_t L = pkg.hydro->lakes();
    p.zone_direct_rain_share.assign(static_cast<size_t>(L), 0.0);
    for (int32_t l = 0; l < L; ++l) {
        const auto &la = pkg.hydro->areas()[static_cast<size_t>(R + l)];
        const double denom = la.effective_m2 + la.lake_m2;
        p.zone_direct_rain_share[static_cast<size_t>(l)] = (denom > 0.0) ? (la.lake_m2 / denom) : -1.0;
    }

    p.graph = std::move(model.graph);
    p.base_weather = std::move(model.weather);
    p.init_volumes = std::move(model.init_volumes_m3);
    p.door_stub_defaults.resize(p.graph.doors.size());
    p.container_geom = std::move(model.container_geom);
    p.door_geom = std::move(model.door_geom);
    return p;
}

PresetBundle make_preset(std::string_view key, std::string_view island_dir = "") {
    if (key == "basin-net-stub") return build_basin_net_preset(false);
    if (key == "basin-net-rigid") return build_basin_net_preset(true);
    if (key == "pump-loop") return build_pump_loop_preset();
    if (key == "stacked-islands") return build_stacked_islands_preset();
    if (key == "island-6068-1") return build_external_6068_1_preset(island_dir);
    throw std::invalid_argument("未知预设工况: " + std::string(key));
}

// ---------------------------------------------------------------------------
// 天气覆盖操作日志与双轨对账数据结构
// ---------------------------------------------------------------------------
struct WeatherOpEntry {
    bool is_reset_from = false;
    double t0_s = 0.0;
    double t1_s = 0.0;
    double evap_rate_ms = 0.0;
    std::vector<double> rain_rates_ms;
    std::string preset_name;
};

struct ContainerDiffItem {
    int32_t idx = -1;
    std::string name;
    double unfolded_m3 = 0.0;
    double folded_m3 = 0.0;
    double diff_m3 = 0.0;
    double rel_diff = 0.0;
    bool is_movable = false;
    bool is_inflight = false;
};

struct EventDiffItem {
    size_t seq = 0;
    std::string title;
    std::string kind;
    double unfolded_t_s = 0.0;
    double folded_t_s = 0.0;
    double dt_s = 0.0;
    bool match = true;
};

struct CompareReport {
    double target_s = 0.0;
    double unfolded_dt_s = 60.0;
    double unfolded_ms = 0.0;
    double folded_ms = 0.0;
    double speedup = 1.0;
    double max_vol_abs_m3 = 0.0;
    double max_vol_rel = 0.0;
    std::string worst_container;
    double max_sill_diff_m = 0.0;
    double max_inflight_diff_m3 = 0.0;
    double max_event_dt_s = 0.0;
    size_t events_unfolded_count = 0;
    size_t events_folded_count = 0;
    bool event_seq_match = true;
    double mass_residual_unfolded_m3 = 0.0;
    double mass_residual_folded_m3 = 0.0;
    double total_rain_in_m3 = 0.0;
    double total_external_in_m3 = 0.0;
    double total_point_in_m3 = 0.0;
    double total_evap_out_m3 = 0.0;
    double total_deep_seep_out_m3 = 0.0;
    double total_point_out_m3 = 0.0;
    double total_island_export_m3 = 0.0;
    double stored_m3 = 0.0;
    bool consistent = true;
    std::vector<std::string> reasons;
    std::vector<ContainerDiffItem> containers;
    std::vector<EventDiffItem> events;
    WorldState unfolded_end;
};

const char *pure_water_event_kind(EventKind k) {
    switch (k) {
        case EventKind::ThresholdUp: return "threshold_up";
        case EventKind::ThresholdDown: return "threshold_down";
        case EventKind::BoundaryOvertopStart: return "boundary_overtop_start";
        case EventKind::BoundaryOvertopStopped: return "boundary_overtop_stopped";
        case EventKind::BoundaryYieldCollapsed: return "boundary_stub_collapsed";
        case EventKind::BoundaryPressureYield: return "boundary_stub_pressure_breach";
        case EventKind::ActionApplied: return "action_applied";
    }
    return "unknown";
}

std::string describe_event_cn(const GraphDef &g, const SimEvent &ev) {
    switch (ev.kind) {
        case EventKind::ThresholdUp: {
            if (ev.subject_id >= 0 && static_cast<size_t>(ev.subject_id) < g.containers.size()) {
                const auto &c = g.containers[static_cast<size_t>(ev.subject_id)];
                if (ev.sub_id >= 0 && static_cast<size_t>(ev.sub_id) < c.threshold_events.size() &&
                        !c.threshold_events[static_cast<size_t>(ev.sub_id)].label.empty()) {
                    return c.name + " " + c.threshold_events[static_cast<size_t>(ev.sub_id)].label;
                }
                return c.name + " 水位越线唤醒";
            }
            return "容器 水位越线唤醒";
        }
        case EventKind::ThresholdDown: {
            const std::string cname = (ev.subject_id >= 0 && static_cast<size_t>(ev.subject_id) < g.containers.size())
                    ? g.containers[static_cast<size_t>(ev.subject_id)].name : "容器";
            return cname + " 水位回落阈值以下";
        }
        case EventKind::BoundaryOvertopStart:
            return ev.detail + " 超顶漫流（外部桩响应）";
        case EventKind::BoundaryOvertopStopped:
            return ev.detail + " 超顶停止";
        case EventKind::BoundaryYieldCollapsed: {
            std::ostringstream os;
            os << std::fixed << std::setprecision(1) << ev.detail << " 门槛冲刷失稳跌至 " << ev.value << "m（外部桩）";
            return os.str();
        }
        case EventKind::BoundaryPressureYield:
            return ev.detail + " 超压突发失稳（外部桩）";
        case EventKind::ActionApplied:
            return ev.detail.empty() ? "执行外部干预动作" : ev.detail;
    }
    return ev.detail;
}

// ---------------------------------------------------------------------------
// 实验实例：持有单轨实时交互状态，并支持随时从 t=0 双轨重演对账与事务式存读
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// TopologyMutation 与动态几何 JSON 编解码辅助（供 .env.json 存读与 replay/fork）
// ---------------------------------------------------------------------------
void write_knots_json(std::ostream &out, const std::vector<Knot> &knots) {
    out << '[';
    for (size_t i = 0; i < knots.size(); ++i) {
        if (i > 0) out << ',';
        out << '[';
        write_json_num(out, knots[i].volume_m3); out << ',';
        write_json_num(out, knots[i].head_m); out << ',';
        write_json_num(out, knots[i].area_m2); out << ',';
        write_json_num(out, knots[i].seep_area_m2);
        out << ']';
    }
    out << ']';
}

std::vector<Knot> read_knots_json(const JsonVal &arr) {
    require(arr.type == JsonVal::Array && arr.arr.size() >= 2, "存档折点表格式损坏");
    std::vector<Knot> out;
    out.reserve(arr.arr.size());
    for (const auto &pt : arr.arr) {
        require(pt.type == JsonVal::Array && pt.arr.size() == 4, "存档折点元素须为 4 元组");
        Knot k;
        k.volume_m3 = pt.arr[0].num;
        k.head_m = pt.arr[1].num;
        k.area_m2 = pt.arr[2].num;
        k.seep_area_m2 = pt.arr[3].num;
        require(std::isfinite(k.volume_m3) && std::isfinite(k.head_m) &&
                std::isfinite(k.area_m2) && std::isfinite(k.seep_area_m2), "存档折点含非法值");
        out.push_back(k);
    }
    return out;
}

void write_container_def_json(std::ostream &out, const ContainerDef &c) {
    out << "{\"name\":"; write_json_str(out, c.name);
    out << ",\"knots\":"; write_knots_json(out, c.knots);
    out << ",\"rain_area_m2\":"; write_json_num(out, c.rain_area_m2);
    out << ",\"evap_factor\":"; write_json_num(out, c.evap_factor);
    out << ",\"seep_rate_ms\":"; write_json_num(out, c.seep_rate_ms);
    out << ",\"seep_target\":" << c.seep_target;
    out << ",\"rain_zone\":" << c.rain_zone;
    out << ",\"is_movable\":" << (false ? "true" : "false");
    out << ",\"retired\":" << (c.retired ? "true" : "false");
    out << ",\"thresholds\":[";
    for (size_t i = 0; i < c.threshold_events.size(); ++i) {
        if (i > 0) out << ',';
        const auto &ev = c.threshold_events[i];
        out << "{\"label\":"; write_json_str(out, ev.label);
        out << ",\"knot_index\":" << ev.knot_index;
        out << ",\"vol\":"; write_json_num(out, ev.threshold_volume_m3);
        out << ",\"rise\":" << (ev.trigger_on_rising ? "true" : "false");
        out << ",\"fall\":" << (ev.trigger_on_falling ? "true" : "false") << '}';
    }
    out << "]}";
}

ContainerDef read_container_def_json(const JsonVal &obj) {
    require(obj.type == JsonVal::Object, "存档容器定义损坏");
    ContainerDef c;
    c.name = obj.get_str("name");
    const auto *jk = obj.find("knots");
    require(jk != nullptr, "存档容器缺少 knots");
    c.knots = read_knots_json(*jk);
    c.rain_area_m2 = obj.get_num("rain_area_m2");
    c.evap_factor = obj.get_num("evap_factor", 1.0);
    c.seep_rate_ms = obj.get_num("seep_rate_ms");
    c.seep_target = obj.get_int("seep_target", -1);
    c.rain_zone = obj.get_int("rain_zone", 0);
    if (const auto *b = obj.find("is_movable")) (void)b;
    if (const auto *b = obj.find("retired")) c.retired = (b->type == JsonVal::Bool && b->b);
    if (const auto *jt = obj.find("thresholds")) {
        require(jt->type == JsonVal::Array, "存档容器阈值数组损坏");
        for (const auto &to : jt->arr) {
            require(to.type == JsonVal::Object, "存档阈值条目损坏");
            ThresholdEventDef te;
            te.label = to.get_str("label");
            te.knot_index = to.get_int("knot_index", -1);
            te.threshold_volume_m3 = to.get_num("vol");
            if (const auto *rb = to.find("rise")) te.trigger_on_rising = (rb->type == JsonVal::Bool && rb->b);
            if (const auto *fb = to.find("fall")) te.trigger_on_falling = (fb->type == JsonVal::Bool && fb->b);
            c.threshold_events.push_back(std::move(te));
        }
    }
    return c;
}

void write_door_def_json(std::ostream &out, const DoorDef &d) {
    out << "{\"name\":"; write_json_str(out, d.name);
    out << ",\"a\":" << d.a << ",\"b\":" << d.b;
    out << ",\"sill_m\":"; write_json_num(out, d.sill_m);
    out << ",\"conductance\":"; write_json_num(out, d.conductance);
    out << ",\"two_way\":" << (d.two_way ? "true" : "false");
    out << ",\"feeds_waterfall\":" << (d.feeds_waterfall ? "true" : "false");
    out << ",\"waterfall_delay_s\":"; write_json_num(out, d.waterfall_delay_s);
    out << ",\"is_dam\":" << (d.erodible_boundary ? "true" : "false");
    out << ",\"base_sill_m\":"; write_json_num(out, d.base_sill_m);
    out << ",\"max_conductance\":"; write_json_num(out, d.max_conductance);
    out << ",\"pressure_limit_head_m\":"; write_json_num(out, d.pressure_limit_head_m);
    out << ",\"erode_rate\":"; write_json_num(out, d.erode_rate);
    out << ",\"collapse_wear_frac\":"; write_json_num(out, d.collapse_wear_frac);
    out << ",\"retired\":" << (d.retired ? "true" : "false") << '}';
}

DoorDef read_door_def_json(const JsonVal &obj) {
    require(obj.type == JsonVal::Object, "存档门定义损坏");
    DoorDef d;
    d.name = obj.get_str("name");
    d.a = obj.get_int("a");
    d.b = obj.get_int("b", -1);
    d.sill_m = obj.get_num("sill_m");
    d.conductance = obj.get_num("conductance");
    if (const auto *b = obj.find("two_way")) d.two_way = (b->type == JsonVal::Bool && b->b);
    if (const auto *b = obj.find("feeds_waterfall")) d.feeds_waterfall = (b->type == JsonVal::Bool && b->b);
    d.waterfall_delay_s = obj.get_num("waterfall_delay_s");
    if (const auto *b = obj.find("is_dam")) d.erodible_boundary = (b->type == JsonVal::Bool && b->b);
    d.base_sill_m = obj.get_num("base_sill_m");
    d.max_conductance = obj.get_num("max_conductance");
    d.pressure_limit_head_m = obj.get_num("pressure_limit_head_m", std::numeric_limits<double>::infinity());
    d.erode_rate = obj.get_num("erode_rate");
    d.collapse_wear_frac = obj.get_num("collapse_wear_frac", 0.30);
    if (const auto *b = obj.find("retired")) d.retired = (b->type == JsonVal::Bool && b->b);
    return d;
}

void write_mutation_json(std::ostream &out, const TopologyMutation &m) {
    out << "{\"new_knots\":";
    if (m.new_knots.empty()) out << "[]";
    else write_knots_json(out, m.new_knots);
    out << ",\"new_rain_area_m2\":"; write_json_num(out, m.new_rain_area_m2);
    out << ",\"new_seep_rate_ms\":"; write_json_num(out, m.new_seep_rate_ms);
    out << ",\"has_split\":" << (m.split_part_a.knots.size() >= 2 ? "true" : "false");
    if (m.split_part_a.knots.size() >= 2) {
        out << ",\"part_a\":"; write_container_def_json(out, m.split_part_a);
        out << ",\"part_b\":"; write_container_def_json(out, m.split_part_b);
        out << ",\"split_door\":"; write_door_def_json(out, m.split_door);
        out << ",\"move_doors_to_b\":[";
        for (size_t i = 0; i < m.move_doors_to_b.size(); ++i) {
            if (i > 0) out << ',';
            out << m.move_doors_to_b[i];
        }
        out << ']';
    }
    out << ",\"add_containers\":[";
    for (size_t i = 0; i < m.add_containers.size(); ++i) {
        if (i > 0) out << ',';
        write_container_def_json(out, m.add_containers[i]);
    }
    out << "],\"add_doors\":[";
    for (size_t i = 0; i < m.add_doors.size(); ++i) {
        if (i > 0) out << ',';
        write_door_def_json(out, m.add_doors[i]);
    }
    out << "],\"rain_area_adjustments\":[";
    for (size_t i = 0; i < m.rain_area_adjustments.size(); ++i) {
        if (i > 0) out << ',';
        out << '[' << m.rain_area_adjustments[i].first << ',';
        write_json_num(out, m.rain_area_adjustments[i].second);
        out << ']';
    }
    out << "],\"has_merged\":" << (m.merged_container.knots.size() >= 2 ? "true" : "false");
    if (m.merged_container.knots.size() >= 2) {
        out << ",\"merged_container\":";
        write_container_def_json(out, m.merged_container);
    }
    out << '}';
}

std::shared_ptr<TopologyMutation> read_mutation_json(const JsonVal &obj) {
    require(obj.type == JsonVal::Object, "存档拓扑变更定义损坏");
    auto m = std::make_shared<TopologyMutation>();
    if (const auto *nk = obj.find("new_knots")) {
        if (nk->type == JsonVal::Array && nk->arr.size() >= 2) {
            m->new_knots = read_knots_json(*nk);
        }
    }
    m->new_rain_area_m2 = obj.get_num("new_rain_area_m2", -1.0);
    m->new_seep_rate_ms = obj.get_num("new_seep_rate_ms", -1.0);
    if (const auto *hs = obj.find("has_split"); hs && hs->type == JsonVal::Bool && hs->b) {
        const auto *pa = obj.find("part_a");
        const auto *pb = obj.find("part_b");
        const auto *sd = obj.find("split_door");
        require(pa && pb && sd, "存档拆分定义不完整");
        m->split_part_a = read_container_def_json(*pa);
        m->split_part_b = read_container_def_json(*pb);
        m->split_door = read_door_def_json(*sd);
        if (const auto *mv = obj.find("move_doors_to_b")) {
            require(mv->type == JsonVal::Array, "存档重定向门列表损坏");
            for (const auto &v : mv->arr) {
                require(v.type == JsonVal::Number && std::isfinite(v.num), "存档重定向门索引非法");
                m->move_doors_to_b.push_back(static_cast<int32_t>(std::round(v.num)));
            }
        }
    }
    if (const auto *ac = obj.find("add_containers")) {
        require(ac->type == JsonVal::Array, "存档新增容器列表损坏");
        for (const auto &co : ac->arr) m->add_containers.push_back(read_container_def_json(co));
    }
    if (const auto *ad = obj.find("add_doors")) {
        require(ad->type == JsonVal::Array, "存档新增门列表损坏");
        for (const auto &dobj : ad->arr) m->add_doors.push_back(read_door_def_json(dobj));
    }
    if (const auto *ra = obj.find("rain_area_adjustments")) {
        require(ra->type == JsonVal::Array, "存档受水面积划拨列表损坏");
        for (const auto &pair : ra->arr) {
            require(pair.type == JsonVal::Array && pair.arr.size() == 2 &&
                    pair.arr[0].type == JsonVal::Number && pair.arr[1].type == JsonVal::Number,
                    "存档受水面积划拨条目损坏");
            m->rain_area_adjustments.emplace_back(
                    static_cast<int32_t>(std::round(pair.arr[0].num)), pair.arr[1].num);
        }
    }
    if (const auto *hm = obj.find("has_merged"); hm && hm->type == JsonVal::Bool && hm->b) {
        const auto *mc = obj.find("merged_container");
        require(mc != nullptr, "存档合并容器定义缺失");
        m->merged_container = read_container_def_json(*mc);
    }
    return m;
}

class ContainerExperiment {
public:
    struct TraceSample {
        double t_s = 0.0;
        std::vector<double> volumes;
        std::vector<double> flows;
    };

    PresetBundle preset;
    std::unique_ptr<ContainerWorld> world;
    WorldState live;
    std::vector<ContainerGeomMeta> live_container_geom;
    std::vector<DoorGeomMeta> live_door_geom;
    double init_total_m3 = 0.0;
    double init_energy_mj = 0.0;
    std::vector<WeatherOpEntry> weather_history;
    std::vector<TraceSample> trace;
    std::optional<CompareReport> latest_compare;

    explicit ContainerExperiment(PresetBundle p) : preset(std::move(p)) {
        reset();
    }

    void record_trace_sample() {
        const auto &g = world->graph();
        TraceSample s;
        s.t_s = live.t_s;
        s.volumes = live.volumes_m3;
        s.flows.resize(g.doors.size(), 0.0);
        for (size_t e = 0; e < g.doors.size(); ++e) {
            s.flows[e] = world->door_flow_rate_m3s(live, static_cast<int32_t>(e));
        }
        while (!trace.empty() && trace.back().t_s > s.t_s + 1e-6) {
            trace.pop_back();
        }
        if (!trace.empty() && std::abs(trace.back().t_s - s.t_s) < 1e-6) {
            trace.back() = std::move(s);
        } else {
            trace.push_back(std::move(s));
            const size_t max_trace = g.containers.size() > 50 ? 48 : 96;
            if (trace.size() > max_trace) {
                trace.erase(trace.begin() + 1); // 保留 t=0 初态锚点，滚动淘汰最老中间采样
            }
        }
    }

    void reset() {
        std::string err;
        auto w = ContainerWorld::try_create(preset.graph, preset.base_weather, preset.preset_actions, err);
        require(w != nullptr, "初始化容器图失败: " + err);
        WorldState st;
        require(w->make_initial_state(preset.init_volumes, st, err), "初始化容器状态失败: " + err);
        init_total_m3 = compute_total_stored_volume(st);
        init_energy_mj = w->total_potential_energy_j(st) * 1e-6;
        world = std::move(w);
        live = std::move(st);
        live_container_geom = preset.container_geom;
        live_door_geom = preset.door_geom;
        weather_history.clear();
        trace.clear();
        latest_compare.reset();
        record_trace_sample();
    }

    std::string active_flux_mode() const {
        std::string mode = "source_series";
        const double t = live.t_s;
        for (const auto &op : weather_history) {
            if (op.is_reset_from) {
                if (op.t0_s <= t + 1e-9) mode = "source_series";
            } else {
                if (op.t0_s <= t + 1e-9 && t < op.t1_s - 1e-9) {
                    if (op.preset_name == "storm_24h" || op.preset_name == "high_flux_24h") mode = "high_flux_24h";
                    else if (op.preset_name == "drought_30d" || op.preset_name == "dry_loss_30d") mode = "dry_loss_30d";
                    else mode = op.preset_name;
                }
            }
        }
        return mode;
    }

    static bool replay_weather_ops(ContainerWorld &w, const std::vector<WeatherSegment> &base_weather,
            const std::vector<WeatherOpEntry> &ops, std::string &r_error) {
        for (const auto &op : ops) {
            if (op.is_reset_from) {
                if (!w.replace_weather_from(op.t0_s, base_weather, r_error)) return false;
            } else {
                if (!w.set_weather_override(op.t0_s, op.t1_s, op.evap_rate_ms, op.rain_rates_ms, r_error)) return false;
            }
        }
        return true;
    }

    void save(int seq) const {
        const fs::path zp = zzcw_path(seq);
        const fs::path ep = env_path(seq);
        const std::string bytes = world->save_state(live);
        write_binary_file_checked(zp, bytes);

        std::ostringstream env;
        env << std::setprecision(17);
        env << "{\"actions\":[";
        const auto &acts = world->actions();
        for (size_t i = 0; i < acts.size(); ++i) {
            if (i > 0) env << ',';
            const auto &a = acts[i];
            env << "{\"t_s\":" << a.t_s
                << ",\"kind\":" << static_cast<int>(a.kind)
                << ",\"idx1\":" << a.idx1
                << ",\"idx2\":" << a.idx2
                << ",\"value\":";
            write_json_num(env, a.value);
            env << ",\"aux_value\":";
            write_json_num(env, a.aux_value);
            env << ",\"label\":";
            write_json_str(env, a.label);
            if (a.mutation) {
                env << ",\"mutation\":";
                write_mutation_json(env, *a.mutation);
            }
            env << '}';
        }
        env << "],\"container_geom\":[";
        for (size_t i = 0; i < live_container_geom.size(); ++i) {
            if (i > 0) env << ',';
            const auto &cg = live_container_geom[i];
            env << "{\"x\":"; write_json_num(env, cg.x_m);
            env << ",\"z\":"; write_json_num(env, cg.z_m);
            env << ",\"seg\":" << (cg.has_segment ? "true" : "false");
            env << ",\"x0\":"; write_json_num(env, cg.x0_m);
            env << ",\"z0\":"; write_json_num(env, cg.z0_m);
            env << ",\"x1\":"; write_json_num(env, cg.x1_m);
            env << ",\"z1\":"; write_json_num(env, cg.z1_m);
            env << ",\"w\":"; write_json_num(env, cg.width_m) << '}';
        }
        env << "],\"door_geom\":[";
        for (size_t i = 0; i < live_door_geom.size(); ++i) {
            if (i > 0) env << ',';
            env << (live_door_geom[i].is_bypass ? "true" : "false");
        }
        env << "],\"weather_ops\":[";
        for (size_t i = 0; i < weather_history.size(); ++i) {
            if (i > 0) env << ',';
            const auto &op = weather_history[i];
            env << "{\"reset\":" << (op.is_reset_from ? "true" : "false")
                << ",\"t0_s\":" << op.t0_s
                << ",\"t1_s\":" << op.t1_s
                << ",\"evap_rate_ms\":" << op.evap_rate_ms
                << ",\"preset\":";
            write_json_str(env, op.preset_name);
            env << ",\"rain_rates_ms\":[";
            for (size_t k = 0; k < op.rain_rates_ms.size(); ++k) {
                if (k > 0) env << ',';
                env << op.rain_rates_ms[k];
            }
            env << "]}";
        }
        env << "]}";
        write_binary_file_checked(ep, env.str());
    }

    void restore(int seq) {
        const std::string zzcw_bytes = read_binary_file(zzcw_path(seq));
        std::vector<ActionDef> cand_actions = preset.preset_actions;
        std::vector<WeatherOpEntry> cand_weather_ops;
        std::vector<ContainerGeomMeta> cand_cgeom = preset.container_geom;
        std::vector<DoorGeomMeta> cand_dgeom = preset.door_geom;

        const fs::path ep = env_path(seq);
        if (fs::exists(ep)) {
            const JsonVal env = parse_json(read_binary_file(ep));
            require(env.type == JsonVal::Object, "存档环境元数据格式损坏");
            if (const auto *ja = env.find("actions")) {
                require(ja->type == JsonVal::Array, "存档动作清单损坏");
                cand_actions.clear();
                for (const auto &item : ja->arr) {
                    require(item.type == JsonVal::Object, "存档动作条目损坏");
                    ActionDef a;
                    a.t_s = item.get_num("t_s");
                    const int k = item.get_int("kind");
                    require(k >= 0 && k <= static_cast<int>(ActionKind::MergeContainers), "存档动作枚举越界");
                    a.kind = static_cast<ActionKind>(k);
                    a.idx1 = item.get_int("idx1");
                    a.idx2 = item.get_int("idx2");
                    a.value = item.get_num("value");
                    a.aux_value = item.get_num("aux_value");
                    a.label = item.get_str("label");
                    if (const auto *jm = item.find("mutation")) {
                        a.mutation = read_mutation_json(*jm);
                    }
                    cand_actions.push_back(std::move(a));
                }
            }
            if (const auto *jcg = env.find("container_geom")) {
                require(jcg->type == JsonVal::Array, "存档容器几何元数据损坏");
                cand_cgeom.clear();
                for (const auto &item : jcg->arr) {
                    require(item.type == JsonVal::Object, "存档容器几何条目损坏");
                    ContainerGeomMeta cg;
                    cg.x_m = item.get_num("x");
                    cg.z_m = item.get_num("z");
                    if (const auto *sb = item.find("seg")) cg.has_segment = (sb->type == JsonVal::Bool && sb->b);
                    cg.x0_m = item.get_num("x0");
                    cg.z0_m = item.get_num("z0");
                    cg.x1_m = item.get_num("x1");
                    cg.z1_m = item.get_num("z1");
                    cg.width_m = item.get_num("w", 12.0);
                    cand_cgeom.push_back(cg);
                }
            }
            if (const auto *jdg = env.find("door_geom")) {
                require(jdg->type == JsonVal::Array, "存档门几何元数据损坏");
                cand_dgeom.clear();
                for (const auto &item : jdg->arr) {
                    DoorGeomMeta dg;
                    dg.is_bypass = (item.type == JsonVal::Bool && item.b);
                    cand_dgeom.push_back(dg);
                }
            }
            if (const auto *jw = env.find("weather_ops")) {
                require(jw->type == JsonVal::Array, "存档外部通量记录损坏");
                for (const auto &item : jw->arr) {
                    require(item.type == JsonVal::Object, "存档外部通量条目损坏");
                    WeatherOpEntry op;
                    const auto *rb = item.find("reset");
                    op.is_reset_from = (rb && rb->type == JsonVal::Bool && rb->b);
                    op.t0_s = item.get_num("t0_s");
                    op.t1_s = item.get_num("t1_s");
                    op.evap_rate_ms = item.get_num("evap_rate_ms");
                    op.preset_name = item.get_str("preset");
                    if (const auto *jr = item.find("rain_rates_ms")) {
                        require(jr->type == JsonVal::Array, "存档面注入率数组损坏");
                        for (const auto &rv : jr->arr) {
                            require(rv.type == JsonVal::Number && std::isfinite(rv.num), "存档面注入率数值非法");
                            op.rain_rates_ms.push_back(rv.num);
                        }
                    }
                    cand_weather_ops.push_back(std::move(op));
                }
            }
        }

        std::string err;
        auto cand_world = ContainerWorld::try_create(preset.graph, preset.base_weather, std::move(cand_actions), err);
        require(cand_world != nullptr, "存档环境校验失败: " + err);
        require(replay_weather_ops(*cand_world, preset.base_weather, cand_weather_ops, err),
                "存档外部通量恢复失败: " + err);
        WorldState cand_state;
        require(cand_world->load_snapshot(zzcw_bytes, cand_state, err), err);

        // 事务提交点：全部校验通过才替换当前持有状态
        world = std::move(cand_world);
        live = std::move(cand_state);
        live_container_geom = std::move(cand_cgeom);
        live_door_geom = std::move(cand_dgeom);
        weather_history = std::move(cand_weather_ops);
        latest_compare.reset();
        record_trace_sample();
    }

    int solver_threads() const {
        if (!world || world->component_count() <= 1) return 1;
        const unsigned hc = std::thread::hardware_concurrency();
        return static_cast<int>(std::clamp<unsigned>(hc == 0 ? 4u : hc, 1u, 8u));
    }

    void advance_by(double dt_s, bool fine_step) {
        const double max_allow = std::max(kTenYearsSec, preset.horizon_s) + 1.0;
        require(std::isfinite(dt_s) && dt_s >= 1e-3 && dt_s <= max_allow,
                "推进时长须在 0.001 秒至 10 年之间");
        AdvanceOptions opts;
        opts.num_threads = solver_threads();
        if (fine_step) {
            opts.folded = false;
            opts.unfolded_dt_s = std::min(1.0, dt_s);
        } else {
            opts.folded = true;
        }
        std::string err;
        require(world->advance_to(live, live.t_s + dt_s, opts, err), err);
        latest_compare.reset();
        record_trace_sample();
    }

    void apply_live_action(const ActionDef &act) {
        std::string err;
        require(world->apply_action_now(live, act, err), err);
        latest_compare.reset();
        record_trace_sample();
    }

    void set_door_sill(int32_t door_idx, double sill_m) {
        const auto &g = world->graph();
        require(door_idx >= 0 && static_cast<size_t>(door_idx) < g.doors.size(), "接触边界编号越界");
        std::ostringstream lb;
        lb << std::fixed << std::setprecision(2)
           << "调节 " << g.doors[static_cast<size_t>(door_idx)].name << " 门槛至 " << sill_m << "m";
        apply_live_action({live.t_s, ActionKind::SetDoorSill, door_idx, -1, sill_m, 0.0, lb.str()});
    }

    void set_door_conductance(int32_t door_idx, double conductance) {
        const auto &g = world->graph();
        require(door_idx >= 0 && static_cast<size_t>(door_idx) < g.doors.size(), "接触边界编号越界");
        std::ostringstream lb;
        lb << std::fixed << std::setprecision(2)
           << "调节 " << g.doors[static_cast<size_t>(door_idx)].name << " 开度至 " << conductance;
        apply_live_action({live.t_s, ActionKind::SetDoorConductance, door_idx, -1, conductance, 0.0, lb.str()});
    }

    void set_boundary_stub(int32_t door_idx, const std::string &mode) {
        const auto &g = world->graph();
        require(door_idx >= 0 && static_cast<size_t>(door_idx) < g.doors.size(), "接触边界编号越界");
        require(mode == "rigid" || mode == "erodible", "边界响应桩模式仅支持 rigid 或 erodible");
        const auto &dd = g.doors[static_cast<size_t>(door_idx)];
        require(dd.erodible_boundary, "该边界未配置外部冲刷测试桩基底参数");
        const DoorStubDefaults stub = (static_cast<size_t>(door_idx) < preset.door_stub_defaults.size())
                ? preset.door_stub_defaults[static_cast<size_t>(door_idx)] : DoorStubDefaults{};
        const double erode = (mode == "rigid") ? 0.0 : stub.erodible_rate;
        const double press = (mode == "rigid") ? stub.rigid_pressure_head_m : stub.erodible_pressure_head_m;
        const std::string lb = dd.name + (mode == "rigid" ? " 切换为刚性边界并恢复门槛" : " 启用外部冲刷测试桩并恢复门槛");
        apply_live_action({live.t_s, ActionKind::SetDoorBoundaryStub, door_idx, -1, erode, press, lb});
    }

    void apply_flux_override(const std::string &mode) {
        std::string err;
        const double t0 = live.t_s;
        const size_t nz = static_cast<size_t>(std::max<int32_t>(2, preset.num_rain_zones));
        if (mode == "high_flux_24h" || mode == "storm_24h") {
            const double evap = (1.5e-3) / kSecPerDay;
            std::vector<double> rain(nz, 0.0);
            if (preset.zone_direct_rain_share.empty()) {
                rain[0] = (68.0e-3) / kSecPerHour;
                rain[1] = (58.0e-3) / kSecPerHour;
            } else {
                const double rain_ms = (68.0e-3) / kSecPerHour;
                const double yield_ms = (26.0e-3) / kSecPerHour;
                rain[0] = rain_ms;
                rain[1] = yield_ms;
                for (size_t l = 0; l < preset.zone_direct_rain_share.size() && (2 + l) < nz; ++l) {
                    const double sh = preset.zone_direct_rain_share[l];
                    rain[2 + l] = (sh < 0.0) ? 0.0 : ((1.0 - sh) * yield_ms + sh * rain_ms);
                }
            }
            require(world->set_weather_override(t0, t0 + kSecPerDay, evap, rain, err), err);
            weather_history.push_back({false, t0, t0 + kSecPerDay, evap, std::move(rain), "high_flux_24h"});
        } else if (mode == "dry_loss_30d" || mode == "drought_30d") {
            const double evap = (9.5e-3) / kSecPerDay;
            std::vector<double> rain(nz, 0.0);
            require(world->set_weather_override(t0, t0 + 30.0 * kSecPerDay, evap, rain, err), err);
            weather_history.push_back({false, t0, t0 + 30.0 * kSecPerDay, evap, std::move(rain), "dry_loss_30d"});
        } else if (mode == "source_series" || mode == "natural") {
            require(world->replace_weather_from(t0, preset.base_weather, err), err);
            weather_history.push_back({true, t0, 0.0, 0.0, {}, "source_series"});
        } else {
            throw std::invalid_argument("未知外部面通量预设: " + mode);
        }
        latest_compare.reset();
    }

    void set_point_source(int32_t container_idx, double rate_m3s) {
        const auto &g = world->graph();
        require(container_idx >= 0 && static_cast<size_t>(container_idx) < g.containers.size(), "容器编号越界");
        require(std::isfinite(rate_m3s) && std::abs(rate_m3s) <= 1.0e5, "持续源汇流量须在 [-10万, +10万] m³/s 内");
        const std::string &cname = g.containers[static_cast<size_t>(container_idx)].name;
        std::ostringstream lb;
        if (std::abs(rate_m3s) <= 1e-12) {
            rate_m3s = 0.0;
            lb << "关闭 " << cname << " 持续源汇 (0 m³/s)";
        } else if (rate_m3s > 0.0) {
            lb << std::fixed << std::setprecision(2) << "设 " << cname << " 持续源 +" << rate_m3s << " m³/s";
        } else {
            lb << std::fixed << std::setprecision(2) << "设 " << cname << " 持续汇 " << rate_m3s << " m³/s";
        }
        apply_live_action({live.t_s, ActionKind::SetPointSource, container_idx, -1, rate_m3s, 0.0, lb.str()});
    }

    void reshape_container(int32_t container_idx, const std::string &mode, double amount) {
        const auto &g = world->graph();
        require(container_idx >= 0 && static_cast<size_t>(container_idx) < g.containers.size(), "容器编号越界");
        const auto &cd = g.containers[static_cast<size_t>(container_idx)];
        require(!cd.retired, "已填平归档的容器不可再改造");
        require(std::isfinite(amount), "改造参数须为有限数值");

        auto mut = std::make_shared<TopologyMutation>();
        std::ostringstream lb;
        lb << std::fixed << std::setprecision(2);
        if (mode == "deepen") {
            require(amount >= 0.1 && amount <= 50.0, "挖深深度须在 [0.1, 50] m 内");
            const double dh = amount;
            double ref_area = cd.knots[1].area_m2;
            if (!(ref_area > 0.0)) {
                ref_area = (cd.knots[1].volume_m3 - cd.knots[0].volume_m3) /
                        std::max(1e-3, cd.knots[1].head_m - cd.knots[0].head_m);
            }
            const double extra_v = std::max(1.0, ref_area * dh);
            mut->new_knots.push_back({0.0, cd.knots[0].head_m - dh, 0.0, 0.0});
            for (size_t k = 1; k < cd.knots.size(); ++k) {
                Knot kn = cd.knots[k];
                kn.volume_m3 += extra_v;
                mut->new_knots.push_back(kn);
            }
            lb << cd.name << " 挖深 " << dh << "m";
        } else if (mode == "fill_shallow") {
            require(amount >= 0.1 && amount <= 50.0, "填浅高度须在 [0.1, 50] m 内");
            const double span_h = cd.knots.back().head_m - cd.knots.front().head_m;
            const double max_shift = std::max(0.05, span_h * 0.85);
            const double dh = std::min(amount, max_shift);
            const double new_bed = cd.knots.front().head_m + dh;
            const double v_cut = head_to_volume(cd, new_bed);
            mut->new_knots.push_back({0.0, new_bed, 0.0, 0.0});
            for (const auto &kn : cd.knots) {
                if (kn.head_m > new_bed + 1e-6 && kn.volume_m3 > v_cut + 1e-6) {
                    Knot out_k = kn;
                    out_k.volume_m3 = kn.volume_m3 - v_cut;
                    mut->new_knots.push_back(out_k);
                }
            }
            if (mut->new_knots.size() < 2) {
                Knot top = cd.knots.back();
                top.volume_m3 = std::max(1.0, top.volume_m3);
                top.head_m = new_bed + std::max(0.5, span_h * 0.25);
                mut->new_knots.push_back(top);
            }
            lb << cd.name << " 填浅 " << dh << "m";
        } else if (mode == "widen") {
            require(amount >= 1.1 && amount <= 5.0, "扩宽倍率须在 [1.1, 5.0] 内");
            mut->new_knots.reserve(cd.knots.size());
            for (const auto &kn : cd.knots) {
                Knot out_k = kn;
                out_k.volume_m3 *= amount;
                out_k.area_m2 *= amount;
                out_k.seep_area_m2 *= amount;
                mut->new_knots.push_back(out_k);
            }
            mut->new_rain_area_m2 = cd.rain_area_m2 * amount;
            lb << cd.name << " 扩宽 ×" << amount;
        } else if (mode == "set_seep_rate") {
            require(amount >= 0.0 && amount <= 1.0e-2, "底面渗透率须在 [0, 0.01] m/s 内");
            mut->new_knots = cd.knots;
            mut->new_seep_rate_ms = amount;
            lb << cd.name << " 调整底面渗透率至 " << std::scientific << amount << " m/s";
        } else {
            throw std::invalid_argument("未知容器重塑模式: " + mode);
        }

        apply_live_action({live.t_s, ActionKind::ReshapeContainer, container_idx, -1, amount, 0.0, lb.str(), mut});
    }

    void split_container(int32_t container_idx, double split_ratio, double sill_offset_m, double conductance) {
        const auto &g = world->graph();
        require(container_idx >= 0 && static_cast<size_t>(container_idx) < g.containers.size(), "容器编号越界");
        const auto &cd = g.containers[static_cast<size_t>(container_idx)];
        require(!cd.retired, "已填平归档的容器不可拆分");
        require(std::isfinite(split_ratio) && split_ratio >= 0.15 && split_ratio <= 0.85, "拆分比例须在 [0.15, 0.85] 内");
        require(std::isfinite(sill_offset_m) && sill_offset_m >= -50.0 && sill_offset_m <= 200.0, "新门槛高差须在 [-50, 200] m 内");
        require(std::isfinite(conductance) && conductance >= 0.0 && conductance <= 10000.0, "新门槛导水开度须在 [0, 10000] 内");

        const int32_t new_idx = static_cast<int32_t>(g.containers.size());
        const double r_a = split_ratio;
        const double r_b = 1.0 - split_ratio;

        auto scale_container = [&](const ContainerDef &src, double r, const std::string &new_name, bool keep_thresholds) {
            ContainerDef out = src;
            out.name = new_name;
            out.rain_area_m2 *= r;
            out.retired = false;
            for (auto &k : out.knots) {
                k.volume_m3 *= r;
                k.area_m2 *= r;
                k.seep_area_m2 *= r;
            }
            if (!keep_thresholds) {
                out.threshold_events.clear();
            }
            return out;
        };

        auto mut = std::make_shared<TopologyMutation>();
        mut->split_part_a = scale_container(cd, r_a, cd.name, true);
        mut->split_part_b = scale_container(cd, r_b, cd.name + "-B", false);

        const double head_now = world->head_m(live, container_idx);
        const double bed_a = mut->split_part_a.knots[0].head_m;
        const double sill_m = std::max(bed_a, head_now + sill_offset_m);
        mut->split_door.name = cd.name + "→" + mut->split_part_b.name;
        mut->split_door.a = container_idx;
        mut->split_door.b = new_idx;
        mut->split_door.sill_m = sill_m;
        mut->split_door.conductance = conductance;
        mut->split_door.two_way = false;

        for (size_t e = 0; e < g.doors.size(); ++e) {
            if (g.doors[e].a == container_idx) {
                mut->move_doors_to_b.push_back(static_cast<int32_t>(e));
            }
        }

        std::ostringstream lb;
        lb << std::fixed << std::setprecision(2)
           << cd.name << " 拦腰拆分为 " << mut->split_part_b.name << "（门槛 " << sill_m << "m）";
        apply_live_action({live.t_s, ActionKind::SplitContainer, container_idx, -1, split_ratio, sill_offset_m, lb.str(), mut});

        // 同步更新 3D/2D 动态几何 metadata
        if (static_cast<size_t>(container_idx) < live_container_geom.size()) {
            auto ga = live_container_geom[static_cast<size_t>(container_idx)];
            auto gb = ga;
            if (ga.has_segment) {
                const double xm = ga.x0_m + (ga.x1_m - ga.x0_m) * r_a;
                const double zm = ga.z0_m + (ga.z1_m - ga.z0_m) * r_a;
                ga.x1_m = xm; ga.z1_m = zm;
                ga.x_m = 0.5 * (ga.x0_m + ga.x1_m); ga.z_m = 0.5 * (ga.z0_m + ga.z1_m);
                gb.x0_m = xm; gb.z0_m = zm;
                gb.x_m = 0.5 * (gb.x0_m + gb.x1_m); gb.z_m = 0.5 * (gb.z0_m + gb.z1_m);
                live_container_geom[static_cast<size_t>(container_idx)] = ga;
            } else {
                const double off = std::max(80.0, ga.width_m * 1.4);
                gb.x_m += off; gb.z_m += off * 0.45;
            }
            live_container_geom.push_back(gb);
        }
        if (live_door_geom.size() + 1 == world->graph().doors.size()) {
            live_door_geom.push_back({false});
        }
    }

    void add_adjacent_container(int32_t anchor_idx, double sill_m, double bed_offset_m,
            double capacity_m3, double seep_rate_ms, double conductance, bool two_way,
            int32_t second_target_idx, std::optional<double> second_sill_m,
            double second_conductance, bool second_two_way, double rain_area_shift_m2) {
        const auto &g = world->graph();
        require(anchor_idx >= 0 && static_cast<size_t>(anchor_idx) < g.containers.size(), "锚点容器编号越界");
        const auto &src = g.containers[static_cast<size_t>(anchor_idx)];
        require(!src.retired, "已归档容器旁不可新建相连容器");
        require(second_target_idx >= -2 && second_target_idx != anchor_idx &&
                (second_target_idx < 0 || static_cast<size_t>(second_target_idx) < g.containers.size()),
                "第二连接目标编号越界或与锚点相同");
        if (second_target_idx >= 0) {
            require(!g.containers[static_cast<size_t>(second_target_idx)].retired, "第二连接目标已归档");
        }
        require(std::isfinite(sill_m) && sill_m >= -500.0 && sill_m <= 5000.0, "门槛高程非法");
        require(std::isfinite(bed_offset_m) && bed_offset_m >= -100.0 && bed_offset_m <= 100.0, "底高差须在 [-100, 100] m 内");
        require(std::isfinite(capacity_m3) && capacity_m3 >= 10.0 && capacity_m3 <= 1.0e9, "容积须在 [10, 1e9] m³ 内");
        require(std::isfinite(seep_rate_ms) && seep_rate_ms >= 0.0 && seep_rate_ms <= 1.0e-2, "底面渗透率须在 [0, 0.01] m/s 内");
        require(std::isfinite(conductance) && conductance >= 0.0 && conductance <= 10000.0, "导水开度须在 [0, 10000] 内");
        require(std::isfinite(second_conductance) && second_conductance >= 0.0 && second_conductance <= 10000.0, "第二边界导水开度非法");
        require(std::isfinite(rain_area_shift_m2) && rain_area_shift_m2 >= 0.0 && rain_area_shift_m2 <= 1.0e9, "受水面积划拨非法");

        const int32_t new_idx = static_cast<int32_t>(g.containers.size());
        const double anchor_bed = src.knots.front().head_m;
        const double bed_new = anchor_bed + bed_offset_m;
        const double use_sill = two_way ? std::max({sill_m, anchor_bed, bed_new}) : std::max(sill_m, anchor_bed);

        const double v1 = capacity_m3 * 0.25;
        const double a1 = v1 / 1.5;
        const double a2 = std::max(a1, (capacity_m3 - v1) * 2.0 / 4.5 - a1);
        const double shifted_rain = std::min(rain_area_shift_m2, src.rain_area_m2);

        const std::string cname = "N-" + std::to_string(new_idx);
        ContainerDef nc;
        nc.name = cname;
        nc.knots = {
            {0.0, bed_new, 0.0, 0.0},
            {v1, bed_new + 1.5, a1, a1},
            {capacity_m3, bed_new + 6.0, a2, a2},
        };
        nc.rain_area_m2 = shifted_rain;
        nc.evap_factor = 1.0;
        nc.seep_rate_ms = seep_rate_ms;
        nc.seep_target = -1;
        nc.rain_zone = src.rain_zone;
        nc.threshold_events.push_back({cname + " 入水激活", 0, 0.0, true, true});

        DoorDef d_in;
        d_in.name = src.name + (two_way ? "↔" : "→") + cname;
        d_in.a = anchor_idx;
        d_in.b = new_idx;
        d_in.sill_m = use_sill;
        d_in.conductance = conductance;
        d_in.two_way = two_way;

        auto mut = std::make_shared<TopologyMutation>();
        if (shifted_rain > 0.0) {
            mut->rain_area_adjustments.emplace_back(anchor_idx, src.rain_area_m2 - shifted_rain);
        }
        mut->add_containers.push_back(std::move(nc));
        mut->add_doors.push_back(std::move(d_in));

        if (second_target_idx >= -1) {
            const bool sec_tw = (second_target_idx >= 0) && second_two_way;
            const double raw_s2 = second_sill_m.has_value() ? *second_sill_m : (bed_new + 0.5);
            double s2 = std::max(bed_new, raw_s2);
            if (sec_tw && second_target_idx >= 0) {
                s2 = std::max(s2, g.containers[static_cast<size_t>(second_target_idx)].knots.front().head_m);
            }
            DoorDef d_out;
            d_out.a = new_idx;
            d_out.b = second_target_idx;
            d_out.sill_m = s2;
            d_out.conductance = second_conductance;
            d_out.two_way = sec_tw;
            d_out.name = (second_target_idx >= 0)
                    ? (cname + (sec_tw ? "↔" : "→") + g.containers[static_cast<size_t>(second_target_idx)].name)
                    : (cname + "→OUT");
            mut->add_doors.push_back(std::move(d_out));
        }

        std::ostringstream lb;
        lb << std::fixed << std::setprecision(2)
           << "在 " << src.name << " 旁新建容器 " << cname
           << (two_way ? "（双向" : "（单向") << "门槛 " << use_sill << "m";
        if (second_target_idx == -2) lb << "，盲端）";
        else if (second_target_idx == -1) lb << "，连至 OUT）";
        else lb << "，连至 " << g.containers[static_cast<size_t>(second_target_idx)].name << "）";

        apply_live_action({live.t_s, ActionKind::AddTopology, anchor_idx, second_target_idx, use_sill, conductance, lb.str(), mut});

        if (static_cast<size_t>(anchor_idx) < live_container_geom.size()) {
            const auto &gf = live_container_geom[static_cast<size_t>(anchor_idx)];
            ContainerGeomMeta gn;
            const double angle = 0.72 * static_cast<double>(new_idx % 9 + 1);
            const double dist = std::max(95.0, std::min(220.0, std::sqrt(a1) * 1.1));
            if (second_target_idx >= 0 && static_cast<size_t>(second_target_idx) < live_container_geom.size()) {
                const auto &gt = live_container_geom[static_cast<size_t>(second_target_idx)];
                gn.has_segment = true;
                gn.x0_m = gf.x_m;
                gn.z0_m = gf.z_m;
                gn.x1_m = gt.x_m;
                gn.z1_m = gt.z_m;
                gn.x_m = 0.5 * (gn.x0_m + gn.x1_m);
                gn.z_m = 0.5 * (gn.z0_m + gn.z1_m);
                gn.width_m = std::clamp(std::sqrt(a1) * 0.25, 14.0, 48.0);
            } else if (second_target_idx == -1) {
                gn.has_segment = true;
                gn.x0_m = gf.x_m;
                gn.z0_m = gf.z_m;
                gn.x1_m = gf.x_m + std::cos(angle) * dist * 1.3;
                gn.z1_m = gf.z_m + std::sin(angle) * dist * 1.3;
                gn.x_m = 0.5 * (gn.x0_m + gn.x1_m);
                gn.z_m = 0.5 * (gn.z0_m + gn.z1_m);
                gn.width_m = std::clamp(std::sqrt(a1) * 0.25, 14.0, 48.0);
            } else {
                gn.has_segment = false;
                gn.x_m = gf.x_m + std::cos(angle) * dist;
                gn.z_m = gf.z_m + std::sin(angle) * dist;
                gn.x0_m = gn.x_m;
                gn.z0_m = gn.z_m;
                gn.x1_m = gn.x_m;
                gn.z1_m = gn.z_m;
                gn.width_m = std::clamp(std::sqrt(a1) * 0.85, 22.0, 90.0);
            }
            live_container_geom.push_back(gn);
        }
        while (live_door_geom.size() < world->graph().doors.size()) {
            live_door_geom.push_back({false});
        }
    }

    void add_door(int32_t a_idx, int32_t b_idx, double sill_m, double conductance, bool two_way) {
        const auto &g = world->graph();
        require(a_idx >= 0 && static_cast<size_t>(a_idx) < g.containers.size(), "起点容器编号越界");
        require(b_idx >= -1 && b_idx != a_idx &&
                (b_idx < 0 || static_cast<size_t>(b_idx) < g.containers.size()),
                "终点容器编号越界或与起点相同");
        require(!g.containers[static_cast<size_t>(a_idx)].retired, "起点容器已归档");
        if (b_idx >= 0) require(!g.containers[static_cast<size_t>(b_idx)].retired, "终点容器已归档");
        require(std::isfinite(sill_m) && sill_m >= -500.0 && sill_m <= 5000.0, "门槛高程非法");
        require(std::isfinite(conductance) && conductance >= 0.0 && conductance <= 10000.0, "导水开度非法");

        const bool use_tw = (b_idx >= 0) && two_way;
        double use_sill = std::max(sill_m, g.containers[static_cast<size_t>(a_idx)].knots.front().head_m);
        if (use_tw && b_idx >= 0) {
            use_sill = std::max(use_sill, g.containers[static_cast<size_t>(b_idx)].knots.front().head_m);
        }

        DoorDef d;
        d.a = a_idx;
        d.b = b_idx;
        d.sill_m = use_sill;
        d.conductance = conductance;
        d.two_way = use_tw;
        const std::string &na = g.containers[static_cast<size_t>(a_idx)].name;
        const std::string nb = (b_idx >= 0) ? g.containers[static_cast<size_t>(b_idx)].name : "OUT";
        d.name = na + (use_tw ? "↔" : "→") + nb;

        auto mut = std::make_shared<TopologyMutation>();
        mut->add_doors.push_back(std::move(d));

        std::ostringstream lb;
        lb << std::fixed << std::setprecision(2)
           << "新增接触边界 " << na << (use_tw ? "↔" : "→") << nb << "（门槛 " << use_sill << "m）";
        apply_live_action({live.t_s, ActionKind::AddTopology, a_idx, b_idx, use_sill, conductance, lb.str(), mut});
        while (live_door_geom.size() < world->graph().doors.size()) {
            live_door_geom.push_back({false});
        }
    }

    void merge_containers(int32_t keep_idx, int32_t from_idx) {
        const auto &g = world->graph();
        require(keep_idx >= 0 && static_cast<size_t>(keep_idx) < g.containers.size(), "保留容器编号越界");
        require(from_idx >= 0 && static_cast<size_t>(from_idx) < g.containers.size() && from_idx != keep_idx,
                "被合并容器编号越界或与保留容器相同");
        const auto &ck = g.containers[static_cast<size_t>(keep_idx)];
        const auto &cf = g.containers[static_cast<size_t>(from_idx)];
        require(!ck.retired && !cf.retired, "已归档容器不可合并");

        auto interp_field = [](const ContainerDef &c, double h, int field) -> double {
            if (h <= c.knots.front().head_m) return 0.0;
            const auto &last = c.knots.back();
            if (h >= last.head_m) {
                if (field == 0) {
                    const double slope = std::max(1.0, last.area_m2);
                    return last.volume_m3 + slope * (h - last.head_m);
                }
                return (field == 1) ? last.area_m2 : last.seep_area_m2;
            }
            for (size_t i = 1; i < c.knots.size(); ++i) {
                const auto &k0 = c.knots[i - 1];
                const auto &k1 = c.knots[i];
                if (h <= k1.head_m) {
                    const double t = (h - k0.head_m) / std::max(1e-12, k1.head_m - k0.head_m);
                    if (field == 0) return k0.volume_m3 + t * (k1.volume_m3 - k0.volume_m3);
                    if (field == 1) return k0.area_m2 + t * (k1.area_m2 - k0.area_m2);
                    return k0.seep_area_m2 + t * (k1.seep_area_m2 - k0.seep_area_m2);
                }
            }
            return 0.0;
        };

        std::vector<double> heads;
        heads.reserve(ck.knots.size() + cf.knots.size());
        for (const auto &k : ck.knots) heads.push_back(k.head_m);
        for (const auto &k : cf.knots) heads.push_back(k.head_m);
        std::sort(heads.begin(), heads.end());
        std::vector<double> uniq_heads;
        for (double h : heads) {
            if (uniq_heads.empty() || h > uniq_heads.back() + 1e-6) uniq_heads.push_back(h);
        }
        require(uniq_heads.size() >= 2, "合并容器水位节点不足");

        ContainerDef mc = ck;
        mc.retired = false;
        mc.rain_area_m2 = ck.rain_area_m2 + cf.rain_area_m2;
        mc.evap_factor = std::max(ck.evap_factor, cf.evap_factor);
        mc.seep_rate_ms = 0.5 * (ck.seep_rate_ms + cf.seep_rate_ms);
        if (mc.seep_target == from_idx || mc.seep_target == keep_idx) mc.seep_target = -1;
        mc.knots.clear();
        for (double h : uniq_heads) {
            const double v = interp_field(ck, h, 0) + interp_field(cf, h, 0);
            const double a = interp_field(ck, h, 1) + interp_field(cf, h, 1);
            const double s = interp_field(ck, h, 2) + interp_field(cf, h, 2);
            if (!mc.knots.empty()) {
                if (v <= mc.knots.back().volume_m3 + 1e-9) continue;
            }
            mc.knots.push_back({mc.knots.empty() ? 0.0 : v, h, a, s});
        }
        if (mc.knots.size() < 2) {
            const double h_top = uniq_heads.back();
            mc.knots.push_back({std::max(1.0, ck.knots.back().volume_m3 + cf.knots.back().volume_m3),
                    std::max(h_top, mc.knots[0].head_m + 0.5),
                    ck.knots.back().area_m2 + cf.knots.back().area_m2,
                    ck.knots.back().seep_area_m2 + cf.knots.back().seep_area_m2});
        }
        // 保留阈值事件统一转为精确体积，避免合并后折点重排导致下标漂移
        for (auto &ev : mc.threshold_events) {
            if (ev.knot_index >= 0) {
                ev.threshold_volume_m3 = resolve_threshold_volume(ck, ev);
                ev.knot_index = -1;
            }
        }

        auto mut = std::make_shared<TopologyMutation>();
        mut->merged_container = std::move(mc);

        std::ostringstream lb;
        lb << "二合一合并 " << cf.name << " → " << ck.name;
        apply_live_action({live.t_s, ActionKind::MergeContainers, keep_idx, from_idx, 0.0, 0.0, lb.str(), mut});

        if (static_cast<size_t>(keep_idx) < live_container_geom.size() &&
                static_cast<size_t>(from_idx) < live_container_geom.size()) {
            auto &gk = live_container_geom[static_cast<size_t>(keep_idx)];
            const auto &gf = live_container_geom[static_cast<size_t>(from_idx)];
            gk.x_m = 0.5 * (gk.x_m + gf.x_m);
            gk.z_m = 0.5 * (gk.z_m + gf.z_m);
            gk.width_m = std::max(gk.width_m, gf.width_m) * 1.15;
            if (gk.has_segment && gf.has_segment) {
                gk.x1_m = gf.x1_m;
                gk.z1_m = gf.z1_m;
            }
        }
    }

    void retire_container(int32_t container_idx, int32_t drain_target_idx) {
        const auto &g = world->graph();
        require(container_idx >= 0 && static_cast<size_t>(container_idx) < g.containers.size(), "容器编号越界");
        const auto &cd = g.containers[static_cast<size_t>(container_idx)];
        std::ostringstream lb;
        lb << "填平归档 " << cd.name;
        if (drain_target_idx >= 0 && static_cast<size_t>(drain_target_idx) < g.containers.size()) {
            lb << "（残水排入 " << g.containers[static_cast<size_t>(drain_target_idx)].name << "）";
        }
        apply_live_action({live.t_s, ActionKind::RetireContainer, container_idx, drain_target_idx, 0.0, 0.0, lb.str()});
    }

    void apply_bucket_op(const std::string &op) {
        require(preset.roles.has_bucket_ops, "当前工况不含独立封闭移动容器与干坡组件");
        const int32_t cb = preset.roles.bucket_container;
        const int32_t cu = preset.roles.upper_lake_container;
        const int32_t cs = preset.roles.splash_container;
        if (op == "scoop_20l") {
            apply_live_action({live.t_s, ActionKind::TransferVolume, cu, cb, 0.020, 0.0, "封闭容器从上湖装水 20L"});
        } else if (op == "cap") {
            apply_live_action({live.t_s, ActionKind::SetEvapFactor, cb, -1, 0.0, 0.0, "封闭容器盖盖（零蒸发）"});
        } else if (op == "uncap") {
            apply_live_action({live.t_s, ActionKind::SetEvapFactor, cb, -1, 1.0, 0.0, "封闭容器开盖（恢复蒸发）"});
        } else if (op == "pour_10l") {
            apply_live_action({live.t_s, ActionKind::TransferVolume, cb, cs, 0.010, 0.0, "向干坡浅凹台泼水 10L"});
        } else if (op == "dump_500l") {
            apply_live_action({live.t_s, ActionKind::InjectExternalVolume, cs, -1, 0.500, 0.0, "向干坡浅凹台倾倒 500L"});
        } else {
            throw std::invalid_argument("未知移动容器动作: " + op);
        }
    }

    void inject_container(int32_t container_idx, double volume_m3) {
        const auto &g = world->graph();
        require(container_idx >= 0 && static_cast<size_t>(container_idx) < g.containers.size(), "容器编号越界");
        require(std::isfinite(volume_m3) && volume_m3 > 0.0 && volume_m3 <= 5.0e6, "单次注水量须在 (0, 500万] m³ 内");
        std::ostringstream lb;
        lb << std::fixed << std::setprecision(1)
           << "向 " << g.containers[static_cast<size_t>(container_idx)].name << " 注水 " << volume_m3 << " m³";
        apply_live_action({live.t_s, ActionKind::InjectExternalVolume, container_idx, -1, volume_m3, 0.0, lb.str()});
    }

    void run_compare(const std::string &horizon) {
        double target_s = live.t_s;
        bool advance_live_too = false;
        if (horizon == "full_10y") {
            target_s = std::max(live.t_s, preset.default_compare_s);
            if (live.t_s < target_s - 1e-7) advance_live_too = true;
        } else if (horizon == "short") {
            if (live.t_s > 0.0) {
                target_s = live.t_s;
            } else {
                target_s = (preset.default_compare_s < kTenYearsSec - 1.0)
                        ? preset.default_compare_s
                        : ((2.0 * 365.0 + 215.0) * kSecPerDay);
                advance_live_too = true;
            }
        } else if (horizon == "auto" || horizon == "current" || horizon.empty()) {
            if (live.t_s <= 1e-9) {
                target_s = preset.default_compare_s;
                advance_live_too = true;
            } else {
                target_s = live.t_s;
            }
        } else {
            throw std::invalid_argument("未知双轨对账范围: " + horizon);
        }

        const int n_threads = solver_threads();
        if (advance_live_too) {
            AdvanceOptions opt_live;
            opt_live.folded = true;
            opt_live.num_threads = n_threads;
            std::string err;
            require(world->advance_to(live, target_s, opt_live, err), err);
            record_trace_sample();
        }

        std::string err;
        auto w_unfold = ContainerWorld::try_create(preset.graph, world->weather(), world->actions(), err);
        auto w_fold = ContainerWorld::try_create(preset.graph, world->weather(), world->actions(), err);
        require(w_unfold != nullptr && w_fold != nullptr, "构建双轨对照世界失败: " + err);

        WorldState st_u, st_f;
        require(w_unfold->make_initial_state(preset.init_volumes, st_u, err), err);
        require(w_fold->make_initial_state(preset.init_volumes, st_f, err), err);

        AdvanceOptions opt_u;
        opt_u.folded = false;
        opt_u.num_threads = n_threads;
        if (preset.graph.containers.size() > 50) {
            if (target_s <= 2.0 * kSecPerDay) opt_u.unfolded_dt_s = 1.0;
            else if (target_s <= 7.0 * kSecPerDay) opt_u.unfolded_dt_s = 10.0;
            else opt_u.unfolded_dt_s = 60.0;
        } else {
            if (target_s <= 3.0 * kSecPerDay) opt_u.unfolded_dt_s = 1.0;
            else if (target_s <= 45.0 * kSecPerDay) opt_u.unfolded_dt_s = 10.0;
            else opt_u.unfolded_dt_s = 60.0;
        }

        AdvanceOptions opt_f;
        opt_f.folded = true;
        opt_f.num_threads = n_threads;

        const auto t_u0 = Clock::now();
        require(w_unfold->advance_to(st_u, target_s, opt_u, err), "持续展开轨失败: " + err);
        const double ms_u = elapsed_ms(t_u0);

        const auto t_f0 = Clock::now();
        require(w_fold->advance_to(st_f, target_s, opt_f, err), "折叠快进轨失败: " + err);
        const double ms_f = elapsed_ms(t_f0);

        CompareReport rep;
        rep.target_s = target_s;
        rep.unfolded_dt_s = opt_u.unfolded_dt_s;
        rep.unfolded_ms = ms_u;
        rep.folded_ms = ms_f;
        rep.speedup = ms_u / std::max(0.05, ms_f);

        const auto &end_g = w_fold->graph();
        for (size_t i = 0; i < end_g.containers.size(); ++i) {
            const double vu = st_u.volumes_m3[i];
            const double vf = st_f.volumes_m3[i];
            const double ad = std::abs(vu - vf);
            const double sc = std::max({1.0, std::abs(vu), std::abs(vf)});
            const double rd = ad / sc;
            if (ad > rep.max_vol_abs_m3) {
                rep.max_vol_abs_m3 = ad;
                rep.worst_container = end_g.containers[i].name;
            }
            if (rd > rep.max_vol_rel) rep.max_vol_rel = rd;
            rep.containers.push_back({
                static_cast<int32_t>(i),
                end_g.containers[i].name,
                vu, vf, ad, rd,
                (static_cast<int32_t>(i) == preset.roles.bucket_container),
                false
            });
        }

        for (size_t e = 0; e < end_g.doors.size(); ++e) {
            rep.max_sill_diff_m = std::max(rep.max_sill_diff_m, std::abs(st_u.doors[e].sill_m - st_f.doors[e].sill_m));
            const double wf_diff = std::abs(st_u.waterfall_inflight_m3[e] - st_f.waterfall_inflight_m3[e]);
            rep.max_inflight_diff_m3 = std::max(rep.max_inflight_diff_m3, wf_diff);
            if (end_g.doors[e].feeds_waterfall && end_g.doors[e].waterfall_delay_s > 0.0) {
                const double wu = st_u.waterfall_inflight_m3[e];
                const double wf = st_f.waterfall_inflight_m3[e];
                rep.containers.push_back({
                    static_cast<int32_t>(e),
                    end_g.doors[e].name + "（空中在途）",
                    wu, wf, wf_diff, wf_diff / std::max({1.0, wu, wf}),
                    false, true
                });
            }
        }

        rep.events_unfolded_count = st_u.events.size();
        rep.events_folded_count = st_f.events.size();
        const size_t max_ev = std::max(st_u.events.size(), st_f.events.size());
        if (st_u.events.size() != st_f.events.size()) {
            rep.event_seq_match = false;
        }
        for (size_t k = 0; k < max_ev; ++k) {
            EventDiffItem item;
            item.seq = k + 1;
            if (k < st_u.events.size() && k < st_f.events.size()) {
                const auto &eu = st_u.events[k];
                const auto &ef = st_f.events[k];
                item.title = describe_event_cn(end_g, ef);
                item.kind = pure_water_event_kind(ef.kind);
                item.unfolded_t_s = eu.t_s;
                item.folded_t_s = ef.t_s;
                item.dt_s = std::abs(eu.t_s - ef.t_s);
                item.match = (eu.kind == ef.kind && eu.subject_id == ef.subject_id && eu.sub_id == ef.sub_id);
                if (!item.match) rep.event_seq_match = false;
                else rep.max_event_dt_s = std::max(rep.max_event_dt_s, item.dt_s);
            } else if (k < st_u.events.size()) {
                const auto &eu = st_u.events[k];
                item.title = describe_event_cn(end_g, eu) + "（折叠缺失）";
                item.kind = pure_water_event_kind(eu.kind);
                item.unfolded_t_s = eu.t_s;
                item.folded_t_s = -1.0;
                item.match = false;
                rep.event_seq_match = false;
            } else {
                const auto &ef = st_f.events[k];
                item.title = describe_event_cn(end_g, ef) + "（展开缺失）";
                item.kind = pure_water_event_kind(ef.kind);
                item.unfolded_t_s = -1.0;
                item.folded_t_s = ef.t_s;
                item.match = false;
                rep.event_seq_match = false;
            }
            rep.events.push_back(std::move(item));
        }

        rep.mass_residual_unfolded_m3 = compute_mass_residual(st_u, init_total_m3);
        rep.mass_residual_folded_m3 = compute_mass_residual(st_f, init_total_m3);
        rep.total_rain_in_m3 = st_f.total_rain_in_m3;
        rep.total_external_in_m3 = st_f.total_external_in_m3;
        rep.total_point_in_m3 = st_f.total_point_in_m3;
        rep.total_evap_out_m3 = st_f.total_evap_out_m3;
        rep.total_deep_seep_out_m3 = st_f.total_deep_seep_out_m3;
        rep.total_point_out_m3 = st_f.total_point_out_m3;
        rep.total_island_export_m3 = st_f.total_island_export_m3;
        rep.stored_m3 = compute_total_stored_volume(st_f);

        if (!rep.event_seq_match) rep.reasons.push_back("水文事件触发顺序或条数不一致");
        if (rep.max_vol_rel >= 1e-5) rep.reasons.push_back("容器水量相对偏差超过 1e-5");
        if (rep.max_sill_diff_m >= 1e-6) rep.reasons.push_back("边界门槛高度偏差超过 1e-6 m");
        if (rep.max_event_dt_s >= 2.0) rep.reasons.push_back("水文事件触发时刻偏差超过 2.0 s");
        if (std::abs(rep.mass_residual_folded_m3) >= 0.1) rep.reasons.push_back("全域质量守恒残差超过 0.1 m³");
        rep.consistent = rep.reasons.empty();
        rep.unfolded_end = std::move(st_u);

        latest_compare = std::move(rep);
    }

    void write_state_metrics(std::ostream &out, const WorldState &st) const {
        double vol_sum = 0.0;
        for (double v : st.volumes_m3) vol_sum += v;
        double wf_sum = 0.0;
        for (double w : st.waterfall_inflight_m3) wf_sum += w;
        int breached_cnt = 0;
        const auto &g = world->graph();
        for (size_t e = 0; e < st.doors.size() && e < g.doors.size(); ++e) {
            if (g.doors[e].erodible_boundary && st.doors[e].breached) ++breached_cnt;
        }
        int alarm_cnt = 0;
        for (uint8_t a : st.threshold_active) if (a) ++alarm_cnt;

        out << "{\"elapsed_s\":"; write_json_num(out, st.t_s);
        out << ",\"stored_m3\":"; write_json_num(out, vol_sum + wf_sum);
        out << ",\"inflight_m3\":"; write_json_num(out, wf_sum);
        out << ",\"rain_in_m3\":"; write_json_num(out, st.total_rain_in_m3);
        out << ",\"external_in_m3\":"; write_json_num(out, st.total_external_in_m3);
        out << ",\"point_in_m3\":"; write_json_num(out, st.total_point_in_m3);
        out << ",\"evap_out_m3\":"; write_json_num(out, st.total_evap_out_m3);
        out << ",\"deep_seep_out_m3\":"; write_json_num(out, st.total_deep_seep_out_m3);
        out << ",\"point_out_m3\":"; write_json_num(out, st.total_point_out_m3);
        out << ",\"export_m3\":"; write_json_num(out, st.total_island_export_m3);
        out << ",\"mass_residual_m3\":"; write_json_num(out, compute_mass_residual(st, init_total_m3));
        out << ",\"energy_mj\":"; write_json_num(out, world->total_potential_energy_j(st) * 1e-6);
        out << ",\"event_count\":" << st.events.size();
        out << ",\"breached_count\":" << breached_cnt;
        out << ",\"alarm_count\":" << alarm_cnt << '}';
    }

    void write_compare_json(std::ostream &out, const CompareReport &rep) const {
        out << "{\"target_s\":"; write_json_num(out, rep.target_s);
        out << ",\"unfolded_dt_s\":"; write_json_num(out, rep.unfolded_dt_s);
        out << ",\"unfolded_ms\":"; write_json_num(out, rep.unfolded_ms);
        out << ",\"folded_ms\":"; write_json_num(out, rep.folded_ms);
        out << ",\"speedup\":"; write_json_num(out, rep.speedup);
        out << ",\"max_vol_abs_m3\":"; write_json_num(out, rep.max_vol_abs_m3);
        out << ",\"max_vol_abs_ml\":"; write_json_num(out, rep.max_vol_abs_m3 * 1.0e6);
        out << ",\"max_vol_rel\":"; write_json_num(out, rep.max_vol_rel);
        out << ",\"worst_container\":"; write_json_str(out, rep.worst_container);
        out << ",\"max_sill_diff_m\":"; write_json_num(out, rep.max_sill_diff_m);
        out << ",\"max_inflight_diff_m3\":"; write_json_num(out, rep.max_inflight_diff_m3);
        out << ",\"max_event_dt_s\":"; write_json_num(out, rep.max_event_dt_s);
        out << ",\"events_unfolded_count\":" << rep.events_unfolded_count;
        out << ",\"events_folded_count\":" << rep.events_folded_count;
        out << ",\"event_seq_match\":" << (rep.event_seq_match ? "true" : "false");
        out << ",\"mass_residual_unfolded_m3\":"; write_json_num(out, rep.mass_residual_unfolded_m3);
        out << ",\"mass_residual_folded_m3\":"; write_json_num(out, rep.mass_residual_folded_m3);
        out << ",\"total_rain_in_m3\":"; write_json_num(out, rep.total_rain_in_m3);
        out << ",\"total_external_in_m3\":"; write_json_num(out, rep.total_external_in_m3);
        out << ",\"total_point_in_m3\":"; write_json_num(out, rep.total_point_in_m3);
        out << ",\"total_evap_out_m3\":"; write_json_num(out, rep.total_evap_out_m3);
        out << ",\"total_deep_seep_out_m3\":"; write_json_num(out, rep.total_deep_seep_out_m3);
        out << ",\"total_point_out_m3\":"; write_json_num(out, rep.total_point_out_m3);
        out << ",\"total_island_export_m3\":"; write_json_num(out, rep.total_island_export_m3);
        out << ",\"stored_m3\":"; write_json_num(out, rep.stored_m3);
        out << ",\"consistent\":" << (rep.consistent ? "true" : "false");
        out << ",\"reasons\":[";
        for (size_t i = 0; i < rep.reasons.size(); ++i) {
            if (i > 0) out << ',';
            write_json_str(out, rep.reasons[i]);
        }
        out << "],\"containers\":[";
        for (size_t i = 0; i < rep.containers.size(); ++i) {
            if (i > 0) out << ',';
            const auto &c = rep.containers[i];
            out << "{\"idx\":" << c.idx << ",\"name\":"; write_json_str(out, c.name);
            out << ",\"unfolded_m3\":"; write_json_num(out, c.unfolded_m3);
            out << ",\"folded_m3\":"; write_json_num(out, c.folded_m3);
            out << ",\"diff_m3\":"; write_json_num(out, c.diff_m3);
            out << ",\"diff_ml\":"; write_json_num(out, c.diff_m3 * 1.0e6);
            out << ",\"rel_diff\":"; write_json_num(out, c.rel_diff);
            out << ",\"is_movable\":" << (c.is_movable ? "true" : "false");
            out << ",\"is_inflight\":" << (c.is_inflight ? "true" : "false") << '}';
        }
        out << "],\"events\":[";
        for (size_t i = 0; i < rep.events.size(); ++i) {
            if (i > 0) out << ',';
            const auto &ev = rep.events[i];
            out << "{\"seq\":" << ev.seq << ",\"title\":"; write_json_str(out, ev.title);
            out << ",\"kind\":"; write_json_str(out, ev.kind);
            out << ",\"unfolded_t_s\":"; write_json_num(out, ev.unfolded_t_s);
            out << ",\"folded_t_s\":"; write_json_num(out, ev.folded_t_s);
            out << ",\"dt_ms\":"; write_json_num(out, ev.dt_s * 1000.0);
            out << ",\"match\":" << (ev.match ? "true" : "false") << '}';
        }
        out << "]}";
    }

    void write_scene_json(std::ostream &out) const {
        const auto start = Clock::now();
        const auto &g = world->graph();
        const WeatherSample ws = world->query_weather_at(live.t_s);
        const double rain0_mm_hr = ws.rain_rates_ms.empty() ? 0.0 : (ws.rain_rates_ms[0] * kSecPerHour * 1000.0);
        const double rain1_mm_hr = ws.rain_rates_ms.size() > 1
                ? (ws.rain_rates_ms[1] * kSecPerHour * 1000.0) : rain0_mm_hr;
        const double evap_mm_day = ws.evap_rate_ms * kSecPerDay * 1000.0;

        out << "{\"preset\":{\"id\":"; write_json_str(out, preset.id);
        out << ",\"title\":"; write_json_str(out, preset.title);
        out << ",\"subtitle\":"; write_json_str(out, preset.subtitle);
        out << ",\"horizon_s\":"; write_json_num(out, preset.horizon_s);
        out << ",\"default_compare_s\":"; write_json_num(out, preset.default_compare_s);
        out << ",\"calendar_year_days\":" << preset.calendar_year_days;
        out << ",\"opening_day\":" << preset.opening_day;
        out << ",\"opening_seconds\":"; write_json_num(out, preset.opening_seconds);
        out << ",\"data_note\":"; write_json_str(out, preset.data_note);
        const auto &rl = preset.roles;
        out << ",\"roles\":{\"main_boundary_door\":" << rl.main_boundary_door
            << ",\"bypass_door\":" << rl.bypass_door
            << ",\"bypass_open_conductance\":"; write_json_num(out, rl.bypass_open_conductance);
        out << ",\"tributary_door\":" << rl.tributary_door
            << ",\"cliff_door\":" << rl.cliff_door
            << ",\"cliff_open_conductance\":"; write_json_num(out, rl.cliff_open_conductance);
        out << ",\"inter_island_door\":" << rl.inter_island_door
            << ",\"inter_island_open_conductance\":"; write_json_num(out, rl.inter_island_open_conductance);
        out << ",\"drive_door\":" << rl.drive_door
            << ",\"drive_open_conductance\":"; write_json_num(out, rl.drive_open_conductance);
        out << ",\"upper_lake_container\":" << rl.upper_lake_container
            << ",\"twin_lake_container\":" << rl.twin_lake_container
            << ",\"reservoir_container\":" << rl.reservoir_container
            << ",\"lowland_container\":" << rl.lowland_container
            << ",\"bucket_container\":" << rl.bucket_container
            << ",\"splash_container\":" << rl.splash_container
            << ",\"downhill_container\":" << rl.downhill_container
            << ",\"recv_lake_container\":" << rl.recv_lake_container
            << ",\"upper_tower_container\":" << rl.upper_tower_container
            << ",\"lower_pool_container\":" << rl.lower_pool_container
            << ",\"has_bucket_ops\":" << (rl.has_bucket_ops ? "true" : "false")
            << ",\"has_pump_loop\":" << (rl.has_pump_loop ? "true" : "false") << "}}";

        struct CompGroupSummary {
            int32_t component_id = 0;
            int32_t container_count = 0;
            int32_t min_container_idx = 0;
            double max_capacity_hint = 0.0;
            double min_elev_m = std::numeric_limits<double>::infinity();
            double max_elev_m = -std::numeric_limits<double>::infinity();
        };
        std::map<int32_t, CompGroupSummary> comp_map;
        for (size_t i = 0; i < g.containers.size(); ++i) {
            const int32_t cid = world->component_of_container(static_cast<int32_t>(i));
            auto it = comp_map.find(cid);
            if (it == comp_map.end()) {
                CompGroupSummary gs;
                gs.component_id = cid;
                gs.min_container_idx = static_cast<int32_t>(i);
                it = comp_map.emplace(cid, gs).first;
            }
            auto &gs = it->second;
            gs.container_count += 1;
            gs.min_container_idx = std::min(gs.min_container_idx, static_cast<int32_t>(i));
            gs.max_capacity_hint = std::max(gs.max_capacity_hint,
                    world->container_capacity_hint_m3(static_cast<int32_t>(i)));
            const auto &cd = g.containers[i];
            if (!cd.knots.empty()) {
                gs.min_elev_m = std::min(gs.min_elev_m, cd.knots.front().head_m);
                gs.max_elev_m = std::max(gs.max_elev_m, cd.knots.back().head_m);
            }
        }
        std::vector<CompGroupSummary> comp_groups;
        comp_groups.reserve(comp_map.size());
        for (const auto &kv : comp_map) comp_groups.push_back(kv.second);
        std::sort(comp_groups.begin(), comp_groups.end(), [](const CompGroupSummary &a, const CompGroupSummary &b) {
            if (a.container_count != b.container_count) return a.container_count > b.container_count;
            if (std::abs(a.max_capacity_hint - b.max_capacity_hint) > 1e-6) {
                return a.max_capacity_hint > b.max_capacity_hint;
            }
            return a.min_container_idx < b.min_container_idx;
        });

        out << ",\"components\":[";
        for (size_t ci = 0; ci < comp_groups.size(); ++ci) {
            if (ci > 0) out << ',';
            const auto &cg = comp_groups[ci];
            const std::string label = "分组 #" + std::to_string(ci + 1);
            out << "{\"component_id\":" << cg.component_id
                << ",\"label\":"; write_json_str(out, label);
            out << ",\"container_count\":" << cg.container_count
                << ",\"min_elev_m\":"; write_json_num(out, std::isfinite(cg.min_elev_m) ? cg.min_elev_m : 0.0);
            out << ",\"max_elev_m\":"; write_json_num(out, std::isfinite(cg.max_elev_m) ? cg.max_elev_m : 0.0);
            out << '}';
        }
        out << ']';

        out << ",\"elapsed_s\":"; write_json_num(out, live.t_s);
        out << ",\"component_count\":" << world->component_count();
        out << ",\"topology_mutated\":" << (world->is_topology_mutated() ? "true" : "false");
        out << ",\"base_schema_hash\":"; write_json_str(out, std::to_string(world->base_graph_schema_hash()));
        out << ",\"schema_hash\":"; write_json_str(out, std::to_string(graph_schema_hash(g)));

        out << ",\"flux\":{\"surface_in_mm_hr\":"; write_json_num(out, rain0_mm_hr);
        out << ",\"zone1_surface_in_mm_hr\":"; write_json_num(out, rain1_mm_hr);
        out << ",\"surface_loss_mm_day\":"; write_json_num(out, evap_mm_day);
        out << ",\"mode\":"; write_json_str(out, active_flux_mode());
        out << '}';

        double vol_only = 0.0;
        for (double v : live.volumes_m3) vol_only += v;
        double wf_only = 0.0;
        for (double w : live.waterfall_inflight_m3) wf_only += w;

        out << ",\"ledger\":{\"initial_m3\":"; write_json_num(out, init_total_m3);
        out << ",\"stored_m3\":"; write_json_num(out, vol_only + wf_only);
        out << ",\"containers_m3\":"; write_json_num(out, vol_only);
        out << ",\"inflight_m3\":"; write_json_num(out, wf_only);
        out << ",\"rain_in_m3\":"; write_json_num(out, live.total_rain_in_m3);
        out << ",\"external_in_m3\":"; write_json_num(out, live.total_external_in_m3);
        out << ",\"point_in_m3\":"; write_json_num(out, live.total_point_in_m3);
        out << ",\"evap_out_m3\":"; write_json_num(out, live.total_evap_out_m3);
        out << ",\"deep_seep_out_m3\":"; write_json_num(out, live.total_deep_seep_out_m3);
        out << ",\"point_out_m3\":"; write_json_num(out, live.total_point_out_m3);
        out << ",\"island_export_m3\":"; write_json_num(out, live.total_island_export_m3);
        out << ",\"cliff_in_m3\":"; write_json_num(out, live.total_cliff_in_m3);
        out << ",\"waterfall_landed_m3\":"; write_json_num(out, live.total_waterfall_landed_m3);
        out << ",\"mass_residual_m3\":"; write_json_num(out, compute_mass_residual(live, init_total_m3));
        out << ",\"potential_energy_mj\":"; write_json_num(out, world->total_potential_energy_j(live) * 1e-6);
        out << ",\"initial_energy_mj\":"; write_json_num(out, init_energy_mj);
        out << '}';

        // 容器列表
        out << ",\"containers\":[";
        size_t th_cursor = 0;
        for (size_t i = 0; i < g.containers.size(); ++i) {
            if (i > 0) out << ',';
            const auto &cd = g.containers[i];
            const double vol = live.volumes_m3[i];
            const double head = world->head_m(live, static_cast<int32_t>(i));
            const double cap = world->container_capacity_hint_m3(static_cast<int32_t>(i));
            // 选取展示参考容量：若有多折点且末折点远大于常见工作段（>= 3 倍倒数第二折点），同时提供工作段参考占比使液位条层次更清晰
            double display_cap = cap;
            if (cd.knots.size() >= 3) {
                const double prev_v = cd.knots[cd.knots.size() - 2].volume_m3;
                if (prev_v > 0.0 && cap >= prev_v * 2.6) {
                    display_cap = std::max(vol, prev_v * 1.32);
                }
            }
            const double fill = (display_cap > 0.0) ? std::clamp(vol / display_cap, 0.0, 1.0) : 0.0;
            const double bed_m = cd.knots.front().head_m;
            const double top_m = cd.knots.back().head_m;
            const double r_zone = (cd.rain_zone >= 0 && static_cast<size_t>(cd.rain_zone) < ws.rain_rates_ms.size())
                    ? ws.rain_rates_ms[static_cast<size_t>(cd.rain_zone)] : 0.0;
            const double ps_m3s = world->point_source_m3s(live, static_cast<int32_t>(i));
            const bool dormant = (vol <= 1e-9) && (r_zone * cd.rain_area_m2 <= 1e-12) && (ps_m3s <= 1e-12);

            bool has_th = !cd.threshold_events.empty();
            double th_vol = 0.0;
            double th_head = bed_m;
            bool th_act = false;
            std::string th_label;
            if (has_th) {
                th_vol = resolve_threshold_volume(cd, cd.threshold_events[0]);
                th_head = volume_to_head(cd, th_vol);
                th_act = live.threshold_active[th_cursor] != 0;
                th_label = cd.threshold_events[0].label;
            }
            th_cursor += cd.threshold_events.size();

            std::string sink_desc;
            if (live.evap_factors[i] <= 1e-9 && cd.seep_rate_ms <= 1e-15) {
                sink_desc = "封闭零散失";
            } else if (cd.seep_rate_ms > 0.0) {
                if (cd.seep_target >= 0) {
                    sink_desc = "表面散失 + 渗入" + g.containers[static_cast<size_t>(cd.seep_target)].name;
                } else {
                    sink_desc = "表面散失 + 深层渗出";
                }
            } else {
                sink_desc = "表面散失";
            }

            const bool wakes_from_dry = has_th &&
                    (th_vol <= 0.01 * cap) &&
                    (i < preset.init_volumes.size() && preset.init_volumes[i] <= 1e-9);

            out << "{\"idx\":" << i << ",\"name\":"; write_json_str(out, cd.name);
            const int32_t comp_id = world->component_of_container(static_cast<int32_t>(i));
            out << ",\"component_id\":" << comp_id;
            if (i < live_container_geom.size()) {
                const auto &cg = live_container_geom[i];
                if (std::isfinite(cg.x_m) && std::isfinite(cg.z_m)) {
                    out << ",\"x_m\":"; write_json_num(out, cg.x_m);
                    out << ",\"z_m\":"; write_json_num(out, cg.z_m);
                    out << ",\"has_segment\":" << (cg.has_segment ? "true" : "false");
                    out << ",\"x0_m\":"; write_json_num(out, cg.x0_m);
                    out << ",\"z0_m\":"; write_json_num(out, cg.z0_m);
                    out << ",\"x1_m\":"; write_json_num(out, cg.x1_m);
                    out << ",\"z1_m\":"; write_json_num(out, cg.z1_m);
                    out << ",\"width_m\":"; write_json_num(out, cg.width_m);
                }
            }
            out << ",\"wakes_from_dry\":" << (wakes_from_dry ? "true" : "false");
            out << ",\"volume_m3\":"; write_json_num(out, vol);
            out << ",\"capacity_m3\":"; write_json_num(out, cap);
            out << ",\"display_capacity_m3\":"; write_json_num(out, display_cap);
            out << ",\"fill_ratio\":"; write_json_num(out, fill);
            out << ",\"head_m\":"; write_json_num(out, head);
            out << ",\"bed_m\":"; write_json_num(out, bed_m);
            out << ",\"top_head_m\":"; write_json_num(out, top_m);
            out << ",\"rain_area_m2\":"; write_json_num(out, cd.rain_area_m2);
            out << ",\"evap_factor\":"; write_json_num(out, live.evap_factors[i]);
            out << ",\"point_source_m3s\":"; write_json_num(out, ps_m3s);
            out << ",\"rain_zone\":" << cd.rain_zone;
            out << ",\"seep_rate_ms\":"; write_json_num(out, cd.seep_rate_ms);
            out << ",\"seep_target\":" << cd.seep_target;
            out << ",\"sink_desc\":"; write_json_str(out, sink_desc);
            out << ",\"is_movable\":" << ((static_cast<int32_t>(i) == preset.roles.bucket_container) ? "true" : "false");
            out << ",\"retired\":" << (cd.retired ? "true" : "false");
            out << ",\"dormant\":" << (dormant ? "true" : "false");
            out << ",\"has_threshold\":" << (has_th ? "true" : "false");
            out << ",\"threshold_vol_m3\":"; write_json_num(out, th_vol);
            out << ",\"threshold_head_m\":"; write_json_num(out, th_head);
            out << ",\"threshold_active\":" << (th_act ? "true" : "false");
            out << ",\"threshold_label\":"; write_json_str(out, th_label);
            out << ",\"knots\":[";
            for (size_t k = 0; k < cd.knots.size(); ++k) {
                if (k > 0) out << ',';
                out << '[';
                write_json_num(out, cd.knots[k].volume_m3);
                out << ',';
                write_json_num(out, cd.knots[k].head_m);
                out << ',';
                write_json_num(out, cd.knots[k].area_m2);
                out << ']';
            }
            out << ']';
            out << '}';
        }
        out << ']';

        // 接触边界（门）列表
        out << ",\"doors\":[";
        for (size_t e = 0; e < g.doors.size(); ++e) {
            if (e > 0) out << ',';
            const auto &dd = g.doors[e];
            const auto &ds = live.doors[e];
            const double flow = world->door_flow_rate_m3s(live, static_cast<int32_t>(e));
            double min_sill = g.containers[static_cast<size_t>(dd.a)].knots[0].head_m;
            if (dd.two_way && dd.b >= 0) {
                min_sill = std::max(min_sill, g.containers[static_cast<size_t>(dd.b)].knots[0].head_m);
            }
            if (dd.erodible_boundary) min_sill = std::max(min_sill, dd.base_sill_m);
            const std::string stub_mode = !dd.erodible_boundary ? "none" : (ds.erode_rate > 0.0 ? "erodible" : "rigid");

            out << "{\"idx\":" << e << ",\"name\":"; write_json_str(out, dd.name);
            out << ",\"a\":" << dd.a << ",\"b\":" << dd.b;
            out << ",\"component_id\":" << world->component_of_container(dd.a);
            const bool is_bypass = (e < live_door_geom.size()) && live_door_geom[e].is_bypass;
            out << ",\"is_bypass\":" << (is_bypass ? "true" : "false");
            out << ",\"two_way\":" << (dd.two_way ? "true" : "false");
            out << ",\"feeds_waterfall\":" << (dd.feeds_waterfall ? "true" : "false");
            out << ",\"waterfall_delay_s\":"; write_json_num(out, dd.waterfall_delay_s);
            out << ",\"sill_m\":"; write_json_num(out, ds.sill_m);
            out << ",\"init_sill_m\":"; write_json_num(out, ds.init_sill_m);
            out << ",\"default_sill_m\":"; write_json_num(out, dd.sill_m);
            out << ",\"base_sill_m\":"; write_json_num(out, dd.base_sill_m);
            out << ",\"min_sill_m\":"; write_json_num(out, min_sill);
            out << ",\"conductance\":"; write_json_num(out, ds.conductance);
            out << ",\"default_conductance\":"; write_json_num(out, dd.conductance);
            out << ",\"max_conductance\":"; write_json_num(out, dd.max_conductance);
            out << ",\"flow_m3s\":"; write_json_num(out, flow);
            out << ",\"waterfall_inflight_m3\":"; write_json_num(out, live.waterfall_inflight_m3[e]);
            out << ",\"has_stub\":" << (dd.erodible_boundary ? "true" : "false");
            out << ",\"stub_mode\":"; write_json_str(out, stub_mode);
            out << ",\"erode_rate\":"; write_json_num(out, ds.erode_rate);
            out << ",\"pressure_limit_head_m\":"; write_json_num(out, ds.pressure_limit_head_m);
            out << ",\"eroding\":" << (ds.eroding ? "true" : "false");
            out << ",\"breached\":" << (ds.breached ? "true" : "false") << '}';
        }
        out << ']';

        // 水泵回抽端口列表
        out << ",\"pumps\":[";
        for (size_t i = 0; i < g.return_edges.size(); ++i) {
            if (i > 0) out << ',';
            const auto &pl = g.return_edges[i];
            const double q_drive = std::max(0.0, world->door_flow_rate_m3s(live, pl.drive_door));
            const double q_pump = q_drive * pl.return_ratio;
            out << "{\"idx\":" << i << ",\"name\":"; write_json_str(out, pl.name);
            out << ",\"drive_door\":" << pl.drive_door
                << ",\"pump_src\":" << pl.src_container
                << ",\"pump_dst\":" << pl.dst_container
                << ",\"lift_ratio\":"; write_json_num(out, pl.return_ratio);
            out << ",\"drive_flow_m3s\":"; write_json_num(out, q_drive);
            out << ",\"pump_flow_m3s\":"; write_json_num(out, q_pump) << '}';
        }
        out << ']';

        // 水文事件流
        out << ",\"events\":[";
        const size_t ev_start = live.events.size() > 200 ? live.events.size() - 200 : 0;
        for (size_t i = ev_start; i < live.events.size(); ++i) {
            if (i > ev_start) out << ',';
            const auto &ev = live.events[i];
            const char *target_type = "action";
            if (ev.kind == EventKind::ThresholdUp || ev.kind == EventKind::ThresholdDown) target_type = "container";
            else if (ev.kind != EventKind::ActionApplied) target_type = "door";
            out << "{\"idx\":" << i << ",\"t_s\":"; write_json_num(out, ev.t_s);
            out << ",\"kind\":"; write_json_str(out, pure_water_event_kind(ev.kind));
            out << ",\"target_type\":"; write_json_str(out, target_type);
            out << ",\"target_idx\":" << ev.subject_id;
            out << ",\"value\":"; write_json_num(out, ev.value);
            out << ",\"title\":"; write_json_str(out, describe_event_cn(g, ev)) << '}';
        }
        out << ']';

        out << ",\"trace\":[";
        for (size_t i = 0; i < trace.size(); ++i) {
            if (i > 0) out << ',';
            const auto &ts = trace[i];
            out << "{\"t_s\":"; write_json_num(out, ts.t_s);
            out << ",\"v\":[";
            for (size_t k = 0; k < ts.volumes.size(); ++k) {
                if (k > 0) out << ',';
                write_json_num(out, ts.volumes[k]);
            }
            out << "],\"q\":[";
            for (size_t k = 0; k < ts.flows.size(); ++k) {
                if (k > 0) out << ',';
                write_json_num(out, ts.flows[k]);
            }
            out << "]}";
        }
        out << ']';

        out << ",\"compare\":";
        if (latest_compare.has_value()) {
            write_compare_json(out, *latest_compare);
        } else {
            out << "null";
        }
        out << ",\"map_ms\":"; write_json_num(out, elapsed_ms(start)) << '}';
    }

    void handle_command(const JsonVal &cmd, std::ostream &out) {
        const auto start = Clock::now();
        const std::string op = cmd.get_str("op");
        if (op == "scene" || op == "map") {
            write_scene_json(out);
            return;
        }

        if (op == "open" || op == "reset") {
            reset();
        } else if (op == "advance") {
            advance_by(cmd.get_num("dt"), false);
        } else if (op == "step") {
            advance_by(cmd.get_num("dt", 1.0), true);
        } else if (op == "set_door_sill") {
            set_door_sill(cmd.get_int("door_idx"), cmd.get_num("sill_m"));
        } else if (op == "set_door_conductance") {
            set_door_conductance(cmd.get_int("door_idx"), cmd.get_num("conductance"));
        } else if (op == "set_boundary_stub") {
            set_boundary_stub(cmd.get_int("door_idx"), cmd.get_str("mode"));
        } else if (op == "flux_override" || op == "weather_override") {
            apply_flux_override(cmd.get_str("preset"));
        } else if (op == "set_point_source") {
            set_point_source(cmd.get_int("container_idx"), cmd.get_num("rate_m3s"));
        } else if (op == "reshape_container") {
            reshape_container(cmd.get_int("container_idx"), cmd.get_str("mode"), cmd.get_num("amount"));
        } else if (op == "split_container") {
            split_container(cmd.get_int("container_idx"), cmd.get_num("split_ratio", 0.5),
                    cmd.get_num("sill_offset_m", 0.5), cmd.get_num("conductance", 8.0));
        } else if (op == "add_adjacent_container") {
            std::optional<double> sec_sill;
            if (const auto *sv = cmd.find("second_sill_m"); sv && sv->type == JsonVal::Number) {
                sec_sill = sv->num;
            }
            add_adjacent_container(
                    cmd.get_int("anchor_idx"),
                    cmd.get_num("sill_m"),
                    cmd.get_num("bed_offset_m", -0.5),
                    cmd.get_num("capacity_m3", 20000.0),
                    cmd.get_num("seep_rate_ms", 0.0),
                    cmd.get_num("conductance", 12.0),
                    cmd.get_bool("two_way", true),
                    cmd.get_int("second_target_idx", -2),
                    sec_sill,
                    cmd.get_num("second_conductance", 12.0),
                    cmd.get_bool("second_two_way", true),
                    cmd.get_num("rain_area_shift_m2", 0.0));
        } else if (op == "add_door") {
            const int32_t b_idx = cmd.get_int("b_idx");
            add_door(cmd.get_int("a_idx"), b_idx, cmd.get_num("sill_m"),
                    cmd.get_num("conductance", 10.0), cmd.get_bool("two_way", b_idx >= 0));
        } else if (op == "merge_containers") {
            merge_containers(cmd.get_int("keep_idx"), cmd.get_int("from_idx"));
        } else if (op == "retire_container") {
            retire_container(cmd.get_int("container_idx"), cmd.get_int("drain_target_idx", -1));
        } else if (op == "bucket_op") {
            apply_bucket_op(cmd.get_str("bucket_op"));
        } else if (op == "inject_container") {
            inject_container(cmd.get_int("container_idx"), cmd.get_num("volume_m3"));
        } else if (op == "compare_tracks") {
            run_compare(cmd.get_str("horizon", "auto"));
        } else if (op == "save") {
            save(cmd.get_int("seq"));
        } else if (op == "restore") {
            restore(cmd.get_int("seq"));
        } else {
            throw std::invalid_argument("未知操作命令: " + op);
        }

        const auto observed = Clock::now();
        out << "{\"preset\":"; write_json_str(out, preset.id);
        out << ",\"fine\":false";
        out << ",\"a\":"; write_state_metrics(out, live);
        if (op == "compare_tracks" && latest_compare.has_value()) {
            const auto &rep = *latest_compare;
            out << ",\"b\":"; write_state_metrics(out, rep.unfolded_end);
            out << ",\"consistent\":" << (rep.consistent ? "true" : "false");
            out << ",\"differences\":[";
            for (size_t i = 0; i < rep.reasons.size(); ++i) {
                if (i > 0) out << ',';
                write_json_str(out, rep.reasons[i]);
            }
            out << "],\"compare_summary\":{\"target_s\":"; write_json_num(out, rep.target_s);
            out << ",\"unfolded_ms\":"; write_json_num(out, rep.unfolded_ms);
            out << ",\"folded_ms\":"; write_json_num(out, rep.folded_ms);
            out << ",\"speedup\":"; write_json_num(out, rep.speedup);
            out << ",\"max_vol_abs_ml\":"; write_json_num(out, rep.max_vol_abs_m3 * 1.0e6);
            out << ",\"max_sill_diff_m\":"; write_json_num(out, rep.max_sill_diff_m);
            out << ",\"max_event_dt_s\":"; write_json_num(out, rep.max_event_dt_s);
            out << ",\"events_count\":" << rep.events_folded_count << '}';
        }
        out << ",\"action_ms\":"; write_json_num(out, std::chrono::duration<double, std::milli>(observed - start).count());
        out << ",\"observe_ms\":"; write_json_num(out, elapsed_ms(observed)) << '}';
    }
};

} // namespace

int main(int argc, char **argv) try {
    std::string preset_id;
    std::string island_dir;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--preset" && i + 1 < argc) {
            preset_id = argv[++i];
        } else if (arg == "--island-dir" && i + 1 < argc) {
            island_dir = argv[++i];
        } else {
            throw std::invalid_argument("参数错误，用法: zhouzhu_container_water_lab_worker --preset <preset_id> [--island-dir <path>]");
        }
    }
    require(!preset_id.empty(),
            "参数错误，用法: zhouzhu_container_water_lab_worker --preset <preset_id> [--island-dir <path>]");
    ContainerExperiment exp(make_preset(preset_id, island_dir));

    // 启动首帧自动输出 open 结果
    {
        std::ostringstream out;
        out << std::setprecision(17);
        JsonVal open_cmd;
        open_cmd.type = JsonVal::Object;
        JsonVal opv; opv.type = JsonVal::String; opv.str = "open";
        open_cmd.obj["op"] = std::move(opv);
        exp.handle_command(open_cmd, out);
        std::cout << out.str() << std::endl;
    }

    std::string line;
    while (std::getline(std::cin, line)) {
        if (line.empty()) continue;
        std::ostringstream out;
        out << std::setprecision(17);
        try {
            const JsonVal cmd = parse_json(line);
            require(cmd.type == JsonVal::Object, "请求顶层须为 JSON 对象");
            exp.handle_command(cmd, out);
        } catch (const std::exception &ex) {
            out.str("");
            out.clear();
            out << "{\"ok\":false,\"error\":";
            write_json_str(out, ex.what());
            out << '}';
        }
        std::cout << out.str() << std::endl;
    }
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << std::endl;
    return 1;
}
