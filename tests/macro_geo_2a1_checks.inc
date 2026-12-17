// 独立运行 macro_geo_2a1。实岛的探针只由当前 ZIB1 的格网、河站和腔体路径确定。
namespace macro_geo_checks {
namespace ib = skyisle::island;
using Body = ib::IslandBody3D;
using Edits = MacroTerrainEdits;
using Bed = swe::IslandBedSampler;
using Key = swe::TileKey;

struct Island {
    std::shared_ptr<const Body> body;
    std::shared_ptr<const IslandBodySnapshot> opening;
    uint64_t version;
    MacroTerrainIdentity id;
    TileLayout layout;

    Island() {
        const std::string root = std::string(ZHOUZHU_SOURCE_DIR) + "/build/island-body-6068-hydro2/game/groups/6068/";
        const auto path = root + "watershed/";
        const auto zib = read_bytes(path + "island-1.zib"), terrain = read_bytes(root + "terrain.bin");
        GenConfig cfg;
        WorldGrid grid;
        std::string error;
        if (!parse_gen_config(read_bytes(path + "config.tsv"), cfg, error) ||
            !parse_world_grid(reinterpret_cast<const uint8_t *>(terrain.data()), terrain.size(), grid, error))
            throw std::runtime_error(error);
        layout = TileLayout(grid);
        const ib::HydroIdentity expected{42, 6068, 1, cfg.island_sha1, 85, 27000.};
        auto source = gen_export::read_hydro_source(expected, zib, read_bytes(path + "weather.bin"));
        body = std::make_shared<const Body>(std::move(source.body));
        opening = solve_island_body_snapshot(body, source.weather, expected.start_day + expected.start_seconds / 86400.);
        version = Bed::archive_version(zib);
        id = {body->seed, body->node_id, body->island_id, source.zib_sha256};
        std::printf("  hydro2 zib=%zu sha256=%s cavities=%zu\n", zib.size(), id.zib_sha256.c_str(), body->cavities.size());
    }
};

struct Point {
    double x, z, y;
    MacroBounds box(double radius) const { return {x - radius, z - radius, x + radius, z + radius}; }
};
double snap(double m) { return 2 * std::floor(m / 2) + 1; }

Point valley(const Island &a) {
    // 选能在单块内隔离实验、离海岸一整块以上的最低有水河站。水情固定为真实开局。
    Point p{0, 0, std::numeric_limits<double>::infinity()};
    for (const auto &r : a.body->reaches) for (const auto &st : r.stations) {
        const double x = snap(st.x), z = snap(st.z);
        const auto key = Key::at(x, z);
        if (std::abs(x - key.west() - 256) > 96 || std::abs(z - key.north() - 256) > 96) continue;
        const auto sf = a.body->sample_surface(x, z);
        if (sf.land && sf.coast_dist_m > 768 && sf.ground_y < p.y && (sf.zone == 1 || sf.zone == 3) &&
            island_body_water_at(*a.opening, x, z, sf, sf.ground_y).depth > 0)
            p = {x, z, sf.ground_y};
    }
    if (!std::isfinite(p.y)) throw std::runtime_error("no inland wet station");
    return p;
}

// 独立保留改动前的床面映射，防止两个新采样器互相自证。
double original_n(uint8_t mat, uint8_t zone) {
    if (mat == ib::SUB_TALUS) return .055;
    if (zone == 1) return .040;
    if (mat == ib::SUB_ALLUVIUM) return .035;
    if (mat == ib::SUB_REGOLITH) return .030;
    return .040;
}

void baseline(const Island &a, Point p) {
    const auto &b = *a.body;
    auto empty = std::make_shared<const Edits>();
    auto first = std::make_shared<const Edits>(empty->cut_bowl(b, p.x, p.z, 96, 2));
    const Bed natural(a.body, a.version), blank(a.body, a.version, empty), old(a.body, a.version, first);
    int inland = 0, bank = 0, channel = 0, sea = 0, mismatch = 0;
    auto compare = [&](double x, double z) {
        if (first->bounds().contains(x, z)) return;
        const auto sf = b.sample_surface(x, z);
        auto take = [](int &count, int cap) {
            if (count >= cap) return false;
            ++count;
            return true;
        };
        const bool selected = !sf.land ? take(sea, 128) : sf.zone == 1 ? take(channel, 512) :
                              sf.coast_dist_m < b.spacing_m ? take(bank, 512) : take(inland, 1536);
        if (!selected) return;
        for (const auto *e : {static_cast<const Edits *>(nullptr), empty.get(), first.get()}) {
            const auto c = MacroGeology::resolve(b, e, x, z);
            mismatch += c.edited || c.through_void || c.exposed_cavity || c.valid_land != sf.land ||
                        c.top_y != sf.ground_y || c.bottom_y != sf.bottom_y || c.surface_mat != sf.surface_mat ||
                        c.bedrock_lith != sf.bedrock_lith || c.top_cut_m != 0 || c.bottom_cut_m != 0;
        }
        for (const Bed *bed : {&natural, &blank, &old}) {
            const auto h = bed->sample(x, z);
            mismatch += h.valid_land != sf.land || h.through_void || h.holds_water() != sf.land ||
                h.bed_y != sf.ground_y || h.surface_mat != sf.surface_mat ||
                h.infiltration_m_s != (sf.land ? ib::subsurface_mat_ksat_m_day(sf.surface_mat) / 86400. : 0.) ||
                h.manning_n != (sf.land ? original_n(sf.surface_mat, sf.zone) : 0.) ||
                h.blocked.west || h.blocked.east || h.blocked.north || h.blocked.south || h.channel.has_value();
        }
    };
    for (const auto &r : b.reaches) for (const auto &s : r.stations) {
        if (channel < 512) compare(s.x, s.z);
    }
    const int n = b.rows * b.cols;
    int stride = b.cols + 1;
    while (std::gcd(stride, n) != 1) ++stride;
    for (int i = 0, k = 0; i < n && (bank < 512 || inland < 1536 || sea < 128); ++i, k = (k + stride) % n)
        compare(b.x0_m + k % b.cols * b.spacing_m, b.z0_m + k / b.cols * b.spacing_m);
    check(inland + bank + channel >= 2000 && bank && channel && sea && !mismatch, "空账及框外陆地河谷岸缘逐字段零偏差");

    const auto saved = old.sample(p.x, p.z);
    auto second = first->cut_top(b, p.box(8), p.y - 5);
    const auto restore = second.cleared(p.box(100));
    const auto clear = second.cleared();
    check(first->revision() == 1 && second.revision() == 2 && clear.revision() == 3 &&
          saved.bed_y == p.y - 2 && old.sample(p.x, p.z).bed_y == saved.bed_y &&
          second.at(p.x, p.z)->top_m == p.y - 5 && second.cut_top(b, p.box(8), p.y - 4).revision() == 2 &&
          restore.empty() && clear.empty() && !restore.page_bytes() && !clear.page_bytes() &&
          blank.terrain_version() == natural.terrain_version() && old.terrain_version() != a.version &&
          Bed(a.body, a.version, std::make_shared<const Edits>(clear)).terrain_version() == a.version,
          "新笔只改新快照，浅切无效，区域和全岛恢复回收页并还原天然版本");
    int shared = 0, changed = 0;
    first->visit(first->bounds(), [&](double x, double z, const MacroEdit &c) {
        if (&c == second.at(x, z)) ++shared;
        else ++changed;
    });
    check(shared && changed && first->at(p.x, p.z) != second.at(p.x, p.z), "旧页继续共享，改写页已隔离");
    const auto cleared = second.cleared(p.box(8));
    const auto untouched = MacroGeology::resolve(b, &cleared, p.x, p.z);
    check(cleared.bounds().contains(p.x, p.z) && !cleared.at(p.x, p.z) && !untouched.edited && untouched.top_y == p.y,
          "外包框内局部清除后返回天然柱");
    std::printf("  baseline inland=%d channel=%d shore=%d sea=%d mismatches=%d COW shared=%d copied=%d reset=%zu/%zu B\n",
                inland, channel, bank, sea, mismatch, shared, changed, restore.page_bytes(), clear.page_bytes());
}

void seams(const Island &a, Point p) {
    const auto &b = *a.body;
    // 同一内陆河站所在水块的西边，恰好只写边界一侧的 2×2 格，负 Z 仍向下取整。
    const auto key = Key::at(p.x, p.z);
    const double west = key.west(), north = 64. * std::floor(p.z / 64.) + 32.;
    const MacroBounds strip{west, north, west + 4, north + 4};
    const auto one = std::make_shared<const Edits>(Edits{}.cut_top(b, strip, 1.));
    const auto two = std::make_shared<const Edits>(Edits{}.cut_top(b, strip, -1.));
    const auto impact = MacroGeology::affected(b, *one, strip, a.layout);
    const std::set<Key> expected{key, swe::neighbor(key, swe::Side::west)};
    check(one->at(west, north) && !one->at(west - .001, north) && !one->at(west + 4, north) &&
          impact.water_tiles == expected && one->revision() == two->revision() &&
          Bed(a.body, a.version, one).terrain_version() != Bed(a.body, a.version, two).terrain_version(),
          "边界单侧编辑使相邻水块失效，同一版次的不同切面不共用表");
}

bool cave(uint8_t mat) { return mat == ib::SUB_CAVE_AIR || mat == ib::SUB_CAVE_WATER; }

struct Probes {
    std::map<uint8_t, Point> material;
    std::map<int, Point> openings;
    explicit Probes(const Body &b) {
        auto record = [&](double x, double z, double y) {
            const auto g = b.sample_geology_3d(x, y - MacroGeology::probe_m, z);
            if (g.inside_island && !cave(g.mat)) material.emplace(g.mat, Point{x, z, y});
            return g;
        };
        // 穿过控制格柱，离散扫描沉积盖层，深部按地层分界取各段内部，再用点查询验明。
        for (int k = 0; k < b.rows * b.cols && material.size() < 8; ++k) {
            if (b.ctrl_coast_m[k] < b.spacing_m) continue;
            const double x = snap(b.x0_m + (k % b.cols) * b.spacing_m);
            const double z = snap(b.z0_m + (k / b.cols) * b.spacing_m);
            const auto sf = b.sample_surface(x, z);
            if (!sf.land) continue;
            if (sf.soil_m > .01 && (!material.count(ib::SUB_REGOLITH) ||
                (!material.count(ib::SUB_TALUS) && sf.talus_m > .1 && sf.slope_deg > 24)))
                record(x, z, sf.ground_y - .005);
            const auto &s = b.strat;
            const double sed = sf.strat_top_y - s.t_sed * s.scale, gab = sed - s.t_gab * s.scale;
            if (!material.count(ib::SUB_MARL) || !material.count(ib::SUB_LIMESTONE)) {
                const double dz = .5 * std::min(s.bed_lime, s.bed_marl) * s.scale;
                if (!(dz > 0)) throw std::runtime_error("invalid stratigraphy");
                for (double y = sf.rock_y - .5; y > std::max(sed, sf.skel_top_y); y -= dz) {
                    record(x, z, y);
                    if (material.count(ib::SUB_MARL) && material.count(ib::SUB_LIMESTONE)) break;
                }
            }
            auto layer = [&](uint8_t mat, double top, double bottom) {
                top = std::min(top, sf.rock_y);
                bottom = std::max({bottom, sf.bottom_y, VerticalDatum::ISLAND_BOTTOM_MIN_Y});
                if (top > bottom + 1 && !material.count(mat)) record(x, z, .5 * (top + bottom));
            };
            layer(ib::SUB_GABBRO, sed, std::max(gab, sf.skel_top_y));
            layer(ib::SUB_SERPENTINITE, gab, sf.skel_top_y);
            layer(ib::SUB_PUMICE, sf.skel_top_y, sf.bottom_y);
        }
        for (const auto &r : b.reaches) for (const auto &st : r.stations) {
            if (material.count(ib::SUB_ALLUVIUM)) break;
            const double x = snap(st.x), z = snap(st.z);
            const auto sf = b.sample_surface(x, z);
            if (sf.land && sf.alluvium_m > .05) record(x, z, sf.rock_y + .5 * sf.alluvium_m);
        }
        for (const auto &c : b.cavities) for (const auto &n : c.nodes) {
            if (openings.count(c.kind) && (c.kind != 1 || material.count(ib::SUB_ORE_VEIN))) break;
            const double x = snap(n.x), z = snap(n.z);
            const auto sf = b.sample_surface(x, z);
            if (!sf.land || n.y >= sf.ground_y - .2 || n.y <= std::max(sf.bottom_y, VerticalDatum::ISLAND_BOTTOM_MIN_Y) + .2)
                continue;
            const auto g = record(x, z, n.y);
            if (cave(g.mat) && g.cavity_id == c.id && cave(b.sample_geology_3d(x, n.y - .1, z).mat) &&
                cave(b.sample_geology_3d(x, n.y + .1, z).mat))
                openings.emplace(c.kind, Point{x, z, n.y});
        }
    }
};

void exposures(const Island &a, const Probes &probes) {
    const auto &b = *a.body;
    for (int mat = ib::SUB_ALLUVIUM; mat <= ib::SUB_PUMICE; ++mat) {
        check(probes.material.count(uint8_t(mat)) == 1, std::string("实岛柱扫描 ") + ib::subsurface_mat_name(uint8_t(mat)));
    }
    for (const auto &[mat, p] : probes.material) {
        const auto sf = b.sample_surface(p.x, p.z);
        const double y = p.y - MacroGeology::probe_m;
        const auto g = b.sample_geology_3d(p.x, y, p.z);
        const auto lith = y > sf.rock_y ? sf.bedrock_lith : ib::lith_at(y, sf.strat_top_y, sf.skel_top_y, b.strat);
        const auto pass = Edits{}.cut_top(b, p.box(64), .5 * (p.y + sf.ground_y));
        const auto edits = std::make_shared<const Edits>(pass.cut_top(b, p.box(64), p.y));
        const auto c = MacroGeology::resolve(b, edits.get(), p.x, p.z);
        const auto h = Bed(a.body, a.version, edits).sample(p.x, p.z);
        check(c.edited && c.valid_land && !c.through_void && !c.exposed_cavity && c.sampled_geology &&
              c.top_y == p.y && c.top_cut_m == sf.ground_y - p.y && c.surface_mat == mat && mat == g.mat &&
              c.bedrock_lith == lith && c.ksat_m_day == g.ksat_m_day && c.tensile_mpa == g.tensile_mpa &&
              c.repose_deg == g.repose_deg && c.manning_n == original_n(mat, sf.zone) && h.holds_water() &&
              h.bed_y == p.y && h.manning_n == c.manning_n && h.surface_mat == mat &&
              h.infiltration_m_s == g.ksat_m_day / 86400., "两级截岭后岩性、力学、渗透和糙率同源");
        std::printf("  mat=%s x=%.1f z=%.1f top=%.9f cut=%.9f lith=%d tensile=%.8g repose=%.8g ksat=%.9g n=%.3f\n",
            ib::subsurface_mat_name(mat), p.x, p.z, c.top_y, c.top_cut_m, c.bedrock_lith,
            c.tensile_mpa, c.repose_deg, c.ksat_m_day, c.manning_n);
    }
}

void caves(const Island &a, const Probes &probes) {
    const auto &b = *a.body;
    check(probes.openings.size() == 3, "扫描到岩溶、裂隙晶洞和浮石空腔");
    for (const auto &[kind, p] : probes.openings) {
        auto probe = [&](double y) { return b.sample_geology_3d(p.x, y, p.z); };
        const auto hit = probe(p.y - MacroGeology::probe_m);
        const auto cut = Edits{}.cut_top(b, p.box(1), p.y);
        const auto c = MacroGeology::resolve(b, &cut, p.x, p.z);
        // 独立以 2.5 cm 间隔括住洞底，再由源查询收敛到双精度。
        double hi = p.y;
        bool water = false;
        while (hi > hit.bottom_y && cave(probe(hi).mat)) {
            water |= probe(hi).mat == ib::SUB_CAVE_WATER;
            hi -= .025;
        }
        double lo = hi;
        hi += .025;
        for (int j = 0; j < 40; ++j) {
            const double mid = .5 * (lo + hi);
            if (cave(probe(mid).mat)) hi = mid;
            else lo = mid;
        }
        const auto below = probe(c.top_y - .05);
        check(c.valid_land && c.exposed_cavity && c.cavity_id == hit.cavity_id && c.cavity_kind == kind &&
              c.top_y < p.y && std::abs(c.top_y - lo) <= .001 && cave(probe(c.top_y + .05).mat) &&
              below.inside_island && !cave(below.mat) && !cave(c.surface_mat) && c.surface_mat == probe(c.top_y - MacroGeology::probe_m).mat &&
              (!water || c.cavity_water_hit), "洞内削顶落在真实底板，上空下实且识别洞水");
        const auto through = cut.raise_bottom(b, p.box(1), (lo + p.y) * .5);
        const auto v = MacroGeology::resolve(b, &through, p.x, p.z);
        check(!v.valid_land && v.through_void && v.exposed_cavity && v.cavity_id == hit.cavity_id &&
              v.cavity_kind == kind && v.top_y == v.bottom_y && v.bottom_y < p.y, "抬底到腔内，未相交的切面也贯通云海");
        const auto thin = cut.raise_bottom(b, p.box(1), lo - .5 * MacroGeology::probe_m);
        const auto sheet = MacroGeology::resolve(b, &thin, p.x, p.z);
        check(sheet.valid_land && !sheet.through_void && sheet.top_y > sheet.bottom_y &&
              sheet.top_y - sheet.bottom_y <= MacroGeology::probe_m && !cave(sheet.surface_mat),
              "剩余薄层不足常规探深仍采到实体");
        const auto impact = MacroGeology::affected(b, cut, cut.bounds(), a.layout);
        check(impact.leaves.count(a.layout.leaf_at(p.x, p.z)) && impact.water_tiles.count(Key::at(p.x, p.z)) &&
              impact.cavity_ids == std::set<int>{hit.cavity_id}, "区域查询定位真实叶块、水块、洞号");
        std::printf("  cavity kind=%d id=%d x=%.1f z=%.1f candidate=%.9f floor=%.9f reference=%.9f error_m=%.10g above=%d below=%d water=%d raised=%.9f through=%d\n",
            kind, c.cavity_id, p.x, p.z, p.y, c.top_y, lo, std::abs(c.top_y - lo), probe(c.top_y + .05).mat,
            below.mat, c.cavity_water_hit, v.bottom_y, v.through_void);
    }
}

std::shared_ptr<const Body> flat_body() {
    auto b = std::make_shared<Body>();
    b->rows = b->cols = 12;
    b->x0_m = b->z0_m = -300;
    b->alluvial_banks = true;
    b->rim_m = b->peak_m = 1000;
    b->ctrl_coast_m.assign(144, 500);
    b->ctrl_rock_m.assign(144, 1000);
    b->ctrl_soil_m.assign(144, 1);
    b->ctrl_alluvium_m.assign(144, 0);
    b->ctrl_strat_top_m.assign(144, 1000);
    b->ctrl_skel_top_m.assign(144, 500);
    b->ctrl_wt_m.assign(144, 990);
    b->ctrl_runoff_mm.assign(144, 600);
    b->rebuild_spatial_index();
    return b;
}

void drainage(const std::shared_ptr<const Body> &body, Point center, uint64_t version, const IslandBodySnapshot *opening) {
    // 同一 128 m 平底切槽，中心 8 m 方孔。实岛把开局原有水深移交到剩余柱上，
    // 无供水、无泵、无外界补给，审计从凿穿后开始，不将被移除柱的原库存算成外排。
    const auto basin = center.box(64), hole = center.box(4);
    const auto key = Key::at(center.x, center.z);
    double floor = std::numeric_limits<double>::infinity();
    for (double z = basin.north + 1; z < basin.south; z += 2)
        for (double x = basin.west + 1; x < basin.east; x += 2)
            floor = std::min(floor, body->sample_surface(x, z).ground_y);
    floor -= 1;
    auto cut = std::make_shared<const Edits>(Edits{}.cut_top(*body, basin, floor));
    auto through = std::make_shared<const Edits>(cut->punch(*body, hole));
    auto bed = std::make_shared<const Bed>(body, version, through);
    auto before = std::make_shared<const Bed>(body, version, cut);
    const auto initial = [&](double x, double z, const DynamicBedSample &) {
        if (!basin.contains(x, z)) return 0.;
        if (!opening) return 1.;
        const auto sf = body->sample_surface(x, z);
        return island_body_water_at(*opening, x, z, sf, sf.ground_y).depth;
    };
    const swe::Grid grid{64, 64, 2., basin.west, basin.north};
    swe::Solver fine(grid, *bed, [&](double x, double z, const DynamicBedSample &s) {
        return swe::State{initial(x, z, s)};
    });
    const swe::HydraulicTable table(*bed, {4, 4, 32., basin.west, basin.north});
    int holes = 0, faces = 0;
    bool valid = true;
    for (int k = 0; k < 64 * 64; ++k) {
        const auto &s = fine.bed()[k];
        const bool punched = hole.contains(basin.west + (k % 64) * 2 + 1, basin.north + (k / 64) * 2 + 1);
        valid &= s.through_void == punched && s.holds_water() == !punched && s.valid_land == !punched &&
                 (table.sites()[k].zone < 0) == punched && (punched || s.bed_y == floor);
        if (punched) ++holes;
    }
    for (const auto &link : table.links()) if (link.a < 0 || link.b < 0) faces += int(link.profile.bands().size());
    check(valid && holes == 16 && faces == 16 && table.terrain_version() == fine.terrain_version() &&
          fine.terrain_version() == bed->terrain_version(), "贯穿格不存水，水力表只有洞边十六个开放细面");

    double fine_error = 0, edge = 0, edge_error = 0;
    const auto &f = fine.audit();
    for (int i = 0; i < 16; ++i) {
        const double dt = fine.step(.1);
        for (int k = 0; k < 64 * 64; ++k) {
            const auto &s = fine.cells()[k];
            valid &= std::isfinite(s.h) && std::isfinite(s.hu) && std::isfinite(s.hv) && s.h >= 0;
            if (fine.bed()[k].through_void) valid &= s.h == 0 && s.hu == 0 && s.hv == 0;
            const auto &q = fine.discharges()[k];
            const bool v = fine.bed()[k].through_void;
            if (k % 64 != 63) edge += dt * q.east * (fine.bed()[k + 1].through_void - v);
            if (k / 64 != 63) edge += dt * q.south * (fine.bed()[k + 64].through_void - v);
        }
        valid &= dt > 0 && std::isfinite(f.residual_m3());
        fine_error = std::max(fine_error, f.residual_m3() / std::max(1., f.initial_m3));
        edge_error = std::max(edge_error, std::abs(edge - f.boundary_out_m3) / std::max(1., f.boundary_out_m3));
    }
    check(valid && f.boundary_out_m3 > 0 && !f.negative_depth_events && !f.nan_inf_events && f.clamped_volume_m3 == 0 &&
          fine_error <= 1.e-12 && edge_error <= 1.e-12, "精细 SWE 逐步逐面复算，只有洞壁向外排水");

    JobPool pool;
    pool.start(2);
    constexpr size_t budget = 128ull << 20;
    const swe::MacroTerrain terrain{bed, {}, initial};
    swe::MacroTileCache cache(terrain, pool, budget);
    auto stale = std::make_shared<const swe::MacroTile>(swe::MacroTerrain{before}, key);
    bool rejected = false;
    try { cache.adopt(key, stale); } catch (const std::logic_error &) { rejected = true; }
    check(rejected && !cache.find(key) && stale->terrain_version() == before->terrain_version() &&
          before->terrain_version() != version && before->terrain_version() != bed->terrain_version() &&
          before->sample(center.x, center.z).holds_water(), "凿穿换版后旧表确被缓存拒绝，原采样器保持可用");
    swe::TiledMacroWater macro(terrain, pool, budget, 0.);
    macro.load(key);
    const auto &m = macro.audit();
    double macro_error = 0, outlets_error = 0, coarse_out = 0;
    valid = std::abs(f.initial_m3 - m.initial_m3) <= 1.e-12 * std::max(1., f.initial_m3);
    for (int i = 0; i < 12; ++i) {
        if (i == 8) {
            coarse_out = m.rim_outflow_m3;
            macro.activate(key.west(), key.north());
        }
        const auto s = macro.step(.1);
        if (!(s.dt > 0) || s.waiting_for_tiles) throw std::runtime_error("unexpected tile boundary");
        double drained = 0;
        for (const auto &o : macro.outlets()) {
            if (o.volume_m3 == 0) continue;
            valid &= hole.contains(o.x + o.nx, o.z + o.nz) && !hole.contains(o.x - o.nx, o.z - o.nz);
            drained += o.volume_m3;
        }
        for (double z = hole.north + 1; z < hole.south; z += 2) for (double x = hole.west + 1; x < hole.east; x += 2) {
            valid &= !macro.read(x, z) && macro.tile(key)->zone_at(x, z) == -1;
            if (const auto *patch = macro.fine()) {
                const int k = int((z - key.north()) / 2) * 256 + int((x - key.west()) / 2);
                valid &= patch->cells()[k].h == 0;
            }
        }
        valid &= std::isfinite(m.residual_m3()) && std::isfinite(drained);
        macro_error = std::max(macro_error, m.residual_m3() / std::max(1., m.initial_m3));
        outlets_error = std::max(outlets_error, std::abs(m.rim_outflow_m3 - drained) / std::max(1., m.rim_outflow_m3));
    }
    check(valid && coarse_out > 0 && m.rim_outflow_m3 > coarse_out && !m.negative_volume_events && !m.nan_inf_events &&
          m.clamped_volume_m3 == 0 && macro_error <= 1.e-12 && outlets_error <= 1.e-12,
          "分块宏观及精细接管全过程洞内无库存、洞边水量与外排总账严格闭合");
    std::printf("  SWE %s x=%.1f z=%.1f floor=%.6f initial=%.12g holes=%d faces=%d stale_rejected=%d "
                "fine_t=%.8g fine_out=%.12g residual=%.12g edge_error=%.12g neg=%llu nan=%llu clamp=%.6g "
                "macro_t=%.8g coarse_out=%.12g rim_out=%.12g residual=%.12g outlets_error=%.12g neg=%llu nan=%llu clamp=%.6g\n",
                opening ? "hydro2" : "synthetic", center.x, center.z, floor, f.initial_m3, holes, faces, rejected,
                f.elapsed_s, f.boundary_out_m3, fine_error, edge_error, f.negative_depth_events, f.nan_inf_events, f.clamped_volume_m3,
                m.elapsed_s, coarse_out, m.rim_outflow_m3, macro_error, outlets_error, m.negative_volume_events, m.nan_inf_events, m.clamped_volume_m3);
}

void persistence(const Island &a, Point p) {
    const auto &b = *a.body;
    const auto sf = b.sample_surface(p.x, p.z);
    const double bottom = sf.bottom_y + 1;
    const auto raised = Edits{}.raise_bottom(b, p.box(16), bottom);
    const auto r = MacroGeology::resolve(b, &raised, p.x, p.z);
    const auto equal = raised.cut_top(b, p.box(1), bottom);
    const auto e = MacroGeology::resolve(b, &equal, p.x, p.z);
    check(r.edited && r.valid_land && r.top_y == sf.ground_y && r.bottom_y == bottom && r.bottom_cut_m == 1 &&
          e.through_void && !e.valid_land && e.bottom_y == e.top_y, "仅抬底及上下切面恰好相交");
    const auto edits = raised.cut_bowl(b, p.x, p.z, 76, 5).punch(b, p.box(6));
    const auto saved = edits.encode(a.id);
    Edits loaded;
    std::string error;
    if (!Edits::decode(saved, a.id, loaded, error)) throw std::runtime_error(error);
    const auto area = edits.bounds(), box = loaded.bounds();
    int active = 0, mismatch = 0;
    for (double z = area.north + 1; z < area.south; z += 2) for (double x = area.west + 1; x < area.east; x += 2) {
        auto l = edits.at(x, z), h = loaded.at(x, z);
        active += l != nullptr;
        mismatch += bool(l) != bool(h) || (l && h && !(*l == *h));
    }
    check(!mismatch && active && area.west == box.west && area.north == box.north &&
          area.south == box.south && area.east == box.east && edits.chunk_count() == loaded.chunk_count() &&
          edits.revision() == loaded.revision() && loaded.fingerprint() == edits.fingerprint() &&
          loaded.encode(a.id) == saved && Bed(a.body, a.version, std::make_shared<const Edits>(loaded)).terrain_version() ==
          Bed(a.body, a.version, std::make_shared<const Edits>(edits)).terrain_version(),
          "稀疏改地往返逐格逐位一致，重建边界、版本和索引");
    const auto impact = MacroGeology::affected(b, loaded, area, a.layout);
    check(impact.leaves.size() > 1 && impact.water_tiles.count(Key::at(p.x, p.z)) &&
          MacroGeology::affected(b, loaded, {area.east, area.north, area.east + 2, area.south}, a.layout).leaves.empty(),
          "跨叶影响集与半开边界裁剪");

    // 单个双面格的 ZMTE v1，身份止于 92，基准、版次、页数后为页键和第一个游程。
    const auto one = Edits{}.cut_top(b, p.box(1), p.y - 1).raise_bottom(b, p.box(1), bottom).encode(a.id);
    if (one.size() != 147) throw std::runtime_error("unexpected ZMTE fixture size");
    auto write = [](std::string &s, size_t offset, uint64_t n, int len) {
        for (int i = 0; i < len; ++i) s.at(offset + i) = char((n >> (8 * i)) & 255);
    };
    int cases = 0, rejected = 0;
    auto bad = [&](std::string s, const char *name, bool seal = true) {
        ++cases;
        if (seal) write(s, s.size() - 4, swe::water_crc32(std::string_view(s).substr(0, s.size() - 4)), 4);
        error.clear();
        const bool ok = !Edits::decode(s, a.id, loaded, error) && !error.empty() && loaded.encode(a.id) == saved;
        rejected += ok;
        check(ok, std::string("拒绝坏档且原账不动 ") + name);
    };
    auto field = [&](int pos, uint64_t value, int n, const char *name) {
        auto s = one;
        write(s, pos, value, n);
        bad(s, name);
    };
    field(0, 0, 1, "magic");
    field(4, 2, 4, "version");
    bad(one.substr(0, 18), "short header", false);
    bad(one.substr(0, one.size() - 1), "truncated bottom");
    auto corrupt = one;
    corrupt.back() ^= 1;
    bad(corrupt, "CRC", false);
    for (int pos : {8, 16, 24, 28}) {
        auto s = one;
        s[pos] = s[pos] == '0' ? '1' : '0';
        bad(s, "seed/node/island/sha");
    }
    field(92, 0, 8, "datum");
    field(100, 0, 8, "zero revision");
    field(100, UINT64_MAX, 8, "overflow revision");
    field(108, UINT32_MAX, 4, "page count");
    field(112, INT32_MAX, 4, "page address");
    field(120, 0, 2, "empty page");
    field(122, 1024, 2, "cell index");
    field(124, 0, 2, "zero run");
    field(124, 1025, 2, "run length");
    field(126, 0, 1, "missing planes");
    field(126, 4, 1, "unknown flags");
    field(127, 0x7ff8000000000000ULL, 8, "NaN");
    field(135, 0x7ff0000000000000ULL, 8, "Inf");
    auto duplicate = one;
    duplicate.insert(143, one.substr(112, 31));
    write(duplicate, 108, 2, 4);
    bad(duplicate, "duplicate page");
    auto overlap = one;
    overlap.insert(143, one.substr(122, 21));
    write(overlap, 120, 2, 2);
    bad(overlap, "overlap");
    bad(one + "!", "trailing data");
    std::printf("  ZMTE bytes=%zu pages=%zu cells=%d revision=%llu mismatch=%d rejected=%d/%d leaves=%zu water_tiles=%zu\n",
                saved.size(), edits.chunk_count(), active, edits.revision(), mismatch, rejected, cases,
                impact.leaves.size(), impact.water_tiles.size());
}
} // namespace macro_geo_checks

void test_macro_geo_2a1() try {
    using namespace macro_geo_checks;
    std::puts("macro_geo_2a1");
    const Island a;
    const auto p = valley(a);
    baseline(a, p);
    seams(a, p);
    const Probes probes(*a.body);
    exposures(a, probes);
    caves(a, probes);
    drainage(flat_body(), {256, 256, 0}, 1, nullptr);
    drainage(a.body, {p.x - 1, p.z - 1, p.y}, a.version, a.opening.get());
    persistence(a, p);
} catch (const std::exception &e) {
    check(false, std::string("macro_geo_2a1: ") + e.what());
}
