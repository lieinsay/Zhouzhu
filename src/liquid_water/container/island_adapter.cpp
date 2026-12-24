#include "liquid_water/container/island_adapter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <numeric>
#include <queue>
#include <sstream>
#include <utility>

namespace zhouzhu::liquid_water::container {
namespace {

namespace fs = std::filesystem;
namespace isl = skyisle::island;

struct UnionFind {
    std::vector<int32_t> parent;
    std::vector<int32_t> rank;

    explicit UnionFind(int32_t n)
        : parent(static_cast<size_t>(n)), rank(static_cast<size_t>(n), 0) {
        std::iota(parent.begin(), parent.end(), 0);
    }

    int32_t find(int32_t x) {
        while (parent[static_cast<size_t>(x)] != x) {
            parent[static_cast<size_t>(x)] = parent[static_cast<size_t>(parent[static_cast<size_t>(x)])];
            x = parent[static_cast<size_t>(x)];
        }
        return x;
    }

    void unite(int32_t a, int32_t b) {
        if (a < 0 || b < 0) return;
        a = find(a);
        b = find(b);
        if (a == b) return;
        if (rank[static_cast<size_t>(a)] < rank[static_cast<size_t>(b)]) std::swap(a, b);
        parent[static_cast<size_t>(b)] = a;
        if (rank[static_cast<size_t>(a)] == rank[static_cast<size_t>(b)]) ++rank[static_cast<size_t>(a)];
    }
};

bool read_file_readonly(const fs::path &path, std::string &r_bytes, std::string &r_error) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        r_error = "实岛只读文件不存在或不可访问: " + path.u8string();
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in.good()) {
        r_error = "无法以只读方式打开实岛文件: " + path.u8string();
        return false;
    }
    in.seekg(0, std::ios::end);
    const std::streamoff sz = in.tellg();
    if (sz < 0) {
        r_error = "读取实岛文件长度失败: " + path.u8string();
        return false;
    }
    r_bytes.resize(static_cast<size_t>(sz));
    in.seekg(0, std::ios::beg);
    if (sz > 0) {
        in.read(&r_bytes[0], sz);
    }
    if (!in.good() && !in.eof()) {
        r_error = "读取实岛文件字节流失败: " + path.u8string();
        return false;
    }
    return true;
}

struct ReachSegBuild {
    int32_t reach_id = -1;
    int32_t seg_idx = 0;
    int32_t seg_count = 1;
    int32_t st_lo = 0;
    int32_t st_hi = 0;
    int32_t basin_id = 0;
    int32_t container_idx = -1;

    double len_m = 20.0;
    double bed_m = 0.0;
    double slope = 0.002;
    double w_bf_m = 4.0;
    double d_bf_m = 0.6;
    double d_max_m = 0.8;
    double w_fp_m = 8.0;
    double bankfull_head_m = 0.8;
    double fp_overbank_m2 = 0.0;
    double k_seg = 1.0;

    double mid_x_m = 0.0;
    double mid_z_m = 0.0;
    double mid_tx = 1.0;
    double mid_tz = 0.0;

    double eff_area_m2 = 0.0;
    std::array<double, isl::SUB_MAT_COUNT> valley_mat_area_m2{};
    bool has_side_fp = false;
    int32_t fp_container_idx = -1;
    int32_t fp_door_idx = -1;
};

int32_t map_cell_station_to_seg(const std::vector<int32_t> &cuts, int32_t station) {
    const int32_t k_count = static_cast<int32_t>(cuts.size()) - 1;
    if (k_count <= 1) return 0;
    const int32_t ns = cuts.back() + 1;
    const int32_t s = std::clamp<int32_t>(station, 0, std::max<int32_t>(0, ns - 1));
    if (s <= cuts[1]) return 0;
    for (int32_t k = 1; k < k_count; ++k) {
        if (s <= cuts[static_cast<size_t>(k + 1)]) return k;
    }
    return k_count - 1;
}

int32_t map_junction_station_to_seg(const std::vector<int32_t> &cuts, int32_t station, int32_t sink_station) {
    const int32_t k_count = static_cast<int32_t>(cuts.size()) - 1;
    if (k_count <= 1) return 0;
    const int32_t ns = cuts.back() + 1;
    const int32_t s = std::clamp<int32_t>(station, 0, std::max<int32_t>(0, ns - 1));
    if (s == 0) return 0;
    for (int32_t k = 1; k < k_count; ++k) {
        if (s == cuts[static_cast<size_t>(k)]) {
            // 若汇入点恰与落水洞切分站重合，归入落水洞上游段以保持分流口径一致；否则归入以该站为起点的新河段
            if (sink_station >= 0 && s == sink_station) return k - 1;
            return k;
        }
        if (s < cuts[static_cast<size_t>(k)]) {
            return k - 1;
        }
    }
    return k_count - 1;
}

} // namespace

bool load_island_package_from_dir(
        const IslandPackageSpec &spec,
        zhouzhu::island_data::IslandPackage &r_pkg,
        std::string &r_error) {
    if (spec.dir_path.empty()) {
        r_error = "实岛数据包目录路径不能为空";
        return false;
    }
    if (spec.island < 0) {
        r_error = "实岛编号不能为负";
        return false;
    }

    const fs::path base = fs::u8path(spec.dir_path);
    const fs::path ws = base / "watershed";
    const std::string stem = "island-" + std::to_string(spec.island);

    std::string cfg_bytes, zib_bytes, wx_bytes, hy_bytes;
    if (!read_file_readonly(ws / "config.tsv", cfg_bytes, r_error)) return false;
    if (!read_file_readonly(ws / (stem + ".zib"), zib_bytes, r_error)) return false;
    if (!read_file_readonly(ws / "weather.bin", wx_bytes, r_error)) return false;
    if (!read_file_readonly(ws / (stem + ".hydro"), hy_bytes, r_error)) return false;

    zhouzhu::island_data::PackageIdentity expected;
    expected.config_sha1 = spec.config_sha1;
    expected.hydro.seed = spec.seed;
    expected.hydro.node = spec.node;
    expected.hydro.island = spec.island;
    expected.hydro.island_sha1 = spec.island_sha1;
    expected.hydro.start_day = spec.start_day;
    expected.hydro.start_seconds = spec.start_seconds;

    try {
        zhouzhu::island_data::IslandPackage cand = zhouzhu::island_data::read_island_package(
                expected, cfg_bytes, zib_bytes, wx_bytes, hy_bytes);
        if (!cand.body || !cand.hydro) {
            r_error = "实岛数据包解码后缺少地形体或水文输入对象";
            return false;
        }
        r_pkg = std::move(cand);
        return true;
    } catch (const std::exception &ex) {
        r_error = std::string("实岛数据包校验或解码失败: ") + ex.what();
        return false;
    }
}

