#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace human {

// 紧凑小端二进制读写工具（不含 Godot 头，供增量指令流与全星存档共用）。
class ByteWriter {
    std::vector<uint8_t> buf_;

public:
    void reserve(size_t p_bytes) { buf_.reserve(p_bytes); }
    const std::vector<uint8_t> &data() const noexcept { return buf_; }
    std::vector<uint8_t> take() noexcept { return std::move(buf_); }
    size_t size() const noexcept { return buf_.size(); }

    void raw(const void *p_src, size_t p_len) {
        if (p_len == 0) {
            return;
        }
        const auto *bytes = static_cast<const uint8_t *>(p_src);
        buf_.insert(buf_.end(), bytes, bytes + p_len);
    }

    void u8(uint8_t v) { buf_.push_back(v); }
    void i8(int8_t v) { buf_.push_back(static_cast<uint8_t>(v)); }
    void b8(bool v) { buf_.push_back(v ? 1u : 0u); }
    void u16(uint16_t v) { raw(&v, sizeof(v)); }
    void i16(int16_t v) { raw(&v, sizeof(v)); }
    void u32(uint32_t v) { raw(&v, sizeof(v)); }
    void i32(int32_t v) { raw(&v, sizeof(v)); }
    void u64(uint64_t v) { raw(&v, sizeof(v)); }
    void i64(int64_t v) { raw(&v, sizeof(v)); }
    void f32(float v) { raw(&v, sizeof(v)); }
    void f64(double v) { raw(&v, sizeof(v)); }

    void str(const std::string &s) {
        u32(static_cast<uint32_t>(s.size()));
        raw(s.data(), s.size());
    }
};

class ByteReader {
    const uint8_t *data_ = nullptr;
    size_t size_ = 0;
    size_t pos_ = 0;

public:
    ByteReader(const uint8_t *p_data, size_t p_size) noexcept : data_(p_data), size_(p_size) {}

    size_t remaining() const noexcept { return size_ - pos_; }
    bool eof() const noexcept { return pos_ >= size_; }

    bool raw(void *r_dst, size_t p_len) noexcept {
        if (p_len > size_ - pos_) {
            return false;
        }
        if (p_len > 0) {
            std::memcpy(r_dst, data_ + pos_, p_len);
            pos_ += p_len;
        }
        return true;
    }

    bool u8(uint8_t &r) noexcept { return raw(&r, sizeof(r)); }
    bool i8(int8_t &r) noexcept { return raw(&r, sizeof(r)); }
    bool b8(bool &r) noexcept {
        uint8_t v = 0;
        if (!u8(v) || v > 1u) {
            return false;
        }
        r = (v != 0u);
        return true;
    }
    bool u16(uint16_t &r) noexcept { return raw(&r, sizeof(r)); }
    bool i16(int16_t &r) noexcept { return raw(&r, sizeof(r)); }
    bool u32(uint32_t &r) noexcept { return raw(&r, sizeof(r)); }
    bool i32(int32_t &r) noexcept { return raw(&r, sizeof(r)); }
    bool u64(uint64_t &r) noexcept { return raw(&r, sizeof(r)); }
    bool i64(int64_t &r) noexcept { return raw(&r, sizeof(r)); }
    bool f32(float &r) noexcept { return raw(&r, sizeof(r)); }
    bool f64(double &r) noexcept { return raw(&r, sizeof(r)); }

    bool str(std::string &r, size_t p_max_len = 1u << 20) {
        uint32_t len = 0;
        if (!u32(len) || len > p_max_len || len > remaining()) {
            return false;
        }
        r.assign(reinterpret_cast<const char *>(data_ + pos_), len);
        pos_ += len;
        return true;
    }
};

} // namespace human
