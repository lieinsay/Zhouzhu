#include "hydro_view.h"
#include "dev_tools.h"
#include "interaction/player.h"
#include "maps/map_caption.h"
#include "terrain/dynamic_water_runtime.h"
#include "terrain/island_body_view.h"
#include "world/world.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <godot_cpp/classes/button.hpp>
#include <godot_cpp/classes/h_box_container.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/style_box_flat.hpp>
#include <godot_cpp/classes/theme.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/core/class_db.hpp>

using namespace godot;

namespace {
constexpr const char *keys[]={"vectors","grid","window","works","conduits"};
const Color ink(.9f,.95f,.96f),muted(.62f,.74f,.78f),mint(.41f,.92f,.83f);
const Color backdrop(.035f,.072f,.096f),panel(.058f,.111f,.14f),rule(.16f,.26f,.30f);
constexpr float top=58,bottom=78,sidebar=292,pitch=42;
Color depth_color(int i) {
    const auto &c=WaterMapLayer::heat_colors[i];
    return Color(c[0]/255.f,c[1]/255.f,c[2]/255.f);
}
Color speed_color(float speed) {
    return Color(.99f,.97f,.72f).lerp(Color(1.f,.45f,.26f),speed/(speed+2.f));
}
void arrow(Control &view,Vector2 p,Vector2 unit,float size,Color color) {
    const auto q=p+unit*size;
    const auto back=q-unit*6.f;
    const auto perp=Vector2(-unit.y,unit.x)*3.5f;
    view.draw_line(p,q,Color(.02f,.09f,.12f,color.a),3.5f,true);
    view.draw_line(p,q,color,1.65f,true);
    view.draw_colored_polygon(PackedVector2Array({q,back+perp,back-perp}),color);
}
Button *button(HBoxContainer *parent,const char *name,const String &caption,const Callable &action,bool toggle=false) {
    auto *b=memnew(Button);
    b->set_name(name);
    b->set_text(caption);
    b->set_toggle_mode(toggle);
    b->set_focus_mode(Control::FOCUS_NONE);
    b->set_custom_minimum_size(Vector2(0,32));
    for (const auto *kind:{"normal","hover","pressed","hover_pressed"}) {
        Ref<StyleBoxFlat> box;
        box.instantiate();
        const bool selected=String(kind).contains("pressed");
        box->set_bg_color(selected ? Color(.1f,.31f,.31f) : String(kind)=="hover" ? rule : Color(.11f,.19f,.23f));
        box->set_corner_radius_all(5);
        box->set_content_margin_all(8);
        b->add_theme_stylebox_override(kind,box);
    }
    b->add_theme_color_override("font_pressed_color",mint);
    b->connect(toggle?"toggled":"pressed",action);
    parent->add_child(b);
    return b;
}
} // namespace

void HydroView::_bind_methods() {
    ClassDB::bind_method(D_METHOD("get_stats"),&HydroView::get_stats);
    ClassDB::bind_method(D_METHOD("get_arrow_samples"),&HydroView::get_arrow_samples);
    ClassDB::bind_method(D_METHOD("get_probe_reading","x","z"),&HydroView::get_probe_reading);
    ClassDB::bind_method(D_METHOD("world_to_screen","x","z"),&HydroView::world_to_screen);
    ClassDB::bind_method(D_METHOD("screen_to_world","position"),&HydroView::screen_to_world);
    ClassDB::bind_method(D_METHOD("look_at_world","x","z","meters_across"),&HydroView::look_at_world);
    ClassDB::bind_method(D_METHOD("set_layer_visible","key","visible"),&HydroView::set_layer_visible);
    ClassDB::bind_method(D_METHOD("_navigate","action"),&HydroView::navigate);
    ClassDB::bind_method(D_METHOD("_toggle","visible","key"),&HydroView::toggle);
}

