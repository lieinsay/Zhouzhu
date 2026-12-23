#pragma once

#include "services/planet_climate/planet_slice.h"
#include "skyisle/island/landforms.hpp"

namespace zhouzhu::services::terrain {

using skyisle::Config;
using skyisle::NaN;
using skyisle::island::LI_GABBRO;
using skyisle::island::LI_LIME;
using skyisle::island::LI_MARL;
using skyisle::island::LI_PUMICE;
using skyisle::island::LI_SERP;
using skyisle::island::compute_lith;
using NodeTerrainInputs = skyisle::island::NodeInputs;
using TerrainPlanetView = skyisle::island::PlanetView;
using TerrainGroup = skyisle::island::Group;

} // namespace zhouzhu::services::terrain
