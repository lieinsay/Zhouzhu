#include "opening.h"

#include <cmath>
#include <stdexcept>

namespace zhouzhu::liquid_water {

std::optional<Opening> try_open_island(const island_data::PackageIdentity &expected,
        std::string_view config, std::string_view zib, std::string_view weather, std::string_view hydro,
        const std::optional<CalendarRules> &calendar, std::string &error) try {
    auto package = island_data::read_island_package(expected, config, zib, weather, hydro);
    const auto &id = package.hydro->identity();
    const double day = id.start_day + id.start_seconds / package.hydro->day_seconds;
    auto snapshot = solve_island_body_snapshot(package.body, package.weather, day);
    auto terrain = swe::MacroTerrain::island(snapshot, package.hydro, package.terrain_version, calendar);
    swe::WaterIdentity identity{id.seed, id.node, id.island, terrain.bed->terrain_version(),
                                package.hydro_version, day};
    error.clear();
    return Opening{std::move(terrain), identity};
} catch (const std::exception &e) {
    error = e.what();
    return std::nullopt;
}

std::unique_ptr<swe::TiledMacroWater> Opening::start(JobPool &pool, size_t budget_bytes,
        double center_x, double center_z, double lookahead_s) const {
    if (!terrain.bed || terrain.bed->terrain_version() != identity.terrain_version)
        throw std::invalid_argument("开局床面版本不匹配");
    if (!std::isfinite(center_x) || !std::isfinite(center_z))
        throw std::invalid_argument("无效水窗中心");
    auto water = std::make_unique<swe::TiledMacroWater>(terrain, pool, budget_bytes, lookahead_s);
    const auto origin = [](double x) { return std::round(x / 32.) * 32. - 256.; };
    water->activate(origin(center_x), origin(center_z));
    if (terrain.opening) {
        swe::WaterfallFlow natural;
        natural.add_island(*terrain.opening);
        water->prime_falls(natural);
    }
    return water;
}

} // namespace zhouzhu::liquid_water
