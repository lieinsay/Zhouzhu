static void check_dry_passage_restart(const skyisle::island::WatershedBed &bed,skyisle::island::LocalWaterForcing weather) {
    namespace isl=skyisle::island;
    const auto &nodes=bed.terrain.nodes;
    auto extrema=std::minmax_element(nodes.begin(),nodes.end(),[](const auto& a,const auto& b){return a.rock+a.soil<b.rock+b.soil;});
    const auto &a=*extrema.second,&b=*extrema.first;
    isl::LocalPipeSpec pipe;
    pipe.inlet_node=int(extrema.second-nodes.begin());
    pipe.spring_node=int(extrema.first-nodes.begin());
    pipe.side_m=1.; pipe.manning_n=.035;
    pipe.mapped_length_m=std::hypot(a.x-b.x,a.z-b.z,a.rock+a.soil-b.rock-b.soil);
    isl::WatershedReplay all;
    all.terrain=isl::local_hydraulic_mesh(bed.terrain,{pipe.inlet_node,pipe.spring_node});
    all.passages={pipe};
    auto split=all;
    weather.rain_mm={0.,0.,23.};
    isl::WatershedReplayOptions time;
    time.day=1; time.seconds=0.; time.seep_m_day.assign(isl::LI_COUNT,0.);
    isl::seek_watershed(split,bed.forming_config,weather,time);
    check(split.water.input==0. && split.water.final==0.,"试验从高入口、低出口且已排空的地下通道接续");
    auto invalid=split;
    const auto inlet=split.water.finite_pipes.front().inlet;
    invalid.water.moment_stage[inlet]+=10.;
    time.day=2; time.seconds=10800.;
    std::atomic<bool> stopping{false};
    const auto previous=split.water;
    const bool advanced=isl::seek_watershed(split,bed.forming_config,weather,time,
        [&](int,double,double){stopping.store(true);}, &stopping);
    check(!advanced && stopping.load() && split.water.moment_day==previous.moment_day &&
        split.water.moment_volume==previous.moment_volume && split.water.moment_stage==previous.moment_stage &&
        split.water.finite_pipes.front().final_m3==previous.finite_pipes.front().final_m3,
        "退场时在水文步之间取消，不覆盖已接受的地表、通道与水头检查点");
    isl::seek_watershed(all,bed.forming_config,weather,time);
    isl::seek_watershed(split,bed.forming_config,weather,time);
    check(split.water.moment_stage==all.water.moment_stage && split.water.moment_volume==all.water.moment_volume &&
        split.water.moment_flow==all.water.moment_flow && split.water.finite_pipes.front().final_m3==all.water.finite_pipes.front().final_m3,
        "无水通道按各自干床水头恢复，随后真实降雨和连续运算逐值相同");
    try {
        isl::seek_watershed(invalid,bed.forming_config,weather,time);
        check(false,"空库存仍应拒绝能在入口存水的错误水头");
    } catch(const std::invalid_argument&) {check(true,"空库存不能掩盖错误的正水柱");}
}

static void check_measured_channel() {
    namespace isl=skyisle::island;
    isl::WatershedGeometry source;
    source.x0=-3.; source.z0=-1.; source.res=1.;
    source.background=skyisle::GridD(3,13,0.);
    source.islands=skyisle::Grid<int16_t>(3,13,0);
    const auto strip=[&](double lo,double hi,int kind) {
        const isl::WaterBedVertex a{lo,-1,0,1},b{hi,-1,0,1},c{hi,1,0,1},d{lo,1,0,1};
        source.faces.push_back({{a,b,c},0,kind,0.,.1,true});
        source.faces.push_back({{a,c,d},0,kind,0.,.1,true});
    };
    strip(-2.,2.,1);
    strip(2.,4.,2);
    strip(5.,9.,1);
    source.index();
    source.drainage=std::make_shared<const std::vector<isl::DrainagePoint>>(
        std::vector<isl::DrainagePoint>{{0.,0.,2.5},{3.,0.,8.},{6.,0.,.5}});
    isl::WettedChannel stream;
    check(source.nearest_wet_channel(3.,0.,0,6.,1.,stream) && stream.site.x==0. && stream.width==4. &&
        stream.dir_z==1. && !source.nearest_wet_channel(3.,0.,0,6.,3.,stream),
        "按成熟汇水面积筛选实流断面，湿宽在湖口或干岸处终止");
}

