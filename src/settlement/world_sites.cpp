#include "world_sites.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <sstream>
#include <unordered_map>

namespace {

constexpr double LEGACY_PAD_BUCKET_M = 256.0;
constexpr double LEGACY_PAD_REACH_M = 30.0;
constexpr double LEGACY_YARD_REACH_M = 200.0;

int64_t legacy_pad_key(int p_i, int p_j) {
    return (int64_t(p_i) << 32) ^ int64_t(uint32_t(p_j));
}

// 旧码头与船坞对地形的压平/挖坑封装在旧聚落模块内部，通过纯几何 TerrainSurfaceOverlay 注入，
// 使自然地形模块不再依赖任何码头或船坞类型，同时保持既有旧聚落单测与体检工具兼容。
class LegacyWorksOverlay final : public TerrainSurfaceOverlay {
    std::vector<DockPlan> pads_;
    std::unordered_map<int64_t, std::vector<int>> pad_buckets_;
    std::vector<YardPlan> yards_;
    YardRules yard_rules_;

public:
    LegacyWorksOverlay(const std::vector<DockPlan> &p_docks, const std::vector<YardPlan> &p_yards, const YardRules &p_rules) :
            yard_rules_(p_rules) {
        for (const DockPlan &pad : p_docks) {
            if (!pad.ok) {
                continue;
            }
            const int index = int(pads_.size());
            pads_.push_back(pad);
            const double reach = pad.apron_m + LEGACY_PAD_REACH_M;
            const int i0 = int(std::floor((pad.z - reach) / LEGACY_PAD_BUCKET_M));
            const int i1 = int(std::floor((pad.z + reach) / LEGACY_PAD_BUCKET_M));
            const int j0 = int(std::floor((pad.x - reach) / LEGACY_PAD_BUCKET_M));
            const int j1 = int(std::floor((pad.x + reach) / LEGACY_PAD_BUCKET_M));
            for (int i = i0; i <= i1; ++i) {
                for (int j = j0; j <= j1; ++j) {
                    pad_buckets_[legacy_pad_key(i, j)].push_back(index);
                }
            }
        }
        for (const YardPlan &yard : p_yards) {
            if (yard.present) {
                yards_.push_back(yard);
            }
        }
    }

    bool active_near(double p_x, double p_z, double p_margin) const noexcept override {
        if (!pad_buckets_.empty()) {
            const int i = int(std::floor(p_z / LEGACY_PAD_BUCKET_M));
            const int j = int(std::floor(p_x / LEGACY_PAD_BUCKET_M));
            if (p_margin <= 0.0) {
                if (pad_buckets_.count(legacy_pad_key(i, j))) {
                    return true;
                }
            } else {
                const int i0 = int(std::floor((p_z - p_margin) / LEGACY_PAD_BUCKET_M));
                const int i1 = int(std::floor((p_z + p_margin) / LEGACY_PAD_BUCKET_M));
                const int j0 = int(std::floor((p_x - p_margin) / LEGACY_PAD_BUCKET_M));
                const int j1 = int(std::floor((p_x + p_margin) / LEGACY_PAD_BUCKET_M));
                for (int ii = i0; ii <= i1; ++ii) {
                    for (int jj = j0; jj <= j1; ++jj) {
                        if (pad_buckets_.count(legacy_pad_key(ii, jj))) {
                            return true;
                        }
                    }
                }
            }
        }
        for (const YardPlan &yard : yards_) {
            const double reach = 0.5 * (yard.length + yard.width) + LEGACY_YARD_REACH_M + p_margin;
            if (std::abs(p_x - yard.x) <= reach && std::abs(p_z - yard.z) <= reach &&
                    yard.outside_distance(p_x, p_z) <= LEGACY_YARD_REACH_M + p_margin) {
                return true;
            }
        }
        return false;
    }

