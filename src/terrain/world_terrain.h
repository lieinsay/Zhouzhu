#pragma once

#include <atomic>
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "cover_blend.h"
#include "surface_overlay.h"
#include "terrain_edits.h"
#include "support/value_noise.h"
#include "world_grid.h"
#include "world_river.h"
namespace skyisle::island {class WatershedGeometry;}
namespace skyisle::island {struct ContinuousSurfaceSample;}
struct IslandBodySnapshot;
using IslandBodySources = std::map<int, std::shared_ptr<const IslandBodySnapshot>>;

// 岛群的连续地形：在任意 (x, z) 上给出有没有地、顶面多高、岛底多深、是什么地表。
// 大形全听栅格（Catmull-Rom 双三次），栅格量不到的 100 m 以下细节由确定性噪声补上：
//   陆地 ⇔ 岸距 + 岸线噪声 > 0（岸线不再是 100 m 的锯齿）
//   顶面 = 栅格高程 + 细节噪声（按地表调幅：岩多草少、田最平；栅格有地形区时再按区加减，山地另加几百米一道的岩梁）
//   岛底 = 岸缘 − 崖壁 − 龙骨 × √向内程度 + 岩棱起伏（倒锥的浮山，见 island_body）
//   河（栅格有水文时，见 world_river.h）：构造时建好河网；河道 + 河漫滩内顶面全按横断面（挖河床、填 / 削滩），
//     再外 blend_m 渐回原地形；河边的细节噪声同样渐隐（河谷是平顺的）。源河同一主干的邻段连续合成，几条河重叠时取最低
//   地表（cover）：各地表类在这一点的份额，交界处几十米的过渡带（见 cover_blend.h）；地皮与散布都从这儿取，只管画，不动高度
//   可选纯几何覆写叠层（set_surface_overlay）：默认 nullptr（100% 纯自然地貌）；挂上后按纯几何契约可选塑形高程、地皮与散布掩码
// 同一点无论哪一级网格来取，结果都一样，所以不同精度的地块拼得上。取样线程安全。

struct WorldIsland {
    int id = 0;
    double rim_m = 0.0; // 岸缘高
    double cliff_m = 20.0; // 生成器的崖高（岸缘到岛底边）
    double keel_m = 100.0; // 生成器的 keel_m：崖脚（岛底边）的高程 = 岸缘 − 崖高，随浮高平移；游戏的岛体不用它（浮高计划 Z2 起，见 island_body）
    double max_shore_m = 1000.0; // 岛上最深的岸距
};

// 游戏里的岛体：生成器把低矮的群当薄片（拓展「按新版生成器优化地形」时量的 2051：主岛崖高 27 m、42 km 宽的岛最厚才 380 m，像一张饼），
// 游戏按「浮山」画——岸缘下先是一段竖直的崖壁，再往下收成倒锥，龙骨深随岛的尺度长（最深岸距 R 米：25·√R，
// 主岛 R 17 km → 约 3.3 km；15 km² 的岛 R 1.9 km → 约 1.1 km；0.3 km² 的小礁 R 250 m → 约 400 m，小岛看着像一块倒悬的山石）。
// 生成器的崖高只作崖壁的下限；生成器的 keel_m 是崖脚的高程、不是深度，不用（浮高计划 Z2：岛体厚度与浮高无关）。
// 岛底最深处落到 y = 0 以下几千米；浮高计划 F3：岛底（连岩棱与起伏的最深处，island_lowest）至少高出云带顶 1000 m
// （VerticalDatum::ISLAND_BOTTOM_MIN_Y = −4000 m），超了就把龙骨收短、崖壁不动——大岛（最深岸距三四十公里）的龙骨照 25·√R 要垂到云带里。
// 远处岛群的低模（far_group_mesh）照抄这几条式子。
struct IslandBody {
    double wall_m = 0.0; // 岸缘下竖直崖壁的高
    double keel_m = 0.0; // 崖脚之下倒锥还垂多深（岛心 = 岸缘 − wall − keel，岩棱再垂 7%）
};
IslandBody island_body(const WorldIsland &p_island);
// 这座岛的岛底最深能到哪（岩棱、起伏都取最坏的一面）：夹过龙骨之后不低于 VerticalDatum::ISLAND_BOTTOM_MIN_Y
double island_lowest(const WorldIsland &p_island, const IslandBody &p_body);

