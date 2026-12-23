#pragma once

#include "skyisle/planet/view.hpp"

namespace zhouzhu::services::climate {

using skyisle::Config;
using skyisle::planet::World;
using skyisle::planet::Vertical;
using skyisle::planet::run;
using skyisle::planet::precip_mm;
using NodeClimateInputs = skyisle::island::NodeInputs;

// 保留服务导出的日长，行星切片和节点舍入由生成器统一计算。
struct PlanetClimateSlice : skyisle::island::PlanetView {
    double day_seconds = 86400.;
};

inline PlanetClimateSlice make_planet_slice(const skyisle::planet::Planet &planet,
        const skyisle::planet::Islands &islands, const skyisle::planet::Climate &climate, const Config &config) {
    return {skyisle::planet::planet_view(planet, islands, climate, config),
            (planet.cal.present ? planet.cal.solar_day_hr : 24.) * 3600.};
}

inline NodeClimateInputs make_node_climate_inputs(const skyisle::planet::Islands &islands,
        const skyisle::planet::Climate &climate, int64_t node, uint64_t seed, const Config &config) {
    return skyisle::planet::node_inputs(islands, climate, node, seed, config);
}

} // namespace zhouzhu::services::climate
