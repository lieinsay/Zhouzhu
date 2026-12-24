// 仅供历史行星包和旧实验逐位对照。与自然版的毛集水潜力互斥。
    C.window.resize(M);
    for (size_t c = 0; c < M; ++c) C.window[c] = clip(1.0 - 0.85 * C.storm[c] - 0.004 * tilt * gauss(ae[c], mid_c, 12.0), 0.03, 1.0);
    C.i_window.resize(N);
    C.i_catch.resize(N);
    C.i_has_river.resize(N);
    C.i_river_size.resize(N);
    for (size_t q = 0; q < N; ++q) C.i_window[q] = grid_interp(C.window, G, isl.lat[q], isl.lon[q]);
    const double rma = cfg.get("s04.climate.river_main_area_km2"), rh = cfg.get("s04.climate.river_height_m"),
                 rmm = cfg.get("s04.climate.river_min_mm");
    // 降水线（A3）：生长季按零点口径的季温（和 ⑦ 的谷物门槛同一个口径；用岛上口径的话高度会经可耕率漏进 ⑨，犯原则乙）
    const std::vector<double>& gt = cfg.list("s04.climate.grow_temp_c");
    const double kd = cfg.get("s04.climate.dormant_rain_eff");
    C.i_precip_eff_mm.resize(N);
    C.i_arable_frac_eff.resize(N);
    for (size_t q = 0; q < N; ++q) {
        C.i_catch[q] = f32(isl.arable_frac[q]) * f32(isl.area[q]) * C.i_precip[q];
        const double ma = f32(isl.main_area[q]);
        C.i_has_river[q] = (ma >= rma) && (f32(isl.height[q]) >= rh) && (C.i_precip_mm[q] >= rmm);
        C.i_river_size[q] = C.i_has_river[q] ? ma * C.i_precip[q] : 0.0;
    }
    const double bonus = cfg.get("s04.climate.river_capacity_bonus");
    if (bonus > 0) {
        std::vector<double> rs;
        for (size_t q = 0; q < N; ++q)
            if (C.i_has_river[q]) rs.push_back(C.i_river_size[q]);
        if (!rs.empty()) {
            const double med = np_median(rs);
            for (size_t q = 0; q < N; ++q) C.i_catch[q] = C.i_catch[q] * (1.0 + bonus * C.i_river_size[q] / med);
        }
    }
    for (size_t q = 0; q < N; ++q) {
        // 有效雨 = Σ 各季的雨 × (休眠季的折扣 + (1 − 折扣) × 该季的生长度)：休眠季的雨存进土里、雪里，只算一部分
        const double la = isl.lat[q], lag_i = grid_interp(lag, G, la, isl.lon[q]);
        double eff = 0.0;
        for (int k = 0; k < n_s; ++k) {
            const double ph = 2.0 * PI * ((k + 0.5) * dps - offset) / ydays;
            const double Ts = C.i_temp_sea[q] + (la >= 0 ? 1.0 : -1.0) * 0.5 * C.i_season_range_sea[q] * std::cos(ph - lag_i);
            const double g = clip((Ts - gt[0]) / (gt[1] - gt[0]), 0.0, 1.0);
            eff += C.i_precip_share[static_cast<size_t>(k) * N + q] * (kd + (1.0 - kd) * g);
        }
        C.i_precip_eff_mm[q] = C.i_precip_mm[q] * eff;
        C.i_arable_frac_eff[q] = f32(isl.arable_frac[q]) * rain_line(C.i_precip_eff_mm[q], cfg);
    }
