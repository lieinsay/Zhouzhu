#include "hydro_panel.h"
#include "terrain/macro_terrain_edits.h"
#include "terrain/island_body_view.h"

#include "dev_tools.h"
#include "environment/world_clock.h"
#include "interaction/player.h"
#include "world/world.h"

#include <algorithm>
#include <cmath>
#include <godot_cpp/classes/button.hpp>
#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/classes/option_button.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/scroll_container.hpp>
#include <godot_cpp/classes/style_box_flat.hpp>
#include <godot_cpp/classes/theme.hpp>
#include <godot_cpp/core/class_db.hpp>

using namespace godot;

namespace {
struct Preset {
    int flow, length, width, speed;
    const char32_t *name;
};

// 调试通量，不表示天然重现期。+240 沿用 B2 河谷试验，+5000 用 64×32 m 分布压测。
// 每档均留有超过 Q × 0.125 s / 2 m 的覆盖面积，实际可用陆地由 B2 最终核定。
constexpr Preset presets[]={
    {1,4,4,1,U"细流"},{30,8,8,3,U"支流"},{240,12,16,5,U"洪峰"},
    {2000,40,24,6,U"大洪水"},{5000,64,32,6,U"压测"},{-50,8,8,0,U"抽水"}
};
const Preset *preset(int flow) {
    for (const auto &p:presets) if (p.flow==flow) return &p;
    return nullptr;
}

Dictionary source_parameters(const Preset &p) {
    Dictionary d;
    d["length_m"]=p.length;
    d["width_m"]=p.width;
    d["speed_m_s"]=p.speed;
    d["flow_m3s"]=p.flow;
    return d;
}

struct Pose {
    Vector3 position;
    Vector2 forward;
    double yaw;
};

Pose placement(const GroupWorld &world,const Player &player) {
    // Player 的水平视向是绕 Y 旋转后的 -Z，水工角则从 +X 朝 +Z 增长。
    const auto look=Basis(Vector3(0,1,0),real_t(player.get_look_yaw())).xform(Vector3(0,0,-1));
    const auto local=world.get_global_basis().inverse().xform(look);
    const auto forward=Vector2(local.x,local.z).normalized();
    return {world.to_local(player.get_global_position()),forward,std::atan2(double(forward.y),double(forward.x))};
}

Label *label(Node *parent,const String &text,int size=14,const Color &color=Color(0.87f,0.91f,0.93f)) {
    auto *l=memnew(Label);
    l->set_text(text);
    l->add_theme_font_size_override("font_size",size);
    l->add_theme_color_override("font_color",color);
    parent->add_child(l);
    return l;
}

HBoxContainer *row(Node *parent) {
    auto *line=memnew(HBoxContainer);
    line->add_theme_constant_override("separation",4);
    parent->add_child(line);
    return line;
}

Button *button(Node *parent,const String &name,const String &text,const Callable &call,bool stretch=true) {
    auto *b=memnew(Button);
    b->set_name(name);
    b->set_text(text);
    b->set_focus_mode(Control::FOCUS_NONE);
    b->add_theme_font_size_override("font_size",14);
    if (stretch) b->set_h_size_flags(Control::SIZE_EXPAND_FILL);
    b->connect("pressed",call);
    parent->add_child(b);
    return b;
}

void choice(Button *b,double value) {
    b->set_toggle_mode(true);
    b->set_meta("value",value);
    b->add_theme_color_override("font_pressed_color",Color(0.36f,0.94f,0.88f));
}

void select_choice(Control *line,double value) {
    for (int i=0;i<line->get_child_count();++i) {
        auto *b=Object::cast_to<Button>(line->get_child(i));
        if (b && b->has_meta("value")) b->set_pressed_no_signal(double(b->get_meta("value"))==value);
    }
}

const Color accent(0.48f,0.86f,0.83f);
} // namespace

