#include "services/planet_climate/config_tsv.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace zhouzhu::services::climate {

namespace {

std::vector<std::string> split_char(const std::string &s, char sep) {
    std::vector<std::string> out;
    size_t a = 0;
    for (;;) {
        const size_t b = s.find(sep, a);
        if (b == std::string::npos) {
            out.push_back(s.substr(a));
            return out;
        }
        out.push_back(s.substr(a, b - a));
        a = b + 1;
    }
}

std::string unescape_field(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (size_t k = 0; k < s.size(); ++k) {
        if (s[k] == '\\' && k + 1 < s.size()) {
            const char c = s[++k];
            out.push_back(c == 't' ? '\t' : (c == 'n' ? '\n' : (c == 'r' ? '\r' : c)));
        } else {
            out.push_back(s[k]);
        }
    }
    return out;
}

bool parse_double(const std::string &s, double &r_v) {
    if (s.empty()) {
        return false;
    }
    char *end = nullptr;
    r_v = std::strtod(s.c_str(), &end);
    return end != nullptr && *end == '\0';
}

} // namespace

bool parse_climate_config_tsv(const std::string &raw_text, ClimateConfigBundle &r_out, std::string &r_error) {
    r_error.clear();
    std::string text;
    text.reserve(raw_text.size());
    for (size_t k = 0; k < raw_text.size(); ++k) {
        if (raw_text[k] == '\r' && k + 1 < raw_text.size() && raw_text[k + 1] == '\n') {
            continue;
        }
        text.push_back(raw_text[k]);
    }

    ClimateConfigBundle cfg;
    cfg.text = text;
    int line_no = 0;
    size_t a = 0;
    while (a < text.size()) {
        size_t b = text.find('\n', a);
        if (b == std::string::npos) {
            b = text.size();
        }
        std::string line = text.substr(a, b - a);
        a = b + 1;
        ++line_no;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const std::vector<std::string> f = split_char(line, '\t');
        if (f.size() != 4) {
            r_error = "config.tsv 第 " + std::to_string(line_no) + " 行不是 4 列";
            return false;
        }
        gen_base::Config *tbl = (f[0] == "planet") ? &cfg.planet
                : (f[0] == "island") ? &cfg.island
                : (f[0] == "engine") ? &cfg.engine
                : nullptr;
        if (tbl == nullptr) {
            r_error = "config.tsv 第 " + std::to_string(line_no) + " 行：未知表 " + f[0];
            return false;
        }
        const std::string key = unescape_field(f[2]);
        if (f[1] == "num") {
            double v = 0.0;
            if (!parse_double(f[3], v)) {
                r_error = "config.tsv 第 " + std::to_string(line_no) + " 行：数值解析失败";
                return false;
            }
            tbl->num[key] = v;
        } else if (f[1] == "vec") {
            std::vector<double> vs;
            if (!f[3].empty()) {
                for (const std::string &x : split_char(f[3], ',')) {
                    double v = 0.0;
                    if (!parse_double(x, v)) {
                        r_error = "config.tsv 第 " + std::to_string(line_no) + " 行：向量元素解析失败";
                        return false;
                    }
                    vs.push_back(v);
                }
            }
            tbl->vec[key] = std::move(vs);
        } else if (f[1] == "str") {
            tbl->str[key] = unescape_field(f[3]);
        } else {
            r_error = "config.tsv 第 " + std::to_string(line_no) + " 行：未知类型 " + f[1];
            return false;
        }
    }
    if (cfg.planet.num.empty() || cfg.island.num.empty()) {
        r_error = "config.tsv 缺少 planet 或 island 配置表";
        return false;
    }
    r_out = std::move(cfg);
    return true;
}

bool load_climate_config_tsv_file(const std::string &file_path, ClimateConfigBundle &r_out, std::string &r_error) {
    r_error.clear();
    std::ifstream ifs(std::filesystem::u8path(file_path), std::ios::binary);
    if (!ifs) {
        r_error = "无法打开 config.tsv 文件: " + file_path;
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return parse_climate_config_tsv(oss.str(), r_out, r_error);
}

} // namespace zhouzhu::services::climate
