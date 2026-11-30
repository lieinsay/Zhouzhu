#include "terrain/watershed_view.h"
#include <sstream>
void test_watershed_view() {
    std::printf("watershed_view\n");
    {
        skyisle::island::WaterBedFace cross;
        cross.v={{{0,0,0,2},{3,0,3,2},{0,3,0,2}}};
        cross.retained_spill=1;
        cross.channel_flow=true;
        std::vector<skyisle::island::WaterBedFace> water;
        append_watershed_map_water(cross,water);
        bool lake=false, river=false, accurate=true;
        for(const auto& part:water) {
            lake|=part.kind==2; river|=part.kind==1;
            for(const auto& v:part.v)
                accurate &= v.x<2 && (part.kind==2 ? v.x<=1 : v.x>=1);
        }
        check(lake && river && accurate,"地图在真实溢口分湖与河，水色止于同一张三角面的湿岸");
        cross.retained_spill=-INFINITY; cross.channel_flow=false; cross.kind=3;
        water.clear(); append_watershed_map_water(cross,water);
        check(water.empty(),"无已调查河道的坡面薄水不在地图上标河");
        cross.channel_flow=true;
        append_watershed_map_water(cross,water);
        check(water.empty() && skyisle::island::surface_water_class(cross,0)==skyisle::island::SurfaceWaterClass::Runoff,
              "穿过已调查河路的坡面薄水仍可查询径流，地图保留其下的地面");
        cross.channel_flow=false;
        cross.kind=1;
        append_watershed_map_water(cross,water);
        check(!water.empty() && !water.front().channel_flow,"缺少河路依据的实测开阔水面保留独立类别");
    }
    WorldGrid g;g.rows=g.cols=129;g.res=2;g.x0=g.z0=0;const size_t N=129*129;
    g.height.assign(N,20);g.shore.assign(N,1000);g.island.assign(N,0);g.landcover.assign(N,6);g.stream.assign(N,0);g.source_landscape=true;
    const double values[2][14]={{0,1,20,20,20,20.5,20,24,10,20.5,40,20,20,20.5},
                              {0,1,20,24,10,20.5,40,24,10,20.5,40,20,20,20.5}};
    std::string bytes="ZWS1";const uint32_t count=2;bytes.append(reinterpret_cast<const char*>(&count),4);
    bytes.append(reinterpret_cast<const char*>(values),sizeof(values));
    std::shared_ptr<const skyisle::island::WatershedGeometry> source;std::string error;
    check(parse_watershed_view(reinterpret_cast<const uint8_t*>(bytes.data()),bytes.size(),g,source,error),"接受有限原生床面/水位包");
    std::string moving_bytes="ZWS2";
    moving_bytes.append(reinterpret_cast<const char*>(&count),sizeof(count));
    const double measured[3]={.35,-.12,1.};
    for(const auto& row:values) {
        moving_bytes.append(reinterpret_cast<const char*>(row),sizeof(row));
        moving_bytes.append(reinterpret_cast<const char*>(measured),sizeof(measured));
    }
    std::shared_ptr<const skyisle::island::WatershedGeometry> moving;
    check(parse_watershed_view(reinterpret_cast<const uint8_t*>(moving_bytes.data()),moving_bytes.size(),g,moving,error),"读取有符号流速和观测标志");
    if(moving) {
        const skyisle::island::WaterBedFace* picked=nullptr;
        const double level=moving->stage(30,22,0,nullptr,&picked);
        check(level==20.5 && picked && picked->current_known && picked->flow_z==-.12,"脚下水面和流向取同一个源面");
        const auto current_mesh=watershed_river_mesh(*moving,watershed_chunks(*moving,512).front(),512);
        check(!current_mesh.empty() && current_mesh.custom2[0]==.35f && current_mesh.custom2[1]==-.12f && current_mesh.custom2[2]==1.f,"裁切后的湿区网格保留源流向与流速");
    }
    moving_bytes.resize(moving_bytes.size()-sizeof(double));
    check(!parse_watershed_view(reinterpret_cast<const uint8_t*>(moving_bytes.data()),moving_bytes.size(),g,moving,error),"截断的流速快照解析失败");
    WorldIsland island;island.rim_m=20;island.max_shore_m=1000;
    const uint32_t terrain_nodes=4;
    const uint32_t corners[6]={0,1,2,1,3,2};
    const float substrate[5]={0.f,0.37139067f,0.92847669f,.20f,.30f};
    auto grounded_pack=[&](bool wet) {
        std::string pack="ZWS3";pack.append(reinterpret_cast<const char*>(&count),4);
        pack.append(reinterpret_cast<const char*>(&terrain_nodes),4);
        for(const auto& row:values) {
            double copy[14];std::copy_n(row,14,copy);
            if(!wet)for(int j=0;j<3;++j)copy[5+j*4]=copy[4+j*4];
            pack.append(reinterpret_cast<const char*>(copy),sizeof(copy));
            pack.append(reinterpret_cast<const char*>(measured),sizeof(measured));
        }
        pack.append(reinterpret_cast<const char*>(corners),sizeof(corners));
        for(uint32_t j=0;j<terrain_nodes;++j)pack.append(reinterpret_cast<const char*>(substrate),sizeof(substrate));
        return pack;
    };
    TileMesh dry_ground;
    for(bool wet:{false,true}) {
        auto pack=grounded_pack(wet);
        std::shared_ptr<const skyisle::island::WatershedGeometry> field;
        check(parse_watershed_view(reinterpret_cast<const uint8_t*>(pack.data()),pack.size(),g,field,error),"读取源岩土和共享法线的快照");
        if(field) {
            WorldTerrain land(g,{island},42);land.set_watershed(field);
            const auto spot=land.sample_raw(30,22);
            check(std::abs(spot.top-15)<1e-8 && spot.stream==wet && std::abs(spot.source_surface[3]-.2)<1e-6 &&
                  std::abs(spot.source_surface[4]-.3)<1e-6 && std::abs(spot.source_surface[2]-.92847669)<1e-6,
                  "晴雨水位共同使用原生岩土份额、地面法线和高程");
            const TileLayout tiles(g);auto visible_bed=build_tile_mesh(land,tiles,tiles.leaf_at(30,22));
            if(!wet)dry_ground=std::move(visible_bed);
            else check(!dry_ground.empty() && dry_ground.colors==visible_bed.colors && dry_ground.surface==visible_bed.surface &&
                       dry_ground.normals==visible_bed.normals && dry_ground.collision==visible_bed.collision,
                       "只涨水时真实地块材质、光照法线和碰撞保持同一份床面");
        }
        const uint32_t bad=terrain_nodes;
        std::memcpy(pack.data()+12+count*17*sizeof(double),&bad,sizeof(bad));
        check(!parse_watershed_view(reinterpret_cast<const uint8_t*>(pack.data()),pack.size(),g,field,error),"拒绝越界的源地表顶点");
    }
    {
        std::string pack=grounded_pack(true);
        pack[3]='4';
        const double exposure_scale=1.;
        pack.insert(12,reinterpret_cast<const char*>(&exposure_scale),sizeof(exposure_scale));
        const size_t vertex_start=pack.size()-terrain_nodes*sizeof(substrate);
        for(size_t i=0;i<terrain_nodes;++i) {
            const float thickness=(i>=2)?8.f:0.f;
            const float column[]={0,1,0,thickness,thickness*.25f};
            std::memcpy(pack.data()+vertex_start+i*sizeof(column),column,sizeof(column));
        }
        std::shared_ptr<const skyisle::island::WatershedGeometry> cover;
        check(parse_watershed_view(reinterpret_cast<const uint8_t*>(pack.data()),pack.size(),g,cover,error),
              "读取实际土层与河流来沙厚度");
        if(cover) {
            std::array<float,5> detail{};
            cover->ground(30,22,0,&detail);
            check(std::abs(detail[3]-std::exp(-4.))<1e-6 && std::abs(detail[4]-.25*(1.-std::exp(-4.)))<1e-6,
                  "先插值土层厚度再算露岩率，裸岩端点不会染亮厚土");
        }
        float impossible=9.f;
        std::memcpy(pack.data()+vertex_start+4*sizeof(float),&impossible,sizeof(impossible));
        check(!parse_watershed_view(reinterpret_cast<const uint8_t*>(pack.data()),pack.size(),g,cover,error),
              "拒绝河流来沙厚过本地土层");
    }
    WorldTerrain terrain(g,{island},42);terrain.set_watershed(source);
    check(std::fabs(terrain.sample_raw(30,22).top-15)<1e-10,"生产地形查询直接读取源三角面");
    check(std::fabs(source->stage(30,22,0)-20.5)<1e-10,"生产查询不按旧日指数重算水位");
    WorldTerrain scoped(g, {island}, 42);
    scoped.set_watershed(source, 0);
    check(scoped.uses_group_rivers() && scoped.has_watershed_at(0) && !scoped.has_watershed_at(1), "局部水域只替换指定岛，邻岛保留源河网");
    WorldGround playable(scoped, 0, 0);
    check(playable.water_at(30,22)!=WaterKind::NONE && std::abs(playable.water_depth(30,22)-5.5)<1e-8 && playable.water_at(80,80)==WaterKind::NONE, "涉水查询和可见床面水位一致");
    auto spatial=*source;auto far=source->faces.front();for(auto&v:far.v){v.x+=200;v.z+=200;}spatial.faces.push_back(far);spatial.index();
    const auto nearby=spatial.query_faces(20,20,40,24);
    check(nearby.size()==2 && nearby[0]==0 && nearby[1]==1,"地形与水面按原顺序查询局部源面并排除远处面");
    const auto keys=watershed_chunks(*source,512);const auto water=watershed_river_mesh(*source,keys[0],512);
    check(!water.empty() && water.positions.size()/3==water.custom0.size()/4,"生产水面有对应源深度属性");
    const auto joined=watershed_river_mesh(*source,keys[0],512,water);
    check(joined.indices.size()==2*water.indices.size() && joined.indices[water.indices.size()]==int(water.positions.size()/3) && joined.custom1[3]==1.0f, "共享分块保留已有水面并标识实测水位顶点");
    bool levels=true;for(size_t k=1;k<water.positions.size();k+=3)levels&=std::fabs(water.positions[k]-20.5)<1e-6;
    check(levels,"生产水面顶点等于接受水位");
    auto sheet=*source;
    for (auto& f:sheet.faces) {
        f.kind=3;
        for (auto& p:f.v) p.stage=p.bed+.003;
    }
    sheet.index();
    int kind=0;
    check(std::fabs(sheet.stage(30,22,0,&kind)-15.003)<1e-9 && kind==3,"沿坡三毫米存水查询保留真实坡面类别");
    scoped.set_watershed(std::make_shared<skyisle::island::WatershedGeometry>(sheet),0);
    check(scoped.sample_raw(30,22).bed==0 && std::fabs(playable.water_depth(30,22)-.003)<1e-9,"雨水薄膜保留原有土石材质与实际水量");
    const auto film=watershed_river_mesh(sheet,keys[0],512);
    bool follows_bed=!film.empty();
    for(size_t k=0;k<film.positions.size()/3;++k) {
        follows_bed &= film.custom1[4*k+3]==2.f && std::fabs(film.custom0[4*k+1]-.003)<1e-7 && film.normals[3*k+1]<.99f;
    }
    check(follows_bed,"有坡度的三毫米漫流水面使用实际法线、厚度与独立光学标识");
    auto dew=sheet;
    for(auto& f:dew.faces)for(auto& v:f.v) {
        v.bed+=1120.;v.stage=v.bed+2.4e-7;
    }
    dew.index();
    check(dew.stage(30,22,0)>dew.ground(30,22,0) &&
          watershed_river_mesh(dew,keys[0],512).empty(),
          "千分之一毫米以内的水保留查询，贴地时不提交第二层三角面");
    std::map<std::pair<float,float>,std::array<float,4>> optical_basis;bool continuous_basis=true;
    for(size_t k=0;k<water.positions.size()/3;++k){const auto uv=std::make_pair(water.uvs[k*2],water.uvs[k*2+1]);std::array<float,4>t{};for(int j=0;j<4;++j)t[j]=water.tangents[k*4+j];const auto inserted=optical_basis.emplace(uv,t);if(!inserted.second)continuous_basis&=inserted.first->second==t;}
    check(continuous_basis,"共享源水面顶点的世界光学基准不随三角面旋转");
    const TileLayout layout(g);const auto mesh=build_tile_mesh(terrain,layout,layout.leaf_at(30,22));
    bool bed_vertex=false;for(size_t k=0;k+2<mesh.positions.size();k+=3) {
        const double x=mesh.positions[k]+mesh.origin_x,z=mesh.positions[k+2]+mesh.origin_z;
        if(x>=20-1e-4 && x<=40+1e-4 && std::fabs(z-24)<1e-4 && std::fabs(mesh.positions[k+1]-10)<1e-4)bed_vertex=true;
    }
    check(bed_vertex,"生产地面与碰撞切分保留原生窄槽最低点");
    auto duplicate=std::make_shared<skyisle::island::WatershedGeometry>(*source);
    for(int repeat=0;repeat<8;++repeat)duplicate->faces.insert(duplicate->faces.end(),source->faces.begin(),source->faces.end());
    duplicate->index();terrain.set_watershed(duplicate);
    const auto repeated_mesh=build_tile_mesh(terrain,layout,layout.leaf_at(30,22));
    check(repeated_mesh.positions.size()<mesh.positions.size()*2,"重合源边不指数复制退化地面多边形");
    auto invalid=bytes;double nan=std::numeric_limits<double>::quiet_NaN();std::memcpy(invalid.data()+8+2*sizeof(double),&nan,sizeof(double));
    std::shared_ptr<const skyisle::island::WatershedGeometry> rejected;
    check(!parse_watershed_view(reinterpret_cast<const uint8_t*>(invalid.data()),invalid.size(),g,rejected,error),"损坏流域数据拒绝加载");
}