void HydroPanel::_bind_methods() {
    ClassDB::bind_method(D_METHOD("terrain_action","action"),&HydroPanel::terrain_action);
    ClassDB::bind_method(D_METHOD("move_window"),&HydroPanel::move_window);
    ClassDB::bind_method(D_METHOD("toggle_follow"),&HydroPanel::toggle_follow);
    ClassDB::bind_method(D_METHOD("water_file","action"),&HydroPanel::water_file);
    ClassDB::bind_method(D_METHOD("add_source","flow"),&HydroPanel::add_source);
    ClassDB::bind_method(D_METHOD("set_source_enabled","id","enabled"),&HydroPanel::set_source_enabled);
    ClassDB::bind_method(D_METHOD("set_source_flow","id","flow"),&HydroPanel::set_source_flow);
    ClassDB::bind_method(D_METHOD("remove_source","id"),&HydroPanel::remove_source);
    ClassDB::bind_method(D_METHOD("_select_flow","index","id"),&HydroPanel::select_flow);
    ClassDB::bind_method(D_METHOD("select_height","meters"),&HydroPanel::select_height);
    ClassDB::bind_method(D_METHOD("select_length","meters"),&HydroPanel::select_length);
    ClassDB::bind_method(D_METHOD("add_dam"),&HydroPanel::add_dam);
    ClassDB::bind_method(D_METHOD("set_gate","id","opening"),&HydroPanel::set_gate);
    ClassDB::bind_method(D_METHOD("remove_dam","id"),&HydroPanel::remove_dam);
    ClassDB::bind_method(D_METHOD("clear_works"),&HydroPanel::clear_works);
    ClassDB::bind_method(D_METHOD("get_monitor_text"),&HydroPanel::get_monitor_text);
    ClassDB::bind_method(D_METHOD("get_feedback"),&HydroPanel::get_feedback);
}

String HydroPanel::pace_text(const WorldClock &clock) {
    const double target=clock.get_target_rate();
    return vformat(String(U"物理钟 · %s目标 ×%d（实际 ×%.2f）"),target==0 ? String(U"暂停 · ") : String(),
                   int(target),clock.get_actual_rate());
}

void HydroPanel::add_rates(HBoxContainer *line,DevTools *tools) {
    for (int rate:{0,1,5,10,36,100}) {
        const String text=rate ? vformat(String(U"×%d"),rate) : String(U"暂停");
        choice(button(line,vformat("Rate%d",rate),text,Callable(tools,"set_speed").bind(double(rate))),rate);
    }
}

void HydroPanel::sync_rates(Control *line,double target) {
    select_choice(line,target);
}

