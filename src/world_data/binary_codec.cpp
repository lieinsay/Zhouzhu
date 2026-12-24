#include "world_data/binary_codec.h"

#include <array>
#include <cmath>
#include <cstring>

#include "world_data/crypto_json.h"

namespace zhouzhu::world_data {

namespace {

constexpr std::array<uint32_t, 256> make_crc32_table() noexcept {
    std::array<uint32_t, 256> table{};
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int j = 0; j < 8; ++j) {
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        table[i] = c;
    }
    return table;
}

constexpr auto kCrc32Table = make_crc32_table();

template <typename UInt>
void put_le(std::string &buf, UInt v) {
    for (size_t i = 0; i < sizeof(UInt); ++i) {
        buf.push_back(static_cast<char>((v >> (i * 8u)) & static_cast<UInt>(0xFFu)));
    }
}

template <typename UInt>
bool get_le(std::string_view data, size_t &pos, UInt &out) noexcept {
    if (sizeof(UInt) > data.size() - pos) return false;
    UInt v = 0;
    for (size_t i = 0; i < sizeof(UInt); ++i) {
        v |= static_cast<UInt>(static_cast<unsigned char>(data[pos + i])) << (i * 8u);
    }
    pos += sizeof(UInt);
    out = v;
    return true;
}

} // namespace