struct TerrainRainSite {
    float drain=0.f, puddle_capacity=0.f, reach_cross=0.f, reach_arc=0.f;
    int island=-1, reach=-1;
    double natural_top=0.;
};

struct BankSurface {
    float depth=-4.f; // 当刻带符号水深，仅供接触带。无水源在干端饱和。
    float drawdown=0.f; // 天然淹没范围内从常水床到高滩的沉积份额
    float grain=0.f; // 0 为旧地表，1 + D50/(D50+32) 为冲积岸坡
};

class MacroTerrainEdits;
struct TerrainSample {
    BankSurface bank_surface;
    uint8_t lith = 0;
    uint8_t surface_mat = 0;
    bool macro_edited = false, through_void = false;
    float rockwall = 0;
    bool land = false;
    double top = 0.0; // 顶面 y
    double bottom = 0.0; // 岛底 y
    double shore = 0.0; // 含岸线噪声的岸距（米），陆地为正
    int island = 0; // 最近的岛
    int landcover = 0; // 最近格的地表类
    bool stream = false;
    float bed = 0.0f; // 在河床里（1）→ 出了平岸（0），地表色用
    float bank = 0.0f; // 在河漫滩上（1）→ 渐回原地形（0）
    float runoff_wetness = 0.f; // 贴地径流在地表材质上的可见湿润程度
    float puddle_weight = 0.f; // 浅雨洼材质权重，不改变地面高度
    float soil_m = -1.f; // ZIB1 已采样的真实覆土；负值说明旧包没有此字段。
    TerrainRainSite rain_site;
    // Source terrain normal, exposed bedrock, and transported loose cover. Negative rock means unavailable.
    std::array<float,5> source_surface{0,0,0,-1,0};
};

class WorldTerrain {
    const WorldGrid *grid = nullptr;
    std::vector<WorldIsland> islands; // 按 id 下标
    std::vector<IslandBody> bodies; // 同上
    uint64_t seed = 0;
    std::shared_ptr<const WorldRivers> rivers; // 建好就不再变，可以在拷贝之间共用
    using WatershedPtr = std::shared_ptr<const skyisle::island::WatershedGeometry>;
    std::map<int, WatershedPtr> watersheds; // -1 为旧的整群快照，各岛的源面可以独立装卸。
    std::shared_ptr<const IslandBodySources> island_bodies;
    TerrainSample body_sample(double p_x,double p_z,const IslandBodySnapshot &ib,TerrainSample s,
            bool p_query_stream,bool p_defer_hollow,bool p_contact) const;
    TerrainSample apply_surface_works(double p_x, double p_z, TerrainSample p_sample) const;
    std::shared_ptr<const std::vector<uint8_t>> calm; // 按格：CALM_POND / CALM_RIM（要画的湖塘的范围格 / 外面一圈，set_calm_cells），0 = 照常
    CoverBlend cover_blend;
    std::shared_ptr<const TerrainSurfaceOverlay> surface_overlay;
    // 改地形（切片十一，terrain_edits.h）：主线程换一份新的、后台线程（建地面块、量高、导航格）照读；锁只护着指针，
    // 外包框放在原子量里——框外的取样（绝大多数）不上锁。拷贝之间共用同一份
    struct EditSlot {
        std::mutex mutex;
        std::shared_ptr<const TerrainEdits> edits;
        std::atomic<double> min_x{ 1.0 }, min_z{ 1.0 }, max_x{ -1.0 }, max_z{ -1.0 };
        std::atomic<bool> has_macro{false};
    };
    std::shared_ptr<EditSlot> edit_slot = std::make_shared<EditSlot>();

public:
    static constexpr double COAST_AMP_M = 28.0; // 岸线噪声幅度：岸线最多进退这么多
    static constexpr double COAST_FEATURE_M = 90.0;

