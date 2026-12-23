#include "world_map.h"
#include "map_caption.h"

#include <algorithm>
#include <cmath>

#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/object.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>

#include "resources/deposit_kinds.h"
#include "map_image.h"
#include "terrain/watershed_view.h"
#include "terrain/island_body_view.h"
#include "terrain/dynamic_water_runtime.h"
#include "world/world.h"

using namespace godot;

namespace {

const Color BACKDROP(0.05f, 0.06f, 0.09f, 0.94f);
const Color TEXT(0.95f, 0.92f, 0.82f);
const Color TEXT_DIM(0.66f, 0.66f, 0.62f);
const Color OUTLINE(0, 0, 0, 0.9f);
const Color SEAT(0.95f, 0.35f, 0.25f);
const Color VILLAGE(0.98f, 0.86f, 0.55f);
const Color DOCK(0.45f, 0.75f, 0.98f);
const Color DOCK_OFF(0.45f, 0.47f, 0.50f); // 靠不了的码头
const Color DESTINATION(1.0f, 0.82f, 0.25f);
const Color BUILT_RING(1.0f, 1.0f, 1.0f);
const Color PLAYER(1.0f, 1.0f, 1.0f);
const Color PLAYER_EDGE(0.85f, 0.15f, 0.1f);
const Color LAYER_ON(1.0f, 0.86f, 0.4f);

constexpr double ZOOM_MIN = 0.3; // 屏幕像素 / 底图像素（一底图像素 = 100 m）
constexpr double ZOOM_MAX = 60.0;
constexpr double VILLAGE_NAMES_ZOOM = 5.0; // 放到这么大才写村名
constexpr double DOCKS_ZOOM = 2.0;
constexpr double RESOURCES_ZOOM = 1.5; // 放到这么大才画资源点
constexpr double LANDMARKS_ZOOM = 3.0; // 泉眼、洞穴
constexpr double RESOURCE_NAMES_ZOOM = 9.0; // 写资源点的名字
constexpr real_t HOVER_PICK_PX = 9.0f; // 悬停离标记这么近就读出它的名字

String to_godot(const std::string &p_text) {
    return String::utf8(p_text.c_str());
}

std::string to_std(const String &p_text) {
    return std::string(p_text.utf8().get_data());
}

Ref<ArrayMesh> make_water_map_mesh(const WorldGrid &grid, const skyisle::island::WatershedGeometry &source) {
    PackedVector2Array points;
    PackedColorArray colors;
    std::vector<skyisle::island::WaterBedFace> clipped;
    for (const auto &face : source.faces) {
        clipped.clear();
        append_watershed_map_water(face, clipped);
        for (const auto &part : clipped) {
            const Color color = part.kind==2 ? (part.small_basin ? Color(.49f,.61f,.76f) : Color(.33f,.56f,.91f)) :
                    (part.channel_flow ? Color(.22f,.87f,.85f) : Color(.70f,.73f,.74f));
            for (const auto &vertex : part.v) {
                double u, v;
                world_to_map(grid, vertex.x, vertex.z, u, v);
                points.push_back(Vector2(real_t(u), real_t(v)));
                colors.push_back(color);
            }
        }
    }
    Ref<ArrayMesh> mesh;
    if (!points.is_empty()) {
        Array arrays;
        arrays.resize(Mesh::ARRAY_MAX);
        arrays[Mesh::ARRAY_VERTEX] = points;
        arrays[Mesh::ARRAY_COLOR] = colors;
        mesh.instantiate();
        mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);
    }
    return mesh;
}

Ref<ImageTexture> map_texture(const MapImage &img) {
    if (img.rgba.empty()) return {};
    PackedByteArray bytes;
    bytes.resize(int64_t(img.rgba.size()));
    std::copy(img.rgba.begin(),img.rgba.end(),bytes.ptrw());
    return ImageTexture::create_from_image(Image::create_from_data(img.width,img.height,false,Image::FORMAT_RGBA8,bytes));
}

struct BodyMapResult : JobResult {
    uint64_t revision=0;
    int island=-1;
    RiverChunkKey key;
    IslandMapImage ground;
    IslandBodyWaterMesh water;
};

Ref<ArrayMesh> make_body_map_water(const WorldGrid &grid,const BodyMapResult &result) {
    PackedVector2Array points;
    PackedColorArray colors;
    PackedInt32Array indices;
    const double x0=result.key.ix*512.,z0=result.key.iz*512.;
    const Color river(.22f,.87f,.85f),lake(.33f,.56f,.91f);
    for (const auto &p:result.water.vertices) {
        double u,v;
        world_to_map(grid,x0+p.x,z0+p.z,u,v);
        points.push_back(Vector2(real_t(u),real_t(v)));
        colors.push_back(river.lerp(lake,p.lake_blend));
    }
    for (int i:result.water.indices) indices.push_back(i);
    Ref<ArrayMesh> mesh;
    if (!indices.is_empty()) {
        Array arrays; arrays.resize(Mesh::ARRAY_MAX);
        arrays[Mesh::ARRAY_VERTEX]=points; arrays[Mesh::ARRAY_COLOR]=colors; arrays[Mesh::ARRAY_INDEX]=indices;
        mesh.instantiate(); mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES,arrays);
    }
    return mesh;
}

} // namespace

WorldMap::WorldMap() {
    set_mouse_filter(MOUSE_FILTER_STOP);
    set_texture_filter(TEXTURE_FILTER_LINEAR);
}

WorldMap::~WorldMap() {
    stop_body_map_jobs();
}

void WorldMap::stop_body_map_jobs() {
    if (!body_map_jobs) return;
    body_map_jobs->stop();
    body_map_jobs.reset();
}