    double shape_height(double p_x, double p_z, double p_natural_top, float p_river_bank) const noexcept override {
        double top = p_natural_top;
        if (!pad_buckets_.empty()) {
            const auto found = pad_buckets_.find(
                    legacy_pad_key(int(std::floor(p_z / LEGACY_PAD_BUCKET_M)), int(std::floor(p_x / LEGACY_PAD_BUCKET_M))));
            if (found != pad_buckets_.end()) {
                for (int index : found->second) {
                    const DockPlan &pad = pads_[size_t(index)];
                    const double w = dock_pad_weight(pad, p_x, p_z) * (1.0 - double(p_river_bank));
                    if (w > 0.0) {
                        top += w * (pad.y - top);
                    }
                }
            }
        }
        for (const YardPlan &yard : yards_) {
            const double reach = 0.5 * (yard.length + yard.width) + LEGACY_YARD_REACH_M;
            if (std::abs(p_x - yard.x) <= reach && std::abs(p_z - yard.z) <= reach &&
                    yard.outside_distance(p_x, p_z) <= LEGACY_YARD_REACH_M) {
                top = yard_carve(yard, yard_rules_, p_x, p_z, top);
            }
        }
        return top;
    }

    bool excludes_water(double p_x, double p_z, double p_margin) const noexcept override {
        for (const YardPlan &yard : yards_) {
            if (yard.contains(p_x, p_z, p_margin)) {
                return true;
            }
        }
        return false;
    }

    bool excludes_water_box(double p_x0, double p_z0, double p_x1, double p_z1, double p_margin) const noexcept override {
        for (const YardPlan &yard : yards_) {
            const double half = 0.5 * (yard.length + yard.width) + p_margin;
            if (!(p_x1 < yard.x - half || p_x0 > yard.x + half || p_z1 < yard.z - half || p_z0 > yard.z + half)) {
                return true;
            }
        }
        return false;
    }

    uint8_t zone_mask(double p_x, double p_z, double p_margin) const noexcept override {
        uint8_t mask = 0;
        if (!pad_buckets_.empty()) {
            const auto found = pad_buckets_.find(
                    legacy_pad_key(int(std::floor(p_z / LEGACY_PAD_BUCKET_M)), int(std::floor(p_x / LEGACY_PAD_BUCKET_M))));
            if (found != pad_buckets_.end()) {
                for (int index : found->second) {
                    const DockPlan &pad = pads_[size_t(index)];
                    if (std::hypot(p_x - pad.x, p_z - pad.z) <= pad.apron_m + p_margin) {
                        mask |= ZONE_APRON;
                        break;
                    }
                }
            }
        }
        for (const YardPlan &yard : yards_) {
            if (yard.contains(p_x, p_z, p_margin)) {
                mask |= ZONE_BASIN;
                break;
            }
        }
        return mask;
    }

    bool clears_scatter(double p_x, double p_z, double p_margin) const noexcept override {
        return (zone_mask(p_x, p_z, p_margin) & ZONE_APRON) != 0;
    }
};

std::vector<std::string> split_tabs(const std::string &p_line) {
    std::vector<std::string> fields;
    size_t start = 0;
    while (true) {
        const size_t tab = p_line.find('\t', start);
        fields.push_back(p_line.substr(start, tab == std::string::npos ? std::string::npos : tab - start));
        if (tab == std::string::npos) {
            break;
        }
        start = tab + 1;
    }
    return fields;
}

bool to_number(const std::string &p_text, double &r_value) {
    char *end = nullptr;
    r_value = std::strtod(p_text.c_str(), &end);
    return end != p_text.c_str() && *end == '\0';
}

bool to_int(const std::string &p_text, int &r_value) {
    double v = 0.0;
    if (!to_number(p_text, v)) {
        return false;
    }
    r_value = int(v);
    return double(r_value) == v;
}

} // namespace

double settlement_guess_radius(const SiteSettlement &p_site) {
    return 11.0 * std::sqrt(double(std::max(1, p_site.households)));
}

const SiteDock *WorldSites::dock_by_id(int p_id) const {
    for (const SiteDock &d : docks) {
        if (d.id == p_id) {
            return &d;
        }
    }
    return nullptr;
}

const SiteSettlement *WorldSites::village_by_id(int p_id) const {
    for (const SiteSettlement &s : settlements) {
        if (!s.hamlet && s.id == p_id) {
            return &s;
        }
    }
    return nullptr;
}

std::vector<WorldIsland> WorldSites::terrain_islands() const {
    std::vector<WorldIsland> out;
    for (const SiteIsland &isl : islands) {
        WorldIsland w;
        w.id = isl.id;
        w.rim_m = isl.rim_m;
        w.cliff_m = isl.cliff_m;
        w.keel_m = isl.keel_m;
        w.max_shore_m = isl.max_shore_m;
        out.push_back(w);
    }
    return out;
}