void HydroView::build(DevTools *tools) {
    set_name("HydroView");
    set_anchors_and_offsets_preset(PRESET_FULL_RECT);
    set_texture_filter(TEXTURE_FILTER_LINEAR);
    set_mouse_filter(MOUSE_FILTER_STOP);
    Ref<Theme> theme;
    theme.instantiate();
    const Ref<Font> font=ResourceLoader::get_singleton()->load("res://art/hud_font.tres");
    if (font.is_valid()) theme->set_default_font(font);
    theme->set_default_font_size(14);
    set_theme(theme);
    auto *bar=memnew(HBoxContainer);
    bar->set_name("Toolbar");
    add_child(bar);
    bar->set_anchors_preset(PRESET_TOP_WIDE);
    bar->set_offset(SIDE_LEFT,156);
    bar->set_offset(SIDE_RIGHT,-16);
    bar->set_offset(SIDE_TOP,10);
    bar->add_theme_constant_override("separation",6);
    const auto nav=Callable(this,"_navigate");
    button(bar,"Player",String(U"居中玩家"),nav.bind(0));
    button(bar,"Window",String(U"居中活跃窗"),nav.bind(1));
    button(bar,"Overview",String(U"全岛概览"),nav.bind(2));
    bar->add_spacer(false);
    const char32_t *titles[]={U"流向矢量",U"宏块网格",U"活跃窗",U"水工标记",U"地下通路"};
    for (size_t i=0;i<layers.size();++i)
        button(bar,keys[i],String(titles[i]),Callable(this,"_toggle").bind(String(keys[i])),true)->set_pressed_no_signal(layers[i]);
    bar->add_spacer(false);
    button(bar,"Close",String(U"关闭 · F10"),Callable(tools,"set_hydro_view_open").bind(false));
}

GroupWorld *HydroView::host() const { return Object::cast_to<GroupWorld>(ObjectDB::get_instance(world_id)); }

void HydroView::attach(GroupWorld *world,Player *player) {
    dragging=false;
    if (!world || !player) {
        hide();
        world_id=player_id=ObjectID();
        terrain.unref();
        previous_refreshes+=int64_t(water.stats()["refreshes"]);
        water.clear();
        arrows.clear();
        telemetry.clear();
        summary=probe=String();
        sources=pumps=dams=disabled=fine_arrows=macro_arrows=0;
        return;
    }
    world_id=world->get_instance_id();
    player_id=player->get_instance_id();
    last_summary=0;
    build_terrain(*world);
    show();
    hover=canvas().get_center();
    refresh();
    navigate(1);
}

Rect2 HydroView::canvas() const {
    return Rect2(0,top,std::max(1.f,get_size().x-sidebar),std::max(1.f,get_size().y-top-bottom));
}

Vector2 HydroView::world_to_screen(double x,double z) const {
    return canvas().get_center()+(Vector2(real_t(x),real_t(z))-center)*real_t(scale);
}
Vector2 HydroView::screen_to_world(Vector2 p) const {
    return center+(p-canvas().get_center())/real_t(scale);
}
void HydroView::look_at_world(double x,double z,double across) {
    if (!std::isfinite(x+z+across)) return;
    center=Vector2(real_t(x),real_t(z));
    if (across>0) scale=std::clamp(canvas().size.x/across,.0001,16.);
    update_arrows();
    update_probe();
    queue_redraw();
}
void HydroView::navigate(int action) {
    const auto &s=water.sample();
    if (action==2) {
        const auto size=canvas().size;
        const auto p=island_bounds.get_center();
        look_at_world(p.x,p.y,1.08*std::max(island_bounds.size.x,island_bounds.size.y*size.x/size.y));
    } else if (action==1 && s) look_at_world(s->grid.west_m+256,s->grid.north_m+256,1152);
    else look_at_world(player_pos.x,player_pos.y,1152);
}
void HydroView::set_layer_visible(const String &key,bool visible) {
    for (size_t i=0;i<layers.size();++i) if (key==keys[i]) {
        layers[i]=visible;
        if (auto *b=Object::cast_to<Button>(get_node_or_null(NodePath("Toolbar/"+key))))
            b->set_pressed_no_signal(visible);
        if (!i) update_arrows();
        queue_redraw();
        return;
    }
}

void HydroView::_gui_input(const Ref<InputEvent> &event) {
    const Ref<InputEventMouseButton> b=event;
    const Ref<InputEventMouseMotion> m=event;
    if (b.is_valid()) {
        hover=b->get_position();
        const auto key=b->get_button_index();
        if (key==MOUSE_BUTTON_RIGHT || key==MOUSE_BUTTON_MIDDLE)
            dragging=b->is_pressed() && canvas().has_point(hover);
        if (b->is_pressed() && canvas().has_point(hover) &&
                (key==MOUSE_BUTTON_WHEEL_UP || key==MOUSE_BUTTON_WHEEL_DOWN)) {
            const auto before=screen_to_world(hover);
            scale=std::clamp(scale*(key==MOUSE_BUTTON_WHEEL_UP?1.25:.8),.0001,16.);
            center+=before-screen_to_world(hover);
            update_arrows();
        }
    } else if (m.is_valid()) {
        hover=m->get_position();
        if (dragging) {
            center-=m->get_relative()/real_t(scale);
            update_arrows();
        }
    } else return;
    update_probe();
    queue_redraw();
    accept_event();
}