void WorldMap::_bind_methods() {
    ClassDB::bind_method(D_METHOD("set_teleport_enabled", "enabled"), &WorldMap::set_teleport_enabled);
    ClassDB::bind_method(D_METHOD("is_teleport_enabled"), &WorldMap::is_teleport_enabled);
    ClassDB::bind_method(D_METHOD("look_at_world", "x", "z", "meters_across"), &WorldMap::look_at_world);
    ClassDB::bind_method(D_METHOD("world_to_screen", "x", "z"), &WorldMap::world_to_screen);
    ClassDB::bind_method(D_METHOD("screen_to_world", "screen"), &WorldMap::screen_to_world);
    ClassDB::bind_method(D_METHOD("get_zoom"), &WorldMap::get_zoom);
    ClassDB::bind_method(D_METHOD("poll_island_body_layers"), &WorldMap::update_island_body_layers);
    ClassDB::bind_method(D_METHOD("get_water_reading","x","z"), &WorldMap::get_water_reading);
    ClassDB::bind_method(D_METHOD("get_dynamic_water_map_stats"),&WorldMap::get_dynamic_water_map_stats);
    ClassDB::bind_method(D_METHOD("get_dock_marker", "id"), &WorldMap::get_dock_marker);
    ClassDB::bind_method(D_METHOD("is_village_marked_built", "id"), &WorldMap::is_village_marked_built);
    ClassDB::bind_method(D_METHOD("is_dock_marked_berthable", "id"), &WorldMap::is_dock_marked_berthable);
    ClassDB::bind_method(D_METHOD("is_resource_marked", "id"), &WorldMap::is_resource_marked);
    ClassDB::bind_method(D_METHOD("set_built_sites", "docks", "villages"), &WorldMap::set_built_sites);
    ClassDB::bind_method(D_METHOD("set_resource_layer", "on"), &WorldMap::set_resource_layer);
    ClassDB::bind_method(D_METHOD("is_resource_layer"), &WorldMap::is_resource_layer);
    ClassDB::bind_method(D_METHOD("has_resource_layer"), &WorldMap::has_resource_layer);
    ClassDB::bind_method(D_METHOD("get_layer_toggle_rect"), &WorldMap::get_layer_toggle_rect);
    ADD_SIGNAL(MethodInfo("teleport_requested", PropertyInfo(Variant::VECTOR3, "position")));
}

bool WorldMap::has_live_grid() const {
    return grid && (!host_id.is_valid() || ObjectDB::get_instance(host_id));
}

SurveyedIslands WorldMap::surveyed_islands(const Dictionary &p_info, const WaterSources &sources,
        const std::shared_ptr<const IslandBodySources> &p_bodies) {
    SurveyedIslands covered;
    const Dictionary hydro = p_info.get("hydro", Dictionary());
    const Array islands_with_water = hydro.get("watershed_source_islands", Array());
    for (int i=0;i<islands_with_water.size();++i) {
        const int id = islands_with_water[i];
        if (id>=0 && id<int(covered.size())) covered.set(id);
    }
    const int snapshot = hydro.get("watershed_island", -1);
    if (snapshot>=0 && snapshot<int(covered.size())) covered.set(snapshot);
    const auto legacy=sources.find(-1);
    if (legacy!=sources.end())
        for (const auto &face:legacy->second->faces) covered.set(face.island);
    if (p_bodies) for (const auto &entry : *p_bodies) covered.set(entry.first);
    return covered;
}

void WorldMap::setup(const WorldGrid &p_grid, const Dictionary &p_info, const WaterSources &sources,
        const WorldTerrain *p_body_terrain, ObjectID p_host_id, const MapBackground *p_background) {
    ++body_map_revision; ++body_land_revision;
    dynamic.clear();
    if (body_map_jobs) {
        body_map_jobs->cancel_kind(JobKind::TILE);
        body_map_jobs->cancel_kind(JobKind::RIVER);
    }
    body_terrain=p_body_terrain; body_map_grid.reset(); body_sources.reset(); body_edits.reset();
    body_layers.clear(); body_water_shapes.clear();
    host_id = p_host_id;
    grid = &p_grid;
    if (!has_live_grid()) return;
    water_sources.clear();
    water_shapes.clear();
    if (body_terrain) body_sources = body_terrain->island_body_sources();
    surveyed = surveyed_islands(p_info, sources, body_sources);
    texture = p_background && p_background->surveyed == surveyed
            ? map_texture(p_background->ground) : map_texture(build_map_image(p_grid, surveyed));

    const Dictionary source = p_info.get("source", Dictionary());
    const int64_t pop = int64_t(double(p_info.get("population", 0)));
    title = pop > 0
            ? vformat(String(U"岛群 #%d · %s · 人口 %d"), int64_t(double(source.get("node", 0))), source.get("cls_zh", ""), pop)
            : vformat(String(U"岛群 #%d · %s"), int64_t(double(source.get("node", 0))), source.get("cls_zh", ""));

    landcover_names.clear();
    const Array classes = Dictionary(p_info.get("landcover", Dictionary())).get("classes", Array());
    for (int64_t k = 0; k < classes.size(); k++) {
        landcover_names.push_back(to_std(classes[k]));
    }

    markers.clear();
    auto pos_of = [](const Dictionary &p_row, double &r_x, double &r_z) {
        const Array pos = p_row.get("pos", p_row.get("center", Array()));
        r_x = pos.size() > 0 ? double(pos[0]) : 0.0;
        r_z = pos.size() > 1 ? double(pos[1]) : 0.0;
    };
    const Array islands = p_info.get("islands", Array());
    for (int64_t k = 0; k < islands.size(); k++) {
        const Dictionary row = islands[k];
        Marker m{ Marker::ISLAND, 0, 0, "#" + std::to_string(int(row.get("id", 0))) };
        m.area_km2 = double(row.get("area_km2", 0.0));
        pos_of(row, m.x, m.z);
        markers.push_back(m);
    }
    const Array villages = p_info.get("villages", Array());
    for (int64_t k = 0; k < villages.size(); k++) {
        const Dictionary row = villages[k];
        const bool seat = bool(row.get("seat", false));
        Marker m{ seat ? Marker::SEAT : Marker::VILLAGE, 0, 0, to_std(row.get("name", "")) };
        m.id = int(row.get("id", -1));
        if (seat) {
            m.label = to_std(String(U"邑治 · ")) + m.label;
        }
        pos_of(row, m.x, m.z);
        markers.push_back(m);
    }
    const Array docks = p_info.get("docks", Array());
    for (int64_t k = 0; k < docks.size(); k++) {
        const Dictionary row = docks[k];
        const bool main = bool(row.get("main", false));
        Marker m{ main ? Marker::MAIN_DOCK : Marker::DOCK, 0, 0, main ? to_std(String(U"主码头")) : "" };
        m.id = int(row.get("id", -1));
        pos_of(row, m.x, m.z);
        markers.push_back(m);
    }
    fitted = false;
    queue_redraw();
}

