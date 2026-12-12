#pragma once

#include <functional>

#include "world_lakes.h"
#include "skyisle/island/island_body_3d.hpp"
#include "skyisle/island/watershed_geometry.hpp"

inline constexpr double ISLAND_BODY_WET_DEPTH_M = 0.08;

// 已发布的快照只读。换日只替换水情，共用反序列化后的岛体。
struct IslandBodySnapshot {
    int island = -1;
    double calendar_day = -1.0;
    double chunk_m=512.;
    std::shared_ptr<const skyisle::island::IslandBody3D> body;
    skyisle::island::WaterMomentState water;
    // 只按档案的天然最高湖水位建成，不跟随历日或水工。用来查旧湖框外的连通消落带。
    skyisle::island::WaterMomentState natural_lake_flood;
    std::shared_ptr<const std::vector<skyisle::island::HydraulicNodeOverride>> overrides;
    std::vector<RiverChunkKey> water_chunks;
    // 源水位的保守平面上界，用于快速排除高出所有候选水位的陆地。
    int stage_x=0,stage_z=0,stage_cols=0,stage_rows=0;
    std::vector<float> stage_ceiling;
    // 生成器当前将这一查询记录命名为 RetainedLake。
    std::vector<skyisle::island::RetainedLake> retained_lakes;
};

bool parse_island_body_zib1(const uint8_t *p_data, size_t p_size, int p_expected_node, int p_expected_island,
        std::shared_ptr<const skyisle::island::IslandBody3D> &r_out, std::string &r_error);

std::shared_ptr<const IslandBodySnapshot> solve_island_body_snapshot(
        std::shared_ptr<const skyisle::island::IslandBody3D> p_body, const skyisle::island::LocalWaterForcing &p_weather,
        double p_calendar_day, std::shared_ptr<const std::vector<skyisle::island::HydraulicNodeOverride>> p_overrides = {},
        double p_chunk_m = 512.0, skyisle::island::IslandWaterCalendar *p_calendar = nullptr);

struct IslandBodyCurrent {
    double vx = 0.0, vz = 0.0, width = 0.0;
    int reach = -1;
};

bool island_body_is_lake(const skyisle::island::ContinuousSurfaceSample &p_surf);
struct IslandBodyWaterReading {
    double stage=0., depth=0., signed_depth=0.;
    bool has_source=false;
    int lake=-1; // 胜出的等势湖面且其湖盆权重占优，否则为河道或过渡。
};
IslandBodyWaterReading island_body_water_at(const IslandBodySnapshot &p_snap,double p_x,double p_z,
        const skyisle::island::ContinuousSurfaceSample &p_surface,double p_bed);
bool island_body_may_be_wet(const IslandBodySnapshot &p_snap,double p_x,double p_z,double p_bed);
bool island_body_hydraulic_range(const skyisle::island::IslandBody3D &p_body,const skyisle::island::HydraulicNodeOverride &p_override);
bool island_body_water_representable(const skyisle::island::WaterMomentState &p_water);
IslandBodyCurrent island_body_current(const IslandBodySnapshot &p_snap,
        const skyisle::island::ContinuousSurfaceSample &p_surf);
float island_body_puddle_weight(const skyisle::island::ContinuousSurfaceSample &p_surf, double p_depth, double p_saturation);
void island_body_refresh_rain(const IslandBodySnapshot &p_snap,const TerrainRainSite &p_site,double p_x,double p_z,
        float &r_wetness,float &r_puddle);
double island_body_lower_bound(const skyisle::island::IslandBody3D &p_body);

struct IslandBodyWaterWindow { double west,north,east,south; }; // 与 2 m 地面格对齐，东南端不含。
struct IslandBodyWaterMeshes { RiverMesh river; LakeMesh lake; };

void enable_island_body_mesh_workers();
bool start_island_body_mesh_workers();
void stop_island_body_mesh_workers();
// 瞬移叶块的连续采样可并行，调用返回前收齐，各任务只写自己的行。
void bake_island_body_rows(int p_rows,const std::function<void(int,int)> &p_sample);
void append_island_body_water_meshes(const WorldTerrain &p_terrain, const IslandBodySnapshot &p_snap,
        const RiverChunkKey &p_key, const RiverMeshRules &p_rules, RiverMesh &r_river, LakeMesh &r_lake,
        const IslandBodyWaterWindow *p_window = nullptr);

// 只从同一时刻的已挂岛体水块沿二维边界保留未受编辑的三角面。
void copy_island_body_water_meshes(const IslandBodyWaterMeshes &p_source,const RiverChunkKey &p_key,double p_chunk_m,
        RiverMesh &r_river,LakeMesh &r_lake,const IslandBodyWaterWindow *p_exclude = nullptr);
