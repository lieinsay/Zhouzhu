#pragma once
#include <godot_cpp/classes/packed_scene.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include "shared_looks.h"
#include <vector>

// 独立三维美术绑定；仅经Godot资源API读取，可用于PCK。不读取内容工坊的玩法草稿。
namespace model_art {
inline constexpr const char *ACTORS[] = {
    "actor.young_male", "actor.mature_male", "actor.young_female", "actor.mature_female"
};

// 每个走访场景各持有一份。只预读资源，节点仍由村民在主线程按需实例化。
class ActorScenes {
    std::vector<godot::String> pending;
    std::vector<godot::Ref<godot::PackedScene>> scenes;
public:
    ActorScenes();
    void poll(bool finish = false);
};
godot::Dictionary binding(const godot::String &p_id);
godot::Node3D *instantiate(const godot::String &p_id);
godot::Node3D *instantiate_styled(const godot::String &p_id,SharedLooks &p_looks);
bool prepare_furniture(const std::string &kind, SharedLooks &looks);
godot::Node3D *furniture(const std::string &p_kind,SharedLooks &p_looks);
}
