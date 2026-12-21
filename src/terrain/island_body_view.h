#pragma once

#include <functional>

#include "world_lakes.h"
#include "skyisle/island/island_body_3d.hpp"
#include "skyisle/island/watershed_geometry.hpp"

inline constexpr double ISLAND_BODY_WET_DEPTH_M = 0.08;

// 已发布的快照只读。换日只替换水情，共用反序列化后的岛体。
class MacroTerrainEdits;
namespace swe { struct InitialProfile; }
struct IslandBodySnapshot {
    std::shared_ptr<const MacroTerrainEdits> macro;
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
    std::shared_ptr<const swe::InitialProfile> calibration;
    double cloud_y=0.; // 独立样板的局部云海面
    const IslandBodySnapshot &archive() const;
};

void index_island_body_water(IslandBodySnapshot &p_snapshot);

bool open_island_body_zib1(size_t p_size, skyisle::island::IslandBody3D::ArchiveRead p_read,
        int p_expected_node, int p_expected_island,
        std::shared_ptr<const skyisle::island::IslandBody3D> &r_out, std::string &r_error);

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

struct IslandBodyWaterReading {
    double stage=0., depth=0., signed_depth=0.;
    bool has_source=false;
    int lake=-1; // 源求解器返回的连通静水湖号。河流、过渡和露地为 -1。
    double throat_river_w=1.;
};
IslandBodyWaterReading island_body_water_at(const IslandBodySnapshot &p_snap,double p_x,double p_z,
        const skyisle::island::ContinuousSurfaceSample &p_surface,double p_bed);
bool island_body_may_be_wet(const IslandBodySnapshot &p_snap,double p_x,double p_z,double p_bed);
bool island_body_hydraulic_range(const skyisle::island::IslandBody3D &p_body,const skyisle::island::HydraulicNodeOverride &p_override);
bool island_body_water_representable(const skyisle::island::WaterMomentState &p_water);
IslandBodyCurrent island_body_current(const IslandBodySnapshot &p_snap,
        const skyisle::island::ContinuousSurfaceSample &p_surf,const IslandBodyWaterReading &p_water);
float island_body_puddle_weight(const skyisle::island::ContinuousSurfaceSample &p_surf, double p_depth, double p_saturation);
// 只在材料有蓄水潜力时，以直径 4 m 的实床环核对微凹。
bool island_body_hollow(const skyisle::island::IslandBody3D &p_body, double p_x, double p_z,
        const skyisle::island::ContinuousSurfaceSample &p_surface);
void island_body_refresh_rain(const IslandBodySnapshot &p_snap,const TerrainRainSite &p_site,double p_x,double p_z,
        float &r_wetness,float &r_puddle,float &r_shore_depth);
double island_body_lower_bound(const skyisle::island::IslandBody3D &p_body);

struct IslandBodyWaterWindow { double west,north,east,south; }; // 与 2 m 地面格对齐，东南端不含。
// 水平坐标相对分块原点，y 为实际水位。gx、gz 是水位梯度。
struct IslandWaterVertex {
    float x,y,z,gx,gz;
    float vx,vz,lake_blend,depth;
    int island=-1,lake=-1,reach=-1;
    float station=0;
};
// 不同水体的弧长坐标不能平均，裁剪和岸线共用同一归属规则。
struct WaterProfileKey {
    int island,lake,reach;
    double station;
    WaterProfileKey interpolate(WaterProfileKey other,bool wet,bool other_wet,double t) const;
};

// 单个水块的两次顺序调用。保存首次生成、尚未剔除浅水连通分量的三角形。
struct IslandBodyWaterPass {
    IslandBodyWaterWindow area{};
    std::vector<IslandWaterVertex> interior;
    bool sampled = false;
};
struct IslandBodyWaterMesh {
    std::vector<IslandWaterVertex> vertices;
    std::vector<int32_t> indices;
    bool empty() const {return indices.empty();}
};

void enable_island_body_mesh_workers();
bool start_island_body_mesh_workers();
void stop_island_body_mesh_workers();
// 瞬移叶块的连续采样可并行，调用返回前收齐，各任务只写自己的行。
void bake_island_body_rows(int p_rows,const std::function<void(int,int)> &p_sample,bool p_contact);
// 编辑时只接收同日、同版本的原分块，沿网格边界重建受影响的子窗。
IslandBodyWaterMesh build_island_body_water_mesh(const WorldTerrain &p_terrain,const IslandBodySources &p_sources,
        const RiverChunkKey &p_key,const RiverMeshRules &p_rules,const IslandBodyWaterMesh *p_retained=nullptr,
        const IslandBodyWaterWindow *p_dirty=nullptr,
        IslandBodyWaterPass *p_landing=nullptr); // 无旧块时先建近水，范围向外对齐并行子窗。
