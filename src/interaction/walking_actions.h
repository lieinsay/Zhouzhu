#pragma once

enum class WalkingAction { NONE, PIECE, PLACE, FREIGHT, REFIT, HELM, DIG, GATHER, FARM };

// 每个机制先回答当前目标接受什么键。执行和提示共用这里的按键优先级。
struct WalkingTargets {
    bool piece_interact = false;
    bool piece_remove = false;
    bool place_interact = false;
    bool place_remove = false;
    bool freight = false;
    bool refit = false;
    bool helm = false;
    bool dig = false;
    bool gather = false;
    bool farm = false;

    WalkingAction action_for(bool p_interact, bool p_remove) const {
        if ((p_interact && piece_interact) || (p_remove && piece_remove)) return WalkingAction::PIECE;
        if ((p_interact && place_interact) || (p_remove && place_remove)) return WalkingAction::PLACE;
        if (!p_interact) return WalkingAction::NONE;
        if (freight) return WalkingAction::FREIGHT;
        if (refit) return WalkingAction::REFIT;
        if (helm) return WalkingAction::HELM;
        if (dig) return WalkingAction::DIG;
        if (gather) return WalkingAction::GATHER;
        if (farm) return WalkingAction::FARM;
        return WalkingAction::NONE;
    }
};
