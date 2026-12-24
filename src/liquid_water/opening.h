#pragma once

#include "island_data/island_package.h"
#include "support/job_pool.h"
#include "terrain/dynamic_water_runtime.h"
#include "terrain/island_body_view.h"

namespace zhouzhu::liquid_water {

// 可重复建立互相独立的求解域。天然开局只读，动态库存只属于各自的 TiledMacroWater。
struct Opening {
    swe::MacroTerrain terrain;
    swe::WaterIdentity identity;

    // pool 由调用者启动，寿命须覆盖返回的求解域。仅用于新开局，读档走 import_state。
    std::unique_ptr<swe::TiledMacroWater> start(JobPool &pool, size_t budget_bytes,
            double center_x, double center_z, double lookahead_s = 30.) const;
};

// 沿用 P1 的外部身份与四份原始字节。传入群级历法，或显式传 nullopt 做无历法试算。
// 成功后不再借用输入字节。失败不交付部分结果，也不切换到合成床。
std::optional<Opening> try_open_island(const island_data::PackageIdentity &expected,
        std::string_view config, std::string_view zib, std::string_view weather, std::string_view hydro,
        const std::optional<CalendarRules> &calendar, std::string &error);

} // namespace zhouzhu::liquid_water
