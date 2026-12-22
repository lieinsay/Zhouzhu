#include "register_human_types.h"

#include <godot_cpp/core/class_db.hpp>

#include "human/building/human_building_node.h"
#include "human/cluster/human_cluster_node.h"
#include "human/economy/human_economy_node.h"
#include "human/genesis/human_world_host.h"
#include "human/surface/human_surface_node.h"

namespace human {

void register_godot_types() {
    GDREGISTER_CLASS(godot::HumanSurfaceNode);
    GDREGISTER_CLASS(HumanBuildingNode);
    GDREGISTER_CLASS(HumanClusterNode);
    GDREGISTER_CLASS(HumanEconomyNode);
    GDREGISTER_CLASS(HumanWorldHost);
}

} // namespace human
