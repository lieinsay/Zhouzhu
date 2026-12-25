#include "liquid_water/container/solver.h"

#include "liquid_water/container/state_codec.h"
#include "liquid_water/container/waterfall_queue.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <thread>
#include <unordered_map>

namespace zhouzhu::liquid_water::container {
namespace {

struct RegimeKey {
    uint64_t h1 = 0;
    uint64_t h2 = 0;
    int dim = 0;

    bool operator==(const RegimeKey &o) const {
        return h1 == o.h1 && h2 == o.h2 && dim == o.dim;
    }
};

struct RegimeKeyHash {
    size_t operator()(const RegimeKey &k) const {
        return static_cast<size_t>(k.h1 ^ (k.h2 * 0x9e3779b97f4a7c15ULL));
    }
};

struct UnionFind {
    std::vector<int32_t> parent;
    std::vector<int32_t> rank;

    explicit UnionFind(int32_t n) : parent(static_cast<size_t>(n)), rank(static_cast<size_t>(n), 0) {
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
        a = find(a);
        b = find(b);
        if (a == b) return;
        if (rank[static_cast<size_t>(a)] < rank[static_cast<size_t>(b)]) std::swap(a, b);
        parent[static_cast<size_t>(b)] = a;
        if (rank[static_cast<size_t>(a)] == rank[static_cast<size_t>(b)]) ++rank[static_cast<size_t>(a)];
    }
};

double rain_rate_for_zone(const WeatherSegment &w, int32_t zone) {
    if (w.rain_rates_ms.empty()) return 0.0;
    if (zone >= 0 && static_cast<size_t>(zone) < w.rain_rates_ms.size()) {
        return w.rain_rates_ms[static_cast<size_t>(zone)];
    }
    return 0.0;
}

struct LocalThreshold {
    int32_t local_c = -1;
    int32_t global_c = -1;
    int32_t sub_id = -1;
    int32_t flat_idx = -1;
    double volume_m3 = 0.0;
    bool trigger_on_rising = true;
    bool trigger_on_falling = true;
    std::string label;
};

struct TaggedEvent {
    int32_t comp_id = 0;
    uint32_t seq = 0;
    SimEvent ev;
};

struct ComponentDef {
    int32_t comp_id = 0;
    std::vector<int32_t> global_containers;
    std::vector<int32_t> global_doors;
    std::vector<int32_t> global_return_edges;

    std::vector<ContainerDef> containers;
    std::vector<DoorDef> doors;                // a, b, seep_target 已映射至局部下标
    std::vector<DissipativeReturnEdge> return_edges; // drive_door, src_container, dst_container 已映射至局部下标
    std::vector<int32_t> wf_door_slot; // 局部瀑布门 -> 0..num_wf-1（非瀑布延迟门为 -1）
    int32_t num_wf_doors = 0;

    std::vector<LocalThreshold> thresholds;
    std::vector<std::vector<int32_t>> container_thresholds; // local_c -> indices in thresholds

    // 精确标记该分量非归档容器实际引用的 rain_zone，便于折叠态合并无差异连续天气段
    std::vector<int32_t> active_rain_zones;
    bool has_evap = false;
};

struct ComponentState {
    double t_s = 0.0;
    std::vector<double> V;
    std::vector<double> evap_factor;
    std::vector<double> point_sources;
    std::vector<DoorState> doors;
    std::vector<uint8_t> threshold_active;
    std::vector<std::vector<WaterfallSlice>> wf_queues;
    std::vector<double> wf_inflight;

    double rain_in = 0.0;
    double point_in = 0.0;
    double evap_out = 0.0;
    double deep_seep_out = 0.0;
    double point_out = 0.0;
    double cliff_in = 0.0;
    double wf_landed = 0.0;
    double direct_export = 0.0;

    std::vector<TaggedEvent> events;
};

struct ExtractBound {
    double margin = 0.0;
    double sink_demand = 0.0;
    std::vector<std::pair<int, double>> coeffs; // (active_pos, dq_in/dx_pos)
};

struct LinearRegime {
    int N = 0;
    int M = 0;
    int acc_rain = 0;
    int acc_evap = 0;
    int acc_dseep = 0;
    int acc_export = 0;
    int acc_point_in = 0;
    int acc_point_out = 0;
    int acc_wf_base = 0;
    int num_wf = 0;
    int total_dim = 0;
    bool is_metzler = true;

    std::vector<int32_t> active_ids;
    std::vector<int32_t> id_to_pos;
    std::vector<ExtractBound> extract_bounds;
    SparseMatrix As;
    std::vector<double> b;
    std::vector<double> v_lo;
    std::vector<double> v_hi;
    RegimeKey key;
};

struct ComponentWorkspace {
    std::vector<double> x0;
    std::vector<double> d0;
    std::vector<double> d0_pos;
    std::vector<double> d0_neg;
    std::vector<double> delta;
    std::vector<double> dv_hint;
    std::vector<double> p1, p2, p3, p4, n1, n2, n3, n4, v1, v2, v3, v4, v5;

    // 复用 build_regime 与 commit_delta 内部临时缓冲区，主循环零堆分配
    std::vector<int32_t> k_idx;
    std::vector<LinearProp> props;
    std::vector<double> H;
    std::vector<int> dmode;
    std::vector<uint8_t> clamped_zero;
    std::vector<uint8_t> clamped_extract;
    std::vector<double> clamped_gross_inflow;
    std::vector<int32_t> extract_bound_idx;
    struct Triplet {
        int r = 0;
        int c = 0;
        double v = 0.0;
    };
    std::vector<Triplet> triplets;
    std::vector<double> wf_x1, wf_d1, wf_d2, wf_d3;
    std::vector<double> wf_x0_local, wf_d0_local, wf_head_delta;
    // 复用上一轮已构建的稀疏 CSR 矩阵，当仅降雨/入流(b)变动而拓扑/折点/蒸发率/门模式全同时跳过 O(nnz log nnz) 排序
    bool has_cached_sig = false;
    uint64_t cached_sig1 = 0;
    uint64_t cached_sig2 = 0;
    int cached_total_dim = 0;
    int cached_M = 0;
    LinearRegime reg;

    void ensure(size_t dim, size_t n_local) {
        if (d0.size() < dim) {
            x0.resize(dim);
            d0.resize(dim);
            d0_pos.resize(dim);
            d0_neg.resize(dim);
            delta.resize(dim);
            p1.resize(dim); p2.resize(dim); p3.resize(dim); p4.resize(dim);
            n1.resize(dim); n2.resize(dim); n3.resize(dim); n4.resize(dim);
            v1.resize(dim); v2.resize(dim); v3.resize(dim); v4.resize(dim); v5.resize(dim);
            wf_x1.resize(dim); wf_d1.resize(dim); wf_d2.resize(dim); wf_d3.resize(dim);
            wf_x0_local.resize(dim); wf_d0_local.resize(dim); wf_head_delta.resize(dim);
        }
        if (dv_hint.size() < n_local) {
            dv_hint.resize(n_local);
            k_idx.resize(n_local);
            props.resize(n_local);
            H.resize(n_local);
            clamped_zero.resize(n_local);
            clamped_extract.resize(n_local);
            clamped_gross_inflow.resize(n_local);
            extract_bound_idx.resize(n_local);
        }
    }
};

struct ComponentCache {
    std::unordered_map<RegimeKey, DyadicExp, RegimeKeyHash> exp_cache;
    std::unordered_map<RegimeKey, std::pair<double, BlockF>, RegimeKeyHash> fixed_cache;
    double cached_dyadic_max_dt = -1.0;
    int cached_dyadic_levels = -1;

    void clear() {
        exp_cache.clear();
        fixed_cache.clear();
        cached_dyadic_max_dt = -1.0;
        cached_dyadic_levels = -1;
    }
};

class ComponentRunner {
public:
    const ComponentDef &def;
    WeatherSpan weather;
    ComponentState &st;
    ComponentCache &cache;
    SolverStats &stats;
    const AdvanceOptions &opts;
    size_t weather_cursor = 0;
    uint32_t event_seq = 0;
    ComponentWorkspace ws;
    std::vector<uint64_t> diag_true_rej;
    std::vector<uint64_t> diag_env_rej;

    ComponentRunner(const ComponentDef &d, WeatherSpan w,
            ComponentState &s, ComponentCache &c, SolverStats &st_out, const AdvanceOptions &o)
        : def(d), weather(w), st(s), cache(c), stats(st_out), opts(o) {
        if (opts.collect_diag) {
            diag_true_rej.assign(def.containers.size(), 0);
            diag_env_rej.assign(def.containers.size(), 0);
        }
        if (cache.cached_dyadic_max_dt != opts.dyadic_max_dt_s ||
                cache.cached_dyadic_levels != opts.dyadic_levels) {
            cache.clear();
            cache.cached_dyadic_max_dt = opts.dyadic_max_dt_s;
            cache.cached_dyadic_levels = opts.dyadic_levels;
        }
    }

    void flush_diag() {
        if (!opts.collect_diag) return;
        for (size_t i = 0; i < def.containers.size(); ++i) {
            const uint64_t tr = diag_true_rej[i];
            const uint64_t er = diag_env_rej[i];
            if (tr + er == 0) continue;
            stats.top_rejects.push_back({def.global_containers[i], def.containers[i].name, tr + er, tr, er});
        }
    }

    void push_event(EventKind kind, int32_t subject_id, int32_t sub_id, double value, std::string detail) {
        st.events.push_back({def.comp_id, event_seq++, {st.t_s, kind, subject_id, sub_id, value, std::move(detail)}});
    }

    double local_head(int32_t local_c) const {
        return volume_to_head(def.containers[static_cast<size_t>(local_c)], st.V[static_cast<size_t>(local_c)]);
    }

    bool weather_equal_for_comp(const WeatherSegment &a, const WeatherSegment &b) const {
        if (def.has_evap && a.evap_rate_ms != b.evap_rate_ms) return false;
        for (int32_t rz : def.active_rain_zones) {
            if (rain_rate_for_zone(a, rz) != rain_rate_for_zone(b, rz)) return false;
        }
        return true;
    }

    // 查找 t 时刻天气与下一个硬边界时刻（折叠模式下无损合并本分量输入完全相同的连续天气段）
    std::pair<const WeatherSegment *, double> query_weather(double t_s, double limit_s) {
        if (weather.empty()) {
            return {nullptr, limit_s};
        }
        const size_t n = weather.count;
        while (weather_cursor + 1 < n && weather[weather_cursor].t1_s <= t_s + 1e-9) {
            ++weather_cursor;
        }
        while (weather_cursor > 0 && weather[weather_cursor].t0_s > t_s + 1e-9) {
            --weather_cursor;
        }
        const WeatherSegment &w = weather[weather_cursor];
        if (t_s < w.t0_s - 1e-9) {
            // 位于天气首段之前或两段空白内：无雨无蒸发，直到 w.t0_s
            return {nullptr, std::min(limit_s, w.t0_s)};
        }
        if (t_s >= w.t1_s - 1e-9) {
            // 超过末段天气：保持末段天气直到 limit_s
            return {&w, limit_s};
        }
        double end_s = std::min(limit_s, w.t1_s);
        if (opts.folded && end_s < limit_s - 1e-9) {
            size_t k = weather_cursor;
            while (k + 1 < n && end_s < limit_s - 1e-9 &&
                    std::abs(weather[k + 1].t0_s - weather[k].t1_s) <= 1e-9 &&
                    weather_equal_for_comp(w, weather[k + 1])) {
                ++k;
                end_s = std::min(limit_s, weather[k].t1_s);
                if (opts.collect_diag) ++stats.weather_coalesced;
            }
        }
        return {&w, end_s};
    }

    bool any_dam_eroding() const {
        for (size_t e = 0; e < def.doors.size(); ++e) {
            const auto &dd = def.doors[e];
            if (dd.retired || !dd.erodible_boundary) continue;
            const auto &ds = st.doors[e];
            if (ds.breached || ds.erode_rate <= 0.0) continue;
            if (local_head(dd.a) > ds.sill_m + 1e-9 && ds.sill_m > dd.base_sill_m + 1e-9) {
                return true;
            }
        }
        return false;
    }

    void check_instant_dam_triggers() {
        for (size_t e = 0; e < def.doors.size(); ++e) {
            const auto &dd = def.doors[e];
            auto &ds = st.doors[e];
            if (dd.retired || !dd.erodible_boundary || ds.breached) continue;
            const double ha = local_head(dd.a);
            if (ha >= ds.pressure_limit_head_m - 1e-7) {
                ds.sill_m = dd.base_sill_m;
                ds.conductance = dd.max_conductance;
                ds.breached = true;
                ds.eroding = false;
                push_event(EventKind::BoundaryPressureYield, def.global_doors[e], -1, ha, dd.name);
            } else if (ds.erode_rate > 0.0 && ha > ds.sill_m + 1e-7 && !ds.eroding) {
                ds.eroding = true;
                push_event(EventKind::BoundaryOvertopStart, def.global_doors[e], -1, ha, dd.name);
            }
        }
    }

    // 严格根据几何阈值与瞬时方向（无 +1e-4 经验偏移）更新阈值事件；容差带与步进停止界严格对齐杜绝大库容震荡
    void check_thresholds_with_direction(const double *d0_by_local, bool have_dir) {
        for (size_t i = 0; i < def.thresholds.size(); ++i) {
            const auto &th = def.thresholds[i];
            uint8_t &act = st.threshold_active[i];
            const double v = st.V[static_cast<size_t>(th.local_c)];
            const double vt = th.volume_m3;
            const double dir = have_dir ? d0_by_local[static_cast<size_t>(th.local_c)] : 0.0;
            const double band = (vt == 0.0) ? 1e-9 : (1e-11 * std::max(1.0, vt));

            if (!act && th.trigger_on_rising) {
                const bool strictly_above = (v > vt + band);
                const bool crossing_up = have_dir &&
                        ((vt == 0.0) ? (v <= band && dir > 1e-12) : (std::abs(v - vt) <= band && dir > 1e-12));
                if (strictly_above || crossing_up) {
                    act = 1;
                    push_event(EventKind::ThresholdUp, th.global_c, th.sub_id, v, th.label);
                }
            } else if (act && th.trigger_on_falling) {
                const bool strictly_below = (vt == 0.0) ? (v <= 1e-11) : (v < vt - band);
                const bool crossing_down = have_dir && (vt > 0.0 && std::abs(v - vt) <= band && dir < -1e-12);
                if (strictly_below || crossing_down) {
                    act = 0;
                    push_event(EventKind::ThresholdDown, th.global_c, th.sub_id, v, th.label);
                }
            }
        }
    }

