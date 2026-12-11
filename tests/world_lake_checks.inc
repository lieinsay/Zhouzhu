#include "skyisle/island/watershed_geometry.hpp"
// 湖塘（lakes.tsv v1，复核稿 W1a）：契约读取、哪些画、湖面网格只盖从格心连通的湿区；开局那群的包每处年水账闭合
void test_world_lakes() {
    std::printf("[world_lakes]\n");
    // 5×5、100 m 一格，中间一格低 1 m；它是满溢的塘（水位 99.5），另有一处碰着河槽、一处干洼都不画
    WorldGrid g;
    g.rows = g.cols = 5;
    g.res = 100;
    g.x0 = g.z0 = 0;
    g.height.assign(25, 100.0f);
    g.height[12] = 99.0f;
    g.height[0] = 98.0f; // 西北角更低，但离塘格超过一格、中间隔着 100 m 的地：不能被淹
    g.shore.assign(25, 1000.0f);
    g.island.assign(25, 0);
    g.landcover.assign(25, 6);
    g.stream.assign(25, 0);
    const std::string head = "lakes 1\nbasis evaporation=thornthwaite_pet seepage=none season=annual_mean depth_limit=pit_keep\ncycles_cut 0\n";
    const std::string pond = "lake 0 0 full -1 0 100 99 99.5 10000 5000 10000 2500 0.5 40000 0 1000 6000 5000 42000\ncells 200 200 99\n";
    const std::string channel = "lake 1 0 full -1 1 100 99.99 100 10000 50 10000 50 3 900000 0 0 6000 5000 901000\ncells 400 400 99.99\n";
    const std::string dry = "lake 2 0 dry -1 0 100 99.9 99.9 10000 50 0 0 0.01 0 0 0 0 0 0\ncells 0 400 99.9\n";
    WorldLakes lakes;
    std::string error;
    check(parse_lakes(head + pond + channel + dry, g.res, lakes, error) && lakes.lakes.size() == 3, "湖塘契约读取：" + error);
    check(lakes.lakes[0].drawn() && !lakes.lakes[1].drawn() && !lakes.lakes[2].drawn(), "碰河槽的与干洼不画");
    WorldLakes bad;
    check(!parse_lakes(head + "lake 0 0 full -1 0 100 99 100.5 1 1 1 1 1 0 0 0 0 0 0\ncells 200 200 99\n", g.res, bad, error), "水位高过溢口拒绝");
    check(!parse_lakes("lake 0 0 full -1 0 100 99 99.5 1 1 1 1 1 0 0 0 0 0 0\ncells 200 200 99\n", g.res, bad, error), "缺版本行拒绝");
    WorldTerrain terrain(g, {}, 42);
    // 塘格及外面一圈不加细节噪声：塘心的地面就是生成器的格高
    auto calm = std::make_shared<std::vector<uint8_t>>(25, 0);
    for (int r = 1; r <= 3; r++) {
        for (int c = 1; c <= 3; c++) {
            (*calm)[size_t(r * 5 + c)] = r == 2 && c == 2 ? WorldTerrain::CALM_POND : WorldTerrain::CALM_RIM;
        }
    }
    terrain.set_calm_cells(calm);
    double calm_y = 0.0;
    check(terrain.surface(200, 200, calm_y) && std::abs(calm_y - 99.0) < 1e-6, "塘心不加细节噪声");
    WorldGrid floodplain=g;floodplain.source_landscape=true;
    const std::string nearby_river="rivers 1\nexponents .26 .4\nbasin 0 1\nthreshold .3\n"
        "stem 0 -1 -1 0 0 1\npoint 100 100 100 98 20 2 13 1 30 1 160 160 2\n"
        "point 100 300 100 98 20 2 13 1 30 1 160 160 2\n";
    check(parse_source_rivers(nearby_river,floodplain,error),"湖旁的宽洪泛滩源断面可读");
    WorldTerrain beside_river(floodplain,{},42);beside_river.set_calm_cells(calm);
    check(std::abs(beside_river.sample_raw(200,200).top-99.)<1e-6 &&
          std::abs(beside_river.sample_raw(100,200).top-98.)<1e-6,
          "同一洪泛滩内源塘底与河心各自保留真实高程");
    check(std::abs(beside_river.sample_raw(199.999,200).top-beside_river.sample_raw(200.001,200).top)<.001,
          "经过源塘格心时岸坡连续");
    WorldGrid lower_flat=g;lower_flat.source_landscape=true;
    const std::string lower_river="rivers 1\nexponents .26 .4\nbasin 0 1\nthreshold .3\n"
        "stem 0 -1 -1 0 0 1\npoint 100 100 96 94 20 2 13 1 30 1 160 160 2\n"
        "point 100 300 96 94 20 2 13 1 30 1 160 160 2\n";
    check(parse_source_rivers(lower_river,lower_flat,error),"较低的洪泛滩源断面可读");
    WorldTerrain above_flat(lower_flat,{},42);above_flat.set_calm_cells(calm);
    check(std::abs(above_flat.sample_raw(200,200).top-99.)<1e-6 && std::abs(above_flat.sample_raw(100,200).top-94.)<1e-6,
          "低处河谷的宽滩面不会挖深另一座源湖");
    WorldGrid ledge=g;
    for(int row=0;row<5;++row)for(int col=0;col<5;++col)
        if(row<2 || col<2)ledge.height[ledge.index(row,col)]=230.f;
    WorldTerrain terrace(ledge,{},42);terrace.set_calm_cells(calm);
    double low=1e9,high=-1e9;
    for(int x=200;x<=300;++x)for(int z=200;z<=300;++z) {
        const double h=terrace.base_height(x,z);
        low=std::min(low,h);high=std::max(high,h);
    }
    check(low>=99.-1e-8 && high<=100.+1e-8,"陡坡旁的一米浅洼在相邻岩点之间不会凭空多出陡坑");
    WorldGrid high_neighbour=ledge;high_neighbour.source_landscape=true;
    for(int r=0;r<5;++r)for(int c=3;c<5;++c) {
        const size_t k=high_neighbour.index(r,c);
        high_neighbour.island[k]=1;high_neighbour.height[k]=950.f;
    }
    WorldGrid low_neighbour=high_neighbour;
    for(size_t i=0;i<low_neighbour.height.size();++i)if(low_neighbour.island[i]==1)low_neighbour.height[i]=-650.f;
    WorldTerrain coast_high(high_neighbour,{},42),coast_low(low_neighbour,{},42);
    coast_high.set_calm_cells(lake_ground_mask(high_neighbour,lakes));coast_low.set_calm_cells(lake_ground_mask(low_neighbour,lakes));
    double cross_island_error=0.;
    for(int x=190;x<250;x+=3)for(int z=175;z<=225;z+=5)
        cross_island_error=std::max(cross_island_error,std::abs(coast_high.base_height(x,z)-coast_low.base_height(x,z)));
    check(cross_island_error<1e-8,"临空岛缘的塘岸只插值所属岛的岩土，邻岛的浮高不会混入塘底");
    const RiverMeshRules rules;
    const std::vector<RiverChunkKey> keys = lake_chunks(lakes, rules.chunk_m);
    check(keys.size() == 1 && keys[0].ix == 0 && keys[0].iz == 0, "要画的湖塘落在一块里");
    const LakeMesh mesh = build_lake_mesh(terrain, lakes, keys[0], rules.chunk_m);
    bool level = true, near = true;
    for (size_t k = 0; k < mesh.positions.size(); k += 3) {
        level = level && mesh.positions[k + 1] == 99.5f;
        near = near && std::abs(mesh.positions[k] - 200.0f) <= 104.0f && std::abs(mesh.positions[k + 2] - 200.0f) <= 104.0f;
    }
    check(!mesh.empty() && mesh.lakes == 1 && mesh.indices.size() % 3 == 0, "满溢的塘有水面");
    check(level && near, "水面平在水位、只在塘格一格以内（西北角的低地不连通、不淹）");
    // 湿区：中心那一步在水下，离中心 80 m 的地（插值后高过水位）不出水面
    double y = 0.0;
    check(terrain.surface(200, 200, y) && y < 99.5 && terrain.surface(280, 280, y) && y > 99.5, "塘心低于水位、塘边高于水位");
    size_t dry_vertices=0;
    for(size_t k=0;k<mesh.positions.size();k+=3) {
        double ground=0.;
        if(!terrain.surface(mesh.positions[k],mesh.positions[k+2],ground) || ground>99.5+1e-5)++dry_vertices;
    }
    check(dry_vertices==0, "普通湖塘所有岸边顶点都落在实际湿区，湿角不能铺满整个方格");
    auto film_lakes=lakes;
    film_lakes.lakes[0].level_z=99.+2.4e-7;
    const auto film=build_lake_mesh(terrain,film_lakes,keys[0],rules.chunk_m);
    check(film.empty(), "普通湖塘低于可分辨厚度时不提交重叠水面");

    // 开局那群的包
    std::ifstream in(start_dir() + "/lakes.tsv", std::ios::binary);
    if (!in) {
        std::printf("  （跳过开局那群：没有 lakes.tsv）\n");
        return;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    WorldLakes start;
    check(parse_lakes(text, 100.0, start, error), "开局那群的 lakes.tsv 能读：" + error);
    size_t drawn = 0, full = 0;
    double worst = 0.0;
    for (const WorldLake &L : start.lakes) {
        drawn += L.drawn();
        full += L.status == LAKE_FULL;
        const double in_sum = L.q_catch + L.q_up + L.q_shore + L.p_lake;
        worst = std::max(worst, std::abs(in_sum - L.e_lake - L.q_out) / std::max(1.0, in_sum));
    }
    std::printf("  开局那群 %zu 处洼地，满溢 %zu，要画 %zu，年水账最大相对残差 %.3g\n", start.lakes.size(), full, drawn, worst);
    check(start.cycles_cut == 0 && !start.lakes.empty() && drawn > 0, "开局那群有要画的塘、溢流路由无环");
    check(worst < 1e-9, "每处洼地年水账闭合");
}

static double common_lake_footprint(const WorldTerrain& terrain,const WorldLakes& lakes,const WorldLake& a,const WorldLake& b) {
    const double margin=2*lakes.cell_m;
    if(a.island!=b.island || std::max(a.min_x,b.min_x)-std::min(a.max_x,b.max_x)>=margin ||
       std::max(a.min_z,b.min_z)-std::min(a.max_z,b.max_z)>=margin)return 0.;
    const double chunk=RiverMeshRules().chunk_m;
    std::vector<skyisle::island::WaterBedFace> faces;
    for(const auto* item:{&a,&b}) {
        WorldLakes source;source.cell_m=lakes.cell_m;source.lakes.push_back(*item);
        const auto key=lake_chunks(source,chunk).front();const auto mesh=build_lake_mesh(terrain,source,key,chunk);
        for(size_t i=0;i<mesh.indices.size();i+=3) {
            skyisle::island::WaterBedFace f;f.island=item->island;f.kind=item==&a?1:2;
            double xmin=1e100,xmax=-1e100,zmin=1e100,zmax=-1e100;
            for(int j=0;j<3;++j) {
                const size_t k=size_t(mesh.indices[i+j])*3;
                const double x=key.ix*chunk+mesh.positions[k],z=key.iz*chunk+mesh.positions[k+2];
                f.v[j]={x,z,item->level_z,item->level_z};xmin=std::min(xmin,x);xmax=std::max(xmax,x);
                zmin=std::min(zmin,z);zmax=std::max(zmax,z);
            }
            if(xmax>std::max(a.min_x,b.min_x)-lakes.cell_m && xmin<std::min(a.max_x,b.max_x)+lakes.cell_m &&
               zmax>std::max(a.min_z,b.min_z)-lakes.cell_m && zmin<std::min(a.max_z,b.max_z)+lakes.cell_m)faces.push_back(f);
        }
    }
    auto area=[](const auto& mesh) {
        double sum=0.;
        for(const auto& f:mesh)if(f.kind==1) {
            const auto& v=f.v;
            sum+=.5*std::abs((v[1].x-v[0].x)*(v[2].z-v[0].z)-(v[1].z-v[0].z)*(v[2].x-v[0].x));
        }
        return sum;
    };
    skyisle::island::WatershedGeometry index;index.res=LakeMeshRules().step_m;
    for(const auto& f:faces)if(f.kind==2)index.faces.push_back(f);
    if(index.faces.empty())return 0.;
    index.index();double overlap=0.;
    for(const auto& f:faces)if(f.kind==1) {
        const auto& v=f.v;
        const auto nearby=index.query_faces(std::min({v[0].x,v[1].x,v[2].x}),std::min({v[0].z,v[1].z,v[2].z}),
                                            std::max({v[0].x,v[1].x,v[2].x}),std::max({v[0].z,v[1].z,v[2].z}));
        if(nearby.empty())continue;
        std::vector<skyisle::island::WaterBedFace> selected{f};
        for(size_t k:nearby)selected.push_back(index.faces[k]);
        overlap+=std::max(0.,area(selected)-area(skyisle::island::protect_lake_geometry(selected)));
    }
    return overlap;
}

static void check_lake_interpolation(const WorldTerrain& terrain,const WorldLakes& lakes,int node) {
    const auto& grid=terrain.get_grid();
    std::set<size_t> quads;
    for(const auto& lake:lakes.lakes)if(lake.drawn())for(size_t j=0;j<lake.cell_x.size();++j) {
        const size_t centre=grid.nearest_cell(lake.cell_x[j],lake.cell_z[j]);
        const int row=int(centre/grid.cols),col=int(centre%grid.cols);
        for(int r=std::max(0,row-1);r<=std::min(grid.rows-2,row);++r)
            for(int c=std::max(0,col-1);c<=std::min(grid.cols-2,col);++c) {
                const auto same=[&](int y,int x) {return grid.island[grid.index(y,x)]==lake.island;};
                if(same(r,c) && same(r+1,c) && same(r,c+1) && same(r+1,c+1))quads.insert(grid.index(r,c));
            }
    }
    double worst=0.;
    for(size_t cell:quads) {
        const int r=int(cell/grid.cols),c=int(cell%grid.cols);
        const std::array<double,4> corners{grid.height[cell],grid.height[cell+1],grid.height[cell+grid.cols],grid.height[cell+grid.cols+1]};
        const auto bounds=std::minmax_element(corners.begin(),corners.end());
        for(double dr:{.125,.5,.875})for(double dc:{.125,.5,.875}) {
            const double bed=terrain.base_height(grid.x0+(c+dc)*grid.res,grid.z0+(r+dr)*grid.res);
            worst=std::max({worst,bed-*bounds.second,*bounds.first-bed});
        }
    }
    std::printf("LAKE_INTERPOLATION node=%d quads=%zu samples=%zu excess_m=%.9g\n",node,quads.size(),9*quads.size(),worst);
    check(worst<1e-7,"湖岸插值保持原生测点间的高程范围 "+std::to_string(node));
}

// Explicit full-package check. Use the same terrain, source rivers, lake rim
// mask and dock earthworks that GroupWorld loads when the player arrives.
void test_shipped_lake_shores() {
    const char* generated=std::getenv("ZHOUZHU_CHECK_WATER_GROUPS");
    const auto groups=generated ? std::filesystem::path(generated) : std::filesystem::path(ZHOUZHU_SOURCE_DIR)/story_start::GROUPS_REL;
    auto read=[](const std::filesystem::path& path) {
        std::ifstream input(path,std::ios::binary|std::ios::ate);
        if(!input)return std::string{};
        const size_t size=size_t(input.tellg());std::string bytes(size,'\0');
        input.seekg(0);input.read(bytes.data(),std::streamsize(size));return bytes;
    };
    size_t checked_groups=0;
    for(const auto& entry:std::filesystem::directory_iterator(groups)) {
        if(!entry.is_directory())continue;
        const auto& dir=entry.path();const int node=std::stoi(dir.filename().string());
        if(const char* selected=std::getenv("ZHOUZHU_CHECK_WATER_NODE");selected && dir.filename().string()!=selected)continue;
        WorldGrid grid;WorldSites sites;WorldLakes lakes;std::string error;
        const auto raw=read(dir/"terrain.bin");
        const bool loaded=parse_world_grid(reinterpret_cast<const uint8_t*>(raw.data()),raw.size(),grid,error) &&
            parse_source_rivers(read(dir/"rivers.tsv"),grid,error) && parse_world_sites(read(dir/"sites.tsv"),sites,error) &&
            parse_lakes(read(dir/"lakes.tsv"),grid.res,lakes,error);
        check(loaded,"读取完整湖岸现场 "+std::to_string(node)+" "+error);
        if(!loaded)continue;
        // 精细流域在导出时以成熟床面格心替换 terrain.bin 的高程。独立读取岩土柱作基准，
        // 不用待测栅格反推期望值。未被精细网格覆盖的点仍须逐点符合湖表。
        std::map<size_t,double> projected;
        const auto basin=dir/"watershed";
        if (std::filesystem::is_regular_file(basin/"config.tsv")) {
            GenConfig config;
            if (!parse_gen_config(read(basin/"config.tsv"),config,error)) {check(false,error);continue;}
            std::set<int> islands;
            for (const auto &lake:lakes.lakes) if (lake.drawn()) islands.insert(lake.island);
            for (int island:islands) {
                const auto path=basin/("bed-"+std::to_string(island)+".bin");
                if (!std::filesystem::is_regular_file(path)) continue;
                try {
                    const auto bytes=read(path);
                    const auto bed=gen_export::read_watershed_bed(reinterpret_cast<const uint8_t*>(bytes.data()),
                        bytes.size(),node,island,config);
                    size_t compared=0,bad=0;
                    for (const auto &v:bed.terrain.nodes) {
                        const double r=grid.row_of(v.z),c=grid.col_of(v.x);
                        if (std::abs(r-std::round(r))>1.e-7 || std::abs(c-std::round(c))>1.e-7) continue;
                        const auto k=grid.nearest_cell(v.x,v.z);
                        const double height=v.rock+v.soil;
                        ++compared;
                        if (grid.island[k]!=island || grid.height[k]!=float(height)) ++bad;
                        projected.emplace(k,height);
                    }
                    check(compared && !bad,"原生格心逐点还原精细岩土柱 "+std::to_string(node)+"/"+std::to_string(island));
                } catch (const std::exception &e) {check(false,path.string()+" "+e.what());}
            }
        }
        WorldTerrain terrain(grid,sites.terrain_islands(),uint64_t(node));
        terrain.set_calm_cells(lake_ground_mask(grid,lakes));lay_world_works(terrain,sites);
        check_lake_interpolation(terrain,lakes,node);
        const double chunk=RiverMeshRules().chunk_m;
        size_t vertices=0,tris=0,drawn=0,on_dry_land=0,candidates=0,wet_seeds=0;
        double deepest_unresolved_source=0.,greatest_floodplain_fill=0.,greatest_floodplain_cut=0.;
        size_t raised_source_beds=0,lowered_source_beds=0,legacy_differences=0;
        const WorldLake* unresolved=nullptr;
        for(const auto& lake:lakes.lakes) {
            if(!lake.drawn())continue;
            ++candidates;
            const double support=grid.res;
            const double tolerance=2.*std::numeric_limits<float>::epsilon()*std::max({1.,std::abs(lake.level_z),
                std::abs(lake.min_x-support),std::abs(lake.max_x+support),std::abs(lake.min_z-support),std::abs(lake.max_z+support)});
            bool resolved=false;
            for(size_t j=0;j<lake.cell_x.size();++j) {
                double bed=0.;const double x=lake.cell_x[j],z=lake.cell_z[j];
                const auto cell=grid.nearest_cell(x,z);
                if(grid.island[cell]!=lake.island)continue;
                const auto before_works=terrain.sample_raw(x,z);
                const auto fine=projected.find(cell);
                const double source=fine==projected.end() ? lake.cell_h[j] : fine->second;
                if(before_works.land && before_works.bed==0.f && std::abs(before_works.top-lake.cell_h[j])>tolerance)
                    ++legacy_differences;
                if(before_works.land && before_works.bed==0.f && before_works.top-source>tolerance) {
                    greatest_floodplain_fill=std::max(greatest_floodplain_fill,before_works.top-source);
                    ++raised_source_beds;
                }
                if(before_works.land && before_works.bed==0.f && source-before_works.top>tolerance) {
                    greatest_floodplain_cut=std::max(greatest_floodplain_cut,source-before_works.top);
                    ++lowered_source_beds;
                }
                if(terrain.surface(x,z,bed) && lake.level_z-bed>tolerance)resolved=true;
            }
            if(resolved)++wet_seeds;
            else if(lake.level_z-lake.bottom_z>deepest_unresolved_source) {
                deepest_unresolved_source=lake.level_z-lake.bottom_z;unresolved=&lake;
            }
        }
        double maximum_overshoot=0.,overlap=0.;
        for(const auto& key:lake_chunks(lakes,chunk)) {
            const auto mesh=build_lake_mesh(terrain,lakes,key,chunk);
            drawn+=size_t(mesh.lakes);tris+=mesh.indices.size()/3;
            for(size_t k=0;k<mesh.positions.size();k+=3) {
                const double x=key.ix*chunk+mesh.positions[k],z=key.iz*chunk+mesh.positions[k+2],level=mesh.positions[k+1];
                const double tol=2.*std::numeric_limits<float>::epsilon()*std::max({1.,std::abs(x),std::abs(z),std::abs(level)});
                double bed=0.;const bool land=terrain.surface(x,z,bed);
                if(!land || !std::isfinite(bed) || bed>level+tol) {
                    if(on_dry_land<5)std::printf("LAKE_VERTEX node=%d x=%.12g z=%.12g level=%.12g bed=%.12g land=%d\n",node,x,z,level,bed,int(land));
                    ++on_dry_land;
                }
                if(land)maximum_overshoot=std::max(maximum_overshoot,bed-level);
                ++vertices;
            }
        }
        for(size_t i=0;i<lakes.lakes.size();++i)if(lakes.lakes[i].drawn())
            for(size_t j=i+1;j<lakes.lakes.size();++j)if(lakes.lakes[j].drawn())
                overlap+=common_lake_footprint(terrain,lakes,lakes.lakes[i],lakes.lakes[j]);
        std::printf("LAKE_SHORES node=%d basins=%zu drawn=%zu vertices=%zu triangles=%zu dry_vertices=%zu max_roundoff_m=%.8g overlap_m2=%.8g\n",
                    node,lakes.lakes.size(),drawn,vertices,tris,on_dry_land,maximum_overshoot,overlap);
        std::printf("LAKE_SEEDS node=%d source_wet=%zu resolvable=%zu drawn=%zu deepest_unresolved_source_m=%.8g\n",
                    node,candidates,wet_seeds,drawn,deepest_unresolved_source);
        std::printf("LAKE_BED node=%d raised_source_centres=%zu max_fill_m=%.8g lowered_source_centres=%zu max_cut_m=%.8g\n",
                    node,raised_source_beds,greatest_floodplain_fill,lowered_source_beds,greatest_floodplain_cut);
        std::printf("LAKE_SOURCE node=%d projected_centres=%zu legacy_differences=%zu\n",
                    node,projected.size(),legacy_differences);
        if(unresolved) {
            const size_t k=size_t(std::min_element(unresolved->cell_h.begin(),unresolved->cell_h.end())-unresolved->cell_h.begin());
            const double x=unresolved->cell_x[k],z=unresolved->cell_z[k];
            const auto natural=terrain.sample_raw(x,z);double actual=0.;const bool land=terrain.surface(x,z,actual);
            std::printf("LAKE_FLOOR node=%d lake=%d x=%.8g z=%.8g source=%.10g natural=%.10g built=%.10g level=%.10g land=%d\n",
                        node,unresolved->id,x,z,unresolved->cell_h[k],natural.top,actual,unresolved->level_z,int(land));
        }
        std::fflush(stdout);
        check(on_dry_land==0 && (!drawn || vertices>0),"正式岛群湖岸顶点与实际地面相符 "+std::to_string(node));
        check(overlap<1e-5,"不同湖塘网格的湿面没有重叠 "+std::to_string(node));
        check(drawn==wet_seeds,"所有能在实际湖底上分辨的有水塘位都已绘制 "+std::to_string(node));
        check(raised_source_beds==0 && !lowered_source_beds,"源河床以外的洪泛滩保留实测湖底 "+std::to_string(node));
        ++checked_groups;
    }
    check(checked_groups>0,"已在实际岛群包上验证湖岸");
}
