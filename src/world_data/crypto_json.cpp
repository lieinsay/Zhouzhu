#include "world_data/crypto_json.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>

namespace zhouzhu::world_data {

namespace {

// ---------------------------------------------------------------- SHA-256 (FIPS 180-4)

constexpr std::array<uint32_t, 64> K256 = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

inline uint32_t rotr(uint32_t x, uint32_t n) noexcept {
    return (x >> n) | (x << (32u - n));
}

struct Sha256Ctx {
    uint32_t h[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    uint8_t buf[64] = {};
    size_t buf_len = 0;
    uint64_t total_bytes = 0;

    void compress(const uint8_t block[64]) noexcept {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (uint32_t(block[i * 4]) << 24) | (uint32_t(block[i * 4 + 1]) << 16) |
                    (uint32_t(block[i * 4 + 2]) << 8) | uint32_t(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = hh + S1 + ch + K256[i] + w[i];
            const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t temp2 = S0 + maj;
            hh = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    }

    void update(const uint8_t *data, size_t len) noexcept {
        total_bytes += len;
        while (len > 0) {
            const size_t take = std::min(len, size_t(64) - buf_len);
            std::memcpy(buf + buf_len, data, take);
            buf_len += take;
            data += take;
            len -= take;
            if (buf_len == 64) {
                compress(buf);
                buf_len = 0;
            }
        }
    }

    std::string finish_hex() noexcept {
        const uint64_t bit_len = total_bytes * 8ull;
        const uint8_t pad = 0x80u;
        update(&pad, 1);
        const uint8_t zero = 0u;
        while (buf_len != 56) {
            update(&zero, 1);
        }
        uint8_t len_bytes[8];
        for (int i = 0; i < 8; ++i) {
            len_bytes[7 - i] = static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFFu);
        }
        // 不再累加 total_bytes
        std::memcpy(buf + 56, len_bytes, 8);
        compress(buf);

        static constexpr char HEX[] = "0123456789abcdef";
        std::string out(64, '0');
        for (int i = 0; i < 8; ++i) {
            for (int j = 0; j < 4; ++j) {
                const uint8_t b = static_cast<uint8_t>((h[i] >> ((3 - j) * 8)) & 0xFFu);
                out[(i * 4 + j) * 2] = HEX[(b >> 4) & 0xFu];
                out[(i * 4 + j) * 2 + 1] = HEX[b & 0xFu];
            }
        }
        return out;
    }
};

// ---------------------------------------------------------------- JSON 解析器

void append_utf8(std::string &out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

class JsonParser {
    std::string_view s;
    size_t pos = 0;
    size_t line = 1;
    size_t col = 1;
    int depth = 0;

    static constexpr int MAX_DEPTH = 128;

    char peek() const noexcept { return pos < s.size() ? s[pos] : '\0'; }
    char get() noexcept {
        if (pos >= s.size()) return '\0';
        const char ch = s[pos++];
        if (ch == '\n') {
            ++line;
            col = 1;
        } else {
            ++col;
        }
        return ch;
    }

    void skip_ws() noexcept {
        while (pos < s.size()) {
            const unsigned char c = static_cast<unsigned char>(s[pos]);
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                get();
            } else {
                break;
            }
        }
    }

    bool fail(std::string &err, const std::string &msg) const {
        err = "JSON 第 " + std::to_string(line) + " 行第 " + std::to_string(col) + " 列：" + msg;
        return false;
    }

    bool parse_hex4(uint32_t &out, std::string &err) {
        if (pos + 4 > s.size()) return fail(err, "\\u 转义长度不足");
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = get();
            v <<= 4;
            if (c >= '0' && c <= '9') v |= uint32_t(c - '0');
            else if (c >= 'a' && c <= 'f') v |= uint32_t(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= uint32_t(c - 'A' + 10);
            else return fail(err, "\\u 转义包含非法十六进制字符");
        }
        out = v;
        return true;
    }

    bool parse_string(std::string &out, std::string &err) {
        if (get() != '"') return fail(err, "期望引号开始字符串");
        out.clear();
        while (pos < s.size()) {
            const char c = get();
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20u) return fail(err, "字符串包含未转义控制字符");
            if (c == '\\') {
                if (pos >= s.size()) return fail(err, "不完整的转义序列");
                const char e = get();
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!parse_hex4(cp, err)) return false;
                        if (cp >= 0xD800u && cp <= 0xDBFFu) {
                            if (pos + 2 > s.size() || s[pos] != '\\' || s[pos + 1] != 'u') {
                                return fail(err, "高代理项缺少配对低代理项");
                            }
                            get();
                            get();
                            uint32_t low = 0;
                            if (!parse_hex4(low, err)) return false;
                            if (low < 0xDC00u || low > 0xDFFFu) return fail(err, "低代理项超出范围");
                            cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                        } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                            return fail(err, "孤立的低代理项");
                        }
                        append_utf8(out, cp);
                        break;
                    }
                    default:
                        return fail(err, std::string("不支持的转义字符 \\") + e);
                }
            } else {
                out.push_back(c);
            }
        }
        return fail(err, "字符串未闭合");
    }

    bool parse_number(JsonValue &out, std::string &err) {
        const size_t start = pos;
        if (peek() == '-') get();
        if (pos >= s.size()) return fail(err, "数字不完整");
        if (peek() == '0') {
            get();
        } else if (peek() >= '1' && peek() <= '9') {
            while (pos < s.size() && peek() >= '0' && peek() <= '9') get();
        } else {
            return fail(err, "非法数字格式");
        }
        bool is_float = false;
        if (peek() == '.') {
            is_float = true;
            get();
            if (!(peek() >= '0' && peek() <= '9')) return fail(err, "小数点后缺少数字");
            while (pos < s.size() && peek() >= '0' && peek() <= '9') get();
        }
        if (peek() == 'e' || peek() == 'E') {
            is_float = true;
            get();
            if (peek() == '+' || peek() == '-') get();
            if (!(peek() >= '0' && peek() <= '9')) return fail(err, "指数部分缺少数字");
            while (pos < s.size() && peek() >= '0' && peek() <= '9') get();
        }
        const std::string_view token = s.substr(start, pos - start);
        if (!is_float) {
            int64_t iv = 0;
            const auto res = std::from_chars(token.data(), token.data() + token.size(), iv);
            if (res.ec == std::errc{} && res.ptr == token.data() + token.size()) {
                out = JsonValue::make_int(iv);
                return true;
            }
        }
        std::string tmp(token);
        char *endptr = nullptr;
        const double dv = std::strtod(tmp.c_str(), &endptr);
        if (endptr != tmp.c_str() + tmp.size() || !std::isfinite(dv)) {
            return fail(err, "数值溢出或非法（拒绝 NaN/Inf）");
        }
        out = JsonValue::make_double(dv);
        return true;
    }

    bool parse_array(JsonValue &out, std::string &err) {
        if (++depth > MAX_DEPTH) return fail(err, "嵌套层级超过上限");
        get(); // '['
        out = JsonValue::make_array();
        skip_ws();
        if (peek() == ']') {
            get();
            --depth;
            return true;
        }
        while (true) {
            skip_ws();
            JsonValue elem;
            if (!parse_value(elem, err)) return false;
            out.array_val.push_back(std::move(elem));
            skip_ws();
            if (peek() == ',') {
                get();
                continue;
            }
            if (peek() == ']') {
                get();
                --depth;
                return true;
            }
            return fail(err, "数组期望 ',' 或 ']'");
        }
    }

    bool parse_object(JsonValue &out, std::string &err) {
        if (++depth > MAX_DEPTH) return fail(err, "嵌套层级超过上限");
        get(); // '{'
        out = JsonValue::make_object();
        skip_ws();
        if (peek() == '}') {
            get();
            --depth;
            return true;
        }
        while (true) {
            skip_ws();
            std::string key;
            if (!parse_string(key, err)) return false;
            skip_ws();
            if (get() != ':') return fail(err, "对象键后期望 ':'");
            skip_ws();
            JsonValue val;
            if (!parse_value(val, err)) return false;
            out.object_val[std::move(key)] = std::move(val);
            skip_ws();
            if (peek() == ',') {
                get();
                continue;
            }
            if (peek() == '}') {
                get();
                --depth;
                return true;
            }
            return fail(err, "对象期望 ',' 或 '}'");
        }
    }

    bool match_literal(std::string_view lit) noexcept {
        if (s.substr(pos, lit.size()) != lit) return false;
        for (size_t i = 0; i < lit.size(); ++i) get();
        return true;
    }