bool parse_world_sites(const std::string &p_text, WorldSites &r_sites, std::string &r_error) {
    r_sites = WorldSites();
    std::istringstream in(p_text);
    std::string line;
    int number = 0;
    std::vector<SiteSettlement> hamlets;
    while (std::getline(in, line)) {
        number++;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const std::vector<std::string> f = split_tabs(line);
        const std::string where = "第 " + std::to_string(number) + " 行";
        bool ok = true;
        if (f[0] == "island" && f.size() >= 6) {
            SiteIsland isl;
            ok = to_int(f[1], isl.id) && to_number(f[2], isl.rim_m) && to_number(f[3], isl.cliff_m) && to_number(f[4], isl.keel_m) && to_number(f[5], isl.max_shore_m);
            r_sites.islands.push_back(isl);
        } else if (f[0] == "dock" && f.size() >= 6) {
            SiteDock d;
            int main = 0;
            ok = to_int(f[1], d.id) && to_int(f[2], d.island) && to_number(f[3], d.x) && to_number(f[4], d.z) && to_int(f[5], main);
            d.main = main != 0;
            r_sites.docks.push_back(d);
        } else if ((f[0] == "village" || f[0] == "hamlet") && f.size() >= 7) {
            SiteSettlement s;
            int seat = 0;
            ok = to_int(f[1], s.id) && to_int(f[2], s.island) && to_number(f[3], s.x) && to_number(f[4], s.z) && to_int(f[5], s.households) && to_int(f[6], seat);
            s.seat = seat != 0;
            s.hamlet = f[0] == "hamlet";
            s.name = f.size() >= 8 ? f[7] : std::string();
            (s.hamlet ? hamlets : r_sites.settlements).push_back(s);
        } else {
            r_error = where + "认不出：" + f[0];
            return false;
        }
        if (!ok) {
            r_error = where + "有字段不是数：" + line;
            return false;
        }
    }
    r_sites.settlements.insert(r_sites.settlements.end(), hamlets.begin(), hamlets.end());
    return true;
}

std::vector<DockPlan> plan_world_docks(const WorldTerrain &p_terrain, const WorldSites &p_sites, const DockRules &p_rules) {
    std::vector<DockPlan> plans;
    plans.reserve(p_sites.docks.size());
    for (const SiteDock &d : p_sites.docks) {
        plans.push_back(plan_world_dock(p_terrain, d.x, d.z, p_rules));
    }
    return plans;
}

WorldWorks lay_world_works(WorldTerrain &r_terrain, const WorldSites &p_sites) {
    WorldWorks works;
    works.docks = plan_world_docks(r_terrain, p_sites, world_dock_rules());
    r_terrain.set_surface_overlay(std::make_shared<const LegacyWorksOverlay>(works.docks, std::vector<YardPlan>{}, YardRules{}));
    const YardRules yard_rules = world_yard_rules();
    works.yards.resize(works.docks.size());
    for (size_t k = 0; k < works.docks.size(); k++) {
        if (p_sites.docks[k].main) {
            works.yards[k] = plan_world_yard(r_terrain, works.docks[k], yard_rules);
        }
    }
    if (works.docks.empty() && works.yards.empty()) {
        r_terrain.set_surface_overlay(nullptr);
    } else {
        r_terrain.set_surface_overlay(std::make_shared<const LegacyWorksOverlay>(works.docks, works.yards, yard_rules));
    }
    return works;
}

VillagePlan plan_world_village(const WorldTerrain &p_terrain, const SiteSettlement &p_site, uint64_t p_seed, const WorldVillageRules &p_rules) {
    const WorldGround map(p_terrain, p_site.x, p_site.z, p_rules.ground);
    const MapSiteGround ground(map, p_rules.site);
    VillageRequest request;
    request.households = p_site.households;
    request.seat = p_site.seat;
    request.berth = !p_site.hamlet; // 村都有船台，散户没有
    // 村与散户的 id 各自从 1 起：散户另起一条种子流
    request.seed = p_seed * 1000003ull + uint64_t(p_site.id) * 2ull + (p_site.hamlet ? 1ull : 0ull);
    return plan_village(ground, request, p_rules.site, p_rules.village);
}