void HydroPanel::build(DevTools *tools) {
    set_name("HydroPanel");
    set_anchors_preset(PRESET_RIGHT_WIDE);
    set_h_grow_direction(GROW_DIRECTION_BEGIN);
    set_offset(SIDE_LEFT,-424);
    set_offset(SIDE_RIGHT,-14);
    set_offset(SIDE_TOP,96);
    set_offset(SIDE_BOTTOM,-14);
    Ref<Theme> theme;
    theme.instantiate();
    const Ref<Font> font=ResourceLoader::get_singleton()->load("res://art/hud_font.tres");
    if (font.is_valid()) theme->set_default_font(font);
    theme->set_default_font_size(14);
    set_theme(theme);
    Ref<StyleBoxFlat> box;
    box.instantiate();
    box->set_bg_color(Color(0.038f,0.075f,0.095f,0.95f));
    box->set_border_color(Color(0.22f,0.49f,0.48f));
    box->set_border_width_all(1);
    box->set_corner_radius_all(8);
    box->set_content_margin_all(12);
    add_theme_stylebox_override("panel",box);
    auto *column=memnew(VBoxContainer);
    column->add_theme_constant_override("separation",6);
    add_child(column);
    auto *title=row(column);
    label(title,String(U"动态水工调试台"),19,accent)->set_h_size_flags(SIZE_EXPAND_FILL);
    button(title,"Close",String(U"关闭  F9 / Esc"),Callable(tools,"set_hydro_open").bind(false),false);
    rates=row(column);
    rates->set_name("Rates");
    add_rates(rates,tools);
    monitor=label(column,String());
    monitor->set_name("Monitor");
    monitor->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
    auto *scroll=memnew(ScrollContainer);
    scroll->set_name("WorkScroll");
    scroll->set_v_size_flags(SIZE_EXPAND_FILL);
    scroll->set_horizontal_scroll_mode(ScrollContainer::SCROLL_MODE_DISABLED);
    column->add_child(scroll);
    auto *controls=memnew(VBoxContainer);
    controls->set_h_size_flags(SIZE_EXPAND_FILL);
    controls->add_theme_constant_override("separation",5);
    scroll->add_child(controls);
    auto *window=row(controls);
    follow=button(window,"Follow",String(U"自动跟随"),Callable(this,"toggle_follow"));
    button(window,"MoveWindow",String(U"活跃窗移到当前位置"),Callable(this,"move_window"));
    button(controls,"MacroToggle",String(U"宏观削山（二期 A） · 展开 / 收起"),Callable(this,"terrain_action").bind(0));
    cut_panel=memnew(VBoxContainer);
    cut_panel->set_name("MacroPanel");
    controls->add_child(cut_panel);
    cut_panel->hide();
    const auto option=[](Node *parent,const String &name) {
        auto *menu=memnew(OptionButton);
        menu->set_name(name);
        menu->set_h_size_flags(Control::SIZE_EXPAND_FILL);
        parent->add_child(menu);
        return menu;
    };
    auto *target=row(cut_panel);
    position_mode=option(target,"CutTarget");
    position_mode->add_item(String(U"前方 32 m"));
    position_mode->add_item(String(U"脚下"));
    auto *bowl=row(cut_panel);
    radius=option(bowl,"Radius");
    for (int r:{48,96,160}) radius->add_item(vformat(String(U"半径 %d m"),r),r);
    depth=option(bowl,"Depth");
    for (int d:{30,120,400}) depth->add_item(vformat(String(U"深 %d m"),d),d);
    button(bowl,"CutBowl",String(U"削山碗"),Callable(this,"terrain_action").bind(1));
    auto *punch=row(cut_panel);
    hole_width=option(punch,"PunchSize");
    for (int w:{16,32}) hole_width->add_item(vformat(String(U"%d × %d m"),w,w),w);
    button(punch,"Punch",String(U"凿穿云海"),Callable(this,"terrain_action").bind(2));
    auto *restore=row(cut_panel);
    button(restore,"RestoreArea",String(U"恢复当前区"),Callable(this,"terrain_action").bind(3));
    button(restore,"RestoreIsland",String(U"清空本岛改地"),Callable(this,"terrain_action").bind(4));
    auto *slots=row(cut_panel);
    button(slots,"SaveTerrain",String(U"保存改地"),Callable(this,"terrain_action").bind(5));
    button(slots,"LoadTerrain",String(U"读取改地"),Callable(this,"terrain_action").bind(6));
    cut_stats=label(cut_panel,String(),14,accent);
    cut_stats->set_name("MacroHydro");
    cut_stats->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
    button(controls,"GlobalFlow",String(U"全局水流图（F10）"),Callable(tools,"set_hydro_view_open").bind(true));
    auto *files=row(controls);
    button(files,"SaveWater",String(U"保存水情"),Callable(this,"water_file").bind(0));
    button(files,"LoadWater",String(U"读档恢复"),Callable(this,"water_file").bind(1));
    auto *offline=row(controls);
    button(offline,"Catchup60",String(U"离岛续算 +60 s"),Callable(this,"water_file").bind(2));
    button(offline,"ClearSave",String(U"清除存档"),Callable(this,"water_file").bind(3));
    storage=label(controls,String());
    storage->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
    label(controls,String(U"脚下放置 · 沿视线水平出水   m³/s"),14,accent);
    HBoxContainer *line=nullptr;
    int index=0;
    for (const auto &p:presets) {
        if (index++%3==0) line=row(controls);
        const String name=p.flow>0 ? vformat("Source%d",p.flow) : String("Pump50");
        auto *b=button(line,name,vformat(String(U"%s %+d"),String(p.name),p.flow),Callable(this,"add_source").bind(p.flow));
        b->set_tooltip_text(vformat(String(U"覆盖 %d × %d m · 初速 %d m/s"),p.length,p.width,p.speed));
    }
    label(controls,String(U"横向临时坝 · 前方 20 m · 厚 4 m · 闸宽 12 m"),14,accent);
    heights=row(controls);
    label(heights,String(U"坝高"));
    for (int h:{4,8,12}) choice(button(heights,vformat("Height%d",h),vformat("+%d m",h),Callable(this,"select_height").bind(h)),h);
    lengths=row(controls);
    label(lengths,String(U"坝长"));
    for (int l:{40,80,120}) choice(button(lengths,vformat("Length%d",l),vformat("%d m",l),Callable(this,"select_length").bind(l)),l);
    select_height(height_m);
    select_length(length_m);
    button(controls,"BuildDam",String(U"筑坝 · 初始关闸"),Callable(this,"add_dam"));
    label(controls,String(U"已登记水工"),14,accent);
    list=memnew(VBoxContainer);
    list->set_name("Works");
    controls->add_child(list);
    button(column,"ClearWorks",String(U"清空全部水工"),Callable(this,"clear_works"))->
        add_theme_color_override("font_color",Color(1.f,0.74f,0.56f));
    feedback=label(column,String());
    feedback->set_name("Feedback");
    feedback->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
}

