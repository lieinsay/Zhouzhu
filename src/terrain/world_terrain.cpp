#include "world_terrain.h"
#include "island_body_view.h"
#include "macro_geology.h"
#include "watershed_view.h"

#include <algorithm>
#include <cmath>

#include "planet/planet_frame.h"

namespace {

int64_t pad_key(int p_i, int p_j) {
    return (int64_t(p_i) << 32) ^ int64_t(uint32_t(p_j));
}

// Equal-spacing Fritsch–Butland slopes. Both ends of an interval stay within
// the surveyed height range even where an adjacent steep hillside turns flat.
double lake_profile(double a, double b, double c, double d, double t) {
    auto tangent=[](double left,double right) {
        return left*right>0.0 ? 2.0*left*right/(left+right) : 0.0;
    };
    const double rise=c-b, m0=tangent(b-a,rise), m1=tangent(rise,d-c);
    return b+t*(m0+t*(3.0*rise-2.0*m0-m1+t*(m0+m1-2.0*rise)));
}

// 地表类（world.json landcover.classes 的下标）→ 细节噪声幅度（米）
constexpr double DETAIL_AMP[] = {
    0.0, // 虚空
    6.0, // 崖缘
    7.0, // 裸岩
    4.0, // 高山草甸
    3.5, // 林地
    3.5, // 灌丛
    2.5, // 草坡
    1.0, // 可耕地
    1.0, // 梯田
    0.5, // 湿地
    0.3, // 河道
    0.3, // 湖
};
constexpr int DETAIL_CLASSES = int(sizeof(DETAIL_AMP) / sizeof(DETAIL_AMP[0]));
constexpr double DETAIL_FEATURE_M = 240.0;
constexpr int DETAIL_OCTAVES = 6; // 240 m → 7.5 m

// 地形区（栅格 v3 的 zone，skyisle-gen 按 4 km 窗内起伏与相对高度分的）→ 细节幅度倍率，与一层 100 m 格量不出的岩梁起伏（米）。
// 生成器的 100 m 格把山地抹得和台地一样圆：山里要更碎、多出几百米一道的梁；台地与河谷更平
constexpr double ZONE_GAIN[] = {
    1.0, // 虚空（岸线外推出来的地）
    2.2, // 高山
    1.8, // 山地
    1.3, // 丘陵
    0.8, // 台地平原
    0.6, // 河谷
    1.4, // 崖缘
    0.3, // 水域
};
constexpr double ZONE_RIDGE_M[] = { 0.0, 14.0, 9.0, 4.0, 0.0, 0.0, 2.0, 0.0 };
constexpr int ZONE_CLASSES = int(sizeof(ZONE_GAIN) / sizeof(ZONE_GAIN[0]));
constexpr double RIDGE_FEATURE_M = 700.0;
constexpr double UNDERSIDE_AMP_M = 8.0;
constexpr double UNDERSIDE_FEATURE_M = 160.0;
// 岛体：龙骨深 = KEEL_K · R^KEEL_EXP（R = 最深岸距，米）；崖壁 = 龙骨的 WALL_SHARE，夹在 WALL_MIN..WALL_MAX；
// 龙骨再按岛底最低 VerticalDatum::ISLAND_BOTTOM_MIN_Y 收短（浮高计划 F3）
constexpr double KEEL_K = 25.0, KEEL_EXP = 0.5;
constexpr double WALL_SHARE = 0.12, WALL_MIN_M = 30.0, WALL_MAX_M = 160.0;
// 岛底的岩棱：幅度 = 龙骨深 × 这个份额（崖脚处收到零），几百米一道
constexpr double RIB_SHARE = 0.07, RIB_FEATURE_M = 900.0;
constexpr double MIN_THICKNESS_M = 2.0;

constexpr uint64_t STREAM_COAST = 1;
constexpr uint64_t STREAM_DETAIL = 2;
constexpr uint64_t STREAM_UNDERSIDE = 3;
constexpr uint64_t STREAM_RIDGE = 4;
constexpr uint64_t STREAM_RIB = 5;

// [0, 1] 夹住的 smoothstep
double smooth01(double t) {
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// 常水床至天然高水位的相对位置用于铺设泥沙和岸草。河段取断面粒径、槽深和
// 平岸高，湖滩须能经真实鞍部接上洪水，不能从高程相近推定在同一湖盆。
BankSurface bank_surface(const IslandBodySnapshot &snap,const skyisle::island::ContinuousSurfaceSample &sf,
        double x,double z) {
    BankSurface out;
    out.grain=1.f;
    const auto &body=*snap.body;
    if (sf.reach_id>=0) {
        const auto &st=body.reaches[sf.reach_id].stations;
        if (st.size()>1) {
            auto b=std::lower_bound(st.begin()+1,st.end(),sf.reach_s_m,[](const auto &p,double s){return p.s_m<s;});
            if (b==st.end()) --b;
            const auto &a=*(b-1);
            const double t=std::clamp((sf.reach_s_m-a.s_m)/std::max(1.e-6,b->s_m-a.s_m),0.,1.);
            const double grain=a.d50_mm+t*(b->d50_mm-a.d50_mm);
            // 断面粒径只在河谷覆盖的区域生效，流出断面索引时也不切出白砂边。
            out.grain+=float(grain/(grain+32.)*smooth01(sf.chan_valley_w));
            const double top=a.z_orig+t*(b->z_orig-a.z_orig);
            const double depth=a.d_bf_m+t*(b->d_bf_m-a.d_bf_m);
            out.drawdown=float(smooth01((top-sf.ground_y)/std::max(.01,depth))*std::clamp(sf.chan_valley_w,0.,1.));
        }
    }
    if (!body.buckets.empty() && !snap.natural_lake_flood.lake_stage_m.empty()) {
        const int c=std::clamp(int(std::floor((x-body.x0_m)/body.CHUNK_SIZE_M)),0,body.bucket_cols-1);
        const int r=std::clamp(int(std::floor((z-body.z0_m)/body.CHUNK_SIZE_M)),0,body.bucket_rows-1);
        double lake_band=0.;
        for (int id:body.buckets[size_t(r)*body.bucket_cols+c].lake_ids) {
            const auto &a=body.lakes[id].access;
            const double high=snap.natural_lake_flood.lake_stage_m[id];
            if (sf.ground_y>=high || x<a.west || z<a.north ||
                    x>=a.west+(a.cols-1)*a.step || z>=a.north+(a.rows-1)*a.step) continue;
            // 常水溢口到天然洪水上限的沉积带。可达水头已含沿途损失；
            // 同一损失只从实床上方的可用水柱中扣一次，绝不按有无损失切断。
            const auto &lake=body.spatial_lake(id);
            const double low=lake.spill_m;
            const double head=skyisle::island::lake_storage::sample_lake_access(lake,x,z);
            const double loss=skyisle::island::lake_storage::sample_lake_spill_loss(lake,x,z);
            const double margin=high-std::max(head,sf.ground_y+loss);
            lake_band=std::max(lake_band,smooth01(margin/std::max(.01,high-low)));
        }
        // 只给河道沉积尚未覆盖的份额叠加湖滩。换日时实际湿润深度仍由水情单独更新。
        out.drawdown+=float((1.-out.drawdown)*lake_band);
    }
    return out;
}

float island_body_bank(const skyisle::island::ContinuousSurfaceSample &sf) {
    return float(std::clamp((sf.chan_valley_w-0.12)/0.78,0.,1.));
}

} // namespace

IslandBody island_body(const WorldIsland &p_island) {
    IslandBody b;
    // 龙骨只按岛的尺度（浮高计划 Z2）：生成器的 keel_m 是崖脚的高程（岸缘 − 崖高），不是深度——原先拿它与 25·√R 取大，
    // 浮高以前它只有一两百米、从来赢不了；岛整座往上浮 δ 以后它跟着涨，高岛的龙骨会随浮高变长。岛体厚度不该随浮高变（F3），所以不再用它
    b.keel_m = KEEL_K * std::pow(std::max(1.0, p_island.max_shore_m), KEEL_EXP);
    b.wall_m = std::max(p_island.cliff_m, std::clamp(WALL_SHARE * b.keel_m, WALL_MIN_M, WALL_MAX_M));
    // 浮高计划 F3：岛底连岩棱（龙骨的 RIB_SHARE）与起伏（UNDERSIDE_AMP_M）的最深处不低于云带顶之上 1000 m——超了收短龙骨，崖壁照未收短的龙骨定（不变）
    const double room = p_island.rim_m - b.wall_m - UNDERSIDE_AMP_M - VerticalDatum::ISLAND_BOTTOM_MIN_Y;
    b.keel_m = std::min(b.keel_m, std::max(0.0, room / (1.0 + RIB_SHARE)));
    return b;
}

double island_lowest(const WorldIsland &p_island, const IslandBody &p_body) {
    return p_island.rim_m - p_body.wall_m - p_body.keel_m * (1.0 + RIB_SHARE) - UNDERSIDE_AMP_M;
}

WorldTerrain::WorldTerrain(const WorldGrid &p_grid, const std::vector<WorldIsland> &p_islands, uint64_t p_seed, const RiverRules &p_river_rules) :
        grid(&p_grid), seed(p_seed), cover_blend(p_grid, p_seed) {
    int top = 0;
    for (const WorldIsland &isl : p_islands) {
        top = std::max(top, isl.id);
    }
    for (uint8_t id : p_grid.island) {
        top = std::max(top, int(id));
    }
    islands.resize(size_t(top) + 1);
    for (size_t k = 0; k < islands.size(); k++) {
        islands[k].id = int(k);
    }
    for (const WorldIsland &isl : p_islands) {
        if (isl.id >= 0) {
            islands[size_t(isl.id)] = isl;
        }
    }
    bodies.resize(islands.size());
    for (size_t k = 0; k < islands.size(); k++) {
        bodies[k] = island_body(islands[k]);
    }
    rivers = WorldRivers::build(p_grid, p_river_rules, p_seed, [this](double x, double z) {
        return grid->shore_at(x, z) + (grid->source_landscape ? 0.0 : COAST_AMP_M) * coast_noise(x, z);
    });
}

const WorldIsland &WorldTerrain::island_info(int p_id) const {
    return islands[size_t(std::clamp(p_id, 0, int(islands.size()) - 1))];
}

const IslandBody &WorldTerrain::island_body_of(int p_id) const {
    return bodies[size_t(std::clamp(p_id, 0, int(bodies.size()) - 1))];
}

double WorldTerrain::lowest_bottom() const {
    double low = 1e18;
    const auto sources=island_body_sources();
    for (size_t k = 0; k < islands.size(); k++) {
        if (sources) {
            auto source=sources->find(islands[k].id);
            if (source!=sources->end()) { low=std::min(low,island_body_lower_bound(*source->second->body)); continue; }
        }
        low=std::min(low, island_lowest(islands[k], bodies[k]));
    }
    return islands.empty() ? 0.0 : low;
}

void WorldTerrain::set_island_body(int p_island, std::shared_ptr<const IslandBodySnapshot> p_source) {
    const auto old=island_body_sources();
    auto next=old ? std::make_shared<IslandBodySources>(*old) : std::make_shared<IslandBodySources>();
    if (p_source && next->count(p_island) && next->at(p_island)->macro &&
        next->at(p_island)->body==p_source->body && !p_source->macro) {
        auto updated=std::make_shared<IslandBodySnapshot>(*p_source);
        updated->macro=next->at(p_island)->macro;
        p_source=std::move(updated);
    }
    if (p_source) (*next)[p_island]=std::move(p_source);
    else next->erase(p_island);
    std::atomic_store(&island_bodies,std::shared_ptr<const IslandBodySources>(std::move(next)));
}

// 与岛体一起原子发布，读者取得的始终是相互匹配的地层、改地和水情。
void WorldTerrain::set_macro_edits(int island,std::shared_ptr<const MacroTerrainEdits> edits) {
    const auto current=island_body_sources();
    if (!current || !current->count(island)) return;
    auto next=std::make_shared<IslandBodySources>(*current);
    auto copy=std::make_shared<IslandBodySnapshot>(*next->at(island));
    copy->macro=std::move(edits);
    (*next)[island]=std::move(copy);
    const bool active=std::any_of(next->begin(),next->end(),[](const auto &e) {
        return e.second->macro && !e.second->macro->empty();
    });
    if (active) edit_slot->has_macro.store(true);
    std::atomic_store(&island_bodies,std::shared_ptr<const IslandBodySources>(std::move(next)));
    if (!active) edit_slot->has_macro.store(false);
}

std::shared_ptr<const IslandBodySnapshot> WorldTerrain::macro_at(double x,double z) const {
    if (!edit_slot->has_macro.load(std::memory_order_relaxed)) return {};
    auto ib=get_island_body_at(grid->island[grid->nearest_cell(x,z)]);
    return ib && ib->macro && ib->macro->at(x,z) ? ib : nullptr;
}

std::shared_ptr<const IslandBodySnapshot> WorldTerrain::get_island_body_at(int p_island) const {
    const auto sources=island_body_sources();
    if (!sources) return {};
    const auto it=sources->find(p_island);
    return it!=sources->end() ? it->second : nullptr;
}

bool WorldTerrain::has_island_body() const {
    const auto sources=island_body_sources();
    return sources && !sources->empty();
}

double WorldTerrain::coast_noise(double p_x, double p_z) const {
    return hash_fbm(seed ^ STREAM_COAST, p_x, p_z, COAST_FEATURE_M, 4, 0.55);
}

double WorldTerrain::detail(double p_x, double p_z) const {
    // 幅度按四邻格双线性过渡：取最近格的话，格界上会有一道台阶
    const WorldGrid &g = *grid;
    const double fc = g.col_of(p_x), fr = g.row_of(p_z);
    const int c = int(std::floor(fc)), r = int(std::floor(fr));
    const double tc = fc - c, tr = fr - r;
    const bool zoned = !g.zone.empty();
    auto zone_of = [&](size_t k) {
        const int z = zoned ? g.zone[k] : 0;
        return z < ZONE_CLASSES ? z : 0;
    };
    auto amp = [&](int rr, int cc) {
        rr = std::clamp(rr, 0, g.rows - 1);
        cc = std::clamp(cc, 0, g.cols - 1);
        const size_t k = g.index(rr, cc);
        if (calm && (*calm)[k] != 0) {
            return 0.0;
        }
        const int cls = g.landcover[k];
        const double base = cls > 0 && cls < DETAIL_CLASSES ? DETAIL_AMP[cls] : 2.0; // 虚空格（岸线外推出来的地）按草坡算
        return base * ZONE_GAIN[zone_of(k)];
    };
    auto ridge = [&](int rr, int cc) {
        return ZONE_RIDGE_M[zone_of(g.index(std::clamp(rr, 0, g.rows - 1), std::clamp(cc, 0, g.cols - 1)))];
    };
    auto bilinear = [&](const auto &f) {
        const double a = f(r, c) + (f(r, c + 1) - f(r, c)) * tc;
        const double b = f(r + 1, c) + (f(r + 1, c + 1) - f(r + 1, c)) * tc;
        return a + (b - a) * tr;
    };
    double out = bilinear(amp) * hash_fbm(seed ^ STREAM_DETAIL, p_x, p_z, DETAIL_FEATURE_M, DETAIL_OCTAVES);
    if (zoned && !g.source_landscape) {
        const double rm = bilinear(ridge);
        if (rm > 0.0) {
            out += rm * hash_fbm(seed ^ STREAM_RIDGE, p_x, p_z, RIDGE_FEATURE_M, 3);
        }
    }
    return g.source_landscape ? std::clamp(out, -3.0, 3.0) : out;
}

double WorldTerrain::base_height(double p_x, double p_z, double *r_pond) const {
    const WorldGrid &g = *grid;
    if (r_pond) *r_pond = 0.0;
    if (!calm) {
        return g.height_at(p_x, p_z);
    }
    const double fc = g.col_of(p_x), fr = g.row_of(p_z);
    const int c = int(std::floor(fc)), r = int(std::floor(fr));
    const double tc = fc - c, tr = fr - r;
    auto at = [&](int rr, int cc) { return g.index(std::clamp(rr, 0, g.rows - 1), std::clamp(cc, 0, g.cols - 1)); };
    const size_t k00 = at(r, c), k01 = at(r, c + 1), k10 = at(r + 1, c), k11 = at(r + 1, c + 1);
    const std::vector<uint8_t> &m = *calm;
    auto lerp2 = [&](double a00, double a01, double a10, double a11) {
        const double a = a00 + (a01 - a00) * tc, b = a10 + (a11 - a10) * tc;
        return a + (b - a) * tr;
    };
    if (!(m[k00] || m[k01] || m[k10] || m[k11])) return g.height_at(p_x,p_z);
    const size_t nearest=g.nearest_cell(p_x,p_z);
    auto same_island=[&](size_t k) { return g.island.empty() || g.island[k]==g.island[nearest]; };
    auto coverage=[&](uint8_t type) {
        auto is=[&](size_t k) { return m[k]==type && same_island(k) ? 1.0 : 0.0; };
        return lerp2(is(k00),is(k01),is(k10),is(k11));
    };
    const double pond=coverage(CALM_POND),rim=coverage(CALM_RIM),support=pond+rim;
    if (r_pond) *r_pond=pond;
    if (support<=0.0) return g.height_at(p_x,p_z);
    auto altitude=[&](int rr,int cc) {
        rr=std::clamp(rr,0,g.rows-1); cc=std::clamp(cc,0,g.cols-1);
        size_t k=g.index(rr,cc);
        if (same_island(k)) return double(g.height[k]);
        // Extend this island's heights across its own edge. The centre of the
        // query is always within two grid intervals of every stencil sample.
        int best=9; k=nearest;
        for (int y=std::max(0,rr-2);y<=std::min(g.rows-1,rr+2);++y)
            for (int x=std::max(0,cc-2);x<=std::min(g.cols-1,cc+2);++x) {
                const int distance=(rr-y)*(rr-y)+(cc-x)*(cc-x);
                const size_t cell=g.index(y,x);
                if (distance<best && same_island(cell)) { best=distance; k=cell; }
            }
        return double(g.height[k]);
    };
    double h[4][4],row[4];
    for (int i=0;i<4;++i) {
        for (int j=0;j<4;++j) h[i][j]=altitude(r+i-1,c+j-1);
        row[i]=lake_profile(h[i][0],h[i][1],h[i][2],h[i][3],tc);
    }
    const double bounded=lake_profile(row[0],row[1],row[2],row[3],tr);
    const double linear=lerp2(h[1][1],h[1][2],h[2][1],h[2][2]);
    const double bed=bounded+std::max(0.0,linear-bounded)*rim;
    if (support>=1.0) return bed;
    const double outer=g.height_at(p_x,p_z);
    return outer+support*(bed-outer);
}

TerrainSample WorldTerrain::body_sample(double p_x,double p_z,const IslandBodySnapshot &ib,TerrainSample s,
        bool p_query_stream,bool p_defer_hollow,bool p_contact) const {
    if (ib.macro && ib.macro->at(p_x,p_z)) {
        const auto c=MacroGeology::resolve(*ib.body,ib.macro.get(),p_x,p_z);
        if (c.edited) {
            s.land=c.valid_land;
            s.macro_edited=true;
            s.through_void=c.through_void;
            s.top=c.top_y;
            s.bottom=c.bottom_y;
            s.shore=ib.body->sample_surface(p_x,p_z).coast_dist_m;
            s.soil_m=0;
            s.lith=c.bedrock_lith;
            s.surface_mat=c.surface_mat;
            s.landcover=0;
            return s;
        }
    }
    // 只有码头坪按岸带份额让河。保守覆盖整个码头桶，避免精简碰撞采样改变削坡。
    const bool geometry_only=p_contact && (pad_buckets.empty() ||
            !pad_buckets.count(pad_key(int(std::floor(p_z/PAD_BUCKET_M)),int(std::floor(p_x/PAD_BUCKET_M)))));
    const auto sf=geometry_only ? ib.body->sample_collision_surface(p_x,p_z) : ib.body->sample_surface(p_x,p_z);
    s.soil_m=float(sf.soil_m);
    s.surface_mat=sf.surface_mat;
    s.shore=sf.coast_dist_m; s.land=sf.land; s.top=sf.ground_y;
    s.bottom=std::min(s.top-2.,std::max(VerticalDatum::ISLAND_BOTTOM_MIN_Y,sf.bottom_y));
    if (geometry_only) {
        s.source_surface={float(sf.nx),float(sf.ny),float(sf.nz),0.f,0.f};
        return s;
    }
    s.lith=sf.bedrock_lith;
    // 河岸、湖岸和覆土坡沿用源场法线，陡坡本身不能证明有裸岩硬棱。
    s.rockwall=sf.zone==4 && sf.soil_m<0.08 ? float(std::max(1.,sf.slope_deg)) : 0.f;
    const double rock=1.-smooth01((sf.soil_m-0.08)/0.32);
    const double channel=smooth01((sf.chan_valley_w-0.88)/0.34);
    const double talus=sf.surface_mat==skyisle::island::SUB_TALUS ? 0.35*smooth01((sf.talus_m-0.15)/0.45) : 0.;
    const double gravel=(1.-rock)*std::max(channel,talus);
    // 薄覆土露岩门槛为 8 cm。若这层主要是冲积物，缓坡还会露出砂砾，
    // 不能将带薄砾层的石灰岩滩一概画成整片浅色裸岩。盖土加厚或转陡时退出。
    const double veneer=ib.body->alluvial_banks && rock>0. && sf.alluvium_m>0. ?
            rock*smooth01(sf.alluvium_m/.08)*(1.-smooth01((sf.soil_m-sf.alluvium_m)/.08))*
                    smooth01((sf.ny-.70)/.20) : 0.;
    s.source_surface={float(sf.nx),float(sf.ny),float(sf.nz),float(rock-veneer),float(gravel+veneer)};
    s.bed=float(gravel);
    s.bank=island_body_bank(sf);
    // 冲积漫滩的外缘按实际沉积厚度与河谷份额渐退，保留稀疏岸草的季相。
    if (ib.body->alluvial_banks)
        s.bank=std::max(s.bank,float(std::clamp(sf.chan_valley_w,0.,1.)*smooth01(sf.alluvium_m/.4)));
    // 码头让河和对角线仍用完整床面、岸带份额与解析法线。碰撞无需求当日光学属性。
    if (p_contact) return s;
    if (sf.land) {
        const double sat=std::clamp(ib.water.topsoil_saturation,0.,1.);
        const double drain=(sf.surface_mat==skyisle::island::SUB_TALUS || (s.rockwall>0 && rock>0.65)) ? 0.5 : 1.;
        s.rain_site={float(drain),island_body_puddle_weight(sf,0.,1.),float(sf.reach_n_m),float(sf.reach_s_m),
            s.island,sf.reach_id,sf.ground_y};
        s.runoff_wetness=float(smooth01((sat-0.20)/0.80)*drain);
        // 地皮不消费 stream。只有合格的平坦残积土还须查水位以排除 Tier-1。
        if (s.rain_site.puddle_capacity>0.f && ib.body->alluvial_banks &&
                (sf.ridge_convex_m>=0. || (!p_defer_hollow && !island_body_hollow(*ib.body,p_x,p_z,sf))))
            s.rain_site.puddle_capacity=0.f;
        const float dry_weight=s.rain_site.puddle_capacity>0.f ? island_body_puddle_weight(sf,0.,sat) : 0.f;
        if (!p_query_stream) {
            if (ib.body->alluvial_banks) s.bank_surface=bank_surface(ib,sf,p_x,p_z);
            island_body_refresh_rain(ib,s.rain_site,p_x,p_z,s.runoff_wetness,s.puddle_weight,s.bank_surface.depth);
        } else {
            const auto water=island_body_water_at(ib,p_x,p_z,sf,sf.ground_y);
            s.stream=water.depth>=ISLAND_BODY_WET_DEPTH_M && water.lake<0;
            s.puddle_weight=water.depth<ISLAND_BODY_WET_DEPTH_M ? dry_weight : 0.f;
        }
    }
    return s;
}

TerrainSample WorldTerrain::contact_sample(double p_x,double p_z,const IslandBodySnapshot &ib) const {
    TerrainSample s;
    s.island=ib.island;
    return apply_surface_works(p_x,p_z,body_sample(p_x,p_z,ib,s,false,true,true));
}

TerrainSample WorldTerrain::sample_raw(double p_x, double p_z, bool p_query_stream, bool p_defer_hollow) const {
    TerrainSample s;
    const WorldGrid &g = *grid;
    const size_t cell = g.nearest_cell(p_x, p_z);
    s.island = g.island[cell];
    s.landcover = g.landcover[cell];
    if (const auto ib=get_island_body_at(s.island))
        return body_sample(p_x,p_z,*ib,s,p_query_stream,p_defer_hollow,false);
    s.shore = g.shore_at(p_x, p_z) + (grid->source_landscape ? 0.0 : COAST_AMP_M) * coast_noise(p_x, p_z);
    s.stream = g.stream[cell] != 0;
    if (!g.lith.empty()) s.lith = g.lith[cell];
    if (!g.rockwall.empty()) s.rockwall = g.rockwall[cell];
    s.land = s.shore > 0.0;
    if(const auto *watershed=get_watershed_at(s.island)) {
        const bool in_grid=p_x>=watershed->x0 && p_z>=watershed->z0 &&
                p_x<=watershed->x0+(watershed->background.W-1)*watershed->res &&
                p_z<=watershed->z0+(watershed->background.H-1)*watershed->res;
        s.top=in_grid ? watershed->ground(p_x,p_z,s.island,&s.source_surface) : g.height_at(p_x,p_z);
        int kind=0;
        const skyisle::island::WaterBedFace* face=nullptr;
        const double level=watershed->stage(p_x,p_z,s.island,&kind,&face);
        if(kind==3 && face && level>s.top)
            s.runoff_wetness=float(std::min(1.,(level-s.top)/watershed_render_resolution(*face)));
        // A passing rain film does not turn the underlying soil into a gravel bed.
        s.stream = level>s.top && kind!=3;
        s.bed=s.stream ? 1.0f:0.0f;s.bank=s.bed;
    } else if (rivers && rivers->from_source()) {
        double pond = 0.0;
        const double base = base_height(p_x, p_z, &pond), detail_m = detail(p_x, p_z);
        const RiverGround ground = rivers->ground(p_x, p_z, base, detail_m);
        // A broad source floodplain can extend across a separate surveyed lake.
        // Preserve its measured bed outside the river's own channel. Bilinear
        // lake membership joins the two surfaces continuously between samples.
        const double keep_bed = pond * (1.0 - ground.bed);
        s.top = ground.top + keep_bed * (base + detail_m - ground.top);
        s.bed = ground.bed;
        s.bank = float(ground.bank * (1.0 - keep_bed));
    } else {
        RiverHit hits[WorldRivers::MAX_HITS];
        const int n_hits = rivers ? rivers->near(p_x, p_z, hits, WorldRivers::MAX_HITS) : 0;
        if (n_hits == 0) {
            s.top = base_height(p_x, p_z) + detail(p_x, p_z);
        } else {
            // 旧包仍沿用原有横断面，不迁移历史河网。
            const RiverRules &rr = rivers->get_rules();
            double fade = 1.0;
            for (int k = 0; k < n_hits; k++) {
                fade = std::min(fade, smooth01((hits[k].distance - hits[k].at.core(hits[k].side)) / rr.blend_m));
            }
            const double natural = base_height(p_x, p_z) + fade * detail(p_x, p_z);
            double top = 1e18;
            for (int k = 0; k < n_hits; k++) {
                const RiverHit &h = hits[k];
                const double target = river_profile(h.at, h.distance, rr);
                const double w = 1.0 - smooth01((h.distance - h.at.core(h.side)) / rr.blend_m);
                top = std::min(top, natural + w * (target - natural));
                s.bed = std::max(s.bed, float(1.0 - smooth01((h.distance - h.at.half()) / 1.5)));
                s.bank = std::max(s.bank, float(w));
            }
            s.top = top;
        }
    }
    const WorldIsland &isl = island_info(s.island);
    const double inward = std::clamp(s.shore / std::max(1.0, isl.max_shore_m), 0.0, 1.0);
    const IslandBody &body = island_body_of(s.island);
    const double hang = std::sqrt(inward);
    s.bottom = isl.rim_m - body.wall_m - body.keel_m * hang + UNDERSIDE_AMP_M * hash_fbm(seed ^ STREAM_UNDERSIDE, p_x, p_z, UNDERSIDE_FEATURE_M, 3) +
            RIB_SHARE * body.keel_m * hang * hash_fbm(seed ^ STREAM_RIB, p_x, p_z, RIB_FEATURE_M, 4);
    s.bottom = std::min(s.bottom, s.top - MIN_THICKNESS_M);
    return s;
}

void WorldTerrain::set_pads(const std::vector<DockPlan> &p_pads) {
    pads.clear();
    pad_buckets.clear();
    for (const DockPlan &pad : p_pads) {
        if (!pad.ok) {
            continue;
        }
        const int index = int(pads.size());
        pads.push_back(pad);
        const double reach = pad.apron_m + PAD_REACH_M;
        const int i0 = int(std::floor((pad.z - reach) / PAD_BUCKET_M)), i1 = int(std::floor((pad.z + reach) / PAD_BUCKET_M));
        const int j0 = int(std::floor((pad.x - reach) / PAD_BUCKET_M)), j1 = int(std::floor((pad.x + reach) / PAD_BUCKET_M));
        for (int i = i0; i <= i1; i++) {
            for (int j = j0; j <= j1; j++) {
                pad_buckets[pad_key(i, j)].push_back(index);
            }
        }
    }
}

TerrainSample WorldTerrain::sample(double p_x, double p_z, bool p_query_stream, bool p_defer_hollow) const {
    return apply_surface_works(p_x,p_z,sample_raw(p_x,p_z,p_query_stream,p_defer_hollow));
}

TerrainSample WorldTerrain::apply_surface_works(double p_x, double p_z, TerrainSample s) const {
    if (s.macro_edited) return s;
    const double source_top=s.top;
    if (!pad_buckets.empty()) {
        const auto found = pad_buckets.find(pad_key(int(std::floor(p_z / PAD_BUCKET_M)), int(std::floor(p_x / PAD_BUCKET_M))));
        if (found != pad_buckets.end()) {
            for (int index : found->second) {
                const DockPlan &pad = pads[size_t(index)];
                // 河从坪上过：坪在河道、河漫滩与渐回带里让给河（生成器常把码头放在河口）
                const double w = dock_pad_weight(pad, p_x, p_z) * (1.0 - double(s.bank));
                if (w > 0.0) {
                    s.top += w * (pad.y - s.top);
                }
            }
        }
    }
    for (const YardPlan &yard : yards) {
        if (std::abs(p_x - yard.x) <= 0.5 * (yard.length + yard.width) + YARD_REACH_M && std::abs(p_z - yard.z) <= 0.5 * (yard.length + yard.width) + YARD_REACH_M &&
                yard.outside_distance(p_x, p_z) <= YARD_REACH_M) {
            s.top = yard_carve(yard, yard_rules, p_x, p_z, s.top);
        }
    }
    if(s.top!=source_top) {s.source_surface={0,0,0,-1,0}; s.puddle_weight=0.f; s.rain_site.puddle_capacity=0.f;}
    s.bottom = std::min(s.bottom, s.top - MIN_THICKNESS_M);
    return s;
}

bool WorldTerrain::near_pad(double p_x, double p_z, double p_margin) const {
    const auto found = pad_buckets.find(pad_key(int(std::floor(p_z / PAD_BUCKET_M)), int(std::floor(p_x / PAD_BUCKET_M))));
    if (found == pad_buckets.end()) {
        return false;
    }
    for (int index : found->second) {
        const DockPlan &pad = pads[size_t(index)];
        if (std::hypot(p_x - pad.x, p_z - pad.z) <= pad.apron_m + p_margin) {
            return true;
        }
    }
    return false;
}

void WorldTerrain::set_yards(const std::vector<YardPlan> &p_yards, const YardRules &p_rules) {
    yards.clear();
    yard_rules = p_rules;
    for (const YardPlan &yard : p_yards) {
        if (yard.present) {
            yards.push_back(yard);
        }
    }
}

bool WorldTerrain::is_land(double p_x, double p_z) const {
    if (const auto ib=macro_at(p_x,p_z))
        return MacroGeology::resolve(*ib->body,ib->macro.get(),p_x,p_z).valid_land;
    if (const auto ib=get_island_body_at(grid->island[grid->nearest_cell(p_x,p_z)]))
        return ib->body->sample_surface(p_x,p_z).land;
    return grid->shore_at(p_x, p_z) + (grid->source_landscape ? 0.0 : COAST_AMP_M) * coast_noise(p_x, p_z) > 0.0;
}

bool WorldTerrain::island_body_surface(double p_x, double p_z, const skyisle::island::ContinuousSurfaceSample &sf, double &r_y,
        bool p_include_edits) const {
    if (const auto ib=macro_at(p_x,p_z)) {
        const auto c=MacroGeology::resolve(*ib->body,ib->macro.get(),p_x,p_z);
        r_y=c.top_y+(c.valid_land && p_include_edits ? edit_delta(p_x,p_z) : 0.);
        return c.valid_land;
    }
    TerrainSample s;
    s.land=sf.land;
    s.top=sf.ground_y;
    s.bottom=sf.bottom_y;
    s.bank=island_body_bank(sf);
    r_y=apply_surface_works(p_x,p_z,s).top+(sf.land && p_include_edits ? edit_delta(p_x,p_z) : 0.);
    return sf.land;
}

bool WorldTerrain::surface(double p_x, double p_z, double &r_y) const {
    if (const auto ib=get_island_body_at(grid->island[grid->nearest_cell(p_x,p_z)]))
        return island_body_surface(p_x,p_z,ib->body->sample_surface(p_x,p_z),r_y);
    const TerrainSample s = sample(p_x, p_z);
    r_y = s.top + (s.land ? edit_delta(p_x, p_z) : 0.0);
    return s.land;
}

bool WorldTerrain::surface_natural(double p_x, double p_z, double &r_y) const {
    if (const auto ib=get_island_body_at(grid->island[grid->nearest_cell(p_x,p_z)]))
        return island_body_surface(p_x,p_z,ib->body->sample_surface(p_x,p_z),r_y,false);
    const TerrainSample s = sample(p_x, p_z);
    r_y = s.top;
    return s.land;
}

void WorldTerrain::set_edits(const std::shared_ptr<const TerrainEdits> &p_edits) {
    EditSlot &slot = *edit_slot;
    std::lock_guard<std::mutex> lock(slot.mutex);
    slot.edits = p_edits && !p_edits->empty() ? p_edits : nullptr;
    // 外包框（外扩一格，免得落在框边上的点来回算错）；没有改动时框放成空的
    double x0 = 1.0, z0 = 1.0, x1 = -1.0, z1 = -1.0;
    if (slot.edits) {
        for (int64_t key : slot.edits->chunk_keys()) {
            int ci = 0, cj = 0;
            EditGrid::chunk_unkey(key, ci, cj);
            const EditGrid &g = slot.edits->get_grid();
            const double cx0 = g.cell_x(cj * EditGrid::CHUNK) - 1.0, cz0 = g.cell_z(ci * EditGrid::CHUNK) - 1.0;
            const double cx1 = g.cell_x((cj + 1) * EditGrid::CHUNK) + 1.0, cz1 = g.cell_z((ci + 1) * EditGrid::CHUNK) + 1.0;
            if (x0 > x1) {
                x0 = cx0, z0 = cz0, x1 = cx1, z1 = cz1;
            } else {
                x0 = std::min(x0, cx0), z0 = std::min(z0, cz0), x1 = std::max(x1, cx1), z1 = std::max(z1, cz1);
            }
        }
    }
    slot.min_x.store(x0);
    slot.min_z.store(z0);
    slot.max_x.store(x1);
    slot.max_z.store(z1);
}

std::shared_ptr<const TerrainEdits> WorldTerrain::get_edits() const {
    EditSlot &slot = *edit_slot;
    std::lock_guard<std::mutex> lock(slot.mutex);
    return slot.edits;
}

double WorldTerrain::edit_delta(double p_x, double p_z) const {
    const EditSlot &slot = *edit_slot;
    // 框外（绝大多数取样）不用上锁
    if (p_x < slot.min_x.load(std::memory_order_relaxed) || p_x > slot.max_x.load(std::memory_order_relaxed) ||
            p_z < slot.min_z.load(std::memory_order_relaxed) || p_z > slot.max_z.load(std::memory_order_relaxed)) {
        return 0.0;
    }
    const std::shared_ptr<const TerrainEdits> edits = get_edits();
    return edits ? edits->delta_at(p_x, p_z) : 0.0;
}
