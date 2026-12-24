#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace zhouzhu::world_data {

constexpr size_t kDefaultMaxBlockBytes = 64u << 20; // 64 MiB 默认防畸形分配上限

// 标准 IEEE 802.3 CRC32（多项式 0xEDB88320）。
uint32_t crc32_ieee(std::string_view p_data) noexcept;

// 通用二进制块头部：4 字节魔数 + 格式版本 + 预留标志位（小端）。
struct BinaryHeader {
    char magic[4] = { 0, 0, 0, 0 };
    uint32_t format_version = 1;
    uint32_t flags = 0;
};

// 通用纯 C++17 小端二进制写入器（支持原生含 '\0' 字节流，零 JSON 转义）。
class BinaryWriter {
    std::string buf_;

public:
    void reserve(size_t p_bytes) { buf_.reserve(p_bytes); }
    std::string_view view() const noexcept { return buf_; }
    size_t size() const noexcept { return buf_.size(); }
    std::string take() noexcept { return std::move(buf_); }

    void write_header(const char p_magic[4], uint32_t p_version, uint32_t p_flags = 0);

    void raw(const void *p_src, size_t p_len);
    void u8(uint8_t p_v);
    void i8(int8_t p_v);
    void b8(bool p_v);
    void u16(uint16_t p_v);
    void i16(int16_t p_v);
    void u32(uint32_t p_v);
    void i32(int32_t p_v);
    void u64(uint64_t p_v);
    void i64(int64_t p_v);
    void f32(float p_v);
    // IEEE 754 double 按精确 64 位小端写入，保证 0 ULP 往返。
    void f64(double p_v);
    bool f64_finite(double p_v);

    // 变长字节流与 UTF-8 字符串（u32 长度 + 原字节）。
    bool bytes(std::string_view p_data, size_t p_max_bytes = kDefaultMaxBlockBytes);
    bool str(std::string_view p_text, size_t p_max_bytes = kDefaultMaxBlockBytes);

    // 计算当前已有全部字节的 IEEE CRC32 并追加到末尾。
    uint32_t append_crc32();
};

// 通用纯 C++17 小端二进制读取器（严格边界检查，防越界与畸形长度）。
class BinaryReader {
    std::string_view data_;
    size_t pos_ = 0;

public:
    explicit BinaryReader(std::string_view p_data) noexcept : data_(p_data) {}

    size_t remaining() const noexcept { return data_.size() - pos_; }
    bool eof() const noexcept { return pos_ >= data_.size(); }
    size_t position() const noexcept { return pos_; }

    // 核对末尾 4 字节 IEEE CRC32，校验通过后缩减可读区间以排除校验尾。
    bool verify_trailing_crc32(std::string &r_error);
    bool read_header(const char p_expected_magic[4], BinaryHeader &r_hdr, std::string &r_error);

    bool raw(void *r_dst, size_t p_len) noexcept;
    bool u8(uint8_t &r_v) noexcept;
    bool i8(int8_t &r_v) noexcept;
    bool b8(bool &r_v) noexcept;
    bool u16(uint16_t &r_v) noexcept;
    bool i16(int16_t &r_v) noexcept;
    bool u32(uint32_t &r_v) noexcept;
    bool i32(int32_t &r_v) noexcept;
    bool u64(uint64_t &r_v) noexcept;
    bool i64(int64_t &r_v) noexcept;
    bool f32(float &r_v) noexcept;
    bool f64(double &r_v) noexcept;
    bool f64_finite(double &r_v, std::string &r_error);

    bool bytes(std::string &r_out, size_t p_max_bytes = kDefaultMaxBlockBytes);
    bool str(std::string &r_out, size_t p_max_bytes = kDefaultMaxBlockBytes);
    bool expect_eof(std::string &r_error) const;
};

} // namespace zhouzhu::world_data
