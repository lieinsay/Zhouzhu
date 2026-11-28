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
    const auto bytes=gen_export::watershed_bed_bin(bed,17,config);
    const auto wx=gen_export::watershed_weather_bin(weather,17,config);
    const auto *data=reinterpret_cast<const uint8_t *>(bytes.data());
    auto restored=gen_export::read_watershed_bed(data,bytes.size(),17,0,config);
    const auto forcing=gen_export::read_watershed_weather(reinterpret_cast<const uint8_t *>(wx.data()),wx.size(),17,config);
    check(gen_export::watershed_bed_bin(restored,17,config)==bytes && forcing.rain_mm==weather.rain_mm &&
            forcing.reference_temp_c==weather.reference_temp_c,"成熟床面、河积物与逐日天气无损往返");
    const auto &a=bed.terrain; const auto &b=restored.terrain;
    bool same=a.adjacent==b.adjacent && a.offsets==b.offsets && a.edge_index==b.edge_index &&
        a.edges.size()==b.edges.size() && a.faces.size()==b.faces.size() && a.triangles.size()==b.triangles.size();
    for (size_t k=0;same && k<a.nodes.size();++k) same=a.nodes[k].area==b.nodes[k].area && a.nodes[k].boundary==b.nodes[k].boundary;
    check(same,"不同密度交界的三角网、面积与边界按原次序重建");
    isl::WatershedReplayOptions time;
    time.day=2; time.seconds=27000.; time.specific_yield=.2; time.ground_speed_m_s=230./3600;
    time.seep_m_day.assign(isl::LI_COUNT,0.);
    const auto direct=isl::replay_watershed(a,bed.forming_config,weather,time);
    const auto replay=isl::replay_watershed(b,restored.forming_config,forcing,time);
    check(direct.water.input>0 && replay.water.input==direct.water.input && replay.water.outlet==direct.water.outlet &&
            replay.water.moment_volume==direct.water.moment_volume && replay.water.moment_flow==direct.water.moment_flow &&
            replay.water.moment_stage==direct.water.moment_stage && replay.water.moment_low==direct.water.moment_low,
            "从包重算雨天的一刻，水头、库存、边界流量及总账逐值相同");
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