    WorldTerrain() = default;
    // p_grid 须比本对象活得久。栅格有水文就按 p_river_rules 建河网
    WorldTerrain(const WorldGrid &p_grid, const std::vector<WorldIsland> &p_islands, uint64_t p_seed, const RiverRules &p_river_rules = RiverRules());

    const WorldGrid &get_grid() const { return *grid; }
    // 湖塘（lakes.tsv，W1a）：塘格（CALM_POND）与外面一圈塘岸格（CALM_RIM）的细节噪声幅度取 0；塘岸那一圈的格高插值不低于格间的线性内插。
    // 细节是游戏自己加的米级起伏，比生成器 2 m 以内的塘还深；Catmull-Rom 在塘岸外陡降处会冲到水位以下，湿区漏出塘岸。
    // 塘岸格都不低于溢口，两格之间按线性内插就挡得住水：塘的范围与水位照生成器的数据，塘里仍是光滑的曲面。都按格双线性过渡，再外一格回到原样。
    // 要在建任何地面块之前设，之后不再变
    static constexpr uint8_t CALM_POND = 1, CALM_RIM = 2;
    void set_calm_cells(std::shared_ptr<const std::vector<uint8_t>> p_calm) { calm = std::move(p_calm); }
    bool valid() const { return grid && !grid->empty(); }
    const WorldIsland &island_info(int p_id) const;
    const IslandBody &island_body_of(int p_id) const;
    // 所有岛底能垂到的最低处（含岩棱起伏的上限），云海要在它之下
    double lowest_bottom() const;
    const WorldRivers &get_rivers() const { return *rivers; }
    bool has_rivers() const { return rivers && !rivers->empty(); }
    const CoverBlend &get_cover() const { return cover_blend; }
    // 这一点各地表类的份额；p_footprint = 取样间距（远处的粗网格传格距，过渡带跟着放宽）；挂有地表叠层时叠加纯几何地皮覆写
    CoverMix cover(const CoverStencil &p_stencil, double p_x, double p_z, double p_footprint = 0.0) const {
        CoverMix m = cover_blend.mix(p_stencil, p_x, p_z, p_footprint);
        if (const auto ov = get_surface_overlay()) {
            ov->shape_cover(p_x, p_z, p_footprint, m);
        }
        return m;
    }
    CoverMix cover(double p_x, double p_z, double p_footprint = 0.0) const {
        return cover(cover_blend.stencil(p_x, p_z), p_x, p_z, p_footprint);
    }

    double coast_noise(double p_x, double p_z) const; // 约 [-1, 1]
    double detail(double p_x, double p_z) const; // 米
    double base_height(double p_x, double p_z, double *r_pond = nullptr) const; // 源高程插值，同时可返回本岛湖底格心的连续权重
    TerrainSample sample(double p_x, double p_z, bool p_query_stream = true, bool p_defer_hollow = false) const;
    // 不算停机坪的原地形（码头选址就在它上面量）
    TerrainSample sample_raw(double p_x, double p_z, bool p_query_stream = true, bool p_defer_hollow = false) const;
    TerrainSample contact_sample(double p_x,double p_z,const IslandBodySnapshot &ib) const;
    void set_watershed(std::shared_ptr<const skyisle::island::WatershedGeometry> source, int island = -1) {
        watersheds.clear();
        set_island_watershed(island, std::move(source));
    }
    void set_island_watershed(int island, WatershedPtr source) {
        if (source) watersheds[island] = std::move(source);
        else watersheds.erase(island);
    }
    const skyisle::island::WatershedGeometry *get_watershed_at(int island) const {
        auto it=watersheds.find(island);
        if (it==watersheds.end()) it=watersheds.find(-1);
        return it==watersheds.end() ? nullptr : it->second.get();
    }
    bool has_watershed_at(int island) const { return get_watershed_at(island) != nullptr; }
    bool uses_group_rivers() const { return !watersheds.count(-1); }
    bool has_watershed() const { return !watersheds.empty(); }
    const auto &watershed_sources() const { return watersheds; }
    // 主线程发布，后台查询持有独立的只读引用。组装阶段也可在加载线程调用。
    void set_island_body(int p_island, std::shared_ptr<const IslandBodySnapshot> p_source);
    void set_macro_edits(int island, std::shared_ptr<const MacroTerrainEdits> edits);
    std::shared_ptr<const IslandBodySnapshot> macro_at(double x,double z) const;
    std::shared_ptr<const IslandBodySnapshot> get_island_body_at(int p_island) const;
    bool has_island_body_at(int p_island) const { return bool(get_island_body_at(p_island)); }
    bool has_island_body() const;
    std::shared_ptr<const IslandBodySources> island_body_sources() const { return std::atomic_load(&island_bodies); }
    WorldTerrain copy_for_map(const WorldGrid &p_grid) const {
        WorldTerrain out;
        out.grid=&p_grid;
        out.seed=seed; out.islands=islands; out.bodies=bodies;
        out.rivers=rivers; out.watersheds=watersheds; out.calm=calm;
        out.island_bodies=island_body_sources();
        out.edit_slot->has_macro.store(edit_slot->has_macro.load());
        out.cover_blend=CoverBlend(p_grid,seed,cover_blend.get_rules());
        out.set_surface_overlay(get_surface_overlay());
        out.set_edits(get_edits());
        return out;
    }