    void build_regime(const WeatherSegment *w, bool allow_dormant, const double *dv_hint, LinearRegime &reg) {
        const int N = static_cast<int>(def.containers.size());
        const int E = static_cast<int>(def.doors.size());
        const int P = static_cast<int>(def.return_edges.size());
        const double evap_rate = w ? w->evap_rate_ms : 0.0;

        ws.ensure(0, static_cast<size_t>(N));
        if (ws.dmode.size() < static_cast<size_t>(E)) ws.dmode.resize(static_cast<size_t>(E));
        auto &k_idx = ws.k_idx;
        auto &props = ws.props;
        auto &H = ws.H;
        auto &dmode = ws.dmode;
        auto &clamped_zero = ws.clamped_zero;
        auto &clamped_extract = ws.clamped_extract;
        auto &clamped_gross_inflow = ws.clamped_gross_inflow;
        auto &extract_bound_idx = ws.extract_bound_idx;
        std::fill(k_idx.begin(), k_idx.begin() + N, 0);
        std::fill(dmode.begin(), dmode.begin() + E, 0);
        std::fill(clamped_extract.begin(), clamped_extract.begin() + N, 0);
        std::fill(clamped_gross_inflow.begin(), clamped_gross_inflow.begin() + N, 0.0);
        std::fill(extract_bound_idx.begin(), extract_bound_idx.begin() + N, -1);

        for (int i = 0; i < N; ++i) {
            const double hint = dv_hint ? dv_hint[i] : 0.0;
            k_idx[static_cast<size_t>(i)] = find_knot_interval(def.containers[static_cast<size_t>(i)], st.V[static_cast<size_t>(i)], hint);
            props[static_cast<size_t>(i)] = eval_linear_prop(def.containers[static_cast<size_t>(i)], k_idx[static_cast<size_t>(i)]);
            H[static_cast<size_t>(i)] = props[static_cast<size_t>(i)].h0 + props[static_cast<size_t>(i)].dh_dv * st.V[static_cast<size_t>(i)];
        }

        // 门模式：0=关，1=自由 a->b，2=自由 b->a，3=双向淹没顶托
        for (int e = 0; e < E; ++e) {
            const auto &dd = def.doors[static_cast<size_t>(e)];
            const auto &ds = st.doors[static_cast<size_t>(e)];
            if (ds.conductance <= 0.0) continue;
            const double ha = H[static_cast<size_t>(dd.a)];
            const double hb = (dd.b >= 0) ? H[static_cast<size_t>(dd.b)] : -std::numeric_limits<double>::infinity();
            constexpr double eps = 1e-11;
            const double ha_h = dv_hint ? dv_hint[dd.a] : 0.0;
            const double hb_h = (dd.b >= 0 && dv_hint) ? dv_hint[dd.b] : 0.0;
            const bool a_ab = (ha > ds.sill_m + eps) || (std::abs(ha - ds.sill_m) <= eps && ha_h > 0.0);
            const bool b_ab = (dd.b >= 0 && dd.two_way) &&
                    ((hb > ds.sill_m + eps) || (std::abs(hb - ds.sill_m) <= eps && hb_h > 0.0));
            if (a_ab && b_ab) dmode[static_cast<size_t>(e)] = 3;
            else if (a_ab) dmode[static_cast<size_t>(e)] = 1;
            else if (b_ab) dmode[static_cast<size_t>(e)] = 2;
        }

        // 零水量干容器固定点判定：收敛到无变化（支持任意长串联干水渠及带负源汇抽取的干槽直通）
        for (int i = 0; i < N; ++i) {
            clamped_zero[static_cast<size_t>(i)] = (st.V[static_cast<size_t>(i)] <= 1e-12) ? 1 : 0;
        }
        bool changed = true;
        for (int iter = 0; iter < N + 1 && changed; ++iter) {
            changed = false;
            for (int i = 0; i < N; ++i) {
                if (def.containers[static_cast<size_t>(i)].retired) {
                    clamped_zero[static_cast<size_t>(i)] = 1;
                    clamped_extract[static_cast<size_t>(i)] = 0;
                    continue;
                }
                if (st.V[static_cast<size_t>(i)] > 1e-12) continue;
                const auto &cd = def.containers[static_cast<size_t>(i)];
                const double ps = st.point_sources[static_cast<size_t>(i)];
                double gross_inflow = (w ? rain_rate_for_zone(*w, cd.rain_zone) : 0.0) * cd.rain_area_m2;
                if (ps > 0.0) gross_inflow += ps;
                double d_inflow_dt_hint = 0.0;
                bool wake_from_active_seep = false;
                for (int e = 0; e < E; ++e) {
                    const int mode = dmode[static_cast<size_t>(e)];
                    if (mode == 0) continue;
                    const auto &dd = def.doors[static_cast<size_t>(e)];
                    const auto &ds = st.doors[static_cast<size_t>(e)];
                    if (dd.b == i && (mode == 1 || mode == 3) && !clamped_zero[static_cast<size_t>(dd.a)]) {
                        const double q = (mode == 1) ? ds.conductance * (H[static_cast<size_t>(dd.a)] - ds.sill_m)
                                                     : ds.conductance * (H[static_cast<size_t>(dd.a)] - H[static_cast<size_t>(dd.b)]);
                        if (q > 0.0) {
                            gross_inflow += q;
                            if (dv_hint) {
                                d_inflow_dt_hint += ds.conductance * props[static_cast<size_t>(dd.a)].dh_dv * dv_hint[dd.a];
                            }
                        }
                    }
                    if (dd.a == i && (mode == 2 || mode == 3) && dd.b >= 0 && !clamped_zero[static_cast<size_t>(dd.b)]) {
                        const double q = (mode == 2) ? ds.conductance * (H[static_cast<size_t>(dd.b)] - ds.sill_m)
                                                     : ds.conductance * (H[static_cast<size_t>(dd.b)] - H[static_cast<size_t>(dd.a)]);
                        if (q > 0.0) {
                            gross_inflow += q;
                            if (dv_hint) {
                                d_inflow_dt_hint += ds.conductance * props[static_cast<size_t>(dd.b)].dh_dv * dv_hint[dd.b];
                            }
                        }
                    }
                }
                for (int j = 0; j < N; ++j) {
                    const auto &src = def.containers[static_cast<size_t>(j)];
                    if (src.seep_target == i && !clamped_zero[static_cast<size_t>(j)] && src.seep_rate_ms > 0.0) {
                        const auto &pj = props[static_cast<size_t>(j)];
                        if (st.V[static_cast<size_t>(j)] > 1e-12) {
                            gross_inflow += src.seep_rate_ms * (pj.s0 + pj.ds_dv * st.V[static_cast<size_t>(j)]);
                            if (dv_hint) {
                                d_inflow_dt_hint += src.seep_rate_ms * pj.ds_dv * dv_hint[j];
                            }
                        } else if (pj.ds_dv > 0.0 || pj.s0 > 0.0) {
                            // 上游容器 j 本步刚从 0 唤醒，只要本步抬升即会向 i 下渗，保留 i 在求解矩阵避免首步丢账
                            wake_from_active_seep = true;
                        }
                    }
                }
                for (int p = 0; p < P; ++p) {
                    const auto &pl = def.return_edges[static_cast<size_t>(p)];
                    if (pl.dst_container != i) continue;
                    const int e = pl.drive_door;
                    if (dmode[static_cast<size_t>(e)] != 1) continue;
                    const auto &dd = def.doors[static_cast<size_t>(e)];
                    if (!clamped_zero[static_cast<size_t>(dd.a)]) {
                        const double q = st.doors[static_cast<size_t>(e)].conductance * pl.return_ratio *
                                (H[static_cast<size_t>(dd.a)] - st.doors[static_cast<size_t>(e)].sill_m);
                        if (q > 0.0) {
                            gross_inflow += q;
                            if (dv_hint) {
                                d_inflow_dt_hint += st.doors[static_cast<size_t>(e)].conductance * pl.return_ratio *
                                        props[static_cast<size_t>(dd.a)].dh_dv * dv_hint[dd.a];
                            }
                        }
                    }
                }
                const double sink_demand = (ps < 0.0) ? -ps : 0.0;
                const double net_inflow = gross_inflow - sink_demand;
                const bool crossing_up = (sink_demand > 0.0) &&
                        (std::abs(net_inflow) <= 1e-12 * std::max(1.0, sink_demand)) &&
                        (d_inflow_dt_hint > 1e-12);
                const uint8_t should_clamp = (!wake_from_active_seep && net_inflow <= 1e-15 && !crossing_up) ? 1 : 0;
                const uint8_t should_extract = (should_clamp && gross_inflow > 1e-15 && sink_demand > 0.0) ? 1 : 0;
                clamped_gross_inflow[static_cast<size_t>(i)] = gross_inflow;
                if (clamped_zero[static_cast<size_t>(i)] != should_clamp ||
                        clamped_extract[static_cast<size_t>(i)] != should_extract) {
                    clamped_zero[static_cast<size_t>(i)] = should_clamp;
                    clamped_extract[static_cast<size_t>(i)] = should_extract;
                    changed = true;
                }
            }
        }

        reg.N = N;
        reg.active_ids.clear();
        reg.extract_bounds.clear();
        if (reg.id_to_pos.size() < static_cast<size_t>(N)) reg.id_to_pos.resize(static_cast<size_t>(N));
        std::fill(reg.id_to_pos.begin(), reg.id_to_pos.begin() + N, -1);
        for (int i = 0; i < N; ++i) {
            if (!(allow_dormant && clamped_zero[static_cast<size_t>(i)])) {
                reg.id_to_pos[static_cast<size_t>(i)] = static_cast<int32_t>(reg.active_ids.size());
                reg.active_ids.push_back(i);
            }
        }
        reg.M = static_cast<int>(reg.active_ids.size());
        reg.acc_rain = reg.M + 0;
        reg.acc_evap = reg.M + 1;
        reg.acc_dseep = reg.M + 2;
        reg.acc_export = reg.M + 3;
        reg.acc_point_in = reg.M + 4;
        reg.acc_point_out = reg.M + 5;
        reg.acc_wf_base = reg.M + 6;
        reg.num_wf = def.num_wf_doors;
        reg.total_dim = reg.M + 6 + reg.num_wf;
        // 计算精确结构签名：仅当 active_ids、折点、clamped、蒸发、门模式、导水率或泵状态发生变化时才重排组装 CSR
        uint64_t sig1 = 1469598103934665603ULL;
        uint64_t sig2 = 0x123456789abcdef0ULL;
        auto mix_sig = [&](uint64_t x) {
            sig1 ^= x;
            sig1 *= 1099511628211ULL;
            sig2 ^= (x + 0x9e3779b97f4a7c15ULL);
            sig2 = (sig2 << 13) | (sig2 >> 51);
        };
        auto mix_sig_d = [&](double v) {
            uint64_t bits = 0;
            std::memcpy(&bits, &v, sizeof(bits));
            mix_sig(bits);
        };
        mix_sig(static_cast<uint64_t>(reg.M));
        mix_sig(static_cast<uint64_t>(reg.num_wf));
        mix_sig(static_cast<uint64_t>(E));
        mix_sig_d(evap_rate);
        for (int pos = 0; pos < reg.M; ++pos) {
            const int i = reg.active_ids[static_cast<size_t>(pos)];
            mix_sig(static_cast<uint64_t>(i));
            mix_sig(static_cast<uint64_t>(k_idx[static_cast<size_t>(i)]));
            mix_sig(static_cast<uint64_t>(clamped_extract[static_cast<size_t>(i)]));
            mix_sig_d(st.evap_factor[static_cast<size_t>(i)]);
        }
        for (int e = 0; e < E; ++e) {
            mix_sig(static_cast<uint64_t>(dmode[static_cast<size_t>(e)]));
            if (dmode[static_cast<size_t>(e)] != 0) {
                mix_sig_d(st.doors[static_cast<size_t>(e)].conductance);
                mix_sig_d(st.doors[static_cast<size_t>(e)].sill_m);
            }
        }
        for (int i = 0; i < N; ++i) {
            if (clamped_zero[static_cast<size_t>(i)]) mix_sig(0x91e10da5c79e7b1dULL ^ static_cast<uint64_t>(i));
        }
        const bool reuse_csr = ws.has_cached_sig &&
                ws.cached_sig1 == sig1 &&
                ws.cached_sig2 == sig2 &&
                ws.cached_total_dim == reg.total_dim &&
                ws.cached_M == reg.M &&
                reg.As.n == reg.total_dim &&
                reg.As.row_ptr.size() == static_cast<size_t>(reg.total_dim) + 1;

        if (!reuse_csr) {
            ws.triplets.clear();
            ws.triplets.reserve(static_cast<size_t>(reg.M * 4 + E * 4 + P * 2));
        }
        auto add_A = [&](int r, int c, double v) {
            if (!reuse_csr && v != 0.0) ws.triplets.push_back({r, c, v});
        };
        reg.b.assign(static_cast<size_t>(reg.total_dim), 0.0);
        reg.v_lo.assign(static_cast<size_t>(reg.M), -1e30);
        reg.v_hi.assign(static_cast<size_t>(reg.M), 1e30);

        auto add_extract_coeff = [&](int target_i, int active_pos, double coeff) {
            if (active_pos < 0 || coeff == 0.0) return;
            int32_t &bidx = extract_bound_idx[static_cast<size_t>(target_i)];
            if (bidx < 0) {
                bidx = static_cast<int32_t>(reg.extract_bounds.size());
                ExtractBound eb;
                eb.sink_demand = -st.point_sources[static_cast<size_t>(target_i)];
                eb.margin = std::max(0.0, eb.sink_demand - clamped_gross_inflow[static_cast<size_t>(target_i)]);
                reg.extract_bounds.push_back(std::move(eb));
            }
            auto &coeffs = reg.extract_bounds[static_cast<size_t>(bidx)].coeffs;
            for (auto &kv : coeffs) {
                if (kv.first == active_pos) {
                    kv.second += coeff;
                    return;
                }
            }
            coeffs.emplace_back(active_pos, coeff);
        };

        // 对处于干槽负源汇直通模式的容器，将其降雨等常量入流直接记入 acc_rain 与 acc_point_out
        for (int i = 0; i < N; ++i) {
            if (!clamped_extract[static_cast<size_t>(i)]) continue;
            const auto &cd = def.containers[static_cast<size_t>(i)];
            const double r_in = (w ? rain_rate_for_zone(*w, cd.rain_zone) : 0.0) * cd.rain_area_m2;
            if (r_in > 0.0) {
                reg.b[static_cast<size_t>(reg.acc_rain)] += r_in;
                reg.b[static_cast<size_t>(reg.acc_point_out)] += r_in;
            }
        }

        for (int pos = 0; pos < reg.M; ++pos) {
            const int i = reg.active_ids[static_cast<size_t>(pos)];
            const auto &cd = def.containers[static_cast<size_t>(i)];
            const auto &p = props[static_cast<size_t>(i)];
            if (clamped_zero[static_cast<size_t>(i)]) {
                reg.v_lo[static_cast<size_t>(pos)] = -1e-12;
                reg.v_hi[static_cast<size_t>(pos)] = 1e-12;
                continue;
            }
            const double r_in = (w ? rain_rate_for_zone(*w, cd.rain_zone) : 0.0) * cd.rain_area_m2;
            reg.b[static_cast<size_t>(pos)] += r_in;
            reg.b[static_cast<size_t>(reg.acc_rain)] += r_in;

            const double ps = st.point_sources[static_cast<size_t>(i)];
            if (ps > 0.0) {
                reg.b[static_cast<size_t>(pos)] += ps;
                reg.b[static_cast<size_t>(reg.acc_point_in)] += ps;
            } else if (ps < 0.0) {
                reg.b[static_cast<size_t>(pos)] += ps;
                reg.b[static_cast<size_t>(reg.acc_point_out)] += -ps;
            }

            const double ef = evap_rate * st.evap_factor[static_cast<size_t>(i)];
            if (ef > 0.0) {
                add_A(pos, pos, -ef * p.da_dv);
                reg.b[static_cast<size_t>(pos)] -= ef * p.a0;
                add_A(reg.acc_evap, pos, ef * p.da_dv);
                reg.b[static_cast<size_t>(reg.acc_evap)] += ef * p.a0;
            }

            if (cd.seep_rate_ms > 0.0) {
                const double sr = cd.seep_rate_ms;
                add_A(pos, pos, -sr * p.ds_dv);
                reg.b[static_cast<size_t>(pos)] -= sr * p.s0;
                if (cd.seep_target >= 0 && !def.containers[static_cast<size_t>(cd.seep_target)].retired) {
                    if (clamped_extract[static_cast<size_t>(cd.seep_target)]) {
                        add_A(reg.acc_point_out, pos, sr * p.ds_dv);
                        reg.b[static_cast<size_t>(reg.acc_point_out)] += sr * p.s0;
                        add_extract_coeff(cd.seep_target, pos, sr * p.ds_dv);
                    } else {
                        const int tpos = reg.id_to_pos[static_cast<size_t>(cd.seep_target)];
                        if (tpos >= 0) {
                            add_A(tpos, pos, sr * p.ds_dv);
                            reg.b[static_cast<size_t>(tpos)] += sr * p.s0;
                        }
                    }
                } else {
                    add_A(reg.acc_dseep, pos, sr * p.ds_dv);
                    reg.b[static_cast<size_t>(reg.acc_dseep)] += sr * p.s0;
                }
            }

            reg.v_lo[static_cast<size_t>(pos)] = p.v_lo;
            reg.v_hi[static_cast<size_t>(pos)] = p.v_hi;

            // 将本容器精确几何阈值纳入 [v_lo, v_hi] 约束边界（不加经验偏移，到达容差带后按瞬时方向单侧放行）
            const double cur_v = st.V[static_cast<size_t>(i)];
            const double hint_v = dv_hint ? dv_hint[i] : 0.0;
            for (int32_t tidx : def.container_thresholds[static_cast<size_t>(i)]) {
                const double vt = def.thresholds[static_cast<size_t>(tidx)].volume_m3;
                const double eps_th = (vt == 0.0) ? 1e-11 : (1e-11 * std::max(1.0, vt));
                if (cur_v < vt - eps_th || (std::abs(cur_v - vt) <= eps_th && hint_v < -1e-12)) {
                    reg.v_hi[static_cast<size_t>(pos)] = std::min(reg.v_hi[static_cast<size_t>(pos)], vt);
                } else if (cur_v > vt + eps_th || (std::abs(cur_v - vt) <= eps_th && hint_v > 1e-12)) {
                    reg.v_lo[static_cast<size_t>(pos)] = std::max(reg.v_lo[static_cast<size_t>(pos)], vt);
                }
            }
        }

        // 填入接触门流项与门槛边界
        for (int e = 0; e < E; ++e) {
            const auto &dd = def.doors[static_cast<size_t>(e)];
            const auto &ds = st.doors[static_cast<size_t>(e)];
            if (ds.conductance <= 0.0) continue;

            const int pa = reg.id_to_pos[static_cast<size_t>(dd.a)];
            const int pb = (dd.b >= 0) ? reg.id_to_pos[static_cast<size_t>(dd.b)] : -1;
            const int mode = dmode[static_cast<size_t>(e)];

            if (pa >= 0 && !clamped_zero[static_cast<size_t>(dd.a)]) {
                const double vsill_a = head_to_volume(def.containers[static_cast<size_t>(dd.a)], ds.sill_m);
                const double va = st.V[static_cast<size_t>(dd.a)];
                if (mode == 1 || mode == 3) reg.v_lo[static_cast<size_t>(pa)] = std::max(reg.v_lo[static_cast<size_t>(pa)], vsill_a);
                else reg.v_hi[static_cast<size_t>(pa)] = std::min(reg.v_hi[static_cast<size_t>(pa)], vsill_a);

                if (dd.erodible_boundary && !ds.breached) {
                    const double vpress = head_to_volume(def.containers[static_cast<size_t>(dd.a)], ds.pressure_limit_head_m);
                    if (va < vpress) reg.v_hi[static_cast<size_t>(pa)] = std::min(reg.v_hi[static_cast<size_t>(pa)], vpress);
                    if (ds.erode_rate > 0.0 && va < vsill_a) {
                        reg.v_hi[static_cast<size_t>(pa)] = std::min(reg.v_hi[static_cast<size_t>(pa)], vsill_a);
                    }
                }
            }
            if (pb >= 0 && dd.two_way && !clamped_zero[static_cast<size_t>(dd.b)]) {
                const double vsill_b = head_to_volume(def.containers[static_cast<size_t>(dd.b)], ds.sill_m);
                if (mode == 2 || mode == 3) reg.v_lo[static_cast<size_t>(pb)] = std::max(reg.v_lo[static_cast<size_t>(pb)], vsill_b);
                else reg.v_hi[static_cast<size_t>(pb)] = std::min(reg.v_hi[static_cast<size_t>(pb)], vsill_b);
            }

            if (mode == 0) continue;
            const double K = ds.conductance;
            if (mode == 1) {
                if (pa < 0 || clamped_zero[static_cast<size_t>(dd.a)]) continue;
                const auto &pa_p = props[static_cast<size_t>(dd.a)];
                const double c_const = K * (pa_p.h0 - ds.sill_m);
                const double c_va = K * pa_p.dh_dv;
                add_A(pa, pa, -c_va);
                reg.b[static_cast<size_t>(pa)] -= c_const;
                const int wf_slot = def.wf_door_slot[static_cast<size_t>(e)];
                if (wf_slot >= 0) {
                    const int acc_wf = reg.acc_wf_base + wf_slot;
                    add_A(acc_wf, pa, c_va);
                    reg.b[static_cast<size_t>(acc_wf)] += c_const;
                } else if (dd.b >= 0 && clamped_extract[static_cast<size_t>(dd.b)]) {
                    add_A(reg.acc_point_out, pa, c_va);
                    reg.b[static_cast<size_t>(reg.acc_point_out)] += c_const;
                    add_extract_coeff(dd.b, pa, c_va);
                } else if (pb >= 0) {
                    add_A(pb, pa, c_va);
                    reg.b[static_cast<size_t>(pb)] += c_const;
                } else {
                    add_A(reg.acc_export, pa, c_va);
                    reg.b[static_cast<size_t>(reg.acc_export)] += c_const;
                }
            } else if (mode == 2) {
                if (pb < 0 || clamped_zero[static_cast<size_t>(dd.b)]) continue;
                const auto &pb_p = props[static_cast<size_t>(dd.b)];
                const double c_const = K * (pb_p.h0 - ds.sill_m);
                const double c_vb = K * pb_p.dh_dv;
                add_A(pb, pb, -c_vb);
                reg.b[static_cast<size_t>(pb)] -= c_const;
                if (clamped_extract[static_cast<size_t>(dd.a)]) {
                    add_A(reg.acc_point_out, pb, c_vb);
                    reg.b[static_cast<size_t>(reg.acc_point_out)] += c_const;
                    add_extract_coeff(dd.a, pb, c_vb);
                } else if (pa >= 0) {
                    add_A(pa, pb, c_vb);
                    reg.b[static_cast<size_t>(pa)] += c_const;
                }
            } else if (mode == 3) {
                if (pa < 0 || pb < 0 || clamped_zero[static_cast<size_t>(dd.a)] || clamped_zero[static_cast<size_t>(dd.b)]) continue;
                const auto &pa_p = props[static_cast<size_t>(dd.a)];
                const auto &pb_p = props[static_cast<size_t>(dd.b)];
                const double c_const = K * (pa_p.h0 - pb_p.h0);
                const double c_va = K * pa_p.dh_dv;
                const double c_vb = K * pb_p.dh_dv;
                add_A(pa, pa, -c_va);
                add_A(pa, pb, c_vb);
                reg.b[static_cast<size_t>(pa)] -= c_const;
                add_A(pb, pa, c_va);
                add_A(pb, pb, -c_vb);
                reg.b[static_cast<size_t>(pb)] += c_const;
            }
        }

        // 填入通用线性耗散回流耦合边项（若 src_container == drive_door.b 且 return_ratio < 1，整体仍保持 Metzler）
        uint64_t pump_mask = 0;
        for (int p = 0; p < P; ++p) {
            const auto &pl = def.return_edges[static_cast<size_t>(p)];
            const int e = pl.drive_door;
            if (dmode[static_cast<size_t>(e)] != 1) continue;
            const auto &dd = def.doors[static_cast<size_t>(e)];
            const auto &ds = st.doors[static_cast<size_t>(e)];
            const int pa = reg.id_to_pos[static_cast<size_t>(dd.a)];
            const int psrc = reg.id_to_pos[static_cast<size_t>(pl.src_container)];
            const int pdst = reg.id_to_pos[static_cast<size_t>(pl.dst_container)];
            const bool dst_extract = clamped_extract[static_cast<size_t>(pl.dst_container)] != 0;
            if (pa < 0 || psrc < 0 || (!dst_extract && pdst < 0) || clamped_zero[static_cast<size_t>(dd.a)]) continue;
            const bool src_fed_by_drive = (pl.src_container == dd.b);
            if (!src_fed_by_drive && clamped_zero[static_cast<size_t>(pl.src_container)]) continue;
            pump_mask ^= (1ULL << (p % 63)) + static_cast<uint64_t>(p) * 1315423911ULL;
            const auto &pa_p = props[static_cast<size_t>(dd.a)];
            const double kp = ds.conductance * pl.return_ratio;
            const double c_const = kp * (pa_p.h0 - ds.sill_m);
            const double c_va = kp * pa_p.dh_dv;
            if (dst_extract) {
                add_A(reg.acc_point_out, pa, c_va);
                reg.b[static_cast<size_t>(reg.acc_point_out)] += c_const;
                add_extract_coeff(pl.dst_container, pa, c_va);
            } else {
                add_A(pdst, pa, c_va);
                reg.b[static_cast<size_t>(pdst)] += c_const;
            }
            add_A(psrc, pa, -c_va);
            reg.b[static_cast<size_t>(psrc)] -= c_const;
        }

        if (!reuse_csr) {
            // O(nnz log nnz) 直接从稀疏三元组组装严格升序 CSR 与 Metzler 判定，彻底省去 O(N^2) 稠密清零与扫描
            reg.As.n = reg.total_dim;
            reg.As.row_ptr.assign(static_cast<size_t>(reg.total_dim) + 1, 0);
            reg.As.col_idx.clear();
            reg.As.val.clear();
            reg.is_metzler = true;
            if (!ws.triplets.empty()) {
                std::sort(ws.triplets.begin(), ws.triplets.end(), [](const auto &a, const auto &b) {
                    return (a.r != b.r) ? (a.r < b.r) : (a.c < b.c);
                });
                const size_t tsz = ws.triplets.size();
                reg.As.col_idx.reserve(tsz);
                reg.As.val.reserve(tsz);
                int cur_row = 0;
                size_t idx = 0;
                while (idx < tsz) {
                    const int r = ws.triplets[idx].r;
                    const int c = ws.triplets[idx].c;
                    double sum = ws.triplets[idx].v;
                    ++idx;
                    while (idx < tsz && ws.triplets[idx].r == r && ws.triplets[idx].c == c) {
                        sum += ws.triplets[idx].v;
                        ++idx;
                    }
                    if (sum == 0.0) continue;
                    while (cur_row < r) {
                        reg.As.row_ptr[static_cast<size_t>(cur_row + 1)] = static_cast<int>(reg.As.val.size());
                        ++cur_row;
                    }
                    if (r != c && r < reg.M && c < reg.M && sum < -1e-15) {
                        reg.is_metzler = false;
                    }
                    reg.As.col_idx.push_back(c);
                    reg.As.val.push_back(sum);
                }
                const int total_nnz = static_cast<int>(reg.As.val.size());
                while (cur_row < reg.total_dim) {
                    reg.As.row_ptr[static_cast<size_t>(cur_row + 1)] = total_nnz;
                    ++cur_row;
                }
            }
            ws.has_cached_sig = true;
            ws.cached_sig1 = sig1;
            ws.cached_sig2 = sig2;
            ws.cached_total_dim = reg.total_dim;
            ws.cached_M = reg.M;
        }

        // 双 64 位结构哈希（依赖 active_ids、折点、clamped、门模式、导水率、蒸发与泵激活集）
        uint64_t h1 = 1469598103934665603ULL;
        uint64_t h2 = 0x123456789abcdef0ULL;
        auto mix = [&](uint64_t x) {
            h1 ^= x;
            h1 *= 1099511628211ULL;
            h2 ^= (x + 0x9e3779b97f4a7c15ULL);
            h2 = (h2 << 13) | (h2 >> 51);
        };
        mix(static_cast<uint64_t>(reg.total_dim));
        mix(pump_mask);
        uint64_t ev_bits = 0;
        std::memcpy(&ev_bits, &evap_rate, sizeof(ev_bits));
        mix(ev_bits);
        for (int i = 0; i < N; ++i) {
            const uint64_t st_bits = clamped_extract[static_cast<size_t>(i)] ? 2ULL
                    : (clamped_zero[static_cast<size_t>(i)] ? 1ULL : 0ULL);
            mix((static_cast<uint64_t>(i) << 2) | st_bits);
        }
        for (int pos = 0; pos < reg.M; ++pos) {
            const int i = reg.active_ids[static_cast<size_t>(pos)];
            mix((static_cast<uint64_t>(i) << 16) ^ (static_cast<uint64_t>(k_idx[static_cast<size_t>(i)]) << 1) ^
                    uint64_t(clamped_zero[static_cast<size_t>(i)]));
            uint64_t ef_bits = 0;
            std::memcpy(&ef_bits, &st.evap_factor[static_cast<size_t>(i)], sizeof(ef_bits));
            mix(ef_bits);
        }
        for (int e = 0; e < E; ++e) {
            mix((static_cast<uint64_t>(e) << 4) | static_cast<uint64_t>(dmode[static_cast<size_t>(e)]));
            uint64_t kb = 0;
            std::memcpy(&kb, &st.doors[static_cast<size_t>(e)].conductance, sizeof(kb));
            mix(kb);
        }
        reg.key = {h1, h2, reg.total_dim};
    }