public:
    explicit JsonParser(std::string_view p_s) noexcept : s(p_s) {}

    bool parse_value(JsonValue &out, std::string &err) {
        skip_ws();
        if (pos >= s.size()) return fail(err, "意外的文件结束");
        const char c = peek();
        if (c == '{') return parse_object(out, err);
        if (c == '[') return parse_array(out, err);
        if (c == '"') {
            std::string str;
            if (!parse_string(str, err)) return false;
            out = JsonValue::make_string(std::move(str));
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number(out, err);
        if (match_literal("true")) {
            out = JsonValue::make_bool(true);
            return true;
        }
        if (match_literal("false")) {
            out = JsonValue::make_bool(false);
            return true;
        }
        if (match_literal("null")) {
            out = JsonValue::make_null();
            return true;
        }
        return fail(err, std::string("非法字符 '") + c + "'");
    }

    bool parse_root(JsonValue &out, std::string &err) {
        // 允许可选 UTF-8 BOM
        if (s.size() >= 3 && static_cast<unsigned char>(s[0]) == 0xEF &&
                static_cast<unsigned char>(s[1]) == 0xBB && static_cast<unsigned char>(s[2]) == 0xBF) {
            pos = 3;
        }
        if (!parse_value(out, err)) return false;
        skip_ws();
        if (pos != s.size()) return fail(err, "JSON 根节点后存在多余内容");
        return true;
    }
};

