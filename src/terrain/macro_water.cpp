#include "macro_water.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace swe {
namespace {

constexpr int N = HydraulicTable::ratio;
constexpr double dx = HydraulicTable::fine_m;

struct Snapshot : DynamicBedSampler {
    const HydraulicTable &table;
    explicit Snapshot(const HydraulicTable &source) : table(source) {}
    uint64_t terrain_version() const override { return table.terrain_version(); }
    DynamicBedSample sample(double x, double z) const override { return table.sites()[table.site_at(x,z)].bed; }
};

double face_stage(const HydraulicLink &link, const std::vector<double> &heads) {
    if (link.a < 0) return heads[link.b];
    if (link.b < 0) return heads[link.a];
    return std::max(heads[link.a], heads[link.b]);
}

Grid window_grid(const HydraulicTable &table, MacroRect r) {
    const auto &world = table.grid();
    Grid g{r.columns*N, r.rows*N, dx, world.west_m + r.column*world.cell_m, world.north_m + r.row*world.cell_m};
    g.gravity_m_s2 = world.gravity_m_s2;
    g.cfl = world.cfl;
    if (r.column == 0) g.west = world.west;
    if (r.row == 0) g.north = world.north;
    if (r.column + r.columns == world.columns) g.east = world.east;
    if (r.row + r.rows == world.rows) g.south = world.south;
    return g;
}

double sum_volume(const std::vector<double> &volumes) {
    double total = 0.0, correction = 0.0;
    for (double v : volumes) {
        const double term = v - correction;
        const double next = total + term;
        correction = (next - total) - term;
        total = next;
    }
    return total;
}

} // namespace

struct MacroWater::Patch {
    struct InteriorFace {
        int link, site;
    };
    struct Contact {
        ExchangePort *port; // boundary 一次分配，随 Patch 同生共死
        size_t face, first_band, end_band;
        int outer_zone, fine_site;
        double open_area = 0.0;
    };
    MacroRect rect;
    Solver solver;
    ExchangeBoundary boundary;
    std::vector<Reflux> registers;
    std::vector<Contact> contacts;
    std::vector<InteriorFace> interior;
    // 仅保存子步真正会提交的两组数组。床面、断面和中间量不参与回滚。
    std::vector<State> saved_cells;
    std::vector<Solver::Discharge> saved_faces;
    int stride;

    bool contains(int x, int z) const {
        return x >= rect.column && x < rect.column + rect.columns && z >= rect.row && z < rect.row + rect.rows;
    }
    int local(int site) const {
        return (site / stride - rect.row*N) * solver.grid().columns + site % stride - rect.column*N;
    }
    int global(int local_site) const {
        return (rect.row*N + local_site / solver.grid().columns) * stride +
                rect.column*N + local_site % solver.grid().columns;
    }

    Patch(const HydraulicTable &t, MacroRect r, const Solver::Initial &initial)
            : rect(r), solver(window_grid(t,r), Snapshot(t), initial), stride(t.width()) {
        const int cols = solver.grid().columns, rows = solver.grid().rows;
        boundary.west.resize(rows);
        boundary.east.resize(rows);
        boundary.north.resize(cols);
        boundary.south.resize(cols);
        auto owns = [&](int zone) {
            if (zone < 0) return false;
            const int c = t.zones()[zone].cell;
            return contains(c % t.grid().columns, c / t.grid().columns);
        };
        for (int i = 0; i < int(t.links().size()); ++i) {
            const auto &link = t.links()[i];
            const bool left = owns(link.a), right = owns(link.b);
            if (!left && !right) continue;
            if (left && right) {
                // 多个槽肩条带共用一个 2 m 面，已经在精细通量内合并。
                int previous = -1;
                for (const auto &band : link.profile.bands()) if (band.a != previous) {
                    interior.push_back({i,local(band.a)});
                    previous = band.a;
                }
                continue;
            }
            const int outer = left ? link.b : link.a;
            if (outer >= 0) registers.push_back({i, right});
            const auto &bands = link.profile.bands();
            for (size_t k = 0, end; k < bands.size(); k = end) {
                const auto &band = bands[k];
                end = k + 1;
                while (end < bands.size() && bands[end].a == band.a && bands[end].b == band.b) ++end;
                const int remote = left ? band.b : band.a;
                // 域外由窗口的原始边界处理，窗口内的贯穿洞由精细求解器直接外排。
                if (remote < 0 || contains(remote % stride / N, remote / stride / N)) continue;
                const int inside = local(left ? band.a : band.b);
                auto &port = link.along_x ? (left ? boundary.east : boundary.west).at(inside / cols)
                                          : (left ? boundary.south : boundary.north).at(inside % cols);
                const auto &site = t.sites()[remote];
                port.active = true;
                port.bed = site.bed;
                port.section = site.section;
                if (outer >= 0) contacts.push_back({&port, registers.size()-1, k, end, outer, inside});
            }
        }
    }
};

