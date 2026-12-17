#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

namespace skyisle::island { class IslandBody3D; }

// 世界米制半开矩形。2 m 格与 SWE 共用原点，笔刷按格心选取，格内仍逐点裁切天然面。
struct MacroBounds {
    double west = 0, north = 0, east = 0, south = 0;
    bool contains(double x, double z) const {
        return x >= west && x < east && z >= north && z < south;
    }
    bool intersects(MacroBounds b) const {
        return west < b.east && b.west < east && north < b.south && b.north < south;
    }
};

struct MacroEdit {
    double top_m = 0, bottom_m = 0;
    bool has_top = false, has_bottom = false;
    bool empty() const { return !has_top && !has_bottom; }
    bool operator==(const MacroEdit &b) const {
        return has_top == b.has_top && has_bottom == b.has_bottom && top_m == b.top_m && bottom_m == b.bottom_m;
    }
};

struct MacroTerrainIdentity {
    uint64_t seed;
    int64_t node;
    int32_t island;
    std::string zib_sha256; // 完整 ZIB1 的 64 位小写十六进制 SHA-256
};

// 单岛不可变快照。每次笔刷只复制目录与实际改变的页，旧快照可继续交给后台读取。
// 顶面只降、底面只升。清除删除覆盖，恢复原始连续面，不向 ZIB1 或 1 m 方块账回写。
class MacroTerrainEdits {
    using Body = skyisle::island::IslandBody3D;
public:
    static constexpr int CELL_M = 2, PAGE_M = 64;
    MacroTerrainEdits();
    uint64_t revision() const { return revision_; }
    uint64_t fingerprint() const { return fingerprint_; } // 区分从同一版分叉的不同笔刷
    double bottom_min_y() const { return bottom_min_y_; }
    bool empty() const { return pages_.empty(); }
    size_t chunk_count() const { return pages_.size(); }
    size_t page_bytes() const; // 页载荷，不含共享指针和索引
    MacroBounds bounds() const { return bounds_; }
    const MacroEdit *at(double x, double z) const;
    // 枚举与查询框相交的格子，回传格心和覆盖。引用只在快照存活期间有效。
    void visit(MacroBounds box, const std::function<void(double, double, const MacroEdit &)> &fn) const;

    MacroTerrainEdits cut_top(const Body &body, MacroBounds box, double top_m) const;
    MacroTerrainEdits cut_bowl(const Body &body, double x, double z, double radius_m, double depth_m) const;
    MacroTerrainEdits raise_bottom(const Body &body, MacroBounds box, double bottom_m) const;
    MacroTerrainEdits punch(const Body &body, MacroBounds box) const;
    MacroTerrainEdits cleared(MacroBounds box) const;
    MacroTerrainEdits cleared() const;

    std::string encode(const MacroTerrainIdentity &id) const;
    static bool decode(std::string_view bytes, const MacroTerrainIdentity &expected,
                       MacroTerrainEdits &out, std::string &error);

private:
    struct Page;
    std::unordered_map<int64_t, std::shared_ptr<const Page>> pages_;
    MacroBounds bounds_;
    uint64_t revision_ = 0, fingerprint_ = 0;
    double bottom_min_y_; // 在宿主线程捕获本世界的垂直基准
    MacroTerrainEdits(double datum, uint64_t revision) : revision_(revision), bottom_min_y_(datum) {}

    using Brush = std::function<void(double, double, MacroEdit &)>;
    MacroTerrainEdits apply(MacroBounds box, const Brush &brush, bool erase = false) const;
    void rebuild_index();
};
