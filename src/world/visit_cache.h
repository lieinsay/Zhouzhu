#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

// 仅管理独立走访版本的 groups/。调用者在主线程串行发布，后台只写一个 incoming。
// 营造、记忆、旧版和剧情包都在此根目录之外。只接受由生成器标识的完整包。
class VisitCache {
    struct Entry {
        uint64_t bytes;
        std::filesystem::file_time_type created;
    };
    std::filesystem::path root;
    std::map<int, Entry> entries;
    uint64_t limit = 0, used = 0, peak = 0;
    void trim(uint64_t required, const std::function<bool(int)> &pinned, std::vector<int> &removed);

public:
    void open(const std::string &groups, uint64_t budget);
    std::string incoming() const { return (root / "incoming").u8string(); }
    // 另留一个受限的临时写入槽，失败时拒收整群。
    uint64_t write_limit() const { return limit < 256000000 ? limit : 256000000; }
    void publish(int node, const std::function<bool(int)> &pinned, std::vector<int> &removed);
    uint64_t bytes() const { return used; }
    uint64_t peak_bytes() const { return peak; }
    std::vector<int> nodes() const;
};