    void commit_delta(const LinearRegime &reg, const double *delta, double dt) {
        const double t0 = st.t_s;
        const double t1 = t0 + dt;
        double evap_fix = 0.0;
        double dseep_fix = 0.0;
        double point_out_fix = 0.0;
        for (int pos = 0; pos < reg.M; ++pos) {
            const int i = reg.active_ids[static_cast<size_t>(pos)];
            st.V[static_cast<size_t>(i)] += delta[pos];
            if (st.V[static_cast<size_t>(i)] < 0.0) {
                double deficit = -st.V[static_cast<size_t>(i)];
                if (st.point_sources[static_cast<size_t>(i)] < 0.0) {
                    const double pt_adj = std::min(deficit, (-st.point_sources[static_cast<size_t>(i)]) * dt);
                    point_out_fix -= pt_adj;
                    deficit -= pt_adj;
                }
                if (deficit > 0.0) {
                    evap_fix -= deficit;
                }
                st.V[static_cast<size_t>(i)] = 0.0;
            } else if (delta[pos] < 0.0 && st.V[static_cast<size_t>(i)] > 0.0 && st.V[static_cast<size_t>(i)] <= 1e-12) {
                // 排空跌入 1e-12 休眠阈值时守恒归零，防止亚纳升残值被休眠钳制冻结在非零浮点尾数
                const double rem = st.V[static_cast<size_t>(i)];
                const auto &cd = def.containers[static_cast<size_t>(i)];
                if (cd.seep_rate_ms > 0.0 && cd.seep_target >= 0) {
                    st.V[static_cast<size_t>(cd.seep_target)] += rem;
                } else if (st.point_sources[static_cast<size_t>(i)] < 0.0) {
                    point_out_fix += rem;
                } else if (cd.seep_rate_ms > 0.0) {
                    dseep_fix += rem;
                } else {
                    evap_fix += rem;
                }
                st.V[static_cast<size_t>(i)] = 0.0;
            }
        }
        st.rain_in += delta[reg.acc_rain];
        st.point_in += delta[reg.acc_point_in];
        st.evap_out += delta[reg.acc_evap] + evap_fix;
        st.deep_seep_out += delta[reg.acc_dseep] + dseep_fix;
        st.point_out += delta[reg.acc_point_out] + point_out_fix;
        st.direct_export += delta[reg.acc_export];
        st.t_s = t1;

        // 逐道瀑布延迟门独立结算尾段与滑窗落地（零串账、关闸保留在途水）
        if (reg.num_wf > 0) {
            ws.ensure(static_cast<size_t>(reg.total_dim), static_cast<size_t>(reg.N));
            double norm_a = -1.0;
            bool taylor_ready = false;
            auto ensure_taylor = [&]() {
                if (taylor_ready) return;
                taylor_ready = true;
                norm_a = reg.As.infinity_norm();
                std::fill(ws.wf_x1.begin(), ws.wf_x1.begin() + reg.total_dim, 0.0);
                for (int pos = 0; pos < reg.M; ++pos) {
                    ws.wf_x1[static_cast<size_t>(pos)] = st.V[static_cast<size_t>(reg.active_ids[static_cast<size_t>(pos)])];
                }
                reg.As.mul_vec(ws.wf_x1.data(), ws.wf_d1.data());
                for (int i = 0; i < reg.total_dim; ++i) {
                    ws.wf_d1[static_cast<size_t>(i)] += reg.b[static_cast<size_t>(i)];
                }
                reg.As.mul_vec(ws.wf_d1.data(), ws.wf_d2.data());
                reg.As.mul_vec(ws.wf_d2.data(), ws.wf_d3.data());
            };

            for (size_t e = 0; e < def.doors.size(); ++e) {
                const int wf_slot = def.wf_door_slot[e];
                if (wf_slot < 0) continue;
                const double tau = def.doors[e].waterfall_delay_s;
                const int acc_wf = reg.acc_wf_base + wf_slot;
                const double wf_vol = std::max(0.0, delta[acc_wf]);
                st.cliff_in += wf_vol;

                double landed = 0.0;
                if (dt > tau + 1e-9 && wf_vol > 0.0) {
                    ensure_taylor();
                    double tail_vol = 0.0;
                    if (norm_a * tau <= 0.5) {
                        // 8 阶稀疏 Taylor 积分尾段 [t1 - tau, t1]：
                        // int_{t1-tau}^{t1} q(t) dt = sum_{k=1}^{8} (-1)^{k-1} * (tau^k / k!) * d^{(k)}(t1)
                        // 当 norm_a * tau <= 0.5 时截断误差 < 0.5^9 / 9! ≈ 5.4e-9，且零矩阵指数开销
                        double term_coeff = tau;
                        tail_vol = term_coeff * ws.wf_d1[static_cast<size_t>(acc_wf)];
                        term_coeff *= -tau / 2.0;
                        tail_vol += term_coeff * ws.wf_d2[static_cast<size_t>(acc_wf)];
                        term_coeff *= -tau / 3.0;
                        tail_vol += term_coeff * ws.wf_d3[static_cast<size_t>(acc_wf)];
                        if (norm_a * tau > 0.02) {
                            // 复制 d3 至临时缓冲，避免破坏 ws.wf_d3 影响后续瀑布门
                            std::copy(ws.wf_d3.begin(), ws.wf_d3.begin() + reg.total_dim, ws.wf_head_delta.begin());
                            double *cur = ws.wf_head_delta.data();
                            double *nxt = ws.wf_x0_local.data();
                            for (int k = 4; k <= 8; ++k) {
                                reg.As.mul_vec(cur, nxt);
                                term_coeff *= -tau / static_cast<double>(k);
                                const double add = term_coeff * nxt[acc_wf];
                                tail_vol += add;
                                if (std::abs(add) <= 1e-16 * std::max(1.0, std::abs(tail_vol))) break;
                                std::swap(cur, nxt);
                            }
                        }
                    } else {
                        // 极端刚性时直接用精确积分拆分前段与尾段
                        auto [e_head, f_head] = exact_exp_EF_block(reg.As, reg.total_dim, reg.M, dt - tau);
                        std::fill(ws.wf_x0_local.begin(), ws.wf_x0_local.begin() + reg.total_dim, 0.0);
                        for (int pos = 0; pos < reg.M; ++pos) {
                            ws.wf_x0_local[static_cast<size_t>(pos)] =
                                    st.V[static_cast<size_t>(reg.active_ids[static_cast<size_t>(pos)])] - delta[pos];
                        }
                        reg.As.mul_vec(ws.wf_x0_local.data(), ws.wf_d0_local.data());
                        for (int i = 0; i < reg.total_dim; ++i) {
                            ws.wf_d0_local[static_cast<size_t>(i)] += reg.b[static_cast<size_t>(i)];
                        }
                        f_head.mul_vec(ws.wf_d0_local.data(), ws.wf_head_delta.data());
                        tail_vol = wf_vol - std::clamp(ws.wf_head_delta[static_cast<size_t>(acc_wf)], 0.0, wf_vol);
                    }
                    tail_vol = std::clamp(tail_vol, 0.0, wf_vol);
                    const double head_vol = wf_vol - tail_vol;
                    landed += advance_waterfall_queue(st.wf_queues[e], st.wf_inflight[e], t0, t1 - tau, tau, head_vol);
                    landed += advance_waterfall_queue(st.wf_queues[e], st.wf_inflight[e], t1 - tau, t1, tau, tail_vol);
                } else {
                    landed += advance_waterfall_queue(st.wf_queues[e], st.wf_inflight[e], t0, t1, tau, wf_vol);
                }
                st.wf_landed += landed;
            }
        }
        check_thresholds_with_direction(nullptr, false);
        ++stats.linear_steps;
    }

    void step_dam_breach(double dt, const WeatherSegment *w) {
        build_regime(w, false, nullptr, ws.reg);
        LinearRegime &reg = ws.reg;
        ws.ensure(static_cast<size_t>(reg.total_dim), static_cast<size_t>(reg.N));
        std::fill(ws.x0.begin(), ws.x0.begin() + reg.total_dim, 0.0);
        for (int pos = 0; pos < reg.M; ++pos) ws.x0[static_cast<size_t>(pos)] = st.V[static_cast<size_t>(reg.active_ids[static_cast<size_t>(pos)])];
        reg.As.mul_vec(ws.x0.data(), ws.d0.data());
        for (int i = 0; i < reg.total_dim; ++i) ws.d0[static_cast<size_t>(i)] += reg.b[static_cast<size_t>(i)];

        auto [e_mat, f_mat] = exact_exp_EF_block(reg.As, reg.total_dim, reg.M, dt);
        f_mat.mul_vec(ws.d0.data(), ws.delta.data());
        commit_delta(reg, ws.delta.data(), dt);

        for (size_t e = 0; e < def.doors.size(); ++e) {
            const auto &dd = def.doors[e];
            auto &ds = st.doors[e];
            if (dd.retired || !dd.erodible_boundary || ds.breached || ds.erode_rate <= 0.0) continue;
            const double ha = local_head(dd.a);
            if (ha > ds.sill_m) {
                const double over = ha - ds.sill_m;
                ds.sill_m -= ds.erode_rate * over * dt;
                const double total_drop = ds.init_sill_m - dd.base_sill_m;
                const double worn = ds.init_sill_m - ds.sill_m;
                const double wear_frac = (total_drop > 0.0) ? (worn / total_drop) : 1.0;
                ds.conductance = ds.init_conductance + (dd.max_conductance - ds.init_conductance) * std::clamp(wear_frac, 0.0, 1.0);
                if (wear_frac >= dd.collapse_wear_frac || ds.sill_m <= dd.base_sill_m) {
                    ds.sill_m = dd.base_sill_m;
                    ds.conductance = dd.max_conductance;
                    ds.breached = true;
                    ds.eroding = false;
                    push_event(EventKind::BoundaryYieldCollapsed, def.global_doors[e], -1, ds.sill_m, dd.name);
                }
            } else if (ds.eroding) {
                ds.eroding = false;
                push_event(EventKind::BoundaryOvertopStopped, def.global_doors[e], -1, ds.sill_m, dd.name);
            }
        }
        check_instant_dam_triggers();
        ++stats.breach_steps;
    }

