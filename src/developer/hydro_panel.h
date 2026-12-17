#pragma once

#include <godot_cpp/classes/h_box_container.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/button.hpp>
#include <godot_cpp/classes/option_button.hpp>
#include <godot_cpp/classes/panel_container.hpp>
#include <godot_cpp/classes/v_box_container.hpp>
#include <godot_cpp/core/object_id.hpp>

class DevTools;
class GroupWorld;
class Player;
class WorldClock;

// 随开发者工具常驻。跨帧只保留场景对象的 ID，水账和登记表由 GroupWorld 唯一持有。
class HydroPanel : public godot::PanelContainer {
    GDCLASS(HydroPanel, godot::PanelContainer)

    godot::ObjectID world_id, player_id;
    godot::Label *monitor=nullptr, *feedback=nullptr;
    godot::Button *follow=nullptr;
    godot::VBoxContainer *cut_panel=nullptr;
    godot::Label *cut_stats=nullptr;
    godot::OptionButton *position_mode=nullptr,*radius=nullptr,*depth=nullptr,*hole_width=nullptr;
    void terrain_action(int action);
    godot::Label *storage=nullptr;
    godot::HBoxContainer *rates=nullptr, *heights=nullptr, *lengths=nullptr;
    godot::VBoxContainer *list=nullptr;
    int height_m=8, length_m=80;
    int64_t list_revision=-1;

    GroupWorld *active_world() const;
    Player *actor() const;
    void rebuild_list(const godot::Dictionary &works);
    bool message(bool success, const godot::String &text);
    bool result(GroupWorld &world, bool success, const godot::String &text);
    void select_flow(int index, int64_t id);
    void select_height(int value);
    void select_length(int value);
protected:
    static void _bind_methods();
public:
    static godot::String pace_text(const WorldClock &clock);
    static void add_rates(godot::HBoxContainer *row, DevTools *tools);
    static void sync_rates(godot::Control *row, double target);

    void build(DevTools *tools);
    void attach(GroupWorld *world, Player *player);
    bool refresh();

    bool move_window();
    void toggle_follow();
    void water_file(int action);
    int64_t add_source(int flow);
    bool set_source_enabled(int64_t id, bool enabled);
    bool set_source_flow(int64_t id, int flow);
    bool remove_source(int64_t id);
    int64_t add_dam();
    bool set_gate(int64_t id, double opening);
    bool remove_dam(int64_t id);
    bool clear_works();
    godot::String get_monitor_text() const;
    godot::String get_feedback() const;
};
