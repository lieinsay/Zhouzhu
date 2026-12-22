#include "register_human_types.h"

#include <godot_cpp/core/class_db.hpp>

#include "human/surface/human_surface_node.h"

namespace human {

void register_godot_types() {
    GDREGISTER_CLASS(godot::HumanSurfaceNode);
}

} // namespace human