void WorldMap::set_island_body_sources(std::shared_ptr<const IslandBodySources> sources) {
    if (!has_live_grid() || !body_terrain || !sources || sources->empty()) return;
    const auto edits=body_terrain->get_edits();
    if (body_sources!=sources || body_edits!=edits) {
        body_sources=std::move(sources);
        body_edits=edits;
        ++body_map_revision;
        body_water_shapes.clear();
        if (body_map_jobs) body_map_jobs->cancel_kind(JobKind::RIVER);
        queue_redraw();
    }
    if (is_visible_in_tree()) update_island_body_layers();
}

bool WorldMap::update_island_body_layers() {
    if (!has_live_grid() || !body_terrain || !body_sources || !is_visible_in_tree()) return false;
    refresh_dynamic_layer();
    if (!body_map_grid) body_map_grid=std::make_shared<const WorldGrid>(*grid);
    if (!body_map_jobs) {
        body_map_jobs=std::make_unique<JobPool>();
        body_map_jobs->start(1);
    }
    bool changed=false, ground_changed=false;
    std::vector<JobPool::Done> done;
    body_map_jobs->collect(JobKind::TILE,done);
    body_map_jobs->collect(JobKind::RIVER,done);
    for (auto &job:done) {
        const auto &r=static_cast<const BodyMapResult &>(*job.result);
        if (r.island>=0) {
            if (r.revision!=body_land_revision) continue;
            const auto &g=r.ground;
            body_layers[r.island]={Rect2(g.col,g.row,double(g.image.width)/g.scale,double(g.image.height)/g.scale),map_texture(g.image)};
            ground_changed=true;
        } else if (r.revision==body_map_revision) {
            body_water_shapes[r.key.packed()]=make_body_map_water(*grid,r);
            changed=true;
        }
    }
    if (ground_changed) {
        SurveyedIslands hidden;
        for (const auto &entry:body_layers) if (entry.second.texture.is_valid()) hidden.set(entry.first);
        texture=map_texture(build_map_image(*grid,surveyed,hidden));
    }
    for (const auto &entry:*body_sources) {
        const uint64_t job=JobPool::key(JobKind::TILE,entry.first);
        if (body_layers.count(entry.first) || body_map_jobs->busy(job)) continue;
        body_map_jobs->submit(job,0.,[g=body_map_grid,s=entry.second,revision=body_land_revision]() {
            auto result=std::make_unique<BodyMapResult>();
            result->island=s->island;
            result->revision=revision;
            result->ground=build_island_body_map_image(*g,*s->body);
            return result;
        });
    }
    // 只提交屏内的水面，近地图中心者优先。工作不借用群节点或引擎资源。
    auto world_at=[&](Vector2 screen) {
        auto p=screen_to_map(screen);
        double x,z; map_to_world(*grid,p.x,p.y,x,z);
        return Vector2(real_t(x),real_t(z));
    };
    const Vector2 lo=world_at({0,0}), hi=world_at(get_size()), mid=(lo+hi)*.5f;
    std::vector<std::pair<double,RiverChunkKey>> visible;
    std::set<int64_t> once;
    for (const auto &entry:*body_sources) for (const auto &key:entry.second->water_chunks) {
        const double x=key.ix*512.,z=key.iz*512.;
        if (x>hi.x || x+512.<lo.x || z>hi.y || z+512.<lo.y || body_water_shapes.count(key.packed()) || !once.insert(key.packed()).second) continue;
        visible.push_back({std::hypot(mid.x-x-256.,mid.y-z-256.),key});
    }
    std::sort(visible.begin(),visible.end(),[](const auto &a,const auto &b){return a.first<b.first;});
    std::shared_ptr<WorldTerrain> terrain_copy;
    for (const auto &item:visible) {
        if (body_map_jobs->queued_count(JobKind::RIVER)>=4) break;
        const auto k=item.second;
        const uint64_t job=JobPool::key(JobKind::RIVER,(uint64_t(uint32_t(k.ix)&0x3ffffff)<<26)|(uint32_t(k.iz)&0x3ffffff));
        if (body_map_jobs->busy(job)) continue;
        if (!terrain_copy) terrain_copy=std::make_shared<WorldTerrain>(body_terrain->copy_for_map(*body_map_grid));
        body_map_jobs->submit(job,item.first+1.,[g=body_map_grid,t=terrain_copy,s=body_sources,k,revision=body_map_revision]() {
            auto result=std::make_unique<BodyMapResult>();
            result->key=k; result->revision=revision;
            RiverMeshRules rules;
            rules.parallel_body_bake=false;
            result->water=build_island_body_water_mesh(*t,*s,k,rules);
            return result;
        });
    }
    if (changed || ground_changed) queue_redraw();
    // 读数来自水情快照，不能据此断言地图已绘制。只等本版可见水块和岛体底图。
    return visible.empty() && !body_sources->empty() && std::all_of(body_sources->begin(),body_sources->end(),
            [&](const auto &entry) { return body_layers.count(entry.first)!=0; });
}

