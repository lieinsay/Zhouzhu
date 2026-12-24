#pragma once

#include "island_body_view.h"

// 天然开局索引和地形侧静态水网格共享的几何查询。
namespace island_water_detail {
struct Box {
    double x0, z0, x1, z1;
};

struct WaterVertex {
    double x = 0, z = 0, bed = 0, depth = -25, stage = 0;
    bool valid = false;
    int lake = -1;
    IslandBodyCurrent current;
    int island=-1;
    double station=0.;
    double gx = 0., gz = 0., blend = 1.;
};

double reach_overbank_extra(const IslandBodySnapshot &s,size_t r,size_t i);
double reach_water_radius(const IslandBodySnapshot &s,size_t r,size_t i);
bool reach_box(const IslandBodySnapshot &s, size_t r, size_t i, Box &out);
bool active_lake(const IslandBodySnapshot &s, size_t i);
Box lake_box(const IslandBodySnapshot &s,size_t i);
IslandBodyCurrent sample_current(const IslandBodySnapshot &s,const skyisle::island::ContinuousSurfaceSample &sf,
        const IslandBodyWaterReading &water,WaterVertex *vertex);
} // namespace island_water_detail
