#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace zhouzhu::world_data {

// 标准 FIPS 180-4 SHA-256，返回 64 位小写十六进制摘要。
std::string sha256_hex(std::string_view p_data);
// 只读计算文件 SHA-256。
bool sha256_file(const std::filesystem::path &p_path, std::string &r_hex, std::string &r_error);

std::string bytes_to_hex(std::string_view p_bytes);
bool hex_to_bytes(std::string_view p_hex, std::string &r_bytes, std::string &r_error);

// double 与 IEEE 754 uint64 位模式无损互转（保证 0 ULP 往返）。
uint64_t double_to_bits(double p_v) noexcept;
double bits_to_double(uint64_t p_bits) noexcept;

// 轻量严格 JSON 值：对象使用 std::map 保证序列化键顺序确定性。
struct JsonValue {
    enum class Kind : uint8_t {
        Null = 0,
        Bool,
        Int64,
        Double,
        String,
        Array,
        Object,
    };

    Kind kind = Kind::Null;
    bool bool_val = false;
    int64_t int_val = 0;
    double double_val = 0.0;
    std::string string_val;
    std::vector<JsonValue> array_val;
    std::map<std::string, JsonValue> object_val;

    static JsonValue make_null() { return JsonValue{}; }
    static JsonValue make_bool(bool p_v);
    static JsonValue make_int(int64_t p_v);
    static JsonValue make_double(double p_v);
    static JsonValue make_string(std::string p_v);
    static JsonValue make_array(std::vector<JsonValue> p_v = {});
    static JsonValue make_object(std::map<std::string, JsonValue> p_v = {});

    bool is_null() const noexcept { return kind == Kind::Null; }
    bool is_bool() const noexcept { return kind == Kind::Bool; }
    bool is_int() const noexcept { return kind == Kind::Int64; }
    bool is_number() const noexcept { return kind == Kind::Int64 || kind == Kind::Double; }
    bool is_string() const noexcept { return kind == Kind::String; }
    bool is_array() const noexcept { return kind == Kind::Array; }
    bool is_object() const noexcept { return kind == Kind::Object; }

    double as_double(double p_fallback = 0.0) const noexcept;
    const JsonValue *find(const std::string &p_key) const noexcept;
    JsonValue &operator[](const std::string &p_key);

    bool get_string(const std::string &p_key, std::string &r_out) const;
    bool get_i64(const std::string &p_key, int64_t &r_out) const;
    bool get_u64(const std::string &p_key, uint64_t &r_out) const;
    bool get_i32(const std::string &p_key, int32_t &r_out) const;
    bool get_u32(const std::string &p_key, uint32_t &r_out) const;
    bool get_bool(const std::string &p_key, bool &r_out) const;
    bool get_double(const std::string &p_key, double &r_out) const;
};

// 严格解析 JSON：带行/列错误定位，拒绝尾随垃圾与 NaN/Inf。
bool parse_json(std::string_view p_text, JsonValue &r_out, std::string &r_error);
// 确定性序列化 JSON：UTF-8 原样安全转义，拒绝 NaN/Inf。
std::string dump_json(const JsonValue &p_val, bool p_pretty = false);

// 便捷工具：将 uint64 / int64 写入 JSON 无损十进制或位模式。
std::string u64_to_hex(uint64_t p_v);
bool hex_to_u64(std::string_view p_hex, uint64_t &r_v);

} // namespace zhouzhu::world_data
