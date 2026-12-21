#include "shallow_water.h"
#include "swe_parallel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>

namespace swe {

double Section::stored_depth(double h) const {
    if (!bank_m) return h;
    return (hi - lo) * std::min(h, bank_m) + std::max(0.0, h - bank_m);
}

double Section::depth(double stored) const {
    if (!bank_m) return stored;
    const double bank_storage = (hi - lo) * bank_m;
    return stored <= bank_storage ? stored / (hi - lo) : bank_m + (stored - bank_storage);
}

double Section::hydraulic_radius(double h, double dx) const {
    if (!bank_m) return h;
    // 整条槽仅有两侧墙，按各格所占槽底宽分摊侧壁湿周。内部格缝不增加湿周。
    // 漫肩后计入本格浸湿的水平台面，不在洪泛区边缘虚设竖墙。
    if (h <= bank_m) return h / (1.0 + 2.0 * h / full_width_m);
    const double side_share = dx * (hi - lo) / full_width_m;
    return dx * stored_depth(h) / (dx + 2.0 * bank_m * side_share);
}

namespace {

void require(bool ok, const char *message) {
    if (!ok) throw std::invalid_argument(message);
}

} // namespace

Section Section::at(const DynamicBedSample &bed, double x, double z, double dx) {
    if (!bed.channel) return {};
    const auto &c = *bed.channel;
    require((c.axis == BedChannel::Axis::x || c.axis == BedChannel::Axis::z) &&
            bed.holds_water() && std::isfinite(c.center_m) && c.width_m > 0.0 && std::isfinite(c.width_m) &&
            c.bank_height_m > 0.0 && std::isfinite(c.bank_height_m), "SWE: invalid channel");
    const bool along_x = c.axis == BedChannel::Axis::x;
    const double offset = c.center_m - (along_x ? z : x);
    const double lo = 0.5 + (offset - 0.5 * c.width_m) / dx;
    const double hi = 0.5 + (offset + 0.5 * c.width_m) / dx;
    require(std::min(1.0, hi) > std::max(0.0, lo), "SWE: channel outside cell footprint");
    return {std::max(0.0, lo), std::min(1.0, hi), c.bank_height_m, c.width_m, along_x, lo < 0.0, hi > 1.0};
}

namespace {

// 水深与平面等效水深互换时保持速度不变。
State with_depth(State s, double h) {
    if (s.h == h) return s;
    const double factor = h / s.h;
    return {h, s.hu * factor, s.hv * factor};
}

double volume(const std::vector<State> &states, const std::vector<Section> &sections, double area) {
    double sum = 0.0, correction = 0.0;
    for (size_t k = 0; k < states.size(); ++k) {
        accumulate_volume(sum,correction,sections[k].stored_depth(states[k].h));
    }
    return sum * area;
}

struct Side {
    double h, u, v, c;
};

struct Trace {
    double h, u, v, bed_shift; // 单元一侧的水深、法向与切向速度、相对格心的床高
};

Side reconstruct(Trace s, double rise, double g) {
    if (s.h <= rise) return {};
    const double h = s.h - rise;
    return {h, s.u, s.v, std::sqrt(g * h)};
}

// MC 限制的格心至格面增量。水深增量至多为本格水深，不会构造负水柱。
double half_slope(double backward, double forward) {
    if (backward > 0.0 && forward > 0.0) return std::min({backward, forward, 0.25 * (backward + forward)});
    if (backward < 0.0 && forward < 0.0) return std::max({backward, forward, 0.25 * (backward + forward)});
    return 0.0;
}

struct Flux {
    double water, tangent, normal_left, normal_right, speed;
};

Flux hll(Side l, Side r, double g) {
    // 从较深侧沿稀疏波不变量 u±2c 估计进入浅水侧的特征速度。
    // 浅侧重构水柱趋零时，波速界连续趋向干床界，避免床阶退水反复启闭。
    double sl = std::min({l.u - l.c, r.u - r.c, r.u - 2.0 * r.c + l.c});
    double sr = std::max({l.u + l.c, r.u + r.c, l.u + 2.0 * l.c - r.c});
    if (l.h == 0.0) sl = r.u - 2.0 * r.c;
    if (r.h == 0.0) sr = l.u + 2.0 * l.c;
    sl = std::min(0.0, sl);
    sr = std::max(0.0, sr);
    const double wl = sr / (sr - sl), wr = -sl / (sr - sl);
    const double ml = wl * l.h * (l.u - sl), mr = wr * r.h * (r.u - sr);
    const double advected = ml * l.u + mr * r.u;
    const double dp = 0.5 * g * (r.h - l.h) * (r.h + l.h);
    return {ml + mr, ml * l.v + mr * r.v, advected + wr * dp, advected - wl * dp, std::max(-sl, sr)};
}

// 一条共享面上分别积分槽底条带和岸肩条带。横过主槽侧边时，
// 只有槽底确实延伸到另一侧才允许低于肩高的水通过。
double sill(const Section &s, bool along_x, bool high_side, double at) {
    if (along_x == s.along_x) return at >= s.lo && at < s.hi ? 0.0 : s.bank_m;
    return (high_side ? s.crosses_high : s.crosses_low) ? 0.0 : s.bank_m;
}

} // namespace

FaceStrips::FaceStrips(const Section &left, const Section &right, bool along_x) {
    std::array<double, 6> cuts{0.0, 1.0};
    int n = 2;
    for (const auto *s : {&left, &right}) {
        if (s->bank_m && along_x == s->along_x) {
            cuts[n++] = s->lo;
            cuts[n++] = s->hi;
        }
    }
    std::sort(cuts.begin(), cuts.begin() + n);
    for (int i = 1; i < n; ++i) {
        const double width = cuts[i] - cuts[i - 1];
        if (width == 0.0) continue;
        const double at = 0.5 * (cuts[i] + cuts[i - 1]);
        strips[count++] = {cuts[i-1], cuts[i], sill(left, along_x, true, at), sill(right, along_x, false, at)};
    }
}

namespace {

Flux face_flux(Trace a, Trace b, const Section &left, const Section &right, bool along_x, double dz, double g) {
    const double delta = dz + b.bed_shift - a.bed_shift;
    auto strip = [&](double za, double zb) {
        const auto l = reconstruct(a, std::max(za, delta + zb), g);
        const auto r = reconstruct(b, std::max(zb, za - delta), g);
        return l.h == 0.0 && r.h == 0.0 ? Flux{} : hll(l, r, g);
    };
    if (!left.bank_m && !right.bank_m) return strip(0.0, 0.0);
    const FaceStrips profile(left, right, along_x);
    Flux total{};
    for (int i = 0; i < profile.count; ++i) {
        const auto &part = profile.strips[i];
        const double width = part.hi - part.lo;
        const auto f = strip(part.left_m, part.right_m);
        total.water += width * f.water;
        total.tangent += width * f.tangent;
        total.normal_left += width * f.normal_left;
        total.normal_right += width * f.normal_right;
        total.speed = std::max(total.speed, f.speed);
    }
    return total;
}

} // namespace

void apply_manning(State &s, double radius, double n, double g, double dt) {
    if (n == 0.0 || s.h == 0.0 || dt == 0.0) return;
    require(radius > 0.0 && std::isfinite(radius) && n >= 0.0 && std::isfinite(n) &&
            g > 0.0 && std::isfinite(g) && dt > 0.0 && std::isfinite(dt), "SWE: invalid friction inputs");
    // v + dt g n² v²/R^(4/3) = |u*|。正根有理化，先开方再作 hypot，
    // 避免极薄膜上直接除以 R^(4/3) 或在小阻力下相减丢精度。
    const double speed = std::hypot(s.hu / s.h, s.hv / s.h);
    const double r = std::cbrt(radius);
    const double root = n * std::sqrt(g) * std::sqrt(dt) * std::sqrt(speed) / (r * r);
    const double keep = 1.0 / (0.5 + std::hypot(0.5, root));
    s.hu *= keep;
    s.hv *= keep;
}

std::vector<DrainShaft> DrainShaft::cluster(const std::vector<Cell> &points,double dx,double west,double north,
                                            const std::function<bool(int,int)> &land) {
    const std::set<Cell> all(points.begin(),points.end());
    auto remaining=all;
    std::vector<DrainShaft> result;
    while (!remaining.empty()) {
        DrainShaft d;
        const auto origin=*remaining.begin();
        d.holes.push_back(origin);
        remaining.erase(origin);
        bool coast=false;
        for (size_t k=0;k<d.holes.size();++k) {
            const auto [i,j]=d.holes[k];
            d.state.x+=west+(i+.5)*dx;
            d.state.z+=north+(j+.5)*dx;
            for (auto [di,dj]:{Cell{-1,0},Cell{1,0},Cell{0,-1},Cell{0,1}}) {
                const Cell other{i+di,j+dj};
                if (remaining.erase(other)) d.holes.push_back(other);
                else if (land(i+di,j+dj))
                    d.perimeter.push_back({west+(i+di+.5)*dx,north+(j+dj+.5)*dx,0.,0.,-di,-dj});
                else if (!all.count(other)) coast=true;
            }
        }
        if (coast || d.perimeter.empty()) continue;
        auto &s=d.state;
        s.x/=d.holes.size();s.z/=d.holes.size();
        s.id=(uint64_t(uint32_t(int64_t(std::floor(west/dx))+origin.first))<<32) |
            uint32_t(int64_t(std::floor(north/dx))+origin.second);
        s.polygon=d.perimeter;
        s.area_m2=d.holes.size()*dx*dx;
        s.equiv_diameter_m=std::sqrt(4.*s.area_m2/3.141592653589793);
        result.push_back(std::move(d));
    }
    return result;
}

void Solver::build_shafts() {
    const int w=grid_.columns;
    std::vector<DrainShaft::Cell> holes;
    for (int k=0;k<int(bed_.size());++k) if (bed_[k].through_void) holes.emplace_back(k%w,k/w);
    shafts_=DrainShaft::cluster(holes,grid_.cell_m,grid_.west_m,grid_.north_m,[&](int i,int j) {
        return i>=0 && i<w && j>=0 && j<grid_.rows && bed_[j*w+i].holds_water();
    });
    index_shafts();
}

void Solver::index_shafts() {
    shaft_at_.clear();
    if (shafts_.empty()) return;
    shaft_at_.assign(bed_.size(),{-1,-1,-1,-1});
    for (int id=0;id<int(shafts_.size());++id) for (const auto &p:shafts_[id].perimeter) {
        const int i=int((p.x-grid_.west_m)/grid_.cell_m),j=int((p.z-grid_.north_m)/grid_.cell_m);
        shaft_at_.at(j*grid_.columns+i)[(p.nz?2:0)+(p.nx+p.nz>0)]=id;
    }
    limit_shafts(cells_,0);
}

// 孔边的相邻格因一侧为空而采用常值重构，先用完全相同的 HLL 通量按固定顺序归约。
// 只缩放孔边，不动其他面；并行扫描时只读本阶段的系数。
void Solver::limit_shafts(const std::vector<State> &field,int stage) {
    const double dx=grid_.cell_m,g=grid_.gravity_m_s2;
    for (auto &d:shafts_) {
        auto &s=d.state;
        s.wet_rim=d.outside;
        double raw=d.outside_flow;
        for (auto p:d.perimeter) {
            const int k=int((p.z-grid_.north_m)/dx)*grid_.columns+int((p.x-grid_.west_m)/dx);
            const auto &b=bed_[k];
            const auto &q=field[k];
            if (!(q.h>0. && cells_[k].h>0.) || (p.nx>0?b.blocked.east:p.nx<0?b.blocked.west:
                    p.nz>0?b.blocked.south:b.blocked.north)) continue;
            const bool x=p.nx!=0;
            const Trace a{q.h,(x?q.hu:q.hv)/q.h,(x?q.hv:q.hu)/q.h,0.};
            const auto &sec=sections_[k];
            const bool positive=p.nx+p.nz>0;
            const auto f=positive ? face_flux(a,{},sec,{},x,0.,g) : face_flux({},a,{},sec,x,0.,g);
            p.flow=dx*(positive ? f.water : -f.water);
            raw+=p.flow;
            p.vx=q.hu/q.h;p.vz=q.hv/q.h;
            p.depth_m=q.h; p.bed_y=b.bed_y;
            s.wet_rim.push_back(p);
        }
        d.scale=s.limit(raw,g);
        if (!stage) {
            d.first_scale=d.scale;
            d.first_flow=s.flow_m3s; d.first_raw=raw;
            d.first_depth=s.mean_depth_m; d.first_bed=s.bed_y;
        } else {
            // 发布两个阶段的等权实测流量，与 outflow 账本使用同一个时间积分。
            s.flow_m3s=.5*(d.first_flow+s.flow_m3s);
            s.raw_flow_m3s=.5*(d.first_raw+raw);
            s.mean_depth_m=.5*(d.first_depth+s.mean_depth_m);
            s.bed_y=.5*(d.first_bed+s.bed_y);
            s.surface_y=s.bed_y+s.mean_depth_m;
            s.jet(g);
        }
    }
}

double Audit::residual_m3() const {
    return std::abs((current_m3 - initial_m3) - injected_m3 + out_m3() - exchange_m3);
}

Solver::Solver(Grid grid, const DynamicBedSampler &sampler, const Initial &initial)
        : grid_(grid), terrain_version_(sampler.terrain_version()) {
    const double dx = grid.cell_m, area = dx * dx;
    require(grid.columns > 0 && grid.rows > 0 && grid.rows <= std::numeric_limits<int>::max() / grid.columns,
            "SWE: invalid grid size");
    require(dx > 0.0 && area > 0.0 && std::isfinite(area) &&
            std::isfinite(grid.west_m + grid.columns * dx) && std::isfinite(grid.north_m + grid.rows * dx),
            "SWE: invalid grid geometry");
    require(grid.gravity_m_s2 > 0.0 && std::isfinite(grid.gravity_m_s2) && grid.cfl > 0.0 && grid.cfl <= 0.5,
            "SWE: invalid gravity or CFL");
    const auto periodic = [](Boundary a, Boundary b, double drop) {
        require((a == Boundary::periodic) == (b == Boundary::periodic) && std::isfinite(drop) &&
                (a == Boundary::periodic || drop == 0.0), "SWE: inconsistent periodic boundaries");
    };
    periodic(grid.west, grid.east, grid.period_drop_x_m);
    periodic(grid.north, grid.south, grid.period_drop_z_m);
    const int count = grid.rows * grid.columns;
    sections_.reserve(count);
    bed_.reserve(count);
    cells_.reserve(count);
    for (int k = 0; k < count; ++k) {
        const double x = grid.west_m + (k % grid.columns + 0.5) * dx;
        const double z = grid.north_m + (k / grid.columns + 0.5) * dx;
        const auto b = sampler.sample_cell(x, z, dx);
        require(std::isfinite(b.bed_y) && std::isfinite(b.manning_n) && b.manning_n >= 0.0 &&
                std::isfinite(b.infiltration_m_s) && b.infiltration_m_s >= 0.0, "SWE: invalid bed sample");
        sections_.push_back(Section::at(b, x, z, dx));
        bed_.push_back(b);
        cells_.push_back(b.holds_water() && initial ? initial(x, z, b) : State{});
        check_state(cells_.back());
    }
    require(terrain_version_ == sampler.terrain_version(), "SWE: terrain changed while sampling");
    lines_.resize(std::max(grid.rows,grid.columns));
    predictor_.resize(count);
    forcing_.resize(count);
    stage_faces_.resize(count);
    discharges_.resize(count);
    next_.resize(count);
    changes_.resize(count);
    audit_.initial_m3 = audit_.current_m3 = volume(cells_, sections_, area);
    build_shafts();
    require(std::isfinite(audit_.initial_m3), "SWE: initial volume overflow");
}

// 工人不写共享审计计数。异常在汇合后由主调线程登记一次。
namespace {
struct InvalidState : std::domain_error {
    bool negative;
    InvalidState(const char *why, bool depth) : std::domain_error(why), negative(depth) {}
};
}

void Solver::check_state(const State &s) {
    if (!std::isfinite(s.h) || !std::isfinite(s.hu) || !std::isfinite(s.hv) ||
            (s.h > 0.0 && (!std::isfinite(s.hu / s.h) || !std::isfinite(s.hv / s.h)))) {
        throw InvalidState("SWE: non-finite water state",false);
    }
    if (s.h < 0.0) {
        throw InvalidState("SWE: negative depth, update rejected",true);
    }
    if (s.h == 0.0 && (s.hu != 0.0 || s.hv != 0.0))
        throw std::domain_error("SWE: dry cell has momentum");
}

void Solver::distribute(const std::vector<Source> &sources) {
    const double area = grid_.cell_m * grid_.cell_m;
    for (const auto &src : sources) {
        if (src.cells.empty() && !src.flow_m3s && !decoded_.empty()) continue;
        require(std::isfinite(src.flow_m3s) && std::isfinite(src.vx_m_s) && std::isfinite(src.vz_m_s),
                "SWE: invalid source rate or velocity");
        double weights = 0.0;
        for (const auto &c : src.cells) {
            require(c.column >= 0 && c.column < grid_.columns && c.row >= 0 && c.row < grid_.rows &&
                    bed_[c.row * grid_.columns + c.column].holds_water(), "SWE: invalid source location");
            require(c.weight > 0.0, "SWE: invalid source weight");
            weights += c.weight;
        }
        require(weights > 0.0 && std::isfinite(weights), "SWE: invalid source coverage");
        for (const auto &c : src.cells) {
            auto &change = forcing_[c.row * grid_.columns + c.column];
            const double rate = src.flow_m3s * (c.weight / weights) / area;
            if (rate < 0.0) {
                change.pump -= rate;
            } else {
                change.supply.h += rate;
                change.supply.hu += rate * src.vx_m_s;
                change.supply.hv += rate * src.vz_m_s;
            }
        }
    }
}

double Solver::transport(const std::vector<State> &field, double max_dt, double &escape_rate,
                         ExchangeBoundary *boundary, int stage, JobPool *pool) {
    const bool local=!decoded_.empty();
    if (local) for (int k:active_) changes_[k]={};
    else std::fill(changes_.begin(),changes_.end(),Change{});
    if (!shafts_.empty()) limit_shafts(field,stage);
    const double dx = grid_.cell_m, g = grid_.gravity_m_s2;
    escape_rate = 0.0;
    auto sweep = [&](bool along_x, int length, int lines, Boundary low, Boundary high, double drop) {
        const bool periodic = low == Boundary::periodic;
        const int stride = along_x ? 1 : grid_.columns;
        auto line = [&](int j) {
            double speed = 0.0, escaped = 0.0;
            auto blocked = [&](int a, int b) {
                return (a >= 0 && (along_x ? bed_[a].blocked.east : bed_[a].blocked.south)) ||
                       (b >= 0 && (along_x ? bed_[b].blocked.west : bed_[b].blocked.north));
            };
            struct Pair { Trace minus, plus; };
            auto traces = [&](int k, int i) -> Pair {

                const State &s = field[k];
                if (s.h == 0.0) return {};
                auto normal = [&](const State &q) { return q.h ? (along_x ? q.hu : q.hv) / q.h : 0.0; };
                auto tangent = [&](const State &q) { return q.h ? (along_x ? q.hv : q.hu) / q.h : 0.0; };
                const Trace center{s.h, normal(s), tangent(s), 0.0};
                // 边界、阻水面和非矩形断面不跨界拟合斜率，退回保正的常值重构。
                if ((local && decoded_[k]==2) || (!periodic && (i == 0 || i == length - 1)) || sections_[k].bank_m) return {center, center};
                const int m = i == 0 ? k + (length - 1) * stride : k - stride;
                const int p = i == length - 1 ? k - (length - 1) * stride : k + stride;
                if (blocked(m, k) || blocked(k, p) || !bed_[m].holds_water() || !bed_[p].holds_water() ||
                        sections_[m].bank_m || sections_[p].bank_m) return {center, center};
                const auto &l = field[m], &r = field[p];
                const double dl = bed_[k].bed_y - bed_[m].bed_y - (i == 0 ? drop : 0.0);
                const double dr = bed_[p].bed_y - bed_[k].bed_y - (i == length - 1 ? drop : 0.0);
                // 连续陡坡上单格落差也能超过水深。若两侧同向且床面二阶差小于
                // 最浅水柱，保留格内 -gh Δη 与摩阻的平衡。干前沿、凸槛和突阶仍回退。
                const bool step=std::abs(dl)>=std::min(l.h,s.h) || std::abs(dr)>=std::min(r.h,s.h);
                if (step && (dl*dr<=0. || std::abs(dl-dr)>=std::min({l.h,s.h,r.h})))
                    return {center, center};
                const double dh = half_slope(s.h - l.h, r.h - s.h);
                const double eta = half_slope(s.h - l.h + dl, r.h - s.h + dr);
                const double du = half_slope(center.u - normal(l), normal(r) - center.u);
                const double dv = half_slope(center.v - tangent(l), tangent(r) - center.v);
                // 面通量中已经消去两端重构水柱各自的静压。格内床坡与压差
                // 合并成 -g h Δη，水平静湖时该项严格消失。
                auto &rate = along_x ? changes_[k].hu : changes_[k].hv;
                rate -= 2.0 * g * s.h * eta;
                auto edge = [&](double sign) {
                    const double scale = sign * (1.0 - sign * dh / s.h);
                    return Trace{s.h + sign * dh, center.u + scale * du, center.v + scale * dv, sign * (eta - dh)};
                };
                // 用另一侧水深加权速度增量，两端 hu、hv 的平均保持格心值。
                return {edge(-1.0), edge(1.0)};
            };

            auto wall = [&](int k, double sign, Trace s,double fraction=1.) {
                if (s.h == 0.0) return;
                const double u = sign * s.u;
                const double wave = std::abs(u) + std::sqrt(g * s.h);
                speed = std::max(speed, wave);
                auto &momentum = along_x ? changes_[k].hu : changes_[k].hv;
                momentum -= fraction * sign * sections_[k].stored_depth(s.h) * u * (u + wave);
            };
            auto face = [&](int a, int b, Trace ta, Trace tb, double fall, ExchangePort *port = nullptr) {
                if (!decoded_.empty() && (a<0 || !decoded_[a]) && (b<0 || !decoded_[b])) return;
                const bool left = a >= 0 && bed_[a].holds_water();
                const bool right = b >= 0 && bed_[b].holds_water();
                if (port && !port->active) port = nullptr;
                if (port && !left && !right) return;
                const bool coupled = port && port->bed.holds_water();
                const double ha = left ? cells_[a].h : coupled ? port->state.h : 0.0;
                const double hb = right ? cells_[b].h : coupled ? port->state.h : 0.0;
                // 整步使用同一个已湿连通域。预测阶段刚收到水的干格不能在
                // 修正阶段再把这份水传给下一干格，避免一个 CFL 步跨越两条干边。
                if (ha == 0.0 && hb == 0.0) return;
                if (coupled && port->state.h > 0.0) {
                    const auto &q = port->state;
                    (a < 0 ? ta : tb) = {q.h, (along_x ? q.hu : q.hv) / q.h, (along_x ? q.hv : q.hu) / q.h, 0.0};
                }
                if (ta.h == 0.0 && tb.h == 0.0) return;
                const bool outer_wall = port ? (a < 0 ? (along_x ? port->bed.blocked.east : port->bed.blocked.south)
                                                       : (along_x ? port->bed.blocked.west : port->bed.blocked.north))
                                             : (a < 0 && low == Boundary::wall) || (b < 0 && high == Boundary::wall);
                if (blocked(a, b) || outer_wall) {
                    if (left) wall(a, 1.0, ta);
                    if (right) wall(b, -1.0, tb);
                    return;
                }
                const double dz = coupled ? (left ? port->bed.bed_y - bed_[a].bed_y : bed_[b].bed_y - port->bed.bed_y)
                                          : left && right ? bed_[b].bed_y - bed_[a].bed_y - fall : 0.0;
                // 新淹没的床阶以步初已接受的水头判定开通。预测场可能仅短暂越槛，
                // 在邻格确认越槛前沿用反射边界，两侧共用同一开闭判定。
                if ((dz > 0.0 && hb == 0.0 && ha <= dz) || (dz < 0.0 && ha == 0.0 && hb <= -dz)) {
                    if (left) wall(a, 1.0, ta);
                    if (right) wall(b, -1.0, tb);
                    return;
                }
                const Section plain{};
                const auto &sa = left ? sections_[a] : coupled ? port->section : plain;
                const auto &sb = right ? sections_[b] : coupled ? port->section : plain;
                Flux f = face_flux(ta, tb, sa, sb, along_x, dz, g);
                if (f.speed == 0.0) {
                    if (left) wall(a, 1.0, ta);
                    if (right) wall(b, -1.0, tb);
                    return;
                }
                // 最窄湿宽占比限制槽内小控制体的时间步。
                speed = std::max(speed, f.speed / std::min(sa.hi - sa.lo, sb.hi - sb.lo));
                if (!shaft_at_.empty() && !coupled && left!=right) {
                    const int id=shaft_at_[left?a:b][(along_x?0:2)+int(left)];
                    if (id>=0) {
                        const double scale=shafts_[id].scale;
                        if (scale<1.) {
                            wall(left?a:b,left?1.:-1.,left?ta:tb,1.-scale);
                            f.water*=scale; f.tangent*=scale;
                            f.normal_left*=scale; f.normal_right*=scale;
                        }
                    }
                }
                if (coupled) {
                    // 先在同一条数值通量上落实外侧可用库存，再交给 RK 和回写账。
                    const double sign = left ? -1.0 : 1.0;
                    const double incoming = sign * f.water * dx;
                    if (incoming > port->max_in_m3s) {
                        const double scale = port->max_in_m3s / incoming;
                        f.water *= scale;
                        f.tangent *= scale;
                        f.normal_left *= scale;
                        f.normal_right *= scale;
                    }
                    port->rates[stage] = sign * f.water * dx;
                    port->normal[stage]=sign*(left?f.normal_right:f.normal_left)*dx;
                    port->tangent[stage]=sign*f.tangent*dx;
                } else if (port) {
                    port->rates[stage] = (left ? f.water : -f.water)*dx;
                }
                auto add = [&](int k, double sign, double normal) {
                    auto &d = changes_[k];
                    const double into = sign * f.water;
                    if (into > 0.0) d.in += into;
                    else d.out -= into;
                    d.hu += sign * (along_x ? normal : f.tangent);
                    d.hv += sign * (along_x ? f.tangent : normal);
                };
                if (left) add(a, -1.0, f.normal_left);
                else if (!coupled) escaped -= f.water * dx;
                if (right) add(b, 1.0, f.normal_right);
                else if (!coupled) escaped += f.water * dx;
                if (a >= 0) {
                    auto &out = changes_[a].faces;
                    (along_x ? out.east : out.south) = f.water * dx;
                }
            };
            const int first = along_x ? j * grid_.columns : j;
            auto sweep_run=[&](int begin,int end) {
                int k=first+begin*stride;
                const auto start=traces(k,begin);
                if (begin) face(k-stride,k,traces(k-stride,begin-1).plus,start.minus,0.);
                else if (!periodic) face(-1,k,{},start.minus,0.,
                    boundary?&(along_x?boundary->west:boundary->north)[j]:nullptr);
                Trace previous=start.plus;
                for (int i=begin+1;i<end;++i) {
                    k+=stride;
                    const auto current=traces(k,i);
                    face(k-stride,k,previous,current.minus,0.);
                    previous=current.plus;
                }
                if (end<length) face(k,k+stride,previous,traces(k+stride,end).minus,0.);
                else if (periodic) face(k,first,previous,start.minus,drop);
                else face(k,-1,previous,{},0.,boundary?&(along_x?boundary->east:boundary->south)[j]:nullptr);
            };
            if (local) for (const auto &r:(along_x?rows_:columns_)[j]) sweep_run(r.begin,r.end);
            else sweep_run(0,length);
            lines_[j] = {speed,escaped};
        };
        parallel_ranges(pool,lines,[&](int begin, int end) {
            for (int j = begin; j < end; ++j) line(j);
        });
        // 两轴间显式汇合，避免交叉面同时更新同一水柱。固定按行（列）号归约。
        double speed = 0.0;
        for (int j = 0; j < lines; ++j) {
            speed = std::max(speed,lines_[j].speed);
            escape_rate += lines_[j].escaped;
        }
        return speed;
    };
    double speed_x = sweep(true, grid_.columns, grid_.rows, grid_.west, grid_.east, grid_.period_drop_x_m);
    double speed_z = sweep(false, grid_.rows, grid_.columns, grid_.north, grid_.south, grid_.period_drop_z_m);
    double dt = max_dt;
    const auto count=local?active_.size():field.size();
    for (size_t k=0;k<count;++k) {
        const size_t i=local?active_[k]:k;
        const auto &s = sections_[i];
        const double water = s.stored_depth(field[i].h);
        if (changes_[i].out > 0.0) dt = std::min(dt, 0.9 * dx * (water / changes_[i].out));
        const auto &src = forcing_[i].supply;
        if (src.h > 0.0) {
            const double wave = 2.0 * std::sqrt(g * s.depth(water + max_dt * src.h));
            speed_x = std::max(speed_x, (std::abs(src.hu / src.h) + wave) / (s.hi - s.lo));
            speed_z = std::max(speed_z, (std::abs(src.hv / src.h) + wave) / (s.hi - s.lo));
        }
    }
    if (speed_x + speed_z > 0.0) dt = std::min(dt, grid_.cfl * dx / (speed_x + speed_z));
    if (!(dt > 0.0) || !std::isfinite(speed_x + speed_z) || !std::isfinite(escape_rate)) {
        ++audit_.nan_inf_events;
        throw std::domain_error("SWE: invalid wave speed or flux");
    }
    return dt;
}

State Solver::euler(size_t i, const State &stored, double ratio) {
    const auto &d = changes_[i];
    State s = stored;
    s.h = (s.h - ratio * d.out) + ratio * d.in;
    s.hu += ratio * d.hu;
    s.hv += ratio * d.hv;
    check_state(s);
    return s;
}

State Solver::friction(size_t i, const State &stored, double dt) {
    const auto &section = sections_[i];
    State s = with_depth(stored, section.depth(stored.h));
    check_state(s);
    if (bed_[i].manning_n > 0.0 && s.h > 0.0) {
        const double radius=section.hydraulic_radius(s.h,grid_.cell_m);
        apply_manning(s,radius,bed_[i].resistance(radius),grid_.gravity_m_s2,dt);
        check_state(s);
    }
    return s;
}

double Solver::step(double max_dt_s, const std::vector<Source> &sources, ExchangeBoundary *boundary, JobPool *pool,
                    const TimedSources &timed) try {
    require(max_dt_s > 0.0 && std::isfinite(max_dt_s), "SWE: invalid time interval");
    const bool local=!decoded_.empty();
    const int count=int(local?active_.size():cells_.size());
    const auto prepare = [&](double dt) {
        if (local) for (int k:active_) forcing_[k]={};
        else std::fill(forcing_.begin(), forcing_.end(), Forcing{});
        distribute(sources);
        if (timed) distribute(timed(dt));
    };
    prepare(max_dt_s);
    const double dx = grid_.cell_m, area = dx * dx;
    if (boundary) {
        require(grid_.west != Boundary::periodic && grid_.north != Boundary::periodic &&
                boundary->west.size() == size_t(grid_.rows) && boundary->east.size() == size_t(grid_.rows) &&
                boundary->south.size() == size_t(grid_.columns) && boundary->north.size() == size_t(grid_.columns),
                "SWE: inconsistent exchange perimeter");
        for (auto *side : {&boundary->west, &boundary->east, &boundary->north, &boundary->south})
            for (const auto &port : *side) if (port.active) {
                require(std::isfinite(port.bed.bed_y) && port.max_in_m3s >= 0.0 &&
                        std::isfinite(port.max_in_m3s), "SWE: invalid external head or budget");
                check_state(port.state);
            }
    }
    double escape0, escape1, dt;
    // SSP-RK2 的两个 Euler 候选都须满足本阶段 CFL 和排空时限。
    // 预测场需要更短的步长时，回到同一原场重算，不提交试算通量。
    double limit = max_dt_s;
    for (;;) {
        if (boundary) for (auto *side : {&boundary->west, &boundary->east, &boundary->north, &boundary->south})
            for (auto &port : *side) for (int i:{0,1})
                port.rates[i]=port.normal[i]=port.tangent[i]=0.;
        dt = transport(cells_, limit, escape0, boundary, 0, pool);
        // 首次输运取决于原场。CFL 缩短候选区间后，预测及最终入账都须用新区间。
        if (timed && dt != limit) prepare(dt);
        if (audit_.elapsed_s + dt == audit_.elapsed_s)
            throw std::domain_error("SWE: time step below clock resolution");
        parallel_ranges(pool,count,[&](int begin, int end) {
            for (int k=begin;k<end;++k) {
                const int i=local?active_[k]:k;
                const auto a = with_depth(cells_[i], sections_[i].stored_depth(cells_[i].h));
                auto q = euler(i, a, dt / dx);
                // 连续注水和阻力都参与预测面流速，均匀流的预测阶段也应平衡。
                // 纯干格的首次注水在步末落地，预测通量不预支这份新库存。
                if (a.h > 0.0) {
                    const auto &rate = forcing_[i].supply;
                    q.h += dt * rate.h;
                    q.hu += dt * rate.hu;
                    q.hv += dt * rate.hv;
                }
                next_[i] = q;
                predictor_[i] = local && decoded_[i]==2 && !changes_[i].in && !changes_[i].out ?
                    with_depth(q,sections_[i].depth(q.h)) : friction(i, q, dt);
                stage_faces_[i] = changes_[i].faces;
            }
        });
        const double bound = transport(predictor_, dt, escape1, boundary, 1, pool);
        if (bound >= dt) break;
        limit = 0.95 * bound;
        if (timed) prepare(limit);
    }
    parallel_ranges(pool,count,[&](int begin, int end) {
        for (int k=begin;k<end;++k) {
            const int i=local?active_[k]:k;
            const auto &section = sections_[i];
            const auto a = with_depth(cells_[i], section.stored_depth(cells_[i].h));
            // 第二次面通量用已受阻的预测速度，但修正时从阻力前的守恒量
            // 起算，最终动量只隐式扣一次完整 dt 的阻力。
            const auto b = euler(i, next_[i], dt / dx);
            auto &src = forcing_[i];
            const double remaining = a.h > 0.0 ? 0.5 * dt : dt;
            State s{0.5 * (a.h + b.h) + remaining * src.supply.h,
                    0.5 * (a.hu + b.hu) + remaining * src.supply.hu,
                    0.5 * (a.hv + b.hv) + remaining * src.supply.hv};
            if (src.pump > 0.0 && s.h > 0.0) {
                const double take = std::min(s.h, dt * src.pump);
                src.taken = take;
                const double keep = (s.h - take) / s.h;
                s.hu *= keep;
                s.hv *= keep;
                s.h -= take;
            }
            next_[i] = local && decoded_[i]==2 && !changes_[i].in && !changes_[i].out ?
                with_depth(s,section.depth(s.h)) : friction(i, s, dt);
            auto &flux = stage_faces_[i];
            flux.east = 0.5 * (flux.east + changes_[i].faces.east);
            flux.south = 0.5 * (flux.south + changes_[i].faces.south);
        }
    });
    double injected = 0.0, pumped = 0.0, correction = 0.0;
    double change=0.,err=0.;
    for (int k=0;k<count;++k) {
        const int i=local?active_[k]:k;
        const auto &src=forcing_[i];
        if (local) accumulate_volume(change,err,area*(sections_[i].stored_depth(next_[i].h)-
            sections_[i].stored_depth(cells_[i].h)));
        if (src.supply.h>0.0) accumulate_volume(injected,correction,dt * src.supply.h * area);
        pumped += src.taken * area;
    }
    Audit next = audit_;
    accumulate_volume(next.injected_m3,next.injected_roundoff,injected);
    next.pumped_m3 += pumped;
    next.boundary_out_m3 += 0.5 * (escape0 + escape1) * dt;
    if (boundary) for (auto *side : {&boundary->west, &boundary->east, &boundary->north, &boundary->south})
        for (auto &port : *side) {
            const double v = 0.5 * (port.rates[0] + port.rates[1]) * dt;
            port.volume_m3 = port.bed.holds_water() ? v : 0.0;
            port.normal_m4_s=.5*dt*(port.normal[0]+port.normal[1]);
            port.tangent_m4_s=.5*dt*(port.tangent[0]+port.tangent[1]);
            port.rim_m3 = port.bed.holds_water() ? 0.0 : v;
            next.exchange_m3 += port.volume_m3;
        }
    if (local) accumulate_volume(next.current_m3,volume_roundoff_,change);
    else {next.current_m3=volume(next_,sections_,area);volume_roundoff_=0.;}
    next.elapsed_s += dt;
    ++next.steps;
    if (!std::isfinite(next.residual_m3()) || !std::isfinite(next.elapsed_s)) {
        ++audit_.nan_inf_events;
        throw std::domain_error("SWE: non-finite water budget");
    }
    for (auto &m:meters_) {
        const int k=m.site;
        if (local && !decoded_[k]) continue;
        m.east+=dt*stage_faces_[k].east;
        m.south+=dt*stage_faces_[k].south;
        m.supply+=area*(dt*forcing_[k].supply.h-forcing_[k].taken);
        // 点隐式阻力的逆关系 u* = (1 + dt g n² |u| / R^(4/3)) u。
        const auto &s=next_[k];
        if (s.h<=0.) continue;
        const auto &sec=sections_[k];
        const double u=s.hu/s.h,v=s.hv/s.h,speed=std::hypot(u,v);
        const double r=sec.hydraulic_radius(s.h,dx),n=bed_[k].resistance(r);
        const double drag=dt*grid_.gravity_m_s2*n*n*speed/std::pow(r,4./3.);
        const double impulse=area*sec.stored_depth(s.h)*drag;
        m.drag_x-=impulse*u;
        m.drag_z-=impulse*v;
        m.dissipation+=impulse*speed*speed*(1.+.5*drag);
    }
    if (local) for (int k:active_) {
        cells_[k]=next_[k];
        discharges_[k]=stage_faces_[k];
    } else {
        cells_.swap(next_);
        discharges_.swap(stage_faces_);
    }
    audit_ = next;
    return dt;
} catch (const InvalidState &error) {
    if (error.negative) ++audit_.negative_depth_events;
    else ++audit_.nan_inf_events;
    throw;
}

} // namespace swe