    bool advance_to(double t_target_s, std::string &r_error) {
        const double max_dyadic_dt = opts.dyadic_max_dt_s;
        const int dyadic_levels = opts.dyadic_levels;
        uint64_t guard = 0;

        while (st.t_s < t_target_s - 1e-7) {
            if (++guard > 50000000ULL) {
                r_error = "纯容器求解步数超过安全上限，疑似陷入零步长震荡";
                return false;
            }
            check_instant_dam_triggers();
            auto [w, hard_limit] = query_weather(st.t_s, t_target_s);
            if (hard_limit <= st.t_s + 1e-9) {
                hard_limit = t_target_s;
            }

            if (any_dam_eroding()) {
                const double dt = std::min(opts.breach_dt_s, hard_limit - st.t_s);
                if (dt > 1e-9) step_dam_breach(dt, w);
                continue;
            }

            // O(1) 纯休眠快径：全分量零水、零雨、零在途水且无激活阈值待降
            if (opts.folded) {
                bool idle = true;
                for (size_t i = 0; i < def.containers.size(); ++i) {
                    if (def.containers[i].retired) continue;
                    if (st.V[i] > 1e-12) { idle = false; break; }
                    if (w && def.containers[i].rain_area_m2 > 0.0 &&
                            rain_rate_for_zone(*w, def.containers[i].rain_zone) > 0.0) {
                        idle = false;
                        break;
                    }
                    if (st.point_sources[i] > 1e-15) {
                        idle = false;
                        break;
                    }
                }
                if (idle) {
                    for (double wf : st.wf_inflight) {
                        if (wf > 0.0) { idle = false; break; }
                    }
                }
                if (idle) {
                    for (uint8_t act : st.threshold_active) {
                        if (act) { idle = false; break; }
                    }
                }
                if (idle) {
                    stats.dormant_skipped_slots += static_cast<uint64_t>(def.containers.size());
                    st.t_s = hard_limit;
                    ++stats.linear_steps;
                    continue;
                }
            }

            const auto td_b0 = opts.collect_diag ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
            build_regime(w, opts.folded, nullptr, ws.reg);
            if (opts.collect_diag) {
                stats.ms_build += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - td_b0).count();
            }
            LinearRegime &reg = ws.reg;
            if (opts.folded) {
                stats.dormant_skipped_slots += static_cast<uint64_t>(reg.N - reg.M);
            }

            ws.ensure(static_cast<size_t>(reg.total_dim), static_cast<size_t>(reg.N));
            std::fill(ws.x0.begin(), ws.x0.begin() + reg.total_dim, 0.0);
            for (int pos = 0; pos < reg.M; ++pos) {
                ws.x0[static_cast<size_t>(pos)] = st.V[static_cast<size_t>(reg.active_ids[static_cast<size_t>(pos)])];
            }
            reg.As.mul_vec(ws.x0.data(), ws.d0.data());
            for (int i = 0; i < reg.total_dim; ++i) ws.d0[static_cast<size_t>(i)] += reg.b[static_cast<size_t>(i)];

            // 检测恰好位于折点/门槛且正跨出区间，带单侧方向重建
            bool need_hint = false;
            std::fill(ws.dv_hint.begin(), ws.dv_hint.begin() + reg.N, 0.0);
            for (int pos = 0; pos < reg.M; ++pos) {
                const int id = reg.active_ids[static_cast<size_t>(pos)];
                ws.dv_hint[static_cast<size_t>(id)] = ws.d0[static_cast<size_t>(pos)];
                const double tol_k = 1e-9 * std::max(1.0, std::abs(ws.x0[static_cast<size_t>(pos)]));
                if ((ws.x0[static_cast<size_t>(pos)] >= reg.v_hi[static_cast<size_t>(pos)] - tol_k && ws.d0[static_cast<size_t>(pos)] > 1e-12) ||
                        (ws.x0[static_cast<size_t>(pos)] <= reg.v_lo[static_cast<size_t>(pos)] + tol_k && ws.d0[static_cast<size_t>(pos)] < -1e-12)) {
                    need_hint = true;
                }
            }
            if (!need_hint && !reg.extract_bounds.empty()) {
                for (const auto &eb : reg.extract_bounds) {
                    const double eps_m = 1e-11 * std::max(1.0, eb.sink_demand);
                    if (eb.margin <= eps_m) {
                        double din = 0.0;
                        for (const auto &kv : eb.coeffs) din += kv.second * ws.d0[static_cast<size_t>(kv.first)];
                        if (din > 1e-12) {
                            need_hint = true;
                            break;
                        }
                    }
                }
            }
            if (need_hint) {
                build_regime(w, opts.folded, ws.dv_hint.data(), ws.reg);
                ws.ensure(static_cast<size_t>(reg.total_dim), static_cast<size_t>(reg.N));
                std::fill(ws.x0.begin(), ws.x0.begin() + reg.total_dim, 0.0);
                for (int pos = 0; pos < reg.M; ++pos) {
                    ws.x0[static_cast<size_t>(pos)] = st.V[static_cast<size_t>(reg.active_ids[static_cast<size_t>(pos)])];
                }
                reg.As.mul_vec(ws.x0.data(), ws.d0.data());
                for (int i = 0; i < reg.total_dim; ++i) ws.d0[static_cast<size_t>(i)] += reg.b[static_cast<size_t>(i)];
                std::fill(ws.dv_hint.begin(), ws.dv_hint.begin() + reg.N, 0.0);
                for (int pos = 0; pos < reg.M; ++pos) {
                    ws.dv_hint[static_cast<size_t>(reg.active_ids[static_cast<size_t>(pos)])] = ws.d0[static_cast<size_t>(pos)];
                }
            }

            // 在迈步前按精确瞬间方向触发几何门槛穿越事件（不晚报大步长、无经验偏移）
            check_thresholds_with_direction(ws.dv_hint.data(), true);

            // 检查可冲刷堤坝是否恰好顶到坝顶且蓄水位正在抬升
            bool started_erosion = false;
            for (size_t e = 0; e < def.doors.size(); ++e) {
                const auto &dd = def.doors[e];
                auto &ds = st.doors[e];
                if (dd.retired || !dd.erodible_boundary || ds.breached || ds.erode_rate <= 0.0) continue;
                const int pa = reg.id_to_pos[static_cast<size_t>(dd.a)];
                if (pa >= 0 && local_head(dd.a) >= ds.sill_m - 1e-6 && ws.d0[static_cast<size_t>(pa)] > 1e-9) {
                    if (!ds.eroding) {
                        ds.eroding = true;
                        push_event(EventKind::BoundaryOvertopStart, def.global_doors[e], -1, local_head(dd.a), dd.name);
                    }
                    const double dt = std::min(opts.breach_dt_s, hard_limit - st.t_s);
                    if (dt > 1e-9) step_dam_breach(dt, w);
                    started_erosion = true;
                    break;
                }
            }
            if (started_erosion) continue;

            // 若当前分量所有容器都休眠且无任何在途瀑布水，可直接跨越整个天气段！
            if (opts.folded && reg.M == 0) {
                bool any_inflight = false;
                for (double wf : st.wf_inflight) {
                    if (wf > 0.0) { any_inflight = true; break; }
                }
                if (!any_inflight) {
                    const double dt_jump = hard_limit - st.t_s;
                    st.rain_in += reg.b[static_cast<size_t>(reg.acc_rain)] * dt_jump;
                    st.point_out += reg.b[static_cast<size_t>(reg.acc_point_out)] * dt_jump;
                    st.t_s = hard_limit;
                    ++stats.linear_steps;
                    continue;
                }
            }

            for (int pos = 0; pos < reg.M; ++pos) {
                if (reg.v_lo[static_cast<size_t>(pos)] > ws.x0[static_cast<size_t>(pos)]) {
                    reg.v_lo[static_cast<size_t>(pos)] = ws.x0[static_cast<size_t>(pos)];
                }
                if (reg.v_hi[static_cast<size_t>(pos)] < ws.x0[static_cast<size_t>(pos)]) {
                    reg.v_hi[static_cast<size_t>(pos)] = ws.x0[static_cast<size_t>(pos)];
                }
            }

            for (int i = 0; i < reg.total_dim; ++i) {
                if (ws.d0[static_cast<size_t>(i)] >= 0.0) {
                    ws.d0_pos[static_cast<size_t>(i)] = ws.d0[static_cast<size_t>(i)];
                    ws.d0_neg[static_cast<size_t>(i)] = 0.0;
                } else {
                    ws.d0_pos[static_cast<size_t>(i)] = 0.0;
                    ws.d0_neg[static_cast<size_t>(i)] = -ws.d0[static_cast<size_t>(i)];
                }
            }

            // 严格安全界检查：Metzler 时使用精确正负分解；非 Metzler 时退化为绝对值保守界
            // 利用 BlockF 升序 CSR 索引跳过全部精确零项，保持 IEEE-754 加法序严格一致
            // F1: last_fail_pos 优先探查上次越界容器，失败时 O(1) 立即退出，零影响判定结果
            int last_fail_pos = 0;
            auto check_row_safe = [&](const BlockF &f_mat, int pos, bool record_diag) -> bool {
                const int * __restrict rp = f_mat.nz_row_ptr.data();
                const int * __restrict ci = f_mat.nz_col_idx.data();
                const double * __restrict vv = f_mat.nz_val.data();
                const int end = rp[pos + 1];
                const double tol = 1e-9 * std::max(1.0, std::abs(ws.x0[static_cast<size_t>(pos)]));
                if (reg.is_metzler) {
                    double up = 0.0;
                    double dn = 0.0;
                    for (int p = rp[pos]; p < end; ++p) {
                        const double fij = vv[p];
                        const int j = ci[p];
                        up += fij * ws.d0_pos[static_cast<size_t>(j)];
                        dn += fij * ws.d0_neg[static_cast<size_t>(j)];
                    }
                    if (ws.x0[static_cast<size_t>(pos)] + up > reg.v_hi[static_cast<size_t>(pos)] + tol ||
                            ws.x0[static_cast<size_t>(pos)] - dn < reg.v_lo[static_cast<size_t>(pos)] - tol) {
                        if (record_diag && opts.collect_diag) {
                            const double net = up - dn;
                            const int lc = reg.active_ids[static_cast<size_t>(pos)];
                            if (ws.x0[static_cast<size_t>(pos)] + net > reg.v_hi[static_cast<size_t>(pos)] + tol ||
                                    ws.x0[static_cast<size_t>(pos)] + net < reg.v_lo[static_cast<size_t>(pos)] - tol) {
                                ++stats.bound_true_rejects;
                                ++diag_true_rej[static_cast<size_t>(lc)];
                            } else {
                                ++stats.bound_env_rejects;
                                ++diag_env_rej[static_cast<size_t>(lc)];
                            }
                        }
                        last_fail_pos = pos;
                        return false;
                    }
                } else {
                    double rad = 0.0;
                    for (int p = rp[pos]; p < end; ++p) {
                        rad += std::abs(vv[p]) * std::abs(ws.d0[static_cast<size_t>(ci[p])]);
                    }
                    if (ws.x0[static_cast<size_t>(pos)] + rad > reg.v_hi[static_cast<size_t>(pos)] + tol ||
                            ws.x0[static_cast<size_t>(pos)] - rad < reg.v_lo[static_cast<size_t>(pos)] - tol) {
                        last_fail_pos = pos;
                        return false;
                    }
                }
                return true;
            };
            auto is_safe = [&](const BlockF &f_mat, bool record_diag = false) -> bool {
                const int m = reg.M;
                const int * __restrict rp = f_mat.nz_row_ptr.data();
                const int * __restrict ci = f_mat.nz_col_idx.data();
                const double * __restrict vv = f_mat.nz_val.data();
                if (m > 0) {
                    const int hint = (last_fail_pos >= 0 && last_fail_pos < m) ? last_fail_pos : 0;
                    if (!check_row_safe(f_mat, hint, record_diag)) return false;
                    for (int pos = 0; pos < m; ++pos) {
                        if (pos == hint) continue;
                        if (!check_row_safe(f_mat, pos, record_diag)) return false;
                    }
                }
                if (reg.is_metzler) {
                    for (const auto &eb : reg.extract_bounds) {
                        double max_dq = 0.0;
                        for (const auto &kv : eb.coeffs) {
                            double up = 0.0;
                            const int r = kv.first;
                            const int end = rp[r + 1];
                            for (int p = rp[r]; p < end; ++p) {
                                up += vv[p] * ws.d0_pos[static_cast<size_t>(ci[p])];
                            }
                            max_dq += kv.second * up;
                        }
                        if (max_dq > eb.margin + 1e-11 * std::max(1.0, eb.sink_demand)) {
                            return false;
                        }
                    }
                } else {
                    for (const auto &eb : reg.extract_bounds) {
                        double max_dq = 0.0;
                        for (const auto &kv : eb.coeffs) {
                            double rad = 0.0;
                            const int r = kv.first;
                            const int end = rp[r + 1];
                            for (int p = rp[r]; p < end; ++p) {
                                rad += std::abs(vv[p]) * std::abs(ws.d0[static_cast<size_t>(ci[p])]);
                            }
                            max_dq += std::abs(kv.second) * rad;
                        }
                        if (max_dq > eb.margin + 1e-11 * std::max(1.0, eb.sink_demand)) {
                            return false;
                        }
                    }
                }
                return true;
            };

            const double rem = hard_limit - st.t_s;
            const double max_dt = opts.folded ? rem : std::min(rem, opts.unfolded_dt_s);
            bool stepped = false;

            // 展开基准轨道（零跳过步进，仅缓存固定步长 F(dt)）
            if (!opts.folded && std::abs(max_dt - opts.unfolded_dt_s) <= 1e-9) {
                auto fit = cache.fixed_cache.find(reg.key);
                const BlockF *f_fix = nullptr;
                if (fit == cache.fixed_cache.end() || std::abs(fit->second.first - opts.unfolded_dt_s) > 1e-9) {
                    auto [et, ft] = exact_exp_EF_block(reg.As, reg.total_dim, reg.M, opts.unfolded_dt_s);
                    cache.fixed_cache[reg.key] = {opts.unfolded_dt_s, std::move(ft)};
                    f_fix = &cache.fixed_cache[reg.key].second;
                    ++stats.exp_cache_builds;
                } else {
                    f_fix = &fit->second.second;
                    ++stats.exp_cache_hits;
                }
                while (st.t_s + opts.unfolded_dt_s <= hard_limit + 1e-9) {
                    for (int pos = 0; pos < reg.M; ++pos) {
                        ws.x0[static_cast<size_t>(pos)] = st.V[static_cast<size_t>(reg.active_ids[static_cast<size_t>(pos)])];
                    }
                    reg.As.mul_vec(ws.x0.data(), ws.d0.data());
                    for (int i = 0; i < reg.total_dim; ++i) {
                        ws.d0[static_cast<size_t>(i)] += reg.b[static_cast<size_t>(i)];
                        if (ws.d0[static_cast<size_t>(i)] >= 0.0) {
                            ws.d0_pos[static_cast<size_t>(i)] = ws.d0[static_cast<size_t>(i)];
                            ws.d0_neg[static_cast<size_t>(i)] = 0.0;
                        } else {
                            ws.d0_pos[static_cast<size_t>(i)] = 0.0;
                            ws.d0_neg[static_cast<size_t>(i)] = -ws.d0[static_cast<size_t>(i)];
                        }
                    }
                    if (!is_safe(*f_fix)) break;
                    f_fix->mul_vec(ws.d0.data(), ws.delta.data());
                    commit_delta(reg, ws.delta.data(), opts.unfolded_dt_s);
                    stepped = true;

                    bool near_edge = false;
                    for (int pos = 0; pos < reg.M; ++pos) {
                        const double xv = st.V[static_cast<size_t>(reg.active_ids[static_cast<size_t>(pos)])];
                        const double tol_k = 1e-11 * std::max(1.0, std::abs(xv));
                        if (xv >= reg.v_hi[static_cast<size_t>(pos)] - tol_k ||
                                xv <= reg.v_lo[static_cast<size_t>(pos)] + tol_k) {
                            near_edge = true;
                            break;
                        }
                    }
                    if (near_edge || any_dam_eroding() || !reg.extract_bounds.empty()) break;
                }
                if (stepped) continue;
            }

            DyadicExp *dexp = nullptr;
            auto get_dexp = [&]() -> DyadicExp * {
                if (dexp) return dexp;
                auto it = cache.exp_cache.find(reg.key);
                if (it == cache.exp_cache.end()) {
                    const auto td_e0 = opts.collect_diag ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                    DyadicExp built = init_dyadic_exp(reg.As, reg.total_dim, reg.M, max_dyadic_dt, dyadic_levels);
                    if (opts.collect_diag) {
                        stats.ms_exp += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - td_e0).count();
                    }
                    auto [ins_it, ok] = cache.exp_cache.emplace(reg.key, std::move(built));
                    (void)ok;
                    dexp = &ins_it->second;
                    ++stats.exp_cache_builds;
                } else {
                    dexp = &it->second;
                    ++stats.exp_cache_hits;
                }
                return dexp;
            };

            // 折叠快进轨道：F1 从稀疏 Taylor 锚点层按需向上倍增 + 区间内自适应重复顶层步
            DyadicExp *active_de = nullptr;
            if (opts.folded) {
                DyadicExp *de = get_dexp();
                active_de = de;
                int cap_level = 0;
                while (cap_level < de->max_level &&
                        de->base_dt * static_cast<double>(1 << (cap_level + 1)) <= rem + 1e-9) {
                    ++cap_level;
                }
                if (!reg.is_metzler) {
                    const auto td_e0 = opts.collect_diag ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                    extend_dyadic_exp(*de, cap_level);
                    if (opts.collect_diag) {
                        stats.ms_exp += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - td_e0).count();
                    }
                } else {
                    while (de->built_level < cap_level && is_safe(de->F[static_cast<size_t>(de->built_level)], true)) {
                        const auto td_e0 = opts.collect_diag ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                        extend_dyadic_exp(*de, de->built_level + 1);
                        if (opts.collect_diag) {
                            stats.ms_exp += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - td_e0).count();
                        }
                    }
                }

