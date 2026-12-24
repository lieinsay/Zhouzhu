#include "world_data/storage_backend.h"

#include <algorithm>
#include <fstream>
#include <sstream>

#include "world_data/crypto_json.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace zhouzhu::world_data {

namespace {

bool atomic_replace_file(const fs::path &p_tmp, const fs::path &p_dst, std::string &r_error) {
#ifdef _WIN32
    if (!MoveFileExW(p_tmp.c_str(), p_dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD err = GetLastError();
        r_error = "MoveFileExW 原子替换失败，错误码=" + std::to_string(err);
        return false;
    }
    return true;
#else
    std::error_code ec;
    fs::rename(p_tmp, p_dst, ec);
    if (ec) {
        r_error = "原子重命名失败: " + ec.message();
        return false;
    }
    return true;
#endif
}

bool write_raw_file(const fs::path &p_path, std::string_view p_bytes, std::string &r_error) {
    std::error_code ec;
    if (!p_path.parent_path().empty()) {
        fs::create_directories(p_path.parent_path(), ec);
        if (ec) {
            r_error = "创建父目录失败: " + ec.message();
            return false;
        }
    }
    std::ofstream ofs(p_path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        r_error = "无法打开写入文件: " + p_path.u8string();
        return false;
    }
    if (!p_bytes.empty()) {
        ofs.write(p_bytes.data(), static_cast<std::streamsize>(p_bytes.size()));
    }
    ofs.flush();
    if (!ofs.good()) {
        r_error = "写入文件失败: " + p_path.u8string();
        return false;
    }
    return true;
}

} // namespace

const char *fault_point_name(FaultPoint p_fp) noexcept {
    switch (p_fp) {
        case FaultPoint::None: return "None";
        case FaultPoint::BeforeBlobWrite: return "BeforeBlobWrite";
        case FaultPoint::TruncateBlob: return "TruncateBlob";
        case FaultPoint::CorruptBlobByte: return "CorruptBlobByte";
        case FaultPoint::BeforeCommitManifestWrite: return "BeforeCommitManifestWrite";
        case FaultPoint::TruncateCommitManifest: return "TruncateCommitManifest";
        case FaultPoint::CorruptCommitManifest: return "CorruptCommitManifest";
        case FaultPoint::BeforeCurrentPointerUpdate: return "BeforeCurrentPointerUpdate";
        case FaultPoint::TruncateCurrentPointer: return "TruncateCurrentPointer";
    }
    return "Unknown";
}

LocalFsStorage::LocalFsStorage(fs::path p_root, FaultInjector *p_injector) :
        root_(std::move(p_root)), injector_(p_injector) {}

bool LocalFsStorage::resolve_safe(const std::string &p_rel, fs::path &r_abs, std::string &r_error) const {
    if (p_rel.empty()) {
        r_error = "存储相对路径不能为空";
        return false;
    }
    if (p_rel[0] == '/' || p_rel[0] == '\\' || p_rel.find(':') != std::string::npos) {
        r_error = "拒绝绝对路径或盘符路径: " + p_rel;
        return false;
    }
    const fs::path rel = fs::u8path(p_rel);
    if (rel.is_absolute() || rel.has_root_name() || rel.has_root_directory()) {
        r_error = "拒绝越界根路径: " + p_rel;
        return false;
    }
    for (const auto &part : rel) {
        if (part == "..") {
            r_error = "拒绝包含 '..' 的越界路径: " + p_rel;
            return false;
        }
    }
    r_abs = root_ / rel;
    return true;
}

bool LocalFsStorage::write_atomic(const std::string &p_rel, std::string_view p_bytes,
        FaultPoint p_before, FaultPoint p_truncate, FaultPoint p_corrupt, std::string &r_error) {
    fs::path dst;
    if (!resolve_safe(p_rel, dst, r_error)) return false;

    if (injector_ && p_before != FaultPoint::None && injector_->consume(p_before)) {
        r_error = std::string("故障注入中断：") + fault_point_name(p_before) + " (" + p_rel + ")";
        return false;
    }
    if (injector_ && p_truncate != FaultPoint::None && injector_->consume(p_truncate)) {
        const size_t half = p_bytes.size() / 2u;
        std::string terr;
        write_raw_file(dst, p_bytes.substr(0, half), terr);
        r_error = std::string("故障注入截断半写：") + fault_point_name(p_truncate) + " (" + p_rel + ")";
        return false;
    }

    std::string payload(p_bytes);
    bool injected_corrupt = false;
    if (injector_ && p_corrupt != FaultPoint::None && injector_->consume(p_corrupt)) {
        injected_corrupt = true;
        if (!payload.empty()) {
            payload[payload.size() / 2u] ^= static_cast<char>(0x5Au);
        } else {
            payload.push_back('?');
        }
    }

    const fs::path tmp = fs::u8path(dst.u8string() + ".tmp");
    if (!write_raw_file(tmp, payload, r_error)) {
        std::error_code ec;
        fs::remove(tmp, ec);
        return false;
    }
    if (!atomic_replace_file(tmp, dst, r_error)) {
        std::error_code ec;
        fs::remove(tmp, ec);
        return false;
    }
    if (injected_corrupt) {
        r_error = std::string("故障注入字节损坏：") + fault_point_name(p_corrupt) + " (" + p_rel + ")";
        return false;
    }
    return true;
}

bool LocalFsStorage::read_all(const std::string &p_rel, std::string &r_bytes, std::string &r_error) const {
    fs::path src;
    if (!resolve_safe(p_rel, src, r_error)) return false;
    std::ifstream ifs(src, std::ios::binary);
    if (!ifs) {
        r_error = "文件不存在或无法读取: " + p_rel;
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    if (!ifs.good() && !ifs.eof()) {
        r_error = "读取文件出错: " + p_rel;
        return false;
    }
    r_bytes = oss.str();
    return true;
}

bool LocalFsStorage::exists(const std::string &p_rel) const {
    fs::path p;
    std::string err;
    if (!resolve_safe(p_rel, p, err)) return false;
    std::error_code ec;
    return fs::exists(p, ec) && fs::is_regular_file(p, ec);
}

bool LocalFsStorage::list_files(const std::string &p_rel_dir, std::vector<std::string> &r_names, std::string &r_error) const {
    r_names.clear();
    fs::path dir;
    if (!resolve_safe(p_rel_dir, dir, r_error)) return false;
    std::error_code ec;
    if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) {
        return true;
    }
    for (const auto &entry : fs::directory_iterator(dir, ec)) {
        if (ec) {
            r_error = "枚举目录失败: " + ec.message();
            return false;
        }
        if (entry.is_regular_file(ec)) {
            r_names.push_back(entry.path().filename().u8string());
        }
    }
    std::sort(r_names.begin(), r_names.end());
    return true;
}

bool LocalFsStorage::remove_file(const std::string &p_rel, std::string &r_error) {
    fs::path p;
    if (!resolve_safe(p_rel, p, r_error)) return false;
    std::error_code ec;
    fs::remove(p, ec);
    if (ec) {
        r_error = "删除文件失败: " + ec.message();
        return false;
    }
    return true;
}

bool LocalFsStorage::quarantine_copy(const std::string &p_src_rel, const std::string &p_dst_rel, std::string &r_error) {
    fs::path src, dst;
    if (!resolve_safe(p_src_rel, src, r_error) || !resolve_safe(p_dst_rel, dst, r_error)) return false;
    std::error_code ec;
    if (!fs::exists(src, ec) || !fs::is_regular_file(src, ec)) return true;
    fs::create_directories(dst.parent_path(), ec);
    fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        r_error = "隔离损坏文件失败: " + ec.message();
        return false;
    }
    return true;
}