void HydroView::build_terrain(const GroupWorld &world) {
    const auto &g=world.get_grid();
    const int island=world.dynamic_water_island();
    int x0=g.cols,x1=0,z0=g.rows,z1=0;
    float lo=1.e9f,hi=-1.e9f;
    for (int j=0;j<g.rows;++j) for (int i=0;i<g.cols;++i) {
        const auto k=g.index(j,i);
        if (g.island[k]!=island || g.shore[k]<=0) continue;
        x0=std::min(x0,i);z0=std::min(z0,j);x1=std::max(x1,i);z1=std::max(z1,j);
        lo=std::min(lo,g.height[k]);hi=std::max(hi,g.height[k]);
    }
    if (x0>x1 || z0>z1) return;
    const int width=x1-x0+1,height=z1-z0+1;
    island_bounds=Rect2(real_t(g.min_x()+x0*g.res),real_t(g.min_z()+z0*g.res),real_t(width*g.res),real_t(height*g.res));
    PackedByteArray bytes;
    bytes.resize(int64_t(width)*height*4);
    bytes.fill(0);
    auto *p=bytes.ptrw();
    for (int j=z0;j<=z1;++j) for (int i=x0;i<=x1;++i) {
        const auto k=g.index(j,i);
        if (g.island[k]!=island || g.shore[k]<=0) continue;
        const auto height_fraction=(g.height[k]-lo)/std::max(1.f,hi-lo);
        const auto shade=std::clamp((g.height[k]-g.height[g.index(std::max(0,j-1),std::max(0,i-1))])/float(g.res),-1.f,1.f);
        auto *c=p+4*((j-z0)*width+i-x0);
        c[0]=uint8_t(38+48*height_fraction+16*shade);
        c[1]=uint8_t(62+43*height_fraction+18*shade);
        c[2]=uint8_t(68+37*height_fraction+19*shade);
        c[3]=255;
    }
    terrain=ImageTexture::create_from_image(Image::create_from_data(width,height,false,Image::FORMAT_RGBA8,bytes));
}

bool HydroView::refresh() {
    if (!is_visible_in_tree()) return false;
    auto *world=host();
    auto *player=Object::cast_to<Player>(ObjectDB::get_instance(player_id));
    if (!world || !world->is_inside_tree() || !player || !player->is_inside_tree() || !world->has_dynamic_water()) return false;
    const auto pos=world->to_local(player->get_global_position());
    const auto facing=world->get_global_basis().inverse().xform(
        Basis(Vector3(0,1,0),real_t(player->get_look_yaw())).xform(Vector3(0,0,-1)));
    const Vector2 here(pos.x,pos.z),forward=Vector2(facing.x,facing.z).normalized();
    const bool moved=here!=player_pos || forward!=heading;
    player_pos=here;
    heading=forward;
    const bool changed=water.refresh(world->water_frame());
    const bool fast=world->is_dynamic_water_follow()!=follow;
    const auto now=Time::get_singleton()->get_ticks_usec();
    if (changed || fast || !last_summary || now-last_summary>=300000) {
        follow=world->is_dynamic_water_follow();
        last_summary=now;
        update_summary(*world);
        if (changed) update_arrows();
        update_probe();
        queue_redraw();
    } else if (moved) queue_redraw();
    return true;
}