void WorldMap::set_water_sources(const WaterSources &sources) {
    if (!has_live_grid() || water_sources == sources) return;
    for (const auto &old : water_sources)
        if (!sources.count(old.first)) water_shapes.erase(old.first);
    for (const auto &entry : sources) {
        const auto old = water_sources.find(entry.first);
        if (old==water_sources.end() || old->second!=entry.second)
            water_shapes[entry.first]=make_water_map_mesh(*grid,*entry.second);
    }
    water_sources=sources;
    queue_redraw();
}

Dictionary WorldMap::get_water_reading(double x,double z) const {
    Dictionary result;
    if (!has_live_grid() || !std::isfinite(x) || !std::isfinite(z)) return result;
    const int island=grid->island[grid->nearest_cell(x,z)];
    const auto *host=Object::cast_to<GroupWorld>(ObjectDB::get_instance(host_id));
    if (host && host->has_dynamic_water()) {
        const auto q=host->get_river_at(x,z);
        // 海岸的控制格中心可能已在云海外。动态查询以实际 2 m 足迹为准。
        if ((bool(q.get("dynamic_water",false)) || host->dynamic_water_island()==island) &&
                q.has("depth") && q.has("current_speed_m_s")) {
            result=q.duplicate();
            // 首窗仍在预热时宿主只返回天然读数，也提供完整的地图字段。
            result["dynamic_water"]=q.get("dynamic_water",false);
            result["dynamic_scope"]=q.get("dynamic_scope","natural");
            result["bed_m"]=q["bed"];
            result["depth_m"]=q["depth"];
            result["mapped"]=q["wet"];
            result["lake_id"]=q.get("lake_id",-1);
            bool lake=bool(q.get("lake",false));
            bool river=bool(q.get("stream",false));
            if (bool(q.get("dynamic_water",false)) && body_terrain) {
                if (const auto body=body_terrain->get_island_body_at(host->dynamic_water_island())) {
                    const auto sf=body->body->sample_surface(x,z);
                    // 地形里的候选湖盆可能覆盖过水河道，沿用天然地理层的连通判定。
                    const auto natural=island_body_water_at(*body,x,z,sf,sf.ground_y);
                    lake=natural.lake>=0;
                    river=sf.reach_id>=0;
                    if (lake && bool(q["wet"])) result["lake_id"]=natural.lake;
                }
            }
            const String kind=lake ? String(U"湖盆蓄水") : river ? String(U"河道流水") :
                double(q["depth"])<1. ? String(U"漫滩浅水") : String(U"地表蓄水");
            result["label"]=bool(q["wet"]) ? vformat(String(U"%s · 水深 %.2f m"),kind,q["depth"]) :
                    String(U"当刻露地");
            return result;
        }
    }
    if (const auto s=body_terrain ? body_terrain->get_island_body_at(island) : nullptr) {
        const auto sf=s->body->sample_surface(x,z);
        double bed=0.;
        if (!body_terrain->island_body_surface(x,z,sf,bed)) return result;
        const auto water=island_body_water_at(*s,x,z,sf,bed);
        const double depth=water.depth;
        const bool wet=depth>=ISLAND_BODY_WET_DEPTH_M;
        const bool lake=water.lake>=0;
        const bool ephemeral=!lake && sf.reach_id>=0 && s->body->reaches[sf.reach_id].is_ephemeral;
        result["bed_m"]=bed; result["depth_m"]=depth; result["mapped"]=wet;
        result["lake_id"]=wet ? water.lake : -1;
        result["source_calendar_day"]=s->calendar_day;
        const String label=lake ? String(U"湖盆蓄水") : ephemeral ? String(U"暴雨临时山溪") : String(U"河道流水");
        result["label"]=wet ? vformat(String(U"%s · 水深 %s m"),label,String::num(depth,3)) :
                ephemeral ? String(U"临时山溪 · 当刻干涸") : String(U"当刻露地");
        return result;
    }
    if (grid->shore_at(x,z)<=0.) return result;
    if (!surveyed[island]) return result;
    auto it=water_sources.find(island);
    if (it==water_sources.end()) it=water_sources.find(-1);
    if (it==water_sources.end()) {
        result["label"]=String(U"当刻水情未载入");
        return result;
    }
    const auto &source=*it->second;
    const skyisle::island::WaterBedFace *face=nullptr;
    const double stage=source.stage(x,z,island,nullptr,&face);
    if (!face) {
        result["label"]=String(U"此处缺少精细水面观测");
        return result;
    }
    const double bed=source.ground(x,z,island);
    const double depth=std::max(0.,stage-bed);
    result["bed_m"]=bed;
    result["depth_m"]=depth;
    using Kind=skyisle::island::SurfaceWaterClass;
    const auto kind=skyisle::island::surface_water_class(*face,bed);
    result["mapped"]=depth>watershed_render_resolution(*face) && kind!=Kind::Runoff;
    if (depth==0.) result["label"]=String(U"当刻露地");
    else {
        const String type=kind==Kind::Lake ? String(U"湖盆蓄水") : kind==Kind::SmallBasin ? String(U"小型洼地蓄水") :
                kind==Kind::Channel ? String(U"河道流水") : kind==Kind::Runoff ? String(U"坡面径流") : String(U"其他地表水");
        result["label"]=vformat(String(U"%s · 水深 %s m"),type,String::num(depth,3));
    }
    return result;
}

// 动态页的透明像素代表露地。覆盖整块时暂停绘制旧水面，底图及静态网格仍保留。
void WorldMap::refresh_dynamic_layer() {
    if (!is_visible_in_tree()) return;
    const auto *world=Object::cast_to<GroupWorld>(ObjectDB::get_instance(host_id));
    if (dynamic.refresh(world ? world->water_frame() : nullptr)) queue_redraw();
}

