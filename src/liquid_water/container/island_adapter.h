#pragma once

#include "island_data/island_package.h"
#include "liquid_water/container/types.h"

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace zhouzhu::liquid_water::container {

// 外部只读数据包定位与身份契约（用于边界文件读取与 SHA1/CRC/SHA256 校验）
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

// 外部数据包转纯容器水网几何切分参数（纯正向几何转换，零倒推凑数）
struct IslandAdapterOptions {
    double max_reach_segment_m = 3000.0;
    int32_t min_cut_spacing_stations = 40;
    int32_t max_side_parcel_containers = 18;
    double min_side_parcel_area_m2 = 15000.0;
    int32_t sim_years = 10;
    double weather_seg_s = 6.0 * kSecPerHour;
};

// 纯空间平面几何元数据（仅描述容器中心、长条起止端点与代表宽度，不含任何地理/业务分类）
struct ContainerGeomMeta {
    double x_m = std::numeric_limits<double>::quiet_NaN();
    double z_m = std::numeric_limits<double>::quiet_NaN();
    bool has_segment = false;
    double x0_m = 0.0;
    double z0_m = 0.0;
    double x1_m = 0.0;
    double z1_m = 0.0;
    double width_m = 0.0;
};

// 接触边界纯拓扑/水力元数据
struct DoorGeomMeta {
    bool is_bypass = false;
};

struct IslandContainerModel {
    GraphDef graph;
    std::vector<WeatherSegment> weather;
    std::vector<double> init_volumes_m3;
    std::vector<ContainerGeomMeta> container_geom;
    std::vector<DoorGeomMeta> door_geom;

    int32_t calendar_year_days = 336;
    int32_t opening_day = 85;
    double opening_seconds = 27000.0;
    double horizon_s = 0.0;
    double rim_effective_area_m2 = 0.0;
    double total_catchment_effective_m2 = 0.0;
    double base_evap_rate_ms = 0.0;
    int32_t num_rain_zones = 2;
    int32_t sample_dormant_door = -1;
    int32_t sample_dormant_container = -1;
    std::string data_note;
};

// 第 1 层：严格只读加载并校验外部数据包四件套（config.tsv / island-{id}.zib / weather.bin / island-{id}.hydro）。
// 失败时绝不半途改写 r_pkg，返回中文可定位错误原因。
bool load_island_package_from_dir(
        const IslandPackageSpec &spec,
        zhouzhu::island_data::IslandPackage &r_pkg,
        std::string &r_error);

// 第 2 层：纯内存正向构建纯容器水网模型（无文件 I/O，可供上层服务直接复用）。
// 内部在提交输出前完成 validate_graph 与 validate_weather 全量校验。
bool build_island_container_model(
        const zhouzhu::island_data::IslandPackage &pkg,
        const IslandAdapterOptions &opts,
        IslandContainerModel &r_out,
        std::string &r_error);

} // namespace zhouzhu::liquid_water::container