                bool first = true;
                const int top_avail = std::min(cap_level, de->built_level);
                int cur_level = top_avail;
                while (cur_level >= 0) {
                    const double cur_rem = hard_limit - st.t_s;
                    if (cur_rem <= 1e-7) break;
                    const double h = de->base_dt * static_cast<double>(1 << cur_level);
                    if (h > cur_rem + 1e-9) {
                        --cur_level;
                        continue;
                    }
                    if (stepped) {
                        for (int pos = 0; pos < reg.M; ++pos) {
                            ws.x0[static_cast<size_t>(pos)] = st.V[static_cast<size_t>(reg.active_ids[static_cast<size_t>(pos)])];
                        }
                        reg.As.mul_vec(ws.x0.data(), ws.d0.data());
                        for (int i = 0; i < reg.total_dim; ++i) {
                            ws.d0[static_cast<size_t>(i)] += reg.b[static_cast<size_t>(i)];
                            if (ws.d0[static_cast<size_t>(i)] >= 0.0) {
                                ws.d0_pos[static_cast<size_t>(i)] = ws.d0[static_cast<size_t>(i)];
                                ws.d0_neg[static_cast<size_t>(i)] = 0.0;
                            } else {
                                ws.d0_pos[static_cast<size_t>(i)] = 0.0;
                                ws.d0_neg[static_cast<size_t>(i)] = -ws.d0[static_cast<size_t>(i)];
                            }
                        }
                    }
                    if (!first) ++stats.bisections;
                    first = false;
                    const auto td_s0 = opts.collect_diag ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                    const bool ok_safe = is_safe(de->F[static_cast<size_t>(cur_level)], true);
                    if (opts.collect_diag) {
                        stats.ms_safe += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - td_s0).count();
                    }
                    if (ok_safe) {
                        const double h_use = std::min(cur_rem, h);
                        const auto td_m0 = opts.collect_diag ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                        de->F[static_cast<size_t>(cur_level)].mul_vec(ws.d0.data(), ws.delta.data());
                        if (opts.collect_diag) {
                            stats.ms_mul += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - td_m0).count();
                        }
                        commit_delta(reg, ws.delta.data(), h_use);
                        if (opts.collect_diag) ++stats.level_hist[static_cast<size_t>(std::min(cur_level, 19))];
                        stepped = true;
                        if (hard_limit - st.t_s <= 1e-7 || any_dam_eroding() || !reg.extract_bounds.empty()) break;
                        bool near_edge = false;
                        for (int pos = 0; pos < reg.M; ++pos) {
                            const double xv = st.V[static_cast<size_t>(reg.active_ids[static_cast<size_t>(pos)])];
                            const double tol_k = 1e-11 * std::max(1.0, std::abs(xv));
                            if (xv >= reg.v_hi[static_cast<size_t>(pos)] - tol_k ||
                                    xv <= reg.v_lo[static_cast<size_t>(pos)] + tol_k) {
                                near_edge = true;
                                break;
                            }
                        }
                        if (near_edge) break;
                        if (cur_level < top_avail) {
                            --cur_level;
                        }
                    } else {
                        --cur_level;
                    }
                }
            } else {
                DyadicExp *de = get_dexp();
                active_de = de;
                int cap_level = 0;
                while (cap_level < de->max_level &&
                        de->base_dt * static_cast<double>(1 << (cap_level + 1)) <= max_dt + 1e-9) {
                    ++cap_level;
                }
                if (!reg.is_metzler) {
                    extend_dyadic_exp(*de, cap_level);
                } else {
                    while (de->built_level < cap_level && is_safe(de->F[static_cast<size_t>(de->built_level)])) {
                        extend_dyadic_exp(*de, de->built_level + 1);
                    }
                }
                for (int level = std::min(cap_level, de->built_level); level >= 0; --level) {
                    const double h = de->base_dt * static_cast<double>(1 << level);
                    if (h > max_dt + 1e-9) continue;
                    ++stats.bisections;
                    if (is_safe(de->F[static_cast<size_t>(level)])) {
                        de->F[static_cast<size_t>(level)].mul_vec(ws.d0.data(), ws.delta.data());
                        commit_delta(reg, ws.delta.data(), h);
                        stepped = true;
                        break;
                    }
                }
            }

            if (!stepped) {
                const double h_cap = std::min(max_dt, active_de ? active_de->base_dt : (max_dyadic_dt / static_cast<double>(1 << dyadic_levels)));
                const double norm_a = reg.As.infinity_norm();
                if (norm_a * h_cap <= 0.05 && reg.is_metzler) {
                    const auto td_t0 = opts.collect_diag ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                    for (int i = 0; i < reg.total_dim; ++i) {
                        ws.p1[static_cast<size_t>(i)] = ws.d0_pos[static_cast<size_t>(i)];
                        ws.n1[static_cast<size_t>(i)] = ws.d0_neg[static_cast<size_t>(i)];
                        ws.v1[static_cast<size_t>(i)] = ws.d0[static_cast<size_t>(i)];
                    }
                    reg.As.mul_vec(ws.p1.data(), ws.p2.data());
                    reg.As.mul_vec(ws.p2.data(), ws.p3.data());
                    reg.As.mul_vec(ws.p3.data(), ws.p4.data());
                    reg.As.mul_vec(ws.n1.data(), ws.n2.data());
                    reg.As.mul_vec(ws.n2.data(), ws.n3.data());
                    reg.As.mul_vec(ws.n3.data(), ws.n4.data());
                    reg.As.mul_vec(ws.v1.data(), ws.v2.data());
                    reg.As.mul_vec(ws.v2.data(), ws.v3.data());
                    reg.As.mul_vec(ws.v3.data(), ws.v4.data());
                    reg.As.mul_vec(ws.v4.data(), ws.v5.data());

                    auto is_safe_taylor = [&](double h) -> bool {
                        const double c1 = h;
                        const double c2 = 0.5 * h * h;
                        const double c3 = (h * h * h) / 6.0;
                        const double c4 = (c3 * h) * 0.25;
                        for (int pos = 0; pos < reg.M; ++pos) {
                            const size_t idx = static_cast<size_t>(pos);
                            const double up = c1 * ws.p1[idx] + c2 * ws.p2[idx] + c3 * ws.p3[idx] + c4 * ws.p4[idx];
                            const double dn = c1 * ws.n1[idx] + c2 * ws.n2[idx] + c3 * ws.n3[idx] + c4 * ws.n4[idx];
                            const double tol = 1e-11 * std::max(1.0, std::abs(ws.x0[idx]));
                            if (ws.x0[idx] + up > reg.v_hi[idx] + tol || ws.x0[idx] - dn < reg.v_lo[idx] - tol) {
                                return false;
                            }
                        }
                        for (const auto &eb : reg.extract_bounds) {
                            double max_dq = 0.0;
                            for (const auto &kv : eb.coeffs) {
                                const size_t idx = static_cast<size_t>(kv.first);
                                const double up = c1 * ws.p1[idx] + c2 * ws.p2[idx] + c3 * ws.p3[idx] + c4 * ws.p4[idx];
                                max_dq += kv.second * up;
                            }
                            if (max_dq > eb.margin + 1e-11 * std::max(1.0, eb.sink_demand)) {
                                return false;
                            }
                        }
                        return true;
                    };

                    double h_step = h_cap;
                    if (!is_safe_taylor(h_cap)) {
                        double lo = 0.0;
                        double hi = h_cap;
                        for (int iter = 0; iter < 18 && (hi - lo) > 1e-3; ++iter) {
                            const double mid = 0.5 * (lo + hi);
                            ++stats.bisections;
                            if (is_safe_taylor(mid)) lo = mid;
                            else hi = mid;
                        }
                        h_step = std::min(h_cap, std::max(hi, 1e-3));
                    }
                    const double c1 = h_step;
                    const double c2 = 0.5 * h_step * h_step;
                    const double c3 = (h_step * h_step * h_step) / 6.0;
                    const double c4 = (c3 * h_step) * 0.25;
                    const double c5 = (c4 * h_step) * 0.2;
                    for (int i = 0; i < reg.total_dim; ++i) {
                        const size_t idx = static_cast<size_t>(i);
                        ws.delta[idx] = c1 * ws.v1[idx] + c2 * ws.v2[idx] + c3 * ws.v3[idx] +
                                c4 * ws.v4[idx] + c5 * ws.v5[idx];
                    }
                    commit_delta(reg, ws.delta.data(), h_step);
                    if (opts.collect_diag) {
                        ++stats.taylor_steps;
                        stats.ms_taylor += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - td_t0).count();
                    }
                } else {
                    double lo = 0.0;
                    double hi = h_cap;
                    for (int iter = 0; iter < 12; ++iter) {
                        const double mid = 0.5 * (lo + hi);
                        auto [em, fm] = exact_exp_EF_block(reg.As, reg.total_dim, reg.M, mid);
                        ++stats.bisections;
                        if (is_safe(fm)) lo = mid;
                        else hi = mid;
                    }
                    const double h_step = std::min(max_dt, std::max(hi, 1e-3));
                    auto [ef, ff] = exact_exp_EF_block(reg.As, reg.total_dim, reg.M, h_step);
                    ff.mul_vec(ws.d0.data(), ws.delta.data());
                    commit_delta(reg, ws.delta.data(), h_step);
                }
            }
        }
        return true;
    }
};

bool is_topology_mutation(ActionKind kind) {
    return kind == ActionKind::ReshapeContainer ||
            kind == ActionKind::SplitContainer ||
            kind == ActionKind::AddTopology ||
            kind == ActionKind::RetireContainer ||
            kind == ActionKind::MergeContainers;
}

uint64_t comp_signature_hash(const ComponentDef &cd) {
    uint64_t h = 0xcbf29ce484222325ULL;
    auto mix = [&](uint64_t x) {
        h ^= x + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    };
    auto mix_d = [&](double v) {
        uint64_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        mix(bits);
    };
    mix(cd.global_containers.size());
    mix(cd.global_doors.size());
    mix(cd.global_return_edges.size());
    for (int32_t gc : cd.global_containers) mix(static_cast<uint64_t>(gc));
    for (const auto &c : cd.containers) {
        mix(c.knots.size());
        for (const auto &k : c.knots) {
            mix_d(k.volume_m3); mix_d(k.head_m); mix_d(k.area_m2); mix_d(k.seep_area_m2);
        }
        mix_d(c.rain_area_m2); mix_d(c.seep_rate_ms);
        mix(static_cast<uint64_t>(c.seep_target + 1));
        mix(static_cast<uint64_t>(c.rain_zone));
        mix(c.retired ? 1ULL : 0ULL);
        mix(c.threshold_events.size());
        for (const auto &ev : c.threshold_events) {
            mix(static_cast<uint64_t>(ev.knot_index + 1));
            mix_d(resolve_threshold_volume(c, ev));
            mix((ev.trigger_on_rising ? 1ULL : 0ULL) | (ev.trigger_on_falling ? 2ULL : 0ULL));
        }
    }
    for (const auto &d : cd.doors) {
        mix(static_cast<uint64_t>(d.a));
        mix(static_cast<uint64_t>(d.b + 1));
        mix_d(d.sill_m); mix_d(d.waterfall_delay_s);
        mix((d.two_way ? 1ULL : 0ULL) | (d.feeds_waterfall ? 2ULL : 0ULL) |
                (d.erodible_boundary ? 4ULL : 0ULL) | (d.retired ? 8ULL : 0ULL));
        if (d.erodible_boundary) {
            mix_d(d.base_sill_m); mix_d(d.max_conductance); mix_d(d.collapse_wear_frac);
        }
    }
    for (const auto &p : cd.return_edges) {
        mix(static_cast<uint64_t>(p.drive_door));
        mix(static_cast<uint64_t>(p.src_container));
        mix(static_cast<uint64_t>(p.dst_container));
        mix_d(p.return_ratio);
    }
    return h;
}

std::vector<int32_t> compute_threshold_offsets(const GraphDef &g) {
    std::vector<int32_t> offsets(g.containers.size(), 0);
    int32_t total = 0;
    for (size_t i = 0; i < g.containers.size(); ++i) {
        offsets[i] = total;
        total += static_cast<int32_t>(g.containers[i].threshold_events.size());
    }
    return offsets;
}

void sync_container_thresholds(const GraphDef &g, int32_t c_idx,
        const std::vector<int32_t> &threshold_offsets, WorldState &state) {
    if (c_idx < 0 || static_cast<size_t>(c_idx) >= g.containers.size()) return;
    const auto &cd = g.containers[static_cast<size_t>(c_idx)];
    const double v = state.volumes_m3[static_cast<size_t>(c_idx)];
    const int32_t base = threshold_offsets[static_cast<size_t>(c_idx)];
    for (size_t k = 0; k < cd.threshold_events.size(); ++k) {
        const auto &te = cd.threshold_events[k];
        const double vt = resolve_threshold_volume(cd, te);
        uint8_t &active = state.threshold_active[static_cast<size_t>(base + k)];
        if (!active && te.trigger_on_rising && ((vt == 0.0) ? (v > 1e-9) : (v > vt + 1e-9))) {
            active = 1;
            state.events.push_back({state.t_s, EventKind::ThresholdUp, c_idx, static_cast<int32_t>(k), v, te.label});
        } else if (active && te.trigger_on_falling && ((vt == 0.0) ? (v <= 1e-11) : (v < vt - 1e-9))) {
            active = 0;
            state.events.push_back({state.t_s, EventKind::ThresholdDown, c_idx, static_cast<int32_t>(k), v, te.label});
        }
    }
}