uint32_t crc32_ieee(std::string_view p_data) noexcept {
    uint32_t crc = 0xFFFFFFFFu;
    for (unsigned char b : p_data) {
        crc = kCrc32Table[(crc ^ b) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

// ---------------------------------------------------------------- BinaryWriter

void BinaryWriter::write_header(const char p_magic[4], uint32_t p_version, uint32_t p_flags) {
    raw(p_magic, 4);
    u32(p_version);
    u32(p_flags);
}

void BinaryWriter::raw(const void *p_src, size_t p_len) {
    if (p_len == 0) return;
    buf_.append(static_cast<const char *>(p_src), p_len);
}

void BinaryWriter::u8(uint8_t p_v) { buf_.push_back(static_cast<char>(p_v)); }
void BinaryWriter::i8(int8_t p_v) { buf_.push_back(static_cast<char>(static_cast<uint8_t>(p_v))); }
void BinaryWriter::b8(bool p_v) { u8(p_v ? 1u : 0u); }
void BinaryWriter::u16(uint16_t p_v) { put_le<uint16_t>(buf_, p_v); }
void BinaryWriter::i16(int16_t p_v) { put_le<uint16_t>(buf_, static_cast<uint16_t>(p_v)); }
void BinaryWriter::u32(uint32_t p_v) { put_le<uint32_t>(buf_, p_v); }
void BinaryWriter::i32(int32_t p_v) { put_le<uint32_t>(buf_, static_cast<uint32_t>(p_v)); }
void BinaryWriter::u64(uint64_t p_v) { put_le<uint64_t>(buf_, p_v); }
void BinaryWriter::i64(int64_t p_v) { put_le<uint64_t>(buf_, static_cast<uint64_t>(p_v)); }

void BinaryWriter::f32(float p_v) {
    uint32_t bits = 0;
    static_assert(sizeof(bits) == sizeof(p_v));
    std::memcpy(&bits, &p_v, sizeof(bits));
    u32(bits);
}

void BinaryWriter::f64(double p_v) {
    u64(double_to_bits(p_v));
}

bool BinaryWriter::f64_finite(double p_v) {
    if (!std::isfinite(p_v)) return false;
    f64(p_v);
    return true;
}

bool BinaryWriter::bytes(std::string_view p_data, size_t p_max_bytes) {
    if (p_data.size() > p_max_bytes || p_data.size() > 0xFFFFFFFFull) return false;
    u32(static_cast<uint32_t>(p_data.size()));
    raw(p_data.data(), p_data.size());
    return true;
}

bool BinaryWriter::str(std::string_view p_text, size_t p_max_bytes) {
    return bytes(p_text, p_max_bytes);
}

uint32_t BinaryWriter::append_crc32() {
    const uint32_t crc = crc32_ieee(buf_);
    u32(crc);
    return crc;
}

// ---------------------------------------------------------------- BinaryReader

bool BinaryReader::verify_trailing_crc32(std::string &r_error) {
    if (data_.size() < pos_ + 4u) {
        r_error = "二进制块长度不足，缺少尾部 CRC32 校验值";
        return false;
    }
    const size_t payload_end = data_.size() - 4u;
    size_t tail_pos = payload_end;
    uint32_t stored = 0;
    if (!get_le<uint32_t>(data_, tail_pos, stored)) {
        r_error = "读取尾部 CRC32 失败";
        return false;
    }
    const uint32_t actual = crc32_ieee(data_.substr(0, payload_end));
    if (actual != stored) {
        r_error = "二进制块 CRC32 校验失败";
        return false;
    }
    data_ = data_.substr(0, payload_end);
    return true;
}

bool BinaryReader::read_header(const char p_expected_magic[4], BinaryHeader &r_hdr, std::string &r_error) {
    BinaryHeader h;
    if (!raw(h.magic, 4) || !u32(h.format_version) || !u32(h.flags)) {
        r_error = "二进制头部长度不足或截断";
        return false;
    }
    if (std::memcmp(h.magic, p_expected_magic, 4) != 0) {
        r_error = "二进制头部魔数不匹配";
        return false;
    }
    r_hdr = h;
    return true;
}

bool BinaryReader::raw(void *r_dst, size_t p_len) noexcept {
    if (p_len > data_.size() - pos_) return false;
    if (p_len > 0) {
        std::memcpy(r_dst, data_.data() + pos_, p_len);
        pos_ += p_len;
    }
    return true;
}

bool BinaryReader::u8(uint8_t &r_v) noexcept {
    if (pos_ >= data_.size()) return false;
    r_v = static_cast<uint8_t>(static_cast<unsigned char>(data_[pos_++]));
    return true;
}

bool BinaryReader::i8(int8_t &r_v) noexcept {
    uint8_t b = 0;
    if (!u8(b)) return false;
    r_v = static_cast<int8_t>(b);
    return true;
}

bool BinaryReader::b8(bool &r_v) noexcept {
    uint8_t b = 0;
    if (!u8(b) || b > 1u) return false;
    r_v = (b != 0u);
    return true;
}

bool BinaryReader::u16(uint16_t &r_v) noexcept { return get_le<uint16_t>(data_, pos_, r_v); }

bool BinaryReader::i16(int16_t &r_v) noexcept {
    uint16_t v = 0;
    if (!u16(v)) return false;
    r_v = static_cast<int16_t>(v);
    return true;
}

bool BinaryReader::u32(uint32_t &r_v) noexcept { return get_le<uint32_t>(data_, pos_, r_v); }

bool BinaryReader::i32(int32_t &r_v) noexcept {
    uint32_t v = 0;
    if (!u32(v)) return false;
    r_v = static_cast<int32_t>(v);
    return true;
}

bool BinaryReader::u64(uint64_t &r_v) noexcept { return get_le<uint64_t>(data_, pos_, r_v); }

bool BinaryReader::i64(int64_t &r_v) noexcept {
    uint64_t v = 0;
    if (!u64(v)) return false;
    r_v = static_cast<int64_t>(v);
    return true;
}

bool BinaryReader::f32(float &r_v) noexcept {
    uint32_t bits = 0;
    if (!u32(bits)) return false;
    std::memcpy(&r_v, &bits, sizeof(r_v));
    return true;
}

bool BinaryReader::f64(double &r_v) noexcept {
    uint64_t bits = 0;
    if (!u64(bits)) return false;
    r_v = bits_to_double(bits);
    return true;
}

bool BinaryReader::f64_finite(double &r_v, std::string &r_error) {
    double v = 0.0;
    if (!f64(v)) {
        r_error = "读取 f64 越界";
        return false;
    }
    if (!std::isfinite(v)) {
        r_error = "拒绝非有限浮点数 (NaN/Inf)";
        return false;
    }
    r_v = v;
    return true;
}

bool BinaryReader::bytes(std::string &r_out, size_t p_max_bytes) {
    uint32_t len = 0;
    if (!u32(len)) return false;
    if (len > p_max_bytes || len > remaining()) return false;
    r_out.assign(data_.data() + pos_, len);
    pos_ += len;
    return true;
}

bool BinaryReader::str(std::string &r_out, size_t p_max_bytes) {
    return bytes(r_out, p_max_bytes);
}

bool BinaryReader::expect_eof(std::string &r_error) const {
    if (!eof()) {
        r_error = "二进制块尾部存在未解析的多余字节，剩余=" + std::to_string(remaining());
        return false;
    }
    return true;
}

} // namespace zhouzhu::world_data