void HydroPanel::select_height(int value) {
    if (value==4 || value==8 || value==12) height_m=value;
    if (heights) select_choice(heights,height_m);
}

void HydroPanel::select_length(int value) {
    if (value==40 || value==80 || value==120) length_m=value;
    if (lengths) select_choice(lengths,length_m);
}

void HydroPanel::attach(GroupWorld *world,Player *player) {
    world_id=world ? ObjectID(world->get_instance_id()) : ObjectID();
    player_id=player ? ObjectID(player->get_instance_id()) : ObjectID();
    list_revision=-1;
    set_visible(world && player);
    if (world && player) {
        message(true,String(U"可停钟编辑 · 右侧列表可滚动"));
        refresh();
    }
}

GroupWorld *HydroPanel::active_world() const {
    auto *world=Object::cast_to<GroupWorld>(ObjectDB::get_instance(world_id));
    return world && world->is_inside_tree() && world->has_dynamic_water() ? world : nullptr;
}

Player *HydroPanel::actor() const {
    auto *player=Object::cast_to<Player>(ObjectDB::get_instance(player_id));
    return player && player->is_inside_tree() ? player : nullptr;
}

String HydroPanel::get_monitor_text() const {return monitor ? monitor->get_text() : String();}
String HydroPanel::get_feedback() const {return feedback ? feedback->get_text() : String();}

bool HydroPanel::message(bool success,const String &text) {
    if (feedback) {
        feedback->add_theme_color_override("font_color",success ? accent : Color(1.f,0.68f,0.5f));
        feedback->set_text(text);
    }
    return success;
}

bool HydroPanel::result(GroupWorld &world,bool success,const String &text) {
    if (success) return message(true,text);
    const String reason=world.get_dynamic_water_works()["last_error"];
    String hint(U"操作被拒绝");
    if (reason=="source has no effective land coverage") hint=String(U"水源未覆盖窗内陆地，可先移窗");
    else if (reason=="source discharge too large for covered area") hint=String(U"陆地覆盖面积不足，请降低流量");
    else if (reason=="invalid gate opening or width") hint=String(U"闸门开度或宽度无效");
    return message(false,hint+String(U" · ")+reason);
}

