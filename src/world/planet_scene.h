#pragma once

#include "interaction/expedition.h"

// world_seed42.tscn 的根节点，在孩子读取包和初始化之前装配世界配置。
class PlanetScene : public Expedition {
    GDCLASS(PlanetScene, Expedition)

    ProcessMode prior_mode=PROCESS_MODE_INHERIT;
    ProcessMode prior_world_mode=PROCESS_MODE_INHERIT;
    void queue_expedition();
    void start_expedition();
    void enable_expedition();

protected:
    static void _bind_methods() {}

public:
    void _enter_tree() override;
    void _ready() override;
};