void HydroView::update_summary(const GroupWorld &world) {
    telemetry=world.get_dynamic_water_stats();
    const auto &d=telemetry;
    const auto &frame=water.sample();
    sources=pumps=disabled=dams=0;
    if (!frame) {
        summary=bool(d["steady_building"]) ? String(U"正在预热天然水情") : String(U"等待首个水动力窗口");
        return;
    }
    if (const auto works=frame->macro.works()) {
        for (const auto &[id,s]:works->sources) {
            if (s.flow_m3s<0) ++pumps; else ++sources;
            disabled+=!s.enabled;
        }
        dams=int(works->dams.size());
    }
    const auto &a=frame->island;
    const double relative=std::abs(a.residual_m3())/std::max(1.,a.initial_m3+a.hydro_supply_m3+
        a.artificial_in_m3+a.pumped_m3+a.rim_outflow_m3);
    telemetry["relative_residual"]=relative;
    char residual[32];
    std::snprintf(residual,sizeof(residual),"%.3e",relative);
    const String status=bool(d["steady_building"])?String(U"预热中"):
        bool(d["waiting_for_tiles"])?String(U"等待分块"):frame->steady_dormant?String(U"稳态休眠"):
        frame->steady_reference?String(U"天然预热帧"):String(U"活跃");
    PackedStringArray lines;
    lines.push_back(vformat(String(U"物理钟    目标 ×%.1f    实际 ×%.2f"),d["target_rate"],d["actual_rate"]));
    lines.push_back(vformat(String(U"历日 %.5f    模拟 %.2f s"),frame->calendar_day,frame->sim_time_s));
    lines.push_back(vformat(String(U"%s    休眠 %d    预热 %.1f s"),status,d["steady_dormant_tiles"],d["steady_relaxation_s"]));
    lines.push_back(vformat(String(U"总库存    %.2f m³"),a.current_m3));
    lines.push_back(vformat(String(U"精细    %.2f m³"),a.fine_current_m3));
    lines.push_back(vformat(String(U"宏观    %.2f m³"),a.macro_current_m3));
    lines.push_back(vformat(String(U"A0 天然供水    %.2f m³"),a.hydro_supply_m3));
    lines.push_back(vformat(String(U"人工注入    %.2f m³"),a.artificial_in_m3));
    lines.push_back(vformat(String(U"实际抽排    %.2f m³"),a.pumped_m3));
    lines.push_back(vformat(String(U"岛缘外排    %.2f m³"),a.rim_outflow_m3));
    lines.push_back(String(U"归一化残差    ")+String::utf8(residual));
    lines.push_back(vformat(String(U"负深 %d   非有限 %d   钳位 %.3f m³"),d["negative_depth_events"],d["nan_inf_events"],d["clamped_volume_m3"]));
    lines.push_back(vformat(String(U"宏块 %d   缓存 %.2f MiB"),int64_t(frame->macro_tiles_loaded),frame->macro_cache_bytes/1048576.));
    lines.push_back(vformat(String(U"水源 %d    抽排 %d    临时坝 %d"),sources,pumps,dams));
    summary=String("\n").join(lines);
}

Dictionary HydroView::get_probe_reading(double x,double z) const {
    Dictionary out;
    const auto *world=host();
    if (!world || !std::isfinite(x+z)) return out;
    out=world->get_river_at(x,z);
    if (!out.has("depth") || !out.has("natural_bed")) return {};
    const String scope=out.get("dynamic_scope","natural");
    const String name=scope=="fine"?String(U"窗内精细"):scope=="macro"?String(U"窗外宏观"):String(U"天然水情");
    out["dynamic_water"]=out.get("dynamic_water",false);
    out["dynamic_scope"]=scope;
    out["natural_bed_m"]=out["natural_bed"];
    out["bed_m"]=out["bed"];
    out["level_m"]=out["level"];
    out["depth_m"]=out["depth"];
    out["label"]=vformat(String(U"X %.2f   Z %.2f · %s · 原生床高 %.3f m · 当前床高 %.3f m · 水位 %.3f m"),
        x,z,name,out["natural_bed"],out["bed"],out["level"])+
        vformat(String(U" · 水深 %.3f m · 流速 %.3f m/s (vx %.3f, vz %.3f) · 历日 %.6f"),
                out["depth"],out["current_speed_m_s"],out["current_x_m_s"],out["current_z_m_s"],out["source_calendar_day"]);
    return out;
}

void HydroView::update_probe() {
    if (!canvas().has_point(hover)) {
        probe=String(U"滚轮缩放 · 右键或中键拖动 · 悬停查看水柱");
        return;
    }
    const auto at=screen_to_world(hover);
    const auto q=get_probe_reading(at.x,at.y);
    probe=q.get("label",vformat(String(U"X %.2f   Z %.2f · 云海或暂无水情"),at.x,at.y));
}