bool HydroPanel::refresh() {
    auto *world=active_world();
    auto *player=actor();
    auto *clock=WorldClock::get_singleton();
    if (!world || !player || !clock || !clock->is_external_pace()) return false;
    sync_rates(rates,clock->get_target_rate());
    const auto s=world->get_dynamic_water_stats();
    const auto works=world->get_dynamic_water_works();
    follow->set_text(bool(s["follow_player"])?String(U"自动跟随 · 开"):String(U"锁定当前窗"));
    String status=s["storage_error"];
    if (status.is_empty()) status=s["storage_status"];
    storage->set_text((status.is_empty()?String(U"存档槽位"):status)+String("  ")+String(s["save_path"]).get_file());
    storage->set_tooltip_text(s["save_path"]);
    if (list_revision!=int64_t(works["revision"])) rebuild_list(works);
    PackedStringArray lines;
    lines.push_back(pace_text(*clock));
    if (bool(s["waiting_for_tiles"]))
        lines.push_back(vformat(String(U"等待预取分块 · %d 块"),s["missing_tile_count"]));
    lines.push_back(vformat(String(U"宏观 %d 块  ·  缓存 %.2f MiB%s"),s["macro_tiles_loaded"],
        double(s["macro_cache_bytes"])/1048576.0,bool(s["macro_cache_pressure"]) ? String(U" · 超预算") : String()));
    if (!bool(s["ready"])) {
        const String error=s.get("error",String());
        lines.push_back(error.is_empty() ? String(U"正在准备活跃窗…") : error);
    } else {
        const double west=s["west_m"],north=s["north_m"];
        const double length=double(s["cell_m"])*int(s["columns"]);
        const double scale=std::max(1.,double(s["initial_m3"])+double(s["injected_m3"])+
                double(s["pumped_m3"])+double(s["boundary_out_m3"]));
        const double residual=std::abs(double(s["residual_m3"]))/scale;
        lines.push_back(vformat(String(U"模拟 %.3f s  ·  历日 %.7f"),s["sim_time_s"],s["calendar_day"]));
        lines.push_back(vformat(String(U"床面 v%d  ·  水工 v%d  ·  %d m 窗 #%d%s"),s["bed_version"],s["works_revision"],
            int(length),s["window_id"],int64_t(s["works_revision"])==list_revision ? String() : String(U" · 待应用")));
        lines.push_back(vformat(String(U"X [%.0f, %.0f)   Z [%.0f, %.0f)"),west,west+length,north,north+length));
        lines.push_back(vformat(String(U"已接管库存 %.2f  ·  A0 天然 %.6f m³"),s["acquired_m3"],s["hydro_supply_m3"]));
        lines.push_back(vformat(String(U"窗内精细 %.2f  ·  窗外宏观 %.2f m³"),s["fine_current_m3"],s["macro_current_m3"]));
        lines.push_back(vformat(String(U"人工注入 %.3f  ·  实抽 %.3f m³"),s["artificial_in_m3"],s["artificial_pump_m3"]));
        lines.push_back(vformat(String(U"岛缘外排 %.3f m³  ·  归一化残差 %s"),s["rim_outflow_m3"],String::num_scientific(residual)));
        lines.push_back(vformat(String(U"负深 %d  ·  NaN/Inf %d  ·  钳位 %s m³"),s["negative_depth_events"],
            s["nan_inf_events"],String::num_scientific(double(s["clamped_volume_m3"]))));
    }
    const auto p=placement(*world,*player).position;
    if (cut_panel->is_visible_in_tree()) {
        const auto &terrain=world->get_terrain();
        const auto island=terrain.get_island_body_at(world->get_island_at(p.x,p.z));
        const auto edits=island ? island->macro : nullptr;
        const auto col=terrain.sample(p.x,p.z,false);
        static const char32_t *const names[]={U"空气",U"冲积层",U"风化层",U"崩积层",U"石灰岩",U"泥灰岩",
            U"辉长岩",U"蛇纹岩",U"富矿脉",U"浮石核心",U"洞气",U"洞水"};
        cut_stats->set_text(vformat(String(U"改地 v%d · %d 块 · 脚下 %s\n凿穿移除 %.2f m³"),
            int64_t(edits?edits->revision():0),int64_t(edits?edits->chunk_count():0),
            String(col.through_void?U"贯穿云海":names[col.surface_mat]),s.get("terrain_removed_m3",0.))+
            vformat(String(U"\n重算 %d 格 · 累计供水 %.3f m³\n移除积雪 %.2f · 地下水 %.2f m³"),
                s.get("edited_hydro_cells",0),s.get("hydro_column_supply_m3",0.),
                s.get("terrain_removed_snow_m3",0.),s.get("terrain_removed_subsurface_m3",0.))+
            vformat(String(U"\n暗河及腔体 %d · 连接口 %d · 管库 %.2f m³"),
                s.get("active_conduits",0),s.get("conduit_portals",0),s.get("conduit_current_m3",0.)));
    }
    const auto q=world->get_river_at(p.x,p.z);
    const String scope=q.get("dynamic_scope",String());
    lines.push_back(vformat(String(U"脚下 X %.1f  Z %.1f  ·  %s"),p.x,p.z,
        scope=="fine" ? String(U"窗内精细") : scope=="macro" ? String(U"窗外宏观") : String(U"窗外天然")));
    if (q.has("natural_bed") && q.has("bed") && q.has("depth") && q.has("current_speed_m_s")) {
        lines.push_back(vformat(String(U"原床 %.2f  ·  水力床 %.2f m"),q["natural_bed"],q["bed"]));
        lines.push_back(vformat(String(U"水深 %.3f m  ·  流速 %.3f m/s"),q["depth"],q["current_speed_m_s"]));
    } else lines.push_back(String(U"脚下无可用水文读数"));
    monitor->set_text(String("\n").join(lines));
    return true;
}

