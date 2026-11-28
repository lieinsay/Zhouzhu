#pragma once

#include <string>

class ItemSlots;
class Placements;
struct PlaceCheck;

namespace prop_transfer {

struct PickupResult {
    std::string item; // 成功收回的物品 ID
    std::string why; // 失败原因，成功时为空
};

// 玩家背包和摆放账各自由调用方持有。只使用已校验的摆放计划，从指定格移动一件物品。
[[nodiscard]] bool place_from_slot(Placements &r_placements, ItemSlots &r_pack, int p_slot, const std::string &p_item, const PlaceCheck &p_spot);

// 容器须先清空。背包成功收下一件后才从摆放账移除它。
[[nodiscard]] PickupResult pick_up(Placements &r_placements, ItemSlots &r_pack, int p_id);

} // namespace prop_transfer
