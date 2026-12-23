#include "human/building_settlement_service.h"
#include "kernel/climate_forcing_view.h"
#include "kernel/module_contract.h"
#include "kernel/terrain_surface_view.h"
#include "kernel/world_service_registry.h"
#include "services/planet_climate/planet_climate_service.h"

namespace {

class ClimateTestTerrainModule final : public zhouzhu::kernel::IWorldModule {
public:
    explicit ClimateTestTerrainModule(zhouzhu::kernel::SyntheticTerrainSurface surface) :
            surface_(std::move(surface)) {}

    zhouzhu::kernel::ModuleDescriptor descriptor() const override {
        return zhouzhu::kernel::make_terrain_geology_descriptor();
    }

    const void *export_view(const std::string &contract_name) const override {
        if (contract_name == zhouzhu::kernel::CONTRACT_TERRAIN_SURFACE) {
            return &surface_;
        }
        return nullptr;
    }

    void bind_context(const zhouzhu::kernel::KernelContext &ctx) override {
        climate_view_ = ctx.view_as<zhouzhu::kernel::IClimateForcingView>(
                zhouzhu::kernel::MOD_PLANET_CLIMATE, zhouzhu::kernel::CONTRACT_CLIMATE_FORCING);
    }

    const zhouzhu::kernel::IClimateForcingView *climate_view() const noexcept { return climate_view_; }

private:
    zhouzhu::kernel::SyntheticTerrainSurface surface_;
    const zhouzhu::kernel::IClimateForcingView *climate_view_ = nullptr;
};

void setup_exposed_granary(human::service::BuildingSettlementService &svc, double initial_grain, double spoil_per_day) {
    using namespace human::building;
    svc.clear_world_data();

    human::cluster::ClusterDemandSpec spec;
    spec.cluster_id = 501;
    spec.seed = 42;
    spec.anchor_x = 0.0;
    spec.anchor_z = 0.0;
    spec.earthwork_policy = human::cluster::EarthworkPolicy::AdaptiveTerrace;
    spec.condition = human::cluster::ClusterCondition::Intact;
    human::cluster::CompoundDemand cd;
    cd.household_id = 1;
    cd.indoor_rooms = 2;
    cd.want_porch = true;
    cd.want_courtyard = false;
    cd.material = BuildMaterial::Timber;
    spec.compounds.push_back(std::move(cd));
    const auto grown = svc.spawn_custom_cluster(spec, true);
    check(grown.ok, "在总服务联调测试中生长测试聚落");

    // 在有屋顶的住宅室内放置独立口粮木箱（millet），避免居民口粮消耗混入露天破顶粮仓的 dried_grain 霉变对拍
    Facility indoor_food;
    indoor_food.id = 9500;
    indoor_food.kind_key = "indoor_food_chest";
    indoor_food.form = FacilityForm::IndoorPlaced;
    indoor_food.anchor_cell = grown.compounds.front().main_room_cell;
    indoor_food.base_capacity = 100.0;
    indoor_food.stocks["millet"] = 20.0;
    svc.edit_wall_or_door(BuildingCommand::upsert_facility(indoor_food));

    // 额外建造一座无屋顶（破顶/露天）粮仓：四壁不全或无屋顶即露雨
    CellPiece floor_cell;
    floor_cell.cell = { 12, 0, 0 };
    floor_cell.roof = RoofKind::None;
    svc.edit_wall_or_door(BuildingCommand::set_cell(floor_cell));

    Facility open_bin;
    open_bin.id = 9501;
    open_bin.kind_key = "broken_roof_granary";
    open_bin.form = FacilityForm::IndoorPlaced;
    open_bin.anchor_cell = { 12, 0, 0 };
    open_bin.base_capacity = 300.0;
    open_bin.stocks["dried_grain"] = initial_grain;
    open_bin.process.rain_spoilage_per_day = spoil_per_day;
    open_bin.process.spoiled_item = "spoiled_organic";
    svc.edit_wall_or_door(BuildingCommand::upsert_facility(open_bin));
    svc.runtime_step(0.0);
}

} // namespace