void HydroPanel::rebuild_list(const Dictionary &works) {
    while (list->get_child_count()) {
        Node *old=list->get_child(0);
        list->remove_child(old);
        old->queue_free();
    }
    list_revision=works["revision"];
    const Array sources=works["sources"],dams=works["dams"];
    if (sources.is_empty() && dams.is_empty()) label(list,String(U"暂无水工"));
    for (int i=0;i<sources.size();++i) {
        const Dictionary item=sources[i];
        const int64_t id=item["id"];
        const bool enabled=item["enabled"];
        auto *line=row(list);
        label(line,vformat(String(U"#%d %s"),id,double(item["flow_m3s"])<0 ? String(U"泵") : String(U"源")));
        auto *options=memnew(OptionButton);
        options->set_name(vformat("Flow%d",id));
        options->set_h_size_flags(SIZE_EXPAND_FILL);
        options->set_focus_mode(FOCUS_NONE);
        int selected=-1;
        for (int k=0;k<int(std::size(presets));++k) {
            options->add_item(vformat(String(U"%+d m³/s"),presets[k].flow));
            if (double(item["flow_m3s"])==presets[k].flow) selected=k;
        }
        if (selected<0) {
            selected=options->get_item_count();
            options->add_item(vformat(String(U"%.2f m³/s"),item["flow_m3s"]));
        }
        options->select(selected);
        options->connect("item_selected",Callable(this,"_select_flow").bind(id));
        line->add_child(options);
        button(line,vformat("Enable%d",id),enabled ? String(U"停用") : String(U"启用"),
               Callable(this,"set_source_enabled").bind(id,!enabled),false);
        button(line,vformat("Delete%d",id),String(U"删除"),Callable(this,"remove_source").bind(id),false);
    }
    for (int i=0;i<dams.size();++i) {
        const Dictionary item=dams[i];
        const int64_t id=item["id"];
        label(list,vformat(String(U"#%d 坝 · 长 %.0f m · 顶高 %.1f m · 开度 %.0f%%"),
            id,item["length_m"],item["crest_y_m"],100.*double(item["gate_open"])));
        auto *line=row(list);
        for (int percent:{0,25,50,100}) {
            const String text=percent==0 ? String(U"关闸 0%") : percent==50 ? String(U"半开 50%") :
                (percent==100 ? String(U"全开 100%") : String("25%"));
            auto *b=button(line,vformat("Gate%d_%d",id,percent),text,Callable(this,"set_gate").bind(id,percent*0.01));
            b->set_disabled(double(item["gate_open"])==percent*0.01);
        }
        button(line,vformat("RemoveDam%d",id),String(U"撤坝"),Callable(this,"remove_dam").bind(id));
    }
}