void WorldMap::draw_dynamic_layer() {
    const auto &fine=dynamic.patch();
    if (fine.texture.is_null()) return;
    const auto rect=[&](double x,double z,double width,double height) {
        const auto a=world_to_screen(x,z);
        return Rect2(a,world_to_screen(x+width,z+height)-a);
    };
    const Rect2 viewport(Vector2(),get_size());
    for (const auto &[id,page]:dynamic.pages()) {
        const auto area=rect(page.x,page.z,512,512);
        if (!viewport.intersects(area)) continue;
        const double left=std::max(page.x,fine.x),right=std::min(page.x+512,fine.x+512);
        const double top=std::max(page.z,fine.z),bottom=std::min(page.z+512,fine.z+512);
        if (left>=right || top>=bottom) {
            draw_texture_rect(page.texture,area,false);
            continue;
        }
        // 细窗内只画 2 m 页，绝不让旧宏观湿格从退水后的透明处透出。
        const auto strip=[&](double x,double z,double w,double h) {
            if (w<=0 || h<=0) return;
            const auto u=page.texture->get_width()/512.;
            const Rect2 src(real_t((x-page.x)*u),real_t((z-page.z)*u),real_t(w*u),real_t(h*u));
            draw_texture_rect_region(page.texture,rect(x,z,w,h),src,Color(1,1,1),false,false);
        };
        strip(page.x,page.z,512,top-page.z);
        strip(page.x,bottom,512,page.z+512-bottom);
        strip(page.x,top,left-page.x,bottom-top);
        strip(right,top,page.x+512-right,bottom-top);
    }
    draw_texture_rect(fine.texture,rect(fine.x,fine.z,512,512),false);
}

Dictionary WorldMap::get_dynamic_water_map_stats() const {
    auto d=dynamic.stats();
    int skipped=0;
    for (const auto &[id,mesh]:body_water_shapes)
        if (mesh.is_valid() && dynamic.pages().count(id)) ++skipped;
    d["skipped_static_tiles"]=skipped;
    d["static_cached_tiles"]=int64_t(body_water_shapes.size());
    d["body_map_revision"]=int64_t(body_map_revision);
    d["work_markers"]=0;
    d["window_outline"]=false;
    d["hover_rect"]=hover_rect;
    d["hover_width"]=hover_rect.size.x;
    d["hover_longest"]=hover_longest;
    d["hover_lines"]=hover_lines;
    d["hover_text"]=hover_text;
    return d;
}

void WorldMap::set_player(const Vector3 &p_position, double p_yaw) {
    player_position = p_position;
    player_yaw = p_yaw;
    if (is_visible_in_tree()) {
        queue_redraw();
    }
}

void WorldMap::set_teleport_enabled(bool p_enabled) {
    teleport_enabled = p_enabled;
    queue_redraw();
}

void WorldMap::fit() {
    if (!has_live_grid() || !texture.is_valid()) {
        return;
    }
    const Vector2 size = get_size();
    if (size.x <= 0 || size.y <= 0) {
        return;
    }
    zoom = 0.92 * std::min(size.x / texture->get_width(), size.y / texture->get_height());
    center = Vector2(texture->get_width(), texture->get_height()) * 0.5f;
    fitted = true;
}

void WorldMap::look_at_world(double p_x, double p_z, double p_meters_across) {
    if (!has_live_grid()) {
        return;
    }
    double u, v;
    world_to_map(*grid, p_x, p_z, u, v);
    center = Vector2(real_t(u), real_t(v));
    Vector2 size = get_size();
    if (size.x <= 0 && get_viewport()) {
        size = get_viewport()->get_visible_rect().size;
    }
    if (p_meters_across > 0 && size.x > 0) {
        zoom = std::clamp(size.x / (p_meters_across / grid->res), ZOOM_MIN, ZOOM_MAX);
    }
    fitted = true;
    queue_redraw();
}

Vector2 WorldMap::map_to_screen(const Vector2 &p_map) const {
    return get_size() * 0.5f + (p_map - center) * real_t(zoom);
}

Vector2 WorldMap::screen_to_map(const Vector2 &p_screen) const {
    return center + (p_screen - get_size() * 0.5f) / real_t(zoom);
}

Vector2 WorldMap::world_to_screen(double p_x, double p_z) const {
    if (!has_live_grid()) {
        return Vector2();
    }
    double u, v;
    world_to_map(*grid, p_x, p_z, u, v);
    return map_to_screen(Vector2(real_t(u), real_t(v)));
}

Vector2 WorldMap::screen_to_world(const Vector2 &p_screen) const {
    if (!has_live_grid()) {
        return Vector2();
    }
    const Vector2 m = screen_to_map(p_screen);
    double x, z;
    map_to_world(*grid, m.x, m.y, x, z);
    return Vector2(real_t(x), real_t(z));
}

void WorldMap::zoom_at(const Vector2 &p_screen, double p_factor) {
    const Vector2 before = screen_to_map(p_screen);
    zoom = std::clamp(zoom * p_factor, ZOOM_MIN, ZOOM_MAX);
    center += before - screen_to_map(p_screen); // 鼠标下那一点不动
    queue_redraw();
}

void WorldMap::_gui_input(const Ref<InputEvent> &p_event) {
    if (!has_live_grid()) return;
    const Ref<InputEventMouseButton> button = p_event;
    if (button.is_valid()) {
        const MouseButton which = button->get_button_index();
        if (button->is_pressed() && which == MOUSE_BUTTON_WHEEL_UP) {
            zoom_at(button->get_position(), 1.25);
        } else if (button->is_pressed() && which == MOUSE_BUTTON_WHEEL_DOWN) {
            zoom_at(button->get_position(), 0.8);
        } else if (which == MOUSE_BUTTON_RIGHT || which == MOUSE_BUTTON_MIDDLE) {
            dragging = button->is_pressed();
        } else if (which == MOUSE_BUTTON_LEFT && button->is_pressed() && resource_texture.is_valid() && layer_rect.has_point(button->get_position())) {
            set_resource_layer(!resource_layer);
        } else if (which == MOUSE_BUTTON_LEFT && button->is_pressed() && teleport_enabled) {
            const Vector2 w = screen_to_world(button->get_position());
            emit_signal("teleport_requested", Vector3(w.x, 0, w.y));
        }
        accept_event();
        return;
    }
    const Ref<InputEventMouseMotion> motion = p_event;
    if (motion.is_valid()) {
        hover = motion->get_position();
        if (dragging) {
            center -= motion->get_relative() / real_t(zoom);
        }
        queue_redraw();
        accept_event();
    }
}

