#include "generator/src/island/formation_support.hpp"
#include "generator/src/island/outlet_path.hpp"
#include "generator/src/island/territory_capacity.hpp"

void test_natural_planet() {
    namespace pl = skyisle::planet;
    std::printf("[natural_planet]\n");
    GenConfig cfg;
    std::string error;
    const auto defaults = read_bytes(std::string(ZHOUZHU_SOURCE_DIR) + "/tools/nature/defaults.tsv");
    check(parse_gen_config(defaults, cfg, error) && pl::natural_v2(cfg.planet), "独立行星默认配置 " + error);
    auto &c = cfg.planet;
    {
        // 跨日界线、极区、重合与并列距离，按完整点积排序交叉核对。
        std::vector<pl::Vec3> pts={{1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1},{1,0,0}};
        for(double lat:{-89.99,0.,38.,89.99})for(double lon:{179.99,-179.99,0.,90.})
            pts.push_back(pl::latlon_to_xyz(lat,lon));
        const auto exact=[&](int k) {
            std::vector<int64_t> index;
            std::vector<double> angles;
            pl::knn(pts,k,index,angles);
            for(size_t a=0;a<pts.size();++a) {
                std::vector<std::pair<double,size_t>> distances;
                for(size_t b=0;b<pts.size();++b)if(a!=b)
                    distances.emplace_back(-pl::dot_gemm(pts[a],pts[b]),b);
                std::sort(distances.begin(),distances.end());
                for(int m=0;m<k;++m) {
                    const auto [neg,b]=distances[m];
                    if(index[a*k+m]!=int64_t(b) || angles[a*k+m]!=std::acos(std::clamp(-neg,-1.,1.)))return false;
                }
            }
            return true;
        };
        check(exact(1)&&exact(6)&&exact(int(pts.size())-1),"球面近邻与完整点积排序的岛群编号和角距相同");
        pts.push_back({0.,0.,.98});
        check(exact(6),"非单位输入保留完整近邻遍历");
    }
    {
        // 对照原 40 次二分。覆盖扩区、靠近端点、曲线拐点及精确网格之外的回退。
        const auto same=[](double start,double span,double value,const auto& area) {
            double lo=start,hi=start+span;
            const auto fast=skyisle::island::detail::pressure_for_area(lo,hi,area(lo),area(hi),value,area);
            for(int k=0;k<40;++k){
                const double mid=.5*(lo+hi);
                if(area(mid)<value)lo=mid;else hi=mid;
            }
            return fast==hi;
        };
        bool match=true;
        for(double start:{0.,0x1p-40,17.3125,490.,8193.,.1})for(double span:{1.,2.,64.}) {
            const auto area=[=](double p){return (p-start+1.)*std::min(5.,p-start+.25);};
            for(double q:{0x1p-39,.01,.375,.5,.8,1.-0x1p-40,1.})
                match&=same(start,span,area(start+span*q),area);
        }
        check(match,"群界快速求解保持原二分精度及临界取值");
    }
    {
        using namespace skyisle::island;
        IslandBody3D hole;
        hole.rows=hole.cols=13;
        hole.x0_m=hole.z0_m=-60.;
        hole.spacing_m=10.;
        // 模拟狭窄空隙内被平滑的岸距。中心场值绝对值不足 24，实际岸线约在 35 m 外。
        for(int z=-6;z<=6;++z)for(int x=-6;x<=6;++x)
            hole.ctrl_coast_m.push_back(float(.3*(10.*std::hypot(x,z)-35.)));
        const OutletDisk disk(hole);
        check(disk.clear(0.,0.,24.05,.03) && !disk.clear(15.,0.,24.05,.03),
              "河口端盖按整个圆盘核对，拒绝部分压岸的端盖");
        const auto field=[&](double x,double z){
            return body_geometry::eval_bspline(hole.ctrl_coast_m,13,13,6.+x/10.,6.+z/10.,10.);
        };
        check(outlet_headings(-48.,0.,0.,8.,.5,24.05,32,field).empty() &&
              !outlet_headings(-48.,0.,0.,8.,.5,24.05,32,field,&disk).empty(),
              "标量岸距搜索失败后，保留步长和曲率找到完整出岸路径");
    }
    {
        // 横纵方向均偏载，承载点与质量分布不同，验合力和两个力矩。
        skyisle::island::detail::Bearing f;
        for(int x=-2;x<=2;++x)for(int y=-1;y<=1;++y)
            f.add(x,y,1.+.12*x,40.+4.*x-6.*y);
        check(f.solve(),"离床承载解存在");
        double sum=0,mx=0,my=0;
        for(int x=-2;x<=2;++x)for(int y=-1;y<=1;++y) {
            const double reaction=f.demand(x,y)*(1.+.12*x);
            sum+=reaction;mx+=x*reaction;my+=y*reaction;
        }
        check(std::abs(sum-f.load)<1e-9 && std::abs(mx-f.mx)<1e-9 && std::abs(my-f.my)<1e-9,
              "离床竖向合力和双轴力矩平衡");
        skyisle::island::detail::Bearing line;
        line.add(-1,0,1,10);line.add(1,0,1,20);
        check(!line.solve(),"单行支承退回逐柱受力");
    }
    auto w = pl::run(c, 42);
    const auto &i = w.islands;
    const auto &cl = w.climate;
    check(i.n() == 8000 && i.cls.empty() && i.src.empty() && i.arable_frac.empty() && i.mean_nn.empty() &&
        cl.i_catch.empty() && cl.i_arable_frac_eff.empty() && cl.i_has_river.empty() && cl.window.empty(),
        "新版不生成船程、航线、耕地、河流判定和旧集水列");
    check(w.winds.g.radius_deg == 0 && cl.storm == cl.storm_no_g, "默认没有人工永暴");
    bool ok = true;
    for (size_t q = 0; q < i.n(); ++q) {
        const auto separation = i.separation[q];
        ok &= i.nearest_km[q] > 0 && i.nearest_km[q] <= i.spacing_km[q] &&
            i.geometry[q] == (separation < 1 ? 0 : separation < 2 ? 1 : separation < 4 ? 2 : 3);
        ok &= std::abs(cl.catchment_m3_year[q] / 1000. / i.area[q] - cl.i_precip_mm[q]) < 1e-8;
    }
    check(ok, "逐群核对自然间距分档与年降水体积量纲");
    const auto original = gen_export::planet_bin(w, 42, "test", &c);
    auto prior=c;
    prior.num.erase("s03.islands.source_competition");
    const auto old=pl::stage3(prior,42,w.planet,w.winds);
    const auto close_count=[](const auto& v) {
        return std::count_if(v.nearest_km.begin(),v.nearest_km.end(),[](double d){return d<25.;});
    };
    const auto belt=[](const auto& v) {
        return std::count_if(v.lat.begin(),v.lat.end(),[](double lat){return std::abs(lat)>=29. && std::abs(lat)<44.;});
    };
    double land=0.;
    for(double area:i.area)land+=area;
    check(i.n()==old.n() && close_count(i)<close_count(old) && std::abs(belt(i)-belt(old))<80 &&
          std::abs(land-c.get("shared.scale.total_land_km2"))<.1,
          "局部竞争减少近邻拥挤并保留原岛带与陆地总量");
    for (auto key : {"shared.ships.small_days", "shared.ships.big_days", "shared.ships.bridge_days",
              "shared.day_range_km", "skeleton.d_lon_west", "skeleton.d_lon_east", "skeleton.detour_arc_boost",
              "s03.islands.expedition_pairs", "shared.scale.arable_frac_mean", "s04.climate.river_capacity_bonus"})
        c.num[key] = 77;
    c.vec["s03.islands.arable_frac_range"] = {0.8, 0.9};
    check(original == gen_export::planet_bin(pl::run(c,42),42,"test",&c), "扰动旧人文参数后新版行星包逐字节一致");
    c.vec["s03.regions"] = {1, 20, 179, 15, 1, 2, 34, -175, 2, 1};
    auto revised = pl::stage3(c,42,w.planet,w.winds);
    bool empty = true, required = false;
    for (size_t q = 0; q < revised.n(); ++q) {
        const auto v = pl::latlon_to_xyz(float(revised.lat[q]),float(revised.lon[q]));
        empty &= pl::angdist(pl::latlon_to_xyz(20,179),v) > pl::deg2rad(15);
        required |= pl::angdist(pl::latlon_to_xyz(34,-175),v) <= pl::deg2rad(2);
    }
    check(empty && required, "跨日界线球冠无群心与至少一群约束");
    c.vec["s03.regions"] = {1, 20, 179, 15, 1, 2, 20, -179, 3, 1};
    bool conflict = false;
    try { pl::stage3(c,42,w.planet,w.winds); }
    catch (const std::invalid_argument &e) {
        conflict = std::string(e.what()).find("#2") != std::string::npos && std::string(e.what()).find("#1") != std::string::npos;
    }
    check(conflict, "冲突同时指出两条约束");
    for (double latitude : {0., -90., 90.}) {
        c.vec["s03.regions"] = {2, latitude, -180, 1, 1, 1, latitude, latitude == 0 ? 180. : 53., 1, 1};
        bool immediate = false;
        try { pl::stage3(c,42,w.planet,w.winds); }
        catch (const std::invalid_argument &e) {
            immediate = std::string(e.what()).find("#1") != std::string::npos && std::string(e.what()).find("#2") != std::string::npos;
        }
        check(immediate, "经线接缝及两极的同心约束在抽样前报冲突");
    }
}
