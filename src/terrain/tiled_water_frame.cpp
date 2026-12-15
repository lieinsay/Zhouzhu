#include "tiled_macro_state.h"

namespace swe {
using namespace tiled;

// 发布帧只共享不可变的几何及采样器。保存同一接受步的动量、库存、通量和水账，
// 包括仍在前沿的唤醒进度。宿主停钟或换站驳回在途进度时，粗细两侧一起恢复。
struct MacroFrame::State {
    struct Stored {
        double volume, stage, vx, vz, signal, distance;
        bool fine, awake, opened;
    };
    struct Page {
        std::shared_ptr<const MacroTile> tile;
        std::vector<Stored> zones;
    };
    std::shared_ptr<const DynamicBedSampler> bed;
    std::map<TileKey,Page> pages;
    std::vector<TileKey> order;
    std::vector<double> discharge;
    std::vector<RimOutlet> outlets;
    std::vector<TileInterface> interfaces;
    std::shared_ptr<const WaterWorks> works;
    MacroBudget audit;
    Totals correction;
    Grid grid;
    Audit fine;
    double hydro = 0.0, artificial = 0.0, roundoff = 0.0;
    std::vector<swe::State> cells;
    std::vector<Solver::Discharge> fine_discharge;
};

std::optional<MacroReading> MacroFrame::read(double x,double z) const {
    if (!state || !std::isfinite(x) || !std::isfinite(z)) return {};
    const auto key = TileKey::at(x,z);
    auto it = state->pages.find(key);
    if (it == state->pages.end()) return {};
    const auto &page = it->second;
    const int i = page.tile->zone_at(x,z);
    if (i < 0 || page.zones[i].fine || page.tile->terrain_version() != state->bed->terrain_version()) return {};
    const auto &q = page.zones[i];
    const auto bed = state->bed->sample_cell(dx*std::floor(x/dx)+dx/2,dx*std::floor(z/dx)+dx/2,dx);
    const double h = std::max(0.0,q.stage-bed.bed_y);
    return MacroReading{key,i,page.tile->zones()[i].cell,bed.bed_y,q.stage,h,
                        h > 0.0 ? q.vx : 0.0,h > 0.0 ? q.vz : 0.0};
}

MacroFrame TiledMacroWater::snapshot() const {
    const auto &d = *domain_;
    auto s = std::make_shared<MacroFrame::State>();
    s->bed = d.cache.terrain().bed;
    s->order = d.order;
    s->audit = d.audit;
    s->correction = d.correction;
    s->outlets = d.outlets;
    s->interfaces = d.interfaces;
    for (const auto &[key,b] : d.blocks) {
        auto &page = s->pages[key];
        page.tile = d.cache.share(key);
        page.zones.reserve(b.zones.size());
        for (const auto &z : b.zones)
            page.zones.push_back({z.volume,z.level.stage_m,z.velocity.vx(),z.velocity.vz(),
                                  z.signal_m,z.distance_m,z.fine,z.awake,z.opened});
    }
    s->discharge.reserve(d.faces.size());
    for (const auto &f : d.faces) s->discharge.push_back(f.q);
    if (const auto &p = d.patch) {
        s->grid = p->grid;
        s->works = p->works;
        s->fine = p->solver->audit_;
        s->cells = p->solver->cells_;
        s->fine_discharge = p->solver->discharges_;
        s->hydro = p->hydro;
        s->artificial = p->artificial;
        s->roundoff = p->roundoff;
    }
    return {std::move(s)};
}

void TiledMacroWater::restore(const MacroFrame &frame) {
    auto &d = *domain_;
    if (!frame.state || frame.state->bed != d.cache.terrain().bed)
        throw std::invalid_argument("SWE: foreign coupled frame");
    const auto &s = *frame.state;
    if (d.order != s.order) {
        // 在途推进可能刚接管新地块。清掉未验收的连接，按原顺序复用不可变的缓存表。
        d.patch.reset();
        d.faces.clear();
        d.blocks.clear();
        d.seams.clear();
        d.active.clear();
        d.watched.clear();
        d.wet_faces.clear();
        d.order.clear();
        d.outlets.clear();
        d.interfaces.clear();
        d.audit = {};
        d.correction = {};
        for (auto k : s.order) d.load(k);
    }
    d.active.clear();
    d.watched.clear();
    for (auto &f : d.faces) f.listed = false;
    for (auto key : s.order) {
        auto &b = d.blocks.at(key);
        const auto &page = s.pages.at(key);
        b.owned_by_fine.reset();
        for (size_t i = 0; i < b.zones.size(); ++i) {
            auto &z = b.zones[i];
            const auto &saved = page.zones[i];
            z.volume = saved.volume;
            z.level = z.bed->storage.level(saved.volume);
            z.velocity = {saved.vx,saved.vz,1.0,1.0};
            z.signal_m = saved.signal;
            z.distance_m = saved.distance;
            z.awake = saved.awake;
            z.fine = z.opened = z.listed = false;
            z.next = z.stiffness = z.demand = z.supply = z.pump = 0.0;
            if (saved.opened) d.open(z);
            else if (z.volume > 0.0 || z.bed->effective_m2 > 0.0 || z.bed->lake_m2 > 0.0) d.include(z);
        }
    }
    for (size_t i = 0; i < d.faces.size(); ++i) d.faces[i].q = s.discharge.at(i);
    d.outlets = s.outlets;
    d.audit = s.audit;
    d.correction = s.correction;
    d.interfaces.clear();
    if (s.cells.empty()) {
        d.patch.reset();
        return;
    }
    if (!d.patch || d.patch->grid.west_m != s.grid.west_m || d.patch->grid.north_m != s.grid.north_m) {
        d.patch = std::make_unique<TiledPatch>();
        auto &p = *d.patch;
        p.grid = s.grid;
        p.sites.resize(n*n);
        p.solver = std::make_unique<Solver>(p.grid,*s.bed);
        for (const auto &b : p.solver->bed()) {
            p.natural_y.push_back(b.bed_y);
            p.land.push_back(b.holds_water());
        }
        p.map_supply(d.cache.terrain());
    }
    auto &p = *d.patch;
    d.bind();
    d.interfaces = s.interfaces;
    p.solver->cells_ = s.cells;
    p.solver->discharges_ = s.fine_discharge;
    p.solver->audit_ = s.fine;
    p.hydro = s.hydro;
    p.artificial = s.artificial;
    p.roundoff = s.roundoff;
    if (s.works) install(*s.works);
}

} // namespace swe
