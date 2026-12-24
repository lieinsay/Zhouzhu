#pragma once

#include <cstdint>
#include <string_view>

// ZHWS 和 ZMTE 共用的档案校验。
namespace swe {
uint32_t water_crc32(std::string_view bytes);
}
