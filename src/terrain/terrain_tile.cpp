#include "terrain_tile.h"
#include "skyisle/island/watershed_geometry.hpp"
#include "island_body_view.h"
#include "finite_grid_faces.h"
#include "macro_geology.h"
#include <unordered_set>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <set>

namespace {

constexpr GroundColor ROCK{ 0.46f, 0.43f, 0.39f };
constexpr GroundColor WET{ 0.25f, 0.40f, 0.38f }; // 溪涧边的湿地皮
constexpr GroundColor GRAVEL{ 0.50f, 0.47f, 0.41f }; // 河床的卵石
constexpr GroundColor MEADOW{ 0.30f, 0.44f, 0.27f }; // 河漫滩的湿草
constexpr GroundColor CLIFF_TOP{ 0.40f, 0.35f, 0.30f };
constexpr GroundColor CLIFF_LOW{ 0.25f, 0.22f, 0.21f };
constexpr GroundColor UNDERSIDE{ 0.20f, 0.18f, 0.18f };
constexpr GroundColor PUMICE{ 0.52f, 0.49f, 0.44f }; // 浮石的灰白层

constexpr double WALL_ROW_M = 5.0; // 崖壁竖着每这么高分一段，好染岩层（比岩层薄，层才染得出来）
constexpr int WALL_ROWS_MAX = 40;
constexpr double WALL_FADE_M = 160.0; // 崖顶往下这么深从崖顶色渐成崖脚色
constexpr double STRATA_M = 9.0; // 岩层大约这么厚
constexpr uint64_t STRATA_SEED = 0x57A7Aull;

constexpr uint64_t COLOR_SEED = 0x51EDC0105ull;
constexpr int COVER_RIVER = 10; // 地表类：河道
constexpr double ROCK_BREAKUP = 0.35; // 陡坡露岩的门槛按细噪声进退：岩成一块块斑，不是顺着坡度抹开的一片灰
constexpr double ROCK_BREAKUP_FEATURE_M = 14.0;
constexpr int UNDERSIDE_STRIDE = 4; // 须整除 TileLayout::CELLS（岛底垂上千米、带着几十米的岩棱，隔 8 格插值太粗，块与块之间裂缝）

GroundColor lerp(const GroundColor &a, const GroundColor &b, double t) {
    const float k = float(std::clamp(t, 0.0, 1.0));
    return { a.r + (b.r - a.r) * k, a.g + (b.g - a.g) * k, a.b + (b.b - a.b) * k };
}

GroundColor lith_color(int lith) {
    switch(lith) {
        case 1:return {0.72f,0.71f,0.65f};
        case 2:return {0.57f,0.49f,0.37f};
        case 3:return {0.24f,0.28f,0.28f};
        case 4:return {0.43f,0.51f,0.38f};
        case 5:return PUMICE;
        default:return ROCK;
    }
}

// 源岩性是原生格上的类别。只在格心之间连续重建显示颜色，不能把类别编号当数值插值，
// 也不能沿用地表份额的坐标扭曲；语义查询、资源与原始岩性栅格仍保持原类别。
GroundColor surface_rock_color(const WorldGrid &g, double p_x, double p_z) {
    if (g.lith.empty()) return ROCK;
    const double fc = g.col_of(p_x), fr = g.row_of(p_z);
    const int c = int(std::floor(fc)), r = int(std::floor(fr));
    auto color = [&](int rr, int cc) {
        return lith_color(g.lith[g.index(std::clamp(rr, 0, g.rows - 1), std::clamp(cc, 0, g.cols - 1))]);
    };
    return lerp(lerp(color(r, c), color(r, c + 1), fc - c),
            lerp(color(r + 1, c), color(r + 1, c + 1), fc - c), fr - r);
}

// 一个顶点的季相份额（见 TileMesh::season）
struct GroundSeason {
    uint8_t v[4] = { 0, 0, 0, 0 };
    uint8_t surface[4] = { 255, 0, 0, 0 }; // 默认用于崖壁/岛底：岩面。
    float runoff_wetness=0;
    float puddle_weight=0;
    TerrainRainSite rain_site;
    BankSurface bank;
};

constexpr int COVER_CLIFF_EDGE = 1, COVER_ALPINE = 3, COVER_FOREST = 4, COVER_SHRUB = 5, COVER_GRASS = 6, COVER_ARABLE = 7, COVER_TERRACE = 8, COVER_WETLAND = 9;

// 崖壁与岛底的岩色：上浅下深（p_t：0 崖顶 → 1 崖脚），按绝对高度一层层夹着浮石的灰白层（同一高度在各处是同一层，相邻的崖面对得上）
GroundColor rock_color(double p_y, double p_t) {
    const GroundColor base = lerp(CLIFF_TOP, CLIFF_LOW, p_t);
    const double layer = hash_fbm(STRATA_SEED, p_y / STRATA_M, 0.5, 1.0, 2);
    const GroundColor banded = lerp(base, PUMICE, std::clamp((layer - 0.15) * 1.6, 0.0, 0.55));
    const float shade = float(1.0 + 0.10 * hash_noise(STRATA_SEED + 1, p_y / (0.37 * STRATA_M), 0.25));
    return { banded.r * shade, banded.g * shade, banded.b * shade };
}

// 地皮色按这一点的地表份额混（WorldTerrain::cover，与散布同一份：地皮变色的地方就是树变稀的地方），再按坡度露岩、按河染滩与河床。
// p_sample：这一点的地形取样（河床、河漫滩的权重）；没有河网时按栅格的溪涧格染湿。
// p_footprint：顶点间距——远处的粗块过渡带放宽、细噪声退掉，免得几十米一个顶点时颜色闪成噪点
GroundColor ground_color(const WorldTerrain &p_terrain, const TerrainSample &p_sample, double p_x, double p_z, double p_normal_y, double p_footprint, GroundSeason &r_season) {
    r_season.runoff_wetness=p_sample.runoff_wetness;
    r_season.puddle_weight=p_sample.puddle_weight;
    r_season.rain_site=p_sample.rain_site;
    r_season.bank=p_sample.bank_surface;
    const CoverBlend &blend = p_terrain.get_cover();
    const CoverStencil st = blend.stencil(p_x, p_z);
    const CoverMix mix = p_terrain.cover(st, p_x, p_z, p_footprint);
    const GroundColor exposed = surface_rock_color(p_terrain.get_grid(), p_x, p_z);
    // 季相份额：草坡、高山草甸、湿地、崖缘的草、虚空外推的地（当草坡）、有河网时的「河道」滩草都是草；可耕地、梯田是田
    double herb = mix.w[0] + 0.5 * mix.w[COVER_CLIFF_EDGE] + mix.w[COVER_ALPINE] + mix.w[COVER_GRASS] + 0.7 * mix.w[COVER_WETLAND] +
            (p_terrain.has_rivers() ? mix.w[COVER_RIVER] : 0.0);
    double field = mix.w[COVER_ARABLE] + mix.w[COVER_TERRACE];
    double shrub = mix.w[COVER_SHRUB];
    double forest = mix.w[COVER_FOREST];
    GroundColor out{ 0.0f, 0.0f, 0.0f };
    for (int k = 0; k < COVER_CLASSES; k++) {
        if (mix.w[k] > 0.0f) {
            // 有河网时水面由河的网格画：「河道」格（一格 100 m，河槽只占其中几米到几十米）的地皮是滩上的湿草，不是水色
            const GroundColor c = k == 2 ? exposed :
                    k == COVER_RIVER && p_terrain.has_rivers() ? MEADOW : landcover_color(k);
            out = { out.r + mix.w[k] * c.r, out.g + mix.w[k] * c.g, out.b + mix.w[k] * c.b };
        }
    }
    // 约 30° 起露岩、45° 全岩；门槛按细噪声进退（远处退掉）
    const double breakup = ROCK_BREAKUP * (1.0 - cover_ramp(p_footprint, 0.0, 0.75 * ROCK_BREAKUP_FEATURE_M));
    const bool measured_cover=p_sample.source_surface[3]>=0;
    const double rock = measured_cover?p_sample.source_surface[3]:(0.86 - p_normal_y) / 0.16 + breakup * hash_fbm(COLOR_SEED + 3, p_x, p_z, ROCK_BREAKUP_FEATURE_M, 2);
    const double bed=measured_cover?p_sample.source_surface[4]:(p_terrain.has_rivers()?std::clamp(double(p_sample.bed),0.0,1.0):0.);
    double bare = std::clamp(rock, 0.0, 1.0); // 露岩、河床不换季
    if (measured_cover) {
        const double meadow=p_sample.soil_m>=0.f ? 0.42*p_sample.bank*(1.-bed) : 0.;
        out=lerp(out,MEADOW,meadow);
        herb+=meadow*(1.-herb);
        field*=1.-meadow;
        shrub*=1.-meadow;
        forest*=1.-meadow;
        const double soil=std::max(0.,1.-rock-bed);
        out={float(soil*out.r+rock*exposed.r+bed*GRAVEL.r),float(soil*out.g+rock*exposed.g+bed*GRAVEL.g),
             float(soil*out.b+rock*exposed.b+bed*GRAVEL.b)};
        bare=rock+bed;
    } else if (p_terrain.has_rivers()) {
        out = lerp(out, MEADOW, 0.45 * p_sample.bank);
        out = lerp(out, exposed, rock);
        out = lerp(out, GRAVEL, p_sample.bed); // 河床不论坡度都是卵石
        herb += 0.45 * p_sample.bank * (1.0 - herb);
        bare = 1.0 - (1.0 - bare) * (1.0 - std::clamp(double(p_sample.bed), 0.0, 1.0));
    } else {
        const WorldGrid &g = p_terrain.get_grid();
        out = lerp(out, WET, 0.55 * blend.smooth(st, [&g](size_t k) { return g.stream[k] ? 1.0 : 0.0; }));
        out = lerp(out, exposed, rock);
    }
    const double keep = 1.0 - bare;
    const double shares[4] = { herb, field, shrub, forest };
    for (int k = 0; k < 4; k++) {
        r_season.v[k] = uint8_t(std::lround(std::clamp(shares[k] * keep, 0.0, 1.0) * 255.0));
    }
    const double rock_share = measured_cover?rock:(1.0-bed) * (std::clamp(rock,0.0,1.0) + (1.0-std::clamp(rock,0.0,1.0)) * (mix.w[2]+0.5*mix.w[COVER_CLIFF_EDGE]));
    double detail[4] = { rock_share, bed, herb*keep + 0.35*shrub*keep, forest*keep };
    double sum=0;for(double value:detail)sum+=std::max(0.0,value);
    const double normalizer=std::max(1.0,sum);
    for(int k=0;k<4;++k)r_season.surface[k]=uint8_t(std::lround(std::clamp(detail[k]/normalizer,0.0,1.0)*255.0));
    const float shade = float(1.0 + 0.07 * hash_fbm(COLOR_SEED + 2, p_x, p_z, 30.0, 3));
    return { out.r * shade, out.g * shade, out.b * shade };
}

// 由连续实床的同一批测点向规则采样点插值，只交付标量高程。直接重采样
// 解析函数在尖锐坡脚会偏离两个已绘测点间的弦；用局部坐标保住厘米级精度。
// 物理网格步距与对角线由高度场决定，不继承河岸裁切的任何顶点索引或窄边。
void sample_ground_plane(TileHeightField &g,const float *a,const float *b,const float *c) {
    using namespace finite_grid;
    const Point p{a[0],a[2]},q{b[0],b[2]},r{c[0],c[2]};
    const double det=cross(p,q,r);
    if (det<=1.e-14) return;
    const int x0=std::max(0,int(std::ceil((std::min({p.x,q.x,r.x})-g.x)/g.step)));
    const int z0=std::max(0,int(std::ceil((std::min({p.z,q.z,r.z})-g.z)/g.step)));
    const int x1=std::min(g.width-1,int((std::max({p.x,q.x,r.x})-g.x)/g.step));
    const int z1=std::min(g.depth-1,int((std::max({p.z,q.z,r.z})-g.z)/g.step));
    for (int i=z0;i<=z1;++i) for (int j=x0;j<=x1;++j) {
        const Point at{g.x+j*g.step,g.z+i*g.step};
        const double u=cross(p,at,r),v=cross(p,q,at);
        if (u>=0. && v>=0. && u+v<=det)
            g.heights[size_t(i)*g.width+j]=float(a[1]+(u*(b[1]-a[1])+v*(c[1]-a[1]))/det);
    }
}

struct Builder {
    TileMesh &mesh;
    bool collide;
    double wall_row = WALL_ROW_M; // 崖壁分段高：粗块（远处）按格距分，不必那么细
    bool contact_only=false;
    bool track_edit_slots=false;
    int8_t edit_slot=-1;

