#pragma once

#include <array>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/core/object_id.hpp>
#include "maps/water_map_layer.h"

class DevTools;
class GroupWorld;
class Player;

// F10 只观察发布帧。世界和玩家属于可替换的场景，由 DevTools 持有这个面板。
class HydroView : public godot::Control {
    GDCLASS(HydroView,godot::Control)

    WaterMapLayer water{WaterMapLayer::Style::Depth};
    godot::ObjectID world_id,player_id;
    godot::Ref<godot::ImageTexture> terrain;
    godot::Rect2 island_bounds;
    uint64_t last_summary=0;
    int64_t previous_refreshes=0;
    godot::Vector2 center,hover{-1,-1},player_pos,heading;
    double scale=1.;
    bool dragging=false,follow=false;
    std::array<bool,5> layers{{true,true,true,true,true}};
    struct Arrow { godot::Vector2 p,unit; float speed; };
    std::vector<Arrow> arrows;
    int fine_arrows=0,macro_arrows=0,sources=0,pumps=0,dams=0,disabled=0;
    double min_arrow_speed=0.;
    godot::String summary,probe;
    float probe_width=0,probe_longest=0;
    int probe_lines=0;
    godot::Dictionary telemetry;

    GroupWorld *host() const;
    godot::Rect2 canvas() const;
    void build_terrain(const GroupWorld &world);
    void update_summary(const GroupWorld &world);
    void update_arrows();
    void update_probe();
    void navigate(int action);
    void toggle(bool visible,const godot::String &key) { set_layer_visible(key,visible); }
    void draw_works();
    void draw_conduits();
    void draw_readouts();

protected:
    static void _bind_methods();
    void _notification(int what);

public:
    void build(DevTools *tools);
    void attach(GroupWorld *world,Player *player);
    bool refresh();
    godot::Dictionary get_stats() const;
    godot::Array get_arrow_samples() const;
    godot::Dictionary get_probe_reading(double x,double z) const;
    godot::Vector2 world_to_screen(double x,double z) const;
    godot::Vector2 screen_to_world(godot::Vector2 position) const;
    void look_at_world(double x,double z,double meters_across);
    void set_layer_visible(const godot::String &key,bool visible);
    void _gui_input(const godot::Ref<godot::InputEvent> &event) override;
};