bool apply_topology_mutation_checked(GraphDef &g, WorldState &state, const ActionDef &act,
        uint32_t act_idx, std::vector<int32_t> &r_threshold_offsets, std::string &r_error) {
    if (!validate_single_action(g, act, r_error)) return false;

    GraphDef cand_g = g;
    WorldState cand_st = state;

    if (act.kind == ActionKind::ReshapeContainer) {
        const int32_t idx = act.idx1;
        auto &cd = cand_g.containers[static_cast<size_t>(idx)];
        cd.knots = act.mutation->new_knots;
        if (act.mutation->new_rain_area_m2 >= 0.0) {
            cd.rain_area_m2 = act.mutation->new_rain_area_m2;
        }
        if (act.mutation->new_seep_rate_ms >= 0.0) {
            cd.seep_rate_ms = act.mutation->new_seep_rate_ms;
        }
        const double new_bed = cd.knots[0].head_m;
        for (size_t e = 0; e < cand_g.doors.size(); ++e) {
            auto &dd = cand_g.doors[e];
            auto &ds = cand_st.doors[e];
            if (dd.a == idx || (dd.two_way && dd.b == idx)) {
                if (dd.sill_m < new_bed) dd.sill_m = new_bed;
                if (ds.sill_m < new_bed) ds.sill_m = new_bed;
                if (ds.init_sill_m < new_bed) ds.init_sill_m = new_bed;
                if (dd.erodible_boundary && dd.base_sill_m < new_bed) dd.base_sill_m = new_bed;
            }
        }
        if (!validate_graph(cand_g, r_error)) return false;
        // 严格保持水量不变，按新形状重判阈值事件
        sync_container_thresholds(cand_g, idx, r_threshold_offsets, cand_st);
    } else if (act.kind == ActionKind::SplitContainer) {
        const int32_t src = act.idx1;
        const int32_t new_idx = static_cast<int32_t>(cand_g.containers.size());
        const double v_orig = cand_st.volumes_m3[static_cast<size_t>(src)];
        const double h_before = volume_to_head(cand_g.containers[static_cast<size_t>(src)], v_orig);
        const auto &m = *act.mutation;

        cand_g.containers[static_cast<size_t>(src)] = m.split_part_a;
        cand_g.containers.push_back(m.split_part_b);
        for (int32_t did : m.move_doors_to_b) {
            auto &dd = cand_g.doors[static_cast<size_t>(did)];
            auto &ds = cand_st.doors[static_cast<size_t>(did)];
            if (dd.a == src) dd.a = new_idx;
            else if (dd.b == src) dd.b = new_idx;
            if (dd.a == new_idx || (dd.two_way && dd.b == new_idx)) {
                const double bed_b = m.split_part_b.knots[0].head_m;
                if (dd.sill_m < bed_b) dd.sill_m = bed_b;
                if (ds.sill_m < bed_b) ds.sill_m = bed_b;
                if (ds.init_sill_m < bed_b) ds.init_sill_m = bed_b;
            }
        }
        cand_g.doors.push_back(m.split_door);
        const DoorDef &sd = m.split_door;
        cand_st.doors.push_back({sd.sill_m, sd.sill_m, sd.conductance, sd.conductance,
                sd.erode_rate, sd.pressure_limit_head_m, false, false});
        cand_st.waterfall_queues.emplace_back();
        cand_st.waterfall_inflight_m3.push_back(0.0);

        if (!validate_graph(cand_g, r_error)) return false;

        // 按拆前水位高程守恒分水，确保 va + vb == v_orig 精确无损
        double va = 0.0;
        double vb = 0.0;
        if (v_orig > 0.0) {
            const double va_nat = head_to_volume(cand_g.containers[static_cast<size_t>(src)], h_before);
            const double vb_nat = head_to_volume(cand_g.containers[static_cast<size_t>(new_idx)], h_before);
            if (va_nat + vb_nat > 1e-12) {
                va = v_orig * (va_nat / (va_nat + vb_nat));
                vb = v_orig - va;
            } else {
                const double aa = (m.split_part_a.knots.size() >= 2) ? m.split_part_a.knots[1].area_m2 : 0.0;
                const double ab = (m.split_part_b.knots.size() >= 2) ? m.split_part_b.knots[1].area_m2 : 0.0;
                const double ratio = (aa + ab > 1e-12) ? (aa / (aa + ab)) : 0.5;
                va = v_orig * ratio;
                vb = v_orig - va;
            }
        }
        cand_st.volumes_m3[static_cast<size_t>(src)] = va;
        cand_st.volumes_m3.push_back(vb);
        cand_st.evap_factors.push_back(m.split_part_b.evap_factor);
        cand_st.point_sources_m3s.push_back(0.0);

        auto new_offsets = compute_threshold_offsets(cand_g);
        const size_t new_total_th = new_offsets.empty() ? 0
                : static_cast<size_t>(new_offsets.back()) + cand_g.containers.back().threshold_events.size();
        std::vector<uint8_t> new_th(new_total_th, 0);
        for (int32_t i = 0; i < new_idx; ++i) {
            if (i == src) continue;
            const auto &cd = cand_g.containers[static_cast<size_t>(i)];
            const int32_t old_base = r_threshold_offsets[static_cast<size_t>(i)];
            const int32_t new_base = new_offsets[static_cast<size_t>(i)];
            for (size_t k = 0; k < cd.threshold_events.size(); ++k) {
                new_th[static_cast<size_t>(new_base + k)] = cand_st.threshold_active[static_cast<size_t>(old_base + k)];
            }
        }
        for (int32_t target_c : {src, new_idx}) {
            const auto &cd = cand_g.containers[static_cast<size_t>(target_c)];
            const double v = cand_st.volumes_m3[static_cast<size_t>(target_c)];
            const int32_t new_base = new_offsets[static_cast<size_t>(target_c)];
            for (size_t k = 0; k < cd.threshold_events.size(); ++k) {
                const double vt = resolve_threshold_volume(cd, cd.threshold_events[k]);
                new_th[static_cast<size_t>(new_base + k)] = (v > vt + 1e-9) ? 1 : 0;
            }
        }
        cand_st.threshold_active = std::move(new_th);
        r_threshold_offsets = std::move(new_offsets);
    } else if (act.kind == ActionKind::AddTopology) {
        const auto &m = *act.mutation;
        for (const auto &adj : m.rain_area_adjustments) {
            cand_g.containers[static_cast<size_t>(adj.first)].rain_area_m2 = adj.second;
        }
        auto is_c_reusable = [&](int32_t ci) {
            if (!cand_g.containers[static_cast<size_t>(ci)].retired) return false;
            for (const auto &oc : cand_g.containers) {
                if (!oc.retired && oc.seep_target == ci) return false;
            }
            for (const auto &re : cand_g.return_edges) {
                if (re.src_container == ci || re.dst_container == ci) return false;
            }
            for (const auto &lk : cand_g.causal_links) {
                if (lk.container_a == ci || lk.container_b == ci) return false;
            }
            for (size_t e = 0; e < cand_g.doors.size(); ++e) {
                const auto &od = cand_g.doors[e];
                if (!od.retired && (od.a == ci || od.b == ci)) return false;
                if (od.b == ci && cand_st.waterfall_inflight_m3[e] > 1e-12) return false;
            }
            return true;
        };
        auto is_d_reusable = [&](int32_t di) {
            if (!cand_g.doors[static_cast<size_t>(di)].retired) return false;
            if (cand_st.waterfall_inflight_m3[static_cast<size_t>(di)] > 1e-12) return false;
            for (const auto &re : cand_g.return_edges) {
                if (re.drive_door == di) return false;
            }
            return true;
        };

        const int32_t orig_nc = static_cast<int32_t>(cand_g.containers.size());
        const int32_t orig_nd = static_cast<int32_t>(cand_g.doors.size());
        bool reused_any_container = false;
        int32_t c_cursor = 0;
        for (const auto &c : m.add_containers) {
            int32_t slot = -1;
            if (m.reuse_retired_slots) {
                while (c_cursor < orig_nc) {
                    if (is_c_reusable(c_cursor)) {
                        slot = c_cursor++;
                        break;
                    }
                    ++c_cursor;
                }
            }
            if (slot >= 0) {
                cand_g.containers[static_cast<size_t>(slot)] = c;
                cand_st.volumes_m3[static_cast<size_t>(slot)] = 0.0;
                cand_st.evap_factors[static_cast<size_t>(slot)] = c.evap_factor;
                cand_st.point_sources_m3s[static_cast<size_t>(slot)] = 0.0;
                reused_any_container = true;
            } else {
                cand_g.containers.push_back(c);
                cand_st.volumes_m3.push_back(0.0);
                cand_st.evap_factors.push_back(c.evap_factor);
                cand_st.point_sources_m3s.push_back(0.0);
                for (size_t k = 0; k < c.threshold_events.size(); ++k) {
                    cand_st.threshold_active.push_back(0);
                }
            }
        }
        int32_t d_cursor = 0;
        for (const auto &d : m.add_doors) {
            int32_t dslot = -1;
            if (m.reuse_retired_slots) {
                while (d_cursor < orig_nd) {
                    if (is_d_reusable(d_cursor)) {
                        dslot = d_cursor++;
                        break;
                    }
                    ++d_cursor;
                }
            }
            if (dslot >= 0) {
                cand_g.doors[static_cast<size_t>(dslot)] = d;
                cand_st.doors[static_cast<size_t>(dslot)] = {d.sill_m, d.sill_m, d.conductance, d.conductance,
                        d.erode_rate, d.pressure_limit_head_m, false, false};
                cand_st.waterfall_queues[static_cast<size_t>(dslot)].clear();
                cand_st.waterfall_inflight_m3[static_cast<size_t>(dslot)] = 0.0;
            } else {
                cand_g.doors.push_back(d);
                cand_st.doors.push_back({d.sill_m, d.sill_m, d.conductance, d.conductance,
                        d.erode_rate, d.pressure_limit_head_m, false, false});
                cand_st.waterfall_queues.emplace_back();
                cand_st.waterfall_inflight_m3.push_back(0.0);
            }
        }
        if (!validate_graph(cand_g, r_error)) return false;
        auto new_offsets = compute_threshold_offsets(cand_g);
        if (reused_any_container) {
            const size_t new_total_th = new_offsets.empty() ? 0
                    : static_cast<size_t>(new_offsets.back()) + cand_g.containers.back().threshold_events.size();
            std::vector<uint8_t> new_th(new_total_th, 0);
            for (int32_t i = 0; i < orig_nc; ++i) {
                const auto &old_c = g.containers[static_cast<size_t>(i)];
                const auto &new_c = cand_g.containers[static_cast<size_t>(i)];
                if (old_c.retired && !new_c.retired) {
                    continue; // 复用槽位从 0 水开始，新阈值初始均为未激活
                }
                const int32_t old_base = r_threshold_offsets[static_cast<size_t>(i)];
                const int32_t new_base = new_offsets[static_cast<size_t>(i)];
                for (size_t k = 0; k < new_c.threshold_events.size(); ++k) {
                    new_th[static_cast<size_t>(new_base + k)] = cand_st.threshold_active[static_cast<size_t>(old_base + k)];
                }
            }
            cand_st.threshold_active = std::move(new_th);
        }
        r_threshold_offsets = std::move(new_offsets);
    } else if (act.kind == ActionKind::RetireContainer) {
        const int32_t idx = act.idx1;
        const int32_t dst = act.idx2;
        for (size_t e = 0; e < cand_g.doors.size(); ++e) {
            const auto &dd = cand_g.doors[e];
            if (dd.b == idx && dd.feeds_waterfall && cand_st.waterfall_inflight_m3[e] > 1e-12) {
                r_error = "仍有在途延迟水流将落入该容器，不可填平归档";
                return false;
            }
        }
        const double v = cand_st.volumes_m3[static_cast<size_t>(idx)];
        if (v > 1e-9) {
            if (dst < 0) {
                r_error = "容器内仍有积水，请先排干或指定残水去向容器后再填平";
                return false;
            }
            cand_st.volumes_m3[static_cast<size_t>(dst)] += v;
            cand_st.volumes_m3[static_cast<size_t>(idx)] = 0.0;
            sync_container_thresholds(cand_g, dst, r_threshold_offsets, cand_st);
        } else if (v > 0.0) {
            if (dst >= 0) {
                cand_st.volumes_m3[static_cast<size_t>(dst)] += v;
            } else {
                cand_st.total_evap_out_m3 += v;
            }
            cand_st.volumes_m3[static_cast<size_t>(idx)] = 0.0;
        }
        auto &cd = cand_g.containers[static_cast<size_t>(idx)];
        cd.retired = true;
        cd.rain_area_m2 = 0.0;
        cd.seep_rate_ms = 0.0;
        cd.seep_target = -1;
        cand_st.point_sources_m3s[static_cast<size_t>(idx)] = 0.0;
        for (size_t j = 0; j < cand_g.containers.size(); ++j) {
            if (cand_g.containers[j].seep_target == idx) {
                cand_g.containers[j].seep_target = (dst >= 0 && dst != static_cast<int32_t>(j)) ? dst : -1;
            }
        }
        for (size_t e = 0; e < cand_g.doors.size(); ++e) {
            auto &dd = cand_g.doors[e];
            if (dd.a == idx || dd.b == idx) {
                dd.retired = true;
                dd.conductance = 0.0;
                dd.erode_rate = 0.0;
                dd.erodible_boundary = false;
                cand_st.doors[e].conductance = 0.0;
                cand_st.doors[e].init_conductance = 0.0;
                cand_st.doors[e].erode_rate = 0.0;
                cand_st.doors[e].eroding = false;
            }
        }
        const int32_t base = r_threshold_offsets[static_cast<size_t>(idx)];
        for (size_t k = 0; k < cd.threshold_events.size(); ++k) {
            uint8_t &active = cand_st.threshold_active[static_cast<size_t>(base + k)];
            if (active) {
                active = 0;
                cand_st.events.push_back({cand_st.t_s, EventKind::ThresholdDown, idx,
                        static_cast<int32_t>(k), 0.0, cd.threshold_events[k].label});
            }
        }
        if (!validate_graph(cand_g, r_error)) return false;
    } else if (act.kind == ActionKind::MergeContainers) {
        const int32_t keep = act.idx1;
        const int32_t from = act.idx2;
        const auto &m = *act.mutation;
        for (size_t e = 0; e < cand_g.doors.size(); ++e) {
            const auto &dd = cand_g.doors[e];
            const bool internal = (dd.a == keep && dd.b == from) || (dd.a == from && dd.b == keep);
            if (internal && cand_st.waterfall_inflight_m3[e] > 1e-12) {
                r_error = "两容器内部接触边界仍有在途延迟水流，不可合并";
                return false;
            }
        }
        cand_st.volumes_m3[static_cast<size_t>(keep)] += cand_st.volumes_m3[static_cast<size_t>(from)];
        cand_st.volumes_m3[static_cast<size_t>(from)] = 0.0;
        cand_st.point_sources_m3s[static_cast<size_t>(keep)] += cand_st.point_sources_m3s[static_cast<size_t>(from)];
        cand_st.point_sources_m3s[static_cast<size_t>(from)] = 0.0;

        cand_g.containers[static_cast<size_t>(keep)] = m.merged_container;
        cand_g.containers[static_cast<size_t>(keep)].retired = false;
        cand_st.evap_factors[static_cast<size_t>(keep)] = m.merged_container.evap_factor;

        auto &cf = cand_g.containers[static_cast<size_t>(from)];
        cf.retired = true;
        cf.rain_area_m2 = 0.0;
        cf.seep_rate_ms = 0.0;
        cf.seep_target = -1;

        const double new_bed = cand_g.containers[static_cast<size_t>(keep)].knots[0].head_m;
        for (size_t e = 0; e < cand_g.doors.size(); ++e) {
            auto &dd = cand_g.doors[e];
            auto &ds = cand_st.doors[e];
            const bool internal = (dd.a == keep && dd.b == from) || (dd.a == from && dd.b == keep);
            if (internal) {
                dd.retired = true;
                dd.conductance = 0.0;
                dd.erode_rate = 0.0;
                dd.erodible_boundary = false;
                ds.conductance = 0.0;
                ds.init_conductance = 0.0;
                ds.erode_rate = 0.0;
                ds.eroding = false;
            } else {
                if (dd.a == from) dd.a = keep;
                else if (dd.b == from) dd.b = keep;
                if (!dd.retired && (dd.a == keep || (dd.two_way && dd.b == keep))) {
                    if (dd.sill_m < new_bed) dd.sill_m = new_bed;
                    if (ds.sill_m < new_bed) ds.sill_m = new_bed;
                    if (ds.init_sill_m < new_bed) ds.init_sill_m = new_bed;
                    if (dd.erodible_boundary && dd.base_sill_m < new_bed) dd.base_sill_m = new_bed;
                }
            }
        }
        for (size_t j = 0; j < cand_g.containers.size(); ++j) {
            if (cand_g.containers[j].seep_target == from) {
                cand_g.containers[j].seep_target = (static_cast<int32_t>(j) == keep) ? -1 : keep;
            }
        }
        std::vector<CausalGroupLink> new_links;
        for (auto lk : cand_g.causal_links) {
            if (lk.container_a == from) lk.container_a = keep;
            if (lk.container_b == from) lk.container_b = keep;
            if (lk.container_a != lk.container_b) new_links.push_back(lk);
        }
        cand_g.causal_links = std::move(new_links);

        if (!validate_graph(cand_g, r_error)) return false;

        auto new_offsets = compute_threshold_offsets(cand_g);
        const size_t new_total_th = new_offsets.empty() ? 0
                : static_cast<size_t>(new_offsets.back()) + cand_g.containers.back().threshold_events.size();
        std::vector<uint8_t> new_th(new_total_th, 0);
        for (size_t i = 0; i < cand_g.containers.size(); ++i) {
            if (static_cast<int32_t>(i) == keep || static_cast<int32_t>(i) == from) continue;
            const auto &cd = cand_g.containers[i];
            const int32_t old_base = r_threshold_offsets[i];
            const int32_t new_base = new_offsets[i];
            for (size_t k = 0; k < cd.threshold_events.size(); ++k) {
                new_th[static_cast<size_t>(new_base + k)] = cand_st.threshold_active[static_cast<size_t>(old_base + k)];
            }
        }
        {
            const auto &ck = cand_g.containers[static_cast<size_t>(keep)];
            const double vk = cand_st.volumes_m3[static_cast<size_t>(keep)];
            const int32_t new_base = new_offsets[static_cast<size_t>(keep)];
            for (size_t k = 0; k < ck.threshold_events.size(); ++k) {
                const double vt = resolve_threshold_volume(ck, ck.threshold_events[k]);
                new_th[static_cast<size_t>(new_base + k)] = (vk > vt + 1e-9) ? 1 : 0;
            }
        }
        cand_st.threshold_active = std::move(new_th);
        r_threshold_offsets = std::move(new_offsets);
    }

    cand_st.events.push_back({cand_st.t_s, EventKind::ActionApplied, static_cast<int32_t>(act_idx), -1, act.value, act.label});
    g = std::move(cand_g);
    state = std::move(cand_st);
    return true;
}

void apply_external_action(const GraphDef &graph, const ActionDef &act, uint32_t act_idx,
        const std::vector<int32_t> &threshold_offsets, WorldState &state) {
    switch (act.kind) {
        case ActionKind::TransferVolume: {
            const double take = std::min(act.value, state.volumes_m3[static_cast<size_t>(act.idx1)]);
            state.volumes_m3[static_cast<size_t>(act.idx1)] -= take;
            state.volumes_m3[static_cast<size_t>(act.idx2)] += take;
            break;
        }
        case ActionKind::SetEvapFactor: {
            state.evap_factors[static_cast<size_t>(act.idx1)] = act.value;
            break;
        }
        case ActionKind::InjectExternalVolume: {
            state.volumes_m3[static_cast<size_t>(act.idx1)] += act.value;
            state.total_external_in_m3 += act.value;
            break;
        }
        case ActionKind::SetDoorConductance: {
            state.doors[static_cast<size_t>(act.idx1)].conductance = act.value;
            break;
        }
        case ActionKind::SetDoorBoundaryStub: {
            const auto &dd = graph.doors[static_cast<size_t>(act.idx1)];
            auto &ds = state.doors[static_cast<size_t>(act.idx1)];
            ds.sill_m = dd.sill_m;
            ds.init_sill_m = dd.sill_m;
            ds.conductance = dd.conductance;
            ds.init_conductance = dd.conductance;
            ds.erode_rate = act.value;
            ds.pressure_limit_head_m = act.aux_value;
            ds.breached = false;
            ds.eroding = false;
            break;
        }
        case ActionKind::SetDoorSill: {
            const auto &dd = graph.doors[static_cast<size_t>(act.idx1)];
            auto &ds = state.doors[static_cast<size_t>(act.idx1)];
            ds.sill_m = act.value;
            ds.init_sill_m = act.value;
            if (dd.erodible_boundary && ds.breached && act.value > dd.base_sill_m + 1e-9) {
                ds.breached = false;
            }
            ds.eroding = false;
            break;
        }
        case ActionKind::SetPointSource: {
            state.point_sources_m3s[static_cast<size_t>(act.idx1)] = act.value;
            break;
        }
        case ActionKind::ReshapeContainer:
        case ActionKind::SplitContainer:
        case ActionKind::AddTopology:
        case ActionKind::RetireContainer:
        case ActionKind::MergeContainers:
            // 拓扑变更动作须经 apply_topology_mutation_checked 事务应用
            return;
    }

    // 外部动作即时跨越阈值时也立即更新激活状态并记事件
    if (act.kind == ActionKind::TransferVolume || act.kind == ActionKind::InjectExternalVolume) {
        sync_container_thresholds(graph, act.idx1, threshold_offsets, state);
        if (act.kind == ActionKind::TransferVolume && act.idx2 != act.idx1) {
            sync_container_thresholds(graph, act.idx2, threshold_offsets, state);
        }
    }

    state.events.push_back({state.t_s, EventKind::ActionApplied, static_cast<int32_t>(act_idx), -1, act.value, act.label});
}

} // namespace

struct ContainerWorld::Impl {
    std::vector<int32_t> container_to_comp;
    std::vector<int32_t> container_to_local;
    std::vector<int32_t> threshold_offsets;
    size_t total_thresholds = 0;
    std::vector<ComponentDef> comps;
    std::vector<ComponentCache> caches;

    void build_components(const GraphDef &g) {
        const int32_t n = static_cast<int32_t>(g.containers.size());
        UnionFind uf(n);
        for (const auto &d : g.doors) {
            if (!d.retired && d.b >= 0) uf.unite(d.a, d.b);
        }
        for (int32_t i = 0; i < n; ++i) {
            if (g.containers[static_cast<size_t>(i)].seep_target >= 0) {
                uf.unite(i, g.containers[static_cast<size_t>(i)].seep_target);
            }
        }
        for (const auto &p : g.return_edges) {
            const int32_t da = g.doors[static_cast<size_t>(p.drive_door)].a;
            uf.unite(da, p.src_container);
            uf.unite(da, p.dst_container);
        }
        for (const auto &lk : g.causal_links) {
            uf.unite(lk.container_a, lk.container_b);
        }

        std::unordered_map<int32_t, int32_t> root_to_comp;
        container_to_comp.assign(static_cast<size_t>(n), -1);
        container_to_local.assign(static_cast<size_t>(n), -1);
        for (int32_t i = 0; i < n; ++i) {
            const int32_t r = uf.find(i);
            auto it = root_to_comp.find(r);
            int32_t cid = -1;
            if (it == root_to_comp.end()) {
                cid = static_cast<int32_t>(comps.size());
                root_to_comp.emplace(r, cid);
                ComponentDef cd;
                cd.comp_id = cid;
                comps.push_back(std::move(cd));
            } else {
                cid = it->second;
            }
            auto &comp = comps[static_cast<size_t>(cid)];
            container_to_comp[static_cast<size_t>(i)] = cid;
            container_to_local[static_cast<size_t>(i)] = static_cast<int32_t>(comp.global_containers.size());
            comp.global_containers.push_back(i);
        }

        threshold_offsets.assign(static_cast<size_t>(n), 0);
        total_thresholds = 0;
        for (int32_t i = 0; i < n; ++i) {
            threshold_offsets[static_cast<size_t>(i)] = static_cast<int32_t>(total_thresholds);
            total_thresholds += g.containers[static_cast<size_t>(i)].threshold_events.size();
        }

        std::vector<int32_t> door_to_local(g.doors.size(), -1);
        for (auto &comp : comps) {
            // F3: 按 Tarjan SCC 拓扑序重排分量内节点（上游 SCC 在前，下游 SCC 在后），
            // 使 reg.A、E(h)、BlockF 严格呈块下三角结构，消除上三角无用计算。
            const int cn = static_cast<int>(comp.global_containers.size());
            if (cn > 1) {
                std::unordered_map<int32_t, int> g2t;
                g2t.reserve(static_cast<size_t>(cn));
                for (int t = 0; t < cn; ++t) g2t.emplace(comp.global_containers[static_cast<size_t>(t)], t);
                std::vector<std::vector<int>> adj(static_cast<size_t>(cn));
                for (const auto &d : g.doors) {
                    if (d.retired) continue;
                    auto ia = g2t.find(d.a);
                    if (ia == g2t.end() || d.b < 0) continue;
                    auto ib = g2t.find(d.b);
                    if (ib == g2t.end()) continue;
                    adj[static_cast<size_t>(ia->second)].push_back(ib->second);
                    if (d.two_way) adj[static_cast<size_t>(ib->second)].push_back(ia->second);
                }
                for (int t = 0; t < cn; ++t) {
                    const int32_t gc = comp.global_containers[static_cast<size_t>(t)];
                    const int32_t stg = g.containers[static_cast<size_t>(gc)].seep_target;
                    if (stg >= 0) {
                        auto ib = g2t.find(stg);
                        if (ib != g2t.end()) adj[static_cast<size_t>(t)].push_back(ib->second);
                    }
                }
                for (const auto &pl : g.return_edges) {
                    auto is = g2t.find(pl.src_container);
                    auto id = g2t.find(pl.dst_container);
                    if (is == g2t.end() || id == g2t.end()) continue;
                    const int32_t da = g.doors[static_cast<size_t>(pl.drive_door)].a;
                    auto ia = g2t.find(da);
                    if (ia != g2t.end()) {
                        adj[static_cast<size_t>(ia->second)].push_back(is->second);
                        adj[static_cast<size_t>(is->second)].push_back(ia->second);
                        adj[static_cast<size_t>(ia->second)].push_back(id->second);
                        adj[static_cast<size_t>(id->second)].push_back(ia->second);
                    }
                }

                std::vector<int> idx(static_cast<size_t>(cn), -1), low(static_cast<size_t>(cn), 0);
                std::vector<uint8_t> on_st(static_cast<size_t>(cn), 0);
                std::vector<int> stk;
                int cur_idx = 0;
                std::vector<std::vector<int>> sccs;
                auto dfs = [&](auto &&self, int u) -> void {
                    idx[static_cast<size_t>(u)] = low[static_cast<size_t>(u)] = cur_idx++;
                    stk.push_back(u);
                    on_st[static_cast<size_t>(u)] = 1;
                    for (int v : adj[static_cast<size_t>(u)]) {
                        if (idx[static_cast<size_t>(v)] == -1) {
                            self(self, v);
                            low[static_cast<size_t>(u)] = std::min(low[static_cast<size_t>(u)], low[static_cast<size_t>(v)]);
                        } else if (on_st[static_cast<size_t>(v)]) {
                            low[static_cast<size_t>(u)] = std::min(low[static_cast<size_t>(u)], idx[static_cast<size_t>(v)]);
                        }
                    }
                    if (low[static_cast<size_t>(u)] == idx[static_cast<size_t>(u)]) {
                        std::vector<int> scc;
                        for (;;) {
                            const int x = stk.back();
                            stk.pop_back();
                            on_st[static_cast<size_t>(x)] = 0;
                            scc.push_back(x);
                            if (x == u) break;
                        }
                        std::sort(scc.begin(), scc.end());
                        sccs.push_back(std::move(scc));
                    }
                };
                for (int t = 0; t < cn; ++t) {
                    if (idx[static_cast<size_t>(t)] == -1) dfs(dfs, t);
                }
                std::reverse(sccs.begin(), sccs.end());
                std::vector<int32_t> reordered;
                reordered.reserve(static_cast<size_t>(cn));
                for (const auto &scc : sccs) {
                    for (int t : scc) reordered.push_back(comp.global_containers[static_cast<size_t>(t)]);
                }
                comp.global_containers = std::move(reordered);
                for (int lc = 0; lc < cn; ++lc) {
                    container_to_local[static_cast<size_t>(comp.global_containers[static_cast<size_t>(lc)])] = lc;
                }
            }

            comp.containers.reserve(comp.global_containers.size());
            comp.container_thresholds.resize(comp.global_containers.size());
            std::vector<uint8_t> seen_rz;
            for (size_t lc = 0; lc < comp.global_containers.size(); ++lc) {
                const int32_t gc = comp.global_containers[lc];
                ContainerDef c = g.containers[static_cast<size_t>(gc)];
                if (!c.retired) {
                    if (c.evap_factor > 0.0) comp.has_evap = true;
                    if (c.rain_area_m2 > 0.0 && c.rain_zone >= 0) {
                        const size_t rz = static_cast<size_t>(c.rain_zone);
                        if (rz >= seen_rz.size()) seen_rz.resize(rz + 1, 0);
                        if (!seen_rz[rz]) {
                            seen_rz[rz] = 1;
                            comp.active_rain_zones.push_back(c.rain_zone);
                        }
                    }
                }
                if (c.seep_target >= 0) {
                    c.seep_target = container_to_local[static_cast<size_t>(c.seep_target)];
                }
                const int32_t flat_base = threshold_offsets[static_cast<size_t>(gc)];
                for (size_t ti = 0; ti < c.threshold_events.size(); ++ti) {
                    const auto &te = c.threshold_events[ti];
                    LocalThreshold lt;
                    lt.local_c = static_cast<int32_t>(lc);
                    lt.global_c = gc;
                    lt.sub_id = static_cast<int32_t>(ti);
                    lt.flat_idx = flat_base + static_cast<int32_t>(ti);
                    lt.volume_m3 = resolve_threshold_volume(c, te);
                    lt.trigger_on_rising = te.trigger_on_rising;
                    lt.trigger_on_falling = te.trigger_on_falling;
                    lt.label = te.label;
                    const int32_t lidx = static_cast<int32_t>(comp.thresholds.size());
                    comp.thresholds.push_back(std::move(lt));
                    comp.container_thresholds[lc].push_back(lidx);
                }
                comp.containers.push_back(std::move(c));
            }
        }

        for (size_t e = 0; e < g.doors.size(); ++e) {
            DoorDef d = g.doors[e];
            const int32_t cid = container_to_comp[static_cast<size_t>(d.a)];
            auto &comp = comps[static_cast<size_t>(cid)];
            const int32_t le = static_cast<int32_t>(comp.global_doors.size());
            door_to_local[e] = le;
            comp.global_doors.push_back(static_cast<int32_t>(e));
            d.a = container_to_local[static_cast<size_t>(d.a)];
            if (d.b >= 0) d.b = container_to_local[static_cast<size_t>(d.b)];
            const int32_t wf_slot = (d.feeds_waterfall && d.waterfall_delay_s > 0.0) ? comp.num_wf_doors++ : -1;
            comp.wf_door_slot.push_back(wf_slot);
            comp.doors.push_back(std::move(d));
        }

        for (size_t p = 0; p < g.return_edges.size(); ++p) {
            DissipativeReturnEdge pl = g.return_edges[p];
            const int32_t cid = container_to_comp[static_cast<size_t>(pl.src_container)];
            auto &comp = comps[static_cast<size_t>(cid)];
            comp.global_return_edges.push_back(static_cast<int32_t>(p));
            pl.drive_door = door_to_local[static_cast<size_t>(pl.drive_door)];
            pl.src_container = container_to_local[static_cast<size_t>(pl.src_container)];
            pl.dst_container = container_to_local[static_cast<size_t>(pl.dst_container)];
            comp.return_edges.push_back(std::move(pl));
        }

        caches.resize(comps.size());
    }