    int vertex(float x, float y, float z, float nx, float ny, float nz, const GroundColor &c, const GroundSeason &s = GroundSeason()) {
        mesh.positions.insert(mesh.positions.end(), { x, y, z });
        if (contact_only) return int(mesh.positions.size()/3)-1;
        mesh.normals.insert(mesh.normals.end(), { nx, ny, nz });
        mesh.colors.insert(mesh.colors.end(), { c.r, c.g, c.b, 1.0f-s.runoff_wetness });
        if (s.bank.grain>0.f && mesh.banks.empty()) mesh.banks.resize(mesh.uvs.size());
        if (s.bank.grain>0.f || !mesh.banks.empty())
            mesh.banks.insert(mesh.banks.end(),{s.bank.drawdown,s.bank.grain});
        mesh.uvs.insert(mesh.uvs.end(), {s.puddle_weight,s.bank.grain>0.f ? s.bank.depth : 0.f});
        if (track_edit_slots) mesh.rain_sites.push_back(s.rain_site);
        mesh.season.insert(mesh.season.end(), s.v, s.v + 4);
        mesh.surface.insert(mesh.surface.end(), s.surface, s.surface + 4);
        return int(mesh.positions.size() / 3) - 1;
    }
    // a → b → c 须是从正面看的顺时针
    void triangle(int a, int b, int c, bool p_solid) {
        if (!contact_only) mesh.indices.insert(mesh.indices.end(), { a, b, c });
        if (track_edit_slots) mesh.face_edit_slots.push_back(edit_slot);
        if (collide && p_solid) contact(a,b,c);
    }
    void contact(int a,int b,int c) {
        if (track_edit_slots || contact_only) mesh.collision_edit_slots.push_back(edit_slot);
        for (int v : {a,b,c})
            mesh.collision.insert(mesh.collision.end(),mesh.positions.begin()+v*3,mesh.positions.begin()+v*3+3);
    }
    void top_face(int a, int b, int c, bool flat) {
        if (!collide && !mesh.ground.heights.empty())
            sample_ground_plane(mesh.ground,&mesh.positions[a*3],&mesh.positions[b*3],&mesh.positions[c*3]);
        if (flat && !contact_only) {
            const auto p=[&](int i,int k){return double(mesh.positions[i*3+k]);};
            const double ux=p(b,0)-p(a,0), uy=p(b,1)-p(a,1), uz=p(b,2)-p(a,2);
            const double vx=p(c,0)-p(a,0), vy=p(c,1)-p(a,1), vz=p(c,2)-p(a,2);
            // 绕向为 Godot 顺时针，反向叉乘得到朝上的真面法线。
            const double nx=vy*uz-vz*uy, ny=vz*ux-vx*uz, nz=vx*uy-vy*ux;
            const double len=std::sqrt(nx*nx+ny*ny+nz*nz);
            if (len>1e-9) {
                auto duplicate=[&](int i) {
                    GroundSeason s;
                    std::copy_n(mesh.season.data()+i*4,4,s.v);
                    std::copy_n(mesh.surface.data()+i*4,4,s.surface);
                    s.runoff_wetness=1.f-mesh.colors[i*4+3];
                    s.puddle_weight=mesh.uvs[i*2];
                    if (!mesh.banks.empty()) s.bank={mesh.uvs[i*2+1],mesh.banks[i*2],mesh.banks[i*2+1]};
                    if (track_edit_slots) s.rain_site=mesh.rain_sites[i];
                    const GroundColor color{mesh.colors[i*4],mesh.colors[i*4+1],mesh.colors[i*4+2]};
                    return vertex(float(p(i,0)),float(p(i,1)),float(p(i,2)),float(nx/len),float(ny/len),float(nz/len),color,s);
                };
                a=duplicate(a); b=duplicate(b); c=duplicate(c);
            }
        }
        triangle(a,b,c,true);
    }
    // 同一岸点取同一列。两端各按自己的落差分层，合并两列的分段顺序，
    // 接缝只复制不同材质所需的顶点，端点坐标逐位沿用已经绘出的顶面和底面。
    void rim(int t0,int t1,int b0,int b1,float ox,float oz) {
        auto column=[&](int top,int low) {
            auto xyz=[&](int k) {return std::array<float,3>{mesh.positions[k*3],mesh.positions[k*3+1],mesh.positions[k*3+2]};};
            const auto a=xyz(top),d=xyz(low);
            const int count=std::clamp(int(std::ceil((a[1]-d[1])/wall_row)),1,WALL_ROWS_MAX);
            std::vector<int> ids;
            for (int i=0;i<=count;++i) {
                const float y=i==count ? d[1] : a[1]+(d[1]-a[1])*float(i)/count;
                const auto c=rock_color(y,(a[1]-y)/WALL_FADE_M);
                ids.push_back(vertex(a[0],y,a[2],ox,0,oz,c));
            }
            return ids;
        };
        const auto a=column(t0,b0),d=column(t1,b1);
        const int n=int(a.size())-1,m=int(d.size())-1;
        // 岸线按顶面顺时针遍历。壁面反向复用上沿。
        for (int i=0,j=0;i<n || j<m;) {
            if ((i+1)*m<=(j+1)*n) { triangle(a[i],a[i+1],d[j],true); ++i; }
            else { triangle(a[i],d[j+1],d[j],true); ++j; }
        }
    }
    // 崖壁：竖着的四边形 p0 p1（上）p2 p3（下），竖着切成每段约 WALL_ROW_M 高；每个顶点按它自己的绝对高度染岩层，
    // 相邻的崖面在同一高度就是同一种色（按段取一个色的话，两列崖顶不一样高，色带就错开成一道道竖条）
    void cliff(const float *p0, const float *p1, const float *p2, const float *p3, float ox, float oz, bool p_solid) {
        const double drop = std::max(p0[1] - p3[1], p1[1] - p2[1]);
        const int rows = std::clamp(int(std::ceil(drop / wall_row)), 1, WALL_ROWS_MAX);
        const double top = 0.5 * (p0[1] + p1[1]);
        auto color = [&](const float *q) { return rock_color(q[1], (top - q[1]) / WALL_FADE_M); };
        float a_hi[3] = { p0[0], p0[1], p0[2] }, b_hi[3] = { p1[0], p1[1], p1[2] };
        for (int k = 1; k <= rows; k++) {
            const float t = float(k) / float(rows);
            const float a_lo[3] = { p0[0] + (p3[0] - p0[0]) * t, p0[1] + (p3[1] - p0[1]) * t, p0[2] + (p3[2] - p0[2]) * t };
            const float b_lo[3] = { p1[0] + (p2[0] - p1[0]) * t, p1[1] + (p2[1] - p1[1]) * t, p1[2] + (p2[2] - p1[2]) * t };
            wall(a_hi, b_hi, b_lo, a_lo, ox, oz, color(a_hi), color(b_hi), color(b_lo), color(a_lo), p_solid);
            std::copy(a_lo, a_lo + 3, a_hi);
            std::copy(b_lo, b_lo + 3, b_hi);
        }
    }
    void wall(const float *p0, const float *p1, const float *p2, const float *p3, float ox, float oz,
            const GroundColor &top, const GroundColor &low, bool p_solid) {
        wall(p0, p1, p2, p3, ox, oz, top, top, low, low, p_solid);
    }
    // 竖着的四边形 p0 p1（上）p2 p3（下），四角各一个色；按朝外的方向 (ox, oz) 定绕向
    void wall(const float *p0, const float *p1, const float *p2, const float *p3, float ox, float oz,
            const GroundColor &c0, const GroundColor &c1, const GroundColor &c2, const GroundColor &c3, bool p_solid) {
        const int v0 = vertex(p0[0], p0[1], p0[2], ox, 0, oz, c0);
        const int v1 = vertex(p1[0], p1[1], p1[2], ox, 0, oz, c1);
        const int v2 = vertex(p2[0], p2[1], p2[2], ox, 0, oz, c2);
        const int v3 = vertex(p3[0], p3[1], p3[2], ox, 0, oz, c3);
        // Godot 的面法线 = (a − c) × (a − b)
        const float ax = p0[0] - p2[0], ay = p0[1] - p2[1], az = p0[2] - p2[2];
        const float bx = p0[0] - p1[0], by = p0[1] - p1[1], bz = p0[2] - p1[2];
        const float nx = ay * bz - az * by, nz = ax * by - ay * bx;
        const bool flip = nx * ox + nz * oz < 0;
        if (flip) {
            triangle(v0, v2, v1, p_solid);
            triangle(v0, v3, v2, p_solid);
        } else {
            triangle(v0, v1, v2, p_solid);
            triangle(v0, v2, v3, p_solid);
        }
    }
};

bool hard_top_face(const TerrainSample &a,const TerrainSample &b,const TerrainSample &c) {
    return a.rockwall>0 && b.rockwall>0 && c.rockwall>0;
}

} // namespace

TileLayout::TileLayout(const WorldGrid &p_grid) {
    x0 = p_grid.min_x();
    z0 = p_grid.min_z();
    const double extent = std::max(p_grid.max_x() - x0, p_grid.max_z() - z0);
    max_level = 0;
    while (LEAF_M * double(1 << max_level) < extent) {
        max_level++;
    }
    root_size = LEAF_M * double(1 << max_level);

    rows = p_grid.rows;
    cols = p_grid.cols;
    res = p_grid.res;
    grid_x = p_grid.x0;
    grid_z = p_grid.z0;
    // 双三次会冲出岸距一点，岸线噪声还能把岸推出去 COAST_AMP_M：留一格余量
    const float reach = float(-(WorldTerrain::COAST_AMP_M + res));
    land_sat.assign(size_t(rows + 1) * size_t(cols + 1), 0);
    for (int r = 0; r < rows; r++) {
        int run = 0;
        for (int c = 0; c < cols; c++) {
            run += p_grid.shore[p_grid.index(r, c)] > reach ? 1 : 0;
            land_sat[size_t(r + 1) * size_t(cols + 1) + size_t(c + 1)] = land_sat[size_t(r) * size_t(cols + 1) + size_t(c + 1)] + run;
        }
    }
}

void TileLayout::corner(const TileKey &p_key, double &r_x, double &r_z) const {
    const double s = size(p_key.level);
    r_x = x0 + p_key.ix * s;
    r_z = z0 + p_key.iz * s;
}

bool TileLayout::may_have_land(const TileKey &p_key, double p_margin) const {
    double x, z;
    corner(p_key, x, z);
    const double s = size(p_key.level);
    const int c0 = std::max(0, int(std::floor((x - p_margin - grid_x) / res + 0.5)));
    const int c1 = std::min(cols - 1, int(std::floor((x + s + p_margin - grid_x) / res + 0.5)));
    const int r0 = std::max(0, int(std::floor((z - p_margin - grid_z) / res + 0.5)));
    const int r1 = std::min(rows - 1, int(std::floor((z + s + p_margin - grid_z) / res + 0.5)));
    if (c0 > c1 || r0 > r1) {
        return false;
    }
    auto at = [this](int r, int c) { return land_sat[size_t(r) * size_t(cols + 1) + size_t(c)]; };
    return at(r1 + 1, c1 + 1) - at(r0, c1 + 1) - at(r1 + 1, c0) + at(r0, c0) > 0;
}

TileKey TileLayout::leaf_at(double p_x, double p_z) const {
    const double s = size(max_level);
    const int n = 1 << max_level;
    return { max_level, std::clamp(int(std::floor((p_x - x0) / s)), 0, n - 1), std::clamp(int(std::floor((p_z - z0) / s)), 0, n - 1) };
}

EditGrid TileLayout::edit_grid() const {
    EditGrid g;
    g.x0 = x0;
    g.z0 = z0;
    return g;
}

TileKey TileLayout::leaf_of_chunk(int p_ci, int p_cj) const {
    const int per_leaf = int(std::lround(LEAF_M / (EditGrid::CHUNK * EditGrid::CELL_M))); // 一个叶块每边几块
    const int n = 1 << max_level;
    auto floor_div = [](int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); };
    return { max_level, std::clamp(floor_div(p_cj, per_leaf), 0, n - 1), std::clamp(floor_div(p_ci, per_leaf), 0, n - 1) };
}

bool TileLayout::contains(const TileKey &p_outer, const TileKey &p_inner) const {
    if (p_inner.level < p_outer.level) {
        return false;
    }
    const int shift = p_inner.level - p_outer.level;
    return (p_inner.ix >> shift) == p_outer.ix && (p_inner.iz >> shift) == p_outer.iz;
}

std::vector<TileKey> TileLayout::select(double p_focus_x, double p_focus_z, double p_split) const {
    std::vector<TileKey> out;
    std::function<void(const TileKey &)> visit = [&](const TileKey &key) {
        if (!may_have_land(key, step(key.level))) {
            return;
        }
        double x, z;
        corner(key, x, z);
        const double s = size(key.level);
        const double dx = std::max({ x - p_focus_x, 0.0, p_focus_x - (x + s) });
        const double dz = std::max({ z - p_focus_z, 0.0, p_focus_z - (z + s) });
        if (key.level < max_level && std::hypot(dx, dz) < s * p_split) {
            for (int k = 0; k < 4; k++) {
                visit({ key.level + 1, key.ix * 2 + (k & 1), key.iz * 2 + (k >> 1) });
            }
        } else {
            out.push_back(key);
        }
    };
    visit({ 0, 0, 0 });
    return out;
}

// 焊接只动格内端点，跨格交点沿用同一源段的精确裁剪。合并时不跨分叉或折返。
static void simplify_bank_segments(finite_grid::Bounds box,std::vector<finite_grid::Segment> &lines,
        const std::vector<finite_grid::Point> &anchors) {
    using namespace finite_grid;
    auto edge=[&](Point v){return v.x==box.west || v.x==box.east || v.z==box.north || v.z==box.south;};
    std::vector<Point> nodes;
    for (auto &s:lines) {
        if (!clip(s,box)) {s={};continue;}
        for (Point *v:{&s.a,&s.b}) if (!edge(*v)) {
            // 原始断面的深泓、两脚、两肩都是约束点。只将插值点焊到它们，
            // 不能让两个邻近断面互相吞并，或在下方近共线合并时丢掉原始点。
            if (std::any_of(anchors.begin(),anchors.end(),[&](Point p){return equal(*v,p);})) continue;
            auto anchor=std::find_if(anchors.begin(),anchors.end(),[&](Point p){return std::hypot(v->x-p.x,v->z-p.z)<=.08;});
            if (anchor!=anchors.end()) { *v=*anchor;continue; }
            auto it=std::find_if(nodes.begin(),nodes.end(),[&](Point p){return std::hypot(v->x-p.x,v->z-p.z)<=.08;});
            if (it==nodes.end()) nodes.push_back(*v); else *v=*it;
        }
    }
    for (Point p:nodes) {
        Segment *a=nullptr,*b=nullptr;
        int count=0;
        for (auto &s:lines) {
            if (equal(s.a,s.b)) continue;
            if (equal(s.b,p)) {a=&s;++count;}
            if (equal(s.a,p)) {b=&s;++count;}
        }
        if (count!=2 || !a || !b || (a->a.x-p.x)*(b->b.x-p.x)+(a->a.z-p.z)*(b->b.z-p.z)>=0.) continue;
        if (std::abs(cross(a->a,p,b->b))<.03*std::hypot(a->a.x-b->b.x,a->a.z-b->b.z)) {
            a->b=b->b;
            b->a=b->b;
        }
    }
    lines.erase(std::remove_if(lines.begin(),lines.end(),[](const auto &s){return equal(s.a,s.b);}),lines.end());
}

#include "macro_tile_surface.inc"

