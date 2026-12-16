#pragma once

#include "macro_tile.h"
#include "support/job_pool.h"

namespace swe {

struct MacroCacheStats {
    size_t resident_bytes = 0, budget_bytes = 0;
    uint64_t evictions = 0, pressure_events = 0, submitted = 0, completed = 0, cancelled = 0;
    size_t peak_pending = 0;
    bool pressure = false;
};

// 单一宿主读写缓存。只回收没有初始库存、没有被求解器接管的预备表。
// 接管的表即使抽干也仍与已演化的分区及惯性流量绑定，生命周期覆盖整个求解。
// 调用者持有已启动的 JobPool 直至本对象析构。工作线程不借用宿主或缓存。
class MacroTileCache {
public:
    MacroTileCache(MacroTerrain terrain, JobPool &pool, size_t budget_bytes, unsigned concurrency = 2);
    ~MacroTileCache();
    MacroTileCache(const MacroTileCache &) = delete;
    MacroTileCache &operator=(const MacroTileCache &) = delete;

    const MacroTile *find(TileKey key) const;
    std::shared_ptr<const MacroTile> share(TileKey key) const { return tiles_.at(key).tile; }
    void replace(TileKey key,std::shared_ptr<const MacroTile> tile);
    void adopt(TileKey key,std::shared_ptr<const MacroTile> tile);
    const MacroTile &load(TileKey key); // 显式同步接管，重复调用返回同一份
    bool request(TileKey key, bool required = false);
    void poll();
    void cancel_pending();
    void set_budget(size_t bytes);
    size_t pending() const { return pending_.size(); }
    size_t size() const { return tiles_.size(); }
    const MacroCacheStats &stats() const { return stats_; }
    const MacroTerrain &terrain() const { return terrain_; }
    void finish_reference() { terrain_.reference_s.reset(); }

private:
    struct Entry {
        std::shared_ptr<const MacroTile> tile;
        bool pinned;
        uint64_t last;
    };
    struct Job {
        uint64_t id;
        std::shared_ptr<std::atomic_bool> cancel;
        bool required;
    };
    MacroTerrain terrain_;
    JobPool &pool_;
    unsigned concurrency_;
    uint64_t version_, stamp_ = 0;
    MacroCacheStats stats_;
    std::map<TileKey,Entry> tiles_;
    std::map<TileKey,Job> pending_;

    void insert(TileKey key, std::unique_ptr<const MacroTile> tile, bool pin);
    void trim();
    void check_version() const;
};

} // namespace swe
