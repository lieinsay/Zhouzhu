#pragma once

#include "interaction/expedition.h"

// world_seed42.tscn 的根节点，在孩子读取包和初始化之前装配世界配置。
class PlanetScene : public Expedition {
    GDCLASS(PlanetScene, Expedition)

protected:
    static void _bind_methods() {}

public:
    void _enter_tree() override;
};