TileMesh build_tile_mesh(const WorldTerrain &source, const TileLayout &p_layout, const TileKey &p_key,
        const std::vector<int64_t> &p_holes,bool p_keep_natural,bool p_parallel_body,
        const TileContactWindow *p_contact) {
    constexpr int N = TileLayout::CELLS;
    constexpr int W = N + 3; // 节点 -1 … N+1：外面多一圈，好判断块边上的崖与算法线
    TileMesh mesh;
    mesh.key = p_key;
    p_layout.corner(p_key, mesh.origin_x, mesh.origin_z);
    const double step = p_layout.step(p_key.level);
    const bool leaf = p_key.level == p_layout.get_max_level();

    std::unique_ptr<CutPatch> patch;
    std::optional<WorldTerrain> uncut;
    const auto current=source.island_body_sources();
    const MacroBounds box{mesh.origin_x,mesh.origin_z,mesh.origin_x+step*N,mesh.origin_z+step*N};
    if (current) for (const auto &[id,ib]:*current) {
        if (!ib->macro || !ib->macro->bounds().intersects(box)) continue;
        patch=std::make_unique<CutPatch>(*current,box.west,box.north,step,p_parallel_body);
        if (patch->split.back().empty()) { patch.reset(); break; }
        // 带切口时落地调用方直接使用完整三角面。基网采样保持天然，避免洞口被海岸裁剪二次封盖。
        if (p_contact) return mesh;
        uncut=source.copy_for_map(source.get_grid());
        for (const auto &[island,snapshot]:*current)
            if (snapshot->macro) uncut->set_macro_edits(island,{});
        break;
    }
    const WorldTerrain &p_terrain=uncut ? *uncut : source;

    std::vector<TerrainSample> s(size_t(W) * W);
    auto at = [&](int i, int j) -> TerrainSample & { return s[size_t(i + 1) * W + size_t(j + 1)]; };
    const auto needed=[&](int r,int c,int stride=1) {
        if (!p_contact) return true;
        const double dx=mesh.origin_x+c*step-p_contact->x,dz=mesh.origin_z+r*step-p_contact->z;
        const double x=std::max({dx,-dx-step*stride,0.}),z=std::max({dz,-dz-step*stride,0.});
        // 高程图必须是完整矩形，含圆周接触的两侧格。底壳仍按原先的整格粒度。
        return std::max(x,z)<=p_contact->radius;
    };
    std::shared_ptr<const IslandBodySnapshot> source_tile;
    bool crop=false;
    if (p_contact) {
        if (!leaf || !p_holes.empty()) return mesh;
        const auto &g=p_terrain.get_grid();
        const double x0=mesh.origin_x-step,z0=mesh.origin_z-step;
        const double x1=mesh.origin_x+(N+1)*step,z1=mesh.origin_z+(N+1)*step;
        const size_t a=g.nearest_cell(x0,z0),b=g.nearest_cell(x1,z1);
        source_tile=p_terrain.get_island_body_at(g.island[a]);
        if (!source_tile || !source_tile->body->alluvial_banks) return mesh;
        for (int r=int(a/g.cols);r<=int(b/g.cols);++r)
            for (int c=int(a%g.cols);c<=int(b%g.cols);++c)
                if (g.island[g.index(r,c)]!=source_tile->island) return mesh;
        // 非负 B 样条基函数的支撑域若全在岛内，岛壁和底壳步长不受圆外采样影响。
        const auto &body=*source_tile->body;
        auto base=[&](double d,int count) {
            return int(std::clamp(d/body.spacing_m,1.,std::max(1.,double(count-3)-1e-7)));
        };
        crop=true;
        for (int r=base(z0-body.z0_m,body.rows)-1;r<=base(z1-body.z0_m,body.rows)+2;++r)
            for (int c=base(x0-body.x0_m,body.cols)-1;c<=base(x1-body.x0_m,body.cols)+2;++c)
                if (body.ctrl_coast_m[size_t(r)*body.cols+c]<=0.f) crop=false;
    }
    const auto sample_point=[&](double x,double z,bool defer=false) {
        return source_tile ? p_terrain.contact_sample(x,z,*source_tile) : p_terrain.sample(x,z,false,defer);
    };
    const auto sample_rows=[&](int first,int end) {
        for (int row=first;row<end;++row) {
            const int i=row-1;
            for (int j=-1;j<=N+1;++j) {
                // 顶面法线多取一圈，岛底保留 4 格粗面的四个角。
                if (crop && !needed(i-2,j-2,4) &&
                    (i%UNDERSIDE_STRIDE || j%UNDERSIDE_STRIDE ||
                     !needed(i-UNDERSIDE_STRIDE,j-UNDERSIDE_STRIDE,2*UNDERSIDE_STRIDE))) continue;
                at(i,j)=sample_point(mesh.origin_x+j*step,mesh.origin_z+i*step,step==2.);
            }
        }
    };
    if (p_parallel_body && leaf && p_terrain.has_island_body()) bake_island_body_rows(W,sample_rows,p_contact!=nullptr);
    else sample_rows(0,W);
    const auto sources=p_terrain.island_body_sources();
    const auto has_body=[&](int id){return sources && sources->count(id)!=0;};
    const auto alluvial=[&](int id){return has_body(id) && sources->at(id)->body->alluvial_banks;};
    const bool joined_rim=sources && std::any_of(sources->begin(),sources->end(),
            [](const auto &entry){return entry.second->body->alluvial_banks;});
    // 叶块的外圈已经覆盖直径 4 m 的实床邻域，复用四邻点做与单点查询一致的凹度检查。
    if (p_contact) {
        // 空返回让调用方使用完整裁边和改地补丁。仅纯内陆、无改地叶块可独立提取圆内碰撞。
        if (!crop && std::any_of(s.begin(),s.end(),[](const auto& q){ return !q.land; }))
            return mesh;
        mesh.collision.reserve(N*N*18);
    }
    if (!p_contact && joined_rim && step==2.) {
        for (int i=0;i<=N;++i) for (int j=0;j<=N;++j) {
            auto &q=at(i,j);
            if (q.rain_site.puddle_capacity<=0.f || q.bank_surface.grain==0.f) continue;
            double sum=0.;
            bool inside=true;
            for (const auto *p:{&at(i,j+1),&at(i,j-1),&at(i+1,j),&at(i-1,j)}) {
                inside&=p->land && p->island==q.island;
                sum+=p->rain_site.natural_top-q.rain_site.natural_top;
            }
            if (!inside || sum<=0.) q.puddle_weight=q.rain_site.puddle_capacity=0.f;
        }
    }
    const bool cache_edit=p_keep_natural && leaf && std::any_of(s.begin(),s.end(),[](const auto &q){return q.soil_m>=0.f;});
    if (cache_edit) mesh.natural_top_cells.resize(size_t(N)*N);
    auto solid = [&](int qi, int qj) {
        if (!(at(qi, qj).land && at(qi, qj + 1).land && at(qi + 1, qj).land && at(qi + 1, qj + 1).land)) return false;
        if (!p_terrain.get_grid().source_landscape && !has_body(at(qi,qj).island) &&
                !has_body(at(qi,qj+1).island) && !has_body(at(qi+1,qj).island) &&
                !has_body(at(qi+1,qj+1).island)) return true;
        const int id=at(qi,qj).island;
        if(at(qi,qj+1).island!=id || at(qi+1,qj).island!=id || at(qi+1,qj+1).island!=id) return false;
        // 粗格可能跨过一整个原生格，不能仅由四角相同就把中间的另一座岛盖住。
        const auto &g=p_terrain.get_grid();
        if(step<=g.res) return true;
        const size_t a=g.nearest_cell(mesh.origin_x+qj*step,mesh.origin_z+qi*step),c=g.nearest_cell(mesh.origin_x+(qj+1)*step,mesh.origin_z+(qi+1)*step);
        for(int r=int(a/size_t(g.cols));r<=int(c/size_t(g.cols));r++) for(int col=int(a%size_t(g.cols));col<=int(c%size_t(g.cols));col++) if(g.island[g.index(r,col)]!=id) return false;
        return true;
    };
    // 改过的块里的粗格：顶面与裙边留给补丁画（build_edit_patch）
    const int per_chunk = int(std::lround(EditGrid::CHUNK * EditGrid::CELL_M / step));
    auto holed = [&](int qi, int qj) {
        if (!leaf || cache_edit || p_holes.empty() || qi < 0 || qj < 0 || qi >= N || qj >= N) {
            return false;
        }
        const int64_t chunk = EditGrid::chunk_key(p_key.iz * (N / per_chunk) + qi / per_chunk, p_key.ix * (N / per_chunk) + qj / per_chunk);
        return std::binary_search(p_holes.begin(), p_holes.end(), chunk);
    };

    Builder b{ mesh, leaf, std::max(WALL_ROW_M, step) };
    b.contact_only=p_contact!=nullptr;
    b.track_edit_slots=cache_edit;
    std::vector<int> top_id(size_t(N + 1) * (N + 1), -1), bottom_id(size_t(N + 1) * (N + 1), -1);
    std::vector<float> top_pos(size_t(N + 1) * (N + 1) * 3), bottom_pos(size_t(N + 1) * (N + 1) * 3);
    std::vector<GroundColor> top_color(size_t(N + 1) * (N + 1));
    std::vector<GroundSeason> top_season(size_t(N + 1) * (N + 1));
    std::vector<float> top_normal(size_t(N + 1) * (N + 1) * 3);
    auto node = [&](int i, int j) { return size_t(i) * (N + 1) + size_t(j); };

    for (int i = 0; i <= N; i++) {
        for (int j = 0; j <= N; j++) {
            const TerrainSample &c = at(i, j);
            if (!c.land) {
                continue;
            }
            const size_t k = node(i, j);
            const float x = float(j * step), z = float(i * step);
            // 中心差分；外圈邻居就算不是陆地，顶面高度也有定义，所以块与块的法线接得上
            float nx = float(-(at(i, j + 1).top - at(i, j - 1).top) / (2.0 * step));
            float nz = float(-(at(i + 1, j).top - at(i - 1, j).top) / (2.0 * step));
            float len = std::sqrt(nx * nx + 1.0f + nz * nz);
            const float ux = c.source_surface[3]>=0?c.source_surface[0]:nx/len;
            const float uy = c.source_surface[3]>=0?c.source_surface[1]:1.f/len;
            const float uz = c.source_surface[3]>=0?c.source_surface[2]:nz/len;
            if (!p_contact) top_color[k] = ground_color(p_terrain, c, mesh.origin_x + x, mesh.origin_z + z, uy, step, top_season[k]);
            top_id[k] = b.vertex(x, float(c.top), z, ux, uy, uz, top_color[k], top_season[k]);
            top_pos[k * 3] = x, top_pos[k * 3 + 1] = float(c.top), top_pos[k * 3 + 2] = z;
            top_normal[k * 3] = ux, top_normal[k * 3 + 1] = uy, top_normal[k * 3 + 2] = uz;

            nx = float((at(i, j + 1).bottom - at(i, j - 1).bottom) / (2.0 * step));
            nz = float((at(i + 1, j).bottom - at(i - 1, j).bottom) / (2.0 * step));
            len = std::sqrt(nx * nx + 1.0f + nz * nz);
            // 岛底：崖脚附近还带着崖壁最下面的岩色，往里渐成岛底的暗色
            const double deep = std::clamp((at(i, j).top - c.bottom) / 400.0, 0.0, 1.0);
            bottom_id[k] = b.vertex(x, float(c.bottom), z, nx / len, -1.0f / len, nz / len, lerp(rock_color(c.bottom, 1.0), UNDERSIDE, deep));
            bottom_pos[k * 3] = x, bottom_pos[k * 3 + 1] = float(c.bottom), bottom_pos[k * 3 + 2] = z;
        }
    }

    // 整块都是陆地（没有崖）时岛底只从下面远远看得见：隔 UNDERSIDE_STRIDE 格铺一片就够
    bool interior = true;
    for (int i = -1; i <= N && interior; i++) {
        for (int j = -1; j <= N && interior; j++) {
            interior = solid(i, j);
        }
    }
    const int bottom_stride = !patch && (crop || interior) ? UNDERSIDE_STRIDE : 1;
    if (!patch && leaf && (crop || interior) && (cache_edit || p_contact) && joined_rim) {
        int r0=N,c0=N,r1=0,c1=0;
        for (int i=0;i<N;++i) for (int j=0;j<N;++j) if (needed(i,j)) {
            r0=std::min(r0,i); c0=std::min(c0,j);
            r1=std::max(r1,i+1); c1=std::max(c1,j+1);
        }
        if (r0>=r1 || c0>=c1) return mesh;
        auto &field=mesh.ground;
        field.x=float(c0*step); field.z=float(r0*step);
        constexpr int samples=4;
        field.step=float(step/samples);
        field.width=(c1-c0)*samples+1; field.depth=(r1-r0)*samples+1;
        field.heights.assign(size_t(field.width)*field.depth,std::numeric_limits<float>::quiet_NaN());
    }
    // 画出来的岛底在节点 (i, j) 处多高：隔格铺时是所在那片的四角插值（块边上就是沿边的线性插值）
    auto rendered_bottom = [&](int i, int j) {
        if (bottom_stride == 1) {
            return double(bottom_pos[node(i, j) * 3 + 1]);
        }
        const int i0 = std::min(i / bottom_stride * bottom_stride, N - bottom_stride), j0 = std::min(j / bottom_stride * bottom_stride, N - bottom_stride);
        const double ti = double(i - i0) / bottom_stride, tj = double(j - j0) / bottom_stride;
        auto y = [&](int ii, int jj) { return double(bottom_pos[node(ii, jj) * 3 + 1]); };
        const double a = y(i0, j0) + (y(i0, j0 + bottom_stride) - y(i0, j0)) * tj;
        const double c = y(i0 + bottom_stride, j0) + (y(i0 + bottom_stride, j0 + bottom_stride) - y(i0 + bottom_stride, j0)) * tj;
        return a + (c - a) * ti;
    };

    struct CoastV { double x,z; };
    std::map<std::pair<double,double>,TerrainSample> edge_samples;
    // 底裙边只取本岛实际邻级边线的有限包络，不能拿另一座岛的龙骨高度把缝连成柱。
    // 包含半格（细邻块）、本格与粗邻块的两种岛底 stride；海岸裁切边也走这里。
    auto bottom_border = [&](CoastV u,CoastV v,double yu,double yv,int island) {
        const double size=N*step;
        const bool along_z=std::abs(u.x-v.x)<1e-6 && (std::abs(u.x-mesh.origin_x)<1e-6 || std::abs(u.x-mesh.origin_x-size)<1e-6);
        const bool along_x=std::abs(u.z-v.z)<1e-6 && (std::abs(u.z-mesh.origin_z)<1e-6 || std::abs(u.z-mesh.origin_z-size)<1e-6);
        if(!along_z&&!along_x) return;
        const double origin=along_z?mesh.origin_z:mesh.origin_x,a=along_z?u.z:u.x,c=along_z?v.z:v.x;
        if(std::abs(c-a)<1e-6) return;
        auto at_edge=[&](double s) {
            const double x=along_z?u.x:s,z=along_z?s:u.z;
            if (!has_body(island)) return p_terrain.sample(x,z);
            const double i=(z-mesh.origin_z)/step,j=(x-mesh.origin_x)/step;
            const int r=int(std::lround(i)),c=int(std::lround(j));
            if (r>=-1 && r<=N+1 && c>=-1 && c<=N+1 && std::abs(r-i)<1e-9 && std::abs(c-j)<1e-9) return at(r,c);
            const auto p=edge_samples.try_emplace({x,z});
            if (p.second) p.first->second=p_terrain.sample(x,z,false);
            return p.first->second;
        };
        auto range=[&](double s,double own) {
            double hi=own;
            for(double stride:{0.5,1.0,2.0,4.0,8.0}) {
                const double span=step*stride;double s0=origin+std::floor((s-origin)/span)*span,s1=s0+span;
                auto q0=at_edge(s0),q1=at_edge(s1);
                if(q0.island!=island || q1.island!=island) continue;
                if(!q0.land&&!q1.land) continue;
                if(q0.land!=q1.land) {
                    double left=s0,right=s1;const bool land_left=q0.land;
                    for(int it=0;it<24;it++) {double m=.5*(left+right);if(at_edge(m).land==land_left)left=m;else right=m;}
                    const double root=.5*(left+right);auto q=at_edge(root);if(q.island!=island)continue;
                    if(land_left){s1=root;q1=q;}else{s0=root;q0=q;}
                }
                if(s<s0-1e-6 || s>s1+1e-6 || s1-s0<1e-6) continue;
                const auto mid=at_edge(.5*(s0+s1));if(mid.island!=island || !mid.land)continue;
                const double y=q0.bottom+(q1.bottom-q0.bottom)*(s-s0)/(s1-s0);hi=std::max(hi,y);
            }
            const double top=at_edge(s).top;
            // 保留原裙边的2m数值余量，底脚仍贴真实渲染线，只朝岛内翘而不长出底部尖齿。
            return std::pair<double,double>{own,std::max(own,std::min(hi+2.0,top-.025))};
        };
        // 最细邻块的顶点亦是包络折点；按它分段，不能只在本格两端算裙边。
        std::vector<double> cuts{a,c};const double fine=step*.5;
        for(double s=origin+std::ceil((std::min(a,c)-origin)/fine)*fine;s<std::max(a,c)-1e-6;s+=fine)if(s>std::min(a,c)+1e-6)cuts.push_back(s);
        std::sort(cuts.begin(),cuts.end());
        // 同一条已绘制的底边上只合并向岛内翘的遮缝面。仍核对每个最细折点：
        // 上沿至少覆盖原包络，且不得越过真实地表。坡陡或壳薄时保留逐段封口。
        std::vector<std::pair<double,double>> strip;
        for (double s:cuts) strip.push_back(range(s,yu+(yv-yu)*(s-a)/(c-a)));
        bool merge=has_body(island) && cuts.size()>2;
        if (merge) {
            double lift=0.;
            for (size_t j=0;j<cuts.size();++j) {
                const double t=(cuts[j]-cuts.front())/(cuts.back()-cuts.front());
                lift=std::max(lift,strip[j].second-((1.-t)*strip.front().second+t*strip.back().second));
            }
            for (size_t j=0;j<cuts.size();++j) {
                const double t=(cuts[j]-cuts.front())/(cuts.back()-cuts.front());
                if ((1.-t)*strip.front().second+t*strip.back().second+lift>at_edge(cuts[j]).top-.025) merge=false;
            }
            if (merge) {
                strip.front().second+=lift;
                strip.back().second+=lift;
            }
        }
        for(size_t k=merge ? cuts.size()-1 : 1;k<cuts.size();k++) {
            const size_t first=merge ? 0 : k-1;
            const double s0=cuts[first],s1=cuts[k];
            const auto r0=strip[first],r1=strip[k];
            auto vertex=[&](double s,double y){return b.vertex(float((along_z?u.x:s)-mesh.origin_x),float(y),float((along_z?s:u.z)-mesh.origin_z),0,-1,0,UNDERSIDE);};
            const int a0=vertex(s0,r0.first),a1=vertex(s1,r1.first),c1=vertex(s1,r1.second),c0=vertex(s0,r0.second);
            b.triangle(a0,a1,c1,false);b.triangle(a0,c1,c0,false);b.triangle(a0,c1,a1,false);b.triangle(a0,c0,c1,false);
        }
    };

    // 源岸距定义陆地，最近原生岛号定义独立岛体。先按岛身份分开，再裁岸线，
    // 每片只取自己这一侧的高程/龙骨并闭合边壁，绝不平均两座岛的高度来连桥。
    auto clipped_triangle = [&](size_t a, size_t c, size_t d) {
        auto point = [&](size_t k) { return CoastV{mesh.origin_x+double(k%(N+1))*step,mesh.origin_z+double(k/(N+1))*step}; };
        const std::vector<CoastV> triangle{point(a),point(c),point(d)};
        const auto &g=p_terrain.get_grid();
        const double xmin=std::min({triangle[0].x,triangle[1].x,triangle[2].x}),xmax=std::max({triangle[0].x,triangle[1].x,triangle[2].x});
        const double zmin=std::min({triangle[0].z,triangle[1].z,triangle[2].z}),zmax=std::max({triangle[0].z,triangle[1].z,triangle[2].z});
        const size_t k0=g.nearest_cell(xmin,zmin),k1=g.nearest_cell(xmax,zmax);
        const int r0=int(k0/size_t(g.cols)),r1=int(k1/size_t(g.cols)),c0=int(k0%size_t(g.cols)),c1=int(k1%size_t(g.cols)),owner=g.island[k0];
        bool homogeneous=true;for(int r=r0;r<=r1;r++)for(int col=c0;col<=c1;col++)if(g.island[g.index(r,col)]!=owner)homogeneous=false;
        // 只让边界的单侧样本在 float 顶点中可区分；这是数值间距，不替代生成器的岛间距。
        const double inset=std::max(.001,N*step*2*std::numeric_limits<float>::epsilon());
        auto emit=[&](std::vector<CoastV> src,int island) {
            std::vector<CoastV> poly,roots;
            for(size_t k=0;k<src.size();k++) {
                const auto &u=src[k],&v=src[(k+1)%src.size()];const bool ul=p_terrain.sample(u.x,u.z).land,vl=p_terrain.sample(v.x,v.z).land;
                if(ul)poly.push_back(u);
                if (ul!=vl) {
                    auto lo=u,hi=v;
                    for (int it=0;it<24;++it) {
                        const CoastV mid{.5*(lo.x+hi.x),.5*(lo.z+hi.z)};
                        if (p_terrain.sample(mid.x,mid.z).land==ul) lo=mid;
                        else hi=mid;
                    }
                    // 统一取陆侧极限，避免二分余量选中岛外的无效高程。
                    const CoastV root=joined_rim ? (ul ? lo : hi) : CoastV{.5*(lo.x+hi.x),.5*(lo.z+hi.z)};
                    poly.push_back(root);
                    roots.push_back(root);
                }
            }
            if(poly.size()<3)return;
            double cx=0,cz=0;for(const auto &v:poly){cx+=v.x;cz+=v.z;}cx/=poly.size();cz/=poly.size();
            // 角点可能恰在对角另一座岛的 nearest tie 上，取本片内侧极限；源格心不移动。
            for(auto &v:poly)if(p_terrain.sample(v.x,v.z).island!=island){const double len=std::hypot(cx-v.x,cz-v.z);if(len>0){v.x+=(cx-v.x)/len*inset;v.z+=(cz-v.z)/len*inset;}}
            const bool body=p_terrain.has_island_body_at(island);
            std::vector<int> top,low;std::vector<TerrainSample> samples;
            for (const auto &v:poly) {
                const auto q=p_terrain.sample(v.x,v.z,false);
                const double e=std::max(0.5,step*0.5);
                auto height=[&](double x,double z){const auto s=p_terrain.sample(x,z);return s.island==island?s.top:q.top;};
                const float nx=float(-(height(v.x+e,v.z)-height(v.x-e,v.z))/(2*e));
                const float nz=float(-(height(v.x,v.z+e)-height(v.x,v.z-e))/(2*e));
                const float inv=1/std::sqrt(1+nx*nx+nz*nz);
                const auto &normal=q.source_surface;
                const bool analytic=body && normal[3]>=0;
                const float ux=analytic ? normal[0] : nx*inv;
                const float uy=analytic ? normal[1] : inv;
                const float uz=analytic ? normal[2] : nz*inv;
                GroundSeason season; const auto color=ground_color(p_terrain,q,v.x,v.z,uy,step,season);
                top.push_back(b.vertex(float(v.x-mesh.origin_x),float(q.top),float(v.z-mesh.origin_z),ux,uy,uz,color,season));
                // 裁切格与完整格共用岛底的梯度与岩色。旧的统一朝下法线会露出一排深色三角。
                if (joined_rim) {
                    const double u=(v.x-mesh.origin_x)/step,w=(v.z-mesh.origin_z)/step;
                    const int row=int(std::round(w)),col=int(std::round(u));
                    if (std::abs(w-row)<1.e-9 && std::abs(u-col)<1.e-9 && at(row,col).land &&
                            at(row,col).island==island) {
                        low.push_back(bottom_id[node(row,col)]);
                    } else {
                        const auto under=[&](double x,double z) {
                            const auto p=p_terrain.sample(x,z,false);
                            return p.island==island ? p.bottom : q.bottom;
                        };
                        const float dx=float((under(v.x+step,v.z)-under(v.x-step,v.z))/(2*step));
                        const float dz=float((under(v.x,v.z+step)-under(v.x,v.z-step))/(2*step));
                        const float scale=1.f/std::sqrt(dx*dx+1.f+dz*dz);
                        const auto rock=lerp(rock_color(q.bottom,1.),UNDERSIDE,std::clamp((q.top-q.bottom)/400.,0.,1.));
                        low.push_back(b.vertex(float(v.x-mesh.origin_x),float(q.bottom),float(v.z-mesh.origin_z),
                                dx*scale,-scale,dz*scale,rock));
                    }
                } else low.push_back(b.vertex(float(v.x-mesh.origin_x),float(q.bottom),float(v.z-mesh.origin_z),0,-1,0,UNDERSIDE));
                samples.push_back(q);
            }
            for(size_t k=1;k+1<poly.size();k++){
                b.top_face(top[0],top[k],top[k+1],body && !alluvial(island) && step<=8. && hard_top_face(samples[0],samples[k],samples[k+1]));
                b.triangle(low[0],low[k+1],low[k],true);
            }
            auto root=[&](const CoastV &p){return std::any_of(roots.begin(),roots.end(),[&](const CoastV &r){return std::hypot(p.x-r.x,p.z-r.z)<.002;});};
            for(size_t k=0;k<poly.size();k++) {
                const size_t j=(k+1)%poly.size();const auto &u=poly[k],&v=poly[j];const double dx=v.x-u.x,dz=v.z-u.z,len=std::hypot(dx,dz);if(len<1e-6)continue;
                bottom_border(u,v,samples[k].bottom,samples[j].bottom,island);
                const double ox=dz/len,oz=-dx/len;
                const auto outside=p_terrain.sample(.5*(u.x+v.x)+ox*inset*4,.5*(u.z+v.z)+oz*inset*4);
                if(!(root(u)&&root(v)) && outside.island==island)continue;
                if (joined_rim) {
                    b.rim(top[k],top[j],low[k],low[j],float(ox),float(oz));
                    continue;
                }
                const float p0[3]={float(u.x-mesh.origin_x),float(samples[k].top),float(u.z-mesh.origin_z)},p1[3]={float(v.x-mesh.origin_x),float(samples[j].top),float(v.z-mesh.origin_z)};
                const float p2[3]={p1[0],float(samples[j].bottom),p1[2]},p3[3]={p0[0],float(samples[k].bottom),p0[2]};b.cliff(p0,p1,p2,p3,float(ox),float(oz),true);
            }
        };
        if(homogeneous){emit(triangle,owner);return;}
        auto clip=[](std::vector<CoastV> poly,int axis,double bound,bool greater) {
            std::vector<CoastV> out;if(poly.empty())return out;
            auto value=[&](const CoastV &v){return (axis==0?v.x:v.z)-bound;};
            for(size_t k=0;k<poly.size();k++){const auto &u=poly[k],&v=poly[(k+1)%poly.size()];const double a=value(u),c=value(v);const bool in=greater?a>=0:a<=0,other=greater?c>=0:c<=0;if(in)out.push_back(u);if(in!=other){const double t=a/(a-c);out.push_back({u.x+t*(v.x-u.x),u.z+t*(v.z-u.z)});}}return out;
        };
        for(int r=r0;r<=r1;r++)for(int col=c0;col<=c1;col++) {
            const int island=g.island[g.index(r,col)];auto poly=triangle;
            auto foreign=[&](int rr,int cc){return rr>=0&&cc>=0&&rr<g.rows&&cc<g.cols&&g.island[g.index(rr,cc)]!=island;};
            if(col>0)poly=clip(std::move(poly),0,g.x0+(col-.5)*g.res+(foreign(r,col-1)?inset:0),true);
            if(col+1<g.cols)poly=clip(std::move(poly),0,g.x0+(col+.5)*g.res-(foreign(r,col+1)?inset:0),false);
            if(r>0)poly=clip(std::move(poly),1,g.z0+(r-.5)*g.res+(foreign(r-1,col)?inset:0),true);
            if(r+1<g.rows)poly=clip(std::move(poly),1,g.z0+(r+.5)*g.res-(foreign(r+1,col)?inset:0),false);
            if(poly.size()>=3)emit(std::move(poly),island);
        }
    };

    // 裙边垂多深：比相邻两级精度之差大就行
    const float skirt = float(2.0 + step);
    // 近处网格沿源河心与河岸切分；亚格细河无需放宽，也不会被一张跨河三角形盖住。
    struct RiverCut { RiverVertex a,b; int stem; };
    std::vector<RiverCut> river_cuts;
    std::vector<std::vector<const skyisle::island::WaterBedFace*>> watershed_quads;
    if(p_terrain.has_watershed() && step<=32)watershed_quads.resize(size_t(N)*N);
    if(!watershed_quads.empty()) for(const auto& entry:p_terrain.watershed_sources()) {
    const auto&source=*entry.second;
    for(size_t index:source.query_faces(mesh.origin_x,mesh.origin_z,mesh.origin_x+N*step,mesh.origin_z+N*step)) {
        const auto&f=source.faces[index];
        double xmin=1e100,xmax=-1e100,zmin=1e100,zmax=-1e100;
        for(const auto&v:f.v) {xmin=std::min(xmin,v.x);xmax=std::max(xmax,v.x);zmin=std::min(zmin,v.z);zmax=std::max(zmax,v.z);}
        if(xmax>=mesh.origin_x && xmin<=mesh.origin_x+N*step && zmax>=mesh.origin_z && zmin<=mesh.origin_z+N*step) {
            for(int r=std::max(0,int(std::floor((zmin-mesh.origin_z)/step)));r<=std::min(N-1,int(std::floor((zmax-mesh.origin_z)/step)));++r)
            for(int c=std::max(0,int(std::floor((xmin-mesh.origin_x)/step)));c<=std::min(N-1,int(std::floor((xmax-mesh.origin_x)/step)));++c) {
                const double x=mesh.origin_x+c*step,z=mesh.origin_z+r*step;
                const auto&a=f.v[0];const auto&b_=f.v[1];const auto&c_=f.v[2];
                const double orientation=(b_.x-a.x)*(c_.z-a.z)-(b_.z-a.z)*(c_.x-a.x)>=0 ? 1:-1;
                bool intersects=true;
                for(int e=0;e<3;++e) {
                    const auto&u=f.v[e];const auto&v=f.v[(e+1)%3];double high=-1e100;
                    for(int corner=0;corner<4;++corner)high=std::max(high,orientation*((v.x-u.x)*(z+(corner/2)*step-u.z)-(v.z-u.z)*(x+(corner%2)*step-u.x)));
                    if(high<-1e-8) {intersects=false;break;}
                }
                if(intersects)watershed_quads[size_t(r)*N+c].push_back(&f);
            }
        }
    }
    }
    auto watershed_quad=[&](int i,int j) {
        if(watershed_quads.empty() || watershed_quads[size_t(i)*N+j].empty())return false;
        struct P {double x,z;};
        const double x=mesh.origin_x+j*step,z=mesh.origin_z+i*step;
        std::vector<std::vector<P>> polygons{{{x,z},{x+step,z},{x+step,z+step},{x,z+step}}};bool changed=false;
        auto area=[](const std::vector<P>& poly) {
            double value=0;for(size_t n=1;n+1<poly.size();++n)value+=(poly[n].x-poly[0].x)*(poly[n+1].z-poly[0].z)-(poly[n].z-poly[0].z)*(poly[n+1].x-poly[0].x);
            return std::fabs(value)*.5;
        };
        for(const auto* f:watershed_quads[size_t(i)*N+j]) {
            double xmin=1e100,xmax=-1e100,zmin=1e100,zmax=-1e100;
            for(const auto&v:f->v) {xmin=std::min(xmin,v.x);xmax=std::max(xmax,v.x);zmin=std::min(zmin,v.z);zmax=std::max(zmax,v.z);}
            if(xmax<x || xmin>x+step || zmax<z || zmin>z+step)continue;
            const auto&v0=f->v[0];const auto&v1=f->v[1];const auto&v2=f->v[2];
            const double sign=(v1.x-v0.x)*(v2.z-v0.z)-(v1.z-v0.z)*(v2.x-v0.x)>=0 ? 1:-1;
            std::vector<std::vector<P>> next;
            for(const auto& poly:polygons) {
                auto inside=poly;std::vector<std::vector<P>> outside;
                // Partition only the actual triangle footprint. Extending
                // every section edge as an infinite line creates quadratic
                // fragments in coarse tiles around curved corridors.
                for(int e=0;e<3 && inside.size()>=3;++e) {
                    const auto&a=f->v[e];const auto&b_=f->v[(e+1)%3];
                    auto side=[&](P p) {return sign*((b_.x-a.x)*(p.z-a.z)-(b_.z-a.z)*(p.x-a.x));};
                    double low=1e100,high=-1e100;
                    for(const auto&p:inside) {const double s_=side(p);low=std::min(low,s_);high=std::max(high,s_);}
                    const double tolerance=1e-8*std::max(1.0,std::hypot(b_.x-a.x,b_.z-a.z));
                    if(low>=-tolerance)continue;
                    if(high<=tolerance) {inside.clear();break;}
                    std::vector<P> lo,hi;
                    for(size_t k=0;k<inside.size();++k) {
                        const P p=inside[k],q=inside[(k+1)%inside.size()];const double a_=side(p),b__=side(q);
                        if(a_<=0)lo.push_back(p);if(a_>=0)hi.push_back(p);
                        if((a_<0 && b__>0)||(a_>0 && b__<0)) {const double t=a_/(a_-b__);P v{p.x+t*(q.x-p.x),p.z+t*(q.z-p.z)};lo.push_back(v);hi.push_back(v);}
                    }
                    if(lo.size()>=3 && area(lo)>1e-10)outside.push_back(std::move(lo));inside=std::move(hi);
                }
                const double inside_area=inside.size()>=3 ? area(inside):0;
                if(inside_area<1e-10 || inside_area>=area(poly)-1e-10) {next.push_back(poly);continue;}
                for(auto&piece:outside)next.push_back(std::move(piece));next.push_back(std::move(inside));changed=true;
            }
            polygons=std::move(next);
        }
        if(!changed)return false;
        for(const auto&poly:polygons) {
            std::vector<int> ids;
            for(const auto&p:poly) {
                const auto sample=p_terrain.sample(p.x,p.z);GroundSeason season;const double e=.1;
                std::array<float,3> normal{sample.source_surface[0],sample.source_surface[1],sample.source_surface[2]};
                if(sample.source_surface[3]<0) {
                    const float nx=float(-(p_terrain.sample(p.x+e,p.z).top-p_terrain.sample(p.x-e,p.z).top)/(2*e));
                    const float nz=float(-(p_terrain.sample(p.x,p.z+e).top-p_terrain.sample(p.x,p.z-e).top)/(2*e));
                    const float inv=1/std::sqrt(1+nx*nx+nz*nz);
                    normal={nx*inv,inv,nz*inv};
                }
                const auto color=ground_color(p_terrain,sample,p.x,p.z,normal[1],step,season);
                ids.push_back(b.vertex(float(p.x-mesh.origin_x),float(sample.top),float(p.z-mesh.origin_z),normal[0],normal[1],normal[2],color,season));
            }
            for(size_t k=1;k+1<ids.size();++k)b.triangle(ids[0],ids[k],ids[k+1],true);
        }
        return true;
    };
    if(p_terrain.get_grid().source_rivers && p_terrain.has_rivers() && step<=32) {
        p_terrain.get_rivers().segments_in(mesh.origin_x,mesh.origin_z,mesh.origin_x+N*step,mesh.origin_z+N*step,
            [&](int si,int vi) { const auto &v=p_terrain.get_rivers().get_stems()[size_t(si)].v; river_cuts.push_back({v[size_t(vi)],v[size_t(vi)+1],si}); });
    }
    auto river_quad=[&](int i,int j) {
        struct P { double x,z; };
        const double x=mesh.origin_x+j*step,z=mesh.origin_z+i*step;
        std::vector<std::vector<P>> polygons{{{x,z},{x+step,z},{x+step,z+step},{x,z+step}}};
        bool changed=false;
        // 同一条河只拿离格心最近的那段（及与它差不出一格的，即拐点两侧的两段）来切：
        // v2 的中心线顶点约 1/4 格一个，弯里相邻几段方向只差几度，全拿来切会把一小格切成上百块。
        struct Near { size_t cut; double d; };
        std::vector<Near> near;
        for(size_t q=0;q<river_cuts.size();++q) {
            const auto &a=river_cuts[q].a,&c=river_cuts[q].b;
            const double margin=std::max(a.half(),c.half());
            if(std::max(a.x,c.x)+margin<x || std::min(a.x,c.x)-margin>x+step || std::max(a.z,c.z)+margin<z || std::min(a.z,c.z)-margin>z+step) continue;
            const double dx=c.x-a.x,dz=c.z-a.z,len2=dx*dx+dz*dz,cx=x+.5*step,cz=z+.5*step;
            const double t=len2>0?std::clamp(((cx-a.x)*dx+(cz-a.z)*dz)/len2,0.0,1.0):0.0;
            near.push_back({q,std::hypot(cx-(a.x+t*dx),cz-(a.z+t*dz))});
        }
        for(const Near &n:near) {
            double best=n.d;
            for(const Near &m:near) if(river_cuts[m.cut].stem==river_cuts[n.cut].stem) best=std::min(best,m.d);
            if(n.d>best+step) continue;
            const auto &cut=river_cuts[n.cut];
            const auto &a=cut.a,&c=cut.b;
            const double dx=c.x-a.x,dz=c.z-a.z,len=std::hypot(dx,dz);
            if(len<1e-6) continue;
            for(double offset:{-1.0,-0.5,0.0,0.5,1.0}) {
                auto side=[&](const P &p) {
                    const double t=((p.x-a.x)*dx+(p.z-a.z)*dz)/(len*len);
                    return ((p.z-a.z)*dx-(p.x-a.x)*dz)/len-offset*(a.half()+t*(c.half()-a.half()));
                };
                std::vector<std::vector<P>> next;
                for(const auto &poly:polygons) {
                    std::vector<P> lo,hi;
                    for(size_t k=0;k<poly.size();++k) {
                        const P p=poly[k],q=poly[(k+1)%poly.size()]; const double fp=side(p),fq=side(q);
                        if(fp<=1e-9) lo.push_back(p); if(fp>=-1e-9) hi.push_back(p);
                        if((fp<0 && fq>0)||(fp>0 && fq<0)) {
                            const double t=fp/(fp-fq); P r{p.x+t*(q.x-p.x),p.z+t*(q.z-p.z)}; lo.push_back(r); hi.push_back(r);
                        }
                    }
                    if(lo.size()>=3 && hi.size()>=3) { next.push_back(std::move(lo)); next.push_back(std::move(hi)); changed=true; }
                    else next.push_back(poly);
                }
                polygons=std::move(next);
            }
        }
        if(!changed) return false;
        for(const auto &poly:polygons) {
            std::vector<int> ids;
            for(const auto &p:poly) {
                const auto sample=p_terrain.sample(p.x,p.z); GroundSeason season;
                // 切分点仍按真实地面求坡度。窄槽的差分不能跨出整条河，
                // 否则厘米河的两岸会被两米网格平均成朝上的法线。
                double e=step;
                RiverHit nearby;
                const auto &rivers=p_terrain.get_rivers();
                if(rivers.nearest(p.x,p.z,rivers.max_reach(),nearby) && nearby.at.half()>0 && nearby.distance<=nearby.at.half()+step) {
                    e=std::max(1e-4,std::min(e,nearby.at.half()*0.25)); // 0.1 mm 仅防数值差分退化，不改河槽。
                }
                const float nx=float(-(p_terrain.sample(p.x+e,p.z).top-p_terrain.sample(p.x-e,p.z).top)/(2*e));
                const float nz=float(-(p_terrain.sample(p.x,p.z+e).top-p_terrain.sample(p.x,p.z-e).top)/(2*e));
                const float inv=1/std::sqrt(1+nx*nx+nz*nz);
                const GroundColor color=ground_color(p_terrain,sample,p.x,p.z,inv,step,season);
                ids.push_back(b.vertex(float(p.x-mesh.origin_x),float(sample.top),float(p.z-mesh.origin_z),nx*inv,inv,nz*inv,color,season));
            }
            for(size_t k=1;k+1<ids.size();++k) b.triangle(ids[0],ids[k],ids[k+1],true);
        }
        return true;
    };
    // 只把命中方格的源折线交给下面的约束三角网切分；不扫描岛上的全部河段。
    struct BodyCut { CoastV a,b; int island; bool hard; bool start_station=false,end_station=false; };
    std::vector<BodyCut> body_cuts;
    std::vector<std::vector<size_t>> body_cells;
    if (sources && step<=32.) body_cells.resize(N*N);
    auto index_cut=[&](BodyCut cut) {
        const double x=mesh.origin_x,z=mesh.origin_z;
        const auto grid_index=[&](double u){return int(std::floor(u/step));};
        const int c0=std::max(0,grid_index(std::min(cut.a.x,cut.b.x)-x-finite_grid::EPS)),
            c1=std::min(N-1,grid_index(std::max(cut.a.x,cut.b.x)-x+finite_grid::EPS));
        const int r0=std::max(0,grid_index(std::min(cut.a.z,cut.b.z)-z-finite_grid::EPS)),
            r1=std::min(N-1,grid_index(std::max(cut.a.z,cut.b.z)-z+finite_grid::EPS));
        if (r0>r1 || c0>c1) return;
        const size_t index=body_cuts.size();
        body_cuts.push_back(cut);
        for (int i=r0;i<=r1;++i) for (int j=c0;j<=c1;++j) {
            finite_grid::Segment segment{{cut.a.x,cut.a.z},{cut.b.x,cut.b.z}};
            if (finite_grid::clip(segment,{x+j*step,z+i*step,x+(j+1)*step,z+(i+1)*step}))
                body_cells[size_t(i)*N+j].push_back(index);
        }
    };
    if (!body_cells.empty()) for (const auto &source:*sources) {
        const auto &body=*source.second->body;
        if (body.buckets.empty()) continue;
        auto box_index=[&](double v,double origin,int count){return std::clamp(int(std::floor((v-origin)/body.CHUNK_SIZE_M)),0,count-1);};
        std::set<int> reaches,breaks;
        for (int i=box_index(mesh.origin_z,body.z0_m,body.bucket_rows);
                i<=box_index(mesh.origin_z+step*N,body.z0_m,body.bucket_rows);++i)
            for (int j=box_index(mesh.origin_x,body.x0_m,body.bucket_cols);
                    j<=box_index(mesh.origin_x+step*N,body.x0_m,body.bucket_cols);++j) {
                const auto &bucket=body.buckets[size_t(i)*body.bucket_cols+j];
                reaches.insert(bucket.reach_segs.begin(),bucket.reach_segs.end());
                if (step<=8.) breaks.insert(bucket.break_segs.begin(),bucket.break_segs.end());
            }
        // 干沟也保留相同的几何折线。暴雨起流是换材质，不能改变先前挂好的碰撞拓扑。
        for (int code:reaches) {
            const auto &st=body.reaches[size_t(code>>16)].stations;
            const auto center=[](const auto &p) {
                const double skew=.28*p.asymmetry*p.w_bf_m;
                return CoastV{p.x-p.tz*skew,p.z+p.tx*skew};
            };
            const int i=code&65535;
            if (body.alluvial_banks && step<=4.) {
                // 同一断面弧长在相邻地块取完全相同的点。五条线都按连续轴线采样，
                // 不以直线站间弦或当日可见水宽代替固定岸脚。
                const double s0=st[i].s_m,s1=st[i+1].s_m;
                auto a=body.bank_profile(code>>16,s0);
                const auto b=body.bank_profile(code>>16,s1);
                const double arc=s1-s0;
                double gap=2.;
                if (step<=2. && arc>1.) {
                    // 对五条曲线取最大的弦中偏移。圆弧矢高随弦长平方变化，
                    // 目标偏移 4 cm（2 m 叶格的 2%），并用切向转角补捉反弯。
                    const auto mid=body.bank_lines(code>>16,.5*(s0+s1));
                    double sag=arc*.125*std::hypot(st[i+1].tx-st[i].tx,st[i+1].tz-st[i].tz);
                    for (size_t k=0;k<mid.size();++k) {
                        const auto &u=a.lines[k],&v=b.lines[k];
                        sag=std::max(sag,std::hypot(mid[k][0]-.5*(u[0]+v[0]),mid[k][1]-.5*(u[1]+v[1])));
                    }
                    gap=std::clamp(arc*std::sqrt(.04/std::max(sag,1.e-9)),1.,6.);
                }
                const int count=std::max(1,int(std::ceil(arc/gap)));
                for (int j=1;j<=count;++j) {
                    const auto join=[&](const auto &u,const auto &v,bool primary) {
                        index_cut({{u[0],u[1]},{v[0],v[1]},source.first,false,
                                primary && j==1,primary && j==count});
                    };
                    const auto next=j==count ? b : body.bank_profile(code>>16,s0+arc*j/count);
                    for (size_t k=0;k<a.lines.size();++k) {
                        if (step<=2. || k==0 || k>=3) join(a.lines[k],next.lines[k],step<=2.);
                    }
                    if (step>2.) {a=next;continue;}
                    // 陡坎会窄于一格，即使岸脚和岸肩都入网，横跨陡坎的三角面仍会把
                    // 平缓台地切成锯齿。按同一横断面函数的实际坡折点继续贴线。
                    for (int side=0;side<2;++side) {
                        if (a.count[side]!=next.count[side]) continue;
                        for (int k=0;k<a.count[side];++k) join(a.slopes[side][k],next.slopes[side][k],false);
                    }
                    a=next;
                }
            } else index_cut({center(st[i]),center(st[i+1]),source.first,false});
        }
        for (int code:breaks) {
            const int i=code&65535;
            const auto &line=body.breaklines[size_t(code>>16)].pts;
            index_cut({{line[i][0],line[i][2]},{line[i+1][0],line[i+1][2]},source.first,true});
        }
    }
    // 地面紧急加载时按交叉格分配工作量。并行阶段只写各格的局部三角网和
    // 所在批次的采样缓存，最终以固定行列顺序写入渲染、编辑和碰撞三套索引。
    using BankKey=std::pair<float,float>;
    struct CutGrid {
        int cell;
        bool rock_line=false;
        finite_grid::Faces faces;
        std::vector<const TerrainSample*> samples;
    };
    std::vector<int> cut_slots;
    std::vector<CutGrid> grids;
    if (!body_cuts.empty()) {
        cut_slots.resize(N*N,-1);
        for (int k=0;k<N*N;++k) if (!body_cells[k].empty() && needed(k/N,k%N) && solid(k/N,k%N) && !holed(k/N,k%N)) {
            cut_slots[k]=int(grids.size());
            grids.push_back({k});
        }
    }
    constexpr int batches=64;
    std::array<std::map<BankKey,TerrainSample>,batches> cache;
    const auto bake_cuts=[&](int first,int last) {
        for (int batch=first;batch<last;++batch) {
            auto &samples=cache[batch];
            for (size_t index=grids.size()*batch/batches;index<grids.size()*(batch+1)/batches;++index) {
                auto &grid=grids[index];
                const int r=grid.cell/N,c=grid.cell%N,owner=at(r,c).island;
                const double x=mesh.origin_x+c*step,z=mesh.origin_z+r*step;
                std::vector<finite_grid::Segment> segments;
                std::vector<finite_grid::Point> anchors;
                const auto pin=[&](CoastV p) {
                    if (p.x>x && p.x<x+step && p.z>z && p.z<z+step) anchors.push_back({p.x,p.z});
                };
                grid.rock_line=!alluvial(owner);
                for (size_t id:body_cells[grid.cell]) {
                    const auto &line=body_cuts[id];
                    if (line.island!=owner) continue;
                    segments.push_back({{line.a.x,line.a.z},{line.b.x,line.b.z}});
                    if (line.start_station) pin(line.a);
                    if (line.end_station) pin(line.b);
                    grid.rock_line&=line.hard;
                }
                if (segments.empty()) continue;
                const finite_grid::Bounds box{x,z,x+step,z+step};
                if (step<=2. && alluvial(owner)) simplify_bank_segments(box,segments,anchors);
                grid.faces=finite_grid::triangulate(box,segments,{},{},alluvial(owner));
                for (size_t k=4;k<grid.faces.points.size();++k) {
                    const auto &p=grid.faces.points[k];
                    // 在实际提交的 float 局部坐标处求高度和解析法线。
                    const BankKey key{float(p.x-mesh.origin_x),float(p.z-mesh.origin_z)};
                    auto entry=samples.try_emplace(key);
                    if (entry.second) entry.first->second=sample_point(mesh.origin_x+key.first,mesh.origin_z+key.second);
                    grid.samples.push_back(&entry.first->second);
                }
            }
        }
    };
    if (p_parallel_body && leaf && grids.size()>=64) bake_island_body_rows(batches,bake_cuts,p_contact!=nullptr);
    else if (!grids.empty()) bake_cuts(0,batches);

    // 贴线与规则格共边的交点共用一个属性顶点。
    std::map<BankKey,int> bank_vertices;
    auto body_quad=[&](int r,int c) {
        if (cut_slots.empty() || cut_slots[r*N+c]<0) return false;
        const auto &grid=grids[cut_slots[r*N+c]];
        const auto &faces=grid.faces;
        if (faces.points.size()<=4) return false;
        const int owner=at(r,c).island;
        const bool rock_line=grid.rock_line;
        std::vector<int> ids{top_id[node(r,c)],top_id[node(r,c+1)],top_id[node(r+1,c+1)],top_id[node(r+1,c)]};
        std::vector<uint8_t> exposed;
        if (rock_line) {
            for (const auto* q:{&at(r,c),&at(r,c+1),&at(r+1,c+1),&at(r+1,c)})
                exposed.push_back(q->rockwall>0);
        }
        for (size_t k=4;k<faces.points.size();++k) {
            const auto &p=faces.points[k];
            // 贴线点存入 GPU 后会落到 float 格点，窄坡脚或站间交界两侧导数不同。
            // 顶点高度、法线和可交互地面统一在实际提交的局部坐标求值。
            const float local_x=float(p.x-mesh.origin_x),local_z=float(p.z-mesh.origin_z);
            int *shared=nullptr;
            if (alluvial(owner)) {
                const auto entry=bank_vertices.try_emplace({local_x,local_z},-1);
                if (!entry.second) {
                    ids.push_back(entry.first->second);
                    continue;
                }
                shared=&entry.first->second;
            }
            const auto &q=*grid.samples[k-4];
            if (rock_line) exposed.push_back(q.rockwall>0);
            const auto &n=q.source_surface;
            GroundSeason season;
            const auto color=p_contact ? GroundColor{} : ground_color(p_terrain,q,p.x,p.z,n[1],step,season);
            ids.push_back(b.vertex(local_x,float(q.top),local_z,n[0],n[1],n[2],color,season));
            if (shared) *shared=ids.back();
        }
        for (const auto &face:faces.triangles) {
            const bool hard=rock_line && exposed[face[0]] && exposed[face[1]] && exposed[face[2]];
            b.top_face(ids[face[0]],ids[face[1]],ids[face[2]],hard);
        }
        return true;
    };
    for (int i = 0; i < N; i++) {
        for (int j = 0; j < N; j++) {
            if (p_contact && !needed(i,j) && (i%bottom_stride || j%bottom_stride || !needed(i,j,bottom_stride))) continue;
            if (patch && patch->split.back().count(CutPatch::key(j,i))) {
                if (!holed(i,j)) {
                    b.edit_slot=leaf ? int8_t((i/per_chunk)*(N/per_chunk)+j/per_chunk) : int8_t(-1);
                    patch->draw(b,p_terrain,j,i,int(patch->split.size())-1);
                    b.edit_slot=-1;
                }
                continue;
            }
            if (!crop && !solid(i, j)) {
                const bool body=has_body(at(i,j).island) || has_body(at(i,j+1).island) ||
                    has_body(at(i+1,j).island) || has_body(at(i+1,j+1).island);
                if (p_terrain.get_grid().source_landscape || body) {
                    const size_t a=node(i,j), c=node(i,j+1), d=node(i+1,j), e=node(i+1,j+1);
                    clipped_triangle(a,c,d); clipped_triangle(c,e,d);
                }
                continue;
            }
            mesh.land_quads++;
            const size_t k00 = node(i, j), k01 = node(i, j + 1), k10 = node(i + 1, j), k11 = node(i + 1, j + 1);
            const bool hole = !needed(i,j) || holed(i, j);
            const int8_t edit_slot=leaf ? int8_t((i/per_chunk)*(N/per_chunk)+j/per_chunk) : int8_t(-1);
            // 从上往下看：x 向右、z 向下，(i,j) → (i,j+1) → (i+1,j) 是顺时针
            if (!hole) {
                const size_t first=mesh.indices.size();
                b.edit_slot=edit_slot;
                const bool body=has_body(at(i,j).island);
                // 岸线、深泓和崖线只改变画面。碰撞与落地窗口共用同一规则采样；
                // 带空洞的格网退回按 16 m 分槽的整格面，海岸外裁边由 clipped_triangle 保留。
                if (leaf && body) {
                    b.contact(top_id[k00],top_id[k01],top_id[k10]);
                    b.contact(top_id[k01],top_id[k11],top_id[k10]);
                    b.collide=false;
                }
                if ((body && !body_quad(i,j)) || (!body && !watershed_quad(i,j) && !river_quad(i,j))) {
                    const bool smooth=body && alluvial(at(i,j).island);
                    const bool split=body && !smooth && step<=8.;
                    // 在两种接法间比较跨对角的高差与解析法线转角（弦长）。
                    // 坡上沿等高线，近似水平时优先保留较小的弯折。
                    auto cost=[&](size_t a,size_t c) {
                        const double dy=double(top_pos[a*3+1])-top_pos[c*3+1];
                        double value=dy*dy;
                        for (int n=0;n<3;++n) {
                            const double d=step*(top_normal[a*3+n]-top_normal[c*3+n]);
                            value+=d*d;
                        }
                        return value;
                    };
                    if (smooth && cost(k00,k11)<cost(k01,k10)) {
                        b.top_face(top_id[k00],top_id[k01],top_id[k11],false);
                        b.top_face(top_id[k00],top_id[k11],top_id[k10],false);
                    } else {
                        b.top_face(top_id[k00],top_id[k01],top_id[k10],split && hard_top_face(at(i,j),at(i,j+1),at(i+1,j)));
                        b.top_face(top_id[k01],top_id[k11],top_id[k10],split && hard_top_face(at(i,j+1),at(i+1,j+1),at(i+1,j)));
                    }
                }
                b.collide=leaf;
                b.edit_slot=-1;
                if (cache_edit) mesh.natural_top_cells[size_t(i)*N+j]={first,mesh.indices.size()};
            }
            if (i % bottom_stride == 0 && j % bottom_stride == 0 && needed(i,j,bottom_stride)) {
                const int d = bottom_stride;
                const size_t b00 = node(i, j), b01 = node(i, j + d), b10 = node(i + d, j), b11 = node(i + d, j + d);
                // 岛底也进碰撞：岛体垂下去上千米，船贴着崖脚往里飞会一头扎进岩体
                b.triangle(bottom_id[b00], bottom_id[b10], bottom_id[b01], true);
                b.triangle(bottom_id[b01], bottom_id[b10], bottom_id[b11], true);
            }

            if (p_contact) continue; // 岛内块没有外壁，渲染裙边不参与碰撞。
            struct Edge {
                int ai, aj, bi, bj; // 边的两个节点
                int qi, qj; // 对面的格子
                float nx, nz; // 朝外
            };
            const Edge edges[4] = {
                { i, j, i, j + 1, i - 1, j, 0, -1 },
                { i + 1, j, i + 1, j + 1, i + 1, j, 0, 1 },
                { i, j, i + 1, j, i, j - 1, -1, 0 },
                { i, j + 1, i + 1, j + 1, i, j + 1, 1, 0 },
            };
            for (const Edge &e : edges) {
                const size_t ka = node(e.ai, e.aj), kb = node(e.bi, e.bj);
                const bool on_border = e.qi < 0 || e.qj < 0 || e.qi >= N || e.qj >= N;
                if (!solid(e.qi, e.qj) && !p_terrain.get_grid().source_landscape &&
                        !has_body(at(e.ai,e.aj).island) && !has_body(at(e.bi,e.bj).island)) {
                    // 崖壁：从顶面垂到岛底
                    b.cliff(&top_pos[ka * 3], &top_pos[kb * 3], &bottom_pos[kb * 3], &bottom_pos[ka * 3], e.nx, e.nz, true);
                } else if (on_border && !hole) {
                    b.edit_slot=cache_edit ? -1 : edit_slot;
                    // 裙边：邻块精度不同，两边的面对不齐，垂一圈同色的面把缝遮住（两面都画，从哪边看都有）
                    const float a_low[3] = { top_pos[ka * 3], top_pos[ka * 3 + 1] - skirt, top_pos[ka * 3 + 2] };
                    const float b_low[3] = { top_pos[kb * 3], top_pos[kb * 3 + 1] - skirt, top_pos[kb * 3 + 2] };
                    const int va = b.vertex(top_pos[ka * 3], top_pos[ka * 3 + 1], top_pos[ka * 3 + 2], top_normal[ka * 3], top_normal[ka * 3 + 1], top_normal[ka * 3 + 2], top_color[ka], top_season[ka]);
                    const int vb = b.vertex(top_pos[kb * 3], top_pos[kb * 3 + 1], top_pos[kb * 3 + 2], top_normal[kb * 3], top_normal[kb * 3 + 1], top_normal[kb * 3 + 2], top_color[kb], top_season[kb]);
                    const int vc = b.vertex(b_low[0], b_low[1], b_low[2], top_normal[kb * 3], top_normal[kb * 3 + 1], top_normal[kb * 3 + 2], top_color[kb], top_season[kb]);
                    const int vd = b.vertex(a_low[0], a_low[1], a_low[2], top_normal[ka * 3], top_normal[ka * 3 + 1], top_normal[ka * 3 + 2], top_color[ka], top_season[ka]);
                    b.triangle(va, vb, vc, false);
                    b.triangle(va, vc, vd, false);
                    b.triangle(va, vc, vb, false);
                    b.triangle(va, vd, vc, false);
                    b.edit_slot=-1;

                    // 岛底也一样：往上（岛里）翘一圈，从下面看不漏天。翘边的底要贴着画出来的岛底（隔格铺时是插值线，不是这一点的真值），
                    // 翘多高按格距放（相邻两块插值的差随跨度长），但不高过这里的岛体厚度，免得从地面上戳出来
                    const float ya = float(rendered_bottom(e.ai, e.aj)), yb = float(rendered_bottom(e.bi, e.bj));
                    if(p_terrain.get_grid().source_landscape) {
                        // 无崖内陆块的底壳本身就是四格一片，共用同一条底边。
                        const int stride=p_holes.empty() && has_body(at(e.ai,e.aj).island) ? bottom_stride : 1;
                        if ((e.ai==e.bi ? e.aj : e.ai)%stride) continue;
                        const int bi=e.ai+(e.bi-e.ai)*stride,bj=e.aj+(e.bj-e.aj)*stride;
                        const auto end=node(bi,bj);
                        bottom_border({mesh.origin_x+bottom_pos[ka*3],mesh.origin_z+bottom_pos[ka*3+2]},
                                {mesh.origin_x+bottom_pos[end*3],mesh.origin_z+bottom_pos[end*3+2]},ya,
                                rendered_bottom(bi,bj),at(e.ai,e.aj).island);
                        continue;
                    }
                    const float reach = float(2.0 + step * bottom_stride);
                    const float lift_a = std::max(0.5f, std::min(reach, 0.9f * (top_pos[ka * 3 + 1] - ya)));
                    const float lift_b = std::max(0.5f, std::min(reach, 0.9f * (top_pos[kb * 3 + 1] - yb)));
                    const int ua = b.vertex(bottom_pos[ka * 3], ya, bottom_pos[ka * 3 + 2], 0, -1, 0, UNDERSIDE);
                    const int ub = b.vertex(bottom_pos[kb * 3], yb, bottom_pos[kb * 3 + 2], 0, -1, 0, UNDERSIDE);
                    const int uc = b.vertex(bottom_pos[kb * 3], yb + lift_b, bottom_pos[kb * 3 + 2], 0, -1, 0, UNDERSIDE);
                    const int ud = b.vertex(bottom_pos[ka * 3], ya + lift_a, bottom_pos[ka * 3 + 2], 0, -1, 0, UNDERSIDE);
                    b.triangle(ua, ub, uc, false);
                    b.triangle(ua, uc, ud, false);
                    b.triangle(ua, uc, ub, false);
                    b.triangle(ua, ud, uc, false);
                }
            }
        }
    }
    // 混合岛、海岸或无法覆盖整幅矩形的输入一律走规则双三角，不能让 NaN 进入物理。
    if (std::any_of(mesh.ground.heights.begin(),mesh.ground.heights.end(),[](float y){return !std::isfinite(y);}))
        mesh.ground={};
    if (cache_edit) mesh.natural_samples=std::move(s);
    return mesh;
}