struct MacroWater::Step {
    double dt;
    std::vector<double> storage, discharge, supply, pump;
    std::vector<Source> fine_sources;
    std::vector<double> heads, stiffness, demand, scale, available, wet_area, substep;
    std::vector<FaceProperty> properties;
    std::vector<Reflux> registers;
    Audit audit;
    uint64_t substeps = 0;

    void reset(double limit, const MacroWater &m) {
        dt = limit;
        audit = m.audit_;
        substeps = 0;
        storage = m.volumes_;
        discharge.assign(m.flows_.size(),0.0);
        supply.assign(storage.size(),0.0);
        pump.assign(storage.size(),0.0);
        heads.resize(storage.size());
        stiffness.assign(storage.size(),0.0);
        demand.assign(storage.size(),0.0);
        scale.assign(storage.size(),1.0);
        properties.assign(discharge.size(),{});
    }
};

MacroWater::MacroWater(HydraulicTable table, std::optional<double> level)
        : table_(std::move(table)), flows_(table_.links().size()) {
    for (const auto &zone : table_.zones()) volumes_.push_back(level ? zone.storage.volume(*level) : 0.0);
    audit_.current_m3 = audit_.initial_m3 = sum_volume(volumes_);
    if (!std::isfinite(audit_.initial_m3)) throw std::invalid_argument("SWE: invalid macro initial volume");
}

MacroWater::~MacroWater() = default;

bool MacroWater::owned_by_fine(int cell) const {
    return patch_ && patch_->contains(cell % table_.grid().columns, cell / table_.grid().columns);
}

const Solver *MacroWater::fine() const { return patch_ ? &patch_->solver : nullptr; }

const std::vector<Reflux> &MacroWater::interfaces() const {
    static const std::vector<Reflux> empty;
    return patch_ ? patch_->registers : empty;
}

void MacroWater::verify(const std::vector<double> &volumes, const Solver *fine, Audit &next) {
    for (double v : volumes) {
        if (v < 0.0) {
            ++audit_.negative_depth_events;
            throw std::domain_error("SWE: negative macro storage");
        }
    }
    next.current_m3 = sum_volume(volumes) + (fine ? fine->audit().current_m3 : 0.0);
    if (!std::isfinite(next.residual_m3()) || !std::isfinite(next.elapsed_s)) {
        ++audit_.nan_inf_events;
        throw std::domain_error("SWE: non-finite coupled state");
    }
}

void MacroWater::activate(MacroRect rect) {
    const auto &g = table_.grid();
    if (patch_ || rect.column < 0 || rect.row < 0 || rect.columns <= 0 || rect.rows <= 0 ||
            rect.column > g.columns - rect.columns || rect.row > g.rows - rect.rows)
        throw std::invalid_argument("SWE: invalid fine window");
    // 有内脊的宏观格必须逐连通区反解，不能用一个平均水位灌入隔壁干洼地。
    std::vector<double> heads(volumes_.size());
    for (size_t k = 0; k < heads.size(); ++k) heads[k] = table_.zones()[k].storage.stage(volumes_[k]);
    // 面流量是宏观层唯一的速度信息。用湿断面面积加权的同向速度初始化，
    // 防止激活时把已有过流河段突然改成静水。干区和无通路方向没有动量。
    struct Velocity {
        double q = 0.0, area = 0.0;
        double value() const { return area > 0.0 ? q / area : 0.0; }
    };
    std::vector<std::array<Velocity,2>> velocity(volumes_.size());
    for (size_t i = 0; i < flows_.size(); ++i) {
        const auto &e = table_.links()[i];
        const double area = e.profile.at(face_stage(e, heads)).area_m2;
        for (int z : {e.a,e.b}) if (z >= 0 && heads[z] > e.profile.sill()) {
            auto &v = velocity[z][e.along_x ? 0 : 1];
            v.q += flows_[i];
            v.area += area;
        }
    }
    const auto initial = [&](double x, double z, const DynamicBedSample &b) {
        const int zone = table_.sites()[table_.site_at(x,z)].zone;
        const double h = std::max(0.0, heads[zone] - b.bed_y);
        return State{h, h*velocity[zone][0].value(), h*velocity[zone][1].value()};
    };
    auto candidate = std::make_unique<Patch>(table_, rect, initial);
    auto remaining = volumes_;
    for (size_t k = 0; k < volumes_.size(); ++k) {
        const int cell = table_.zones()[k].cell;
        if (candidate->contains(cell % g.columns, cell / g.columns)) remaining[k] = 0.0;
    }
    Audit next = audit_;
    verify(remaining, &candidate->solver, next);
    if (std::abs(next.current_m3 - audit_.current_m3) > 1.e-10 * std::max(1.0, audit_.current_m3))
        throw std::domain_error("SWE: non-conservative activation");
    volumes_.swap(remaining);
    patch_ = std::move(candidate);
    audit_ = next;
}