static void check_connected_lake_survey(skyisle::island::LocalMesh terrain) {
    namespace isl = skyisle::island;
    for (auto &node : terrain.nodes) {
        const double col=(node.x-50.)/100., row=(node.z-50.)/100.;
        node.rock=100.+std::min((col-2.)*(col-2.),(col-4.)*(col-4.))+(row-3.)*(row-3.);
        node.soil=0.;
    }
    const auto mesh=isl::local_hydraulic_mesh(terrain);
    const auto survey=isl::survey_local_basins(mesh);
    // 同一溢口内有两个低点。低水时之间的鞍部露出，高水时才成为一个湖。
    for (double head : {100.5,102.}) {
        isl::LocalWaterResult water;
        water.moment_stage.assign(mesh.cells.size(),head);
        water.moment_volume.assign(mesh.cells.size(),0.);
        for (const auto &tri : mesh.triangles) {
            const std::array<double,3> rock={mesh.nodes[tri.a].rock,mesh.nodes[tri.b].rock,mesh.nodes[tri.c].rock};
            const auto weights=isl::local_wet_vertex_areas(tri,rock,head);
            for (size_t i=0;i<rock.size();++i) water.moment_volume[tri.cell]+=weights[i]*(head-rock[i]);
        }
        auto faces=isl::local_faces(mesh,water.moment_stage);
        const auto lakes=isl::measure_local_lakes(mesh,survey,water,faces);
        double measured=0.;
        for (const auto &lake : lakes) measured+=lake.volume;
        const double stock=std::accumulate(water.moment_volume.begin(),water.moment_volume.end(),0.);
        const size_t expected=head<101. ? 2 : 1;
        check(lakes.size()==expected && std::abs(stock-measured)<1e-7 && stock>0.,
            head<101. ? "鞍部露出时共用溢口的两个水面独立计量" : "实际水头越过鞍部才合并湖面且保持总库存");
        check(std::any_of(faces.begin(),faces.end(),[](const auto &f){return f.kind==2;}),
            "湖泊分类落在实测湿三角面上");
    }
    isl::WaterBedFace outlet;
    outlet.v={isl::WaterBedVertex{0,0,0,3},{2,0,2,3},{0,2,0,3}};
    outlet.retained_spill=1.;
    isl::WatershedGeometry geometry;
    geometry.faces={outlet};
    geometry.index();
    int low=0,high=0;
    geometry.stage(.25,.25,0,&low);
    geometry.stage(1.5,.25,0,&high);
    std::array<double,2> area{};
    double volume=0.;
    for (bool lake : {false,true}) {
        std::vector<isl::WaterBedFace> parts;
        isl::append_water_kind(outlet,0.,lake,parts);
        for (const auto &part : parts) {
            const auto &p=part.v;
            const double a=.5*std::abs((p[1].x-p[0].x)*(p[2].z-p[0].z)-(p[2].x-p[0].x)*(p[1].z-p[0].z));
            area[lake]+=a;
            for (const auto &v : p) volume+=a*(v.stage-v.bed)/3.;
        }
    }
    check(low==2 && high==1 && area[0]==.5 && area[1]==1.5 && std::abs(volume-14./3.)<1e-12,
        "水漫湖口时按床面等高线分开湖与河，场景取样和切面相符且水量守恒");
}