void HydroView::update_arrows() {
    arrows.clear();
    fine_arrows=macro_arrows=0;
    min_arrow_speed=0;
    const auto &frame=water.sample();
    if (!layers[0] || !frame) return;
    // 每个屏幕格按局部湿面积 × 水深（过流权重）求主槽加权平均流向，再选取与平均流向最吻合的主槽真实湿格，
    // 彻底抑制岸边极浅高速横刺箭头，同时保持点位与实际水流读数严格同源。
    const auto area=canvas();
    const int cols=int(std::ceil(area.size.x/pitch)),rows=int(std::ceil(area.size.y/pitch));
    const size_t total=size_t(cols)*size_t(rows);
    struct Bin {
        double sum_w=0.,sum_vx=0.,sum_vz=0.,sum_x=0.,sum_y=0.;
        float max_depth=0.f;
        int count=0;
        bool has_fine=false;
    };
    struct Candidate {
        size_t key;
        Vector2 p;
        float vx,vz,speed,depth;
        bool inside;
    };
    std::vector<Bin> bins(total);
    std::vector<Candidate> candidates;
    candidates.reserve(4096);

    const auto push=[&](double x,double z,double vx,double vz,double depth,double cell_area,bool inside) {
        const auto p=area.get_center()+(Vector2(real_t(x),real_t(z))-center)*real_t(scale);
        if (!area.has_point(p)) return;
        const auto cell=(p-area.position)/pitch;
        const int gx=int(cell.x),gy=int(cell.y);
        if (gx<0 || gy<0 || gx>=cols || gy>=rows) return;
        const size_t key=size_t(gy)*size_t(cols)+size_t(gx);
        const auto speed=std::hypot(vx,vz);
        if (speed<WaterMapLayer::min_speed) return;
        auto &bin=bins[key];
        if (!inside && bin.has_fine) return;
        if (inside && !bin.has_fine) {
            bin={};
            bin.has_fine=true;
        }
        const double w=cell_area*std::max(.08,depth);
        bin.sum_w+=w;
        bin.sum_vx+=w*vx;
        bin.sum_vz+=w*vz;
        bin.sum_x+=w*double(p.x);
        bin.sum_y+=w*double(p.y);
        bin.max_depth=std::max(bin.max_depth,float(depth));
        ++bin.count;
        candidates.push_back({key,p,float(vx),float(vz),float(speed),float(depth),inside});
    };

    const auto &s=*frame;
    for (int k=0;k<256*256;++k) {
        if (!s.land[k] || s.depth_m[k]<ISLAND_BODY_WET_DEPTH_M) continue;
        // 过滤孤立单格极浅岸边溅流，避免孤点拉偏局部主槽流向。
        if (s.depth_m[k]<.25) {
            const int ix=k%256,iz=k/256;
            int wet_nb=0;
            if (ix>0 && s.land[k-1] && s.depth_m[k-1]>=ISLAND_BODY_WET_DEPTH_M) ++wet_nb;
            if (ix<255 && s.land[k+1] && s.depth_m[k+1]>=ISLAND_BODY_WET_DEPTH_M) ++wet_nb;
            if (iz>0 && s.land[k-256] && s.depth_m[k-256]>=ISLAND_BODY_WET_DEPTH_M) ++wet_nb;
            if (iz<255 && s.land[k+256] && s.depth_m[k+256]>=ISLAND_BODY_WET_DEPTH_M) ++wet_nb;
            if (wet_nb==0) continue;
        }
        push(s.grid.west_m+2*(k%256)+1,s.grid.north_m+2*(k/256)+1,s.vx_m_s[k],s.vz_m_s[k],s.depth_m[k],4.,true);
    }
    for (const auto &v:water.currents()) push(v.x,v.z,v.vx,v.vz,v.depth,64.,false);

    std::vector<Arrow> chosen(total);
    std::vector<double> best_score(total,1.e30);
    std::vector<bool> chosen_fine(total,false);

    for (const auto &c:candidates) {
        const auto &bin=bins[c.key];
        if (bin.sum_w<=0. || (bin.has_fine && !c.inside)) continue;
        // 仅擦到几格极浅陡岸边沿的屏幕格不放离河横刺箭头，主槽邻格已承担河道流向表达。
        if (bin.has_fine && bin.count<4 && bin.max_depth<.45f) continue;
        const double mean_vx=bin.sum_vx/bin.sum_w,mean_vz=bin.sum_vz/bin.sum_w;
        const double mean_speed=std::hypot(mean_vx,mean_vz);
        if (mean_speed<WaterMapLayer::min_speed) continue;
        const double mean_ux=mean_vx/mean_speed,mean_uz=mean_vz/mean_speed;
        const double align=(double(c.vx)*mean_ux+double(c.vz)*mean_uz)/double(c.speed);
        if (align<.60) continue;
        const double dv=std::hypot(double(c.vx)-mean_vx,double(c.vz)-mean_vz)/std::max(.25,mean_speed);
        const double depth_ratio=double(c.depth)/std::max(.1,double(bin.max_depth));
        const double depth_pen=depth_ratio<.4 ? 2.5 : (1.-depth_ratio)*.45;
        const double cx=bin.sum_x/bin.sum_w,cy=bin.sum_y/bin.sum_w;
        const double dist_pen=std::hypot(double(c.p.x)-cx,double(c.p.y)-cy)/double(pitch)*.35;
        const double score=dv+depth_pen+dist_pen;
        if (score<best_score[c.key]) {
            best_score[c.key]=score;
            chosen[c.key]={c.p,Vector2(c.vx/c.speed,c.vz/c.speed),c.speed};
            chosen_fine[c.key]=c.inside;
        }
    }

    for (size_t k=0;k<chosen.size();++k) if (chosen[k].speed>0) {
        if (chosen_fine[k]) ++fine_arrows; else ++macro_arrows;
        if (arrows.empty() || min_arrow_speed>chosen[k].speed) min_arrow_speed=chosen[k].speed;
        arrows.push_back(chosen[k]);
    }
}