void filter_tile_edit_mesh(const TileMesh &m,const std::vector<int64_t> &holes,
        std::vector<int32_t> &indices,std::vector<float> &collision,bool make_collision) {
    constexpr int width=int(TileLayout::LEAF_M)/EditGrid::CHUNK;
    std::array<bool,width*width> excluded{};
    for (int64_t key:holes) {
        int i,j; EditGrid::chunk_unkey(key,i,j);
        i-=m.key.iz*width; j-=m.key.ix*width;
        if (i>=0 && i<width && j>=0 && j<width) excluded[size_t(i)*width+j]=true;
    }
    auto keep=[&](int slot){return slot<0 || !excluded[size_t(slot)];};
    indices.reserve(m.indices.size());
    for (size_t k=0;k<m.face_edit_slots.size();++k) if (keep(m.face_edit_slots[k]))
        indices.insert(indices.end(),m.indices.data()+k*3,m.indices.data()+k*3+3);
    if (make_collision) {
        collision.reserve(m.collision.size());
        for (size_t k=0;k<m.collision_edit_slots.size();++k) if (keep(m.collision_edit_slots[k]))
            collision.insert(collision.end(),m.collision.data()+k*9,m.collision.data()+k*9+9);
    }
}

void update_tile_rain(TileMesh &m,const IslandBodySources &sources) {
    for (size_t k=0;k<m.rain_sites.size();++k) {
        if (m.uvs[2*k]<0.f) continue; // 当前地质剖面不沿用旧地表的浅雨洼
        const auto &site=m.rain_sites[k];
        const auto it=sources.find(site.island);
        if (it==sources.end()) continue;
        float wetness,puddle,depth;
        island_body_refresh_rain(*it->second,site,m.origin_x+m.positions[k*3],m.origin_z+m.positions[k*3+2],wetness,puddle,depth);
        m.colors[k*4+3]=1.f-wetness;
        m.uvs[k*2]=puddle;
        if (!m.banks.empty() && m.banks[k*2+1]>0.f) m.uvs[k*2+1]=depth;
    }
    constexpr int n=TileLayout::CELLS+3;
    for (size_t k=0;k<m.natural_samples.size();++k) {
        auto &q=m.natural_samples[k];
        const auto it=sources.find(q.rain_site.island);
        if (it==sources.end()) continue;
        island_body_refresh_rain(*it->second,q.rain_site,m.origin_x+2.*(int(k%n)-1),m.origin_z+2.*(int(k/n)-1),
                q.runoff_wetness,q.puddle_weight,q.bank_surface.depth);
    }
}

