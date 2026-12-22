#include "hydraulic_table.h"
#include "swe_parallel.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <stdexcept>
#include <tuple>

namespace swe {
namespace {

bool blocked(const DynamicBedSample &a, const DynamicBedSample &b, bool x) {
    return x ? a.blocked.east || b.blocked.west : a.blocked.south || b.blocked.north;
}

template <class Visit>
void openings(const HydraulicSite &a, const HydraulicSite &b, bool x, Visit visit) {
    if (blocked(a.bed, b.bed, x)) return;
    const FaceStrips strips(a.section, b.section, x);
    for (int i = 0; i < strips.count; ++i) {
        const auto &s = strips.strips[i];
        const double left = a.bed.holds_water() ? a.bed.bed_y + s.left_m : -std::numeric_limits<double>::infinity();
        const double right = b.bed.holds_water() ? b.bed.bed_y + s.right_m : -std::numeric_limits<double>::infinity();
        visit(std::max(left, right), (s.hi - s.lo) * HydraulicTable::fine_m);
    }
}

} // namespace

void StorageCurve::add(double y, double area) {
    if (area > 0.0) levels_.push_back({y, area, 0.0});
}

void StorageCurve::add_profile(double y,double area,const DatumRange &d,double offset) {
    if (!(area>0.)) return;
    const double start=d.parameter(y,offset);
    add(start,area);
    if (offset==0. || start>=d.flat+d.span) return;
    // 槽底和岸肩各贡献一条折线，面积的变化可为负，但总右导数始终为正。
    const double change=area*offset/d.span;
    levels_.push_back({std::max(start,d.flat),-change,0.});
    levels_.push_back({d.flat+d.span,change,0.});
}

void StorageCurve::finish() {
    std::sort(levels_.begin(), levels_.end(), [](const Level &a, const Level &b) { return a.y < b.y; });
    size_t count = 0;
    for (auto level : levels_) {
        if (count) {
            auto &prev = levels_[count - 1];
            if (level.y == prev.y) {
                prev.area += level.area;
                continue;
            }
            level.volume = prev.volume + (level.y - prev.y) * prev.area;
            level.area += prev.area;
        }
        levels_[count++] = level;
    }
    levels_.resize(count);
}

double StorageCurve::floor() const {
    if (empty()) throw std::domain_error("SWE: no bed in this cell");
    return levels_.front().y;
}

double StorageCurve::volume(double h) const {
    if (!std::isfinite(h)) throw std::invalid_argument("SWE: invalid stage");
    const auto it = std::upper_bound(levels_.begin(), levels_.end(), h,
            [](double value, const Level &point) { return value < point.y; });
    if (it == levels_.begin()) return 0.0;
    const auto &p = *(it - 1);
    return p.volume + (h - p.y) * p.area;
}

double StorageCurve::surface(double h) const {
    if (!std::isfinite(h)) throw std::invalid_argument("SWE: invalid stage");
    const auto it = std::upper_bound(levels_.begin(), levels_.end(), h,
            [](double value, const Level &point) { return value < point.y; });
    return it == levels_.begin() ? 0.0 : (it - 1)->area;
}

double StorageCurve::stage(double v) const {
    if (empty() || v < 0.0 || !std::isfinite(v)) throw std::invalid_argument("SWE: invalid storage");
    const auto it = std::upper_bound(levels_.begin(), levels_.end(), v,
            [](double value, const Level &point) { return value < point.volume; });
    const auto &p = *(it - 1);
    return p.y + (v - p.volume) / p.area;
}

void FaceProfile::append(Band band,int stride,const HydraulicDrag &a,const HydraulicDrag &b) {
    if (!resistance_.empty() || a.active() || b.active()) {
        if (resistance_.empty()) resistance_.resize(bands_.size());
        resistance_.emplace_back(a,b);
    }
    stride_=stride;
    if (band.width_m!=2. || !widths_.empty()) {
        if (widths_.empty()) widths_.resize(bands_.size(),2.);
        widths_.push_back(band.width_m);
    }
    bands_.push_back({band.a,band.b,band.sill_m,band.n_squared});
    sill_ = std::min(sill_, band.sill_m);
}

void FaceProfile::connect(const HydraulicSite &l, const HydraulicSite &r, bool x, int a, int b, int stride) {
    const double nl = l.bed.manning_n, nr = r.bed.manning_n;
    const double n2 = l.zone < 0 ? nr*nr : r.zone < 0 ? nl*nl : 0.5*(nl*nl + nr*nr);
    const auto gl=l.bed.exposed_drag(),gr=r.bed.exposed_drag();
    openings(l,r,x,[&](double y, double w) {
        if (l.zone<0 && !l.bed.valid_land) y=std::max(y,r.bed.rim_crest);
        if (r.zone<0 && !r.bed.valid_land) y=std::max(y,l.bed.rim_crest);
        append({a,b,y,w,n2,0.0},stride,l.zone<0?gr:gl,r.zone<0?gl:gr);
    });
}

FaceProperty FaceProfile::at(double stage_m) const {
    if (!std::isfinite(stage_m)) throw std::invalid_argument("SWE: invalid face stage");
    FaceProperty result;
    if (stage_m <= sill_) return result;
    double perimeter = 0.0, n2_area = 0.0, conveyance=0.;
    for (size_t i=0;i<bands_.size();++i) {
        const auto b=band(i);
        const double h = stage_m - b.sill_m;
        perimeter += std::abs(std::max(0.0, h) - std::max(0.0, h - b.step_m));
        if (h <= 0.0) continue;
        result.width_m += b.width_m;
        perimeter += b.width_m;
        result.area_m2 += h * b.width_m;
        n2_area += b.n_squared * h * b.width_m;
        if (!resistance_.empty()) conveyance+=h*b.width_m*std::cbrt(h*h)/std::sqrt(resistance_squared(i,b,h));
    }
    // 同断面共享流速与水力半径，按实际过流面积合成 n²，保持平均摩阻坡降。
    if (result.area_m2 > 0.0) {
        result.perimeter_m=perimeter;
        result.radius_m = result.area_m2 / perimeter;
        result.manning_n = std::sqrt(n2_area / result.area_m2);
        if (conveyance>0) result.manning_n=result.area_m2*std::cbrt(result.radius_m*result.radius_m)/conveyance;
    }
    return result;
}

void FaceProfile::attach(const ZoneDatum *a,const ZoneDatum *b) {
    if (a) left_=*a;
    if (b) right_=*b;
    open_a_=open_b_=std::numeric_limits<double>::infinity();
    if (a || b) offsets_.resize(bands_.size());
    for (size_t i=0;i<bands_.size();++i) {
        auto band=this->band(i);
        if (a) band.da=a->points[ZoneDatum::index(band.a)].delta;
        if (b) band.db=b->points[ZoneDatum::index(band.b)].delta;
        if (a || b) offsets_[i]={band.da,band.db};
        open_a_=std::min(open_a_,left_.parameter(band.sill_m,band.da));
        open_b_=std::min(open_b_,right_.parameter(band.sill_m,band.db));
    }
}

FaceProperty FaceProfile::at(double a,double b) const {
    const double wa=left_.weight(a),wb=right_.weight(b);
    // 坡面分区的库容水位是断面势参数，和局部湿带的水深排序可能相反。
    // 与 macro_flux 用同一势差定位供侧。下游深潭不能为上游浅柱提供过流面积。
    const double left_head=std::max(a,open_a_),right_head=std::max(b,open_b_);
    const bool upstream=!resistance_.empty() && profiled() && left_head!=right_head && std::isfinite(a) && std::isfinite(b);
    FaceProperty p;
    double n2=0.,conveyance=0.;
    for (size_t i=0;i<bands_.size();++i) {
        const auto band=this->band(i);
        const double ha=a+wa*band.da-band.sill_m,hb=b+wb*band.db-band.sill_m;
        const double h=upstream ? (left_head>right_head?ha:hb) : std::max(ha,hb);
        p.perimeter_m+=std::abs(std::max(0.,h)-std::max(0.,h-band.step_m));
        if (h<=0.) continue;
        const double area=h*band.width_m;
        p.wet_a_m2+=std::max(0.,ha)*band.width_m;
        p.wet_b_m2+=std::max(0.,hb)*band.width_m;
        p.max_ha=std::max(p.max_ha,ha);
        p.max_hb=std::max(p.max_hb,hb);
        p.area_m2+=area;
        p.width_m+=band.width_m;
        p.perimeter_m+=band.width_m;
        p.critical_area+=area*std::sqrt(h);
        n2+=area*band.n_squared;
        if (!resistance_.empty()) conveyance+=area*std::cbrt(h*h)/std::sqrt(resistance_squared(i,band,h));
    }
    if (p.area_m2>0.) {
        p.radius_m=p.area_m2/p.perimeter_m;
        p.manning_n=std::sqrt(n2/p.area_m2);
        if (conveyance>0) p.manning_n=p.area_m2*std::cbrt(p.radius_m*p.radius_m)/conveyance;
    }
    return p;
}

HydraulicTable::HydraulicTable(const DynamicBedSampler &sampler, Grid grid, JobPool *pool)
        : grid_(grid), version_(sampler.terrain_version()) {
    if (grid.columns <= 0 || grid.rows <= 0 || grid.columns > std::numeric_limits<int>::max() / ratio / ratio / grid.rows ||
            grid.cell_m != coarse_m || !std::isfinite(grid.west_m + grid.columns * coarse_m) ||
            !std::isfinite(grid.north_m + grid.rows * coarse_m) || !std::isfinite(grid.gravity_m_s2) ||
            !(grid.gravity_m_s2 > 0 && grid.cfl > 0 && grid.cfl <= 0.5))
        throw std::invalid_argument("SWE: invalid macro grid");
    for (auto boundary : {grid.west, grid.east, grid.north, grid.south})
        if (boundary != Boundary::wall && boundary != Boundary::open)
            throw std::invalid_argument("SWE: unsupported macro boundary");
    cells_.resize(grid.columns * grid.rows);
    sites_.resize(width() * height());
    // 每格只写自己的 16×16 足迹、曲线和局部分区。全局编号绝不取决于完成顺序。
    struct Local { SamplingStats stats; std::vector<HydraulicZone> zones; };
    std::vector<Local> pieces(cells_.size());
    parallel_ranges(pool,int(cells_.size()),[&](int begin,int end) {
        for (int cell = begin; cell < end; ++cell) {
            auto &piece = pieces[cell];
            sample(sampler,cell % grid.columns * ratio,cell / grid.columns * ratio,ratio,piece.stats);
            partition(cell,piece.zones);
        }
    });
    if (version_ != sampler.terrain_version()) throw std::runtime_error("SWE: mixed terrain versions");
    size_t count = 0;
    for (const auto &piece : pieces) count += piece.zones.size();
    zones_.reserve(count);
    for (size_t cell = 0; cell < cells_.size(); ++cell) {
        auto &piece = pieces[cell];
        stats_.uniform_patches += piece.stats.uniform_patches;
        stats_.sampled_sites += piece.stats.sampled_sites;
        stats_.refined_cells += piece.stats.sampled_sites != 0;
        cells_[cell].first_zone = int(zones_.size());
        for (auto &zone : piece.zones) zones_.push_back(std::move(zone));
        cells_[cell].end_zone = int(zones_.size());
    }
    for (int k = 0; k < int(sites_.size()); ++k) if (sites_[k].zone >= 0)
        sites_[k].zone += cells_[k / width() / ratio * grid_.columns + k % width() / ratio].first_zone;
    build_links();
}

int HydraulicTable::site_at(double x, double z) const {
    const double col = (x - grid_.west_m) / fine_m, row = (z - grid_.north_m) / fine_m;
    if (!(col >= 0 && col < width() && row >= 0 && row < height()))
        throw std::out_of_range("SWE: point outside hydraulic table");
    return int(row) * width() + int(col);
}

void HydraulicTable::sample(const DynamicBedSampler &sampler, int x, int z, int count, SamplingStats &stats) {
    const double span = fine_m * count;
    const double west = grid_.west_m + x * fine_m, north = grid_.north_m + z * fine_m;
    DynamicBedSample b;
    if (count > 1) {
        if (sampler.uniform_patch(west + span/2, north + span/2, span, b) && b.holds_water() &&
                !b.channel && !b.blocked.west && !b.blocked.east && !b.blocked.north && !b.blocked.south) {
            ++stats.uniform_patches;
        } else {
            const int half = count / 2;
            for (int j : {0, half}) for (int i : {0, half}) sample(sampler, x+i, z+j, half, stats);
            return;
        }
    } else {
        b = sampler.sample_cell(west + span/2, north + span/2, span);
        ++stats.sampled_sites;
    }
    if (!std::isfinite(b.bed_y) || !std::isfinite(b.manning_n) || b.manning_n < 0 ||
            !std::isfinite(b.infiltration_m_s) || b.infiltration_m_s < 0)
        throw std::invalid_argument("SWE: invalid hydraulic sample");
    const auto section = Section::at(b, west + span/2, north + span/2, fine_m);
    for (int j = 0; j < count; ++j) for (int i = 0; i < count; ++i)
        sites_[(z+j)*width()+x+i] = {b, section, -1};
}

// 从最低床面向上合并等高连片。新片只能并入一个具有不升高路径的下游区，
// 绝不在山脊处合并两侧既有的洼地。其余相邻分区通过真实鞍高的面交换。
void HydraulicTable::partition(int cell, std::vector<HydraulicZone> &local) {
    const int x0 = cell % grid_.columns * ratio, z0 = cell / grid_.columns * ratio;
    auto &macro = cells_[cell];
    std::vector<int> ordered, plateau;
    for (int z = z0; z < z0+ratio; ++z) for (int x = x0; x < x0+ratio; ++x) {
        const int k = z*width()+x;
        if (sites_[k].bed.holds_water()) ordered.push_back(k);
    }
    std::stable_sort(ordered.begin(), ordered.end(), [&](int a, int b) {
        return sites_[a].bed.bed_y < sites_[b].bed.bed_y;
    });
    for (int seed : ordered) {
        if (sites_[seed].zone >= 0) continue;
        const double y = sites_[seed].bed.bed_y;
        int parent = -1;
        double lower = y;
        plateau.clear();
        plateau.push_back(seed);
        sites_[seed].zone = -2;
        for (size_t i = 0; i < plateau.size(); ++i) {
            const int k = plateau[i], x = k % width(), z = k / width();
            auto visit = [&](int n, bool along_x) {
                auto &other = sites_[n];
                if (!other.bed.holds_water() || other.zone == -2 || other.bed.bed_y > y) return;
                bool connected = false;
                openings(sites_[std::min(k,n)], sites_[std::max(k,n)], along_x,
                        [&](double sill, double) { connected |= sill <= y; });
                if (!connected) return;
                if (other.bed.bed_y == y && other.zone == -1) {
                    plateau.push_back(n);
                    other.zone = -2;
                } else if (other.zone >= 0 && other.bed.bed_y < lower) {
                    lower = other.bed.bed_y;
                    parent = other.zone;
                }
            };
            if (x > x0) visit(k-1, true);
            if (x+1 < x0+ratio) visit(k+1, true);
            if (z > z0) visit(k-width(), false);
            if (z+1 < z0+ratio) visit(k+width(), false);
        }
        if (parent < 0) {
            parent = int(local.size());
            local.push_back({cell, {}});
        }
        for (int k : plateau) {
            auto &site = sites_[k];
            site.zone = parent;
            const double low = site.section.hi - site.section.lo;
            for (auto *curve : {&macro.storage, &local[parent].storage}) {
                curve->add(y, fine_m * fine_m * low);
                curve->add(y + site.section.bank_m, fine_m * fine_m * (1.0 - low));
            }
        }
    }
    macro.storage.finish();
    for (auto &zone : local) zone.storage.finish();
}

// 斜河在栅格斜穿处常出现厘米级局部洼地。只有低于最低出水鞍点的那部分
// 真正封闭蓄水。已漫过鞍点的上游坡面按连通片单独持有库存，各片仍走真实面交换。
void HydraulicTable::split_backwaters(const std::vector<double> &depth) {
    struct Pond {
        double spill=std::numeric_limits<double>::infinity(),low=spill,high=-spill;
        bool edited=false;
    };
    std::vector<Pond> ponds(zones_.size());
    for (const auto &e:links_) for (int id:{e.a,e.b}) if (id>=0)
        ponds[id].spill=std::min(ponds[id].spill,e.profile.sill());
    for (int k=0;k<int(sites_.size());++k) {
        const auto &s=sites_[k];
        if (s.zone<0) continue;
        auto &p=ponds[s.zone];
        p.edited|=s.bed.dam || s.bed.edited;
        if (depth[k]<=0.) continue;
        p.low=std::min(p.low,s.bed.bed_y+depth[k]);
        p.high=std::max(p.high,s.bed.bed_y+depth[k]);
    }
    bool changed=false;
    for (size_t j=0;j<ponds.size();++j) {
        auto &p=ponds[j];
        if (p.edited || p.high-p.low<.12 || p.spill>=p.low || p.spill<=zones_[j].storage.floor()) p.spill=-std::numeric_limits<double>::infinity();
        else changed=true;
    }
    if (!changed) return;
    std::vector<HydraulicZone> zones;
    std::vector<int> owner(sites_.size(),-1),remap(ponds.size(),-1);
    for (int c=0;c<int(cells_.size());++c) {
        auto &cell=cells_[c];
        const int origin=(c/grid_.columns*width()+c%grid_.columns)*ratio;
        const auto first=int(zones.size());
        for (int id=cell.first_zone;id<cell.end_zone;++id) {
            const double spill=ponds[id].spill;
            if (spill<zones_[id].storage.floor()) {
                remap[id]=int(zones.size());
                zones.push_back(std::move(zones_[id]));
                continue;
            }
            for (int i=0;i<ratio*ratio;++i) {
                const int seed=origin+i/ratio*width()+i%ratio;
                if (sites_[seed].zone!=id || owner[seed]>=0) continue;
                const bool held=sites_[seed].bed.bed_y<spill;
                const int part=int(zones.size());
                zones.push_back({c,{}});
                auto &curve=zones.back().storage;
                int queue[ratio*ratio]={seed},end=1;
                owner[seed]=part;
                for (int head=0;head<end;++head) {
                    const int k=queue[head];
                    const auto &s=sites_[k];
                    const double w=s.section.hi-s.section.lo;
                    curve.add(s.bed.bed_y,4.*w);
                    curve.add(s.bed.bed_y+s.section.bank_m,4.*(1.-w));
                    for (int j:{k-1,k+1,k-width(),k+width()}) {
                        if (j<0 || j>=int(sites_.size()) || sites_[j].zone!=id || owner[j]>=0 ||
                            (sites_[j].bed.bed_y<spill)!=held || blocked(sites_[std::min(k,j)].bed,
                                sites_[std::max(k,j)].bed,std::abs(k-j)==1)) continue;
                        owner[j]=part;
                        queue[end++]=j;
                    }
                }
                curve.finish();
            }
        }
        cell.first_zone=first;
        cell.end_zone=int(zones.size());
        cell.east={};cell.south={};
    }
    for (size_t k=0;k<sites_.size();++k) if (sites_[k].zone>=0) sites_[k].zone=owner[k]>=0?owner[k]:remap[sites_[k].zone];
    zones_=std::move(zones);
    links_.clear();
    build_links();
}

void HydraulicTable::build_links() {
    std::map<std::tuple<int,int,bool>, int> indices;
    const HydraulicSite outside{};
    auto connect = [&](int a, int b, bool along_x) {
        const auto &l = a >= 0 ? sites_[a] : outside;
        const auto &r = b >= 0 ? sites_[b] : outside;
        if (l.zone == r.zone) return;
        const int stride = along_x ? width() : 1;
        if (blocked(l.bed,r.bed,along_x)) return;
        auto result = indices.emplace(std::make_tuple(l.zone, r.zone, along_x), int(links_.size()));
        if (result.second) {
            const bool internal = l.zone >= 0 && r.zone >= 0 && zones_[l.zone].cell == zones_[r.zone].cell;
            const double distance = internal ? fine_m : coarse_m;
            links_.push_back({l.zone, r.zone, along_x, distance, {}});
        }
        auto &profile = links_[result.first->second].profile;
        const auto first = profile.bands().size();
        profile.connect(l,r,along_x,a,b,stride);
        if (a >= 0 && b >= 0 && (along_x ? (a % width()+1) % ratio : (a / width()+1) % ratio) == 0) {
            auto &cell = cells_[a / width() / ratio * grid_.columns + a % width() / ratio];
            for (auto k=first;k<profile.bands().size();++k) {
                const auto drag=profile.resistance_.empty()?FaceProfile::Drag{}:profile.resistance_[k];
                (along_x?cell.east:cell.south).append(profile.band(k),stride,drag.first,drag.second);
            }
        }
    };
    for (int k = 0; k < int(sites_.size()); ++k) {
        const int x = k % width(), z = k / width();
        if (x == 0 && grid_.west == Boundary::open) connect(-1, k, true);
        if (z == 0 && grid_.north == Boundary::open) connect(-1, k, false);
        if (x+1 < width()) connect(k, k+1, true);
        else if (grid_.east == Boundary::open) connect(k, -1, true);
        if (z+1 < height()) connect(k, k+width(), false);
        else if (grid_.south == Boundary::open) connect(k, -1, false);
    }
}

size_t HydraulicTable::resident_bytes() const {
    auto payload = [](const auto &v) { return v.capacity() * sizeof(v[0]); };
    size_t bytes = sizeof(*this) + payload(sites_) + payload(cells_) + payload(zones_) + payload(links_);
    for (const auto &c : cells_)
        bytes += payload(c.storage.levels()) + c.east.payload_bytes() + c.south.payload_bytes();
    for (const auto &z : zones_) bytes += payload(z.storage.levels());
    for (const auto &link : links_) bytes += link.profile.payload_bytes();
    return bytes;
}

} // namespace swe
