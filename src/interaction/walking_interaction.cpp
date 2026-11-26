#include "expedition.h"

#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/label.hpp>

#include "interaction/walking_actions.h"

using namespace godot;

bool Expedition::step_walking_actions(double p_delta, bool p_aboard, bool p_interact, bool p_remove) {
    const Vector3 at = player->get_global_position();
    const WorksSite site = works_at(at);
    const AimHit aim = compute_aim();
    const std::string held = held_now();
    const bool free = player->is_god_mode();
    const bool god_hand = god_tool_on();
    const bool carrying = freight.is_holding();
    const bool can_place = !carrying && !god_hand;
    const bool can_build = !carrying && !p_aboard;

    if (can_place) {
        place.look(site, map, player, pack, p_aboard ? &ship->get_layout_model() : nullptr);
    } else {
        place.stand_down();
    }
    if (can_build) {
        piece.look(site, map, player, held, aim, free);
    } else {
        piece.stand_down();
    }
    if (carrying) {
        dig.stand_down();
    }

    Shipyard *bench = RefitBench::bench_near(map->map_shipyards(), at, helm_range);
    freight.look_around(map, ship, player);
    const ResourceSpot resource = gather.look(map, player);
    WalkingTargets targets;
    targets.piece_interact = can_build && piece.claims(held, true, false);
    targets.piece_remove = can_build && piece.claims(held, false, true);
    targets.place_interact = can_place && place.claims(pack, true, false);
    targets.place_remove = can_place && place.claims(pack, false, true);
    targets.freight = freight.takes_interact();
    targets.refit = bench != nullptr;
    targets.helm = ship && helm.near_helm();
    targets.dig = can_build && DigHand::holds(held) && (god_hand || !GatherHand::prefers(resource, pack));
    targets.gather = GatherHand::has_target(resource);
    targets.farm = !carrying;

    const WalkingAction action = targets.action_for(p_interact, p_remove);
    const Say feedback = say_fn();
    switch (action) {
        case WalkingAction::PIECE:
        case WalkingAction::PLACE:
            if (action == WalkingAction::PIECE) {
                piece.act(player, pack, held, p_interact, p_remove, free, feedback);
            } else {
                place_act(p_interact, p_remove);
            }
            farm_hand.stand_down();
            gather.stand_down();
            dig.stand_down();
            break;
        case WalkingAction::FREIGHT:
            freight.interact(map, ship, player, pack, feedback);
            farm_hand.stand_down();
            gather.stand_down();
            break;
        case WalkingAction::REFIT:
            if (carrying) {
                say(String(U"抱着货箱改不了船，先放下"));
            } else if (freight.cargo_aboard() > 0) {
                say(String(U"船上有货，卸了再改船"));
            } else {
                close_panels();
                farm_hand.stand_down();
                const bool opened = refit.open_at(bench, ship, feedback);
                player->set_input_blocked(opened || map_open);
                if (opened) {
                    Input::get_singleton()->set_mouse_mode(Input::MOUSE_MODE_VISIBLE);
                    status_label->set_visible(false);
                }
            }
            break;
        case WalkingAction::HELM:
            if (carrying) {
                say(String(U"抱着货箱掌不了舵：先放到货位上"));
            } else if (!ship->can_fly()) {
                say(String(U"没有帆也没有浮石舱，飞不起来：去船坞的画样台加一节帆"));
            } else {
                board();
                return true;
            }
            break;
        default:
            // 长按的进度会跨过单次按键，仍由挖垒、采集和农事各自推进。
            if (targets.dig && dig.step(map, site, player, pack, held, aim, free, god_hand ? god_brush : 0,
                    action == WalkingAction::DIG, p_delta, feedback)) {
                farm_hand.stand_down();
                gather.stand_down();
            } else if (gather.step(map, player, pack, resource, carrying, action == WalkingAction::GATHER, p_delta, feedback)) {
                farm_hand.stand_down();
            } else if (carrying) {
                farm_hand.stand_down();
            } else {
                const auto worked = farm_hand.step(map->map_farm_at(at), player, pack, reach, p_delta, action == WalkingAction::FARM, feedback);
                if (worked.done) {
                    emit_signal("farm_worked", worked.cell, int(worked.action));
                }
            }
            break;
    }

    const auto prompt_for = [&](WalkingAction p_action) -> String {
        switch (p_action) {
            case WalkingAction::PIECE: return piece.prompt(held_now());
            case WalkingAction::PLACE: return place.prompt(pack);
            case WalkingAction::FREIGHT: return freight.prompt(map, pack);
            case WalkingAction::REFIT:
                if (carrying) return String(U"抱着货箱改不了船，先放下");
                if (freight.cargo_aboard() > 0) return String(U"船上有货，卸了再改船");
                return RefitBench::ship_in(ship, bench) ? String(U"按 E 改装空艇") : String(U"画样台 · 空艇不在船坞里");
            case WalkingAction::HELM:
                if (carrying) return String(U"抱着货箱掌不了舵：先放到货位上");
                return ship->can_fly() ? String(U"按 E 掌舵") : String(U"没有帆也没有浮石舱，飞不起来");
            case WalkingAction::DIG: return dig.prompt(held_now());
            case WalkingAction::GATHER: return carrying ? String(U"抱着货箱腾不出手：先放下再采") : gather.prompt(pack);
            case WalkingAction::FARM: return farm_hand.prompt(pack);
            case WalkingAction::NONE: return {};
        }
        return {};
    };
    walk_prompt = prompt_for(targets.action_for(true, false));
    if (walk_prompt.is_empty()) {
        walk_prompt = prompt_for(targets.action_for(false, true));
    }
    if (walk_prompt.is_empty()) {
        // 红色家具预览和抱箱状态只在没有按键提示时占用这一行。
        walk_prompt = freight.is_holding() ? String(U"抱着货箱 · 慢走，不能跑跳") : place.prompt(pack);
    }
    return false;
}