    // 与业务无关的可选纯几何地表覆写叠层（nullptr = 100% 原始自然地形；支持运行时原子切换）
    void set_surface_overlay(std::shared_ptr<const TerrainSurfaceOverlay> p_overlay) {
        std::atomic_store(&surface_overlay, std::move(p_overlay));
    }
    std::shared_ptr<const TerrainSurfaceOverlay> get_surface_overlay() const {
        return std::atomic_load(&surface_overlay);
    }
    bool has_surface_overlay_near(double p_x, double p_z, double p_margin = 0.0) const {
        const auto ov = get_surface_overlay();
        return ov && ov->active_near(p_x, p_z, p_margin);
    }
    bool excludes_water(double p_x, double p_z, double p_margin = 0.0) const {
        const auto ov = get_surface_overlay();
        return ov && ov->excludes_water(p_x, p_z, p_margin);
    }
    bool excludes_water_box(double p_x0, double p_z0, double p_x1, double p_z1, double p_margin = 0.0) const {
        const auto ov = get_surface_overlay();
        return ov && ov->excludes_water_box(p_x0, p_z0, p_x1, p_z1, p_margin);
    }
    uint8_t surface_zones(double p_x, double p_z, double p_margin = 0.0) const {
        const auto ov = get_surface_overlay();
        return ov ? ov->zone_mask(p_x, p_z, p_margin) : 0;
    }
    bool clears_scatter(double p_x, double p_z, double p_margin = 0.0) const {
        const auto ov = get_surface_overlay();
        return ov && ov->clears_scatter(p_x, p_z, p_margin);
    }
    // 只问有没有地（比 sample 省：不算高度）
    bool is_land(double p_x, double p_z) const;
    // 只要顶面（没有地返回 false）：玩家改过的地方加上改动（切片十一），玩法都问它
    bool surface(double p_x, double p_z, double &r_y) const;
    // 已按岛号查过同一点的连续床时，复用该次采样，仍应用全部游戏地面改动。
    bool island_body_surface(double p_x, double p_z, const skyisle::island::ContinuousSurfaceSample &p_surface, double &r_y,
            bool p_include_edits = true) const;
    // 原地形的顶面（不算玩家的改动）：散布、采场规划要按坐标哈希逐位确定，不许随改动变
    bool surface_natural(double p_x, double p_z, double &r_y) const;

    // 改地形：换一份（nullptr / 空的 = 没有改动）；此刻的那份；一点比原地形高多少（线程安全）
    void set_edits(const std::shared_ptr<const TerrainEdits> &p_edits);
    std::shared_ptr<const TerrainEdits> get_edits() const;
    double edit_delta(double p_x, double p_z) const;
};