void MacroWater::sleep() {
    if (!patch_) throw std::logic_error("SWE: no active fine window");
    const auto &s = patch_->solver;
    auto restored = volumes_;
    std::vector<double> correction(restored.size());
    for (int k = 0; k < int(s.cells().size()); ++k) {
        const int zone = table_.sites()[patch_->global(k)].zone;
        if (zone < 0) continue;
        const double term = dx*dx*s.sections()[k].stored_depth(s.cells()[k].h) - correction[zone];
        const double total = restored[zone] + term;
        correction[zone] = (total - restored[zone]) - term;
        restored[zone] = total;
    }
    Audit next = audit_;
    verify(restored, nullptr, next);
    if (std::abs(next.current_m3 - audit_.current_m3) > 1.e-10 * std::max(1.0, audit_.current_m3))
        throw std::domain_error("SWE: non-conservative sleep");
    volumes_.swap(restored);
    patch_.reset();
    audit_ = next;
}

void MacroWater::advance_macro(Step &step) {
    const auto &zones = table_.zones();
    const auto &links = table_.links();
    const auto &g = table_.grid();
    const size_t count = zones.size();
    auto &heads = step.heads, &stiffness = step.stiffness, &demand = step.demand, &scale = step.scale;
    auto &properties = step.properties;
    for (size_t i = 0; i < count; ++i) heads[i] = zones[i].storage.stage(volumes_[i]);
    auto covered = [&](int zone) { return zone >= 0 && owned_by_fine(zones[zone].cell); };

    // 体积与面流量的局部惯性方程。各面的 g A/L 之和除以当前水面面积
    // 给出水位扰动的频率平方，窄槽或格内小分区按真实水面面积限制步长。
    for (size_t i = 0; i < links.size(); ++i) {
        const auto &e = links[i];
        if (covered(e.a) || covered(e.b)) continue;
        const auto p = properties[i] = e.profile.at(face_stage(e, heads));
        if (p.area_m2 == 0.0) continue;
        for (int zone : {e.a,e.b}) if (zone >= 0) {
            stiffness[zone] += g.gravity_m_s2 * p.area_m2 / e.distance_m;
        }
    }
    for (size_t i = 0; i < count; ++i) if (stiffness[i] > 0.0)
        step.dt = std::min(step.dt, g.cfl * std::sqrt(zones[i].storage.surface(heads[i]) / stiffness[i]));

    for (size_t i = 0; i < links.size(); ++i) {
        const auto &p = properties[i];
        if (p.area_m2 == 0.0) continue;
        const auto &e = links[i];
        const double sill = e.profile.sill();
        double q;
        if (e.a < 0 || e.b < 0) {
            // 以实际水力深 A/T 的临界流速自由出岛。
            const double out = p.area_m2 * std::sqrt(g.gravity_m_s2 * p.area_m2 / p.width_m);
            q = e.a < 0 ? -out : out;
        } else {
            const double slope = (std::max(sill, heads[e.a]) - std::max(sill, heads[e.b])) / e.distance_m;
            const double trial = flows_[i] + step.dt * g.gravity_m_s2 * p.area_m2 * slope;
            State velocity{1.0, trial / p.area_m2, 0.0};
            apply_manning(velocity, p.radius_m, p.manning_n, g.gravity_m_s2, step.dt);
            q = p.area_m2 * velocity.hu;
        }
        if (!std::isfinite(q)) {
            ++audit_.nan_inf_events;
            throw std::domain_error("SWE: non-finite macro flux");
        }
        const int donor = q > 0.0 ? e.a : e.b;
        if (donor < 0 || heads[donor] <= sill) continue;
        const double mobile = volumes_[donor] - zones[donor].storage.volume(sill);
        if (mobile <= 0.0) continue;
        const double amount = std::min(std::abs(q) * step.dt, mobile);
        step.discharge[i] = std::copysign(amount, q); // 暂存候选体积，限制后才发布流量
        demand[donor] += amount;
    }
    for (size_t i = 0; i < count; ++i) {
        if (demand[i] > 0.0) scale[i] = std::min(1.0, 0.9 * volumes_[i] / demand[i]);
    }
    for (size_t i = 0; i < links.size(); ++i) {
        const auto &e = links[i];
        if (step.discharge[i] == 0.0) continue;
        const double amount = step.discharge[i] * scale[step.discharge[i] > 0.0 ? e.a : e.b];
        if (e.a >= 0) step.storage[e.a] -= amount;
        else step.audit.boundary_out_m3 -= amount;
        if (e.b >= 0) step.storage[e.b] += amount;
        else step.audit.boundary_out_m3 += amount;
        step.discharge[i] = amount / step.dt;
    }
    for (size_t i = 0; i < count; ++i) {
        if (owned_by_fine(zones[i].cell)) continue;
        const double in = step.dt * step.supply[i];
        step.storage[i] += in;
        const double pump = std::min(step.storage[i], step.dt * step.pump[i]);
        step.storage[i] -= pump;
        step.audit.injected_m3 += in;
        step.audit.pumped_m3 += pump;
    }
}

