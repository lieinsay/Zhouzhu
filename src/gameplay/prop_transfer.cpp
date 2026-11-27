#include "gameplay/prop_transfer.h"

#include <utility>

#include "placeables.h"

namespace prop_transfer {

bool place_from_slot(Placements &r_placements, ItemSlots &r_pack, int p_slot, const std::string &p_item, const PlaceCheck &p_spot) {
    if (!p_spot.ok || p_slot < 0 || p_slot >= r_pack.size() || !props::placeable(p_item)) {
        return false;
    }
    const ItemStack &source = r_pack.at(p_slot);
    if (source.empty() || source.item != p_item) {
        return false;
    }

    // 建立物件和容器可能分配内存，先写入摆放账，再扣除已核定的一件。
    r_placements.add(p_item, p_spot);
    r_pack.take_at(p_slot, 1);
    return true;
}

PickupResult pick_up(Placements &r_placements, ItemSlots &r_pack, int p_id) {
    const PlacedProp *prop = r_placements.find(p_id);
    if (!prop) {
        return {{}, "这件东西已经不在了"};
    }
    std::string problem = pickup_problem(*prop);
    if (!problem.empty()) {
        return {{}, std::move(problem)};
    }
    std::string item = prop->item;
    // put 返回放不下的份数。移动一件时，零余量才表示背包已经接收。
    if (item.empty() || r_pack.put(item, 1) != 0) {
        return {{}, "背包满了，收不回来"};
    }
    r_placements.remove(p_id);
    return {std::move(item), {}};
}

} // namespace prop_transfer