bool LocalFsStorage::file_size(const std::string &p_rel, uint64_t &r_size) const {
    fs::path p;
    std::string err;
    if (!resolve_safe(p_rel, p, err)) return false;
    std::error_code ec;
    if (!fs::exists(p, ec) || !fs::is_regular_file(p, ec)) return false;
    r_size = fs::file_size(p, ec);
    return !ec;
}

// ---------------------------------------------------------------- RebuildableCache

RebuildableCache::RebuildableCache(fs::path p_root, uint64_t p_budget_bytes) :
        root_(std::move(p_root)), budget_bytes_(p_budget_bytes) {
    std::error_code ec;
    fs::create_directories(root_, ec);
}

std::string RebuildableCache::key_to_filename(const std::string &p_key) const {
    return sha256_hex(p_key) + ".cache";
}

void RebuildableCache::evict_for(uint64_t p_needed, std::vector<std::string> &r_evicted) {
    while (used_bytes_ + p_needed > budget_bytes_) {
        auto best = entries_.end();
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            if (it->pinned) continue;
            if (best == entries_.end() || it->order < best->order) {
                best = it;
            }
        }
        if (best == entries_.end()) break;
        std::error_code ec;
        fs::remove(root_ / key_to_filename(best->key), ec);
        used_bytes_ -= best->bytes;
        r_evicted.push_back(best->key);
        entries_.erase(best);
    }
}

