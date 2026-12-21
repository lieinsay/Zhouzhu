namespace macro_mesh_checks {
using namespace macro_geo_checks;
using Time=std::chrono::steady_clock;
double ms(Time::time_point start) { return std::chrono::duration<double,std::milli>(Time::now()-start).count(); }

struct Hit {
    double y=-1.e10;
    std::array<int,3> rgb{};
    int count=0;
};

Hit ray(const TileMesh &m,Point p,bool collision) {
    Hit hit;
    const double x=p.x-m.origin_x,z=p.z-m.origin_z;
    const auto &v=collision?m.collision:m.positions;
    for (size_t k=0;k<(collision?v.size()/3:m.indices.size());k+=3) {
        auto id=[&](int j){return collision?k+j:size_t(m.indices[k+j]);};
        const auto *a=&v[3*id(0)], *b=&v[3*id(1)], *c=&v[3*id(2)];
        const double bx=b[0]-a[0],bz=b[2]-a[2],cx=c[0]-a[0],cz=c[2]-a[2];
        const double det=bx*cz-cx*bz;
        if (std::abs(det)<1.e-10) continue;
        const double u=((x-a[0])*cz-(z-a[2])*cx)/det,w=((z-a[2])*bx-(x-a[0])*bz)/det;
        if (u<0 || w<0 || u+w>1) continue;
        ++hit.count;
        const double y=a[1]+u*(b[1]-a[1])+w*(c[1]-a[1]);
        if (hit.y>=y) continue;
        hit.y=y;
        if (!collision) for (int j=0;j<3;++j) {
            hit.rgb[j]=int(std::round(255*m.colors[id(0)*4+j]));
            check(m.season[id(0)*4+j]==0 && !m.season[id(0)*4+3],"切面没有残留季相");
        }
    }
    return hit;
}

void across_window() {
    // 天窗横跨 512 m 共边，一半归精细窗，一半归相邻宏观分区。独立核算被移除库存。
    using namespace macro_geo_checks;
    auto b=flat_body();
    auto terrain=[&](std::shared_ptr<const Edits> edits) {
        return swe::MacroTerrain{std::make_shared<const Bed>(b,7,edits),{},
            [](double x,double z,const DynamicBedSample &) {
                return x>=480 && x<544 && z>=224 && z<256 ? 1. : 0.;
            }};
    };
    JobPool pool;
    pool.start(4);
    constexpr size_t budget=128ull<<20;
    swe::TiledMacroWater old(terrain({}),pool,budget,0.);
    old.load({1,0});
    old.activate(0.,0.);
    const auto prior=old.snapshot();
    // 宏观侧水深由水位减去连续床高得到。用已接收的每格读数积分，保留该减法的舍入。
    double measured=0;
    for (int z=233;z<248;z+=2) for (int x=505;x<520;x+=2)
        measured+=4.*old.read(x,z).value().depth_m;
    auto hole=std::make_shared<const Edits>(Edits{}.punch(*b,{504,232,520,248}));
    const auto cut=terrain(hole);
    const std::set<Key> keys{{0,0},{1,0}};
    auto water=old.with_bed(cut,keys);
    const auto &audit=water->audit();
    std::printf("  A2 transfer initial=%.17g current=%.17g removed=%.17g residual=%.17g macro_h=%.17g fine_h=%.17g kept=%.17g\n",
        old.audit().current_m3,audit.current_m3,audit.terrain_removed_m3,audit.residual_m3(),prior.read(513,241).value().depth_m,
        old.read(511,241).value().depth_m,water->read(501,241).value().depth_m);
    check(audit.terrain_removed_m3==0. && std::abs(water->flight().vertical_volume()-measured)<1.e-12*measured && std::abs(measured-256.)<1.e-10 &&
        std::abs(audit.current_m3+measured-old.audit().current_m3)<1.e-10 &&
        audit.residual_m3()==0 && prior.read(513,241).value().depth_m==old.read(513,241).value().depth_m &&
        old.read(511,241).value().depth_m==1. &&
        !water->read(511,241) && !water->read(513,241) && water->read(501,241)->depth_m==1.,
        "天窗跨粗细共边，两侧各扣 128 m³，旧帧与剩余水柱不变");
    water->step(.1);
    const swe::WaterIdentity id{b->seed,b->node_id,b->island_id,cut.bed->terrain_version(),1,0.};
    const auto saved=swe::encode_water_state(water->snapshot().export_state(id,false));
    swe::TiledMacroWater copy(cut,pool,budget,0.);
    copy.import_state(swe::decode_water_state(saved,id),id,true);
    std::printf("  A2 load current=%.17g restored=%.17g removed=%.17g\n",
        audit.current_m3,copy.audit().current_m3,copy.audit().terrain_removed_m3);
    check(copy.audit().terrain_removed_m3==audit.terrain_removed_m3 && copy.flight().volume()==water->flight().volume() && copy.audit().emitted_m3()>0 &&
          copy.audit().current_m3==audit.current_m3 && !copy.read(513,241),"新床身份与移除账随水情往返");
    const auto closed=copy.with_bed(terrain({}),keys);
    const auto &after=closed->audit();
    const double plug=copy.flight().vertical_volume();
    check(closed->read(511,241)->depth_m>0 && after.retired_rim_m3>0 && plug>0 &&
          std::abs(after.current_m3-copy.audit().current_m3-plug)<1.e-9 &&
          std::abs(after.flight_m3-copy.audit().flight_m3+plug)<1.e-9 &&
          std::abs(after.emitted_m3()-after.retired_rim_m3)<1.e-9 && after.residual_m3()<1.e-9,
          "封口承接剩余柱塞，已离床射流和旧出口账完整保留");
    std::printf("  A2 cross removed=%.9g out=%.9g closed=%.9g rel=%.9g ZHWS=%zu\n",after.terrain_removed_m3,
        audit.rim_outflow_m3,after.retired_rim_m3,after.residual_m3()/after.initial_m3,saved.size());
}

void run() {
    across_window();
    Island a;
    const Body &body=*a.body;
    const Probes probes(body);
    const auto p=probes.openings.at(2);
    const auto raw=read_bytes(std::string(ZHOUZHU_SOURCE_DIR)+"/build/island-body-6068-hydro2/game/groups/6068/terrain.bin");
    WorldGrid grid;
    std::string error;
    if (!parse_world_grid(reinterpret_cast<const uint8_t *>(raw.data()),raw.size(),grid,error)) throw std::runtime_error(error);
    WorldTerrain terrain(grid,{{0},{1}},42);
    terrain.set_island_body(1,a.opening);
    auto set=[&](Edits edits) {terrain.set_macro_edits(1,std::make_shared<const Edits>(std::move(edits)));};
    const auto key=a.layout.leaf_at(p.x,p.z);
    double x,z;
    a.layout.corner(key,x,z);
    const auto edits=Edits{}.cut_top(body,{x,z,x+128,z+128},p.y);
    const auto start=Time::now();
    double y=p.y-MacroGeology::probe_m;
    int calls=0;
    auto inside=[&](double h){++calls;return cave(body.sample_geology_3d(p.x,h,p.z).mat);};
    while (inside(y)) y-=.001;
    double hi=y+.001;
    while (hi-y>1.e-6) {
        const auto mid=(hi+y)*.5;
        if (inside(mid)) hi=mid; else y=mid;
    }
    const double baseline=ms(start);
    const auto fast=Time::now();
    const auto col=MacroGeology::resolve(body,&edits,p.x,p.z);
    const double elapsed=ms(fast);
    check(col.exposed_cavity && col.cavity_id==41 && std::abs(col.top_y-y)<.01 && col.descent_queries<60,
          "深洞首层底板与旧逐毫米查询一致");
    const auto other=a.layout.leaf_at(probes.material.at(ib::SUB_MARL).x,probes.material.at(ib::SUB_MARL).z);
    auto original=build_tile_mesh(terrain,a.layout,other,{},true);
    set(edits);
    const auto begin=Time::now();
    const auto block=build_tile_mesh(terrain,a.layout,key,{},true,true);
    const double build=ms(begin);
    const auto visual=ray(block,p,false), physics=ray(block,p,true);
    std::printf("  A2 cave=%d xy=(%.2f,%.2f) leaf=(%.2f,%.2f) old_ms=%.6f calls=%d new_ms=%.6f queries=%d error=%.10g build_ms=%.4f tris=%zu visual=%.8f physical=%.8f floor=%.8f\n",
            col.cavity_id,p.x,p.z,x,z,baseline,calls,elapsed,col.descent_queries,std::abs(col.top_y-y),build,
            block.indices.size()/3,visual.y,physics.y,col.top_y);
    check(build<100 && block.ground.heights.empty() && std::abs(visual.y-col.top_y)<.05 &&
          std::abs(visual.y-physics.y)<.05,"128 米巨洞叶块建网与洞底接触");
    auto copy=build_tile_mesh(terrain,a.layout,other,{},true);
    check(original.positions==copy.positions && original.normals==copy.normals && original.colors==copy.colors &&
          original.indices==copy.indices && original.season==copy.season && original.surface==copy.surface &&
          original.uvs==copy.uvs && original.banks==copy.banks && original.collision==copy.collision &&
          original.ground.heights==copy.ground.heights && copy.ground.step==.5f && !copy.ground.heights.empty(),
          "未命中叶块的视觉与半米接触面完全不变");
    std::set<std::array<int,3>> palette;
    for (const auto &[mat,q]:probes.material) if (mat>=ib::SUB_LIMESTONE) {
        set(Edits{}.cut_top(body,q.box(8),q.y));
        const auto leaf=a.layout.leaf_at(q.x,q.z);
        const auto mesh=build_tile_mesh(terrain,a.layout,leaf,{},true,true);
        const auto s=terrain.sample(q.x,q.z);
        const auto h=ray(mesh,q,false);
        palette.insert(h.rgb);
        std::printf("  A2 mat=%d x=%.1f z=%.1f y=%.10f rgb=%d,%d,%d err=%.9g\n",
            mat,q.x,q.z,q.y,h.rgb[0],h.rgb[1],h.rgb[2],std::abs(h.y-q.y));
        check(s.macro_edited && s.surface_mat==mat && s.top==q.y && std::abs(h.y-q.y)<.05 &&
              std::abs(ray(mesh,q,true).y-h.y)<.05,"新切面地质与三角网一致");
    }
    check(palette.size()==6,"五层岩石和矿脉有独立颜色");
    const auto basin=valley(a);
    const auto bowl=Edits{}.cut_bowl(body,basin.x,basin.z,48,30);
    auto leaf=a.layout.leaf_at(basin.x,basin.z);
    set(bowl);
    const auto mesh=build_tile_mesh(terrain,a.layout,leaf,{},true,true);
    check(std::abs(ray(mesh,basin,true).y-ray(mesh,basin,false).y)<.05 && std::abs(ray(mesh,basin,true).y-basin.y+30)<.05,
          "碗心切深与碰撞一致");
    set(bowl.punch(body,basin.box(8)));
    const auto hole=build_tile_mesh(terrain,a.layout,leaf,{},true,true);
    check(!ray(hole,basin,false).count && !ray(hole,basin,true).count,"洞内无任何顶底盖");
    auto parent=TileKey{leaf.level-1,leaf.ix/2,leaf.iz/2};
    check(!ray(build_tile_mesh(terrain,a.layout,parent),basin,false).count,"远景祖先不覆盖天窗");
    // 低河谷并不一定有全部深层。在实测蛇纹岩柱上凿穿，检查切壁色是否来自顶面同一套岩性表。
    const auto deep=probes.material.at(ib::SUB_SERPENTINITE);
    set(Edits{}.punch(body,deep.box(8)));
    const auto shaft=build_tile_mesh(terrain,a.layout,a.layout.leaf_at(deep.x,deep.z),{},true,true);
    auto colors=[&](const TileMesh &m,Point q) {
        std::set<std::array<int,3>> bands;
        for (size_t k=0;k<m.positions.size()/3;++k) {
            if (m.normals[k*3+1]!=0 || !q.box(11).contains(m.origin_x+m.positions[k*3],m.origin_z+m.positions[k*3+2])) continue;
            std::array<int,3> rgb;
            for (int i=0;i<3;++i) rgb[i]=int(std::round(m.colors[k*4+i]*255));
            if (palette.count(rgb)) bands.insert(rgb);
        }
        return bands.size();
    };
    auto strata=[&](Point q) {
        const auto sf=body.sample_surface(q.x,q.z);
        std::set<uint8_t> seen;
        for (double h=sf.rock_y;h>sf.bottom_y;h-=.5) seen.insert(ib::lith_at(h,sf.strat_top_y,sf.skel_top_y,body.strat));
        return seen.size();
    };
    std::printf("  A2 colors=%zu valley_layers=%zu wall=%zu shaft_layers=%zu wall=%zu hole_xy=%.1f,%.1f\n",
                palette.size(),strata(basin),colors(hole,basin),strata(deep),colors(shaft,deep),basin.x,basin.z);
    check(colors(shaft,deep)>=3 && colors(hole,basin)>=2,"实岛深穿孔与河谷孔壁按地层分色");
}
} // namespace macro_mesh_checks

void test_macro_geo_2a2() {
    std::puts("macro_geo_2a2");
    enable_island_body_mesh_workers();
    start_island_body_mesh_workers();
    try { macro_mesh_checks::run(); }
    catch (const std::exception &e) {check(false,std::string("macro_geo_2a2 ")+e.what());}
    stop_island_body_mesh_workers();
}