void HydroPanel::toggle_follow() {
    if (auto *world=active_world()) {
        world->set_dynamic_water_follow(!world->is_dynamic_water_follow());
        refresh();
    }
}

void HydroPanel::terrain_action(int action) {
    auto *world=active_world();
    auto *player=actor();
    if (!world || !player) return;
    if (!action) {
        cut_panel->set_visible(!cut_panel->is_visible());
        refresh();
        return;
    }
    const auto pose=placement(*world,*player);
    const double distance=position_mode->get_selected()==0 ? 32. : 0.;
    const double x=pose.position.x+distance*pose.forward.x,z=pose.position.z+distance*pose.forward.y;
    const int r=radius->get_selected_id(),w=hole_width->get_selected_id()/2;
    const auto file=vformat("user://macro-%d-%d.zmte",world->get_terrain_seed(),world->dynamic_water_island());
    bool ok=false;
    switch (action) {
        case 1: ok=world->macro_cut_bowl(x,z,r,depth->get_selected_id()); break;
        case 2: ok=world->macro_punch(x-w,z-w,x+w,z+w); break;
        case 3: ok=world->macro_clear_box(x-r,z-r,x+r,z+r); break;
        case 4: ok=world->macro_clear_all(); break;
        case 5: ok=world->save_macro_terrain_file(file); break;
        case 6: ok=world->load_macro_terrain_file(file); break;
    }
    const auto state=world->get_macro_terrain_stats();
    message(ok,ok ? vformat(String(U"改地 v%d · %d 块 · 重建 %.1f ms"),state["revision"],state["chunk_count"],
                                state["last_rebuild_ms"]) : String(state["last_error"]));
    refresh();
}

void HydroPanel::water_file(int action) {
    auto *world=active_world();
    if (!world) return;
    const bool ok=action==0 ? world->save_dynamic_water_file({}) :
                  action==1 ? world->load_dynamic_water_file({}) :
                  action==2 ? world->catchup_dynamic_water(60.) : world->clear_dynamic_water_file({});
    const auto s=world->get_dynamic_water_stats();
    message(ok,String(s[ok?"storage_status":"storage_error"]));
    list_revision=-1;
    refresh();
}

bool HydroPanel::move_window() {
    auto *world=active_world();
    auto *player=actor();
    if (!world || !player) return false;
    const auto p=placement(*world,*player).position;
    const auto s=world->get_dynamic_water_stats();
    if (world->get_island_at(p.x,p.z)!=int(s["island"]) || !std::isfinite(world->get_surface_height(p.x,p.z)))
        return message(false,String(U"移窗失败 · 当前位置不在当前动态水岛上。"));
    if (!world->set_dynamic_water_center(p.x,p.z)) return message(false,String(U"移窗失败 · 请检查落点和物理钟。"));
    return message(true,String(U"已请求将活跃窗移到脚下。"));
}