Array HydroView::get_arrow_samples() const {
    Array samples;
    for (const auto &a:arrows) {
        Dictionary d;
        d["position"]=screen_to_world(a.p);
        d["velocity"]=a.unit*a.speed;
        samples.push_back(d);
    }
    return samples;
}

Dictionary HydroView::get_stats() const {
    auto d=water.stats();
    d["refreshes"]=previous_refreshes+int64_t(d["refreshes"]);
    d["summary"]=summary;d["telemetry"]=telemetry.duplicate();
    d["probe"]=probe;d["probe_width"]=probe_width;d["probe_longest"]=probe_longest;d["probe_lines"]=probe_lines;
    d["arrow_count"]=int64_t(arrows.size());d["fine_arrows"]=fine_arrows;d["macro_arrows"]=macro_arrows;
    d["min_arrow_speed"]=min_arrow_speed;
    d["sources"]=sources;d["pumps"]=pumps;d["dams"]=dams;d["disabled_sources"]=disabled;
    d["work_markers"]=layers[3]?sources+pumps+dams:0;
    d["grid_boxes"]=layers[1]?int64_t(water.pages().size()):0;
    d["window_outline"]=layers[2] && bool(water.sample());
    d["terrain_ready"]=terrain.is_valid();
    d["follow"]=follow;
    d["center"]=center;d["pixels_per_m"]=scale;
    for (size_t i=0;i<layers.size();++i) d[keys[i]]=layers[i];
    int points=0,segments=0;
    if (layers[4] && water.sample()) for (const auto &[id,c]:water.sample()->macro.conduits().active) {
        points+=int(c.portals.size());
        segments+=int(c.path->size())-1;
    }
    d["conduit_markers"]=points;
    d["conduit_segments"]=segments;
    return d;
}
void HydroView::draw_conduits() {
    const auto &frame=water.sample();
    if (!frame) return;
    const auto rect=canvas();
    for (const auto &[id,c]:frame->macro.conduits().active) {
        const auto &path=*c.path;
        for (size_t i=1;i<path.size();++i) {
            const auto a=world_to_screen(path[i-1].x,path[i-1].z),b=world_to_screen(path[i].x,path[i].z);
            if (rect.has_point(a) || rect.has_point(b)) draw_line(a,b,Color(.82f,.65f,1.f,.85f),2.f,true);
        }
        for (const auto &p:c.portals) {
            const auto pos=world_to_screen(p.x,p.z);
            if (!rect.has_point(pos)) continue;
            const Color color=p.drain?Color(1.f,.48f,.28f):p.flow_m3s>0?Color(.55f,.8f,1.f):mint;
            draw_circle(pos,6.f,backdrop);
            draw_arc(pos,5.f,0,6.2831853f,20,color,2.f,true);
            if (scale>.08) {
                const String type=p.type==swe::PortalType::cut?String(U"断口"):
                    p.type==swe::PortalType::spring?String(U"返泉"):String(U"落水");
                draw_string(get_theme_default_font(),pos+Vector2(8,-6),
                    vformat(String(U"%s %d  %+.3f m³/s"),type,id,p.flow_m3s),HORIZONTAL_ALIGNMENT_LEFT,-1,13,color);
            }
        }
    }
}
void HydroView::draw_works() {
    const auto &s=water.sample();
    const auto works=s?s->macro.works():nullptr;
    if (!works) return;
    const auto font=get_theme_default_font();
    const auto tag=[&](Vector2 p,const String &label,const Color &color) {
        const float width=font->get_string_size(label,HORIZONTAL_ALIGNMENT_LEFT,-1,13).x;
        p.x=std::clamp(p.x,6.f,std::max(6.f,canvas().size.x-width-8.f));
        p.y=std::clamp(p.y,top+18,std::max(top+18,get_size().y-bottom-7));
        draw_rect(Rect2(p.x-4,p.y-15,width+8,20),Color(.02f,.07f,.095f,.93f));
        draw_string(font,p,label,HORIZONTAL_ALIGNMENT_LEFT,-1,13,color);
    };
    for (const auto &[id,d]:works->dams) {
        const Vector2 p=world_to_screen(d.x,d.z),u(real_t(std::cos(d.yaw_rad)),real_t(std::sin(d.yaw_rad)));
        const auto half=u*real_t(.5*d.length_m*scale),gate=u*real_t(.5*d.gate_width_m*scale);
        if (!canvas().grow(half.length()+5).has_point(p)) continue;
        const Color gold(1.f,.73f,.26f);
        draw_line(p-half,p+half,backdrop,7,true);
        draw_line(p-half,p-gate,gold,4,true);
        draw_line(p+gate,p+half,gold,4,true);
        // 平面上保持登记的闸宽，颜色表示竖向开启比例。
        draw_line(p-gate,p+gate,gold.lerp(mint,real_t(d.gate_open)),3,true);
        draw_circle(p-gate,3.f,ink);
        draw_circle(p+gate,3.f,ink);
        tag(p+half+Vector2(6,-8),vformat(String(U"坝 #%d · 闸 %d%%"),int64_t(id),int(std::lround(100*d.gate_open))),gold);
    }
    for (const auto &[id,q]:works->sources) {
        const auto p=world_to_screen(q.x,q.z);
        if (!canvas().has_point(p)) continue;
        const bool pump=q.flow_m3s<0;
        Color color=pump?Color(1.f,.48f,.45f):mint;
        if (!q.enabled) color.a=.4f;
        draw_circle(p,7,backdrop);
        draw_arc(p,6,0,6.2831853f,28,color,2.5f,true);
        draw_line(p-Vector2(3,0),p+Vector2(3,0),color,1.5f);
        if (!pump) {
            draw_line(p-Vector2(0,3),p+Vector2(0,3),color,1.5f);
            const Vector2 dir(real_t(std::cos(q.yaw_rad)),real_t(std::sin(q.yaw_rad)));
            arrow(*this,p+dir*8,dir,23,color);
        }
        const String kind=pump?String(U"抽排"):String(U"注水");
        tag(p+Vector2(11,pump?24:-11),vformat(String(U"%s #%d  %s%.1f m³/s"),kind,int64_t(id),
            pump?String():String("+"),q.flow_m3s)+(q.enabled?String():String(U" 停用")),color);
    }
}

