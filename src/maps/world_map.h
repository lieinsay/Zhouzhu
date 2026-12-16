#pragma once

#include <string>
#include <map>
#include <memory>
#include <vector>

#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/core/object_id.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/vector2.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include "terrain/world_grid.h"
#include "maps/map_image.h"
#include "skyisle/island/watershed_geometry.hpp"
#include "terrain/world_terrain.h"
#include "support/job_pool.h"

// 岛群地图面板：铺满屏幕，底图是栅格的晕渲（一格一像素），上面标岛号、邑治、村、码头、玩家。
// 底图有两层，左上点「地表 / 资源」换：地表层是地表色 × 山影；资源层是生成器的资源分布（每格最稀的那一类，散的越富越浓，见 map_image.h），带图例。
// 滚轮以鼠标处为中心缩放，右键 / 中键拖动平移，悬停读出该处的坐标、岛、高程、地表。
// 左键点一下只发 teleport_requested(世界坐标)——瞬不瞬移、许不许瞬移（开发者工具）是上层的事；
// 上层用 set_teleport_enabled 告诉它要不要把「左键瞬移」写进提示、要不要发这个信号。
// 自己不读游戏状态：玩家位置由上层每帧 set_player 递进来；码头能不能靠、实际在哪（岸缘点）、哪些码头与村子已经铺出来了，
// 也由上层递进来（set_dock / set_built_sites）——地图上的点与 3D 里的一一对应。
class WorldMap : public godot::Control {
    GDCLASS(WorldMap, godot::Control)

    struct Marker {
        enum Kind {
            ISLAND,
            SEAT,
            VILLAGE,
            DOCK,
            MAIN_DOCK,
            RESOURCE, // 能采的资源点（采掘面）
            LANDMARK, // 采不了的：泉眼、温泉、洞穴
        } kind;
        double x, z; // 世界坐标
        std::string label;
        double area_km2 = 0.0; // 岛：按面积决定多小时还标
        int id = -1; // 村号 / 码头号
        bool berthable = true; // 码头：能靠泊
        bool built = false; // 码头 / 村 / 资源点：3D 里已经铺出来了
        godot::Color color; // 资源点：种类的颜色
    };

    const WorldGrid *grid = nullptr;
    godot::ObjectID host_id;
    bool has_live_grid() const;
    SurveyedIslands surveyed;
    using WaterSources = std::map<int,std::shared_ptr<const skyisle::island::WatershedGeometry>>;
    WaterSources water_sources;
    std::map<int,godot::Ref<godot::ArrayMesh>> water_shapes;
    const WorldTerrain *body_terrain = nullptr; // 主线程点查，寿命同 grid。
    std::shared_ptr<const WorldGrid> body_map_grid;
    std::shared_ptr<const IslandBodySources> body_sources;
    std::shared_ptr<const TerrainEdits> body_edits;
    struct BodyLayer {
        godot::Rect2 bounds;
        godot::Ref<godot::ImageTexture> texture;
    };
    std::map<int,BodyLayer> body_layers;
    std::map<int64_t,godot::Ref<godot::ArrayMesh>> body_water_shapes;
    uint64_t body_map_revision = 0;
    struct DynamicLayer {
        struct Page { double x,z; godot::Ref<godot::ImageTexture> texture; godot::PackedByteArray pixels; };
        struct Mark { double x,z,yaw,length; bool pump,dam; };
        std::map<int64_t,Page> pages;
        std::vector<Mark> marks;
        uint64_t revision=0,window=0,bed=0,works=0,last_usec=0,refreshes=0;
        double west=0,north=0;
        int wet_fine=0,wet_macro=0;
        uint64_t newly_wet=0,newly_dry=0;
        bool force=true;
    } dynamic;
    void refresh_dynamic_layer();
    void draw_dynamic_layer();
    uint64_t body_land_revision = 0;
    std::unique_ptr<JobPool> body_map_jobs;
    void stop_body_map_jobs();
    bool update_island_body_layers();
    std::vector<std::string> landcover_names;
    std::vector<Marker> markers;
    godot::Ref<godot::ImageTexture> texture;
    godot::Ref<godot::ImageTexture> resource_texture; // 资源层（set_resource_patches 之后才有）
    std::vector<int> patch_kinds; // 片号 → deposits::KINDS 的下标
    bool resource_layer = false;
    godot::Rect2 layer_rect; // 左上「地表 / 资源」那一行（点它换底图）
    godot::String title;

