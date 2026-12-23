#pragma once

#include "services/ecology_resources/resources.h"
#include "services/terrain_geology/types.h"

namespace zhouzhu::services::ecology {

void detect_landforms(terrain::TerrainGroup &tg, const NaturalHydroInput &hydro, const ResourceState &state, const Config &c);

} // namespace zhouzhu::services::ecology
