void test_natural_planet() {
    namespace pl = skyisle::planet;
    std::printf("[natural_planet]\n");
    GenConfig cfg;
    std::string error;
    const auto defaults = read_bytes(std::string(ZHOUZHU_SOURCE_DIR) + "/tools/nature/defaults.tsv");
    check(parse_gen_config(defaults, cfg, error) && pl::natural_v2(cfg.planet), "独立行星默认配置 " + error);
    auto &c = cfg.planet;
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