    void rebuild_components_preserving_caches(const GraphDef &g) {
        std::unordered_map<uint64_t, ComponentCache> old_cache_map;
        old_cache_map.reserve(comps.size());
        for (size_t i = 0; i < comps.size(); ++i) {
            old_cache_map.emplace(comp_signature_hash(comps[i]), std::move(caches[i]));
        }
        comps.clear();
        caches.clear();
        build_components(g);
        for (size_t i = 0; i < comps.size(); ++i) {
            const uint64_t sig = comp_signature_hash(comps[i]);
            auto it = old_cache_map.find(sig);
            if (it != old_cache_map.end()) {
                caches[i] = std::move(it->second);
            }
        }
    }
};

std::unique_ptr<ContainerWorld> ContainerWorld::try_create(
        GraphDef graph,
        std::string &r_error) {
    if (!validate_graph(graph, r_error)) return nullptr;

    auto impl = std::make_unique<Impl>();
    impl->build_components(graph);
    return std::unique_ptr<ContainerWorld>(new ContainerWorld(
            std::move(graph), {}, {}, std::move(impl)));
}

std::unique_ptr<ContainerWorld> ContainerWorld::try_create(
        GraphDef graph,
        std::vector<WeatherSegment> weather,
        std::vector<ActionDef> actions,
        std::string &r_error) {
    if (!validate_graph(graph, r_error)) return nullptr;
    if (!validate_weather(weather, r_error)) return nullptr;
    if (!validate_actions(graph, actions, r_error)) return nullptr;

    auto impl = std::make_unique<Impl>();
    impl->build_components(graph);
    return std::unique_ptr<ContainerWorld>(new ContainerWorld(
            std::move(graph), std::move(weather), std::move(actions), std::move(impl)));
}

ContainerWorld::ContainerWorld(GraphDef graph, std::vector<WeatherSegment> weather,
        std::vector<ActionDef> actions, std::unique_ptr<Impl> impl)
    : base_graph_(graph), graph_(std::move(graph)), weather_(std::move(weather)), actions_(std::move(actions)), impl_(std::move(impl)) {
    stats_.component_count = impl_->comps.size();
}

ContainerWorld::~ContainerWorld() = default;

bool ContainerWorld::make_initial_state(const std::vector<double> &initial_volumes_m3,
        WorldState &r_out, std::string &r_error) const {
    if (initial_volumes_m3.size() != graph_.containers.size()) {
        r_error = "初始水量数组长度与容器数量不一致";
        return false;
    }
    WorldState st;
    st.t_s = 0.0;
    st.next_action_idx = 0;
    st.volumes_m3.resize(graph_.containers.size());
    st.evap_factors.resize(graph_.containers.size());
    st.point_sources_m3s.assign(graph_.containers.size(), 0.0);
    for (size_t i = 0; i < graph_.containers.size(); ++i) {
        if (!std::isfinite(initial_volumes_m3[i]) || initial_volumes_m3[i] < 0.0) {
            r_error = "容器 [" + std::to_string(i) + "] 初始水量非法";
            return false;
        }
        st.volumes_m3[i] = initial_volumes_m3[i];
        st.evap_factors[i] = graph_.containers[i].evap_factor;
    }
    st.doors.resize(graph_.doors.size());
    for (size_t e = 0; e < graph_.doors.size(); ++e) {
        const auto &dd = graph_.doors[e];
        st.doors[e] = {dd.sill_m, dd.sill_m, dd.conductance, dd.conductance, dd.erode_rate, dd.pressure_limit_head_m, false, false};
    }
    st.threshold_active.assign(impl_->total_thresholds, 0);
    for (size_t i = 0; i < graph_.containers.size(); ++i) {
        const auto &cd = graph_.containers[i];
        const int32_t base = impl_->threshold_offsets[i];
        for (size_t k = 0; k < cd.threshold_events.size(); ++k) {
            const double vt = resolve_threshold_volume(cd, cd.threshold_events[k]);
            st.threshold_active[static_cast<size_t>(base + k)] = (st.volumes_m3[i] > vt + 1e-9) ? 1 : 0;
        }
    }
    st.waterfall_queues.resize(graph_.doors.size());
    st.waterfall_inflight_m3.assign(graph_.doors.size(), 0.0);
    r_out = std::move(st);
    return true;
}

bool ContainerWorld::advance_to(WorldState &state, double t_target_s,
        const AdvanceOptions &options, std::string &r_error) {
    return advance_to(state, t_target_s, WeatherSpan{weather_.data(), weather_.size()}, options, r_error);
}

bool ContainerWorld::advance_to(WorldState &state, double t_target_s,
        WeatherSpan external_weather,
        const AdvanceOptions &options, std::string &r_error) {
    if (!validate_weather_span(external_weather, r_error)) return false;
    if (!std::isfinite(t_target_s) || t_target_s < state.t_s - 1e-9) {
        r_error = "目标推进时刻非法或早于当前状态时刻";
        return false;
    }
    if (!(options.unfolded_dt_s > 0.0) || !(options.breach_dt_s > 0.0) ||
            !(options.dyadic_max_dt_s > 0.0) || options.dyadic_levels < 1 || options.dyadic_levels > 24) {
        r_error = "求解选项参数非法";
        return false;
    }
    if (state.volumes_m3.size() != graph_.containers.size() ||
            state.evap_factors.size() != graph_.containers.size() ||
            state.point_sources_m3s.size() != graph_.containers.size() ||
            state.doors.size() != graph_.doors.size() ||
            state.threshold_active.size() != impl_->total_thresholds ||
            state.waterfall_queues.size() != graph_.doors.size() ||
            state.waterfall_inflight_m3.size() != graph_.doors.size()) {
        r_error = "传入的世界状态与当前容器图维度不一致";
        return false;
    }

    // 跳过早于当前时刻的历史动作游标（保持幂等）
    while (state.next_action_idx < actions_.size() && actions_[state.next_action_idx].t_s < state.t_s - 1e-9) {
        ++state.next_action_idx;
    }
    // 立即执行恰好落在当前时刻的外部动作
    while (state.next_action_idx < actions_.size() && actions_[state.next_action_idx].t_s <= state.t_s + 1e-9) {
        const auto &act = actions_[state.next_action_idx];
        if (is_topology_mutation(act.kind)) {
            if (!apply_topology_mutation_checked(graph_, state, act, state.next_action_idx, impl_->threshold_offsets, r_error)) {
                return false;
            }
            topology_mutated_ = true;
            impl_->rebuild_components_preserving_caches(graph_);
            stats_.component_count = impl_->comps.size();
        } else {
            apply_external_action(graph_, act, state.next_action_idx, impl_->threshold_offsets, state);
        }
        ++state.next_action_idx;
    }

    while (state.t_s < t_target_s - 1e-7) {
        const size_t num_comps = impl_->comps.size();
        double seg_target = t_target_s;
        if (state.next_action_idx < actions_.size()) {
            seg_target = std::min(seg_target, actions_[state.next_action_idx].t_s);
        }

        // 将全图状态切片至各个独立连通分量（无共享可变状态）
        std::vector<ComponentState> c_states(num_comps);
        std::vector<SolverStats> c_stats(num_comps);
        std::vector<std::string> c_errors(num_comps);
        std::vector<uint8_t> c_ok(num_comps, 1);

        for (size_t cid = 0; cid < num_comps; ++cid) {
            const auto &cd = impl_->comps[cid];
            auto &cs = c_states[cid];
            cs.t_s = state.t_s;
            cs.V.resize(cd.global_containers.size());
            cs.evap_factor.resize(cd.global_containers.size());
            cs.point_sources.resize(cd.global_containers.size());
            for (size_t lc = 0; lc < cd.global_containers.size(); ++lc) {
                const size_t gc = static_cast<size_t>(cd.global_containers[lc]);
                cs.V[lc] = state.volumes_m3[gc];
                cs.evap_factor[lc] = state.evap_factors[gc];
                cs.point_sources[lc] = state.point_sources_m3s[gc];
            }
            cs.doors.resize(cd.global_doors.size());
            cs.wf_queues.resize(cd.global_doors.size());
            cs.wf_inflight.resize(cd.global_doors.size());
            for (size_t le = 0; le < cd.global_doors.size(); ++le) {
                const size_t ge = static_cast<size_t>(cd.global_doors[le]);
                cs.doors[le] = state.doors[ge];
                cs.wf_queues[le] = state.waterfall_queues[ge];
                cs.wf_inflight[le] = state.waterfall_inflight_m3[ge];
            }
            cs.threshold_active.resize(cd.thresholds.size());
            for (size_t ti = 0; ti < cd.thresholds.size(); ++ti) {
                cs.threshold_active[ti] = state.threshold_active[static_cast<size_t>(cd.thresholds[ti].flat_idx)];
            }
        }

        const int workers = (seg_target - state.t_s > 60.0 && num_comps > 1 && options.num_threads > 1)
                ? static_cast<int>(std::min<size_t>(static_cast<size_t>(options.num_threads), num_comps))
                : 1;

        auto run_one = [&](size_t cid) {
            ComponentRunner runner(impl_->comps[cid], external_weather, c_states[cid], impl_->caches[cid], c_stats[cid], options);
            if (!runner.advance_to(seg_target, c_errors[cid])) {
                c_ok[cid] = 0;
            }
            runner.flush_diag();
        };

        if (workers == 1) {
            for (size_t cid = 0; cid < num_comps; ++cid) run_one(cid);
        } else {
            std::vector<std::thread> threads;
            threads.reserve(static_cast<size_t>(workers));
            for (int w = 0; w < workers; ++w) {
                threads.emplace_back([&, w]() {
                    for (size_t cid = static_cast<size_t>(w); cid < num_comps; cid += static_cast<size_t>(workers)) {
                        run_one(cid);
                    }
                });
            }
            for (auto &th : threads) th.join();
        }

        for (size_t cid = 0; cid < num_comps; ++cid) {
            if (!c_ok[cid]) {
                r_error = c_errors[cid];
                return false;
            }
        }

        // 按确定性分量下标顺序汇总回主状态，保障单核与多核 0.0000 逐比特一致
        std::vector<TaggedEvent> merged_events;
        for (size_t cid = 0; cid < num_comps; ++cid) {
            const auto &cd = impl_->comps[cid];
            auto &cs = c_states[cid];
            for (size_t lc = 0; lc < cd.global_containers.size(); ++lc) {
                const size_t gc = static_cast<size_t>(cd.global_containers[lc]);
                state.volumes_m3[gc] = cs.V[lc];
                state.evap_factors[gc] = cs.evap_factor[lc];
            }
            for (size_t le = 0; le < cd.global_doors.size(); ++le) {
                const size_t ge = static_cast<size_t>(cd.global_doors[le]);
                state.doors[ge] = cs.doors[le];
                state.waterfall_queues[ge] = std::move(cs.wf_queues[le]);
                state.waterfall_inflight_m3[ge] = cs.wf_inflight[le];
            }
            for (size_t ti = 0; ti < cd.thresholds.size(); ++ti) {
                state.threshold_active[static_cast<size_t>(cd.thresholds[ti].flat_idx)] = cs.threshold_active[ti];
            }
            state.total_rain_in_m3 += cs.rain_in;
            state.total_point_in_m3 += cs.point_in;
            state.total_evap_out_m3 += cs.evap_out;
            state.total_deep_seep_out_m3 += cs.deep_seep_out;
            state.total_point_out_m3 += cs.point_out;
            state.total_cliff_in_m3 += cs.cliff_in;
            state.total_waterfall_landed_m3 += cs.wf_landed;
            state.total_island_export_m3 += cs.direct_export + cs.wf_landed;

            stats_.linear_steps += c_stats[cid].linear_steps;
            stats_.breach_steps += c_stats[cid].breach_steps;
            stats_.bisections += c_stats[cid].bisections;
            stats_.exp_cache_builds += c_stats[cid].exp_cache_builds;
            stats_.exp_cache_hits += c_stats[cid].exp_cache_hits;
            stats_.dormant_skipped_slots += c_stats[cid].dormant_skipped_slots;
            stats_.taylor_steps += c_stats[cid].taylor_steps;
            stats_.weather_coalesced += c_stats[cid].weather_coalesced;
            stats_.bound_true_rejects += c_stats[cid].bound_true_rejects;
            stats_.bound_env_rejects += c_stats[cid].bound_env_rejects;
            stats_.ms_build += c_stats[cid].ms_build;
            stats_.ms_exp += c_stats[cid].ms_exp;
            stats_.ms_safe += c_stats[cid].ms_safe;
            stats_.ms_mul += c_stats[cid].ms_mul;
            stats_.ms_taylor += c_stats[cid].ms_taylor;
            for (int lv = 0; lv < 20; ++lv) stats_.level_hist[lv] += c_stats[cid].level_hist[lv];
            for (auto &tr : c_stats[cid].top_rejects) stats_.top_rejects.push_back(std::move(tr));

            for (auto &te : cs.events) merged_events.push_back(std::move(te));
        }

        std::sort(merged_events.begin(), merged_events.end(), [](const TaggedEvent &a, const TaggedEvent &b) {
            if (a.ev.t_s != b.ev.t_s) return a.ev.t_s < b.ev.t_s;
            if (a.comp_id != b.comp_id) return a.comp_id < b.comp_id;
            return a.seq < b.seq;
        });
        for (auto &te : merged_events) state.events.push_back(std::move(te.ev));

        state.t_s = seg_target;

        // 到达精确动作时刻，依次应用外部动作
        while (state.next_action_idx < actions_.size() && actions_[state.next_action_idx].t_s <= state.t_s + 1e-9) {
            const auto &act = actions_[state.next_action_idx];
            if (is_topology_mutation(act.kind)) {
                if (!apply_topology_mutation_checked(graph_, state, act, state.next_action_idx, impl_->threshold_offsets, r_error)) {
                    return false;
                }
                topology_mutated_ = true;
                impl_->rebuild_components_preserving_caches(graph_);
                stats_.component_count = impl_->comps.size();
            } else {
                apply_external_action(graph_, act, state.next_action_idx, impl_->threshold_offsets, state);
            }
            ++state.next_action_idx;
        }
    }
    return true;
}

std::string ContainerWorld::save_state(const WorldState &state) const {
    return serialize_snapshot(base_graph_, graph_, topology_mutated_, state);
}

bool ContainerWorld::load_state(std::string_view bytes, WorldState &r_out, std::string &r_error) const {
    return try_deserialize_state(bytes, graph_, r_out, r_error);
}

bool ContainerWorld::load_snapshot(std::string_view bytes, WorldState &r_out, std::string &r_error) {
    GraphDef cand_graph;
    bool cand_mutated = false;
    WorldState cand_state;
    if (!try_deserialize_snapshot(bytes, base_graph_, cand_graph, cand_mutated, cand_state, r_error)) {
        return false;
    }
    auto cand_impl = std::make_unique<Impl>();
    cand_impl->build_components(cand_graph);
    graph_ = std::move(cand_graph);
    topology_mutated_ = cand_mutated;
    impl_ = std::move(cand_impl);
    stats_.component_count = impl_->comps.size();
    r_out = std::move(cand_state);
    return true;
}

uint64_t ContainerWorld::base_graph_schema_hash() const {
    return graph_schema_hash(base_graph_);
}

size_t ContainerWorld::component_count() const {
    return impl_->comps.size();
}

