#pragma once

#include "liquid_water/container/types.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace zhouzhu::liquid_water::container {

constexpr uint32_t kStateFormatVersion = 2;

// 将规范状态序列化为带魔数、版本号、拓扑指纹与 CRC32 的定长小端字节流
std::string serialize_state(const GraphDef &graph, const WorldState &state);

// 边界解析与事务式更新：全部校验通过后才整体替换 r_out，失败不破坏旧状态
bool try_deserialize_state(std::string_view bytes, const GraphDef &expected_graph,
        WorldState &r_out, std::string &r_error);

} // namespace zhouzhu::liquid_water::container
