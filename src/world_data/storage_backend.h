#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace zhouzhu::world_data {

// 可精准注入的持久化故障点（用于 W2 断电/截断/损坏恢复测试）。
enum class FaultPoint : uint8_t {
    None = 0,
    BeforeBlobWrite,
    TruncateBlob,
    CorruptBlobByte,
    BeforeCommitManifestWrite,
    TruncateCommitManifest,
    CorruptCommitManifest,
    BeforeCurrentPointerUpdate,
    TruncateCurrentPointer,
};

const char *fault_point_name(FaultPoint p_fp) noexcept;

struct FaultInjector {
    FaultPoint armed = FaultPoint::None;
    bool triggered = false;

    void arm(FaultPoint p_fp) noexcept {
        armed = p_fp;
        triggered = false;
    }
    void clear() noexcept {
        armed = FaultPoint::None;
        triggered = false;
    }
    bool consume(FaultPoint p_fp) noexcept {
        if (armed == p_fp && !triggered) {
            triggered = true;
            return true;
        }
        return false;
    }
};

// 纯存储后端抽象：路径一律为相对于根目录的 UTF-8 正斜杠路径，严禁越界。
class IStorageBackend {
public:
    virtual ~IStorageBackend() = default;

    virtual bool write_atomic(const std::string &p_rel, std::string_view p_bytes,
            FaultPoint p_before, FaultPoint p_truncate, FaultPoint p_corrupt, std::string &r_error) = 0;
    virtual bool read_all(const std::string &p_rel, std::string &r_bytes, std::string &r_error) const = 0;
    virtual bool exists(const std::string &p_rel) const = 0;
    virtual bool list_files(const std::string &p_rel_dir, std::vector<std::string> &r_names, std::string &r_error) const = 0;
    virtual bool remove_file(const std::string &p_rel, std::string &r_error) = 0;
    virtual bool quarantine_copy(const std::string &p_src_rel, const std::string &p_dst_rel, std::string &r_error) = 0;
    virtual bool file_size(const std::string &p_rel, uint64_t &r_size) const = 0;
};

// 本地文件系统后端（Windows 下使用 MoveFileExW 原子替换并落盘）。
class LocalFsStorage final : public IStorageBackend {
    std::filesystem::path root_;
    FaultInjector *injector_ = nullptr;

    bool resolve_safe(const std::string &p_rel, std::filesystem::path &r_abs, std::string &r_error) const;

public:
    explicit LocalFsStorage(std::filesystem::path p_root, FaultInjector *p_injector = nullptr);

    const std::filesystem::path &root() const noexcept { return root_; }
    void set_fault_injector(FaultInjector *p_injector) noexcept { injector_ = p_injector; }

    bool write_atomic(const std::string &p_rel, std::string_view p_bytes,
            FaultPoint p_before, FaultPoint p_truncate, FaultPoint p_corrupt, std::string &r_error) override;
    bool read_all(const std::string &p_rel, std::string &r_bytes, std::string &r_error) const override;
    bool exists(const std::string &p_rel) const override;
    bool list_files(const std::string &p_rel_dir, std::vector<std::string> &r_names, std::string &r_error) const override;
    bool remove_file(const std::string &p_rel, std::string &r_error) override;
    bool quarantine_copy(const std::string &p_src_rel, const std::string &p_dst_rel, std::string &r_error) override;
    bool file_size(const std::string &p_rel, uint64_t &r_size) const override;
};

// 可重建缓存（独立于权威数据：支持预算控制、pinned 保护、FIFO 淘汰与安全全清）。
class RebuildableCache {
    struct Entry {
        std::string key;
        uint64_t bytes = 0;
        uint64_t order = 0;
        bool pinned = false;
    };

    std::filesystem::path root_;
    uint64_t budget_bytes_ = 0;
    uint64_t used_bytes_ = 0;
    uint64_t next_order_ = 1;
    std::vector<Entry> entries_;

    std::string key_to_filename(const std::string &p_key) const;
    void evict_for(uint64_t p_needed, std::vector<std::string> &r_evicted);

public:
    RebuildableCache(std::filesystem::path p_root, uint64_t p_budget_bytes);

    bool put(const std::string &p_key, std::string_view p_bytes, bool p_pinned,
            std::vector<std::string> &r_evicted, std::string &r_error);
    bool get(const std::string &p_key, std::string &r_bytes) const;
    void set_pinned(const std::string &p_key, bool p_pinned);
    void clear();

    uint64_t budget_bytes() const noexcept { return budget_bytes_; }
    uint64_t used_bytes() const noexcept { return used_bytes_; }
    size_t entry_count() const noexcept { return entries_.size(); }
};

// 只读计算目录下所有文件的确定性组合 SHA-256（用于验证只读迁移/只读读档零修改）。
bool directory_tree_sha256(const std::filesystem::path &p_dir, std::string &r_hex, std::string &r_error);

} // namespace zhouzhu::world_data