bool build_island_container_model(
        const zhouzhu::island_data::IslandPackage &pkg,
        const IslandAdapterOptions &opts,
        IslandContainerModel &r_out,
        std::string &r_error) {
    if (!pkg.body || !pkg.hydro) {
        r_error = "IslandPackage 为空，无法构建纯容器模型";
        return false;
    }
    if (!(opts.max_reach_segment_m >= 100.0 && std::isfinite(opts.max_reach_segment_m)) ||
            opts.min_cut_spacing_stations < 1 ||
            opts.max_floodplain_containers < 0 ||
            !(opts.min_floodplain_area_m2 >= 0.0 && std::isfinite(opts.min_floodplain_area_m2)) ||
            opts.sim_years < 1 || opts.sim_years > 50 ||
            !(opts.weather_seg_s >= 60.0 && std::isfinite(opts.weather_seg_s))) {
        r_error = "IslandAdapterOptions 参数超出合法范围";
        return false;
    }

    const isl::IslandBody3D &body = *pkg.body;
    const isl::HydroInput &hydro = *pkg.hydro;
    const int32_t R = static_cast<int32_t>(body.reaches.size());
    const int32_t L = static_cast<int32_t>(body.lakes.size());
    if (R != hydro.reaches() || L != hydro.lakes()) {
        r_error = "ZIB1 与 ZHY1 的河段数或湖盆数不一致";
        return false;
    }
    if (R <= 0 && L <= 0) {
        r_error = "实岛不含任何河段或湖盆水系";
        return false;
    }
    if (static_cast<int32_t>(hydro.areas().size()) != R + L + 1) {
        r_error = "ZHY1 汇水分区数量异常";
        return false;
    }

    IslandContainerModel model;
    model.calendar_year_days = isl::HydroInput::year_days;
    model.opening_day = hydro.identity().start_day;
    model.opening_seconds = hydro.identity().start_seconds;
    model.horizon_s = static_cast<double>(opts.sim_years) *
            static_cast<double>(isl::HydroInput::year_days) * kSecPerDay;
    model.base_evap_rate_ms = hydro.parameters().lake_loss_m_day / kSecPerDay;
    model.num_rain_zones = 2 + L;

    const auto &rim_area = hydro.areas().back();
    model.rim_direct_area_km2 = (rim_area.land_m2 + rim_area.lake_m2) * 1e-6;
    model.rim_effective_area_m2 = rim_area.effective_m2;

    // -----------------------------------------------------------------------
    // 1. 识别天然地表水系连通流域（reaches + lakes），按汇水总面积降序排定 0..B-1
    // -----------------------------------------------------------------------
    UnionFind uf(R + L);
    for (int32_t r = 0; r < R; ++r) {
        const auto &rc = body.reaches[static_cast<size_t>(r)];
        if (rc.down_reach >= 0 && rc.down_reach < R) uf.unite(r, rc.down_reach);
        if (rc.into_lake >= 0 && rc.into_lake < L) uf.unite(r, R + rc.into_lake);
        if (rc.from_lake >= 0 && rc.from_lake < L) uf.unite(r, R + rc.from_lake);
    }
    for (int32_t l = 0; l < L; ++l) {
        const auto &lk = body.lakes[static_cast<size_t>(l)];
        if (lk.out_reach >= 0 && lk.out_reach < R) uf.unite(R + l, lk.out_reach);
    }
    for (const auto &tr : hydro.transfers()) {
        if (tr.from >= 0 && tr.from < R + L && tr.to >= 0 && tr.to < R + L) {
            uf.unite(tr.from, tr.to);
        }
    }

    struct RawBasin {
        int32_t root = -1;
        double physical_area_m2 = 0.0;
        double effective_area_m2 = 0.0;
        double max_lake_area_m2 = 0.0;
        int32_t lake_count = 0;
        int32_t reach_count = 0;
        int32_t min_owner = 0;
        bool has_main_stem = false;
    };
    std::vector<int32_t> root_to_raw(static_cast<size_t>(R + L), -1);
    std::vector<RawBasin> raw_basins;
    for (int32_t u = 0; u < R + L; ++u) {
        const int32_t rt = uf.find(u);
        int32_t idx = root_to_raw[static_cast<size_t>(rt)];
        if (idx < 0) {
            idx = static_cast<int32_t>(raw_basins.size());
            root_to_raw[static_cast<size_t>(rt)] = idx;
            RawBasin rb;
            rb.root = rt;
            rb.min_owner = u;
            raw_basins.push_back(rb);
        }
        auto &rb = raw_basins[static_cast<size_t>(idx)];
        const auto &ar = hydro.areas()[static_cast<size_t>(u)];
        rb.physical_area_m2 += ar.land_m2 + ar.lake_m2;
        rb.effective_area_m2 += ar.effective_m2 + ar.lake_m2;
        if (u < R) {
            ++rb.reach_count;
            if (body.reaches[static_cast<size_t>(u)].is_main_stem) rb.has_main_stem = true;
        } else {
            ++rb.lake_count;
            rb.max_lake_area_m2 = std::max(rb.max_lake_area_m2,
                    body.lakes[static_cast<size_t>(u - R)].max_area_m2);
        }
    }

    int32_t giant_lake_raw = -1;
    double best_lake_area = -1.0;
    for (size_t i = 0; i < raw_basins.size(); ++i) {
        if (raw_basins[i].max_lake_area_m2 > best_lake_area) {
            best_lake_area = raw_basins[i].max_lake_area_m2;
            giant_lake_raw = static_cast<int32_t>(i);
        }
    }

    std::vector<int32_t> basin_order(raw_basins.size());
    std::iota(basin_order.begin(), basin_order.end(), 0);
    std::sort(basin_order.begin(), basin_order.end(), [&](int32_t a, int32_t b) {
        const auto &ra = raw_basins[static_cast<size_t>(a)];
        const auto &rb = raw_basins[static_cast<size_t>(b)];
        if (std::abs(ra.physical_area_m2 - rb.physical_area_m2) > 1e-3) {
            return ra.physical_area_m2 > rb.physical_area_m2;
        }
        if (std::abs(ra.effective_area_m2 - rb.effective_area_m2) > 1e-3) {
            return ra.effective_area_m2 > rb.effective_area_m2;
        }
        return ra.min_owner < rb.min_owner;
    });

    std::vector<int32_t> raw_to_basin(raw_basins.size(), 0);
    model.basins.resize(basin_order.size());
    for (size_t bi = 0; bi < basin_order.size(); ++bi) {
        const int32_t raw_idx = basin_order[bi];
        raw_to_basin[static_cast<size_t>(raw_idx)] = static_cast<int32_t>(bi);
        const auto &rb = raw_basins[static_cast<size_t>(raw_idx)];
        BasinMeta bm;
        bm.basin_id = static_cast<int32_t>(bi);
        if (bi == 0 && rb.has_main_stem) {
            bm.name = "1号主干流域";
        } else if (raw_idx == giant_lake_raw && rb.lake_count > 0) {
            bm.name = std::to_string(bi + 1) + "号巨湖流域";
        } else if (rb.has_main_stem) {
            bm.name = std::to_string(bi + 1) + "号主河流域";
        } else {
            bm.name = std::to_string(bi + 1) + "号流域";
        }
        bm.catchment_area_km2 = rb.physical_area_m2 * 1e-6;
        bm.effective_area_m2 = rb.effective_area_m2;
        bm.lake_count = rb.lake_count;
        bm.reach_count = rb.reach_count;
        bm.has_main_stem = rb.has_main_stem;
        model.basins[bi] = std::move(bm);
    }

    auto owner_basin = [&](int32_t owner) -> int32_t {
        const int32_t rt = uf.find(owner);
        const int32_t raw_idx = root_to_raw[static_cast<size_t>(rt)];
        return raw_to_basin[static_cast<size_t>(raw_idx)];
    };

    auto add_container = [&](ContainerDef c, ContainerMeta meta, double init_vol) -> int32_t {
        const int32_t cid = static_cast<int32_t>(model.graph.containers.size());
        model.basins[static_cast<size_t>(meta.basin_id)].container_count += 1;
        if (meta.kind == "floodplain") {
            model.basins[static_cast<size_t>(meta.basin_id)].floodplain_count += 1;
        }
        model.graph.containers.push_back(std::move(c));
        model.container_meta.push_back(std::move(meta));
        model.init_volumes_m3.push_back(init_vol);
        return cid;
    };

    auto add_door = [&](DoorDef d, DoorMeta meta) -> int32_t {
        const int32_t did = static_cast<int32_t>(model.graph.doors.size());
        model.graph.doors.push_back(std::move(d));
        model.door_meta.push_back(std::move(meta));
        return did;
    };

    // -----------------------------------------------------------------------
    // 2. 构建 30 个成因湖盆容器（9 点原始库容曲线 + 第 10 点 +6m 洪峰裕度折点）
    // -----------------------------------------------------------------------
    std::vector<int32_t> lake_container_idx(static_cast<size_t>(L), -1);
    for (int32_t l = 0; l < L; ++l) {
        const auto &lk = body.lakes[static_cast<size_t>(l)];
        const int32_t bid = owner_basin(R + l);
        const auto &la = hydro.areas()[static_cast<size_t>(R + l)];

        ContainerDef cd;
        cd.name = "湖盆 #" + std::to_string(lk.id);
        cd.knots.reserve(10);
        cd.knots.push_back({
            0.0,
            lk.level_curve_m[0],
            std::max(0.0, lk.area_curve_m2[0]),
            0.0
        });
        for (size_t k = 1; k < 9; ++k) {
            const auto &prev = cd.knots.back();
            const double hk = std::max(prev.head_m + 1e-3, lk.level_curve_m[k]);
            const double ak = std::max(0.0, lk.area_curve_m2[k]);
            double vk = lk.vol_curve_m3[k];
            if (!(vk > prev.volume_m3)) {
                vk = prev.volume_m3 + std::max(0.5, 0.5 * (prev.area_m2 + std::max(1.0, ak)) * (hk - prev.head_m));
            }
            cd.knots.push_back({vk, hk, ak, 0.0});
        }
        {
            const auto &k8 = cd.knots.back();
            const double h9 = k8.head_m + 6.0;
            const double a9 = std::max(k8.area_m2 * 1.15, k8.area_m2 + 100.0);
            const double v9 = k8.volume_m3 + 0.5 * (k8.area_m2 + a9) * (h9 - k8.head_m);
            cd.knots.push_back({v9, h9, a9, 0.0});
        }

        const double lake_rain_area = la.effective_m2 + la.lake_m2;
        cd.rain_area_m2 = (lake_rain_area > 0.0) ? lake_rain_area : 0.0;
        cd.evap_factor = 1.0;
        cd.seep_rate_ms = 0.0;
        cd.seep_target = -1;
        cd.rain_zone = 2 + lk.id;
        cd.is_movable = false;
        cd.threshold_events.push_back({"越过天然溢口", 7, 0.0, true, true});

        const double v0 = (static_cast<size_t>(l) < hydro.initial().lake_volume_m3.size())
                ? std::max(0.0, hydro.initial().lake_volume_m3[static_cast<size_t>(l)])
                : 0.0;

        ContainerMeta meta;
        meta.x_m = lk.cx;
        meta.z_m = lk.cz;
        meta.kind = "lake";
        meta.basin_id = bid;
        meta.is_main_stem = model.basins[static_cast<size_t>(bid)].has_main_stem;
        meta.is_ephemeral = false;
        meta.source_id = lk.id;

        lake_container_idx[static_cast<size_t>(l)] = add_container(std::move(cd), std::move(meta), v0);
        model.total_catchment_effective_m2 += lake_rain_area;
    }

    // -----------------------------------------------------------------------
    // 3. 切分 76 条连续河段、精确归集汇水格点并抽取冲积漫滩候选
    // -----------------------------------------------------------------------
    std::vector<std::vector<int32_t>> incoming_stations(static_cast<size_t>(R));
    for (int32_t r = 0; r < R; ++r) {
        const auto &rc = body.reaches[static_cast<size_t>(r)];
        if (rc.down_reach >= 0 && rc.down_reach < R) {
            const int32_t dst_ns = static_cast<int32_t>(body.reaches[static_cast<size_t>(rc.down_reach)].stations.size());
            if (dst_ns > 0) {
                incoming_stations[static_cast<size_t>(rc.down_reach)].push_back(
                        std::clamp<int32_t>(rc.down_station, 0, dst_ns - 1));
            }
        }
    }

    std::vector<std::vector<int32_t>> reach_cuts(static_cast<size_t>(R));
    std::vector<std::vector<ReachSegBuild>> reach_segs(static_cast<size_t>(R));

    for (int32_t r = 0; r < R; ++r) {
        const auto &rc = body.reaches[static_cast<size_t>(r)];
        if (rc.stations.empty()) {
            r_error = "河段 #" + std::to_string(r) + " 断面站为空";
            return false;
        }
        const int32_t ns = static_cast<int32_t>(rc.stations.size());
        const int32_t bid = owner_basin(r);

        std::vector<int32_t> final_cuts;
        if (ns <= 1) {
            final_cuts = {0, 0};
        } else {
            std::vector<int32_t> raw_cuts = {0, ns - 1};
            for (int32_t ds : incoming_stations[static_cast<size_t>(r)]) {
                raw_cuts.push_back(std::clamp<int32_t>(ds, 0, ns - 1));
            }
            if ((rc.is_main_stem || rc.order >= 2) &&
                    rc.into_cavity >= 0 && rc.from_cavity == rc.into_cavity &&
                    rc.sink_station >= 0 && rc.spring_station > rc.sink_station &&
                    (rc.spring_station - rc.sink_station) >= 150) {
                raw_cuts.push_back(std::clamp<int32_t>(rc.sink_station, 0, ns - 1));
                raw_cuts.push_back(std::clamp<int32_t>(rc.spring_station, 0, ns - 1));
            }
            std::sort(raw_cuts.begin(), raw_cuts.end());
            raw_cuts.erase(std::unique(raw_cuts.begin(), raw_cuts.end()), raw_cuts.end());

            std::vector<int32_t> merged = {0};
            for (int32_t c : raw_cuts) {
                if (c <= 0 || c >= ns - 1) continue;
                if (c - merged.back() >= opts.min_cut_spacing_stations &&
                        (ns - 1) - c >= opts.min_cut_spacing_stations) {
                    merged.push_back(c);
                }
            }
            merged.push_back(ns - 1);

            final_cuts.push_back(0);
            for (size_t m = 0; m + 1 < merged.size(); ++m) {
                const int32_t c0 = merged[m];
                const int32_t c1 = merged[m + 1];
                const double span_m = std::max(0.0, rc.stations[static_cast<size_t>(c1)].s_m -
                        rc.stations[static_cast<size_t>(c0)].s_m);
                int32_t n_sub = (span_m > opts.max_reach_segment_m && (c1 - c0) >= 2)
                        ? static_cast<int32_t>(std::ceil(span_m / opts.max_reach_segment_m))
                        : 1;
                n_sub = std::clamp<int32_t>(n_sub, 1, std::max<int32_t>(1, c1 - c0));
                for (int32_t s = 1; s <= n_sub; ++s) {
                    const int32_t cut_st = (s == n_sub)
                            ? c1
                            : (c0 + static_cast<int32_t>(std::llround(static_cast<double>(c1 - c0) * s / n_sub)));
                    if (cut_st > final_cuts.back()) {
                        final_cuts.push_back(cut_st);
                    }
                }
            }
            if (final_cuts.back() != ns - 1) {
                final_cuts.push_back(ns - 1);
            }
        }

        const int32_t k_count = static_cast<int32_t>(final_cuts.size()) - 1;
        reach_cuts[static_cast<size_t>(r)] = final_cuts;
        auto &segs = reach_segs[static_cast<size_t>(r)];
        segs.resize(static_cast<size_t>(k_count));

        for (int32_t k = 0; k < k_count; ++k) {
            const int32_t i0 = final_cuts[static_cast<size_t>(k)];
            const int32_t i1 = final_cuts[static_cast<size_t>(k + 1)];
            auto &sg = segs[static_cast<size_t>(k)];
            sg.reach_id = r;
            sg.seg_idx = k;
            sg.seg_count = k_count;
            sg.st_lo = i0;
            sg.st_hi = i1;
            sg.basin_id = bid;

            const auto &st_end = rc.stations[static_cast<size_t>(i1)];
            sg.bed_m = st_end.z_thalweg;
            sg.slope = std::clamp(st_end.slope, 1e-4, 0.25);

            double sum_ds = 0.0;
            double int_w_bf = 0.0;
            double int_d_bf = 0.0;
            double int_d_max = 0.0;
            double int_w_fp = 0.0;
            double int_overbank = 0.0;
            for (int32_t j = i0; j < i1; ++j) {
                const auto &sa = rc.stations[static_cast<size_t>(j)];
                const auto &sb = rc.stations[static_cast<size_t>(j + 1)];
                const double ds = std::max(0.5, sb.s_m - sa.s_m);
                sum_ds += ds;
                int_w_bf += 0.5 * (sa.w_bf_m + sb.w_bf_m) * ds;
                int_d_bf += 0.5 * (sa.d_bf_m + sb.d_bf_m) * ds;
                int_d_max += 0.5 * (sa.d_max_m + sb.d_max_m) * ds;
                int_w_fp += 0.5 * (sa.w_fp_m + sb.w_fp_m) * ds;
                const double ob_a = std::max(0.0, sa.w_fp_m - sa.w_bf_m);
                const double ob_b = std::max(0.0, sb.w_fp_m - sb.w_bf_m);
                int_overbank += 0.5 * (ob_a + ob_b) * ds;
            }

            if (sum_ds > 0.0) {
                sg.len_m = std::max(20.0, sum_ds);
                sg.w_bf_m = std::max(1.2, int_w_bf / sum_ds);
                sg.d_bf_m = std::max(0.25, int_d_bf / sum_ds);
                sg.d_max_m = std::max(sg.d_bf_m + 0.05, int_d_max / sum_ds);
                sg.w_fp_m = std::max(sg.w_bf_m, int_w_fp / sum_ds);
                sg.fp_overbank_m2 = int_overbank;
            } else {
                sg.len_m = std::max(20.0, rc.length_m);
                sg.w_bf_m = std::max(1.2, st_end.w_bf_m);
                sg.d_bf_m = std::max(0.25, st_end.d_bf_m);
                sg.d_max_m = std::max(sg.d_bf_m + 0.05, st_end.d_max_m);
                sg.w_fp_m = std::max(sg.w_bf_m, st_end.w_fp_m);
                sg.fp_overbank_m2 = sg.len_m * std::max(0.0, sg.w_fp_m - sg.w_bf_m);
            }

            const double q_ref = (st_end.q_bf_m3s >= 0.25)
                    ? (std::max(0.5, st_end.q_bf_m3s) / std::max(0.25, sg.d_max_m))
                    : std::max(0.4, st_end.q_mean_m3s / std::max(0.15, 0.45 * sg.d_bf_m));
            sg.k_seg = std::clamp(q_ref, 0.5, 250.0);

            const int32_t i_mid = (i0 + i1) / 2;
            const auto &st_mid = rc.stations[static_cast<size_t>(i_mid)];
            sg.mid_x_m = st_mid.x;
            sg.mid_z_m = st_mid.z;
            double tx = st_mid.tx;
            double tz = st_mid.tz;
            const double tnorm = std::hypot(tx, tz);
            if (tnorm > 1e-6) {
                sg.mid_tx = tx / tnorm;
                sg.mid_tz = tz / tnorm;
            } else {
                sg.mid_tx = 1.0;
                sg.mid_tz = 0.0;
            }
        }

        // 自出口向上游做单调床面钳制，避免深潭-浅滩局部起伏形成虚假逆坡水坝
        for (int32_t k = k_count - 2; k >= 0; --k) {
            segs[static_cast<size_t>(k)].bed_m = std::max(
                    segs[static_cast<size_t>(k)].bed_m,
                    segs[static_cast<size_t>(k + 1)].bed_m);
        }
        for (int32_t k = 0; k < k_count; ++k) {
            auto &sg = segs[static_cast<size_t>(k)];
            sg.bankfull_head_m = sg.bed_m + sg.d_max_m;
        }
    }

    // 精确划分全部陆面汇水格点至唯一河段子段（保证总有效面积与 ZHY1 逐格一致）
    for (const auto &cell : hydro.cells()) {
        if (cell.owner >= 0 && cell.owner < R && !cell.lake_surface) {
            const int32_t r = cell.owner;
            const int32_t seg_k = map_cell_station_to_seg(reach_cuts[static_cast<size_t>(r)], cell.station);
            auto &sg = reach_segs[static_cast<size_t>(r)][static_cast<size_t>(seg_k)];
            const double eff = static_cast<double>(cell.area_m2) * static_cast<double>(cell.runoff_ratio);
            sg.eff_area_m2 += eff;
            // 仅采集真正位于河谷缓坡底床的松散层/透水层格点作为冲积漫滩底质代表，避免远端山坡隔水岩面误代冲积谷底
            if (cell.material < isl::SUB_MAT_COUNT &&
                    cell.elevation_m <= sg.bankfull_head_m + 18.0f &&
                    cell.slope_deg <= 10.0f &&
                    (cell.material == isl::SUB_ALLUVIUM ||
                     cell.material == isl::SUB_REGOLITH ||
                     cell.material == isl::SUB_LIMESTONE ||
                     cell.material == isl::SUB_TALUS)) {
                sg.valley_mat_area_m2[cell.material] += static_cast<double>(cell.area_m2);
            }
        }
    }

    // 挑选最多 max_floodplain_containers 处最宽冲积河谷漫滩（兼顾 1号主干流域、2号巨湖流域与干流覆盖）
    struct FpCandidate {
        int32_t r = -1;
        int32_t k = -1;
        int32_t basin_id = 0;
        bool is_main_stem = false;
        double area_m2 = 0.0;
        double score = 0.0;
    };
    std::vector<FpCandidate> fp_cands;
    for (int32_t r = 0; r < R; ++r) {
        const bool is_ms = body.reaches[static_cast<size_t>(r)].is_main_stem;
        const auto &segs = reach_segs[static_cast<size_t>(r)];
        for (int32_t k = 0; k < static_cast<int32_t>(segs.size()); ++k) {
            const auto &sg = segs[static_cast<size_t>(k)];
            if (sg.fp_overbank_m2 >= opts.min_floodplain_area_m2) {
                const double basin_w = (sg.basin_id == 0) ? 1.35 : ((sg.basin_id == 1) ? 1.25 : 1.0);
                const double stem_w = is_ms ? 1.60 : 1.0;
                fp_cands.push_back({r, k, sg.basin_id, is_ms, sg.fp_overbank_m2, sg.fp_overbank_m2 * basin_w * stem_w});
            }
        }
    }
    std::sort(fp_cands.begin(), fp_cands.end(), [](const FpCandidate &a, const FpCandidate &b) {
        if (std::abs(a.score - b.score) > 1e-6) return a.score > b.score;
        if (a.r != b.r) return a.r < b.r;
        return a.k < b.k;
    });

    std::vector<FpCandidate> selected_fps;
    std::vector<uint8_t> cand_used(fp_cands.size(), 0);
    std::vector<uint8_t> basin_covered(model.basins.size(), 0);
    const int32_t first_pass_cap = opts.max_floodplain_containers / 2;
    for (size_t i = 0; i < fp_cands.size() && static_cast<int32_t>(selected_fps.size()) < first_pass_cap; ++i) {
        const int32_t bid = fp_cands[i].basin_id;
        if (!basin_covered[static_cast<size_t>(bid)]) {
            basin_covered[static_cast<size_t>(bid)] = 1;
            cand_used[i] = 1;
            selected_fps.push_back(fp_cands[i]);
        }
    }
    for (size_t i = 0; i < fp_cands.size() && static_cast<int32_t>(selected_fps.size()) < opts.max_floodplain_containers; ++i) {
        if (!cand_used[i]) {
            cand_used[i] = 1;
            selected_fps.push_back(fp_cands[i]);
        }
    }
    std::sort(selected_fps.begin(), selected_fps.end(), [](const FpCandidate &a, const FpCandidate &b) {
        if (a.basin_id != b.basin_id) return a.basin_id < b.basin_id;
        return a.area_m2 > b.area_m2;
    });
    for (const auto &fp : selected_fps) {
        reach_segs[static_cast<size_t>(fp.r)][static_cast<size_t>(fp.k)].has_side_fp = true;
    }

    // -----------------------------------------------------------------------
    // 4. 路由 Day 85 07:30 准稳态开局河槽流量 Q0 并生成河段容器
    // -----------------------------------------------------------------------
    std::vector<double> karst_frac(static_cast<size_t>(R), 0.0);
    std::vector<int32_t> karst_seg_sink(static_cast<size_t>(R), -1);
    std::vector<int32_t> karst_seg_spring(static_cast<size_t>(R), -1);

    for (const auto &tr : hydro.transfers()) {
        if (tr.cavity >= 0 && tr.from >= 0 && tr.from < R) {
            const int32_t r = tr.from;
            const auto &rc = body.reaches[static_cast<size_t>(r)];
            const auto &cuts = reach_cuts[static_cast<size_t>(r)];
            const int32_t k_count = static_cast<int32_t>(cuts.size()) - 1;
            if (k_count >= 2 && rc.into_cavity == tr.cavity) {
                const int32_t ns = static_cast<int32_t>(rc.stations.size());
                const int32_t s_sink = std::clamp<int32_t>(rc.sink_station, 0, ns - 1);
                const int32_t s_spring = std::clamp<int32_t>(rc.spring_station, 0, ns - 1);

                int32_t seg_sk = 0;
                for (int32_t k = 0; k < k_count; ++k) {
                    if (s_sink <= cuts[static_cast<size_t>(k + 1)]) {
                        seg_sk = k;
                        break;
                    }
                }
                int32_t seg_sp = k_count - 1;
                for (int32_t k = k_count - 1; k >= 0; --k) {
                    if (cuts[static_cast<size_t>(k)] <= s_spring) {
                        seg_sp = k;
                        break;
                    }
                }
                if (tr.fraction > 0.0 && seg_sk < seg_sp) {
                    karst_frac[static_cast<size_t>(r)] = std::clamp(tr.fraction, 0.0, 0.95);
                    karst_seg_sink[static_cast<size_t>(r)] = seg_sk;
                    karst_seg_spring[static_cast<size_t>(r)] = seg_sp;
                }
            }
        }
    }

    // 拓扑排序 R+L 节点用于初态流量路由
    std::vector<int32_t> indeg(static_cast<size_t>(R + L), 0);
    std::vector<std::vector<int32_t>> dag_adj(static_cast<size_t>(R + L));
    for (int32_t r = 0; r < R; ++r) {
        const auto &rc = body.reaches[static_cast<size_t>(r)];
        if (rc.down_reach >= 0 && rc.down_reach < R) {
            dag_adj[static_cast<size_t>(r)].push_back(rc.down_reach);
            ++indeg[static_cast<size_t>(rc.down_reach)];
        } else if (rc.into_lake >= 0 && rc.into_lake < L) {
            dag_adj[static_cast<size_t>(r)].push_back(R + rc.into_lake);
            ++indeg[static_cast<size_t>(R + rc.into_lake)];
        }
    }
    for (int32_t l = 0; l < L; ++l) {
        const auto &lk = body.lakes[static_cast<size_t>(l)];
        if (lk.out_reach >= 0 && lk.out_reach < R) {
            dag_adj[static_cast<size_t>(R + l)].push_back(lk.out_reach);
            ++indeg[static_cast<size_t>(lk.out_reach)];
        }
    }
    std::queue<int32_t> topo_q;
    for (int32_t u = 0; u < R + L; ++u) {
        if (indeg[static_cast<size_t>(u)] == 0) topo_q.push(u);
    }
    std::vector<int32_t> topo_order;
    topo_order.reserve(static_cast<size_t>(R + L));
    while (!topo_q.empty()) {
        const int32_t u = topo_q.front();
        topo_q.pop();
        topo_order.push_back(u);
        for (int32_t v : dag_adj[static_cast<size_t>(u)]) {
            if (--indeg[static_cast<size_t>(v)] == 0) topo_q.push(v);
        }
    }
    if (static_cast<int32_t>(topo_order.size()) != R + L) {
        r_error = "实岛地表水系存在循环依赖，无法建立拓扑序";
        return false;
    }

    const double yield0_ms = (hydro.area().effective_m2 > 0.0)
            ? std::max(0.0, hydro.initial().runoff_m3s / hydro.area().effective_m2)
            : 0.0;
    std::vector<std::vector<double>> seg_inflow_q0(static_cast<size_t>(R));
    std::vector<std::vector<double>> seg_surface_q0(static_cast<size_t>(R));
    for (int32_t r = 0; r < R; ++r) {
        seg_inflow_q0[static_cast<size_t>(r)].assign(reach_segs[static_cast<size_t>(r)].size(), 0.0);
        seg_surface_q0[static_cast<size_t>(r)].assign(reach_segs[static_cast<size_t>(r)].size(), 0.0);
    }

    for (int32_t u : topo_order) {
        if (u >= R) {
            const int32_t l = u - R;
            const auto &lk = body.lakes[static_cast<size_t>(l)];
            if (lk.out_reach >= 0 && lk.out_reach < R) {
                const double q_lk = (static_cast<size_t>(l) < hydro.initial().lake_outflow_m3s.size())
                        ? std::max(0.0, hydro.initial().lake_outflow_m3s[static_cast<size_t>(l)])
                        : 0.0;
                seg_inflow_q0[static_cast<size_t>(lk.out_reach)][0] += q_lk;
            }
            continue;
        }
        const int32_t r = u;
        const auto &rc = body.reaches[static_cast<size_t>(r)];
        auto &segs = reach_segs[static_cast<size_t>(r)];
        const int32_t k_count = static_cast<int32_t>(segs.size());
        for (int32_t k = 0; k < k_count; ++k) {
            const double q_tot = seg_inflow_q0[static_cast<size_t>(r)][static_cast<size_t>(k)] +
                    yield0_ms * segs[static_cast<size_t>(k)].eff_area_m2;
            if (karst_seg_sink[static_cast<size_t>(r)] == k) {
                const double frac = karst_frac[static_cast<size_t>(r)];
                const double q_byp = q_tot * frac;
                const double q_surf = q_tot - q_byp;
                seg_surface_q0[static_cast<size_t>(r)][static_cast<size_t>(k)] = q_surf;
                if (k + 1 < k_count) {
                    seg_inflow_q0[static_cast<size_t>(r)][static_cast<size_t>(k + 1)] += q_surf;
                }
                const int32_t sp = karst_seg_spring[static_cast<size_t>(r)];
                if (sp > k && sp < k_count) {
                    seg_inflow_q0[static_cast<size_t>(r)][static_cast<size_t>(sp)] += q_byp;
                }
            } else {
                seg_surface_q0[static_cast<size_t>(r)][static_cast<size_t>(k)] = q_tot;
                if (k + 1 < k_count) {
                    seg_inflow_q0[static_cast<size_t>(r)][static_cast<size_t>(k + 1)] += q_tot;
                }
            }
        }
        if (rc.down_reach >= 0 && rc.down_reach < R) {
            const int32_t dr = rc.down_reach;
            const int32_t dst_sink = (body.reaches[static_cast<size_t>(dr)].into_cavity >= 0)
                    ? body.reaches[static_cast<size_t>(dr)].sink_station
                    : -1;
            const int32_t dst_seg = map_junction_station_to_seg(
                    reach_cuts[static_cast<size_t>(dr)], rc.down_station, dst_sink);
            seg_inflow_q0[static_cast<size_t>(dr)][static_cast<size_t>(dst_seg)] +=
                    seg_surface_q0[static_cast<size_t>(r)].back();
        }
    }

    // 生成全部河段子容器
    for (int32_t r = 0; r < R; ++r) {
        const auto &rc = body.reaches[static_cast<size_t>(r)];
        auto &segs = reach_segs[static_cast<size_t>(r)];
        const int32_t k_count = static_cast<int32_t>(segs.size());
        const char *prefix = rc.is_main_stem ? "主干河 #" : (rc.is_ephemeral ? "季节溪 #" : "河道 #");

        for (int32_t k = 0; k < k_count; ++k) {
            auto &sg = segs[static_cast<size_t>(k)];
            ContainerDef cd;
            cd.name = std::string(prefix) + std::to_string(rc.id);
            if (k_count > 1) {
                cd.name += "-" + std::to_string(k + 1);
            }

            const double h0 = sg.bed_m;
            const double dh1 = 0.25 * sg.d_bf_m;
            const double h1 = sg.bed_m + dh1;
            const double a1 = sg.len_m * 0.45 * sg.w_bf_m;
            const double v1 = 0.5 * a1 * dh1;

            const double h2 = sg.bed_m + sg.d_max_m;
            const double a2 = sg.len_m * sg.w_bf_m;
            const double v2 = v1 + 0.5 * (a1 + a2) * (sg.d_max_m - dh1);

            const double h3 = h2 + 8.0;
            const double w3 = sg.has_side_fp ? (1.35 * sg.w_bf_m) : std::max(sg.w_bf_m * 1.20, sg.w_fp_m);
            const double a3 = sg.len_m * w3;
            const double v3 = v2 + 0.5 * (a2 + a3) * 8.0;

            cd.knots = {
                {0.0, h0, 0.0, 0.0},
                {v1, h1, a1, 0.0},
                {v2, h2, a2, 0.0},
                {v3, h3, a3, 0.0},
            };
            cd.rain_area_m2 = sg.eff_area_m2;
            cd.evap_factor = 1.0;
            cd.seep_rate_ms = 0.0;
            cd.seep_target = -1;
            cd.rain_zone = 1;
            cd.is_movable = false;

            const double q0 = seg_surface_q0[static_cast<size_t>(r)][static_cast<size_t>(k)];
            double head0 = sg.bed_m + std::min(0.85 * sg.d_max_m, std::max(0.0, q0) / sg.k_seg);
            if (k == k_count - 1 && rc.into_lake >= 0 &&
                    static_cast<size_t>(rc.into_lake) < hydro.initial().lake_stage_m.size()) {
                const double lk_stage = hydro.initial().lake_stage_m[static_cast<size_t>(rc.into_lake)];
                head0 = std::max(head0, std::min(sg.bed_m + sg.d_max_m, lk_stage));
            }
            const double vol0 = head_to_volume(cd, head0);

            ContainerMeta meta;
            meta.x_m = sg.mid_x_m;
            meta.z_m = sg.mid_z_m;
            meta.kind = "reach";
            meta.basin_id = sg.basin_id;
            meta.is_main_stem = rc.is_main_stem;
            meta.is_ephemeral = rc.is_ephemeral;
            meta.source_id = rc.id;

            sg.container_idx = add_container(std::move(cd), std::move(meta), vol0);
            model.total_catchment_effective_m2 += sg.eff_area_m2;
        }
    }

    // -----------------------------------------------------------------------
    // 5. 生成休眠冲积漫滩容器（初态水量严格为 0.0）
    // -----------------------------------------------------------------------
    double best_default_fp_score = -1.0;
    for (size_t fi = 0; fi < selected_fps.size(); ++fi) {
        const auto &fc = selected_fps[fi];
        auto &sg = reach_segs[static_cast<size_t>(fc.r)][static_cast<size_t>(fc.k)];
        const auto &rc = body.reaches[static_cast<size_t>(fc.r)];

        uint8_t dom_mat = isl::SUB_ALLUVIUM;
        double best_mat_area = 0.0;
        for (uint8_t m = 1; m < isl::SUB_MAT_COUNT; ++m) {
            if (sg.valley_mat_area_m2[m] > best_mat_area) {
                best_mat_area = sg.valley_mat_area_m2[m];
                dom_mat = m;
            }
        }
        double ksat_m_day = hydro.parameters().ksat_m_day[dom_mat];
        if (!(ksat_m_day > 0.0)) {
            ksat_m_day = hydro.parameters().ksat_m_day[isl::SUB_ALLUVIUM];
        }

        // 自然堤后冲积洼地底高：浅谷取平岸顶下 0.35m，深槽干流洼地取至平岸顶下最多 1.35m（始终高于河槽深泓底 >= 0.15m），
        // 既确保天然岸坎下开局严格干涸休眠，又允许在不违背双向门最低底高约束的前提下切低岸坎 1.2m 测试漫滩唤醒与退干
        const double relief = std::clamp(sg.d_max_m - 0.15, 0.35, 1.35);
        const double fp_bed_m = std::max(sg.bed_m + 0.10, sg.bankfull_head_m - relief);
        const double fp_area = sg.fp_overbank_m2;

        const double h1 = fp_bed_m + 0.01;
        const double a1 = 0.15 * fp_area;
        const double v1 = 0.5 * a1 * 0.01;

        const double h2 = fp_bed_m + 0.50;
        const double a2 = fp_area;
        const double v2 = v1 + 0.5 * (a1 + a2) * (0.50 - 0.01);

        const double h3 = fp_bed_m + 6.00;
        const double a3 = 1.35 * fp_area;
        const double v3 = v2 + 0.5 * (a2 + a3) * (6.00 - 0.50);

        ContainerDef cd;
        cd.name = "冲积漫滩 #" + std::to_string(fi + 1) + " (河#" + std::to_string(rc.id) + ")";
        cd.knots = {
            {0.0, fp_bed_m, 0.0, 0.0},
            {v1, h1, a1, a1},
            {v2, h2, a2, a2},
            {v3, h3, a3, a3},
        };
        cd.rain_area_m2 = 0.0;
        cd.evap_factor = 1.0;
        cd.seep_rate_ms = ksat_m_day / kSecPerDay;
        cd.seep_target = -1;
        cd.rain_zone = 0;
        cd.is_movable = false;
        cd.threshold_events.push_back({"漫滩入水唤醒", 1, 0.0, true, true});

        const double side_sign = (fi % 2 == 0) ? 1.0 : -1.0;
        const double nx = -sg.mid_tz * side_sign;
        const double nz = sg.mid_tx * side_sign;

        ContainerMeta meta;
        meta.x_m = sg.mid_x_m + 220.0 * nx;
        meta.z_m = sg.mid_z_m + 220.0 * nz;
        meta.kind = "floodplain";
        meta.basin_id = sg.basin_id;
        meta.is_main_stem = rc.is_main_stem;
        meta.is_ephemeral = false;
        meta.source_id = rc.id;

        sg.fp_container_idx = add_container(std::move(cd), std::move(meta), 0.0);
    }

    // -----------------------------------------------------------------------
    // 6. 构建全部接触门（河槽断面、汇流口、出入湖口、临空悬崖口、暗河旁路与漫滩岸坎）
    // -----------------------------------------------------------------------
    const double cliff_delay_s = std::sqrt(2.0 * std::max(10.0, body.cliff_m) / 9.81);

    for (int32_t r = 0; r < R; ++r) {
        const auto &rc = body.reaches[static_cast<size_t>(r)];
        auto &segs = reach_segs[static_cast<size_t>(r)];
        const int32_t k_count = static_cast<int32_t>(segs.size());

        // 6A. 同河串联子段接触门（双向顶托段按平岸水面落差校准导水度，保持任意分段数下平岸水位不变）
        for (int32_t k = 0; k + 1 < k_count; ++k) {
            const auto &sa = segs[static_cast<size_t>(k)];
            const auto &sb = segs[static_cast<size_t>(k + 1)];
            const bool tw = (sa.bed_m - sb.bed_m < 2.0 * sb.d_max_m);
            double cond = sa.k_seg;
            if (tw) {
                const double dh_bf = std::clamp(
                        std::max(sa.bankfull_head_m - sb.bankfull_head_m, 0.35 * sa.slope * sa.len_m),
                        0.12, sa.d_max_m);
                cond = std::clamp(sa.k_seg * (sa.d_max_m / dh_bf), sa.k_seg, 600.0);
            }
            DoorDef d;
            d.name = "河槽断面 #" + std::to_string(rc.id) + ":" + std::to_string(k + 1) + "→" + std::to_string(k + 2);
            d.a = sa.container_idx;
            d.b = sb.container_idx;
            d.sill_m = sa.bed_m;
            d.conductance = cond;
            d.two_way = tw;
            add_door(std::move(d), {"channel", sa.basin_id, rc.id});
        }

        // 6B. 河末出口（下游河段 / 入湖口 / 临空悬崖出口）
        const auto &s_last = segs.back();
        if (rc.down_reach >= 0 && rc.down_reach < R) {
            const int32_t dr = rc.down_reach;
            const int32_t dst_sink = (body.reaches[static_cast<size_t>(dr)].into_cavity >= 0)
                    ? body.reaches[static_cast<size_t>(dr)].sink_station
                    : -1;
            const int32_t dst_k = map_junction_station_to_seg(
                    reach_cuts[static_cast<size_t>(dr)], rc.down_station, dst_sink);
            const auto &s_dst = reach_segs[static_cast<size_t>(dr)][static_cast<size_t>(dst_k)];
            const bool tw = (s_last.bed_m - s_dst.bed_m < 2.0 * s_dst.d_max_m);
            double cond = s_last.k_seg;
            if (tw) {
                const double dh_bf = std::clamp(
                        std::max(s_last.bankfull_head_m - s_dst.bankfull_head_m, 0.35 * s_last.slope * s_last.len_m),
                        0.12, s_last.d_max_m);
                cond = std::clamp(s_last.k_seg * (s_last.d_max_m / dh_bf), s_last.k_seg, 600.0);
            }

            DoorDef d;
            d.name = "汇流口 河#" + std::to_string(rc.id) + "→河#" + std::to_string(dr);
            d.a = s_last.container_idx;
            d.b = s_dst.container_idx;
            d.sill_m = std::max(s_last.bed_m, s_dst.bed_m);
            d.conductance = cond;
            d.two_way = tw;
            add_door(std::move(d), {"channel", s_last.basin_id, rc.id});
        } else if (rc.into_lake >= 0 && rc.into_lake < L) {
            const int32_t lk_cid = lake_container_idx[static_cast<size_t>(rc.into_lake)];
            const double lk_bed_m = model.graph.containers[static_cast<size_t>(lk_cid)].knots.front().head_m;
            const double lk_spill_m = body.lakes[static_cast<size_t>(rc.into_lake)].spill_m;
            const double dh_bf = std::clamp(s_last.bankfull_head_m - lk_spill_m, 0.15, s_last.d_max_m);
            const double cond = std::clamp(s_last.k_seg * (s_last.d_max_m / dh_bf), s_last.k_seg, 600.0);

            DoorDef d;
            d.name = "入湖口 河#" + std::to_string(rc.id) + "→湖#" + std::to_string(rc.into_lake);
            d.a = s_last.container_idx;
            d.b = lk_cid;
            d.sill_m = std::max(s_last.bed_m, lk_bed_m);
            d.conductance = cond;
            d.two_way = true;
            add_door(std::move(d), {"lake_in", s_last.basin_id, rc.id});
        } else if (rc.exits_island()) {
            DoorDef d;
            d.name = "临空悬崖河口 河#" + std::to_string(rc.id);
            d.a = s_last.container_idx;
            d.b = -1;
            d.sill_m = s_last.bed_m;
            d.conductance = s_last.k_seg;
            d.two_way = false;
            d.feeds_waterfall = true;
            d.waterfall_delay_s = cliff_delay_s;
            add_door(std::move(d), {"cliff", s_last.basin_id, rc.id});
        }

        // 6C. 同河岩溶暗河零蒸发单向旁路门
        if (karst_seg_sink[static_cast<size_t>(r)] >= 0 &&
                karst_seg_sink[static_cast<size_t>(r)] < karst_seg_spring[static_cast<size_t>(r)]) {
            const auto &s_sk = segs[static_cast<size_t>(karst_seg_sink[static_cast<size_t>(r)])];
            const auto &s_sp = segs[static_cast<size_t>(karst_seg_spring[static_cast<size_t>(r)])];
            const double frac = karst_frac[static_cast<size_t>(r)];

            DoorDef d;
            d.name = "岩溶暗河旁路 河#" + std::to_string(rc.id) + " (洞#" + std::to_string(rc.into_cavity) + ")";
            d.a = s_sk.container_idx;
            d.b = s_sp.container_idx;
            d.sill_m = s_sk.bed_m;
            d.conductance = s_sk.k_seg * frac / std::max(0.05, 1.0 - frac);
            d.two_way = false;
            add_door(std::move(d), {"karst_bypass", s_sk.basin_id, rc.into_cavity});
        }
    }

    // 6D. 湖盆溢口门（接出流河段首段或直泻岛外）
    for (int32_t l = 0; l < L; ++l) {
        const auto &lk = body.lakes[static_cast<size_t>(l)];
        const int32_t lk_cid = lake_container_idx[static_cast<size_t>(l)];
        const double lk_bed_m = model.graph.containers[static_cast<size_t>(lk_cid)].knots.front().head_m;
        const int32_t bid = owner_basin(R + l);
        const double weir_k = std::max(0.5, 1.705 * std::max(0.5, lk.outlet_width_m) * std::sqrt(0.5));

        if (lk.out_reach >= 0 && lk.out_reach < R) {
            const auto &s_dst = reach_segs[static_cast<size_t>(lk.out_reach)].front();
            const bool tw = (lk.spill_m - s_dst.bed_m < 2.5);
            DoorDef d;
            d.name = "湖溢流口 湖#" + std::to_string(lk.id) + "→河#" + std::to_string(lk.out_reach);
            d.a = lk_cid;
            d.b = s_dst.container_idx;
            d.sill_m = tw ? std::max({lk.spill_m, lk_bed_m, s_dst.bed_m}) : std::max(lk.spill_m, lk_bed_m);
            d.conductance = weir_k;
            d.two_way = tw;
            add_door(std::move(d), {"lake_out", bid, lk.id});
        } else {
            DoorDef d;
            d.name = "湖缘溢口 湖#" + std::to_string(lk.id);
            d.a = lk_cid;
            d.b = -1;
            d.sill_m = std::max(lk.spill_m, lk_bed_m);
            d.conductance = weir_k;
            d.two_way = false;
            d.feeds_waterfall = false;
            d.waterfall_delay_s = 0.0;
            add_door(std::move(d), {"cliff", bid, lk.id});
        }
    }

    // 6E. 冲积漫滩双向岸坎门（并选定默认演示主河漫滩门）
    for (size_t fi = 0; fi < selected_fps.size(); ++fi) {
        const auto &fc = selected_fps[fi];
        auto &sg = reach_segs[static_cast<size_t>(fc.r)][static_cast<size_t>(fc.k)];
        const auto &rc = body.reaches[static_cast<size_t>(fc.r)];
        const double fp_bed_m = model.graph.containers[static_cast<size_t>(sg.fp_container_idx)].knots.front().head_m;

        DoorDef d;
        d.name = "漫滩岸坎 河#" + std::to_string(rc.id) + "↔漫滩#" + std::to_string(fi + 1);
        d.a = sg.container_idx;
        d.b = sg.fp_container_idx;
        d.sill_m = std::max({sg.bankfull_head_m, sg.bed_m, fp_bed_m});
        d.conductance = std::clamp(0.08 * sg.len_m, 5.0, 120.0);
        d.two_way = true;

        sg.fp_door_idx = add_door(std::move(d), {"floodplain_bank", sg.basin_id, rc.id});

        // 优先挑选 1号主干流域中岸坎可下切空间充足（>= 1.25m）、天然春汛不误漫且漫滩面积最大的干流段作为默认唤醒测试目标
        const double cut_room = model.graph.doors[static_cast<size_t>(sg.fp_door_idx)].sill_m -
                std::max(sg.bed_m, fp_bed_m);
        double def_score = sg.fp_overbank_m2;
        if (sg.basin_id == 0) def_score *= 10.0;
        if (rc.is_main_stem) def_score *= 8.0;
        if (rc.into_lake < 0 && rc.from_lake < 0) def_score *= 4.0;
        if (cut_room >= 1.25) def_score *= 20.0;
        if (def_score > best_default_fp_score) {
            best_default_fp_score = def_score;
            model.default_floodplain_door = sg.fp_door_idx;
            model.default_floodplain_container = sg.fp_container_idx;
        }
    }

    // -----------------------------------------------------------------------
    // 7. 构建 10 实岛历年天气序列（锚定开局 Day 85 07:30，按 336 天历年精确积分）
    // -----------------------------------------------------------------------
    const double year_s = static_cast<double>(isl::HydroInput::year_days) * kSecPerDay;
    const double max_hydro_s = static_cast<double>(hydro.days().size()) * kSecPerDay;
    if (max_hydro_s + 1e-6 < year_s) {
        r_error = "ZHY1 天气序列不足一个完整实岛历年";
        return false;
    }

    const double dt = opts.weather_seg_s;
    const double t_open = std::fmod(
            static_cast<double>(model.opening_day) * kSecPerDay + model.opening_seconds,
            year_s);
    const double total_eff_m2 = hydro.area().effective_m2;
    if (!(total_eff_m2 > 0.0)) {
        r_error = "ZHY1 全岛有效产流面积非正";
        return false;
    }

    auto integrate_wrapped = [&](double raw_a, double raw_b) -> isl::HydroSupply {
        double a = std::fmod(raw_a, year_s);
        if (a < 0.0) a += year_s;
        const double span = raw_b - raw_a;
        if (a + span <= year_s + 1e-9) {
            return hydro.integrate(a, std::min(year_s, a + span));
        }
        isl::HydroSupply s1 = hydro.integrate(a, year_s);
        const double rem = (a + span) - year_s;
        if (rem > 1e-9) {
            const isl::HydroSupply s2 = hydro.integrate(0.0, std::min(year_s, rem));
            s1.rain_mm += s2.rain_mm;
            s1.melt_mm += s2.melt_mm;
            s1.rain_m3 += s2.rain_m3;
            s1.fast_m3 += s2.fast_m3;
            s1.base_m3 += s2.base_m3;
            s1.lake_rain_m3 += s2.lake_rain_m3;
        }
        return s1;
    };

    auto make_rain_vec = [&](const isl::HydroSupply &sup, double seg_dt) -> std::vector<double> {
        std::vector<double> rates(static_cast<size_t>(2 + L), 0.0);
        const double rain_ms = std::max(0.0, (sup.rain_mm * 1e-3) / seg_dt);
        const double yield_ms = std::max(0.0, sup.runoff_m3() / (total_eff_m2 * seg_dt));
        rates[0] = rain_ms;
        rates[1] = yield_ms;
        for (int32_t l = 0; l < L; ++l) {
            const auto &la = hydro.areas()[static_cast<size_t>(R + l)];
            const double denom = la.effective_m2 + la.lake_m2;
            if (denom > 0.0) {
                rates[static_cast<size_t>(2 + l)] =
                        (la.effective_m2 * yield_ms + la.lake_m2 * rain_ms) / denom;
            }
        }
        return rates;
    };

    const int32_t segs_per_year = static_cast<int32_t>(std::llround(year_s / dt));
    const bool exact_year_grid = (segs_per_year > 0 && std::abs(year_s - segs_per_year * dt) < 1e-6);

    if (exact_year_grid) {
        std::vector<std::vector<double>> year_rates(static_cast<size_t>(segs_per_year));
        for (int32_t k = 0; k < segs_per_year; ++k) {
            const isl::HydroSupply sup = integrate_wrapped(t_open + k * dt, t_open + (k + 1) * dt);
            year_rates[static_cast<size_t>(k)] = make_rain_vec(sup, dt);
        }
        const int32_t total_segs = segs_per_year * opts.sim_years;
        model.weather.resize(static_cast<size_t>(total_segs));
        for (int32_t y = 0; y < opts.sim_years; ++y) {
            for (int32_t k = 0; k < segs_per_year; ++k) {
                const int32_t idx = y * segs_per_year + k;
                auto &w = model.weather[static_cast<size_t>(idx)];
                w.t0_s = static_cast<double>(idx) * dt;
                w.t1_s = static_cast<double>(idx + 1) * dt;
                w.evap_rate_ms = model.base_evap_rate_ms;
                w.rain_rates_ms = year_rates[static_cast<size_t>(k)];
            }
        }
    } else {
        const int32_t total_segs = std::max<int32_t>(1, static_cast<int32_t>(std::ceil(model.horizon_s / dt)));
        model.weather.resize(static_cast<size_t>(total_segs));
        for (int32_t s = 0; s < total_segs; ++s) {
            const double t0 = static_cast<double>(s) * dt;
            const double t1 = std::min(model.horizon_s, static_cast<double>(s + 1) * dt);
            const double seg_dt = std::max(1e-3, t1 - t0);
            const isl::HydroSupply sup = integrate_wrapped(t_open + t0, t_open + t1);
            auto &w = model.weather[static_cast<size_t>(s)];
            w.t0_s = t0;
            w.t1_s = t1;
            w.evap_rate_ms = model.base_evap_rate_ms;
            w.rain_rates_ms = make_rain_vec(sup, seg_dt);
        }
    }

    {
        std::ostringstream note;
        note << std::fixed << std::setprecision(1)
             << "ZHY1 336天/年水历（锚定第" << model.opening_day << "天 07:30）；岛缘直排坡面 "
             << model.rim_direct_area_km2 << " km² 不计入内陆容器水账";
        model.weather_note = note.str();
    }

    // -----------------------------------------------------------------------
    // 8. 事务提交前全量校验图几何与天气契约
    // -----------------------------------------------------------------------
    if (!validate_graph(model.graph, r_error)) return false;
    if (!validate_weather(model.weather, r_error)) return false;
    if (model.init_volumes_m3.size() != model.graph.containers.size()) {
        r_error = "实岛初始水量数组长度与容器数不匹配";
        return false;
    }

    r_out = std::move(model);
    return true;
}

} // namespace zhouzhu::liquid_water::container
