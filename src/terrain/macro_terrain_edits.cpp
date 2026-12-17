#include "macro_terrain_edits.h"

#include "dynamic_water_state.h" // 共用存档 CRC32
#include "planet/planet_frame.h"
#include "skyisle/island/island_body_3d.hpp"
#include "terrain_edits.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace {
constexpr int step = MacroTerrainEdits::CELL_M, span = MacroTerrainEdits::PAGE_M;
constexpr int side = span / step, cells = side * side;
constexpr size_t max_pages = 16384; // 即使输入全为单格页，也限制解码后的内存
constexpr double limit = 1.e9; // 与 ZIB1 读包坐标边界一致

void require(bool valid, const char *message) {
    if (!valid) throw std::invalid_argument(message);
}

bool valid_m(double m) { return std::isfinite(m) && std::abs(m) < limit; }

void check_box(MacroBounds box) {
    require(valid_m(box.west) && valid_m(box.north) && valid_m(box.east) && valid_m(box.south) &&
            box.east >= box.west && box.south >= box.north, "ZMTE invalid bounds");
}

MacroBounds clip(const skyisle::island::IslandBody3D &body, MacroBounds box) {
    check_box(box);
    return {std::max(box.west, body.x0_m), std::max(box.north, body.z0_m),
            std::min(box.east, body.x0_m + (body.cols - 1) * body.spacing_m),
            std::min(box.south, body.z0_m + (body.rows - 1) * body.spacing_m)};
}

void extend(MacroBounds &a, MacroBounds b) {
    if (a.west == a.east) a = b;
    else {
        a.west = std::min(a.west, b.west);
        a.north = std::min(a.north, b.north);
        a.east = std::max(a.east, b.east);
        a.south = std::max(a.south, b.south);
    }
}

double center(int page, int local) { return page * span + local * step + step / 2; }
int page_at(double m) { return int(std::floor(m / span)); }

uint64_t bits(double value) {
    uint64_t u;
    std::memcpy(&u, &value, sizeof(u));
    return u;
}

uint8_t flags(const MacroEdit &c) { return uint8_t(c.has_top + 2 * c.has_bottom); }

void lower(MacroEdit &c, double top) {
    if (!c.has_top || top < c.top_m) {
        c.has_top = true;
        c.top_m = top;
    }
}
} // namespace

struct MacroTerrainEdits::Page {
    std::array<MacroEdit, cells> data{};
    MacroBounds bounds;
    uint64_t hash = 0;

    void finish(int px, int pz) {
        bounds = {};
        hash = 14695981039346656037ULL;
        // 按小端字节混合。整字异或会使偶数格等高切面的符号位相互抵消。
        auto mix = [&](uint64_t v) {
            for (int i = 0; i < 8; ++i, v >>= 8) hash = (hash ^ (v & 255)) * 1099511628211ULL;
        };
        mix(uint32_t(px));
        mix(uint32_t(pz));
        for (int k = 0; k < cells; ++k) {
            const auto &c = data[k];
            if (c.empty()) continue;
            const double x = center(px, k % side), z = center(pz, k / side);
            extend(bounds, {x - 1, z - 1, x + 1, z + 1});
            mix(k * 4 + flags(c));
            mix(bits(c.top_m));
            mix(bits(c.bottom_m));
        }
    }
};

MacroTerrainEdits::MacroTerrainEdits() : bottom_min_y_(VerticalDatum::ISLAND_BOTTOM_MIN_Y) {}

size_t MacroTerrainEdits::page_bytes() const { return pages_.size() * sizeof(Page); }

const MacroEdit *MacroTerrainEdits::at(double x, double z) const {
    if (!bounds_.contains(x, z)) return nullptr;
    const int px = page_at(x), pz = page_at(z);
    auto it = pages_.find(EditGrid::chunk_key(pz, px));
    if (it == pages_.end()) return nullptr;
    const int i = int(std::floor(z / step)) - pz * side;
    const int j = int(std::floor(x / step)) - px * side;
    const auto &c = it->second->data[i * side + j];
    return c.empty() ? nullptr : &c;
}

void MacroTerrainEdits::visit(MacroBounds box, const std::function<void(double, double, const MacroEdit &)> &fn) const {
    check_box(box);
    if (box.west == box.east || box.north == box.south || !bounds_.intersects(box)) return;
    for (const auto &[key, page] : pages_) {
        if (!page->bounds.intersects(box)) continue;
        int pz, px;
        EditGrid::chunk_unkey(key, pz, px);
        for (int k = 0; k < cells; ++k) {
            const auto &c = page->data[k];
            if (c.empty()) continue;
            const double x = center(px, k % side), z = center(pz, k / side);
            if (box.intersects({x - 1, z - 1, x + 1, z + 1})) fn(x, z, c);
        }
    }
}

void MacroTerrainEdits::rebuild_index() {
    fingerprint_ = pages_.empty() ? 0 : bits(bottom_min_y_);
    bounds_ = {};
    for (const auto &entry : pages_) {
        extend(bounds_, entry.second->bounds);
        fingerprint_ ^= entry.second->hash;
    }
}

