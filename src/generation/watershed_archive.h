#pragma once

#include "gen_config.h"
#include "skyisle/island/watershed_formation.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace gen_export {

// 每个岛保存可继续求水的成熟岩土，每个群共用原始逐日天气。均与同一份岛群配置绑定。
std::string watershed_bed_bin(const skyisle::island::WatershedBed &bed, int64_t group, const GenConfig &config);
std::string watershed_weather_bin(const skyisle::island::LocalWaterForcing &weather, int64_t group, const GenConfig &config);
skyisle::island::WatershedBed read_watershed_bed(const uint8_t *data, size_t size, int64_t group, int island, const GenConfig &config);
skyisle::island::LocalWaterForcing read_watershed_weather(const uint8_t *data, size_t size, int64_t group, const GenConfig &config);
bool try_read_watershed_weather(const uint8_t *data, size_t size, int64_t group, const GenConfig &config,
        skyisle::island::LocalWaterForcing &weather, std::string &error);

// 检查点绑定到两份实际源文件，包含继续积分所需的地表、地下库存和步长。
uint32_t watershed_checksum(const uint8_t *data, size_t size);
std::string watershed_checkpoint_bin(const skyisle::island::WatershedReplay &state, int64_t group,
        const GenConfig &config, uint32_t bed_checksum, uint32_t weather_checksum);
void restore_watershed_checkpoint(skyisle::island::WatershedReplay &state, const uint8_t *data, size_t size,
        int64_t group, const GenConfig &config, uint32_t bed_checksum, uint32_t weather_checksum);

} // namespace gen_export
