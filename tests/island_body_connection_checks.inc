std::string island_body_review_folder() {
    const std::string root=std::string(ZHOUZHU_SOURCE_DIR)+"/build/island-body-6068";
    const std::string suffix="/game/groups/6068/";
    if (std::filesystem::exists(root+"-phase6"+suffix+"watershed/island-1.zib")) return root+"-phase6"+suffix;
    if (std::filesystem::exists(root+"-phase5"+suffix+"watershed/island-1.zib")) return root+"-phase5"+suffix;
    if (std::filesystem::exists(root+"-phase4"+suffix+"watershed/island-1.zib")) return root+"-phase4"+suffix;
    if (std::filesystem::exists(root+"-phase2"+suffix+"watershed/island-1.zib")) return root+"-phase2"+suffix;
    return root+"-phase1"+suffix;
}

// 单独运行的河湖连通验收。沿源深泓与通往湖心的实测路径检查游戏三角面，
// 水面点查不能证明这些位置实际绘出了水面。
void test_island_body_connections() {
    namespace ib=skyisle::island;
    const std::string folder=island_body_review_folder();
    const auto zib=read_bytes(folder+"watershed/island-1.zib");
    std::shared_ptr<const ib::IslandBody3D> body;
    std::string error;
    GenConfig config;
    WorldGrid grid;
    const auto bytes=read_bytes(folder+"terrain.bin");
    if (zib.empty() || !parse_island_body_zib1(reinterpret_cast<const uint8_t *>(zib.data()),zib.size(),6068,1,body,error) ||
            !parse_gen_config(read_bytes(folder+"watershed/config.tsv"),config,error) ||
            !parse_world_grid(reinterpret_cast<const uint8_t *>(bytes.data()),bytes.size(),grid,error)) {
        check(false,"请先制备 6068 河湖样板 "+error);
        return;
    }
    const auto weather_bytes=read_bytes(folder+"watershed/weather.bin");
    const auto weather=gen_export::read_watershed_weather(reinterpret_cast<const uint8_t *>(weather_bytes.data()),
        weather_bytes.size(),6068,config);
    WorldTerrain terrain(grid,{{0},{1}},42);
    struct Probe {double x,z;size_t reach;};
    using Key=std::pair<int,int>;
    std::map<Key,std::vector<Probe>> blocks;
    const auto record=[&](double x,double z,size_t reach) {
        blocks[{int(std::floor(x/512.)),int(std::floor(z/512.))}].push_back({x,z,reach});
    };
    int inlets=0,outlets=0,stems=0;
    for (size_t r=0;r<body->reaches.size();++r) {
        const auto &reach=body->reaches[r];
        const double end=reach.stations.back().s_m;
        if (!reach.is_main_stem && reach.from_lake<0 && reach.into_lake<0) continue;
        stems+=reach.is_main_stem;
        const int count=std::max(1,int(std::ceil(end/.5)));
        for (int j=0;j<=count;++j) {
            const double s=end*j/count;
            if (!reach.is_main_stem && !(reach.into_lake>=0 && s>=end-150.) &&
                    !(reach.from_lake>=0 && s<=body->lakes[reach.from_lake].outlet_crest_s_m+150.)) continue;
            const auto p=ib::sample_river_axis(reach,s);
            record(p.x,p.z,r);
        }
        for (bool inlet:{false,true}) {
            const int lake=inlet ? reach.into_lake : reach.from_lake;
            if (lake<0) continue;
            if (inlet) ++inlets; else ++outlets;
            const auto p=ib::sample_river_axis(reach,inlet ? end : 0.);
            const auto path=ib::lake_profile_path(*body,lake,p.x,p.z);
            check(!path.empty(),"河湖口有通往湖心的路径");
            for (size_t i=1;i<path.size();++i) {
                const auto &a=path[i-1],&b=path[i];
                const int steps=std::max(1,int(std::ceil(std::hypot(a[0]-b[0],a[1]-b[1])/.5)));
                for (int j=1;j<=steps;++j)
                    record(a[0]+(b[0]-a[0])*j/steps,a[1]+(b[1]-a[1])*j/steps,r);
            }
        }
    }
    std::printf("  入湖 %d、出湖 %d、全程主河 %d，%zu 块\n",inlets,outlets,stems,blocks.size());
    check(inlets==24 && outlets==25 && stems>0,"覆盖原 6068 样板全部河湖口和主河");
    enable_island_body_mesh_workers();
    start_island_body_mesh_workers();
    for (int day:{72,85,86,87,94,177}) {
        auto snapshot=solve_island_body_snapshot(body,weather,day+.3125);
        terrain.set_island_body(1,snapshot);
        const auto sources=terrain.island_body_sources();
        size_t tested=0,dry=0,missing=0,overlap=0,paired=0,still=0,spikes=0,transition=0;
        double longest=0.,worst=0.;
        // 只比较两侧分块都在本次路径内的共享边，包含高程、流速、混合、深度和梯度。
        std::set<std::array<float,19>> boundary;
        for (const auto &[key,probes]:blocks) {
            const auto [col,row]=key;
            const auto mesh=build_island_body_water_mesh(terrain,*sources,{col,row},{});
            const auto bin=[](double v){return std::clamp(int(v/16.),0,31);};
            std::vector<std::vector<size_t>> tiles(32*32);
            for (size_t j=0;j<mesh.indices.size();j+=3) {
                const auto &a=mesh.vertices[mesh.indices[j]],&b=mesh.vertices[mesh.indices[j+1]],&c=mesh.vertices[mesh.indices[j+2]];
                const int x1=bin(std::max({a.x,b.x,c.x})),z1=bin(std::max({a.z,b.z,c.z}));
                for (int z=bin(std::min({a.z,b.z,c.z}));z<=z1;++z)
                    for (int x=bin(std::min({a.x,b.x,c.x}));x<=x1;++x) tiles[z*32+x].push_back(j);
                for (int i=0;i<3;++i) {
                    auto u=mesh.vertices[mesh.indices[j+i]],v=mesh.vertices[mesh.indices[j+(i+1)%3]];
                    longest=std::max(longest,std::hypot(double(u.x)-v.x,double(u.z)-v.z));
                    if (u.depth<=0.f && v.depth<=0.f) continue;
                    const bool vertical=u.x==v.x && (u.x==0 || u.x==512);
                    if (!vertical && !(u.z==v.z && (u.z==0 || u.z==512))) continue;
                    const int sign=(vertical ? u.x : u.z)==0 ? -1 : 1;
                    if (!blocks.count({col+(vertical ? sign : 0),row+(vertical ? 0 : sign)})) continue;
                    if ((vertical ? u.z : u.x)>(vertical ? v.z : v.x)) std::swap(u,v);
                    const std::array<float,19> edge{float(vertical),float(col+(vertical && sign>0)),float(row+(!vertical && sign>0)),
                        vertical ? u.z : u.x,u.y,u.vx,u.vz,u.lake_blend,u.depth,u.gx,u.gz,
                        vertical ? v.z : v.x,v.y,v.vx,v.vz,v.lake_blend,v.depth,v.gx,v.gz};
                    if (boundary.erase(edge)) ++paired;
                    else boundary.insert(edge);
                }
            }
            for (const auto &p:probes) {
                ++tested;
                const auto sf=body->sample_hydraulic_surface(p.x,p.z);
                const auto water=island_body_water_at(*snapshot,p.x,p.z,sf,sf.ground_y);
                if (water.depth>0. && sf.reach_id>=0) {
                    const auto &r=body->reaches[sf.reach_id];
                    const bool approach=r.from_lake>=0 && sf.reach_s_m<=body->lakes[r.from_lake].outlet_crest_s_m;
                    if (water.lake>=0 || approach) {
                        const auto v=island_body_current(*snapshot,sf,water);
                        ++still;
                        spikes+=water.throat_river_w!=0. || v.vx!=0. || v.vz!=0.;
                    } else if (water.throat_river_w>0. && water.throat_river_w<1.) ++transition;
                }
                const double x=p.x-512.*col,z=p.z-512.*row;
                int hits=0;
                double level=0.;
                for (size_t j:tiles[bin(z)*32+bin(x)]) {
                    const auto &a=mesh.vertices[mesh.indices[j]],&b=mesh.vertices[mesh.indices[j+1]],&c=mesh.vertices[mesh.indices[j+2]];
                    const auto side=[&](const auto &u,const auto &v) {
                        return (double(v.x)-u.x)*(z-u.z)-(double(v.z)-u.z)*(x-u.x);
                    };
                    const auto owns=[](double d,const auto &u,const auto &v) {
                        return d>0. || (d==0. && (u.z<v.z || (u.z==v.z && u.x<v.x)));
                    };
                    const double u=side(b,c),v=side(c,a),w=side(a,b);
                    if (owns(u,b,c) && owns(v,c,a) && owns(w,a,b)) {
                        ++hits;
                        level=(a.y*u+b.y*v+c.y*w)/(u+v+w);
                    }
                }
                dry+=water.depth<=0.;
                missing+=hits==0;
                overlap+=hits>1;
                if (hits==1) worst=std::max(worst,std::abs(level-water.stage));
                if ((hits!=1 || water.depth<=0.) && missing+overlap+dry<=5)
                    std::printf("  第 %d 天 河 %zu (%.6f, %.6f) 源深 %.5f m，网格 %d 层\n",day,p.reach,p.x,p.z,water.depth,hits);
            }
        }
        std::printf("  第 %d 天 %zu 点，源干 %zu、缺 %zu、重叠 %zu，跨块共边 %zu、不匹配 %zu，最长边 %.4f m，最大水位差 %.5f m\n",
            day,tested,dry,missing,overlap,paired,boundary.size(),longest,worst);
        std::printf("  静水 %zu 点，错误流速 %zu，过槛渐变 %zu 点\n",still,spikes,transition);
        check(still && !spikes && transition,"游戏测线槛前静水无流速，槛后有连续过渡");
        check(tested>0 && dry==0 && !missing && !overlap,"主河、河湖口和湖心路径逐点单层连续覆盖");
        check(paired && boundary.empty() && longest<=8.,"跨块共享边和属性一致，无长水片");
    }
    stop_island_body_mesh_workers();
}