void WorldMap::_notification(int p_what) {
    if (p_what==NOTIFICATION_EXIT_TREE) {
        dynamic.clear();
        stop_body_map_jobs();
        return;
    }
    if (p_what == NOTIFICATION_VISIBILITY_CHANGED && !is_visible_in_tree()) {
        dynamic.suspend();
        water_shapes.clear();
        water_sources.clear();
        if (body_map_jobs) body_map_jobs->cancel_kind(JobKind::RIVER);
    }
    if (p_what == NOTIFICATION_RESIZED && !fitted) {
        fit();
        return;
    }
    if (p_what != NOTIFICATION_DRAW) {
        return;
    }
    if (!fitted) {
        fit();
    }
    const Vector2 size = get_size();
    draw_rect(Rect2(Vector2(), size), BACKDROP);
    if (!has_live_grid() || !texture.is_valid()) {
        return;
    }
    const Ref<Font> font = get_theme_default_font();
    auto text = [&](const Vector2 &p_at, const String &p_text, int p_size, const Color &p_color, HorizontalAlignment p_align = HORIZONTAL_ALIGNMENT_LEFT) {
        const real_t width=p_align==HORIZONTAL_ALIGNMENT_CENTER ?
                std::ceil(font->get_string_size(p_text,HORIZONTAL_ALIGNMENT_LEFT,-1,p_size).x)+2.f : -1.f;
        const Vector2 at=p_align==HORIZONTAL_ALIGNMENT_CENTER ? p_at-Vector2(width*.5f,0) : p_at;
        draw_string_outline(font, at, p_text, p_align, width, p_size, 4, OUTLINE);
        draw_string(font, at, p_text, p_align, width, p_size, p_color);
    };

    const Vector2 corner = map_to_screen(Vector2());
    const Ref<ImageTexture> backdrop = resource_layer && resource_texture.is_valid() ? resource_texture : texture;
    draw_texture_rect(backdrop, Rect2(corner, Vector2(backdrop->get_width(), backdrop->get_height()) * real_t(zoom)), false);
    if (!resource_layer) for (const auto &entry:body_layers) {
        const auto &layer=entry.second;
        if (layer.texture.is_valid())
            draw_texture_rect(layer.texture,Rect2(corner+layer.bounds.position*real_t(zoom),layer.bounds.size*real_t(zoom)),false);
    }
    if (!resource_layer) {
        Transform2D transform(Vector2(real_t(zoom),0),Vector2(0,real_t(zoom)),corner);
        for (const auto &entry : water_shapes)
            if (entry.second.is_valid()) draw_mesh(entry.second,Ref<Texture2D>(),transform);
        for (const auto &entry : body_water_shapes)
            if (!dynamic.pages().count(entry.first) && entry.second.is_valid()) draw_mesh(entry.second,Ref<Texture2D>(),transform);
        draw_dynamic_layer();
    }

    // 标记：岛号总写；村名放大了才写；码头放大了才画（主码头总画）
    for (const Marker &m : markers) {
        const Vector2 p = world_to_screen(m.x, m.z);
        if (p.x < -200 || p.y < -50 || p.x > size.x + 200 || p.y > size.y + 50) {
            continue;
        }
        switch (m.kind) {
            case Marker::ISLAND:
                if (m.area_km2 * zoom * zoom > 30.0) {
                    text(p + Vector2(0, 6), to_godot(m.label), m.area_km2 > 500 ? 22 : 16, TEXT_DIM, HORIZONTAL_ALIGNMENT_CENTER);
                }
                break;
            case Marker::SEAT: {
                if (m.built) {
                    draw_circle(p, 11.0f, BUILT_RING, false, 2.0f);
                }
                const real_t r = 7;
                const PackedVector2Array diamond({ p + Vector2(0, -r), p + Vector2(r, 0), p + Vector2(0, r), p + Vector2(-r, 0) });
                draw_colored_polygon(diamond, SEAT);
                text(p + Vector2(10, -8), to_godot(m.label), 18, TEXT);
                break;
            }
            case Marker::VILLAGE:
                if (m.built) {
                    draw_circle(p, 7.0f, BUILT_RING, false, 2.0f); // 已铺出来的村：白圈
                }
                draw_circle(p, zoom > VILLAGE_NAMES_ZOOM || m.built ? 4.0f : 2.5f, VILLAGE);
                if (zoom > VILLAGE_NAMES_ZOOM) {
                    text(p + Vector2(7, 5), to_godot(m.label), 14, TEXT);
                }
                break;
            case Marker::RESOURCE: {
                if (zoom <= RESOURCES_ZOOM && !m.built) {
                    break;
                }
                // 小三角：种类的颜色，摆出来了描白边
                const real_t r = zoom > RESOURCE_NAMES_ZOOM ? 6 : 4;
                const PackedVector2Array tri({ p + Vector2(0, -r), p + Vector2(r, r * 0.8f), p + Vector2(-r, r * 0.8f) });
                if (m.built) {
                    const PackedVector2Array ring({ p + Vector2(0, -r - 3), p + Vector2(r + 3, r * 0.8f + 2), p + Vector2(-r - 3, r * 0.8f + 2) });
                    draw_colored_polygon(ring, BUILT_RING);
                }
                draw_colored_polygon(tri, m.color);
                if (zoom > RESOURCE_NAMES_ZOOM) {
                    text(p + Vector2(8, 5), to_godot(m.label), 13, m.color.lightened(0.3f));
                }
                break;
            }
            case Marker::LANDMARK:
                if (zoom > LANDMARKS_ZOOM) {
                    draw_circle(p, 3.5f, m.color, false, 1.5f);
                    if (zoom > RESOURCE_NAMES_ZOOM) {
                        text(p + Vector2(7, 5), to_godot(m.label), 12, TEXT_DIM);
                    }
                }
                break;
            case Marker::MAIN_DOCK:
            case Marker::DOCK: {
                const bool main = m.kind == Marker::MAIN_DOCK, destination = m.id == destination_dock;
                if (!main && !destination && zoom <= DOCKS_ZOOM) {
                    break;
                }
                const real_t r = main || destination ? 5 : 3;
                const Color fill = destination ? DESTINATION : (m.berthable ? DOCK : DOCK_OFF);
                if (m.berthable) {
                    draw_rect(Rect2(p - Vector2(r + 2, r + 2), Vector2(2 * r + 4, 2 * r + 4)), m.built ? BUILT_RING : OUTLINE); // 能靠泊：描边高亮
                }
                draw_rect(Rect2(p - Vector2(r, r), Vector2(2 * r, 2 * r)), fill);
                if (destination) {
                    text(p + Vector2(9, 16), String(U"目的码头 #") + String::num_int64(m.id), 16, DESTINATION);
                } else if (main) {
                    text(p + Vector2(9, 16), to_godot(m.label), 16, DOCK);
                }
                break;
            }
        }
    }

    // 玩家：箭头指向面朝方向（look_yaw 0 = −z = 北 = 屏幕上方）
    const Vector2 me = world_to_screen(player_position.x, player_position.z);
    const Vector2 fwd(real_t(-std::sin(player_yaw)), real_t(-std::cos(player_yaw)));
    const Vector2 side(-fwd.y, fwd.x);
    const PackedVector2Array arrow({ me + fwd * 13, me - fwd * 8 + side * 8, me - fwd * 4, me - fwd * 8 - side * 8 });
    draw_colored_polygon(arrow, PLAYER_EDGE);
    const PackedVector2Array inner({ me + fwd * 9, me - fwd * 5 + side * 5, me - fwd * 2, me - fwd * 5 - side * 5 });
    draw_colored_polygon(inner, PLAYER);

    // 比例尺：挑 1 / 2 / 5 × 10ⁿ 米里长约 140 像素的那个
    const double meters_per_px = grid->res / zoom;
    const double base = std::pow(10.0, std::floor(std::log10(140.0 * meters_per_px)));
    double bar_m = base;
    for (double k : { 2.0, 5.0 }) {
        if (base * k / meters_per_px <= 160.0) {
            bar_m = base * k;
        }
    }
    const real_t bar_px = real_t(bar_m / meters_per_px);
    const Vector2 bar_at(28, size.y - 36);
    draw_rect(Rect2(bar_at, Vector2(bar_px, 5)), TEXT);
    text(bar_at + Vector2(0, -8), bar_m >= 1000 ? vformat("%s km", String::num(bar_m / 1000.0, 1)) : vformat("%d m", int(bar_m)), 16, TEXT);

    // 标题与提示
    text(Vector2(28, 40), title, 24, TEXT);
    String hint = String(U"滚轮缩放 · 右键拖动 · M 合上");
    if (surveyed.any() && !resource_layer) hint+=String(U" · 青 河流 · 蓝 湖盆 · 灰蓝 小型洼地 · 灰 其他水面");
    if (teleport_enabled) {
        hint = String(U"左键瞬移（开发者）· ") + hint;
    }
    text(Vector2(28, 66), hint, 16, TEXT_DIM);
    // 底图：地表 / 资源（点这一行换）；资源层带图例
    if (resource_texture.is_valid()) {
        layer_rect = Rect2(Vector2(22, 76), Vector2(260, 28));
        text(Vector2(28, 96), String(U"底图："), 17, TEXT_DIM);
        text(Vector2(78, 96), String(U"地表"), 17, resource_layer ? TEXT_DIM : LAYER_ON);
        text(Vector2(118, 96), String(U"· 资源"), 17, resource_layer ? LAYER_ON : TEXT_DIM);
        text(Vector2(172, 96), String(U"（点这里换）"), 14, TEXT_DIM);
        if (resource_layer) {
            real_t y = 126;
            for (int k = 0; k < deposits::KIND_COUNT; k++) {
                const DepositKind &dk = deposits::KINDS[k];
                if (deposits::is_landmark(dk)) {
                    continue;
                }
                draw_rect(Rect2(Vector2(28, y - 12), Vector2(14, 14)), Color(dk.r, dk.g, dk.b));
                text(Vector2(50, y), to_godot(dk.name) + (deposits::has_working(dk) ? String(U"（散）") : String(U"（片）")), 15, TEXT);
                y += 20;
            }
        }
    }

    // 悬停读数
    if (hover.x >= 0 && hover.y >= 0) {
        const Vector2 w = screen_to_world(hover);
        const size_t cell = grid->nearest_cell(w.x, w.y);
        String line = vformat(String(U"东 %s km · 南 %s km"), String::num(w.x / 1000.0, 2), String::num(w.y / 1000.0, 2));
        const auto body=body_terrain ? body_terrain->get_island_body_at(grid->island[cell]) : nullptr;
        if (body ? body->body->sample_surface(w.x,w.y).land : grid->shore_at(w.x,w.y)>0.0) {
            const int cls = grid->landcover[cell];
            String cover = cls >= 0 && cls < int(landcover_names.size()) ? to_godot(landcover_names[size_t(cls)]) : String();
            const int island=grid->island[cell];
            double bed=grid->height_at(w.x,w.y);
            if (surveyed[island]) {
                if (cls==10 || cls==11) cover=String(U"河湖床地形");
                const Dictionary reading=get_water_reading(w.x,w.y);
                bed=reading.get("bed_m",bed);
                cover+=String(U" · ")+String(reading["label"]);
            }
            line += vformat(String(U" · 岛 #%d · 高 %d m · %s"), island, int(std::lround(bed)), cover);
            if (resource_layer) {
                // 资源层：这一格的各类赋存品位与所在的片
                for (int f = 0; f < WorldGrid::FIELD_COUNT; f++) {
                    const double v = grid->field_cell(f, cell);
                    const DepositKind *dk = deposits::kind(WorldGrid::field_key(f));
                    if (v >= 0.05 && dk) {
                        line += String(U" · ") + to_godot(dk->name) + String(" ") + String::num(v, 2);
                    }
                }
                const int patch = grid->patch_cell(cell);
                if (patch >= 0 && size_t(patch) < patch_kinds.size() && patch_kinds[size_t(patch)] >= 0) {
                    line += String(U" · ") + to_godot(deposits::KINDS[patch_kinds[size_t(patch)]].name) + String(U"（片）");
                }
            }
        } else {
            line += String(U" · 云海");
        }
        // 光标下的资源点：读出名字
        const bool show_resources = zoom > RESOURCES_ZOOM, show_landmarks = zoom > LANDMARKS_ZOOM;
        real_t best = HOVER_PICK_PX;
        String picked;
        for (const Marker &m : markers) {
            if (!((m.kind == Marker::RESOURCE && (show_resources || m.built)) || (m.kind == Marker::LANDMARK && show_landmarks))) {
                continue;
            }
            const real_t d = world_to_screen(m.x, m.z).distance_to(hover);
            if (d < best) {
                best = d;
                picked = to_godot(m.label);
            }
        }
        if (!picked.is_empty()) {
            line += String(U" · ") + picked;
        }
        const float left=bar_at.x+bar_px+24;
        const MapCaption caption(font,line,size.x-left-24,18);
        hover_text=line;
        hover_lines=int(caption.lines.size());
        hover_longest=caption.longest;
        const float pitch=std::ceil(font->get_height(caption.size))+3.f;
        hover_rect=Rect2(left,size.y-14-hover_lines*pitch,caption.width,hover_lines*pitch);
        auto at=hover_rect.position+Vector2(0,font->get_ascent(caption.size));
        draw_rect(hover_rect.grow(5),Color(.035f,.053f,.074f,.86f));
        for (const auto &part:caption.lines) {
            draw_string(font,at,part,HORIZONTAL_ALIGNMENT_CENTER,caption.width,caption.size,TEXT);
            at.y+=pitch;
        }
    }
}