void HydroView::draw_readouts() {
    const Vector2 size=get_size();
    const auto font=get_theme_default_font();
    const float left=size.x-sidebar,x=left+18;
    const auto text=[&](float u,float v,const String &t,int px,Color c) {
        draw_string(font,Vector2(u,v),t,HORIZONTAL_ALIGNMENT_LEFT,-1,px,c);
    };
    draw_rect(Rect2(0,0,size.x,top),panel);
    draw_line(Vector2(0,top-1),Vector2(size.x,top-1),rule);
    text(16,36,String(U"全局水流图"),20,ink);
    draw_rect(Rect2(left,top,sidebar,canvas().size.y),panel);
    draw_line(Vector2(left,top),Vector2(left,size.y-bottom),rule);
    text(x,top+30,String(U"全岛水账"),18,ink);
    text(x+165,top+29,follow?String(U"跟随玩家"):String(U"锁定窗口"),14,mint);
    const auto lines=summary.split("\n");
    const float line=std::clamp((canvas().size.y-218)/14.f,16.f,24.f);
    float y=top+56;
    for (int i=0;i<lines.size();++i) {
        int pixels=14;
        while (pixels>10 && font->get_string_size(lines[i],HORIZONTAL_ALIGNMENT_LEFT,-1,pixels).x>sidebar-32) --pixels;
        text(x,y,lines[i],pixels,i==3?mint:ink);
        y+=line;
        if (i==2 || i==10) {
            draw_line(Vector2(x,y-12),Vector2(size.x-18,y-12),rule);
            y+=6;
        }
    }
    y=size.y-bottom-124;
    text(x,y,String(U"水深  /  m"),14,ink);
    for (int k=0;k<5;++k) {
        const auto u=x+50*k;
        draw_rect(Rect2(u,y+9,49,10),depth_color(k));
        text(u,y+37,String::num(WaterMapLayer::depth_edges[k],2)+(k==4?"+":""),13,muted);
    }
    text(x,y+66,String(U"流速  /  m/s"),14,ink);
    for (int k=0;k<3;++k) {
        const float speed=k==0?.05f:k==1?1.f:5.f;
        const float u=x+85*k;
        arrow(*this,Vector2(u,y+87),Vector2(1,0),11+20*speed/(speed+2),speed_color(speed));
        text(u+34,y+92,String::num(speed,2),13,muted);
    }
    text(x,y+115,String(U"着色范围为已接管水域"),13,muted);
    draw_rect(Rect2(0,size.y-bottom,size.x,bottom),panel);
    draw_line(Vector2(0,size.y-bottom),Vector2(size.x,size.y-bottom),rule);
    text(15,size.y-bottom+22,String(U"只读探针    滚轮缩放   ·   右键或中键平移   ·   Esc 关闭"),13,mint);
    const MapCaption caption(font,probe,size.x-32,15);
    probe_width=caption.width;
    probe_longest=caption.longest;
    probe_lines=int(caption.lines.size());
    y=size.y-bottom+45;
    for (const auto &part:caption.lines) {
        draw_string(font,Vector2(16,y),part,HORIZONTAL_ALIGNMENT_LEFT,caption.width,15,ink);
        y+=21;
    }
}

