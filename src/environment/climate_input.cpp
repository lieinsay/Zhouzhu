#include "weather.h"

#include <algorithm>
#include <cstdlib>
#include <sstream>

namespace {
constexpr int KIND_COUNT = int(WeatherKind::COUNT);
//                                                    云量  雨区   至少mm 风至少 风暴 云海 雪
const WeatherKindDef KINDS[KIND_COUNT] = {
    { WeatherKind::CLEAR, "clear", "晴", 0.12, 0.0, 0.0, 0.0, 0.0, 0.0, false },
    { WeatherKind::CLOUDY, "cloudy", "多云", 0.62, 0.0, 0.0, 0.0, 0.0, 0.0, false },
    { WeatherKind::RAIN, "rain", "小雨", 0.85, 0.45, 3.0, 0.0, 0.0, 0.0, false },
    { WeatherKind::HEAVY_RAIN, "heavy_rain", "大雨", 0.95, 0.72, 15.0, 3.0, 0.0, 0.0, false },
    { WeatherKind::SEA_FOG, "sea_fog", "云海漫顶", 0.55, 0.2, 1.0, 0.0, 0.0, 1.0, false },
    { WeatherKind::STORM, "storm", "风暴", 1.0, 0.9, 30.0, 14.0, 1.0, 0.0, false },
    { WeatherKind::SNOW, "snow", "小雪", 0.85, 0.5, 3.0, 0.0, 0.0, 0.0, true },
    { WeatherKind::HEAVY_SNOW, "heavy_snow", "大雪", 0.95, 0.75, 12.0, 3.0, 0.0, 0.0, true },
    { WeatherKind::BLIZZARD, "blizzard", "暴风雪", 1.0, 0.9, 25.0, 14.0, 1.0, 0.0, true },
};

std::vector<std::string> split(const std::string &p_text, char p_sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : p_text) {
        if (c == p_sep) {
            out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    out.push_back(cur);
    return out;
}

} // namespace

// ---------------------------------------------------------------- 天气类型

namespace weather_kinds {

const WeatherKindDef &at(WeatherKind p_kind) {
    return KINDS[std::clamp(int(p_kind), 0, KIND_COUNT - 1)];
}

const WeatherKindDef *by_id(const std::string &p_id) {
    for (const WeatherKindDef &k : KINDS) {
        if (p_id == k.id) {
            return &k;
        }
    }
    return nullptr;
}

const WeatherKindDef *by_name(const std::string &p_name) {
    for (const WeatherKindDef &k : KINDS) {
        if (p_name == k.name) {
            return &k;
        }
    }
    return nullptr;
}

} // namespace weather_kinds

// ---------------------------------------------------------------- 解析

bool parse_climate(const std::string &p_text, Climate &r_climate, std::string &r_error) {
    Climate c;
    std::istringstream in(p_text);
    std::string line;
    int line_no = 0;
    double year_days = 0.0;
    while (std::getline(in, line)) {
        line_no++;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        if (line[0] == '#') {
            std::istringstream words(line.substr(1));
            std::vector<std::string> tokens;
            std::string w;
            while (words >> w) {
                tokens.push_back(w);
            }
            for (size_t k = 0; k + 1 < tokens.size(); k++) {
                const std::string &key = tokens[k];
                const std::string &val = tokens[k + 1];
                const double v = std::atof(val.c_str());
                if (key == "year_days") {
                    year_days = v;
                } else if (key == "precip_mm") {
                    c.precip_mm = v;
                } else if (key == "seasons") {
                    c.calendar.seasons = std::max(1, int(v));
                } else if (key == "months_per_season") {
                    c.calendar.months_per_season = std::max(1, int(v));
                } else if (key == "days_per_month") {
                    c.calendar.days_per_month = std::max(1, int(v));
                    c.calendar.synodic_days = double(c.calendar.days_per_month);
                } else if (key == "solstice_n") {
                    c.calendar.solstice_n = v;
                } else if (key == "lat") {
                    c.calendar.latitude_deg = v;
                } else if (key == "lon") {
                    c.calendar.longitude_deg = v;
                } else if (key == "tilt") {
                    c.calendar.tilt_deg = v;
                } else if (key == "ref_m") {
                    c.ref_m = v;
                } else if (key == "lapse") {
                    c.lapse = v;
                } else if (key == "rim_m") {
                    c.rim_m = v;
                } else if (key == "fog_rise_m") {
                    c.fog_rise_m = v;
                } else if (key == "snow_temp") {
                    c.snow_temp = v;
                } else if (key == "season_names") {
                    c.season_names = split(val, ',');
                }
            }
            continue;
        }
        std::vector<std::string> cols = split(line, '\t');
        if (cols.size() < 3) {
            std::istringstream row(line);
            cols.clear();
            std::string w;
            while (row >> w) {
                cols.push_back(w);
            }
        }
        if (cols.size() < 3 || std::atoi(cols[0].c_str()) != int(c.days.size())) {
            r_error = "weather.tsv 第 " + std::to_string(line_no) + " 行读不了（应为 day<TAB>precip_mm<TAB>temp_c<TAB>type…，日序从 0 连续）";
            return false;
        }
        ClimateDay d;
        d.precip_mm = std::max(0.0, std::atof(cols[1].c_str()));
        d.temp_c = std::atof(cols[2].c_str());
        if (cols.size() > 3) {
            const WeatherKindDef *k = weather_kinds::by_name(cols[3]);
            if (!k) {
                k = weather_kinds::by_id(cols[3]);
            }
            if (!k) {
                r_error = "weather.tsv 第 " + std::to_string(line_no) + " 行的天气「" + cols[3] + "」不认识";
                return false;
            }
            d.kind = k->kind;
        } else {
            d.kind = d.precip_mm > 0.0 ? WeatherKind::RAIN : WeatherKind::CLEAR;
        }
        if (cols.size() > 5) {
            d.wind_from_deg = std::atof(cols[4].c_str());
            d.wind_ms = std::max(0.0, std::atof(cols[5].c_str()));
        }
        if (cols.size() > 6) {
            d.sailable = std::atoi(cols[6].c_str()) != 0;
        }
        if (cols.size() > 7) {
            d.storm = std::atoi(cols[7].c_str());
        }
        c.days.push_back(d);
    }
    if (c.days.empty()) {
        r_error = "weather.tsv 里没有一天";
        return false;
    }
    if (year_days > 0.0 && int(year_days) != int(c.days.size())) {
        r_error = "weather.tsv 的 year_days 与行数对不上";
        return false;
    }
    c.calendar.year_days = int(c.days.size());
    if (c.precip_mm <= 0.0) {
        for (const ClimateDay &d : c.days) {
            c.precip_mm += d.precip_mm;
        }
    }
    r_climate = c;
    return true;
}
