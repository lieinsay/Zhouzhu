#pragma once

#include <cstdint>
#include <vector>

#include "circulation_solver.h"
#include "cluster_spec.h"
#include "human/building/building_mesh_gen.h"
#include "human/building/building_world.h"
#include "human/surface/human_surface.h"

namespace human::cluster {

struct PlacedCompoundRecord {
    uint32_t household_id = 0;
    building::SuiteId suite_id = 0;
    std::vector<building::RoomId> room_ids;
    building::GridCell3 front_door_outside_cell{}; // 门外紧邻的可站立步入格
    building::GridCell3 main_room_cell{};          // 堂屋室内中心格
    bool split_level_used = false;                 // 是否因坡地采用了依山错层/阁楼
    bool zero_earthwork_stilts = false;            // 是否采用 0 土方吊脚木桩
    double walk_dist_to_hub_m = 0.0;               // 门外沿真实门户/动线到聚落中心的可行走距离
};

// 整座建筑群的中远景单次 DrawCall 合批静态外观壳（60 m 外无需逐块逐栋提交渲染）
struct ClusterExteriorShellMesh {
    std::vector<float> positions;
    std::vector<float> normals;
    std::vector<float> colors;
    std::vector<int32_t> indices;

    bool empty() const noexcept { return indices.empty(); }
    size_t triangle_count() const noexcept { return indices.size() / 3; }
};

struct GrownClusterResult {
    bool ok = false;
    uint32_t cluster_id = 0;
    double hub_x = 0.0, hub_y = 0.0, hub_z = 0.0;
    CirculationNetwork circulation;
    std::vector<surface::SurfaceCommand> surface_commands;
    std::vector<building::BuildingCommand> building_commands;
    std::vector<PlacedCompoundRecord> compounds;
    std::vector<building::FacilityId> facility_ids;
    int unplaced_compounds = 0;
    int unplaced_facilities = 0;
};

// 在纯自然地形上先求可达动线，再沿动线程序化生长建筑群（并写入 r_surface 与 r_buildings 进行权威房间/门户验证）
GrownClusterResult grow_building_cluster(const NaturalTerrainProbe &p_terrain,
        const ClusterDemandSpec &p_spec,
        surface::HumanSurface &r_surface,
        building::BuildingWorld &r_buildings);

// 将建筑群覆盖的所有 32 m 区块静态外观壳合批为单个顶点缓冲，供中远景 1 次 DrawCall 渲染
ClusterExteriorShellMesh build_batched_cluster_shell(const building::BuildingWorld &p_buildings,
        const building::TerrainHeightFn &p_terrain_height = {});

} // namespace human::cluster