MacroTerrainEdits MacroTerrainEdits::apply(MacroBounds box, const Brush &brush, bool erase) const {
    if (box.east <= box.west || box.south <= box.north) return *this;
    MacroTerrainEdits next = *this;
    bool changed = false;
    const auto update = [&](int px, int pz) {
        const auto key = EditGrid::chunk_key(pz, px);
        const auto old = pages_.find(key);
        std::shared_ptr<Page> page;
        for (int i = 0; i < side; ++i) {
            const double z = center(pz, i);
            if (z < box.north || z >= box.south) continue;
            for (int j = 0; j < side; ++j) {
                const double x = center(px, j);
                if (x < box.west || x >= box.east) continue;
                const int k = i * side + j;
                const MacroEdit before = old == pages_.end() ? MacroEdit{} : old->second->data[k];
                auto c = before;
                brush(x, z, c);
                if (c == before) continue;
                if (!page) page = old == pages_.end() ? std::make_shared<Page>() : std::make_shared<Page>(*old->second);
                page->data[k] = c;
            }
        }
        if (!page) return;
        changed = true;
        page->finish(px, pz);
        if (page->bounds.east == page->bounds.west) next.pages_.erase(key);
        else next.pages_[key] = std::move(page);
        require(next.pages_.size() <= max_pages, "ZMTE page limit");
    };
    if (erase) {
        for (const auto &[key, page] : pages_) {
            if (!page->bounds.intersects(box)) continue;
            int pz, px;
            EditGrid::chunk_unkey(key, pz, px);
            update(px, pz);
        }
    } else {
        for (int pz = page_at(box.north); pz < std::ceil(box.south / span); ++pz)
            for (int px = page_at(box.west); px < std::ceil(box.east / span); ++px)
                update(px, pz);
    }
    if (changed) {
        if (next.empty()) return cleared(); // 一并释放已清空的页目录
        require(revision_ < UINT64_MAX - 1, "ZMTE revision overflow");
        ++next.revision_;
        next.rebuild_index();
    }
    return next;
}

MacroTerrainEdits MacroTerrainEdits::cut_top(const Body &body, MacroBounds box, double top) const {
    require(valid_m(top), "ZMTE invalid top");
    return apply(clip(body, box), [&](double x, double z, MacroEdit &c) {
        const auto sf = body.sample_surface(x, z);
        if (sf.land && top < sf.ground_y) lower(c, top);
    });
}

MacroTerrainEdits MacroTerrainEdits::cut_bowl(const Body &body, double x, double z, double radius, double depth) const {
    require(valid_m(radius) && radius > 0 && valid_m(depth) && depth > 0, "ZMTE invalid bowl");
    return apply(clip(body, {x - radius, z - radius, x + radius, z + radius}), [&](double u, double v, MacroEdit &c) {
        const double t = 1.0 - std::hypot(u - x, v - z) / radius;
        if (t <= 0) return;
        const auto sf = body.sample_surface(u, v);
        // 天然面下的相对切深，圆心、外沿斜率都为零。重复同笔不会累加。
        const double y = sf.ground_y - depth * t * t * (3.0 - 2.0 * t);
        if (sf.land && y < sf.ground_y) lower(c, std::max(bottom_min_y_, y));
    });
}

MacroTerrainEdits MacroTerrainEdits::raise_bottom(const Body &body, MacroBounds box, double bottom) const {
    require(valid_m(bottom), "ZMTE invalid bottom");
    return apply(clip(body, box), [&](double x, double z, MacroEdit &c) {
        const auto sf = body.sample_surface(x, z);
        if (sf.land && bottom > sf.bottom_y && (!c.has_bottom || bottom > c.bottom_m)) {
            c.has_bottom = true;
            c.bottom_m = bottom;
        }
    });
}

MacroTerrainEdits MacroTerrainEdits::punch(const Body &body, MacroBounds box) const {
    return cut_top(body, box, bottom_min_y_);
}

MacroTerrainEdits MacroTerrainEdits::cleared(MacroBounds box) const {
    check_box(box);
    return apply(box, [](double, double, MacroEdit &c) { c = {}; }, true);
}

MacroTerrainEdits MacroTerrainEdits::cleared() const {
    if (empty()) return *this;
    require(revision_ < UINT64_MAX - 1, "ZMTE revision overflow");
    return MacroTerrainEdits(bottom_min_y_, revision_ + 1);
}

