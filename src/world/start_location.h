#pragma once

#include "generation/gen_core.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace world_start {

// 仅用于无版本游戏包，保留原有开局偏好和打分顺序。自然世界操作台不参与选址。
inline int64_t choose(const gen_core::PlanetState &p_planet, std::string &r_reason) {
    if (p_planet.world.planet.natural) throw std::invalid_argument("旧游戏选址不接受自然世界 v2");
    const skyisle::planet::Islands &I = p_planet.world.islands;
    const skyisle::planet::Climate &C = p_planet.world.climate;
    int64_t best = 0;
    double best_score = -1.0;
    for (size_t k = 0; k < I.n(); k++) {
        if (I.cls[k] != 1) {
            continue;
        }
        const double arable_eff = !C.i_arable_frac_eff.empty() ? C.i_arable_frac_eff[k] : I.arable_frac[k];
        const double temp_c = !C.i_temp.empty() ? C.i_temp[k] : 15.0;
        const double temp_fit = std::max(0.1, 1.0 - std::abs(temp_c - 15.0) / 22.0);
        const double river_bonus = (!C.i_has_river.empty() && C.i_has_river[k]) ? 1.25 : 0.75;
        const double score = I.area[k] * std::max(0.02, arable_eff) * temp_fit * river_bonus;
        if (score > best_score) {
            best_score = score;
            best = int64_t(k);
        }
    }
    r_reason = "自然温润宜居中疏岛群";
    return best;
}

} // namespace world_start
