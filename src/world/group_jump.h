#pragma once

#include <optional>

#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/transform3d.hpp>

struct GroupJumpProgress {
    enum class State { PREPARING, READY, FAILED };
    State state = State::FAILED;
    double fraction = 0.0;
    godot::String text;
};

// 落点和泊位都在目标群成为锚群后的坐标系里。
struct GroupJumpLanding {
    godot::Transform3D spawn;
    std::optional<godot::Transform3D> berth;
    godot::String where;
};