// ZMTE v1 小端。身份、垂直基准、版次、页数；页按键升序，页内仅存非空等值游程。
// 每段为首格、长度、顶/底标志和相应 f64，末尾 CRC32 覆盖其前全部字节。
namespace {
void put(std::string &s, uint64_t v, size_t width) {
    for (size_t i = 0; i < width; ++i) s.push_back(char((v >> (8 * i)) & 255));
}

struct Reader {
    std::string_view s;
    uint64_t get(size_t width) {
        require(s.size() >= width, "ZMTE truncated field");
        uint64_t v = 0;
        for (size_t i = 0; i < width; ++i) v |= uint64_t(uint8_t(s[i])) << (8 * i);
        s.remove_prefix(width);
        return v;
    }
    double metres() {
        const auto u = get(8);
        double v;
        std::memcpy(&v, &u, sizeof(v));
        require(valid_m(v), "ZMTE invalid elevation");
        return v;
    }
};

std::string header(const MacroTerrainIdentity &id) {
    require(id.node >= 0 && id.island >= 0 && id.zib_sha256.size() == 64 &&
            id.zib_sha256.find_first_not_of("0123456789abcdef") == std::string::npos, "ZMTE invalid identity");
    std::string s = "ZMTE";
    put(s, 1, 4);
    put(s, id.seed, 8);
    put(s, id.node, 8);
    put(s, id.island, 4);
    s += id.zib_sha256;
    return s;
}
} // namespace

std::string MacroTerrainEdits::encode(const MacroTerrainIdentity &id) const {
    std::string s = header(id);
    put(s, bits(bottom_min_y_), 8);
    put(s, revision_, 8);
    put(s, pages_.size(), 4);
    std::vector<int64_t> keys;
    for (const auto &entry : pages_) keys.push_back(entry.first);
    std::sort(keys.begin(), keys.end());
    for (auto key : keys) {
        const auto &data = pages_.at(key)->data;
        put(s, uint64_t(key), 8);
        const auto offset = s.size();
        put(s, 0, 2);
        int runs = 0;
        for (int k = 0; k < cells;) {
            const auto &c = data[k];
            if (c.empty()) { ++k; continue; }
            const int first = k++;
            while (k < cells && data[k] == c) ++k;
            ++runs;
            put(s, first, 2);
            put(s, k - first, 2);
            put(s, flags(c), 1);
            if (c.has_top) put(s, bits(c.top_m), 8);
            if (c.has_bottom) put(s, bits(c.bottom_m), 8);
        }
        s[offset] = char(runs & 255);
        s[offset + 1] = char(runs >> 8);
    }
    put(s, swe::water_crc32(s), 4);
    return s;
}

bool MacroTerrainEdits::decode(std::string_view bytes, const MacroTerrainIdentity &expected,
                               MacroTerrainEdits &out, std::string &error) try {
    const auto prefix = header(expected);
    require(bytes.size() >= prefix.size() + 24 && bytes.size() <= prefix.size() + 24 + max_pages * (10 + cells * 21),
            "ZMTE invalid size");
    require(bytes.substr(0, 4) == "ZMTE", "ZMTE bad magic");
    require(bytes.substr(4, 4) == prefix.substr(4, 4), "ZMTE unsupported version");
    Reader crc{bytes.substr(bytes.size() - 4)};
    bytes.remove_suffix(4);
    require(crc.get(4) == swe::water_crc32(bytes), "ZMTE CRC mismatch");
    require(bytes.substr(0, prefix.size()) == prefix, "ZMTE identity mismatch");
    Reader in{bytes.substr(prefix.size())};
    MacroTerrainEdits next;
    require(in.metres() == next.bottom_min_y_, "ZMTE vertical datum mismatch");
    next.revision_ = in.get(8);
    const auto count = in.get(4);
    require(count <= max_pages && count <= in.s.size() / 23, "ZMTE invalid page count");
    require((count == 0 || next.revision_ != 0) && next.revision_ != UINT64_MAX, "ZMTE invalid revision");
    int64_t previous = 0;
    for (size_t i = 0; i < count; ++i) {
        const auto key = int64_t(in.get(8));
        int pz, px;
        EditGrid::chunk_unkey(key, pz, px);
        require((!i || previous < key) && valid_m(double(px) * span) && valid_m(double(pz) * span),
                "ZMTE unordered or invalid page");
        previous = key;
        const int runs = int(in.get(2));
        require(runs > 0 && runs <= cells && in.s.size() >= size_t(runs) * 13, "ZMTE invalid run count");
        auto page = std::make_shared<Page>();
        int end = 0;
        for (int j = 0; j < runs; ++j) {
            const int first = int(in.get(2)), length = int(in.get(2));
            require(first >= end && length > 0 && first + length <= cells, "ZMTE invalid cell range");
            const auto mask = in.get(1);
            require(mask > 0 && mask <= 3, "ZMTE invalid plane flags");
            MacroEdit c;
            c.has_top = (mask & 1) != 0;
            c.has_bottom = (mask & 2) != 0;
            if (c.has_top) c.top_m = in.metres();
            if (c.has_bottom) c.bottom_m = in.metres();
            end = first + length;
            std::fill(page->data.begin() + first, page->data.begin() + end, c);
        }
        page->finish(px, pz);
        next.pages_.emplace(key, std::move(page));
    }
    require(in.s.empty(), "ZMTE trailing bytes");
    next.rebuild_index();
    out = std::move(next);
    error.clear();
    return true;
} catch (const std::exception &e) {
    error = e.what();
    return false;
}
