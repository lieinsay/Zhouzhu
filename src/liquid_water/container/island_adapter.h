#pragma once

#include "island_data/island_package.h"
#include "liquid_water/container/types.h"

#include <cstdint>
#include <string>
#include <vector>

namespace zhouzhu::liquid_water::container {

// 实岛只读数据包定位与身份契约（用于边界文件读取与 SHA1/CRC/SHA256 校验）
struct IslandPackageSpec {
    std::string dir_path;
    uint64_t seed = 42;
    int64_t node = 6068;
    int32_t island = 1;
    int32_t start_day = 85;
    double start_seconds = 27000.0;
    std::string config_sha1 = "852e5c5d867535405c61224c77ee9b9700c730c7";
    std::string island_sha1 = "3cdf401fa9fcd039cbd3ec23219017596e6ed310";
};

// 实岛转纯容器水网参数（纯正向几何与水文转换，零倒推凑数）
struct IslandAdapterOptions {
    double max_reach_segment_m = 3000.0;
    int32_t min_cut_spacing_stations = 40;
    int32_t max_floodplain_containers = 18;
    double min_floodplain_area_m2 = 15000.0;
    int32_t sim_years = 10;
    double weather_seg_s = 6.0 * kSecPerHour;
};

struct BasinMeta {
    int32_t basin_id = 0;
    std::string name;
    double catchment_area_km2 = 0.0;
    double effective_area_m2 = 0.0;
    int32_t lake_count = 0;
    int32_t reach_count = 0;
    int32_t container_count = 0;
    int32_t floodplain_count = 0;
    bool has_main_stem = false;
};

struct ContainerMeta {
    double x_m = 0.0;
    double z_m = 0.0;
    std::string kind; // "lake" | "reach" | "floodplain"
    int32_t basin_id = 0;
    bool is_main_stem = false;
    bool is_ephemeral = false;
    int32_t source_id = -1;
};

struct DoorMeta {
    std::string kind; // "channel" | "lake_in" | "lake_out" | "cliff" | "karst_bypass" | "floodplain_bank"
    int32_t basin_id = 0;
    int32_t source_id = -1;
};

struct IslandContainerModel {
    GraphDef graph;
    std::vector<WeatherSegment> weather;
    std::vector<double> init_volumes_m3;
    std::vector<BasinMeta> basins;
    std::vector<ContainerMeta> container_meta;
    std::vector<DoorMeta> door_meta;

    int32_t calendar_year_days = 336;
    int32_t opening_day = 85;
    double opening_seconds = 27000.0;
    double horizon_s = 0.0;
    double rim_direct_area_km2 = 0.0;
    double rim_effective_area_m2 = 0.0;
    double total_catchment_effective_m2 = 0.0;
    double base_evap_rate_ms = 0.0;
    int32_t num_rain_zones = 2;
    int32_t default_floodplain_door = -1;
    int32_t default_floodplain_container = -1;
    std::string weather_note;
};

// 第 1 层：严格只读加载并校验实岛四件套（config.tsv / island-{id}.zib / weather.bin / island-{id}.hydro）。
// 失败时绝不半途改写 r_pkg，返回中文可定位错误原因。
bool load_island_package_from_dir(
        const IslandPackageSpec &spec,
        zhouzhu::island_data::IslandPackage &r_pkg,
        std::string &r_error);

// 第 2 层：纯内存正向构建实岛纯容器水网模型（无文件 I/O，可供未来总服务直接复用）。
// 内部在提交输出前完成 validate_graph 与 validate_weather 全量校验。
bool build_island_container_model(
        const zhouzhu::island_data::IslandPackage &pkg,
        const IslandAdapterOptions &opts,
        IslandContainerModel &r_out,
        std::string &r_error);

} // namespace zhouzhu::liquid_water::container
