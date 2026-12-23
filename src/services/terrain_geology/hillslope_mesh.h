// 供坡面蠕移（hillslope_creep）与崩积暴雨滑动（colluvial_storm）使用的轻量纯岩土三角网格契约（零水动力求解耦合）。
#pragma once

#include <cstdint>
#include <vector>

#include "services/terrain_geology/types.h"

namespace zhouzhu::services::terrain {

struct HillslopeNode {
    double x = 0.0, z = 0.0, rock = 0.0, soil = 0.0, top = 0.0, floor = 0.0, area = 0.0;
    double runoff_mm = 0.0, rain_mm = 0.0, pet_mm = 0.0, bfi = 0.0;
    int source_cell = -1;
    bool boundary = false;
};

struct HillslopeEdge {
    int a = 0, b = 0;
    double length = 0.0, width = 0.0;
};

struct HillslopeMesh {
    int island = 0, refinement = 1;
    double source_res = 100.0, porosity = 0.3;
    StratRec strat;
    bool hydraulic = false;
    std::vector<HillslopeNode> nodes;
    std::vector<HillslopeEdge> edges;
    std::vector<int> offsets, adjacent, edge_index;
};

struct HillslopeRoute {
    std::vector<int> receiver, order;
    std::vector<double> filled, length, water;
};

struct HillslopeSolidLedger {
    int creep_substeps = 0;
    double creep_solid_transfer_m3 = 0.0;
    std::vector<double> direct_alluvium_m;
    double labeled_solid_removed_m3 = 0.0;
    void remove_alluvium(int k, double thickness, double solid_area);
};

struct HillslopeWaterForcing {
    std::vector<double> rain_mm, temp_c;
    double climate_rain_mm = 0.0, reference_height_m = 0.0, lapse_c_km = 0.0, day_seconds = 86400.0;
};

HillslopeRoute hillslope_routes(const HillslopeMesh &m, const std::vector<double> &z);
std::vector<double> hillslope_escape_levels(const HillslopeMesh &m, const std::vector<double> &ground, int stop_at = -1);

void transport_hillslope_soil(HillslopeMesh &mesh, const Config &config, double years, HillslopeSolidLedger &ledger);

} // namespace zhouzhu::services::terrain