void test_watershed_archive() try {
    namespace isl = skyisle::island;
    std::string error;
    GenConfig config;
    if (!parse_gen_config(read_bytes(std::string(ZHOUZHU_SOURCE_DIR)+"/game/planet/seed42/config.tsv"), config, error)) {
        check(false,"读取流域测试的气候与岩性配置"); return;
    }
    config.island.num["local.passage_side_m"]=1.21;
    config.island.num["local.passage_manning_n"]=.035;
    config.island.num["local.covered_flux_m_s"]=.0000065;
    config.island.num["hydro.stream_min_km2"]=0;
    config.island.num["surface.spl_m"]=.5;
    config.island.num["surface.lake_tol_m"]=.001;
    config.island.num["surface.gs_tol_m"]=.001;
    isl::Group g;
    g.H=g.W=7; g.res_km=.1; g.islands.resize(1);
    g.height=skyisle::GridD(7,7); g.strat_top=skyisle::GridD(7,7,140.);
    g.skel_top=skyisle::GridD(7,7,0.); g.loose0=skyisle::GridD(7,7,.8);
    g.runoff=skyisle::GridD(7,7,550.); g.rain=skyisle::GridD(7,7,1000.);
    g.pet=skyisle::GridD(7,7,500.); g.bfi=skyisle::GridD(7,7,.3);
    g.island_id=skyisle::Grid<int16_t>(7,7,0);
    for (int r=0;r<7;++r) for(int c=0;c<7;++c) g.height(r,c)=100.+2*c+std::abs(r-3);
    std::vector<uint8_t> levels(36,1);
    levels[14]=2;
    isl::WatershedBed bed;
    bed.terrain=isl::local_mesh(g,g,0,2,levels);
    bed.solid.direct_alluvium_m.assign(bed.terrain.nodes.size(),.3);
    bed.forming_config=config.island;
    bed.forming_config.num["local.seconds_per_year"]=336.*86400.;
    bed.forming_config.vec["local.forming_flow_factors"]={.5,1.5};
    bed.forming_config.vec["local.forming_flow_weights"]={.5,.5};
    isl::LocalWaterForcing weather;
    weather.rain_mm={10.,44.,3.}; weather.temp_c={10.,10.,9.};
    weather.reference_temp_c.assign(336,10.); weather.reference_height_m=100.;
    weather.climate_rain_mm=1000.; weather.lapse_c_km=6.5;
    check_dry_passage_restart(bed,weather);
    const auto bytes=gen_export::watershed_bed_bin(bed,17,config);
    {
        auto compact=config;compact.island.num["watershed.compact_files"]=1;
        const auto packed=gen_export::watershed_bed_bin(bed,17,compact);
        const auto unpacked=gen_export::read_watershed_bed(reinterpret_cast<const uint8_t*>(packed.data()),packed.size(),17,0,compact);
        check(packed.substr(0,4)=="ZWB2" && gen_export::watershed_bed_bin(unpacked,17,config)==bytes,
              "紧凑床面经正式读取器还原后，旧格式每个字节相同");
        compact.island.num["watershed.predictive_archive"]=1.;
        const auto predicted=gen_export::watershed_bed_bin(bed,17,compact);
        const auto restored=gen_export::read_watershed_bed(reinterpret_cast<const uint8_t*>(predicted.data()),predicted.size(),17,0,compact);
        check(predicted.substr(0,4)=="ZWB3" && gen_export::watershed_bed_bin(restored,17,config)==bytes,
              "预测压缩经游戏读包器还原后保留每个岩土字段和网格字节");
        const auto raw=synthetic_terrain_bin(41,51,100.,1500.);
        const auto wrapped=gen_export::compact_terrain_bin(std::string(raw.begin(),raw.end()));
        WorldGrid plain,small;
        const auto* encoded=reinterpret_cast<const uint8_t*>(wrapped.data());
        check(parse_world_grid(raw.data(),raw.size(),plain,error) && parse_world_grid(encoded,wrapped.size(),small,error) &&
              small.height==plain.height && small.shore==plain.shore && small.island==plain.island,
              "紧凑岛群栅格与原包的地面、岸线、岛号逐值一致");
        check(!parse_world_grid(encoded,wrapped.size()-2,small,error) && small.height==plain.height,
              "截断的紧凑地形载入失败，保留已载入网格");
        auto first=bed.terrain, second=bed.terrain;
        const auto direct=isl::direct_watershed_bed(first,bed.forming_config);
        isl::direct_watershed_bed(second,bed.forming_config);
        bool stable=first.nodes.size()==second.nodes.size();
        for(size_t k=0;stable && k<first.nodes.size();++k) {
            const auto& n=first.nodes[k];
            stable=n.soil==second.nodes[k].soil && n.rock==second.nodes[k].rock && n.soil>=0 && n.rock>=n.floor;
        }
        check(stable && direct.steps==1 && direct.weather>0 && direct.fluvial+direct.bed_out>0 &&
              std::abs(direct.residual)<1e-5,"快速床面在无构造事件时直接积分一段，冷热生成相同且物料闭合");
    }
    const auto wx=gen_export::watershed_weather_bin(weather,17,config);
    const auto *data=reinterpret_cast<const uint8_t *>(bytes.data());
    auto restored=gen_export::read_watershed_bed(data,bytes.size(),17,0,config);
    const auto forcing=gen_export::read_watershed_weather(reinterpret_cast<const uint8_t *>(wx.data()),wx.size(),17,config);
    check(gen_export::watershed_bed_bin(restored,17,config)==bytes && forcing.rain_mm==weather.rain_mm &&
            forcing.reference_temp_c==weather.reference_temp_c,"成熟床面、河积物与逐日天气无损往返");
    const auto &a=bed.terrain; const auto &b=restored.terrain;
    check_measured_channel();
    check_connected_lake_survey(b);
    bool same=a.adjacent==b.adjacent && a.offsets==b.offsets && a.edge_index==b.edge_index &&
        a.edges.size()==b.edges.size() && a.faces.size()==b.faces.size() && a.triangles.size()==b.triangles.size();
    for (size_t k=0;same && k<a.nodes.size();++k) same=a.nodes[k].area==b.nodes[k].area && a.nodes[k].boundary==b.nodes[k].boundary;
    check(same,"不同密度交界的三角网、面积与边界按原次序重建");
    isl::WatershedReplayOptions time;
    time.day=2; time.seconds=27000.; time.specific_yield=.2; time.ground_speed_m_s=230./3600;
    time.seep_m_day.assign(isl::LI_COUNT,0.);
    const auto direct=isl::replay_watershed(a,bed.forming_config,weather,time);
    const auto replay=isl::replay_watershed(b,restored.forming_config,forcing,time);
    {
        auto prior=weather;
        prior.antecedent_rain_mm={40.,15.,0.,28.}; prior.antecedent_temp_c={-5.,-3.,8.,10.};
        const auto archive=gen_export::watershed_weather_bin(prior,17,config);
        const auto unpacked=gen_export::read_watershed_weather(reinterpret_cast<const uint8_t*>(archive.data()),archive.size(),17,config);
        check(archive.substr(0,4)=="ZWW2" && wx.substr(0,4)=="ZWW1" && forcing.antecedent_rain_mm.empty() &&
                unpacked.antecedent_rain_mm==prior.antecedent_rain_mm && unpacked.antecedent_temp_c==prior.antecedent_temp_c &&
                unpacked.rain_mm==weather.rain_mm,"归档保留日零之前的真实雨温与原游戏历日");
        const auto carried=isl::replay_watershed(b,restored.forming_config,unpacked,time);
        auto chronological=weather;
        chronological.rain_mm.insert(chronological.rain_mm.begin(),prior.antecedent_rain_mm.begin(),prior.antecedent_rain_mm.end());
        chronological.temp_c.insert(chronological.temp_c.begin(),prior.antecedent_temp_c.begin(),prior.antecedent_temp_c.end());
        chronological.start_day=int(prior.antecedent_rain_mm.size());
        chronological.moment_day=chronological.start_day+time.day;
        chronological.moment_seconds=time.seconds;chronological.end_at_moment=true;
        chronological.resolve_surface=false;chronological.source_passages=true;
        chronological.finite_pipes=carried.passages;chronological.seep_m_day=time.seep_m_day;
        const auto witness=isl::local_water(carried.terrain,chronological,restored.forming_config,{},0.,time.max_step_seconds);
        check(carried.water.moment_day==time.day && carried.water.moment_stage==witness.moment_stage &&
                carried.water.moment_volume==witness.moment_volume && carried.water.moment_flow==witness.moment_flow &&
                carried.water.input>replay.water.input,"前期积雪与慢流逐日接续的水量和原生长日历一致");
        prior.antecedent_temp_c.pop_back();
        try {
            gen_export::watershed_weather_bin(prior,17,config);
            check(false,"长度不一致的历史雨温须拒绝制包");
        } catch(const std::invalid_argument&) { check(true,"拒绝不成对的前期天气"); }
    }
    check(direct.water.input>0 && replay.water.input==direct.water.input && replay.water.outlet==direct.water.outlet &&
            replay.water.moment_volume==direct.water.moment_volume && replay.water.moment_flow==direct.water.moment_flow &&
            replay.water.moment_stage==direct.water.moment_stage && replay.water.moment_low==direct.water.moment_low,
            "从包重算雨天的一刻，水头、库存、边界流量及总账逐值相同");
    WorldGrid overview;
    overview.rows=overview.cols=7; overview.x0=overview.z0=50.; overview.res=100.;
    overview.height.assign(g.height.v.begin(),g.height.v.end()); overview.island.assign(49,0);
    const auto view=watershed_replay_view(overview,replay,restored.solid.direct_alluvium_m,1.0);
    const auto untraced=watershed_replay_view(overview,replay,{},1.0);
    const auto &point=replay.terrain.nodes.front();
    std::array<float,5> material;
    check(untraced->ground(point.x,point.z,0,&material)==view->ground(point.x,point.z,0) && material[3]<0 &&
            untraced->stage(point.x,point.z,0)==view->stage(point.x,point.z,0),"缺少沉积示踪时沿用实测岩土与水位，材料查询标记为缺失");
    double visible_stock=0.;
    for(const auto &face:isl::wet_faces(view->faces)) {
        const auto &p=face.v;
        const double area=.5*std::abs((p[1].x-p[0].x)*(p[2].z-p[0].z)-(p[2].x-p[0].x)*(p[1].z-p[0].z));
        visible_stock+=area*((p[0].stage-p[0].bed)+(p[1].stage-p[1].bed)+(p[2].stage-p[2].bed))/3.;
    }
    const double surface_stock=std::accumulate(replay.water.moment_volume.begin(),replay.water.moment_volume.end(),0.);
    check(surface_stock>0 && std::abs(visible_stock-surface_stock)<1e-6,"游戏使用的源三角面在岸线裁切后还原实际库存");
    const auto bed_crc=gen_export::watershed_checksum(data,bytes.size());
    const auto wx_crc=gen_export::watershed_checksum(reinterpret_cast<const uint8_t *>(wx.data()),wx.size());
    const auto checkpoint=gen_export::watershed_checkpoint_bin(replay,17,config,bed_crc,wx_crc);
    auto resumed=isl::prepare_watershed_replay(b,restored.forming_config,time);
    const auto *cp=reinterpret_cast<const uint8_t *>(checkpoint.data());
    gen_export::restore_watershed_checkpoint(resumed,cp,checkpoint.size(),17,config,bed_crc,wx_crc);
    check(resumed.water.moment_stage==replay.water.moment_stage && resumed.water.moment_volume==replay.water.moment_volume &&
            resumed.water.moment_flow==replay.water.moment_flow,"载入检查点时精确恢复当刻各面的水位和流量");
    auto continued=replay;
    time.seconds+=3600.;
    isl::seek_watershed(continued,restored.forming_config,forcing,time);
    isl::seek_watershed(resumed,restored.forming_config,forcing,time);
    check(resumed.water.moment_volume==continued.water.moment_volume && resumed.water.moment_low==continued.water.moment_low &&
            resumed.water.moment_flow==continued.water.moment_flow && resumed.water.moment_active==continued.water.moment_active,
            "检查点续算与连续运算逐值相同");
    try {
        gen_export::restore_watershed_checkpoint(resumed,cp,checkpoint.size(),17,config,bed_crc,wx_crc+1);
        check(false,"检查点应拒绝不同年份天气");
    } catch(const std::exception &) { check(resumed.water.moment_seconds==time.seconds,"拒绝混用天气并保留上次接受的状态"); }
    for (int failure=0;failure<4;++failure) {
        try {
            auto other=config;
            if (failure==3) other.island_sha1[0]^=1;
            gen_export::read_watershed_bed(data,bytes.size()-(failure==0),17+(failure==1),int(failure==2),other);
            check(false,"读流域档应拒绝截断和来源错配");
        } catch(const std::exception &) { check(true,"拒绝截断及岛群、岛号、配置错配"); }
    }
} catch(const std::exception &error) {
    check(false,std::string("流域档案往返出错：")+error.what());
}