int32_t ContainerWorld::component_of_container(int32_t container_idx) const {
    if (container_idx < 0 || static_cast<size_t>(container_idx) >= impl_->container_to_comp.size()) return -1;
    return impl_->container_to_comp[static_cast<size_t>(container_idx)];
}

double ContainerWorld::head_m(const WorldState &state, int32_t container_idx) const {
    if (container_idx < 0 || static_cast<size_t>(container_idx) >= graph_.containers.size() ||
            static_cast<size_t>(container_idx) >= state.volumes_m3.size()) {
        return 0.0;
    }
    return volume_to_head(graph_.containers[static_cast<size_t>(container_idx)],
            state.volumes_m3[static_cast<size_t>(container_idx)]);
}

double ContainerWorld::point_source_m3s(const WorldState &state, int32_t container_idx) const {
    if (container_idx < 0 || static_cast<size_t>(container_idx) >= graph_.containers.size() ||
            static_cast<size_t>(container_idx) >= state.point_sources_m3s.size()) {
        return 0.0;
    }
    return state.point_sources_m3s[static_cast<size_t>(container_idx)];
}

double ContainerWorld::door_flow_rate_m3s(const WorldState &state, int32_t door_idx) const {
    if (door_idx < 0 || static_cast<size_t>(door_idx) >= graph_.doors.size() ||
            state.volumes_m3.size() != graph_.containers.size() ||
            state.doors.size() != graph_.doors.size()) {
        return 0.0;
    }
    const auto &dd = graph_.doors[static_cast<size_t>(door_idx)];
    const auto &ds = state.doors[static_cast<size_t>(door_idx)];
    if (!(ds.conductance > 0.0)) return 0.0;

    const double va = state.volumes_m3[static_cast<size_t>(dd.a)];
    const double ha = volume_to_head(graph_.containers[static_cast<size_t>(dd.a)], va);
    const double vb = (dd.b >= 0) ? state.volumes_m3[static_cast<size_t>(dd.b)] : 0.0;
    const double hb = (dd.b >= 0)
            ? volume_to_head(graph_.containers[static_cast<size_t>(dd.b)], vb)
            : -std::numeric_limits<double>::infinity();

    constexpr double eps = 1e-11;
    const bool a_ab = (va > 1e-12) && (ha > ds.sill_m + eps);
    const bool b_ab = (dd.b >= 0 && dd.two_way) && (vb > 1e-12) && (hb > ds.sill_m + eps);
    if (a_ab && b_ab) {
        return ds.conductance * (ha - hb);
    }
    if (a_ab) {
        return ds.conductance * (ha - ds.sill_m);
    }
    if (b_ab) {
        return -ds.conductance * (hb - ds.sill_m);
    }
    return 0.0;
}

WeatherSample ContainerWorld::query_weather_at(double t_s) const {
    WeatherSample out;
    if (weather_.empty() || !std::isfinite(t_s)) return out;
    if (t_s < weather_.front().t0_s - 1e-9) return out;
    if (t_s >= weather_.back().t1_s - 1e-9) {
        out.evap_rate_ms = weather_.back().evap_rate_ms;
        out.rain_rates_ms = weather_.back().rain_rates_ms;
        return out;
    }
    auto it = std::upper_bound(weather_.begin(), weather_.end(), t_s + 1e-9,
            [](double t_probe, const WeatherSegment &seg) {
                return t_probe < seg.t1_s;
            });
    if (it == weather_.end()) {
        out.evap_rate_ms = weather_.back().evap_rate_ms;
        out.rain_rates_ms = weather_.back().rain_rates_ms;
        return out;
    }
    if (t_s < it->t0_s - 1e-9) {
        return out;
    }
    out.evap_rate_ms = it->evap_rate_ms;
    out.rain_rates_ms = it->rain_rates_ms;
    return out;
}

double ContainerWorld::container_capacity_hint_m3(int32_t container_idx) const {
    if (container_idx < 0 || static_cast<size_t>(container_idx) >= graph_.containers.size()) {
        return 0.0;
    }
    const auto &knots = graph_.containers[static_cast<size_t>(container_idx)].knots;
    return knots.empty() ? 0.0 : knots.back().volume_m3;
}

double ContainerWorld::total_potential_energy_j(const WorldState &state) const {
    double energy = 0.0;
    for (size_t i = 0; i < graph_.containers.size(); ++i) {
        energy += container_potential_energy_j(graph_.containers[i], state.volumes_m3[i]);
    }
    return energy;
}

std::vector<ComponentFoldSummary> ContainerWorld::inspect_fold_summary(
        const WorldState &state, WeatherSpan external_weather) const {
    const WeatherSpan span = external_weather.empty()
            ? WeatherSpan{weather_.data(), weather_.size()}
            : external_weather;

    const WeatherSegment *cur_w = nullptr;
    if (!span.empty() && std::isfinite(state.t_s)) {
        if (state.t_s >= span[span.count - 1].t1_s - 1e-9) {
            cur_w = &span[span.count - 1];
        } else if (state.t_s >= span[0].t0_s - 1e-9) {
            for (size_t i = 0; i < span.count; ++i) {
                if (state.t_s >= span[i].t0_s - 1e-9 && state.t_s < span[i].t1_s - 1e-9) {
                    cur_w = &span[i];
                    break;
                }
            }
        }
    }

    std::vector<ComponentFoldSummary> out;
    out.reserve(impl_->comps.size());
    for (const auto &cd : impl_->comps) {
        ComponentFoldSummary s;
        s.comp_id = cd.comp_id;
        s.total_containers = static_cast<uint32_t>(cd.global_containers.size());
        bool has_active_input = false;
        for (size_t lc = 0; lc < cd.global_containers.size(); ++lc) {
            const int32_t gc = cd.global_containers[lc];
            const auto &cdef = graph_.containers[static_cast<size_t>(gc)];
            if (cdef.retired) continue;
            ++s.active_containers;
            const double v = (static_cast<size_t>(gc) < state.volumes_m3.size())
                    ? state.volumes_m3[static_cast<size_t>(gc)] : 0.0;
            s.stored_volume_m3 += v;
            if (v > 1e-12) has_active_input = true;
            if (static_cast<size_t>(gc) < state.point_sources_m3s.size() &&
                    state.point_sources_m3s[static_cast<size_t>(gc)] > 1e-15) {
                has_active_input = true;
            }
            if (cur_w && cdef.rain_area_m2 > 0.0 && rain_rate_for_zone(*cur_w, cdef.rain_zone) > 0.0) {
                has_active_input = true;
            }
        }
        for (size_t le = 0; le < cd.global_doors.size(); ++le) {
            const int32_t ge = cd.global_doors[le];
            if (static_cast<size_t>(ge) < state.waterfall_inflight_m3.size()) {
                s.inflight_volume_m3 += state.waterfall_inflight_m3[static_cast<size_t>(ge)];
            }
            const auto &ddef = graph_.doors[static_cast<size_t>(ge)];
            if (!ddef.retired && ddef.erodible_boundary && static_cast<size_t>(ge) < state.doors.size()) {
                const auto &dst = state.doors[static_cast<size_t>(ge)];
                if (!dst.breached && dst.eroding) {
                    s.has_eroding_boundary = true;
                }
            }
        }
        if (s.active_containers == 0 && s.inflight_volume_m3 <= 1e-12) {
            continue; // 纯已归档空槽不作为活流域分量上报
        }
        if (s.has_eroding_boundary) {
            s.mode = ComponentFoldMode::Transient;
        } else if (has_active_input || s.inflight_volume_m3 > 1e-12) {
            s.mode = ComponentFoldMode::Folded;
        } else {
            s.mode = ComponentFoldMode::Dormant;
        }
        out.push_back(s);
    }
    return out;
}

int32_t ContainerWorld::find_reusable_container_slot(const WorldState &state) const {
    for (int32_t i = 0; i < static_cast<int32_t>(graph_.containers.size()); ++i) {
        if (!graph_.containers[static_cast<size_t>(i)].retired) continue;
        bool busy = false;
        for (const auto &oc : graph_.containers) {
            if (!oc.retired && oc.seep_target == i) { busy = true; break; }
        }
        if (busy) continue;
        for (const auto &re : graph_.return_edges) {
            if (re.src_container == i || re.dst_container == i) { busy = true; break; }
        }
        if (busy) continue;
        for (const auto &lk : graph_.causal_links) {
            if (lk.container_a == i || lk.container_b == i) { busy = true; break; }
        }
        if (busy) continue;
        for (size_t e = 0; e < graph_.doors.size(); ++e) {
            const auto &od = graph_.doors[e];
            if (!od.retired && (od.a == i || od.b == i)) { busy = true; break; }
            if (od.b == i && e < state.waterfall_inflight_m3.size() && state.waterfall_inflight_m3[e] > 1e-12) {
                busy = true;
                break;
            }
        }
        if (!busy) return i;
    }
    return -1;
}

int32_t ContainerWorld::find_reusable_door_slot(const WorldState &state) const {
    for (int32_t e = 0; e < static_cast<int32_t>(graph_.doors.size()); ++e) {
        if (!graph_.doors[static_cast<size_t>(e)].retired) continue;
        if (static_cast<size_t>(e) < state.waterfall_inflight_m3.size() &&
                state.waterfall_inflight_m3[static_cast<size_t>(e)] > 1e-12) {
            continue;
        }
        bool busy = false;
        for (const auto &re : graph_.return_edges) {
            if (re.drive_door == e) { busy = true; break; }
        }
        if (!busy) return e;
    }
    return -1;
}

bool ContainerWorld::apply_event_now(WorldState &state, const ActionDef &action, std::string &r_error) {
    if (!std::isfinite(state.t_s) || state.t_s < 0.0) {
        r_error = "当前世界状态时刻非法";
        return false;
    }
    if (state.volumes_m3.size() != graph_.containers.size() ||
            state.evap_factors.size() != graph_.containers.size() ||
            state.point_sources_m3s.size() != graph_.containers.size() ||
            state.doors.size() != graph_.doors.size() ||
            state.threshold_active.size() != impl_->total_thresholds ||
            state.waterfall_queues.size() != graph_.doors.size() ||
            state.waterfall_inflight_m3.size() != graph_.doors.size()) {
        r_error = "传入的世界状态与当前容器图维度不一致";
        return false;
    }
    if (!std::isfinite(action.t_s) || action.t_s < 0.0) {
        r_error = "外部事件时间戳非法";
        return false;
    }
    if (action.t_s > 0.0 && std::abs(action.t_s - state.t_s) > 1e-6) {
        r_error = "外部事件时间戳与当前状态时刻不一致";
        return false;
    }

    ActionDef fixed = action;
    fixed.t_s = state.t_s;
    if (!validate_single_action(graph_, fixed, r_error)) {
        return false;
    }

    WorldState next_state = state;
    GraphDef next_graph = graph_;
    std::vector<int32_t> next_offsets = impl_->threshold_offsets;
    bool next_mutated = topology_mutated_;

    if (is_topology_mutation(fixed.kind)) {
        if (!apply_topology_mutation_checked(next_graph, next_state, fixed, 0, next_offsets, r_error)) {
            return false;
        }
        next_mutated = true;
    } else {
        apply_external_action(next_graph, fixed, 0, next_offsets, next_state);
    }

    if (next_mutated != topology_mutated_ || is_topology_mutation(fixed.kind)) {
        graph_ = std::move(next_graph);
        topology_mutated_ = next_mutated;
        impl_->rebuild_components_preserving_caches(graph_);
        stats_.component_count = impl_->comps.size();
    }
    state = std::move(next_state);
    return true;
}

bool ContainerWorld::apply_action_now(WorldState &state, const ActionDef &action, std::string &r_error) {
    if (!std::isfinite(state.t_s) || state.t_s < 0.0) {
        r_error = "当前世界状态时刻非法";
        return false;
    }
    if (state.volumes_m3.size() != graph_.containers.size() ||
            state.evap_factors.size() != graph_.containers.size() ||
            state.point_sources_m3s.size() != graph_.containers.size() ||
            state.doors.size() != graph_.doors.size() ||
            state.threshold_active.size() != impl_->total_thresholds ||
            state.waterfall_queues.size() != graph_.doors.size() ||
            state.waterfall_inflight_m3.size() != graph_.doors.size()) {
        r_error = "传入的世界状态与当前容器图维度不一致";
        return false;
    }
    if (!std::isfinite(action.t_s) || action.t_s < 0.0) {
        r_error = "实时外部动作时间戳非法";
        return false;
    }
    if (action.t_s > 0.0 && std::abs(action.t_s - state.t_s) > 1e-6) {
        r_error = "实时外部动作时间戳与当前状态时刻不一致";
        return false;
    }

    ActionDef fixed = action;
    fixed.t_s = state.t_s;
    if (!validate_single_action(graph_, fixed, r_error)) {
        return false;
    }
    if (state.next_action_idx > actions_.size()) {
        r_error = "世界状态动作游标越界";
        return false;
    }

    WorldState next_state = state;
    GraphDef next_graph = graph_;
    std::vector<int32_t> next_offsets = impl_->threshold_offsets;
    bool next_mutated = topology_mutated_;

    while (next_state.next_action_idx < actions_.size() &&
            actions_[next_state.next_action_idx].t_s < next_state.t_s - 1e-9) {
        ++next_state.next_action_idx;
    }
    while (next_state.next_action_idx < actions_.size() &&
            actions_[next_state.next_action_idx].t_s <= next_state.t_s + 1e-9) {
        const auto &cur_act = actions_[next_state.next_action_idx];
        if (is_topology_mutation(cur_act.kind)) {
            if (!apply_topology_mutation_checked(next_graph, next_state, cur_act,
                    next_state.next_action_idx, next_offsets, r_error)) {
                return false;
            }
            next_mutated = true;
        } else {
            apply_external_action(next_graph, cur_act,
                    next_state.next_action_idx, next_offsets, next_state);
        }
        ++next_state.next_action_idx;
    }

    const uint32_t insert_pos = next_state.next_action_idx;
    if (insert_pos > 0 && fixed.t_s < actions_[insert_pos - 1].t_s) {
        if (actions_[insert_pos - 1].t_s - fixed.t_s <= 1e-9) {
            fixed.t_s = actions_[insert_pos - 1].t_s;
        } else {
            r_error = "实时外部动作时刻早于已执行动作历史";
            return false;
        }
    }

    std::vector<ActionDef> next_actions = actions_;
    next_actions.insert(next_actions.begin() + static_cast<std::ptrdiff_t>(insert_pos), fixed);
    if (!validate_actions(base_graph_, next_actions, r_error)) {
        return false;
    }

    if (is_topology_mutation(fixed.kind)) {
        if (!apply_topology_mutation_checked(next_graph, next_state, next_actions[insert_pos],
                insert_pos, next_offsets, r_error)) {
            return false;
        }
        next_mutated = true;
    } else {
        apply_external_action(next_graph, next_actions[insert_pos], insert_pos, next_offsets, next_state);
    }
    next_state.next_action_idx = insert_pos + 1;

    if (next_mutated != topology_mutated_ || is_topology_mutation(fixed.kind)) {
        graph_ = std::move(next_graph);
        topology_mutated_ = next_mutated;
        impl_->rebuild_components_preserving_caches(graph_);
        stats_.component_count = impl_->comps.size();
    }
    actions_.swap(next_actions);
    state = std::move(next_state);
    return true;
}

bool ContainerWorld::set_weather_override(double t0_s, double t1_s, double evap_rate_ms,
        const std::vector<double> &rain_rates_ms, std::string &r_error) {
    if (!std::isfinite(t0_s) || !std::isfinite(t1_s) || t0_s < 0.0 || !(t1_s > t0_s + 1e-9)) {
        r_error = "天气覆盖区间非法（要求 0 <= t0 < t1）";
        return false;
    }
    WeatherSegment over;
    over.t0_s = t0_s;
    over.t1_s = t1_s;
    over.evap_rate_ms = evap_rate_ms;
    over.rain_rates_ms = rain_rates_ms;
    if (!validate_weather({over}, r_error)) {
        return false;
    }

    std::vector<WeatherSegment> next;
    next.reserve(weather_.size() + 2);
    bool inserted = false;
    for (const auto &seg : weather_) {
        if (seg.t1_s <= t0_s + 1e-9) {
            WeatherSegment clipped = seg;
            if (clipped.t1_s > t0_s) clipped.t1_s = t0_s;
            if (clipped.t1_s > clipped.t0_s + 1e-9) next.push_back(std::move(clipped));
            continue;
        }
        if (seg.t0_s >= t1_s - 1e-9) {
            if (!inserted) {
                next.push_back(over);
                inserted = true;
            }
            WeatherSegment clipped = seg;
            if (clipped.t0_s < t1_s) clipped.t0_s = t1_s;
            if (clipped.t1_s > clipped.t0_s + 1e-9) next.push_back(std::move(clipped));
            continue;
        }
        if (seg.t0_s < t0_s - 1e-9) {
            next.push_back({seg.t0_s, t0_s, seg.evap_rate_ms, seg.rain_rates_ms});
        }
        if (!inserted) {
            next.push_back(over);
            inserted = true;
        }
        if (seg.t1_s > t1_s + 1e-9) {
            next.push_back({t1_s, seg.t1_s, seg.evap_rate_ms, seg.rain_rates_ms});
        }
    }
    if (!inserted) {
        next.push_back(over);
    }

    if (!validate_weather(next, r_error)) {
        return false;
    }
    weather_.swap(next);
    clear_caches();
    return true;
}

bool ContainerWorld::replace_weather_from(double t_from_s,
        const std::vector<WeatherSegment> &source_weather, std::string &r_error) {
    if (!std::isfinite(t_from_s) || t_from_s < 0.0) {
        r_error = "天气恢复起始时刻非法";
        return false;
    }
    if (!validate_weather(source_weather, r_error)) {
        return false;
    }

    std::vector<WeatherSegment> next;
    next.reserve(weather_.size() + source_weather.size());
    for (const auto &seg : weather_) {
        if (seg.t1_s <= t_from_s + 1e-9) {
            WeatherSegment clipped = seg;
            if (clipped.t1_s > t_from_s) clipped.t1_s = t_from_s;
            if (clipped.t1_s > clipped.t0_s + 1e-9) next.push_back(std::move(clipped));
        } else if (seg.t0_s < t_from_s - 1e-9) {
            next.push_back({seg.t0_s, t_from_s, seg.evap_rate_ms, seg.rain_rates_ms});
        }
    }
    for (const auto &seg : source_weather) {
        if (seg.t1_s <= t_from_s + 1e-9) continue;
        if (seg.t0_s < t_from_s) {
            if (seg.t1_s > t_from_s + 1e-9) {
                next.push_back({t_from_s, seg.t1_s, seg.evap_rate_ms, seg.rain_rates_ms});
            }
        } else {
            next.push_back(seg);
        }
    }
    if (next.empty()) {
        next = source_weather;
    }
    if (!validate_weather(next, r_error)) {
        return false;
    }
    weather_.swap(next);
    clear_caches();
    return true;
}

void ContainerWorld::clear_caches() {
    for (auto &c : impl_->caches) c.clear();
}

} // namespace zhouzhu::liquid_water::container