// 相邻宏观区只提供水位与可用库存。精细侧的速度零梯度外推，
// 由同一个 HLL 问题决定流向，包括外水位上升后的反向通量。
void MacroWater::subcycle(Step &step, Solver &fine, std::vector<Reflux> &registers, JobPool *pool) {
    const auto &zones = table_.zones();
    const auto &links = table_.links();
    const auto before = fine.audit();
    auto &available = step.available, &stages = step.heads, &wet_area = step.wet_area, &substep = step.substep;
    available = step.storage;
    wet_area.resize(zones.size());
    substep.resize(registers.size());
    for (auto &r : registers) r.step_m3 = 0.0;
    double remaining = step.dt;
    while (remaining > 0.0) {
        std::fill(wet_area.begin(), wet_area.end(), 0.0);
        for (const auto &r : registers) {
            const auto &link = links[r.link];
            const int z = r.fine_on_positive_side ? link.a : link.b;
            stages[z] = zones[z].storage.stage(available[z]);
        }
        for (auto &contact : patch_->contacts) {
            const int z = contact.outer_zone;
            const auto &link = links[registers[contact.face].link];
            auto &ghost = *contact.port;
            const double h = std::max(0.0, stages[z] - ghost.bed.bed_y);
            const State &inside = fine.cells()[contact.fine_site];
            ghost.state = inside.h > 0.0 ? State{h, h*(inside.hu/inside.h), h*(inside.hv/inside.h)} : State{h};
            contact.open_area = 0.0;
            for (size_t i = contact.first_band; i < contact.end_band; ++i) {
                const auto &b = link.profile.bands()[i];
                contact.open_area += b.width_m * std::max(0.0, stages[z] - b.sill_m);
            }
            wet_area[z] += contact.open_area;
        }
        for (const auto &contact : patch_->contacts) {
            const int z = contact.outer_zone;
            const auto &link = links[registers[contact.face].link];
            const double mobile = available[z] - zones[z].storage.volume(link.profile.sill());
            contact.port->max_in_m3s = contact.open_area > 0.0 && mobile > 0.0 ?
                    (0.9 * mobile / remaining) * (contact.open_area / wet_area[z]) : 0.0;
        }
        const double dt = fine.step(remaining, step.fine_sources, &patch_->boundary, pool);
        ++step.substeps;
        for (const auto &part : patch_->interior) {
            const auto &q = fine.discharges()[part.site];
            step.discharge[part.link] += dt * (links[part.link].along_x ? q.east : q.south);
        }
        std::fill(substep.begin(), substep.end(), 0.0);
        for (const auto &contact : patch_->contacts) {
            const double amount = contact.port->volume_m3;
            available[contact.outer_zone] -= amount;
            auto &face = registers[contact.face];
            face.peak_fine_face_m3s = std::max(face.peak_fine_face_m3s,std::abs(amount)/dt);
            substep[contact.face] += face.fine_on_positive_side ? amount : -amount;
        }
        for (size_t i = 0; i < registers.size(); ++i) {
            auto &r = registers[i];
            const double v = substep[i];
            r.step_m3 += v;
            if (v >= 0.0) r.positive_m3 += v;
            else r.negative_m3 -= v;
            r.peak_abs_m3s = std::max(r.peak_abs_m3s, std::abs(v) / dt);
        }
        if (remaining - dt == remaining) throw std::domain_error("SWE: no fine time progress");
        remaining -= dt;
    }
    // available 只是子步中的可用量预测。唯一一次正式写回消耗已接受的面通量积分。
    for (const auto &r : registers) {
        const auto &e = links[r.link];
        if (r.fine_on_positive_side) step.storage[e.a] -= r.step_m3;
        else step.storage[e.b] += r.step_m3;
        step.discharge[r.link] = r.step_m3 / step.dt;
    }
    // 窗口内部的宏观面也按相同时间窗发布平均流量，供休眠后接续惯性。
    for (size_t i = 0; i < links.size(); ++i) {
        const auto &e = links[i];
        if (e.a < 0 || e.b < 0 || !owned_by_fine(zones[e.a].cell) || !owned_by_fine(zones[e.b].cell)) continue;
        step.discharge[i] /= step.dt;
    }
    const auto &after = fine.audit();
    step.audit.injected_m3 += after.injected_m3 - before.injected_m3;
    step.audit.pumped_m3 += after.pumped_m3 - before.pumped_m3;
    step.audit.boundary_out_m3 += after.boundary_out_m3 - before.boundary_out_m3;
}