    // 视图：屏幕中心对着底图的哪个像素、一个底图像素画多大
    godot::Vector2 center;
    double zoom = 1.0;
    bool fitted = false;
    bool dragging = false;
    godot::Vector2 hover = godot::Vector2(-1, -1);
    bool teleport_enabled = false;
    int destination_dock = -1;

    godot::Vector3 player_position;
    double player_yaw = 0.0; // 面朝方向，Player 的 look_yaw 约定（0 = 朝 −z 即北）

    void fit();
    godot::Vector2 map_to_screen(const godot::Vector2 &p_map) const;
    godot::Vector2 screen_to_map(const godot::Vector2 &p_screen) const;
    void zoom_at(const godot::Vector2 &p_screen, double p_factor);

protected:
    static void _bind_methods();
    void _notification(int p_what);

public:
    WorldMap();
    ~WorldMap() override;
    void _gui_input(const godot::Ref<godot::InputEvent> &p_event) override;

    static SurveyedIslands surveyed_islands(const godot::Dictionary &p_info, const WaterSources &sources,
            const std::shared_ptr<const IslandBodySources> &p_bodies);
    // 有宿主时按 ObjectID 校验借用；无宿主时由调用方保证栅格和地形的寿命。
    void setup(const WorldGrid &p_grid, const godot::Dictionary &p_info, const WaterSources &sources = {},
            const WorldTerrain *p_body_terrain = nullptr, godot::ObjectID p_host_id = {}, const MapBackground *p_background = nullptr);
    void set_water_sources(const WaterSources &sources);
    void set_island_body_sources(std::shared_ptr<const IslandBodySources> sources);
    godot::Dictionary get_water_reading(double x, double z) const;
    godot::Dictionary get_dynamic_water_map_stats() const;
    void set_player(const godot::Vector3 &p_position, double p_yaw);
    void set_teleport_enabled(bool p_enabled);
    bool is_teleport_enabled() const { return teleport_enabled; }
    // 码头的实际位置（岸缘点，世界坐标）与能不能靠泊
    void set_dock(int p_id, bool p_berthable, const godot::Vector3 &p_position);
    void set_destination_dock(int p_id);
    // 哪些码头 / 村（号）已在 3D 里铺出来了
    void set_built_sites(const godot::PackedInt32Array &p_docks, const godot::PackedInt32Array &p_villages);
    // 资源点（矿点号、世界 xz、种类的颜色、名字；p_landmark：采不了、只是标个地名）与哪些已摆出来
    void add_resource(int p_id, double p_x, double p_z, const godot::Color &p_color, const std::string &p_label, bool p_landmark);
    void set_built_resources(const godot::PackedInt32Array &p_ids);
    // 资源层：片号（deposit id）→ 那一片在 deposits::KINDS 里的下标（不是片 −1）；给了才有资源层
    void set_resource_patches(const std::vector<int> &p_patch_kinds, const MapBackground *p_background = nullptr);
    void set_resource_layer(bool p_on);
    bool is_resource_layer() const { return resource_layer; }
    bool has_resource_layer() const { return resource_texture.is_valid(); }
    godot::Rect2 get_layer_toggle_rect() const { return layer_rect; } // 给测试：点哪儿换底图
    bool is_resource_marked(int p_id) const; // 给测试：地图上标了这一处（能采的）
    // 给测试：某码头 / 村标在哪（世界 xz，y = 0）、是否标为已铺；没有这个号返回 false
    bool get_marker(const godot::String &p_kind, int p_id, godot::Vector3 &r_position, bool &r_built) const;
    godot::Vector3 get_dock_marker(int p_id) const;
    bool is_village_marked_built(int p_id) const;
    bool is_dock_marked_berthable(int p_id) const;
    // 视图对准某处（世界 xz），p_meters_across = 屏幕宽对应多少米；≤ 0 则不改缩放
    void look_at_world(double p_x, double p_z, double p_meters_across);

    // 给测试驱动器：世界 xz ↔ 面板里的屏幕坐标
    godot::Vector2 world_to_screen(double p_x, double p_z) const;
    godot::Vector2 screen_to_world(const godot::Vector2 &p_screen) const;
    double get_zoom() const { return zoom; }
};
