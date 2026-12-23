#pragma once

#include "services/planet_climate/planet_slice.h"
#include "skyisle/island/climate.hpp"

namespace zhouzhu::services::climate {

using LocalClimate = skyisle::island::Climate;
using skyisle::island::Daily;
using skyisle::island::SeasonParams;
using skyisle::island::WeatherYear;

// 带前一年天气记忆（antecedent）的逐日天气年历（纯气候记忆，不重复计入当年降水）
struct WeatherYearWithAntecedent {
    int32_t year = 0;
    WeatherYear current;
    std::vector<double> antecedent_rain_mm;
    std::vector<double> antecedent_temp_c;
};

} // namespace zhouzhu::services::climate
