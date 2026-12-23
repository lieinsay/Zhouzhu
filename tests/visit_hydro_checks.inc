// 复用 Hydro2 现场的外部身份和开局时刻。设置 ZHOUZHU_TEST_HYDRO_GROUP 可切换同身份的新制包。
void test_visit_hydro() try {
    using namespace swe;
    const auto dir = std::getenv("ZHOUZHU_TEST_HYDRO_GROUP");
    const auto field = dir ? hydro_recalc_checks::Field(std::string(dir) + "/") : hydro_recalc_checks::Field();
    const auto terrain = field.bed();
    const auto &reaches = field.body->reaches;
    const auto it = std::max_element(reaches.begin(), reaches.end(), [](const auto &a, const auto &b) {
        return a.stations.size() < b.stations.size();
    });
    if (it == reaches.end() || it->stations.empty()) throw std::runtime_error("样板缺少可测试河段");
    const auto &site = it->stations[it->stations.size()/2];
    JobPool pool;
    pool.start(4);
    TiledMacroWater live(terrain, pool, water_r1_checks::budget, 0.);
    live.activate(water_r1_checks::origin(site.x), water_r1_checks::origin(site.z));
    check(live.fine() && live.read(site.x,site.z).has_value() && live.audit().elapsed_s == 0.,
          "天然供水和同刻岛体建立真实水窗");
    water_v2_6a::advance(live, .05);
    live.sleep();
    const auto id = field.identity(live);
    const auto bytes = encode_water_state(live.snapshot().export_state(id, false));
    DynamicWaterState saved;
    std::string reason;
    if (!try_read_water_state(bytes, id, saved, reason)) throw std::runtime_error(reason);
    TiledMacroWater restored(terrain, pool, water_r1_checks::budget, 0.);
    restored.import_state(saved, id, false);
    check(bytes.substr(0,4) == "ZHWS" && live.audit().current_m3 == restored.audit().current_m3 &&
          live.audit().elapsed_s == restored.audit().elapsed_s, "ZHWS 恢复已接受的时刻与库存");
    auto wrong = id;
    wrong.hydro_version ^= 1;
    check(!try_read_water_state(bytes, wrong, saved, reason), "ZHWS 拒绝不配套的天然供水版本");
    live.catchup_macro(1.);
    restored.catchup_macro(1.);
    check(live.audit().current_m3 == restored.audit().current_m3 &&
          live.audit().hydro_supply_m3 == restored.audit().hydro_supply_m3 &&
          live.audit().elapsed_s == restored.audit().elapsed_s, "水窗存读后同源续算库存和供水一致");
    std::printf("visit_hydro ZHWS=%zu days=%zu elapsed=%.12g stock=%.15g restored=%.15g supply=%.15g\n",
            bytes.size(),field.input->days().size(),live.audit().elapsed_s,live.audit().current_m3,
            restored.audit().current_m3,live.audit().hydro_supply_m3);
} catch (const std::exception &e) {
    check(false, std::string("visit_hydro ") + e.what());
}