void write_json_string(std::string &out, std::string_view s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20u) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

void write_indent(std::string &out, int level) {
    out.append(static_cast<size_t>(level) * 2u, ' ');
}

void dump_impl(std::string &out, const JsonValue &v, bool pretty, int indent) {
    switch (v.kind) {
        case JsonValue::Kind::Null:
            out += "null";
            return;
        case JsonValue::Kind::Bool:
            out += v.bool_val ? "true" : "false";
            return;
        case JsonValue::Kind::Int64:
            out += std::to_string(v.int_val);
            return;
        case JsonValue::Kind::Double: {
            if (!std::isfinite(v.double_val)) {
                out += "null";
                return;
            }
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.17g", v.double_val);
            out += buf;
            return;
        }
        case JsonValue::Kind::String:
            write_json_string(out, v.string_val);
            return;
        case JsonValue::Kind::Array: {
            out.push_back('[');
            if (!v.array_val.empty()) {
                if (pretty) out.push_back('\n');
                for (size_t i = 0; i < v.array_val.size(); ++i) {
                    if (pretty) write_indent(out, indent + 1);
                    dump_impl(out, v.array_val[i], pretty, indent + 1);
                    if (i + 1 < v.array_val.size()) out.push_back(',');
                    if (pretty) out.push_back('\n');
                }
                if (pretty) write_indent(out, indent);
            }
            out.push_back(']');
            return;
        }
        case JsonValue::Kind::Object: {
            out.push_back('{');
            if (!v.object_val.empty()) {
                if (pretty) out.push_back('\n');
                size_t i = 0;
                for (const auto &kv : v.object_val) {
                    if (pretty) write_indent(out, indent + 1);
                    write_json_string(out, kv.first);
                    out += pretty ? ": " : ":";
                    dump_impl(out, kv.second, pretty, indent + 1);
                    if (++i < v.object_val.size()) out.push_back(',');
                    if (pretty) out.push_back('\n');
                }
                if (pretty) write_indent(out, indent);
            }
            out.push_back('}');
            return;
        }
    }
}

} // namespace