std::vector<int64_t> tile_edit_chunks(const TileLayout &p_layout, const TerrainEdits &p_edits, const TileKey &p_key) {
    std::vector<int64_t> out;
    if (p_key.level != p_layout.get_max_level() || p_edits.empty()) {
        return out;
    }
    double x = 0.0, z = 0.0;
    p_layout.corner(p_key, x, z);
    const double s = p_layout.size(p_key.level);
    // 往里缩半格：块边正好落在叶块边上，别把隔壁叶块的块也算进来
    out = p_edits.chunks_in(x + 0.5, z + 0.5, x + s - 0.5, z + s - 0.5);
    std::sort(out.begin(), out.end());
    return out;
}

double soil_depth_at(const WorldTerrain &p_terrain, double p_x, double p_z) {
    const auto &grid=p_terrain.get_grid();
    if (const auto ib=p_terrain.get_island_body_at(grid.island[grid.nearest_cell(p_x,p_z)])) {
        const auto sf=ib->body->sample_surface(p_x,p_z);
        return sf.land && sf.soil_m>=0.20 ? EditGrid::STEP_M*std::max(1.,std::round(sf.soil_m/EditGrid::STEP_M)) : 0.;
    }
    // 地表类：0 虚空 1 崖缘 2 裸岩 3 高山草甸 4 林地 5 灌丛 6 草坡 7 可耕地 8 梯田 9 湿地 10 河道 11 湖
    static const double DEPTH[COVER_CLASSES] = { 0.0, 0.5, 0.0, 1.0, 2.0, 2.0, 2.0, 2.0, 2.0, 2.5, 1.0, 0.0 };
    const CoverMix mix = p_terrain.cover(p_x, p_z);
    double d = 0.0;
    for (int k = 0; k < COVER_CLASSES; k++) {
        d += mix.w[k] * DEPTH[k];
    }
    return std::floor(d / EditGrid::STEP_M + 0.5) * EditGrid::STEP_M;
}

