// 仅供无 natural.version 的历史行星、实验与游戏包按原顺序复算。新版不构造这些数据。
constexpr int KIND_KNN = 0, KIND_FAR = 1, KIND_EXPEDITION = 2, KIND_FALLBACK = 3;

struct EdgeRec {
    double d;
    int kind;
};

// 无向（弱）连通分量：分量号按最小成员排（graph.weak_components 的并查集总把大根挂到小根下，根 = 最小成员，与边的次序无关）
std::vector<int64_t> weak_components(int64_t n, const std::map<std::pair<int64_t, int64_t>, EdgeRec>& edges, int64_t& n_comp) {
    std::vector<int64_t> parent(n);
    std::iota(parent.begin(), parent.end(), 0);
    auto find = [&](int64_t x) {
        int64_t r = x;
        while (parent[r] != r) r = parent[r];
        while (parent[x] != r) {
            const int64_t nx = parent[x];
            parent[x] = r;
            x = nx;
        }
        return r;
    };
    for (const auto& kv : edges) {
        const int64_t ra = find(kv.first.first), rb = find(kv.first.second);
        if (ra != rb) {
            if (ra < rb) parent[rb] = ra;
            else parent[ra] = rb;
        }
    }
    std::vector<int64_t> label(n, -1), comp(n);
    n_comp = 0;
    for (int64_t i = 0; i < n; ++i) {
        const int64_t r = find(i);
        if (label[r] < 0) label[r] = n_comp++;   // 根 = 最小成员，按 i 升序首次遇到即 np.unique 的次序
        comp[i] = label[r];
    }
    return comp;
}

struct LegacyMask {
    std::vector<uint8_t> d_mask;
    std::vector<double> dg;
    double core = 0, d_mult = 0, arc_r = 0, arc_hw = 0, arc_boost = 0;
    Vec3 g_xyz;

    void init(const Config &cfg, const Planet &p, const Axes &ax, const GInfo &gi, std::vector<uint8_t> &skel) {
        const int H = ax.nlat, W = ax.nlon;
        const size_t M = ax.size();
        const double lon_w = cfg.get("skeleton.d_lon_west"), lon_e = cfg.get("skeleton.d_lon_east");
        const std::vector<double>& dlr = cfg.list("skeleton.d_lat_range");
        const double d_lo = dlr[0] * p.band_scale, d_hi = dlr[1] * p.band_scale;
        const double lon_span = pymod(lon_e - lon_w, 360.0);
        g_xyz = latlon_to_xyz(gi.lat, gi.lon);
        d_mask.resize(M);
        dg.resize(M);
        for (int i = 0; i < H; ++i)
            for (int j = 0; j < W; ++j) {
                const size_t k = static_cast<size_t>(i) * W + j;
                const double la = ax.lats[i], lo = ax.lons[j];
                d_mask[k] = (la >= d_lo && la <= d_hi) && (pymod(lo - lon_w, 360.0) <= lon_span);
                dg[k] = rad2deg(angdist(latlon_to_xyz(la, lo), g_xyz));
                skel[k] = d_mask[k] || (dg[k] < 3.0 * gi.radius_deg);
            }
        core = cfg.get("skeleton.eq_core_halfwidth_deg");
        d_mult = cfg.get("skeleton.d_density_mult");
        arc_r = gi.radius_deg + cfg.get("skeleton.detour_arc_gap_deg");
        arc_hw = cfg.get("skeleton.detour_arc_halfwidth_deg");
        arc_boost = cfg.get("skeleton.detour_arc_boost");
    }

    double adjust(double d, size_t k, double lat, const GInfo &gi) const {
        if (std::fabs(lat) < core) d = 0.0;
        if (d_mask[k]) d *= d_mult;
        if (std::fabs(dg[k] - arc_r) < arc_hw && d_mask[k]) d *= arc_boost;
        if (dg[k] < gi.radius_deg) d = 0.0;
        return d;
    }
};