std::string sha256_hex(std::string_view p_data) {
    Sha256Ctx ctx;
    if (!p_data.empty()) {
        ctx.update(reinterpret_cast<const uint8_t *>(p_data.data()), p_data.size());
    }
    return ctx.finish_hex();
}

bool sha256_file(const std::filesystem::path &p_path, std::string &r_hex, std::string &r_error) {
    std::ifstream ifs(p_path, std::ios::binary);
    if (!ifs) {
        r_error = "无法只读打开文件以计算 SHA-256: " + p_path.u8string();
        return false;
    }
    Sha256Ctx ctx;
    std::array<char, 65536> buf{};
    while (ifs) {
        ifs.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize n = ifs.gcount();
        if (n > 0) {
            ctx.update(reinterpret_cast<const uint8_t *>(buf.data()), static_cast<size_t>(n));
        }
    }
    if (!ifs.eof()) {
        r_error = "读取文件失败: " + p_path.u8string();
        return false;
    }
    r_hex = ctx.finish_hex();
    return true;
}

std::string bytes_to_hex(std::string_view p_bytes) {
    static constexpr char HEX[] = "0123456789abcdef";
    std::string out;
    out.reserve(p_bytes.size() * 2u);
    for (unsigned char b : p_bytes) {
        out.push_back(HEX[(b >> 4) & 0xFu]);
        out.push_back(HEX[b & 0xFu]);
    }
    return out;
}

bool hex_to_bytes(std::string_view p_hex, std::string &r_bytes, std::string &r_error) {
    if ((p_hex.size() & 1u) != 0u) {
        r_error = "十六进制串长度必须为偶数";
        return false;
    }
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(p_hex.size() / 2u);
    for (size_t i = 0; i < p_hex.size(); i += 2) {
        const int hi = nibble(p_hex[i]);
        const int lo = nibble(p_hex[i + 1]);
        if (hi < 0 || lo < 0) {
            r_error = "十六进制串包含非法字符";
            return false;
        }
        out.push_back(static_cast<char>((hi << 4) | lo));
    }
    r_bytes = std::move(out);
    return true;
}

uint64_t double_to_bits(double p_v) noexcept {
    uint64_t bits = 0;
    static_assert(sizeof(bits) == sizeof(p_v));
    std::memcpy(&bits, &p_v, sizeof(bits));
    return bits;
}

double bits_to_double(uint64_t p_bits) noexcept {
    double v = 0.0;
    std::memcpy(&v, &p_bits, sizeof(v));
    return v;
}

std::string u64_to_hex(uint64_t p_v) {
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(p_v));
    return buf;
}

