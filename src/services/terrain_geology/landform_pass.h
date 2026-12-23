#pragma once

#include "services/terrain_geology/terrain.h"
#include "services/terrain_geology/types.h"

namespace zhouzhu::services::terrain {

struct LandformEnv {
    double t_sea = 0.0, lapse = 6.0, P_mm = 0.0, t_warm = 0.0, h_ref = 0.0;
    double ela = INF;
    double pole_y = 1.0;
};

LandformEnv landform_env(const NodeTerrainInputs &inp, const TerrainPlanetView &pv, const Config &c);
CoastCollapse landform_pass(Rng &rng, const LandformEnv &e, const Config &c, double area_km2, double res_km,
                            Shape &s, Sculpt &sc, const CoastCollapse *native_coast = nullptr);
void compute_lith(TerrainGroup &g);
Json landform_json(const TerrainGroup &g, const LandformRec &r, int id);

} // namespace zhouzhu::services::terrain