void test_planet_climate_service() {
    std::printf("[planet_climate_service]\n");
    using namespace zhouzhu::kernel;
    using namespace zhouzhu::services::climate;

    const std::string cfg_path = std::string(ZHOUZHU_SOURCE_DIR) + "/game/planet/seed42/config.tsv";
    const std::string cfg_text = read_bytes(cfg_path);
    check(!cfg_text.empty(), "读取 game/planet/seed42/config.tsv");

    // 原生成器基线
    GenConfig legacy_cfg;
    std::string err;
    check(parse_gen_config(cfg_text, legacy_cfg, err), "parse_gen_config 解析 seed42/config.tsv：" + err);
    const auto t_leg0 = std::chrono::steady_clock::now();
    const std::shared_ptr<const gen_core::PlanetState> legacy = gen_core::planet_state(legacy_cfg, 42, false);
    const double leg_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_leg0).count();
    check(legacy != nullptr && legacy->world.islands.n() == 8000, "原生成器生成 seed42 全部 8000 岛群基线");

    // 新吸收的纯 C++17 PlanetClimateService（零 Godot、零 skyisle_core 依赖）
    auto climate_svc = std::make_shared<PlanetClimateService>();
    check(climate_svc->load_config_tsv(42, cfg_text, err), "PlanetClimateService::load_config_tsv：" + err);
    const auto t_new0 = std::chrono::steady_clock::now();
    check(climate_svc->genesis_step(err), "PlanetClimateService::genesis_step 通过：" + err);
    const double new_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_new0).count();
    std::printf("  planet genesis 耗时：legacy=%.1f ms, new_service=%.1f ms\n", leg_ms, new_ms);

    const IClimateForcingView *cv = static_cast<const IClimateForcingView *>(climate_svc->export_view(CONTRACT_CLIMATE_FORCING));
    check(cv != nullptr, "export_view(CONTRACT_CLIMATE_FORCING) 返回非空 IClimateForcingView");
    check(cv->group_count() == 8000, "新服务生成全部 8000 个岛群");
    check_near(cv->year_days(), legacy->view.cal.year_days, 1e-12, "历法 year_days 一致");
    check_near(cv->day_seconds(), 86400.0, 1e-12, "历法 day_seconds 一致");
    check(cv->seasons() == legacy->view.cal.seasons, "历法 seasons 一致");

    // 1. 垂直大气参数对拍与物理公式校验
    {
        const VerticalAtmosphereSpec v = cv->vertical_atmosphere();
        const auto &lv = legacy->world.planet.vert;
        check(v.present == lv.present, "VerticalAtmosphereSpec.present 一致");
        check_near(v.datum_pressure_atm, lv.datum_pressure_atm, 1e-12, "datum_pressure_atm 一致");
        check_near(v.scale_height_km, lv.scale_height_km, 1e-12, "scale_height_km 一致");
        check_near(v.o2_fraction, lv.o2_fraction, 1e-12, "o2_fraction 一致");
        check_near(v.sea_level_m, lv.sea_level_m, 1e-12, "sea_level_m 一致");
        check_near(v.cloud_base_m, lv.cloud_base_m, 1e-12, "cloud_base_m 一致");
        check_near(v.cloud_top_m, lv.cloud_top_m, 1e-12, "cloud_top_m 一致");
        check_near(v.keel_floor_m, lv.keel_floor_m, 1e-12, "keel_floor_m 一致");
        check_near(v.sea_pressure_atm, lv.sea_pressure_atm, 1e-12, "sea_pressure_atm 一致");
        check_near(v.sea_o2_atm, lv.sea_o2_atm, 1e-12, "sea_o2_atm 一致");
        check_near(v.pressure_atm(1500.0), lv.pressure_atm(1500.0), 1e-12, "pressure_atm(1500m) 一致");
        check_near(v.temperature_at_elevation_c(20.0, 1500.0), 20.0 - v.lapse_c_per_km * 1.5, 1e-12, "零点以上直减温换算");
        check_near(v.temperature_at_elevation_c(20.0, -3000.0), 20.0, 1e-12, "零点以下逆温层取零点温");
    }

    // 2. 全部 8000 岛群气候逐值机器精度对拍（< 1e-9）
    {
        const auto &li = legacy->world.islands;
        const auto &lc = legacy->world.climate;
        const size_t n = li.n();
        double max_lat_err = 0.0, max_lon_err = 0.0, max_h_err = 0.0, max_area_err = 0.0;
        double max_p_err = 0.0, max_pmm_err = 0.0, max_peff_err = 0.0, max_share_err = 0.0;
        double max_td_err = 0.0, max_srd_err = 0.0, max_ts_err = 0.0, max_srs_err = 0.0;
        double max_arab_err = 0.0;
        int river_mismatch = 0;

        for (size_t q = 0; q < n; ++q) {
            GroupClimateSummary gs;
            if (!cv->query_group_summary(static_cast<int64_t>(q), gs)) {
                river_mismatch += 10000;
                break;
            }
            max_lat_err = std::max(max_lat_err, std::abs(gs.lat_deg - li.lat[q]));
            max_lon_err = std::max(max_lon_err, std::abs(gs.lon_deg - li.lon[q]));
            max_h_err = std::max(max_h_err, std::abs(gs.height_m - li.height[q]));
            max_area_err = std::max(max_area_err, std::abs(gs.land_area_km2 - li.area[q]));
            max_p_err = std::max(max_p_err, std::abs(gs.precip_rel - lc.i_precip[q]));
            max_pmm_err = std::max(max_pmm_err, std::abs(gs.precip_mm - lc.i_precip_mm[q]));
            max_peff_err = std::max(max_peff_err, std::abs(gs.precip_eff_mm - lc.i_precip_eff_mm[q]));
            for (int s = 0; s < 4; ++s) {
                max_share_err = std::max(max_share_err,
                        std::abs(gs.precip_share[static_cast<size_t>(s)] - lc.i_precip_share[static_cast<size_t>(s) * n + q]));
            }
            max_td_err = std::max(max_td_err, std::abs(gs.temp_datum_c - lc.i_temp_sea[q]));
            max_srd_err = std::max(max_srd_err, std::abs(gs.season_range_datum_c - lc.i_season_range_sea[q]));
            max_ts_err = std::max(max_ts_err, std::abs(gs.temp_surface_c - lc.i_temp[q]));
            max_srs_err = std::max(max_srs_err, std::abs(gs.season_range_surface_c - lc.i_season_range[q]));
            max_arab_err = std::max(max_arab_err, std::abs(gs.arable_frac_eff - lc.i_arable_frac_eff[q]));
            if (gs.has_river != (lc.i_has_river[q] != 0)) {
                ++river_mismatch;
            }
        }
        const double max_all = std::max({
            max_lat_err, max_lon_err, max_h_err, max_area_err,
            max_p_err, max_pmm_err, max_peff_err, max_share_err,
            max_td_err, max_srd_err, max_ts_err, max_srs_err, max_arab_err
        });
        std::printf("  8000 岛群最大误差：all=%.3e (lat=%.2e lon=%.2e h=%.2e pmm=%.2e share=%.2e t0=%.2e sr0=%.2e arab=%.2e)\n",
                max_all, max_lat_err, max_lon_err, max_h_err, max_pmm_err, max_share_err, max_td_err, max_srd_err, max_arab_err);
        check(max_all < 1e-9, "8000 岛群全部气候字段与 skyisle_core 误差 < 1e-9");
        check(river_mismatch == 0, "8000 岛群 has_river 判定 100% 一致");
    }

    // 3. 岛群 #6068 第 0 年 336 天逐日天气及前一年 antecedent 对拍（误差 < 1e-9）
    constexpr int64_t NODE_6068 = 6068;
    constexpr double RIM_6068 = 698.3;
    climate_svc->set_group_rim_m(NODE_6068, RIM_6068);
    {
        const skyisle::island::WeatherYear leg_y0 = gen_core::group_weather_year(legacy_cfg, 42, int(NODE_6068), RIM_6068, 0);
        const skyisle::island::WeatherYear leg_ym1 = gen_core::group_weather_year(legacy_cfg, 42, int(NODE_6068), RIM_6068, -1);
        const auto new_y0 = climate_svc->get_or_build_weather_year(NODE_6068, 0);
        WeatherYearWithAntecedent new_ant;
        check(new_y0 != nullptr && climate_svc->get_or_build_weather_with_antecedent(NODE_6068, 0, new_ant),
                "#6068 生成第 0 年逐日天气及前一年记忆");
        check(new_y0->weather.precip_mm.size() == 336 && leg_y0.precip_mm.size() == 336, "#6068 第 0 年长度为 336 天");

        double max_p = 0.0, max_t = 0.0, max_ws = 0.0, max_wd = 0.0;
        double max_ap = 0.0, max_at = 0.0;
        int flag_mismatch = 0;
        for (size_t d = 0; d < 336; ++d) {
            max_p = std::max(max_p, std::abs(new_y0->weather.precip_mm[d] - leg_y0.precip_mm[d]));
            max_t = std::max(max_t, std::abs(new_y0->weather.temp_c[d] - leg_y0.temp_c[d]));
            max_ws = std::max(max_ws, std::abs(new_y0->weather.wind_ms[d] - leg_y0.wind_ms[d]));
            max_wd = std::max(max_wd, std::abs(new_y0->weather.wind_from_deg[d] - leg_y0.wind_from_deg[d]));
            max_ap = std::max(max_ap, std::abs(new_ant.antecedent_rain_mm[d] - leg_ym1.precip_mm[d]));
            max_at = std::max(max_at, std::abs(new_ant.antecedent_temp_c[d] - leg_ym1.temp_c[d]));
            if (new_y0->weather.type[d] != leg_y0.type[d] ||
                new_y0->weather.wet[d] != leg_y0.wet[d] ||
                new_y0->weather.snow[d] != leg_y0.snow[d] ||
                new_y0->weather.sailable[d] != leg_y0.sailable[d]) {
                ++flag_mismatch;
            }
        }
        std::printf("  #6068 逐日天气最大误差：precip=%.3e temp=%.3e wind_ms=%.3e wind_deg=%.3e prev_p=%.3e prev_t=%.3e\n",
                max_p, max_t, max_ws, max_wd, max_ap, max_at);
        check(max_p < 1e-9 && max_t < 1e-9 && max_ws < 1e-9 && max_wd < 1e-9 && flag_mismatch == 0,
                "#6068 第 0 年 336 天逐日天气与 gen_core::group_weather_year 完全一致（误差 < 1e-9）");
        check(max_ap < 1e-9 && max_at < 1e-9, "#6068 前一年 antecedent 雨温与 weather:-1 完全一致（误差 < 1e-9）");

        // 梯形雨强重构日积分、海拔直减、负年跨年与风分量校验
        int32_t rain_day = -1, dry_day = -1;
        bool integral_ok = true, wind_vec_ok = true, all_daily_valid = true;
        GroupClimateSummary s6068;
        check(cv->query_group_summary(NODE_6068, s6068), "查询 #6068 气候摘要");
        for (int32_t d = 0; d < 336; ++d) {
            DailyWeatherSample sm;
            if (!cv->sample_daily_weather(NODE_6068, d, 0.5, s6068.height_m, sm) || !sm.valid) {
                all_daily_valid = false;
                continue;
            }
            if (rain_day < 0 && sm.is_raining && sm.precip_mm > 5.0) {
                rain_day = d;
            }
            if (dry_day < 0 && sm.precip_mm == 0.0 && !sm.is_raining) {
                dry_day = d;
            }
            DailyWeatherSample s0, s1;
            cv->sample_daily_weather(NODE_6068, d, 0.0, s6068.height_m, s0);
            cv->sample_daily_weather(NODE_6068, d, 1.0, s6068.height_m, s1);
            const double daily_int = (0.25 * (s0.rain_intensity_mm_h + sm.rain_intensity_mm_h) +
                                      0.25 * (sm.rain_intensity_mm_h + s1.rain_intensity_mm_h)) * 24.0;
            if (std::abs(daily_int - sm.precip_mm) > 1e-9) {
                integral_ok = false;
            }
            if (std::abs(std::hypot(sm.wind_x, sm.wind_z) - sm.wind_speed_ms) > 1e-11) {
                wind_vec_ok = false;
            }
        }
        check(all_daily_valid, "#6068 全部 336 天 sample_daily_weather 均返回有效样本");
        check(integral_ok, "#6068 全部 336 天梯形雨强重构日积分严格等于 precip_mm");
        check(wind_vec_ok, "#6068 全部 336 天风分量 hypot(wind_x, wind_z) == wind_speed_ms");
        check(rain_day >= 0 && dry_day >= 0, "#6068 找到真实无雪雨日（day=" + std::to_string(rain_day) + "）与晴日（day=" + std::to_string(dry_day) + "）");

        DailyWeatherSample hi, lo, neg_d, next_y;
        const double ref_h_m = new_y0->surface_m;
        cv->sample_daily_weather(NODE_6068, rain_day, 0.5, ref_h_m + 1000.0, hi);
        cv->sample_daily_weather(NODE_6068, rain_day, 0.5, -1500.0, lo);
        check_near(hi.temp_c, hi.ref_temp_c - cv->vertical_atmosphere().lapse_c_per_km, 1e-12, "升高 1000m 按直减率降温");
        check_near(lo.temp_c, lo.ref_temp_c + cv->vertical_atmosphere().lapse_c_per_km * (ref_h_m / 1000.0), 1e-12, "负海拔封顶在零点处气温");
        check(cv->sample_daily_weather(NODE_6068, -1, 0.5, s6068.height_m, neg_d) && neg_d.year == -1 && neg_d.day_of_year == 335,
                "负数历日 -1 正确映射到 year=-1, doy=335");
        check(cv->sample_daily_weather(NODE_6068, 336, 0.5, s6068.height_m, next_y) && next_y.year == 1 && next_y.day_of_year == 0,
                "跨年历日 336 正确映射到 year=1, doy=0");

        // 4. 总服务联调：planet_climate + terrain_geology + building_settlement
        auto run_coupled_day = [&](int32_t start_day, double &r_grain_left, double &r_spoiled,
                                   bool &r_edge_connected, double &r_applied_temp) -> bool {
            auto terrain_mod = std::make_shared<ClimateTestTerrainModule>(
                    SyntheticTerrainSurface::make_flat(new_y0->surface_m, 120.0));
            auto settlement_svc = std::make_shared<human::service::BuildingSettlementService>();
            human::service::SettlementGenesisConfig scfg;
            scfg.group_node = int32_t(NODE_6068);
            settlement_svc->set_genesis_config(scfg);
            settlement_svc->set_start_calendar_day(start_day);

            WorldServiceRegistry reg;
            std::string reg_err;
            if (!reg.register_module(settlement_svc, reg_err) ||
                !reg.register_module(terrain_mod, reg_err) ||
                !reg.register_module(climate_svc, reg_err)) {
                return false;
            }
            ResolvedDependencyGraph graph;
            if (!reg.resolve_and_validate(graph, reg_err) || !graph.valid) {
                return false;
            }
            const std::vector<std::string> expected_order = {
                MOD_PLANET_CLIMATE, MOD_TERRAIN_GEOLOGY, MOD_BUILDING_SETTLEMENT
            };
            if (graph.execution_order != expected_order) {
                return false;
            }
            r_edge_connected = false;
            for (const auto &e : graph.edges) {
                if (e.from_module_id == MOD_BUILDING_SETTLEMENT && e.to_module_id == MOD_PLANET_CLIMATE) {
                    r_edge_connected = (!e.required) && e.connected;
                }
            }
            if (!reg.bind_all(reg_err)) {
                return false;
            }
            if (!settlement_svc->has_climate_borrow() || !settlement_svc->has_climate_view()) {
                return false;
            }
            setup_exposed_granary(*settlement_svc, 100.0, 0.5);
            reg.step_runtime_all(86400.0);

            const auto *bin = settlement_svc->buildings().find_facility(9501);
            if (!bin) {
                return false;
            }
            r_grain_left = bin->stock_of("dried_grain");
            r_spoiled = bin->stock_of("spoiled_organic");
            r_applied_temp = settlement_svc->weather().ambient_temp_c;
            return true;
        };

        double rain_grain = 0.0, rain_spoil = 0.0, rain_temp = 0.0;
        bool rain_edge = false;
        check(run_coupled_day(rain_day, rain_grain, rain_spoil, rain_edge, rain_temp),
                "总服务三模块雨日联调执行成功");
        check(rain_edge, "依赖图可选借用边 building_settlement -.-> planet_climate 已自动接通 (connected=true)");
        DailyWeatherSample expected_rain;
        cv->sample_daily_weather(NODE_6068, rain_day, 0.5, new_y0->surface_m, expected_rain);
        check_near(rain_temp, expected_rain.temp_c, 1e-9, "聚落运行期气温由 planet_climate 真实驱动");
        check(rain_spoil > 0.0 && rain_grain < 100.0,
                "破顶粮仓在 planet_climate 真实雨日产生霉变损耗（spoiled=" + std::to_string(rain_spoil) + "）");
        check_near(rain_grain + rain_spoil, 100.0, 1e-9, "雨日霉变质量严格守恒");

        double dry_grain = 0.0, dry_spoil = 0.0, dry_temp = 0.0;
        bool dry_edge = false;
        check(run_coupled_day(dry_day, dry_grain, dry_spoil, dry_edge, dry_temp),
                "总服务三模块晴日对照联调执行成功");
        check(dry_edge && dry_spoil == 0.0 && std::abs(dry_grain - 100.0) < 1e-9,
                "破顶粮仓在 planet_climate 真实晴日零霉变损耗");
    }
}