bool RebuildableCache::put(const std::string &p_key, std::string_view p_bytes, bool p_pinned,
        std::vector<std::string> &r_evicted, std::string &r_error) {
    r_evicted.clear();
    if (p_key.empty()) {
        r_error = "缓存键不能为空";
        return false;
    }
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        if (it->key == p_key) {
            used_bytes_ -= it->bytes;
            entries_.erase(it);
            break;
        }
    }
    const uint64_t sz = static_cast<uint64_t>(p_bytes.size());
    evict_for(sz, r_evicted);
    const fs::path dst = root_ / key_to_filename(p_key);
    if (!write_raw_file(dst, p_bytes, r_error)) return false;
    entries_.push_back(Entry{ p_key, sz, next_order_++, p_pinned });
    used_bytes_ += sz;
    return true;
}

bool RebuildableCache::get(const std::string &p_key, std::string &r_bytes) const {
    const fs::path src = root_ / key_to_filename(p_key);
    std::ifstream ifs(src, std::ios::binary);
    if (!ifs) return false;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    r_bytes = oss.str();
    return true;
}

void RebuildableCache::set_pinned(const std::string &p_key, bool p_pinned) {
    for (auto &e : entries_) {
        if (e.key == p_key) {
            e.pinned = p_pinned;
            return;
        }
    }
}

void RebuildableCache::clear() {
    std::error_code ec;
    fs::remove_all(root_, ec);
    fs::create_directories(root_, ec);
    entries_.clear();
    used_bytes_ = 0;
}

bool directory_tree_sha256(const fs::path &p_dir, std::string &r_hex, std::string &r_error) {
    std::error_code ec;
    if (!fs::exists(p_dir, ec) || !fs::is_directory(p_dir, ec)) {
        r_error = "目录不存在: " + p_dir.u8string();
        return false;
    }
    std::vector<fs::path> files;
    for (const auto &entry : fs::recursive_directory_iterator(p_dir, ec)) {
        if (ec) {
            r_error = "遍历目录失败: " + ec.message();
            return false;
        }
        if (entry.is_regular_file(ec)) {
            files.push_back(entry.path());
        }
    }
    std::vector<std::pair<std::string, fs::path>> sorted;
    sorted.reserve(files.size());
    for (const auto &fp : files) {
        sorted.push_back({ fp.lexically_relative(p_dir).generic_u8string(), fp });
    }
    std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) { return a.first < b.first; });

    std::string acc;
    for (const auto &item : sorted) {
        std::string fhex;
        if (!sha256_file(item.second, fhex, r_error)) return false;
        const uint64_t sz = fs::file_size(item.second, ec);
        acc += item.first + "\t" + std::to_string(sz) + "\t" + fhex + "\n";
    }
    r_hex = sha256_hex(acc);
    return true;
}

} // namespace zhouzhu::world_data
