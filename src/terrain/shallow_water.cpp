#include "shallow_water.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace swe {
namespace {

void require(bool ok, const char *message) {
    if (!ok) throw std::invalid_argument(message);
}

double volume(const std::vector<State> &states, double area) {
    double sum = 0.0, correction = 0.0;
    for (const auto &s : states) {
        const double term = s.h - correction;
        const double next = sum + term;
        correction = (next - sum) - term;
        sum = next;
    }
    return sum * area;
}

struct Side {
    double h, u, v, c; // 局部坐标的法向速度、切向速度和重力波速
};

// Audusse 静水重构。只在面上取越过较高床面的水柱，格内总水深保持原值。
// 先减床高差，避免在高海拔把很薄的水膜加到绝对高程时吞掉。
Side reconstruct(const State &s, double rise, bool along_x, double g) {
    if (s.h <= rise) return {};
    const double h = s.h - rise;
    return {h, (along_x ? s.hu : s.hv) / s.h, (along_x ? s.hv : s.hu) / s.h, std::sqrt(g * h)};
}

struct Flux {
    double water, tangent, normal_left, normal_right, speed;
};

// 两格共享一份 HLL 质量和切向动量通量。法向加各自床坡压力修正
// P(h)-P(h*)，再消去同一格对面相等的 P(h)。静水时只剩零压差。
Flux hll(Side l, Side r, double g) {
    double sl = std::min(l.u - l.c, r.u - r.c);
    double sr = std::max(l.u + l.c, r.u + r.c);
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

} // namespace

double Audit::residual_m3() const {
    return std::abs((current_m3 - initial_m3) - injected_m3 + out_m3());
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
    const int count = grid.rows * grid.columns;
    bed_.reserve(count);
    cells_.reserve(count);
    for (int k = 0; k < count; ++k) {
        const double x = grid.west_m + (k % grid.columns + 0.5) * dx;
        const double z = grid.north_m + (k / grid.columns + 0.5) * dx;
        const auto b = sampler.sample(x, z);
        require(std::isfinite(b.bed_y) && std::isfinite(b.manning_n) && b.manning_n >= 0.0 &&
                std::isfinite(b.infiltration_m_s) && b.infiltration_m_s >= 0.0, "SWE: invalid bed sample");
        bed_.push_back(b);
        cells_.push_back(b.holds_water() && initial ? initial(x, z, b) : State{});
        check_state(cells_.back());
    }
    require(terrain_version_ == sampler.terrain_version(), "SWE: terrain changed while sampling");
    next_.resize(count);
    changes_.resize(count);
    audit_.initial_m3 = audit_.current_m3 = volume(cells_, area);
    require(std::isfinite(audit_.initial_m3), "SWE: initial volume overflow");
}

void Solver::check_state(const State &s) {
    if (!std::isfinite(s.h) || !std::isfinite(s.hu) || !std::isfinite(s.hv) ||
            (s.h > 0.0 && (!std::isfinite(s.hu / s.h) || !std::isfinite(s.hv / s.h)))) {
        ++audit_.nan_inf_events;
        throw std::domain_error("SWE: non-finite water state");
    }
    if (s.h < 0.0) {
        ++audit_.negative_depth_events;
        throw std::domain_error("SWE: negative depth, update rejected");
    }
    if (s.h == 0.0 && (s.hu != 0.0 || s.hv != 0.0))
        throw std::domain_error("SWE: dry cell has momentum");
}

void Solver::distribute(const std::vector<Source> &sources) {
    const double area = grid_.cell_m * grid_.cell_m;
    for (const auto &src : sources) {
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
            auto &change = changes_[c.row * grid_.columns + c.column];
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

double Solver::step(double max_dt_s, const std::vector<Source> &sources) {
    require(max_dt_s > 0.0 && std::isfinite(max_dt_s), "SWE: invalid time interval");
    std::fill(changes_.begin(), changes_.end(), Change{});
    distribute(sources);
    const double dx = grid_.cell_m, g = grid_.gravity_m_s2;
    const int width = grid_.columns, count = int(cells_.size());
    double speed_x = 0.0, speed_z = 0.0, escaped = 0.0;

    // -1 表示计算域外。岛缘或贯穿空洞视为真空侧，不向域内回灌。
    auto face = [&](int a, int b, bool along_x, Boundary outside) {
        const bool left = a >= 0 && bed_[a].holds_water();
        const bool right = b >= 0 && bed_[b].holds_water();
        if (!left && !right) return;
        double &speed = along_x ? speed_x : speed_z;
        const auto wall = [&](int k, double sign) {
            const auto &s = cells_[k];
            if (s.h == 0.0) return;
            // 反射虚格的 HLL 通量。法向动量翻转，质量和切向通量严格为零。
            const double u = sign * (along_x ? s.hu : s.hv) / s.h;
            const double wave = std::abs(u) + std::sqrt(g * s.h);
            speed = std::max(speed, wave);
            auto &momentum = along_x ? changes_[k].hu : changes_[k].hv;
            momentum -= sign * s.h * u * (u + wave);
        };
        const bool blocked = (a >= 0 && (along_x ? bed_[a].blocked.east : bed_[a].blocked.south)) ||
                             (b >= 0 && (along_x ? bed_[b].blocked.west : bed_[b].blocked.north));
        if (blocked || ((a < 0 || b < 0) && outside == Boundary::wall)) {
            if (left) wall(a, 1.0);
            if (right) wall(b, -1.0);
            return;
        }
        const double dz = left && right ? bed_[b].bed_y - bed_[a].bed_y : 0.0;
        const Side l = left ? reconstruct(cells_[a], std::max(0.0, dz), along_x, g) : Side{};
        const Side r = right ? reconstruct(cells_[b], std::max(0.0, -dz), along_x, g) : Side{};
        if (l.h == 0.0 && r.h == 0.0) {
            // 干岸高于邻水柱时只反射，不把未越槛的水或动量送过山脊。
            if (left) wall(a, 1.0);
            if (right) wall(b, -1.0);
            return;
        }
        const Flux f = hll(l, r, g);
        speed = std::max(speed, f.speed);
        const auto add = [&](int k, double sign, double normal) {
            auto &d = changes_[k];
            const double into = sign * f.water;
            if (into > 0.0) d.in += into;
            else d.out -= into;
            d.hu += sign * (along_x ? normal : f.tangent);
            d.hv += sign * (along_x ? f.tangent : normal);
        };
        if (left) add(a, -1.0, f.normal_left);
        else escaped -= f.water;
        if (right) add(b, 1.0, f.normal_right);
        else escaped += f.water;
    };
    for (int k = 0; k < count; ++k) {
        if (k % width == 0) face(-1, k, true, grid_.west);
        if (k < width) face(-1, k, false, grid_.north);
        face(k, k % width == width - 1 ? -1 : k + 1, true, grid_.east);
        face(k, k >= count - width ? -1 : k + width, false, grid_.south);
    }

    // 二维 CFL 加逐格排空时限。给四面合计外排留一成舍入余量，绝不预支同一步入流。
    double dt = max_dt_s;
    for (int k = 0; k < count; ++k) {
        const auto &d = changes_[k];
        if (d.out > 0.0) dt = std::min(dt, 0.9 * dx * (cells_[k].h / d.out));
        if (d.supply.h > 0.0) {
            // 包括干床首次注水。取本段末最大可能的源水柱估计波速上界。
            const double wave = 2.0 * std::sqrt(g * (cells_[k].h + max_dt_s * d.supply.h));
            speed_x = std::max(speed_x, std::abs(d.supply.hu / d.supply.h) + wave);
            speed_z = std::max(speed_z, std::abs(d.supply.hv / d.supply.h) + wave);
        }
    }
    if (speed_x + speed_z > 0.0) dt = std::min(dt, grid_.cfl * dx / (speed_x + speed_z));
    if (!(dt > 0.0) || !std::isfinite(speed_x + speed_z) || !std::isfinite(escaped)) {
        ++audit_.nan_inf_events;
        throw std::domain_error("SWE: invalid wave speed or flux");
    }

    const double ratio = dt / dx, area = dx * dx;
    double injected = 0.0, pumped = 0.0;
    for (int k = 0; k < count; ++k) {
        const auto &d = changes_[k];
        State s = cells_[k];
        s.h = (s.h - ratio * d.out) + ratio * d.in;
        s.hu += ratio * d.hu;
        s.hv += ratio * d.hv;
        check_state(s);
        s.h += dt * d.supply.h;
        s.hu += dt * d.supply.hu;
        s.hv += dt * d.supply.hv;
        injected += dt * d.supply.h * area;
        if (d.pump > 0.0 && s.h > 0.0) {
            const double take = std::min(s.h, dt * d.pump);
            pumped += take * area;
            const double keep = (s.h - take) / s.h;
            s.hu *= keep;
            s.hv *= keep;
            s.h -= take;
        }
        check_state(s);
        next_[k] = s;
    }

    // 全部候选格与水账通过后一起提交。失败保留原场及累计收支，异常计数保留。
    Audit next = audit_;
    next.injected_m3 += injected;
    next.pumped_m3 += pumped;
    next.boundary_out_m3 += escaped * dx * dt;
    next.current_m3 = volume(next_, area);
    next.elapsed_s += dt;
    ++next.steps;
    if (!std::isfinite(next.residual_m3()) || !std::isfinite(next.elapsed_s)) {
        ++audit_.nan_inf_events;
        throw std::domain_error("SWE: non-finite water budget");
    }
    cells_.swap(next_);
    audit_ = next;
    return dt;
}

} // namespace swe