void WorldMap::set_dock(int p_id, bool p_berthable, const Vector3 &p_position) {
    for (Marker &m : markers) {
        if ((m.kind == Marker::DOCK || m.kind == Marker::MAIN_DOCK) && m.id == p_id) {
            m.berthable = p_berthable;
            m.x = p_position.x;
            m.z = p_position.z;
        }
    }
    queue_redraw();
}

void WorldMap::set_destination_dock(int p_id) {
    destination_dock = p_id;
    queue_redraw();
}

void WorldMap::set_built_sites(const PackedInt32Array &p_docks, const PackedInt32Array &p_villages) {
    for (Marker &m : markers) {
        if (m.kind == Marker::DOCK || m.kind == Marker::MAIN_DOCK) {
            m.built = p_docks.has(m.id);
        } else if (m.kind == Marker::VILLAGE || m.kind == Marker::SEAT) {
            m.built = p_villages.has(m.id);
        }
    }
    queue_redraw();
}

void WorldMap::set_resource_patches(const std::vector<int> &p_patch_kinds, const MapBackground *p_background) {
    patch_kinds = p_patch_kinds;
    if (!has_live_grid() || !grid->has_resources()) {
        resource_texture.unref();
        resource_layer = false;
        return;
    }
    resource_texture = p_background && p_background->surveyed == surveyed && p_background->patch_kinds == patch_kinds
            ? map_texture(p_background->resources) : map_texture(build_resource_image(*grid, patch_kinds, surveyed));
    queue_redraw();
}