double MacroWater::step(double max_dt, const std::vector<WaterPoint> &sources, JobPool *pool) {
    if (!(max_dt > 0.0 && std::isfinite(max_dt))) throw std::invalid_argument("SWE: invalid macro time");
    if (!workspace_) workspace_ = std::make_unique<Step>();
    auto &candidate = *workspace_;
    candidate.reset(max_dt,*this);
    size_t used = 0;
    for (const auto &p : sources) {
        const int site = table_.site_at(p.x, p.z);
        const int zone = table_.sites()[site].zone;
        if (zone < 0 || !std::isfinite(p.flow_m3s)) throw std::invalid_argument("SWE: invalid water point");
        if (owned_by_fine(table_.zones()[zone].cell)) {
            const int k = patch_->local(site), width = patch_->solver.grid().columns;
            if (used == candidate.fine_sources.size()) candidate.fine_sources.emplace_back();
            auto &src = candidate.fine_sources[used++];
            src.flow_m3s = p.flow_m3s;
            src.cells.assign(1, {k % width, k / width});
        } else if (p.flow_m3s > 0.0) candidate.supply[zone] += p.flow_m3s;
        else candidate.pump[zone] -= p.flow_m3s;
    }
    candidate.fine_sources.resize(used);
    advance_macro(candidate);
    candidate.audit.elapsed_s += candidate.dt;
    ++candidate.audit.steps;
    if (!(candidate.audit.elapsed_s > audit_.elapsed_s)) throw std::domain_error("SWE: no macro time progress");
    if (patch_) {
        // 整个耦合步一次提交，包括所有子步。中途失败不留下半步库存或重复回写。
        auto &trial = patch_->solver;
        const Audit before = trial.audit_;
        patch_->saved_cells = trial.cells_;
        patch_->saved_faces = trial.discharges_;
        candidate.registers = patch_->registers;
        try {
            subcycle(candidate, trial, candidate.registers, pool);
            verify(candidate.storage, &trial, candidate.audit);
        } catch (...) {
            audit_.negative_depth_events += trial.audit_.negative_depth_events - before.negative_depth_events;
            audit_.nan_inf_events += trial.audit_.nan_inf_events - before.nan_inf_events;
            trial.cells_.swap(patch_->saved_cells);
            trial.discharges_.swap(patch_->saved_faces);
            trial.audit_ = before;
            throw;
        }
        patch_->registers.swap(candidate.registers);
    } else verify(candidate.storage, nullptr, candidate.audit);
    volumes_.swap(candidate.storage);
    flows_.swap(candidate.discharge);
    audit_ = candidate.audit;
    fine_substeps_ += candidate.substeps;
    return candidate.dt;
}

} // namespace swe