void legacy_links(const Config &cfg, const Planet &p, const GInfo &gi, Rng &rng, Islands &I,
                  const std::vector<Vec3> &xyz, int k, int kk, const std::vector<int64_t> &idx, const std::vector<double> &dnn) {
    const size_t N = I.n();
    const auto &lat = I.lat, &lon = I.lon;
    const double big = cfg.get("shared.ships.big_days"), days_per_rad = p.radius_km / p.day_range_km;
    const Vec3 g_xyz = latlon_to_xyz(gi.lat, gi.lon);
    // ---------------- 可用地率（R9）
    {
        const std::vector<double>& ar = cfg.list("s03.islands.arable_frac_range");
        const double sig = cfg.get("s03.islands.arable_frac_sigma"), mean = cfg.get("shared.scale.arable_frac_mean");
        I.arable_frac.resize(N);
        for (size_t q = 0; q < N; ++q) I.arable_frac[q] = clip(mean * std::exp(rng.normal(-0.5 * sig * sig, sig)), ar[0], ar[1]);
    }

    // ---------------- 候选边：kNN ∪ 远程（≤ 大船航程）
    std::map<std::pair<int64_t, int64_t>, EdgeRec> edges;
    auto add_edge = [&](int64_t a, int64_t b, double d, int kind) {
        const auto key = a < b ? std::make_pair(a, b) : std::make_pair(b, a);
        auto it = edges.find(key);
        if (it == edges.end()) {
            edges.emplace(key, EdgeRec{d, kind});
        } else if (d < it->second.d - 1e-12 || (std::fabs(d - it->second.d) <= 1e-12 && kind < it->second.kind)) {
            it->second = EdgeRec{d, kind};
        }
    };
    for (size_t q = 0; q < N; ++q)
        for (int m = 0; m < kk; ++m) {
            const double d = dnn[q * kk + m];
            if (d <= big) add_edge(static_cast<int64_t>(q), idx[q * kk + m], d, m < k ? KIND_KNN : KIND_FAR);
        }
    // G 邻域几何弦
    {
        const double reach = gi.radius_deg + cfg.get("skeleton.detour_arc_gap_deg") + cfg.get("skeleton.detour_arc_halfwidth_deg") + 1.0;
        std::vector<int64_t> near_g;
        for (size_t q = 0; q < N; ++q)
            if (rad2deg(angdist(xyz[q], g_xyz)) <= reach) near_g.push_back(static_cast<int64_t>(q));
        if (near_g.size() >= 2)
            for (size_t a = 0; a < near_g.size(); ++a)
                for (size_t b = a + 1; b < near_g.size(); ++b) {
                    const double d = angdist(xyz[near_g[a]], xyz[near_g[b]]) * days_per_rad;
                    if (d <= big) {
                        add_edge(near_g[a], near_g[b], d, KIND_FAR);
                        ++I.n_chord;
                    }
                }
    }
    // 跨赤道远征边
    {
        const double eq_top = p.eq_storm_top;
        std::vector<int64_t> ni, si;
        for (size_t q = 0; q < N; ++q) {
            if (lat[q] > 0 && lat[q] < eq_top + 2.0) ni.push_back(static_cast<int64_t>(q));
            if (lat[q] < 0 && lat[q] > -eq_top - 2.0) si.push_back(static_cast<int64_t>(q));
        }
        if (!ni.empty() && !si.empty()) {
            const size_t ns = si.size();
            std::vector<double> dd(ni.size() * ns);
            for (size_t a = 0; a < ni.size(); ++a)
                for (size_t b = 0; b < ns; ++b) dd[a * ns + b] = angdist(xyz[ni[a]], xyz[si[b]]) * days_per_rad;
            std::vector<size_t> flat(dd.size());
            std::iota(flat.begin(), flat.end(), 0);
            std::stable_sort(flat.begin(), flat.end(), [&](size_t x, size_t y) { return dd[x] < dd[y]; });
            std::vector<double> chosen;
            const double min_sep = cfg.get("s03.islands.expedition_min_lon_sep_deg");
            const int pairs = cfg.geti("s03.islands.expedition_pairs");
            for (size_t f : flat) {
                if (I.n_exp >= pairs) break;
                const int64_t a = ni[f / ns], b = si[f % ns];
                const double lon_mid = lon[a];
                bool ok = true;
                for (double c : chosen)
                    if (!(std::fabs(pymod(lon_mid - c + 180.0, 360.0) - 180.0) >= min_sep)) {
                        ok = false;
                        break;
                    }
                if (ok) {
                    add_edge(a, b, dd[f], KIND_EXPEDITION);
                    chosen.push_back(lon_mid);
                    ++I.n_exp;
                }
            }
        }
    }
    // 连通性回退（原则己）
    while (true) {
        int64_t n_comp = 0;
        const std::vector<int64_t> comp = weak_components(static_cast<int64_t>(N), edges, n_comp);
        if (n_comp == 1) break;
        std::vector<int64_t> sizes(n_comp, 0);
        for (int64_t c : comp) ++sizes[c];
        const int64_t c_small = std::min_element(sizes.begin(), sizes.end()) - sizes.begin();
        std::vector<int64_t> inside, outside;
        for (size_t q = 0; q < N; ++q) (comp[q] == c_small ? inside : outside).push_back(static_cast<int64_t>(q));
        double best = INF;
        int64_t ba = -1, bb = -1;
        for (int64_t a : inside)
            for (int64_t b : outside) {
                const double d = angdist(xyz[a], xyz[b]);
                if (d < best) {
                    best = d;
                    ba = a;
                    bb = b;
                }
            }
        add_edge(ba, bb, best * days_per_rad, KIND_FALLBACK);
        ++I.n_fallback;
    }
    for (const auto& kv : edges) {
        I.src.push_back(kv.first.first);
        I.dst.push_back(kv.first.second);
        I.dist_days.push_back(kv.second.d);
        I.kind.push_back(static_cast<int8_t>(kv.second.kind));
    }
    const double bridge = cfg.get("shared.ships.bridge_days"), small = cfg.get("shared.ships.small_days");
    I.cls.resize(N);
    for (size_t q = 0; q < N; ++q) {
        const double mn = I.mean_nn[q];
        I.cls[q] = static_cast<int8_t>(mn < bridge ? 0 : mn < small ? 1 : mn < big ? 2 : 3);
    }
}
