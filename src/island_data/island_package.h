#pragma once

#include "skyisle/island/hydro_input.hpp"
#include <memory>

namespace zhouzhu::island_data {

// 外部世界/实验清单提供预期身份。config_sha1 对应 stamp.run 的全配置，
// HydroIdentity::island_sha1 对应岛群配置，二者均按制包时的换行规则计算。
struct PackageIdentity {
    skyisle::island::HydroIdentity hydro;
    std::string config_sha1;
};

// ZHY1 是天然供水及天然开局库存。运行中的动量、工程和在途水由 ZHWS 另存。
struct IslandPackage {
    std::shared_ptr<const skyisle::island::IslandBody3D> body;
    std::shared_ptr<const skyisle::island::HydroInput> hydro;
    skyisle::island::LocalWaterForcing weather;
    uint64_t terrain_version, hydro_version;
};

// 沿用 IslandBedSampler / ZHWS 的整档版本标识，不代替档内 CRC 和身份校验。
uint64_t archive_version(std::string_view bytes);

// 传入原始文件字节。失败抛出异常，成功结果不借用四个缓冲区。
IslandPackage read_island_package(const PackageIdentity &expected, std::string_view config,
        std::string_view zib, std::string_view weather, std::string_view hydro);

} // namespace zhouzhu::island_data