namespace {

constexpr GroundColor DUG_SOIL{ 0.44f, 0.34f, 0.24f }; // 挖开的土（潮）
constexpr GroundColor DUG_STONE{ 0.54f, 0.52f, 0.49f }; // 挖到土层以下：石
constexpr GroundColor RAISED{ 0.52f, 0.41f, 0.29f }; // 垒上来的土（夯过）
constexpr GroundColor WALL_SOIL{ 0.47f, 0.37f, 0.27f };
constexpr GroundColor WALL_STONE{ 0.57f, 0.55f, 0.52f };
constexpr GroundColor WALL_RAISED{ 0.51f, 0.41f, 0.29f };
constexpr uint64_t BAND_SEED = 0xEA27B5ull;
constexpr float SKIRT_INNER_M = 0.3f; // 块里没改过的格挨着粗格垂这么深（只遮 T 形接缝）
constexpr float TILE_EDGE_INSET_M = 0.01f; // 坎在叶块边上时往低的那格让这么多（邻块的裙边在那条线上）

GroundColor shade(const GroundColor &p_c, double p_k) {
    const float k = float(p_k);
    return { p_c.r * k, p_c.g * k, p_c.b * k };
}

} // namespace

TileMesh build_edit_patch(const WorldTerrain &p_terrain, const TileLayout &p_layout, const TerrainEdits &p_edits, int p_ci, int p_cj,
        const TileMesh *p_natural) {
    constexpr int C = EditGrid::CHUNK;
    constexpr int N = TileLayout::CELLS;
    TileMesh mesh;
    const TileKey key = p_layout.leaf_of_chunk(p_ci, p_cj);
    mesh.key = key;
    p_layout.corner(key, mesh.origin_x, mesh.origin_z);
    const double step = p_layout.step(key.level);
    const int per = int(std::lround(C * EditGrid::CELL_M / step)); // 一块每边几个粗格（8）
    const int fine = int(std::lround(step / EditGrid::CELL_M)); // 一个粗格每边几格（2）
    const int q0i = p_ci * per - key.iz * N, q0j = p_cj * per - key.ix * N; // 这块的第一个粗格在叶块里的行列
    const int gi0 = p_ci * C, gj0 = p_cj * C; // 这块的第一格（全局格号）

    // 粗格的节点：与叶块逐位同样取样、同样算法线与地皮色（外面多一圈好算法线）
    const int W = per + 3;
    std::vector<TerrainSample> s(size_t(W) * W);
    auto at = [&](int di, int dj) -> TerrainSample & { return s[size_t(di + 1) * W + size_t(dj + 1)]; };
    for (int di = -1; di <= per + 1; di++) {
        for (int dj = -1; dj <= per + 1; dj++) {
            if (p_natural && p_natural->key==key && !p_natural->natural_samples.empty())
                at(di,dj)=p_natural->natural_samples[size_t(q0i+di+1)*(N+3)+q0j+dj+1];
            else at(di, dj) = p_terrain.sample(mesh.origin_x + (q0j + dj) * step, mesh.origin_z + (q0i + di) * step,false);
        }
    }
    struct Node {
        double top = 0.0;
        double runoff_wetness=0, puddle_weight=0;
        BankSurface bank;
        double n[3] = { 0.0, 1.0, 0.0 };
        double c[3] = { 0.0, 0.0, 0.0 };
        double season[4] = { 0.0, 0.0, 0.0, 0.0 };
        double surface[4] = { 255.0, 0.0, 0.0, 0.0 };
    };
    std::vector<Node> nodes(size_t(per + 1) * (per + 1));
    auto node = [&](int di, int dj) -> Node & { return nodes[size_t(di) * (per + 1) + size_t(dj)]; };
    for (int di = 0; di <= per; di++) {
        for (int dj = 0; dj <= per; dj++) {
            const TerrainSample &c = at(di, dj);
            Node &nd = node(di, dj);
            nd.top = c.top;
            nd.runoff_wetness=c.runoff_wetness;
            nd.puddle_weight=c.puddle_weight;
            nd.bank=c.bank_surface;
            const int i = q0i + di, j = q0j + dj;
            const float x = float(j * step), z = float(i * step);
            const float nx = float(-(at(di, dj + 1).top - at(di, dj - 1).top) / (2.0 * step));
            const float nz = float(-(at(di + 1, dj).top - at(di - 1, dj).top) / (2.0 * step));
            const float len = std::sqrt(nx * nx + 1.0f + nz * nz);
            const float ux = c.source_surface[3]>=0 ? c.source_surface[0] : nx/len;
            const float uy = c.source_surface[3]>=0 ? c.source_surface[1] : 1.f/len;
            const float uz = c.source_surface[3]>=0 ? c.source_surface[2] : nz/len;
            nd.n[0] = ux, nd.n[1] = uy, nd.n[2] = uz;
            if (!c.land) {
                continue;
            }
            GroundSeason season;
            const GroundColor col = ground_color(p_terrain, c, mesh.origin_x + x, mesh.origin_z + z, uy, step, season);
            nd.c[0] = col.r, nd.c[1] = col.g, nd.c[2] = col.b;
            for (int k = 0; k < 4; k++) {
                nd.season[k] = season.v[k];
                nd.surface[k] = season.surface[k];
            }
        }
    }
    auto solid = [&](int qi, int qj) {
        const auto &a=at(qi,qj),&b=at(qi,qj+1),&c=at(qi+1,qj),&d=at(qi+1,qj+1);
        return a.land && b.land && c.land && d.land &&
            (!(p_terrain.get_grid().source_landscape || std::max({a.soil_m,b.soil_m,c.soil_m,d.soil_m})>=0.f) ||
                (a.island==b.island && a.island==c.island && a.island==d.island));
    };
    // 粗格 (qi, qj) 里的点 (u, v)（u 沿 x、v 沿 z，0..1）：按叶块的两个三角形插值（对角线 (0,1)–(1,0)）
    struct Attr {
        double runoff_wetness=0, puddle_weight=0;
        BankSurface bank;
        double y = 0.0, n[3] = { 0.0, 1.0, 0.0 }, c[3] = { 0.0, 0.0, 0.0 }, season[4] = { 0.0, 0.0, 0.0, 0.0 }, surface[4] = {255.0,0.0,0.0,0.0};
    };
    auto interp = [&](int qi, int qj, double u, double v) {
        const Node &a00 = node(qi, qj), &a01 = node(qi, qj + 1), &a10 = node(qi + 1, qj), &a11 = node(qi + 1, qj + 1);
        double w00, w01, w10, w11;
        if (u + v <= 1.0) {
            w00 = 1.0 - u - v, w01 = u, w10 = v, w11 = 0.0;
        } else {
            w00 = 0.0, w01 = 1.0 - v, w10 = 1.0 - u, w11 = u + v - 1.0;
        }
        Attr out;
        out.y = w00 * a00.top + w01 * a01.top + w10 * a10.top + w11 * a11.top;
        out.runoff_wetness=w00*a00.runoff_wetness+w01*a01.runoff_wetness+w10*a10.runoff_wetness+w11*a11.runoff_wetness;
        auto bank_value=[&](float BankSurface::*member) {
            return float(w00*(a00.bank.*member)+w01*(a01.bank.*member)+w10*(a10.bank.*member)+w11*(a11.bank.*member));
        };
        out.bank={bank_value(&BankSurface::depth),bank_value(&BankSurface::drawdown),bank_value(&BankSurface::grain)};
        out.puddle_weight=w00*a00.puddle_weight+w01*a01.puddle_weight+w10*a10.puddle_weight+w11*a11.puddle_weight;
        for (int k = 0; k < 3; k++) {
            out.n[k] = w00 * a00.n[k] + w01 * a01.n[k] + w10 * a10.n[k] + w11 * a11.n[k];
            out.c[k] = w00 * a00.c[k] + w01 * a01.c[k] + w10 * a10.c[k] + w11 * a11.c[k];
        }
        for (int k = 0; k < 4; k++) {
            out.season[k] = w00 * a00.season[k] + w01 * a01.season[k] + w10 * a10.season[k] + w11 * a11.season[k];
            out.surface[k] = w00*a00.surface[k]+w01*a01.surface[k]+w10*a10.surface[k]+w11*a11.surface[k];
        }
        const double len = std::sqrt(out.n[0] * out.n[0] + out.n[1] * out.n[1] + out.n[2] * out.n[2]);
        for (int k = 0; k < 3; k++) {
            out.n[k] = len > 0.0 ? out.n[k] / len : (k == 1 ? 1.0 : 0.0);
        }
        return out;
    };
    // 块里第 (fi, fj) 格的角 (ci, cj ∈ {0, 1})
    auto corner_attr = [&](int fi, int fj, int ci, int cj) {
        return interp(fi / fine, fj / fine, double(fj % fine + cj) / fine, double(fi % fine + ci) / fine);
    };
    auto local_x = [&](int fj) { return (q0j + fj / fine) * step + double(fj % fine) * EditGrid::CELL_M; }; // 格的西边（叶块局部坐标）
    auto local_z = [&](int fi) { return (q0i + fi / fine) * step + double(fi % fine) * EditGrid::CELL_M; };
    std::vector<double> soil(size_t(C) * C, 0.0);
    auto soil_of = [&](int fi, int fj) -> double & { return soil[size_t(fi) * C + size_t(fj)]; };
    auto patch_soil=[&](int fi,int fj) {
        const double u=(fj+.5)/fine,v=(fi+.5)/fine;
        const int i=int(std::floor(v)),j=int(std::floor(u));
        const double a=at(i,j).soil_m,b=at(i,j+1).soil_m,c=at(i+1,j).soil_m,d=at(i+1,j+1).soil_m;
        if (std::max({a,b,c,d})<0.) return soil_depth_at(p_terrain,mesh.origin_x+q0j*step+fj+.5,mesh.origin_z+q0i*step+fi+.5);
        const double x=u-j,z=v-i;
        const double depth=std::max(0.,a)*(1-x)*(1-z)+std::max(0.,b)*x*(1-z)+std::max(0.,c)*(1-x)*z+std::max(0.,d)*x*z;
        return depth<.20 ? 0. : EditGrid::STEP_M*std::max(1.,std::round(depth/EditGrid::STEP_M));
    };
    for (int fi = 0; fi < C; fi++) {
        for (int fj = 0; fj < C; fj++) {
            soil_of(fi, fj) = patch_soil(fi,fj);
        }
    }
    auto cell_solid = [&](int fi, int fj) { return solid(fi / fine, fj / fine); };
    auto season_of = [](const Attr &p_a) {
        GroundSeason se;
        se.runoff_wetness=float(p_a.runoff_wetness);
        se.puddle_weight=float(p_a.puddle_weight);
        se.bank=p_a.bank;
        for (int k = 0; k < 4; k++) {
            se.v[k] = uint8_t(std::lround(std::clamp(p_a.season[k], 0.0, 255.0)));
            se.surface[k] = uint8_t(std::lround(std::clamp(p_a.surface[k],0.0,255.0)));
        }
        return se;
    };
    auto color_of = [](const Attr &p_a) { return GroundColor{ float(p_a.c[0]), float(p_a.c[1]), float(p_a.c[2]) }; };

    Builder b{ mesh, true };
    auto push = [&](double x, double y, double z, const double *n, const GroundColor &c, const GroundSeason &se) {
        return b.vertex(float(x), float(y), float(z), float(n[0]), float(n[1]), float(n[2]), c, se);
    };
    const double H = EditGrid::STEP_M;

    if (p_natural && !p_natural->natural_top_cells.empty()) {
        const auto &base=*p_natural;
        const auto range=[&](int i,int j) {
            return base.natural_top_cells[size_t(q0i+i/fine)*N+q0j+j/fine];
        };
        // 原岸线三角只用于补丁的渲染裁切；挖填碰撞另取规则高程，竖坎也不继承切线碎边。
        b.collide=false;
        const auto &g=base.ground;
        constexpr int div=2; // 每米两个跨距，改地中心与四角都有原始承重点。
        using Foot=std::array<float,3>;
        auto support=[&](int r,int c,int d)->Foot {
            const int i=std::min(r/(div*fine),per-1),j=std::min(c/(div*fine),per-1);
            const double x=q0j*step+double(c)/div,z=q0i*step+double(r)/div;
            // 外圈同相邻 2 m 槽共边。海岸没有完整高程图，沿用整格双三角。
            const bool rim=!r || !c || r==div*C || c==div*C;
            const double y=rim || g.heights.empty() ?
                interp(i,j,double(c)/(div*fine)-j,double(r)/(div*fine)-i).y :
                g.heights[size_t(std::lround(z/g.step))*g.width+std::lround(x/g.step)];
            return {float(x),float(y+d*H),float(z)};
        };
        auto face=[&](const Foot &a,const Foot &p,const Foot &c) {
            for (const Foot *v:{&a,&p,&c}) mesh.collision.insert(mesh.collision.end(),v->begin(),v->end());
        };
        struct Vertex { finite_grid::Point p;double y;std::array<double,3> normal;GroundColor color;GroundSeason season; };
        auto load=[&](int id) {
            const size_t i=size_t(id);
            GroundSeason rs;
            std::copy_n(base.season.data()+4*i,4,rs.v);
            std::copy_n(base.surface.data()+4*i,4,rs.surface);
            rs.runoff_wetness=1.f-base.colors[4*i+3];
            rs.puddle_weight=base.uvs[2*i];
            if (!base.banks.empty()) rs.bank={base.uvs[2*i+1],base.banks[2*i],base.banks[2*i+1]};
            return Vertex{{base.positions[3*i],base.positions[3*i+2]},base.positions[3*i+1],
                {base.normals[3*i],base.normals[3*i+1],base.normals[3*i+2]},
                {base.colors[4*i],base.colors[4*i+1],base.colors[4*i+2]},rs};
        };
        auto at_triangle=[&](size_t first){return std::array<Vertex,3>{
            load(base.indices[first]),load(base.indices[first+1]),load(base.indices[first+2])};};
        auto height_on=[](const std::array<Vertex,3> &tri,finite_grid::Point p) {
            const double det=finite_grid::cross(tri[0].p,tri[1].p,tri[2].p);
            if (det<=1e-14) return tri[0];
            const double u=finite_grid::cross(tri[0].p,p,tri[2].p)/det;
            const double v=finite_grid::cross(tri[0].p,tri[1].p,p)/det;
            auto mix=[&](auto member){return member(tri[0])*(1.-u-v)+member(tri[1])*u+member(tri[2])*v;};
            Vertex q=tri[0];
            q.p=p;q.y=mix([](const auto &a){return a.y;});
            for (int k=0;k<3;++k) q.normal[k]=mix([&](const auto &a){return a.normal[k];});
            q.color={float(mix([](const auto &a){return a.color.r;})),float(mix([](const auto &a){return a.color.g;})),
                float(mix([](const auto &a){return a.color.b;}))};
            for (int k=0;k<4;++k) {
                q.season.v[k]=uint8_t(std::clamp(std::lround(mix([&](const auto &a){return a.season.v[k];})),0L,255L));
                q.season.surface[k]=uint8_t(std::clamp(std::lround(mix([&](const auto &a){return a.season.surface[k];})),0L,255L));
            }
            q.season.runoff_wetness=float(mix([](const auto &a){return a.season.runoff_wetness;}));
            q.season.puddle_weight=float(mix([](const auto &a){return a.season.puddle_weight;}));
            q.season.bank.depth=float(mix([](const auto &a){return a.season.bank.depth;}));
            q.season.bank.drawdown=float(mix([](const auto &a){return a.season.bank.drawdown;}));
            q.season.bank.grain=float(mix([](const auto &a){return a.season.bank.grain;}));
            return q;
        };
        auto clip_side=[](std::vector<finite_grid::Point> &poly,const auto &distance) {
            std::vector<finite_grid::Point> next;
            for (size_t k=0;k<poly.size();++k) {
                const auto a=poly[k],c=poly[(k+1)%poly.size()];
                const double u=distance(a),v=distance(c);
                if (u>=0.) next.push_back(a);
                if ((u<0. && v>0.) || (u>0. && v<0.)) next.push_back(finite_grid::lerp(a,c,u/(u-v)));
            }
            poly.swap(next);
        };
        auto emit=[&](Vertex v,int d,double depth) {
            if (d!=0) {
                const bool rock=d<0 && -d*H>=depth-1e-9;
                v.color=d>0 ? RAISED : rock ? DUG_STONE : DUG_SOIL;
                v.season=GroundSeason();
                v.season.surface[0]=rock ? 255 : 0;
            }
            return push(v.p.x,v.y+d*H,v.p.z,v.normal.data(),v.color,v.season);
        };
        for (int i=0;i<C;i+=fine) for (int j=0;j<C;j+=fine) {
            const auto limits=range(i,j);
            if (limits[0]==limits[1]) continue;
            bool changed=false;
            for (int a=0;a<fine;++a) for (int c=0;c<fine;++c) changed|=p_edits.step_at(gi0+i+a,gj0+j+c)!=0;
            for (size_t k=limits[0];k<limits[1];k+=3) {
                const auto tri=at_triangle(k);
                if (!changed) {
                    const int p=emit(tri[0],0,0.),q=emit(tri[1],0,0.),r=emit(tri[2],0,0.);
                    b.triangle(p,q,r,true);
                    continue;
                }
                for (int a=0;a<fine;++a) for (int c=0;c<fine;++c) {
                    const double x=local_x(j+c),z=local_z(i+a);
                    std::vector<finite_grid::Point> poly{tri[0].p,tri[1].p,tri[2].p};
                    clip_side(poly,[&](auto p){return p.x-x;});
                    clip_side(poly,[&](auto p){return x+1.-p.x;});
                    clip_side(poly,[&](auto p){return p.z-z;});
                    clip_side(poly,[&](auto p){return z+1.-p.z;});
                    if (poly.size()<3) continue;
                    const int d=p_edits.step_at(gi0+i+a,gj0+j+c);
                    const double soil_depth=soil_of(i+a,j+c);
                    const int first=emit(height_on(tri,poly[0]),d,soil_depth);
                    int prev=emit(height_on(tri,poly[1]),d,soil_depth);
                    for (size_t n=2;n<poly.size();++n) {
                        const int curr=emit(height_on(tri,poly[n]),d,soil_depth);
                        if (finite_grid::cross(poly[0],poly[n-1],poly[n])>1e-10) b.triangle(first,prev,curr,true);
                        prev=curr;
                    }
                }
            }
        }
        constexpr std::array<std::array<int,2>,4> directions{{{{-1,0}},{{1,0}},{{0,-1}},{{0,1}}}};
        for (int i=0;i<C;++i) for (int j=0;j<C;++j) {
            const auto limits=range(i,j);
            if (limits[0]==limits[1]) continue;
            const int d=p_edits.step_at(gi0+i,gj0+j);
            for (int r=i*div;r<(i+1)*div;++r) for (int c=j*div;c<(j+1)*div;++c) {
                const auto a=support(r,c,d),p=support(r,c+1,d),q=support(r+1,c,d),v=support(r+1,c+1,d);
                face(a,p,q);
                face(p,v,q);
            }
            for (const auto &dir:directions) {
                const int ni=i+dir[0],nj=j+dir[1],other=p_edits.step_at(gi0+ni,gj0+nj);
                if (other==d) continue;
                const bool inside=ni>=0 && ni<C && nj>=0 && nj<C;
                if (inside && range(ni,nj)[0]==range(ni,nj)[1]) continue;
                const bool neighbor=inside || p_edits.chunk_active(EditGrid::chunk_of(gi0+ni),EditGrid::chunk_of(gj0+nj));
                if (neighbor && d<other) continue;
                const int r0=(i+std::max(0,dir[0]))*div,c0=(j+std::max(0,dir[1]))*div;
                const int dr=std::abs(dir[1]),dc=std::abs(dir[0]);
                const int hi_step=std::max(d,other),lo_step=std::min(d,other);
                for (int s=0;s<div;++s) {
                    const int r=r0+s*dr,c=c0+s*dc;
                    auto p=support(r,c,hi_step),q=support(r+dr,c+dc,hi_step);
                    auto u=support(r,c,lo_step),v=support(r+dr,c+dc,lo_step);
                    // 从高地看向低地，墙面法线朝低地。
                    if ((dir[0]-dir[1])*(d-other)<0) {std::swap(p,q);std::swap(u,v);}
                    face(p,q,v);
                    face(p,v,u);
                }
                const double x=local_x(j)+std::max(0,dir[1]),z=local_z(i)+std::max(0,dir[0]);
                const finite_grid::Point a{x,z},end{x+std::abs(dir[0]),z+std::abs(dir[1])};
                std::vector<std::pair<double,double>> heights;
                for (size_t k=limits[0];k<limits[1];k+=3) {
                    const auto tri=at_triangle(k);
                    double lo=0.,hi=1.;
                    bool hit=true;
                    for (int e=0;e<3;++e) {
                        const auto p=tri[e].p,q=tri[(e+1)%3].p;
                        const double u=finite_grid::cross(p,q,a),v=finite_grid::cross(p,q,end);
                        if (u< -1e-8 && v< -1e-8) {hit=false;break;}
                        if ((u<0.)!=(v<0.) && std::abs(u-v)>1e-12) {
                            if (u<0.) lo=std::max(lo,u/(u-v)); else hi=std::min(hi,u/(u-v));
                        }
                    }
                    if (hit && hi>lo+1e-8) for (double f:{lo,hi})
                        heights.emplace_back(f,height_on(tri,finite_grid::lerp(a,end,f)).y);
                }
                std::sort(heights.begin(),heights.end());
                heights.erase(std::unique(heights.begin(),heights.end(),[](auto p,auto q){return std::abs(p.first-q.first)<1e-8;}),heights.end());
                const float nx=float(d>other ? dir[1] : -dir[1]),nz=float(d>other ? dir[0] : -dir[0]);
                for (size_t k=1;k<heights.size();++k) {
                    const auto p=finite_grid::lerp(a,end,heights[k-1].first),q=finite_grid::lerp(a,end,heights[k].first);
                    const double y=heights[k-1].second,h=heights[k].second;
                    const double top=std::max(d,other)*H,bottom=std::min(d,other)*H;
                    const float a0[]={float(p.x),float(y+top),float(p.z)},b0[]={float(q.x),float(h+top),float(q.z)};
                    const float a1[]={float(p.x),float(y+bottom),float(p.z)},b1[]={float(q.x),float(h+bottom),float(q.z)};
                    b.wall(a0,b0,b1,a1,nx,nz,top>0. ? WALL_RAISED : WALL_SOIL,WALL_STONE,true);
                }
            }
        }
        return mesh;
    }

    // 顶面：每格自己四个顶点（格与格级数不同，角上不共用）
    for (int fi = 0; fi < C; fi++) {
        for (int fj = 0; fj < C; fj++) {
            if (!cell_solid(fi, fj)) {
                continue;
            }
            mesh.land_quads++;
            const int d = p_edits.step_at(gi0 + fi, gj0 + fj);
            int id[2][2];
            for (int ci = 0; ci < 2; ci++) {
                for (int cj = 0; cj < 2; cj++) {
                    const Attr a = corner_attr(fi, fj, ci, cj);
                    GroundColor c = color_of(a);
                    GroundSeason se;
                    if (d == 0) {
                        se = season_of(a);
                    } else if (d > 0) {
                        c = RAISED;
                        se.surface[0]=0;
                    } else {
                        c = -d * H >= soil_of(fi, fj) - 1e-9 ? DUG_STONE : DUG_SOIL;
                        se.surface[0]=(-d*H>=soil_of(fi,fj)-1e-9)?255:0;
                    }
                    const double x = local_x(fj) + cj * EditGrid::CELL_M, z = local_z(fi) + ci * EditGrid::CELL_M;
                    id[ci][cj] = push(x, a.y + d * H, z, a.n, c, se);
                }
            }
            b.triangle(id[0][0], id[0][1], id[1][0], true);
            b.triangle(id[0][1], id[1][1], id[1][0], true);
        }
    }

    // 坎与裙边：每格看四个邻格
    struct Dir {
        int di, dj;
    };
    const Dir dirs[4] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
    for (int fi = 0; fi < C; fi++) {
        for (int fj = 0; fj < C; fj++) {
            if (!cell_solid(fi, fj)) {
                continue;
            }
            const int da = p_edits.step_at(gi0 + fi, gj0 + fj);
            for (const Dir &dir : dirs) {
                const int ni = fi + dir.di, nj = fj + dir.dj;
                const bool inside = ni >= 0 && nj >= 0 && ni < C && nj < C;
                const int db = p_edits.step_at(gi0 + ni, gj0 + nj);
                const bool other_active = !inside && p_edits.chunk_active(EditGrid::chunk_of(gi0 + ni), EditGrid::chunk_of(gj0 + nj));
                // 两格共有的那条边的两个端点（这一格的角）
                int c0i, c0j, c1i, c1j;
                if (dir.di != 0) {
                    c0i = c1i = dir.di > 0 ? 1 : 0;
                    c0j = 0, c1j = 1;
                } else {
                    c0j = c1j = dir.dj > 0 ? 1 : 0;
                    c0i = 0, c1i = 1;
                }
                const double x0 = local_x(fj) + c0j * EditGrid::CELL_M, z0 = local_z(fi) + c0i * EditGrid::CELL_M;
                const double x1 = local_x(fj) + c1j * EditGrid::CELL_M, z1 = local_z(fi) + c1i * EditGrid::CELL_M;
                const Attr a0 = corner_attr(fi, fj, c0i, c0j), a1 = corner_attr(fi, fj, c1i, c1j);
                const double n0 = a0.y, n1 = a1.y;
                if (da == db) {
                    // 裙边：没改过的格挨着粗格（隔壁块没改动，由叶块画）——遮住 T 形接缝；在叶块边上垂得同叶块的裙边一样深
                    if (da == 0 && !inside && !other_active) {
                        const int qi = q0i + fi / fine, qj = q0j + fj / fine;
                        const bool tile_edge = (dir.di < 0 && qi == 0) || (dir.di > 0 && qi == N - 1) || (dir.dj < 0 && qj == 0) || (dir.dj > 0 && qj == N - 1);
                        const double depth = tile_edge ? 2.0 + step : SKIRT_INNER_M;
                        const GroundColor g0 = color_of(a0), g1 = color_of(a1);
                        const GroundSeason s0 = season_of(a0), s1 = season_of(a1);
                        const int va = push(x0, n0, z0, a0.n, g0, s0), vb = push(x1, n1, z1, a1.n, g1, s1);
                        const int vc = push(x1, n1 - depth, z1, a1.n, g1, s1), vd = push(x0, n0 - depth, z0, a0.n, g0, s0);
                        b.triangle(va, vb, vc, false);
                        b.triangle(va, vc, vd, false);
                        b.triangle(va, vc, vb, false);
                        b.triangle(va, vd, vc, false);
                    }
                    continue;
                }
                // 坎归谁出：同一块里、隔壁块也有改动时归高的那格；隔壁块没改动（叶块画的）就归这一块
                if ((inside || other_active) && da < db) {
                    continue;
                }
                const bool a_high = da > db;
                const int lo = std::min(da, db), hi = std::max(da, db);
                // 朝外 = 朝低的那格
                const float ox = float(a_high ? dir.dj : -dir.dj), oz = float(a_high ? dir.di : -dir.di);
                // 坎后面是高的那格的土：土层按它算
                const double soil_hi = a_high ? soil_of(fi, fj)
                                              : inside ? soil_of(ni, nj)
                                                       : patch_soil(ni,nj);
                // 在叶块边上：往低的那格让一点
                double sx = 0.0, sz = 0.0;
                const bool on_tile_edge = (dir.dj != 0 && (std::abs(x0) < 1e-6 || std::abs(x0 - N * step) < 1e-6)) ||
                        (dir.di != 0 && (std::abs(z0) < 1e-6 || std::abs(z0 - N * step) < 1e-6));
                if (on_tile_edge) {
                    sx = ox * TILE_EDGE_INSET_M;
                    sz = oz * TILE_EDGE_INSET_M;
                }
                for (int level = lo; level < hi; level++) {
                    GroundColor c;
                    if (level >= 0) {
                        c = WALL_RAISED;
                    } else {
                        c = -(level + 1) * H >= soil_hi - 1e-9 ? WALL_STONE : WALL_SOIL;
                    }
                    c = shade(c, 1.0 + 0.05 * hash_noise(BAND_SEED, level * 1.7, 0.0));
                    const float p0[3] = { float(x0 + sx), float(n0 + (level + 1) * H), float(z0 + sz) };
                    const float p1[3] = { float(x1 + sx), float(n1 + (level + 1) * H), float(z1 + sz) };
                    const float p2[3] = { float(x1 + sx), float(n1 + level * H), float(z1 + sz) };
                    const float p3[3] = { float(x0 + sx), float(n0 + level * H), float(z0 + sz) };
                    b.wall(p0, p1, p2, p3, ox, oz, c, c, true);
                }
            }
        }
    }
    return mesh;
}
