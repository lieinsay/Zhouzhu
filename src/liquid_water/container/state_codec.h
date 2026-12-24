#pragma once

#include "liquid_water/container/types.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace zhouzhu::liquid_water::container {

constexpr uint32_t kStateFormatVersion = 3;

// 将规范状态序列化为带魔数、版本号、基准拓扑指纹与 CRC32 的定长小端字节流
// 若 topology_mutated == true，载荷内附带完整活动图定义，同时头部仍锚定 base_graph 指纹以对齐 world_data dependency_digest
std::string serialize_snapshot(const GraphDef &base_graph, const GraphDef &active_graph,
        bool topology_mutated, const WorldState &state);

std::string serialize_state(const GraphDef &graph, const WorldState &state);

// 边界解析与事务式更新：全部校验通过后才整体替换 r_active_graph 与 r_state，失败不破坏旧状态
bool try_deserialize_snapshot(std::string_view bytes, const GraphDef &expected_base_graph,
        GraphDef &r_active_graph, bool &r_topology_mutated, WorldState &r_state, std::string &r_error);

// 兼容固定拓扑读取：若存档含动态改图载荷则拒绝并提示调用 load_snapshot
bool try_deserialize_state(std::string_view bytes, const GraphDef &expected_graph,
        WorldState &r_out, std::string &r_error);

} // namespace zhouzhu::liquid_water::container