void HydroView::_notification(int what) {
    if (what==NOTIFICATION_RESIZED && is_visible_in_tree()) {
        update_arrows();
        queue_redraw();
    }
    if (what!=NOTIFICATION_DRAW || !is_visible_in_tree()) return;
    draw_rect(Rect2(Vector2(),get_size()),backdrop);
    if (terrain.is_valid()) draw_texture_rect(terrain,Rect2(world_to_screen(island_bounds.position.x,island_bounds.position.y),
                                                            island_bounds.size*real_t(scale)),false);
    const auto bounds=[&](const WaterMapLayer::Page &p) {
        return Rect2(world_to_screen(p.x,p.z),Vector2(512,512)*real_t(scale));
    };
    for (const auto &[id,page]:water.pages()) {
        const auto r=bounds(page);
        if (canvas().intersects(r)) draw_texture_rect(page.texture,r,false);
    }
    if (water.patch().texture.is_valid()) draw_texture_rect(water.patch().texture,bounds(water.patch()),false);
    if (layers[1]) for (const auto &[id,page]:water.pages()) {
        const auto r=bounds(page);
        if (canvas().intersects(r)) draw_rect(r,Color(.73f,.86f,.91f,.37f),false,1.f);
    }
    for (const auto &a:arrows) {
        const float length=11+20*a.speed/(a.speed+2);
        arrow(*this,a.p-a.unit*(length*.5f),a.unit,length,speed_color(a.speed));
    }
    if (layers[2] && water.sample()) {
        const Rect2 r=bounds(water.patch());
        draw_rect(r,mint,false,2.f);
        draw_string(get_theme_default_font(),r.position+Vector2(0,-7),
                    follow?String(U"512 m · 跟随"):String(U"512 m · 锁窗"),HORIZONTAL_ALIGNMENT_LEFT,-1,14,mint);
    }
    if (layers[4]) draw_conduits();
    if (layers[3]) draw_works();
    const auto me=world_to_screen(player_pos.x,player_pos.y);
    if (canvas().has_point(me)) {
        draw_circle(me,7,backdrop);
        draw_circle(me,4,ink);
        arrow(*this,me,heading,19,ink);
    }
    draw_readouts();
}