// Explicit real-package performance/finite-value check, never part of the
// default suite. The package is isolated under build and made by the exporter.
void test_watershed_tiles() {
    const auto root=std::filesystem::path(ZHOUZHU_SOURCE_DIR)/"build/watershed-20261104/packages/4398/normal";
    auto read=[&](const char*name) {std::ifstream input(root/name,std::ios::binary);return std::string(std::istreambuf_iterator<char>(input),{});};
    const auto terrain_bytes=read("terrain.bin"),source_bytes=read("watershed.bin");WorldGrid grid;std::string error;
    check(parse_world_grid(reinterpret_cast<const uint8_t*>(terrain_bytes.data()),terrain_bytes.size(),grid,error),"实际4398源栅格加载");
    std::shared_ptr<const skyisle::island::WatershedGeometry> source;
    check(parse_watershed_view(reinterpret_cast<const uint8_t*>(source_bytes.data()),source_bytes.size(),grid,source,error),"实际4398源水域面加载");
    if(!source)return;
    std::vector<WorldIsland> islands;std::istringstream sites(read("sites.tsv"));std::string kind;
    while(sites>>kind) {WorldIsland island;sites>>island.id>>island.rim_m>>island.cliff_m>>island.keel_m>>island.max_shore_m;islands.push_back(island);}
    WorldTerrain terrain(grid,islands,42);terrain.set_watershed(source);TileLayout layout(grid);std::istringstream focus(read("focus.tsv"));double x,y,z;
    while(focus>>x>>y>>z) {
        const auto all=layout.select(x,z);size_t vertices=0;double max_seconds=0;bool finite=true;
        for(const auto&key:all) {
            const auto before=std::chrono::steady_clock::now();const auto mesh=build_tile_mesh(terrain,layout,key);
            const double seconds=std::chrono::duration<double>(std::chrono::steady_clock::now()-before).count();max_seconds=std::max(max_seconds,seconds);vertices+=mesh.positions.size()/3;
            for(float v:mesh.positions)finite&=std::isfinite(v);
            if(seconds>1)std::printf("watershed tile %d/%d/%d %.3fs %zu vertices\n",key.level,key.ix,key.iz,seconds,mesh.positions.size()/3);
        }
        std::printf("watershed actual tiles=%zu vertices=%zu slowest=%.3fs\n",all.size(),vertices,max_seconds);
        check(finite && vertices>0,"实际样板全部目标地块均为有限值");
    }
}
