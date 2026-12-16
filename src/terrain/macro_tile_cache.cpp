#include "macro_tile_cache.h"

#include <algorithm>
#include <exception>
#include <new>
#include <stdexcept>

namespace swe {
namespace {
struct Prepared : JobResult {
    std::unique_ptr<const MacroTile> tile;
    std::exception_ptr error;
};
} // namespace

MacroTileCache::MacroTileCache(MacroTerrain terrain,JobPool &pool,size_t budget_bytes,unsigned concurrency)
    : terrain_(std::move(terrain)),pool_(pool),concurrency_(concurrency) {
    if (!terrain_.bed || pool_.thread_count() == 0 || concurrency < 1 || concurrency > 2)
        throw std::invalid_argument("SWE: invalid macro tile cache");
    version_ = terrain_.bed->terrain_version();
    stats_.budget_bytes = budget_bytes;
}

MacroTileCache::~MacroTileCache() { cancel_pending(); }

void MacroTileCache::check_version() const {
    if (version_ != terrain_.bed->terrain_version()) throw std::runtime_error("SWE: stale macro terrain");
}

const MacroTile *MacroTileCache::find(TileKey key) const {
    const auto it = tiles_.find(key);
    return it == tiles_.end() ? nullptr : it->second.tile.get();
}

void MacroTileCache::insert(TileKey key,std::unique_ptr<const MacroTile> tile,bool pin) {
    check_version();
    if (version_ != tile->terrain_version()) throw std::runtime_error("SWE: stale prepared tile");
    const auto bytes = tile->resident_bytes();
    if (!tiles_.emplace(key,Entry{std::move(tile),pin,++stamp_}).second)
        throw std::logic_error("SWE: duplicate macro tile");
    stats_.resident_bytes += bytes;
    trim();
}

void MacroTileCache::set_budget(size_t bytes) {
    stats_.budget_bytes = bytes;
    trim();
}

void MacroTileCache::replace(TileKey key,std::shared_ptr<const MacroTile> tile) {
    auto &entry=tiles_.at(key);
    if (!entry.pinned || !tile || tile->terrain_version()!=version_ ||
        tile->grid().west_m!=key.west() || tile->grid().north_m!=key.north())
        throw std::logic_error("SWE: mismatched replacement tile");
    stats_.resident_bytes-=entry.tile->resident_bytes();
    entry.tile=std::move(tile);
    stats_.resident_bytes+=entry.tile->resident_bytes();
    trim();
}

// 只用于新求解域接管同一不可变地形上的天然参考帧。已有块不得被此路径覆盖。
void MacroTileCache::adopt(TileKey key,std::shared_ptr<const MacroTile> tile) {
    check_version();
    if (!tile || tile->terrain_version()!=version_ || tile->grid().west_m!=key.west() ||
        tile->grid().north_m!=key.north() || pending_.count(key) || tiles_.count(key))
        throw std::logic_error("SWE: invalid reference page");
    const auto bytes=tile->resident_bytes();
    tiles_.emplace(key,Entry{std::move(tile),true,++stamp_});
    stats_.resident_bytes+=bytes;
    trim();
}

void MacroTileCache::trim() {
    while (stats_.resident_bytes > stats_.budget_bytes) {
        auto victim = tiles_.end();
        for (auto it = tiles_.begin(); it != tiles_.end(); ++it) {
            const auto &entry = it->second;
            if (entry.pinned || entry.tile->initial_m3() != 0.0) continue;
            if (victim == tiles_.end() || entry.last < victim->second.last) victim = it;
        }
        if (victim == tiles_.end()) break;
        stats_.resident_bytes -= victim->second.tile->resident_bytes();
        tiles_.erase(victim);
        ++stats_.evictions;
    }
    stats_.pressure = stats_.resident_bytes > stats_.budget_bytes;
    if (stats_.pressure) ++stats_.pressure_events;
}

const MacroTile &MacroTileCache::load(TileKey key) {
    check_version();
    if (auto it = tiles_.find(key); it != tiles_.end()) {
        it->second.pinned = true;
        return *it->second.tile;
    }
    if (auto it = pending_.find(key); it != pending_.end()) {
        // 显式加载与预取相遇。提升这一次请求并按原键接收，不能重复积分初态。
        it->second.required = true;
        const auto id = it->second.id;
        auto result = pool_.run_now(id);
        pending_.erase(it);
        if (!result) throw std::runtime_error("SWE: interrupted macro tile");
        auto &r = static_cast<Prepared &>(*result);
        if (r.error) std::rethrow_exception(r.error);
        insert(key,std::move(r.tile),true);
        ++stats_.completed;
    } else insert(key,std::make_unique<MacroTile>(terrain_,key),true);
    return *find(key);
}

bool MacroTileCache::request(TileKey key,bool required) {
    check_version();
    if (auto it = tiles_.find(key); it != tiles_.end()) {
        it->second.pinned |= required;
        it->second.last = ++stamp_;
        return true;
    }
    if (auto it = pending_.find(key); it != pending_.end()) {
        it->second.required |= required;
        return true;
    }
    if (pending_.size() >= concurrency_ || (!required && stats_.resident_bytes >= stats_.budget_bytes))
        return false;
    static std::atomic<uint64_t> serial{0};
    const uint64_t number = serial.fetch_add(1,std::memory_order_relaxed);
    if (number >= JobPool::ID_MASK) throw std::overflow_error("SWE: exhausted tile keys");
    const auto id = JobPool::key(JobKind::MACRO_TILE,number);
    auto cancel = std::make_shared<std::atomic_bool>(false);
    pending_.emplace(key,Job{id,cancel,required});
    try {
        // 普通备料优先级是米，宏观表放在所有有限落地距离之后。
        if (!pool_.submit(id,std::numeric_limits<double>::max(),[terrain=terrain_,key,cancel]() -> std::unique_ptr<JobResult> {
            std::unique_ptr<Prepared> r(new(std::nothrow) Prepared);
            if (!r) return {};
            try { r->tile = std::make_unique<MacroTile>(terrain,key,cancel.get()); }
            catch (...) { r->error = std::current_exception(); }
            return r;
        })) throw std::runtime_error("SWE: rejected tile job");
    } catch (...) {
        pending_.erase(key);
        throw;
    }
    ++stats_.submitted;
    stats_.peak_pending = std::max(stats_.peak_pending,pending_.size());
    return true;
}

void MacroTileCache::poll() {
    check_version();
    for (auto it = pending_.begin(); it != pending_.end();) {
        const auto id = it->second.id;
        const auto state = pool_.state(id);
        if (state == JobPool::State::NONE) {
            it = pending_.erase(it);
            throw std::runtime_error("SWE: lost tile job");
        }
        if (state != JobPool::State::DONE) { ++it; continue; }
        auto result = pool_.run_now(id);
        const auto key = it->first;
        const bool pin = it->second.required;
        it = pending_.erase(it);
        if (!result) throw std::runtime_error("SWE: empty tile result");
        auto &r = static_cast<Prepared &>(*result);
        if (r.error) std::rethrow_exception(r.error);
        insert(key,std::move(r.tile),pin);
        ++stats_.completed;
    }
}

void MacroTileCache::cancel_pending() {
    for (auto &item : pending_) item.second.cancel->store(true,std::memory_order_relaxed);
    for (auto &item : pending_) pool_.drain_range(item.second.id,item.second.id+1);
    stats_.cancelled += pending_.size();
    pending_.clear();
}

} // namespace swe
