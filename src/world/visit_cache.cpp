#include "visit_cache.h"

#include <algorithm>
#include <fstream>
#include <set>
#include <stdexcept>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;
namespace {
void check_path(const fs::path &path, bool directory) {
    const auto type = fs::symlink_status(path).type();
    bool ok = type == (directory ? fs::file_type::directory : fs::file_type::regular);
#ifdef _WIN32
    ok = ok && !(GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT);
#endif
    if (!ok) throw std::runtime_error("拒绝访问链接或异常缓存路径 " + path.u8string());
}

struct Package {
    int node = -1;
    uint64_t bytes = 0;
    std::vector<fs::path> files;
};

Package inspect(const fs::path &dir) {
    check_path(dir.parent_path(), true);
    check_path(dir, true);
    check_path(dir / "visit.id", false);
    Package pack;
    int count = 0;
    std::string version;
    std::ifstream marker(dir / "visit.id");
    if (!(marker >> version >> pack.node >> count) || version != "ZIB5" || pack.node < 0 ||
            count < 1 || count > 256)
        throw std::runtime_error("缺少合法的走访标记 " + dir.u8string());
    std::set<std::string> files{"visit.id", "stamp.json", "terrain.bin", "world.json", "sites.tsv", "resources.tsv",
        "weather.tsv", "lakes.tsv", "rivers.bin", "lod.bin", "lod.wx", "watershed/config.tsv", "watershed/weather.bin"};
    for (int i = 0; i < count; ++i) files.insert("watershed/island-" + std::to_string(i) + ".zib");
    // 旧标记到岛数为止。新标记必须逐项声明供水岛号，仍按精确白名单清理。
    if (!(marker >> std::ws).eof()) {
        int supplied;
        if (!(marker >> version >> supplied) || version != "ZHY1" || supplied < 1 || supplied > count)
            throw std::runtime_error("非法的走访供水标记 " + dir.u8string());
        for (int i = 0; i < supplied; ++i) {
            int id;
            if (!(marker >> id) || id < 0 || id >= count ||
                    !files.insert("watershed/island-" + std::to_string(id) + ".hydro").second)
                throw std::runtime_error("走访供水岛号无效或重复 " + dir.u8string());
        }
        if (!(marker >> std::ws).eof()) throw std::runtime_error("走访供水标记尾部异常 " + dir.u8string());
    }
    const auto scan = [&](const fs::path &folder) {
        for (const auto &entry : fs::directory_iterator(folder)) {
            if (entry.path() == dir / "watershed") continue;
            check_path(entry.path(), false);
            if (!files.erase(entry.path().lexically_relative(dir).generic_u8string()))
                throw std::runtime_error("走访包内有非生成文件，保留原目录 " + dir.u8string());
            pack.bytes += entry.file_size();
            pack.files.push_back(entry.path());
        }
    };
    check_path(dir / "watershed", true);
    scan(dir);
    scan(dir / "watershed");
    if (!files.empty()) throw std::runtime_error("走访包不完整 " + dir.u8string());
    return pack;
}

// 先核对全集。只逐个删除白名单中的文件，绝不递归删除外来内容。
void discard(const fs::path &dir, int node) {
    const auto pack = inspect(dir);
    if (pack.node != node) throw std::runtime_error("走访缓存与节点号不符");
    for (const auto &path : pack.files) fs::remove(path);
    fs::remove(dir / "watershed");
    fs::remove(dir);
}
} // namespace

void VisitCache::open(const std::string &groups, uint64_t budget) {
    if (!budget || !root.empty()) throw std::invalid_argument("走访缓存限额或初始化状态无效");
    root = fs::u8path(groups);
    if (!root.is_absolute() || root.filename() != "groups") throw std::invalid_argument("需要独立走访群目录");
    fs::create_directories(root);
    check_path(root.parent_path(), true);
    check_path(root, true);
    limit = budget;
    for (const auto &entry : fs::directory_iterator(root)) {
        if (entry.path() == root / "incoming") continue;
        const auto pack = inspect(entry.path());
        if (entry.path().filename() != std::to_string(pack.node)) throw std::runtime_error("走访目录与节点号不符");
        entries.emplace(pack.node, Entry{pack.bytes, fs::last_write_time(entry.path() / "visit.id")});
        used += pack.bytes;
    }
    // 上次退出时可能已写完但还没发布，尚无用户引用。
    if (fs::exists(root / "incoming")) discard(root / "incoming", inspect(root / "incoming").node);
    std::vector<int> ignored;
    trim(0, [](int) { return false; }, ignored);
    peak = used;
}

void VisitCache::trim(uint64_t required, const std::function<bool(int)> &pinned, std::vector<int> &removed) {
    if (required > limit) throw std::length_error("单群大于缓存限额");
    if (used <= limit - required) return;
    auto order = nodes();
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        const auto ta = entries.at(a).created, tb = entries.at(b).created;
        return ta == tb ? a < b : ta < tb;
    });
    uint64_t remaining = used;
    std::vector<int> victims;
    for (int node : order) {
        if (pinned(node)) continue;
        victims.push_back(node);
        remaining -= entries.at(node).bytes;
        if (remaining <= limit - required) break;
    }
    if (remaining > limit - required) throw std::length_error("走访缓存余量不足，已保留使用中的群");
    for (int node : victims) {
        discard(root / std::to_string(node), node);
        used -= entries.at(node).bytes;
        entries.erase(node);
        removed.push_back(node);
    }
}

void VisitCache::publish(int node, const std::function<bool(int)> &pinned, std::vector<int> &removed) {
    const auto dir = root / "incoming";
    const auto pack = inspect(dir);
    const auto target = root / std::to_string(node);
    if (pack.node != node || entries.count(node) || fs::exists(target))
        throw std::runtime_error("走访群号不符或已有同名目录");
    const auto created = fs::last_write_time(dir / "visit.id");
    peak = std::max(peak, used + pack.bytes);
    try {
        if (pack.bytes > write_limit()) throw std::length_error("走访暂存超过写入限额");
        trim(pack.bytes, pinned, removed);
        fs::rename(dir, target);
    } catch (...) {
        discard(dir, node);
        throw;
    }
    entries.emplace(node, Entry{pack.bytes, created});
    used += pack.bytes;
}

std::vector<int> VisitCache::nodes() const {
    std::vector<int> result;
    for (const auto &entry : entries) result.push_back(entry.first);
    return result;
}