bool hex_to_u64(std::string_view p_hex, uint64_t &r_v) {
    if (p_hex.empty() || p_hex.size() > 16) return false;
    uint64_t out = 0;
    for (char c : p_hex) {
        out <<= 4;
        if (c >= '0' && c <= '9') out |= uint64_t(c - '0');
        else if (c >= 'a' && c <= 'f') out |= uint64_t(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') out |= uint64_t(c - 'A' + 10);
        else return false;
    }
    r_v = out;
    return true;
}

JsonValue JsonValue::make_bool(bool p_v) {
    JsonValue j;
    j.kind = Kind::Bool;
    j.bool_val = p_v;
    return j;
}
JsonValue JsonValue::make_int(int64_t p_v) {
    JsonValue j;
    j.kind = Kind::Int64;
    j.int_val = p_v;
    return j;
}
JsonValue JsonValue::make_double(double p_v) {
    JsonValue j;
    j.kind = Kind::Double;
    j.double_val = p_v;
    return j;
}
JsonValue JsonValue::make_string(std::string p_v) {
    JsonValue j;
    j.kind = Kind::String;
    j.string_val = std::move(p_v);
    return j;
}
JsonValue JsonValue::make_array(std::vector<JsonValue> p_v) {
    JsonValue j;
    j.kind = Kind::Array;
    j.array_val = std::move(p_v);
    return j;
}
JsonValue JsonValue::make_object(std::map<std::string, JsonValue> p_v) {
    JsonValue j;
    j.kind = Kind::Object;
    j.object_val = std::move(p_v);
    return j;
}

double JsonValue::as_double(double p_fallback) const noexcept {
    if (kind == Kind::Double) return double_val;
    if (kind == Kind::Int64) return static_cast<double>(int_val);
    return p_fallback;
}

const JsonValue *JsonValue::find(const std::string &p_key) const noexcept {
    if (kind != Kind::Object) return nullptr;
    auto it = object_val.find(p_key);
    return it == object_val.end() ? nullptr : &it->second;
}

JsonValue &JsonValue::operator[](const std::string &p_key) {
    if (kind != Kind::Object) {
        kind = Kind::Object;
        object_val.clear();
    }
    return object_val[p_key];
}

bool JsonValue::get_string(const std::string &p_key, std::string &r_out) const {
    const JsonValue *v = find(p_key);
    if (!v || !v->is_string()) return false;
    r_out = v->string_val;
    return true;
}

bool JsonValue::get_i64(const std::string &p_key, int64_t &r_out) const {
    const JsonValue *v = find(p_key);
    if (!v || !v->is_int()) return false;
    r_out = v->int_val;
    return true;
}

bool JsonValue::get_u64(const std::string &p_key, uint64_t &r_out) const {
    const JsonValue *v = find(p_key);
    if (!v) return false;
    if (v->is_int() && v->int_val >= 0) {
        r_out = static_cast<uint64_t>(v->int_val);
        return true;
    }
    if (v->is_string()) {
        return hex_to_u64(v->string_val, r_out);
    }
    return false;
}

bool JsonValue::get_i32(const std::string &p_key, int32_t &r_out) const {
    int64_t tmp = 0;
    if (!get_i64(p_key, tmp)) return false;
    if (tmp < std::numeric_limits<int32_t>::min() || tmp > std::numeric_limits<int32_t>::max()) return false;
    r_out = static_cast<int32_t>(tmp);
    return true;
}

bool JsonValue::get_u32(const std::string &p_key, uint32_t &r_out) const {
    int64_t tmp = 0;
    if (!get_i64(p_key, tmp)) return false;
    if (tmp < 0 || tmp > int64_t(std::numeric_limits<uint32_t>::max())) return false;
    r_out = static_cast<uint32_t>(tmp);
    return true;
}

bool JsonValue::get_bool(const std::string &p_key, bool &r_out) const {
    const JsonValue *v = find(p_key);
    if (!v || !v->is_bool()) return false;
    r_out = v->bool_val;
    return true;
}

bool JsonValue::get_double(const std::string &p_key, double &r_out) const {
    const JsonValue *v = find(p_key);
    if (!v || !v->is_number()) return false;
    r_out = v->as_double();
    return std::isfinite(r_out);
}

bool parse_json(std::string_view p_text, JsonValue &r_out, std::string &r_error) {
    JsonParser p(p_text);
    JsonValue staging;
    if (!p.parse_root(staging, r_error)) {
        return false;
    }
    r_out = std::move(staging);
    return true;
}

std::string dump_json(const JsonValue &p_val, bool p_pretty) {
    std::string out;
    dump_impl(out, p_val, p_pretty, 0);
    return out;
}

} // namespace zhouzhu::world_data
