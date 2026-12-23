#pragma once

#include "services/terrain_geology/types.h"
#include "skyisle/island/resources.hpp"

namespace zhouzhu::services::ecology {

using skyisle::Config;
using skyisle::Grid;
using skyisle::GridD;
using skyisle::GridI;
using skyisle::Mask;
using skyisle::clip;
using skyisle::island::Deposit;
using skyisle::island::Resources;
using skyisle::island::res_key;
using skyisle::island::grade_key;
using skyisle::island::FK_ORE;
using skyisle::island::FK_SULFUR;
using skyisle::island::FK_PLACER;
using skyisle::island::FK_CLAY;
using skyisle::island::FK_GRAVEL;
using skyisle::island::FK_STONE;
using skyisle::island::FK_SALT;
using RiverMouthRef = skyisle::island::RiverRec;

// 干净的只读自然水情与地表输入结构体（彻底解耦旧聚落、市场与水利死代码）
struct NaturalHydroInput {
    bool has_hydro = false;
    double year_s = 336.0 * 24.0 * 3600.0;
    GridD slope;                  // 坡度（度）
    GridD acc_km2;                // 汇流面积（km²）
    GridD cut_m;                  // 下切深（m）
    Grid<uint8_t> river;          // 河道掩膜
    Grid<uint8_t> stream;         // 溪涧掩膜
    Grid<uint8_t> lake;           // 湖泊掩膜
    Grid<uint8_t> floodplain;     // 漫滩掩膜
    Grid<uint8_t> landcover;      // 自然地表覆被码（0..11）
    Grid<uint8_t> arable;         // 可选：与旧基线逐格对拍时的避让掩膜（纯自然模式为空/全 0）
    GridD recharge_acc;           // 地下水累计补给（mm·km²）
    GridD route_h;                // 流向高程
    GridI recv_i, recv_j;         // D8 接收格
    std::vector<RiverMouthRef> rivers;
};

struct ResourceState {
    bool has_resources = false;
    Grid<uint8_t> zone;
    GridI patch_id;
    std::array<GridI, 7> occ_lab;
    std::array<Grid<uint8_t>, 7> res_field;
    Grid<uint8_t> resource;
    Resources res;
    double sec_resources = 0.0;
};

void build_resources(terrain::TerrainGroup &tg, NaturalHydroInput &hydro, ResourceState &state, const Config &c);

} // namespace zhouzhu::services::ecology
