#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "services/gen_base/config.h"
#include "services/gen_base/json.h"
#include "services/gen_base/rng.h"
#include "services/planet_climate/planet_slice.h"

namespace zhouzhu::services::climate {

using zhouzhu::gen_base::Json;

struct SeasonRec {
    int index = 0;
    std::string name;
    int d0 = 0, d1 = 0;
    double mid_day = 0.0;
    std::vector<int> months;
    double temp_c = 0.0, temp_sea_c = 0.0, precip_rel = 0.0, precip_mm = 0.0, precip_rate = 0.0, storm = 0.0, window = 0.0;
    double wu = 0.0, wv = 0.0, speed = 0.0, from_deg = 0.0, band_shift = 0.0, lat_sampled = 0.0;
};

struct LocalClimate {
    Calendar cal;
    std::string stype;
    std::string type_code;
    std::vector<std::string> names;
    double score_temp = 0.0, score_rain = 0.0, score_storm = 0.0;
    double a_temp = 0.0, a_temp_sea = 0.0, a_precip_rel = 0.0, a_precip_mm = 0.0, a_storm = 0.0, a_window = 0.0, a_range = 0.0, a_range_sea = 0.0,
           a_winter = 0.0, a_summer = 0.0, a_ref_h = 0.0;
    double cont_sea = 0.0, cont_isl = 0.0, tau_sea = 0.0, tau_isl = 0.0, A_sea = 0.0, A_isl = 0.0, lag_sea_days = 0.0, lag_isl_days = 0.0, k_shift = 0.0,
           band_amp = 0.0;
    std::vector<SeasonRec> seasons;
    double m_precip = 0.0, m_storm = 0.0, m_window = 0.0, m_temp = 0.0;
    double season_range_1 = 0.0;
};

struct Daily {
    std::vector<int32_t> day, season;
    std::vector<double> temp_c, precip_rel, precip_mm, storm, window, wind_u, wind_v;
};

struct SeasonParams {
    double f_wet = 0.0, f_rain_days = 0.0, p_ww = 0.0, p_dw = 0.0, mean_wet_mm = 0.0, storm_frac = 0.0, p_calm = 0.0, wind_u = 0.0, wind_v = 0.0, speed = 0.0;
};

struct WeatherYear {
    std::vector<int32_t> day, season, month, day_of_month, storm_event;
    std::vector<int8_t> type;
    std::vector<double> precip_mm, temp_c, wind_from_deg, wind_ms, temp_rim_c;
    std::vector<uint8_t> sailable, wet, snow;
};

// 带前一年天气记忆（antecedent）的逐日天气年历（纯气候记忆，不重复计入当年降水）
struct WeatherYearWithAntecedent {
    int32_t year = 0;
    WeatherYear current;
    std::vector<double> antecedent_rain_mm;
    std::vector<double> antecedent_temp_c;
};

struct SeasonThermal {
    std::vector<double> t_ref, day_hr;
    double days_per_season = 84.0;
    int months_per_season = 3;
};

Rng weather_rng(const NodeClimateInputs &inp, int32_t year);
LocalClimate build_climate(const NodeClimateInputs &inp, const PlanetClimateSlice &pv, const Config &c);
SeasonThermal season_thermal(const NodeClimateInputs &inp, const PlanetClimateSlice &pv);
Daily daily_curves(const LocalClimate &clim, const NodeClimateInputs &inp);
std::vector<SeasonParams> season_params(const LocalClimate &clim, const Config &c);
WeatherYear simulate_year(Rng &rng, const LocalClimate &clim, const Daily &daily, const std::vector<SeasonParams> &params, double surface_m,
                          const Config &c, double rim_m, double lapse_c_per_km);
WeatherYearWithAntecedent simulate_year_with_antecedent(const NodeClimateInputs &inp, const LocalClimate &clim, const Daily &daily,
                                                        const std::vector<SeasonParams> &params, const Config &c,
                                                        double rim_m, int32_t year);
void multi_year(const NodeClimateInputs &inp, const LocalClimate &clim, const Daily &daily, const std::vector<SeasonParams> &params, double rim_m,
                const Config &c, int years, std::vector<double> &P, std::vector<double> &F);
Json climate_json(const LocalClimate &clim);

} // namespace zhouzhu::services::climate