void WorldMap::set_resource_layer(bool p_on) {
    resource_layer = p_on && resource_texture.is_valid();
    queue_redraw();
}

void WorldMap::add_resource(int p_id, double p_x, double p_z, const Color &p_color, const std::string &p_label, bool p_landmark) {
    Marker m{ p_landmark ? Marker::LANDMARK : Marker::RESOURCE, p_x, p_z, p_label };
    m.id = p_id;
    m.color = p_color;
    markers.push_back(m);
    queue_redraw();
}

void WorldMap::set_built_resources(const PackedInt32Array &p_ids) {
    for (Marker &m : markers) {
        if (m.kind == Marker::RESOURCE) {
            m.built = p_ids.has(m.id);
        }
    }
    queue_redraw();
}

bool WorldMap::is_resource_marked(int p_id) const {
    for (const Marker &m : markers) {
        if (m.kind == Marker::RESOURCE && m.id == p_id) {
            return true;
        }
    }
    return false;
}

bool WorldMap::get_marker(const String &p_kind, int p_id, Vector3 &r_position, bool &r_built) const {
    const bool dock = p_kind == "dock";
    for (const Marker &m : markers) {
        const bool is_dock = m.kind == Marker::DOCK || m.kind == Marker::MAIN_DOCK;
        const bool is_village = m.kind == Marker::VILLAGE || m.kind == Marker::SEAT;
        if (m.id == p_id && ((dock && is_dock) || (!dock && is_village))) {
            r_position = Vector3(real_t(m.x), 0, real_t(m.z));
            r_built = m.built;
            return true;
        }
    }
    return false;
}

Vector3 WorldMap::get_dock_marker(int p_id) const {
    Vector3 position;
    bool built = false;
    get_marker("dock", p_id, position, built);
    return position;
}

bool WorldMap::is_village_marked_built(int p_id) const {
    Vector3 position;
    bool built = false;
    return get_marker("village", p_id, position, built) && built;
}

bool WorldMap::is_dock_marked_berthable(int p_id) const {
    for (const Marker &m : markers) {
        if ((m.kind == Marker::DOCK || m.kind == Marker::MAIN_DOCK) && m.id == p_id) {
            return m.berthable;
        }
    }
    return false;
}
