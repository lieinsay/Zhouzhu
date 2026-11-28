#pragma once
#include "world_grid.h"
#include "river_mesh.h"
#include "world_lakes.h"
#include "skyisle/island/watershed_geometry.hpp"
#include <memory>
// Optional, isolated accepted-state package. The generator owns the bed and
// stage faces; production terrain queries/meshes consume that same geometry.
bool parse_watershed_view(const uint8_t* data,size_t size,const WorldGrid& grid,
    std::shared_ptr<const skyisle::island::WatershedGeometry>& out,std::string& error);
std::vector<RiverChunkKey> watershed_chunks(const skyisle::island::WatershedGeometry& source,double chunk);
double watershed_render_resolution(const skyisle::island::WaterBedFace& face);
RiverMesh watershed_river_mesh(const skyisle::island::WatershedGeometry& source,const RiverChunkKey& key,double chunk,RiverMesh mesh = {});
LakeMesh watershed_lake_mesh(const skyisle::island::WatershedGeometry& source,const RiverChunkKey& key,double chunk,LakeMesh mesh = {});
