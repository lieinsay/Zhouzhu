#pragma once
#include "world_grid.h"
#include "river_mesh.h"
#include "world_lakes.h"
#include "skyisle/island/watershed_geometry.hpp"
#include "skyisle/island/watershed_formation.hpp"
#include "skyisle/island/local_lakes.hpp"
#include <memory>
// Optional, isolated accepted-state package. The generator owns the bed and
// stage faces; production terrain queries/meshes consume that same geometry.
bool parse_watershed_view(const uint8_t* data,size_t size,const WorldGrid& grid,
    std::shared_ptr<const skyisle::island::WatershedGeometry>& out,std::string& error);
std::shared_ptr<const skyisle::island::WatershedGeometry> watershed_replay_view(const WorldGrid &grid,
        const skyisle::island::WatershedReplay &state, const std::vector<double> &alluvium, double cover_scale,
        const skyisle::island::LocalBasinSurvey *basins=nullptr,
        std::shared_ptr<const std::vector<skyisle::island::DrainagePoint>> drainage={});
std::vector<RiverChunkKey> watershed_chunks(const skyisle::island::WatershedGeometry& source,double chunk);
double watershed_render_resolution(const skyisle::island::WaterBedFace& face);
// 地图开阔水面沿湿岸、湖口裁切。独立的坡面薄水保留地表底色。
void append_watershed_map_water(const skyisle::island::WaterBedFace& face,
        std::vector<skyisle::island::WaterBedFace>& triangles);
RiverMesh watershed_river_mesh(const skyisle::island::WatershedGeometry& source,const RiverChunkKey& key,double chunk,RiverMesh mesh = {});
LakeMesh watershed_lake_mesh(const skyisle::island::WatershedGeometry& source,const RiverChunkKey& key,double chunk,LakeMesh mesh = {});