int64_t HydroPanel::add_source(int flow) {
    auto *world=active_world();
    auto *player=actor();
    if (!world || !player) return 0;
    const auto *p=preset(flow);
    if (!p) {message(false,String(U"请选择列表中的流量档。"));return 0;}
    const auto pose=placement(*world,*player);
    auto d=source_parameters(*p);
    d["x"]=pose.position.x;
    d["z"]=pose.position.z;
    d["yaw_rad"]=pose.yaw;
    d["ramp_s"]=flow>0 ? 0.5 : 0.;
    const auto id=world->add_dynamic_water_source(d);
    result(*world,id>0,vformat(String(U"已登记 #%d · %+d m³/s"),id,flow));
    return id;
}

bool HydroPanel::set_source_enabled(int64_t id,bool enabled) {
    auto *world=active_world();
    if (!world) return false;
    Dictionary d;
    d["enabled"]=enabled;
    return result(*world,world->update_dynamic_water_source(id,d),enabled ? String(U"水工已启用") : String(U"水工已停用"));
}

bool HydroPanel::set_source_flow(int64_t id,int flow) {
    auto *world=active_world();
    if (!world) return false;
    const auto *p=preset(flow);
    if (!p) return message(false,String(U"请选择列表中的流量档。"));
    auto d=source_parameters(*p);
    // 同时缩小出水面积时不能让旧大流量沿暂态斜坡进入新小足迹。
    d["ramp_s"]=0.;
    const bool accepted=world->update_dynamic_water_source(id,d);
    if (!accepted) list_revision=-1;
    return result(*world,accepted,vformat(String(U"#%d 已换至 %+d m³/s"),id,flow));
}

void HydroPanel::select_flow(int index,int64_t id) {
    if (index>=0 && index<int(std::size(presets))) set_source_flow(id,presets[index].flow);
}

bool HydroPanel::remove_source(int64_t id) {
    auto *world=active_world();
    return world && result(*world,world->remove_dynamic_water_source(id),String(U"已删除水源或抽水口"));
}

int64_t HydroPanel::add_dam() {
    auto *world=active_world();
    auto *player=actor();
    if (!world || !player) return 0;
    const auto p=placement(*world,*player);
    const double x=p.position.x+20.*p.forward.x,z=p.position.z+20.*p.forward.y;
    const auto reading=world->get_river_at(x,z);
    if (!bool(reading.get("dynamic_water",false)) || !bool(reading.get("land",false))) {
        message(false,String(U"筑坝失败 · 前方 20 米须在活跃窗内且有有效陆地床面。"));
        return 0;
    }
    Dictionary d;
    d["x"]=x; d["z"]=z;
    d["yaw_rad"]=p.yaw+Math_PI*0.5;
    d["length_m"]=length_m;
    d["thickness_m"]=4.;
    d["crest_y_m"]=double(reading["natural_bed"])+height_m;
    d["gate_open"]=0.;
    d["gate_width_m"]=12.;
    const auto id=world->add_dynamic_water_dam(d);
    result(*world,id>0,vformat(String(U"已登记 #%d 闭闸坝 · 长 %d m · 高 %d m"),id,length_m,height_m));
    return id;
}

bool HydroPanel::set_gate(int64_t id,double opening) {
    auto *world=active_world();
    if (!world) return false;
    Dictionary d;
    d["gate_open"]=opening;
    return result(*world,world->update_dynamic_water_dam(id,d),String(U"已提交闸门开度"));
}

bool HydroPanel::remove_dam(int64_t id) {
    auto *world=active_world();
    return world && result(*world,world->remove_dynamic_water_dam(id),String(U"已撤坝"));
}

bool HydroPanel::clear_works() {
    auto *world=active_world();
    return world && result(*world,world->clear_dynamic_water_works(),String(U"已清空全部水工"));
}
