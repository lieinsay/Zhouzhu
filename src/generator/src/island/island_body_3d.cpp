#include "skyisle/island/island_body_3d.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <numeric>
#include <queue>
#include <stdexcept>
#include <utility>

#include "island_body_geometry.hpp"
#include "archive_crc.hpp"
#include "natural_water.hpp"
#include "island_body_river.hpp"
#include "island_body_banks.hpp"
#include "island_body_network.hpp"
#include "skyisle/island/island_body_survey.hpp"

namespace skyisle::island {

namespace lake_storage {
void rebuild_lake_access(ContinuousLake& lake, double fine_step, const std::function<double(double, double)>& ground, bool continuous, const ContinuousReach* outlet);
}  // namespace lake_storage


const char* subsurface_mat_name(uint8_t mat) {
    switch (mat) {
        case SUB_AIR: return "air";
        case SUB_ALLUVIUM: return "alluvium_gravel";
        case SUB_REGOLITH: return "regolith_soil";
        case SUB_TALUS: return "talus_scree";
        case SUB_LIMESTONE: return "marine_limestone";
        case SUB_MARL: return "marl_aquiclude";
        case SUB_GABBRO: return "gabbro_bedrock";
        case SUB_SERPENTINITE: return "serpentinite";
        case SUB_ORE_VEIN: return "fault_ore_vein";
        case SUB_PUMICE: return "pumice_skeleton";
        case SUB_CAVE_AIR: return "cave_void";
        case SUB_CAVE_WATER: return "underground_river";
        default: return "unknown";
    }
}

double subsurface_mat_ksat_m_day(uint8_t mat) {
    switch (mat) {
        case SUB_MARL: return 0.006;         // 低渗泥灰岩隔水夹层（天然蓄水防渗底板）
        case SUB_GABBRO: return 0.012;       // 致密坚硬辉长岩基底
        case SUB_SERPENTINITE: return 0.020; // 深部变质蛇纹岩
        case SUB_ORE_VEIN: return 0.035;     // 热液充填金属矿脉
        case SUB_REGOLITH: return 0.220;     // 风化坡积残积黏壤土（大雨超渗可积浅雨洼）
        case SUB_LIMESTONE: return 1.850;    // 海相裂隙岩溶石灰岩（强入渗，人工蓄水需防渗衬砌）
        case SUB_ALLUVIUM: return 3.200;     // 河湖冲积砂砾粉砂层
        case SUB_PUMICE: return 7.500;       // 空岛多孔浮石骨架底壳（高渗漏水）
        case SUB_TALUS: return 24.000;       // 崖脚粗角砾倒石堆（极强透水，不留积水）
        default: return 0.0;
    }
}

namespace {

using namespace body_geometry;
using namespace natural_water;

// 点到线段 [A, B] 的精确投影：返回参数 t ∈ [0,1] 及有符号法向偏移 n
inline void project_to_segment(double px, double pz, double ax, double az, double bx, double bz,
                               double& t_out, double& n_out, double& dist2_out) {
    const double vx = bx - ax, vz = bz - az;
    const double len2 = vx * vx + vz * vz;
    double t = len2 > 1e-12 ? ((px - ax) * vx + (pz - az) * vz) / len2 : 0.0;
    t = std::clamp(t, 0.0, 1.0);
    const double qx = ax + t * vx, qz = az + t * vz;
    const double dx = px - qx, dz = pz - qz;
    dist2_out = dx * dx + dz * dz;
    // 线段端盖仍按到端点的径向距离计，左岸为正。
    n_out = std::copysign(std::sqrt(dist2_out), -vz * dx + vx * dz);
    t_out = t;
}

// 河口两岸放开后，将平直槽坡向两侧扩散到半个岸宽，受现有谷地范围限制。
// 沿横断面对折线坡作移动平均，得到与内坡、未冲刷滩面相切的二次曲线。
// 以三次过渡扣除原断面圆角的水平退距，保持内侧的高程与切线不变。
double mouth_shoulder_cut(const RiverStation& st, double n, double side, double outer,
                          double ground_gradient) {
    const double span = std::min(.5 * side, outer);
    if (span <= 0. || std::abs(n) >= span) return 0.;
    const double ramp = bank_ramp(side, st.d_bf_m);
    const double offset = .5 * side * ramp;
    const double slope = st.d_max_m / (side * (1. - ramp));
    if (3. * offset >= span) return 0.;
    const double t = n / span;
    const double shoulder = slope * (.25 * span * (1. - t) * (1. - t) - offset * smoothstep3(.5 * (1. - t)));
    // 在岸肩两侧重新分配冲刷量。奇函数在等坡母床上的积分为零，端点处值与导数均为零。
    // 上限由外侧冲刷深度非负且单调收束给出，保留受陡谷壁控制的岸坡。
    const double bound = .25 * slope * (1. - 3. * offset / span);
    const double roll = 1. - std::abs(t);
    const double change = std::clamp(ground_gradient, -bound, bound) * n * roll * roll;
    const double original = n < 0. ? st.d_max_m * (1. - bank_shape(1. + n / side, ramp)) : 0.;
    // 谷壁离圆角过近时，在一个退距内平滑退回普通断面。
    const double room = smoothstep3((span - 3. * offset) / offset);
    return room * (shoulder + change - original);
}

void evaluate_channel_cross_profile(const RiverStation& st, double n_m,
                                    double hard_left, double hard_right, double endcap_side,
                                    double& bed_y_out, double& rock_bed_y_out,
                                    double& weight_out, double& alluvium_add_out, uint8_t& zone_out,
                                    double* chan_valley_w_out = nullptr) {
    const double half_w = 0.5 * st.w_bf_m;
    const double outer_blend = 0.5 * st.w_fp_m + 10.0;
    const double abs_n = std::abs(n_m);
    if (abs_n >= outer_blend) {
        weight_out = 0.0;
        bed_y_out = st.z_orig;
        rock_bed_y_out = st.z_orig;
        alluvium_add_out = 0.0;
        zone_out = 0;
        if (chan_valley_w_out) *chan_valley_w_out = 0.0;
        return;
    }

    // 漫滩基准高程 = 平岸水面（深泓底 + 最大平岸槽深）
    const double bankfull_y = st.z_thalweg + st.d_max_m;
    // 弯道偏心：asymmetry > 0 表示深泓偏向左岸（n > 0），< 0 偏向右岸（n < 0）
    const double asymmetry = st.asymmetry * endcap_side;
    const double n_thal = asymmetry * 0.56 * half_w;
    const double side_blend = 0.5 + 0.5 * endcap_side * (2.0 * smoothstep5(0.5 + n_m / (0.7 * half_w)) - 1.0);
    const double hard = hard_right + side_blend * (hard_left - hard_right);

    if (abs_n <= half_w) {
        const double side_width = half_w + (n_m < n_thal ? n_thal : -n_thal);
        const double u = std::clamp(std::abs(n_m - n_thal) / std::max(0.01, side_width), 0.0, 1.0);
        const double point_bar = (1.0 - hard) * smoothstep5(-n_m * asymmetry / 0.18);
        const double ramp = bank_ramp(side_width, st.d_bf_m);
        const double shape = bank_shape(u, ramp);
        bed_y_out = st.z_thalweg + st.d_max_m * shape;
        const double cover = std::max(0.0, st.z_thalweg - st.z_rock_bed);
        const double deposit = cover + (0.42 - cover) * shape +
                               0.38 * point_bar * st.d_bf_m * shape * (1.0 - shape);
        // 凹岸侵蚀后只保留薄覆盖，槽底与凸岸保留沉积。原生岩面低于冲刷面的地方不抬高岩面。
        const double outer = n_m > n_thal ? hard_left : hard_right;
        const double sed_thick = deposit + outer * smoothstep5(u / ramp) * (0.05 - deposit);
        rock_bed_y_out = bed_y_out - sed_thick;
        weight_out = 1.0;
        alluvium_add_out = sed_thick;
        zone_out = 1;
        if (chan_valley_w_out) *chan_valley_w_out = 2.0 - shape;
    } else {
        const double offset = abs_n - half_w;
        const double f = offset / (outer_blend - half_w);
        const double bank_grade = 0.09 + 0.29 * hard;
        const double ramp = std::max(1.0, half_w);
        const double u = std::min(1.0, offset / ramp);
        // 对平滑坡度积分，缓坡末端不会因相乘产生坡度过冲。
        bed_y_out = bankfull_y + bank_grade * (ramp * u*u*u * (1.0 - 0.5*u) + std::max(0.0, offset - ramp));
        weight_out = 1.0 - smoothstep5(f);
        alluvium_add_out = (0.42 - 0.37 * hard) * weight_out;
        rock_bed_y_out = bed_y_out - alluvium_add_out;
        zone_out = abs_n < 0.5 * st.w_fp_m ? 2 : 0;
        if (chan_valley_w_out) {
            *chan_valley_w_out = 1.0 - smoothstep5(offset / std::max(2.0, 0.35 * half_w));
        }
    }
}

// 轻量无损字节流编解码：二维 Lorenzo 二阶预测 + ZigZag Varint（压缩率高且微秒级解码）
void write_varint(std::vector<uint8_t>& out, uint64_t v) {
    while (v >= 0x80u) {
        out.push_back(uint8_t((v & 0x7Fu) | 0x80u));
        v >>= 7;
    }
    out.push_back(uint8_t(v));
}

uint64_t read_varint(const uint8_t* data, size_t size, size_t& pos) {
    uint64_t v = 0;
    int shift = 0;
    while (pos < size && shift < 64) {
        const uint8_t b = data[pos++];
        if (shift == 63 && b > 1) throw std::invalid_argument("ZIB1: varint overflow");
        v |= uint64_t(b & 0x7Fu) << shift;
        if ((b & 0x80u) == 0) return v;
        shift += 7;
    }
    throw std::invalid_argument("ZIB1: truncated varint stream");
}

void encode_field_lorenzo(std::vector<uint8_t>& buf, const std::vector<float>& field, int rows, int cols, double scale) {
    std::vector<int64_t> q(field.size());
    for (size_t i = 0; i < field.size(); ++i) q[i] = std::llround(double(field[i]) * scale);
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            const size_t k = size_t(r) * cols + c;
            int64_t pred = 0;
            if (r > 0 && c > 0) pred = q[k - 1] + q[k - cols] - q[k - cols - 1];
            else if (c > 0) pred = q[k - 1];
            else if (r > 0) pred = q[k - cols];
            const int64_t diff = q[k] - pred;
            const uint64_t zz = (uint64_t(diff) << 1) ^ uint64_t(diff >> 63);
            write_varint(buf, zz);
        }
    }
}

std::vector<float> decode_field_lorenzo(const uint8_t* data, size_t size, size_t& pos, int rows, int cols, double scale) {
    const size_t total = size_t(rows) * size_t(cols);
    std::vector<int64_t> previous(cols);
    std::vector<float> out(total);
    const double inv = 1.0 / scale;
    constexpr int64_t limit = 1'000'000'000'000LL;
    for (int r = 0; r < rows; ++r) {
        int64_t left = 0, above_left = 0;
        for (int c = 0; c < cols; ++c) {
            const uint64_t zz = read_varint(data, size, pos);
            const int64_t diff = int64_t((zz >> 1) ^ (~(zz & 1ull) + 1ull));
            if (diff < -limit || diff > limit) throw std::invalid_argument("ZIB1 定点差分越界");
            const int64_t above = previous[c];
            const int64_t value = above + left - above_left + diff;
            if (value < -limit || value > limit) throw std::invalid_argument("ZIB1 定点样本越界");
            previous[c] = left = value;
            above_left = above;
            out[size_t(r) * cols + c] = float(double(value) * inv);
        }
    }
    return out;
}

constexpr size_t zib_payload_limit = 256u * 1024u * 1024u;
constexpr size_t lzss_window = 1u << 16;
constexpr size_t lzss_min_match = 4;

// v2 groups consecutive literals and extends the match length so constant
// Lorenzo residuals can share a single reference across many grid rows.
std::vector<uint8_t> lzss_pack_blocks(const std::vector<uint8_t>& src) {
    if (src.size() > zib_payload_limit) throw std::invalid_argument("ZIB1: payload exceeds size limit");
    std::vector<uint8_t> out;
    out.reserve(src.size() / 2 + 16);
    for (int b = 0; b < 4; ++b) out.push_back(uint8_t(src.size() >> (b * 8)));
    if (src.empty()) return out;

    constexpr size_t HASH_BITS = 18;
    std::vector<int32_t> head(1u << HASH_BITS, -1);
    std::vector<int32_t> prev(lzss_window, -1);
    auto hash3 = [&](size_t i) -> uint32_t {
        const uint32_t word = src[i] | (uint32_t(src[i + 1]) << 8) | (uint32_t(src[i + 2]) << 16);
        return word * 2654435761u >> (32 - HASH_BITS);
    };
    auto find_match = [&](size_t i) {
        size_t best_len = 0, best_off = 0;
        int32_t cand = head[hash3(i)];
        const size_t max_len = std::min<size_t>(1u << 20, src.size() - i);
        for (int chain = 0; cand >= 0 && i - size_t(cand) < lzss_window && chain < 128; ++chain) {
            const size_t start = size_t(cand);
            size_t len = 0;
            while (len < max_len && src[start + len] == src[i + len]) ++len;
            if (len >= lzss_min_match && len > best_len) {
                best_len = len;
                best_off = i - start;
                if (len == max_len) break;
            }
            cand = prev[start % lzss_window];
        }
        return std::pair{best_len, best_off};
    };
    auto extend_length = [&](size_t length) {
        while (length >= 0xff) {
            out.push_back(0xff);
            length -= 0xff;
        }
        out.push_back(uint8_t(length));
    };
    size_t literal_start = 0;
    auto write_block = [&](size_t i, size_t length, size_t offset) {
        const size_t literals = i - literal_start;
        const size_t match = length ? length - lzss_min_match : 0;
        out.push_back(uint8_t((std::min<size_t>(15, literals) << 4) | std::min<size_t>(15, match)));
        if (literals >= 15) extend_length(literals - 15);
        out.insert(out.end(), src.begin() + literal_start, src.begin() + i);
        if (!length) return;
        out.push_back(uint8_t(offset));
        out.push_back(uint8_t(offset >> 8));
        if (match >= 15) extend_length(match - 15);
    };

    size_t i = 0;
    while (i + lzss_min_match <= src.size()) {
        auto [length, offset] = find_match(i);
        if (length && length < 64 && i + lzss_min_match < src.size() &&
            find_match(i + 1).first > length + 1) length = 0;
        const size_t end = i + std::max<size_t>(1, length);
        if (length) {
            write_block(i, length, offset);
            literal_start = end;
        }
        for (; i < end && i + 3 <= src.size(); ++i) {
            const uint32_t h = hash3(i);
            prev[i % lzss_window] = head[h];
            head[h] = int32_t(i);
        }
        i = end;
    }
    if (literal_start < src.size()) write_block(src.size(), 0, 0);
    return out;
}

std::vector<uint8_t> lzss_decompress(const uint8_t* data, size_t size, bool block_format) {
    if (size < 4) throw std::invalid_argument("ZIB1: compressed payload too short");
    uint32_t raw_len = 0;
    for (int b = 0; b < 4; ++b) raw_len |= uint32_t(data[b]) << (b * 8);
    const size_t max_ratio = block_format ? 256 : 9;
    if (raw_len > zib_payload_limit || (raw_len + max_ratio - 1) / max_ratio > size - 4)
        throw std::invalid_argument("ZIB1: uncompressed size exceeds limit");
    std::vector<uint8_t> out(raw_len);
    size_t pos = 4;
    size_t written = 0;
    auto copy_match = [&](size_t off, size_t len) {
        if (!off || off > written || len > raw_len - written)
            throw std::invalid_argument("ZIB1: invalid LZSS back-reference");
        uint8_t* dst = out.data() + written;
        size_t copied = std::min(off, len);
        std::memcpy(dst, dst - off, copied);
        while (copied < len) {
            const size_t count = std::min(copied, len - copied);
            std::memcpy(dst + copied, dst, count);
            copied += count;
        }
        written += len;
    };
    auto extended_length = [&](size_t length) {
        if (length != 15) return length;
        uint8_t next;
        do {
            if (pos == size) throw std::invalid_argument("ZIB1: truncated LZSS length");
            next = data[pos++];
            length += next;
            if (length > raw_len - written) throw std::invalid_argument("ZIB1: LZSS length exceeds payload");
        } while (next == 0xff);
        return length;
    };
    if (block_format) {
        while (written < raw_len) {
            if (pos == size) throw std::invalid_argument("ZIB1: truncated LZSS block");
            const uint8_t block = data[pos++];
            const size_t literals = extended_length(block >> 4);
            if (literals > size - pos || literals > raw_len - written)
                throw std::invalid_argument("ZIB1: invalid LZSS literal count");
            if (literals) std::memcpy(out.data() + written, data + pos, literals);
            written += literals;
            pos += literals;
            if (written == raw_len) {
                if (block & 15u) throw std::invalid_argument("ZIB1: invalid terminal LZSS block");
                break;
            }
            if (size - pos < 2) throw std::invalid_argument("ZIB1: truncated LZSS offset");
            const size_t off = data[pos] | (size_t(data[pos + 1]) << 8);
            pos += 2;
            copy_match(off, extended_length(block & 15u) + lzss_min_match);
        }
    } else while (written < raw_len && pos < size) {
        const uint8_t flags = data[pos++];
        for (int bit = 0; bit < 8 && written < raw_len; ++bit) {
            if (flags & (1u << bit)) {
                if (pos + 2 > size) throw std::invalid_argument("ZIB1: corrupt LZSS match token");
                const uint16_t token = uint16_t(data[pos]) | (uint16_t(data[pos + 1]) << 8);
                pos += 2;
                const size_t off = (token >> 4) + 1;
                const size_t len = (token & 0x0Fu) + 3;
                copy_match(off, len);
            } else {
                if (pos >= size) throw std::invalid_argument("ZIB1: corrupt LZSS literal");
                out[written++] = data[pos++];
            }
        }
    }
    if (written != raw_len) throw std::invalid_argument("ZIB1: decompressed byte count mismatch");
    if (pos != size) throw std::invalid_argument("ZIB1: trailing compressed bytes");
    return out;
}

template <class T>
void pod_write(std::vector<uint8_t>& buf, const T& v) {
    static_assert(std::is_trivially_copyable_v<T>);
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    buf.insert(buf.end(), p, p + sizeof(T));
}

template <class T>
T pod_read(const uint8_t* data, size_t size, size_t& pos) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (pos + sizeof(T) > size) throw std::invalid_argument("ZIB1: unexpected end of binary buffer");
    T v{};
    std::memcpy(&v, data + pos, sizeof(T));
    pos += sizeof(T);
    return v;
}

}  // namespace

#include "island_body_pages.inc"

void IslandBody3D::rebuild_spatial_index(bool keep_lake_cache) {
    const double total_w = std::max(CHUNK_SIZE_M, (cols - 1) * spacing_m);
    const double total_h = std::max(CHUNK_SIZE_M, (rows - 1) * spacing_m);
    bucket_cols = std::max(1, int(std::ceil(total_w / CHUNK_SIZE_M)) + 1);
    bucket_rows = std::max(1, int(std::ceil(total_h / CHUNK_SIZE_M)) + 1);
    buckets.assign(size_t(bucket_rows) * size_t(bucket_cols), SpatialBucket{});

    auto visit_box = [&](double x_lo, double z_lo, double x_hi, double z_hi, auto&& fn) {
        const int c0 = std::clamp(int(std::floor((x_lo - x0_m) / CHUNK_SIZE_M)), 0, bucket_cols - 1);
        const int c1 = std::clamp(int(std::floor((x_hi - x0_m) / CHUNK_SIZE_M)), 0, bucket_cols - 1);
        const int r0 = std::clamp(int(std::floor((z_lo - z0_m) / CHUNK_SIZE_M)), 0, bucket_rows - 1);
        const int r1 = std::clamp(int(std::floor((z_hi - z0_m) / CHUNK_SIZE_M)), 0, bucket_rows - 1);
        for (int r = r0; r <= r1; ++r) {
            for (int c = c0; c <= c1; ++c) {
                fn(buckets[size_t(r) * bucket_cols + c]);
            }
        }
    };

    for (size_t r = 0; r < reaches.size(); ++r) {
        const auto& st = reaches[r].stations;
        for (size_t i = 0; i + 1 < st.size(); ++i) {
            const double pad = std::max(st[i].w_fp_m, st[i + 1].w_fp_m) + 45.0;
            const int32_t code = int32_t((r << 16) | (i & 0xFFFFu));
            visit_box(std::min(st[i].x, st[i + 1].x) - pad, std::min(st[i].z, st[i + 1].z) - pad,
                      std::max(st[i].x, st[i + 1].x) + pad, std::max(st[i].z, st[i + 1].z) + pad,
                      [&](SpatialBucket& b) { b.reach_segs.push_back(code); });
        }
    }
    for (size_t l = 0; l < lakes.size(); ++l) {
        const auto& lk = lakes[l];
        visit_box(lk.west - 96.0, lk.north - 96.0, lk.east + 96.0, lk.south + 96.0,
                  [&](SpatialBucket& b) { b.lake_ids.push_back(int32_t(l)); });
        constexpr double reach = CHUNK_SIZE_M;
        for (size_t i = 0; i < lk.core_pts.size(); ++i) {
            const auto& cp = lk.core_pts[i];
            const uint64_t code = (uint64_t(l) << 32) | i;
            visit_box(cp[0] - reach, cp[1] - reach, cp[0] + reach, cp[1] + reach,
                      [&](SpatialBucket& b) { b.lake_cores.push_back(code); });
        }
    }
    for (size_t c = 0; c < cavities.size(); ++c) {
        const auto& cv = cavities[c];
        if (cv.nodes.empty()) continue;
        double xlo = 1e18, xhi = -1e18, zlo = 1e18, zhi = -1e18;
        cv.each_path([&](const auto& path) {
          for (const auto& nd : path) {
            const double r = nd.rx_m + 20.0 + (cv.kind == 1 ? nd.ry_m : 0.);
            xlo = std::min(xlo, nd.x - r); xhi = std::max(xhi, nd.x + r);
            zlo = std::min(zlo, nd.z - r); zhi = std::max(zhi, nd.z + r);
          }
        });
        visit_box(xlo, zlo, xhi, zhi, [&](SpatialBucket& b) { b.cavity_ids.push_back(int32_t(c)); });
    }
    for (size_t bi = 0; bi < breaklines.size(); ++bi) {
        const auto& pts = breaklines[bi].pts;
        for (size_t j = 0; j + 1 < pts.size(); ++j) {
            const int32_t code = int32_t((bi << 16) | (j & 0xFFFFu));
            visit_box(std::min(pts[j][0], pts[j + 1][0]) - 25.0, std::min(pts[j][2], pts[j + 1][2]) - 25.0,
                      std::max(pts[j][0], pts[j + 1][0]) + 25.0, std::max(pts[j][2], pts[j + 1][2]) + 25.0,
                      [&](SpatialBucket& b) { b.break_segs.push_back(code); });
        }
    }
    for (auto& lk : lakes) {
        if (lk.out_reach >= 0 && size_t(lk.out_reach) < reaches.size()) {
            const auto& outlet = reaches[lk.out_reach];
            if (!outlet.stations.empty()) lk.outlet_crest_s_m = outlet.stations[lake_crest_station(outlet, lk)].s_m;
        }
    }

    // 游戏按索引已有的拓扑寻湖，不为网页岸线扫描全岛实床。
    if (pages) return;
    // 用完成河槽和洞口塑形后的实床重建连通场。空间桶已登记这些局部地貌。
    const auto bed_y = [&](double x, double z) {
        return sample_surface_impl(x, z, SurfaceDetail::bed).ground_y;
    };
    for (auto& lk : lakes) {
        if (lk.core_pts.empty()) lk.core_pts.push_back({lk.cx, lk.cz});
        if (!keep_lake_cache || lk.access.head.empty()) {
            lake_storage::rebuild_lake_access(lk, std::clamp(spacing_m * .25, 1.0, 4.0), bed_y, solution_bed,
                solution_bed && size_t(lk.out_reach) < reaches.size() ? &reaches[lk.out_reach] : nullptr);
        }
        lk.shore_loops.clear();
        const double x_lo = lk.west - 32.0, x_hi = lk.east + 32.0;
        const double z_lo = lk.north - 32.0, z_hi = lk.south + 32.0;
        const double span = std::max(40.0, std::max(x_hi - x_lo, z_hi - z_lo));
        // 每条岸环至少保留约百格的主轴分辨率，小湖再限制到 6 m。
        const double gs = std::clamp(span / 112., 4., lk.max_area_m2 < 1.e6 ? 6. : 12.);
        const int gcols = std::max(4, int(std::ceil((x_hi - x_lo) / gs)) + 1);
        const int grows = std::max(4, int(std::ceil((z_hi - z_lo) / gs)) + 1);
        std::vector<double> fval(size_t(grows) * gcols, 1.0);
        for (int r = 0; r < grows; ++r) {
            for (int c = 0; c < gcols; ++c) {
                const double x = x_lo + c * gs, z = z_lo + r * gs;
                const double height = bed_y(x, z) - lk.spill_m;
                const double loss = lake_storage::sample_lake_spill_loss(lk, x, z);
                fval[size_t(r) * gcols + c] = loss > 0.0 ? std::max(height, loss) : height;
            }
        }
        // 从 core_pts 连通漫水标记真实湖盆内部，排除鞍部以外相邻低谷
        std::vector<uint8_t> conn(size_t(grows) * gcols, 0);
        std::vector<int32_t> q;
        for (const auto& cp : lk.core_pts) {
            const int cc = std::clamp(int(std::lround((cp[0] - x_lo) / gs)), 0, gcols - 1);
            const int cr = std::clamp(int(std::lround((cp[1] - z_lo) / gs)), 0, grows - 1);
            const int32_t idx = cr * gcols + cc;
            if (!conn[idx]) { conn[idx] = 1; q.push_back(idx); }
        }
        size_t qh = 0;
        while (qh < q.size()) {
            const int32_t cur = q[qh++];
            const int r = cur / gcols, c = cur % gcols;
            const int dr[4] = {-1, 1, 0, 0}, dc[4] = {0, 0, -1, 1};
            for (int d = 0; d < 4; ++d) {
                const int nr = r + dr[d], nc = c + dc[d];
                if (nr < 0 || nr >= grows || nc < 0 || nc >= gcols) continue;
                const int32_t ni = nr * gcols + nc;
                if (!conn[ni] && fval[ni] <= 0.25) { conn[ni] = 1; q.push_back(ni); }
            }
        }
        for (size_t i = 0; i < fval.size(); ++i) {
            if (fval[i] < 0.0 && !conn[i]) fval[i] = std::max(0.35, -fval[i]);
        }

        // Marching-Squares 抽取零等高折线段并串接成环
        struct Seg2 { std::array<double, 2> a, b; bool used = false; };
        std::vector<Seg2> segs;
        auto interp_pt = [&](double x1, double z1, double v1, double x2, double z2, double v2) -> std::array<double, 2> {
            const double denom = v2 - v1;
            const double t = std::abs(denom) > 1e-9 ? std::clamp(-v1 / denom, 0.02, 0.98) : 0.5;
            return {x1 + t * (x2 - x1), z1 + t * (z2 - z1)};
        };
        for (int r = 0; r + 1 < grows; ++r) {
            for (int c = 0; c + 1 < gcols; ++c) {
                const double v00 = fval[size_t(r) * gcols + c];
                const double v10 = fval[size_t(r) * gcols + c + 1];
                const double v11 = fval[size_t(r + 1) * gcols + c + 1];
                const double v01 = fval[size_t(r + 1) * gcols + c];
                const int mask = (v00 < 0.0 ? 1 : 0) | (v10 < 0.0 ? 2 : 0) | (v11 < 0.0 ? 4 : 0) | (v01 < 0.0 ? 8 : 0);
                if (mask == 0 || mask == 15) continue;
                const double x0 = x_lo + c * gs, x1 = x0 + gs;
                const double z0 = z_lo + r * gs, z1 = z0 + gs;
                std::array<double, 2> e[4];
                if ((v00 < 0.0) != (v10 < 0.0)) e[0] = interp_pt(x0, z0, v00, x1, z0, v10);
                if ((v10 < 0.0) != (v11 < 0.0)) e[1] = interp_pt(x1, z0, v10, x1, z1, v11);
                if ((v01 < 0.0) != (v11 < 0.0)) e[2] = interp_pt(x0, z1, v01, x1, z1, v11);
                if ((v00 < 0.0) != (v01 < 0.0)) e[3] = interp_pt(x0, z0, v00, x0, z1, v01);
                auto push_e = [&](int ia, int ib) { segs.push_back({e[ia], e[ib], false}); };
                switch (mask) {
                    case 1: case 14: push_e(3, 0); break;
                    case 2: case 13: push_e(0, 1); break;
                    case 3: case 12: push_e(3, 1); break;
                    case 4: case 11: push_e(1, 2); break;
                    case 5: push_e(3, 2); push_e(0, 1); break;
                    case 6: case 9: push_e(0, 2); break;
                    case 7: case 8: push_e(3, 2); break;
                    case 10: push_e(3, 0); push_e(1, 2); break;
                    default: break;
                }
            }
        }

        const double weld_tol = 0.12 * gs;
        for (size_t i = 0; i < segs.size(); ++i) {
            if (segs[i].used) continue;
            segs[i].used = true;
            std::deque<std::array<double, 2>> chain = {segs[i].a, segs[i].b};
            bool extended = true;
            while (extended) {
                extended = false;
                for (size_t j = 0; j < segs.size(); ++j) {
                    if (segs[j].used) continue;
                    if (std::hypot(segs[j].a[0] - chain.back()[0], segs[j].a[1] - chain.back()[1]) < weld_tol) {
                        chain.push_back(segs[j].b); segs[j].used = true; extended = true;
                    } else if (std::hypot(segs[j].b[0] - chain.back()[0], segs[j].b[1] - chain.back()[1]) < weld_tol) {
                        chain.push_back(segs[j].a); segs[j].used = true; extended = true;
                    } else if (std::hypot(segs[j].b[0] - chain.front()[0], segs[j].b[1] - chain.front()[1]) < weld_tol) {
                        chain.push_front(segs[j].a); segs[j].used = true; extended = true;
                    } else if (std::hypot(segs[j].a[0] - chain.front()[0], segs[j].a[1] - chain.front()[1]) < weld_tol) {
                        chain.push_front(segs[j].b); segs[j].used = true; extended = true;
                    }
                }
            }
            if (chain.size() < 6) continue;
            std::vector<std::array<double, 2>> loop(chain.begin(), chain.end());
            const bool closed_loop = std::hypot(loop.front()[0] - loop.back()[0], loop.front()[1] - loop.back()[1]) < 1.5 * gs;
            if (closed_loop && loop.size() > 6) loop.pop_back();
            const size_t m = loop.size();
            std::vector<std::array<double, 2>> sm = loop;
            for (int pass = 0; pass < 2; ++pass) {
                for (size_t k = 0; k < m; ++k) {
                    if (!closed_loop && (k == 0 || k + 1 == m)) continue;
                    const auto& p_prev = loop[(k + m - 1) % m];
                    const auto& p_next = loop[(k + 1) % m];
                    sm[k][0] = 0.22 * p_prev[0] + 0.56 * loop[k][0] + 0.22 * p_next[0];
                    sm[k][1] = 0.22 * p_prev[1] + 0.56 * loop[k][1] + 0.22 * p_next[1];
                }
                loop = sm;
            }
            lk.shore_loops.push_back(std::move(loop));
        }
        if (!lk.shore_loops.empty()) {
            size_t best_i = 0;
            for (size_t i = 1; i < lk.shore_loops.size(); ++i) {
                if (lk.shore_loops[i].size() > lk.shore_loops[best_i].size()) best_i = i;
            }
            lk.shoreline = lk.shore_loops[best_i];
        }
    }
}

IslandBody3D::BankProfile IslandBody3D::bank_profile(int rid,double s) const {
    const auto &reach=reaches.at(rid);
    const auto axis=sample_river_axis(reach,s);
    const auto &a=reach.stations[axis.next-1],&b=reach.stations[axis.next];
    const int bay=receiving_bay(*this,reach);
    const auto p=banks::profile(a,b,axis.fraction,1.,bay>=0 ? &lakes[bay] : nullptr,reach.into_lake>=0);
    BankProfile out;
    auto &lines=out.lines;
    lines[0]={axis.x,axis.z};
    for (int i=0;i<2;++i) {
        auto side=p.side(i==0);
        const double sign=i ? -1. : 1.;
        const double width=(alluvial_banks ? side.shoulder.v : side.half.v)-sign*side.center.v;
        const auto point=[&](double offset) {
            return std::array<double,2>{axis.x+sign*axis.nx*offset,axis.z+sign*axis.nz*offset};
        };
        // 从平滑槽底过渡到常流岸坡的切点，受本地平均水深限制。
        lines[1+i]=point(width*bank_ramp(width,p.mean.v));
        lines[3+i]=point(width);
        if (!alluvial_banks || width<=2. || side.bend.v<=.05 || p.depth.v<=0.) continue;
        const double r=banks::ramp(width,p.mean).v;
        const double base=p.depth.v/(width*(1.-r));
        auto add=[&](double u){out.slopes[i][out.count[i]++]=point(width*u);};
        if (side.outside) {
            const double band=banks::scarp_width(side,base,r).v;
            if (band>=.99) continue;
            for (double k:{0.,r,.5,1.-r,1.}) add(.5+(k-.5)*band);
        } else if (side.hard.v<1.) {
            const double toe=banks::bar_toe(r).v;
            for (double k:{toe*(1.-r),toe,1.-r}) add(k);
        }
    }
    return out;
}

ContinuousSurfaceSample IslandBody3D::sample_surface(double x, double z) const {
    return sample_surface_impl(x, z, SurfaceDetail::full);
}

ContinuousSurfaceSample IslandBody3D::sample_hydraulic_surface(double x, double z) const {
    return sample_surface_impl(x, z, SurfaceDetail::hydraulic);
}

ContinuousSurfaceSample IslandBody3D::sample_collision_surface(double x, double z) const {
    return sample_surface_impl(x, z, SurfaceDetail::collision);
}

ContinuousSurfaceSample IslandBody3D::sample_surface_impl(double x, double z, SurfaceDetail detail) const {
    ContinuousSurfaceSample out;
    if (rows < 4 || cols < 4) return out;
    const bool surface_details = detail == SurfaceDetail::full || detail == SurfaceDetail::collision;

    const double u = (x - x0_m) / spacing_m;
    const double v = (z - z0_m) / spacing_m;
    if (pages) pages->ensure(u, v, surface_details ? std::max(2.4, 92. / spacing_m) + 1e-7 : 0.);
    const auto& local_ctrl_rock_m = pages ? pages->fields[0] : ctrl_rock_m;
    const auto& local_ctrl_soil_m = pages ? pages->fields[1] : ctrl_soil_m;
    const auto& local_ctrl_alluvium_m = pages ? pages->fields[2] : ctrl_alluvium_m;
    const auto& local_ctrl_strat_top_m = pages ? pages->fields[3] : ctrl_strat_top_m;
    const auto& local_ctrl_skel_top_m = pages ? pages->fields[4] : ctrl_skel_top_m;
    const auto& local_ctrl_wt_m = pages ? pages->fields[5] : ctrl_wt_m;
    const SplinePatch patch(rows, cols, u, v);
    out.coast_dist_m = patch.eval(ctrl_coast_m, spacing_m);
    out.land = (out.coast_dist_m > 0.0);

    double rgx = 0.0, rgz = 0.0, sgx = 0.0, sgz = 0.0;
    double rock_base = patch.eval(local_ctrl_rock_m, spacing_m, &rgx, &rgz);
    const double soil_base = std::max(0.0, patch.eval(local_ctrl_soil_m, spacing_m, &sgx, &sgz));
    const double alluv_base = surface_details
        ? std::clamp(patch.eval(local_ctrl_alluvium_m, spacing_m), 0.0, soil_base) : 0.0;
    out.strat_top_y = patch.eval(local_ctrl_strat_top_m, spacing_m);
    out.skel_top_y = patch.eval(local_ctrl_skel_top_m, spacing_m);
    if (surface_details) out.water_table_y = patch.eval(local_ctrl_wt_m, spacing_m);

    // 地表、法线和湖岸射线反复查询同一岛，构造波束参数只依赖岛体身份和轴向。
    struct HarmonicCache {
        uint64_t seed;
        int64_t node;
        int island;
        double axis;
        StructuralHarmonics field;
    };
    thread_local HarmonicCache cache{seed, node_id, island_id, plate_axis_rad,
                                    StructuralHarmonics::make(seed, node_id, island_id, plate_axis_rad)};
    if (cache.seed != seed || cache.node != node_id || cache.island != island_id || cache.axis != plate_axis_rad) {
        cache = {seed, node_id, island_id, plate_axis_rad, StructuralHarmonics::make(seed, node_id, island_id, plate_axis_rad)};
    }
    const auto& harm = cache.field;
    const double coast_fade = smoothstep3(std::max(0.0, out.coast_dist_m) / 140.0);
    const double macro_grad = std::hypot(rgx + sgx, rgz + sgz);
    out.macro_slope_deg = std::atan(macro_grad) * 180.0 / kPi;
    if (surface_details && out.land) {
        const double rk_ring = 0.25 * (
            eval_bspline(local_ctrl_rock_m, rows, cols, u + 2.4, v, spacing_m) +
            eval_bspline(local_ctrl_rock_m, rows, cols, u - 2.4, v, spacing_m) +
            eval_bspline(local_ctrl_rock_m, rows, cols, u, v + 2.4, spacing_m) +
            eval_bspline(local_ctrl_rock_m, rows, cols, u, v - 2.4, spacing_m));
        out.ridge_convex_m = rock_base - rk_ring;
    }
    const double steep_w = smoothstep3((std::hypot(rgx, rgz) - 0.22) / 0.14);
    const double bare_w = std::exp(-soil_base / 0.18) * steep_w * coast_fade;

    using banks::Field;
    const Field world_x(x,1.,0.),world_z(z,0.,1.);
    Field grade_x(rgx+sgx),grade_z(rgz+sgz),relief;
    double hgx=0.,hgz=0.,dw=0.,dd=0.;
    const double micro_struct=harm.eval(x,z,bare_w,&hgx,&hgz,alluvial_banks ? &dw : nullptr,solution_bed);
    const double bed_step=structural_bedding_step(rock_base,out.strat_top_y,out.skel_top_y,strat,
                                                   solution_bed || bare_w > .03 ? bare_w : 0.,
                                                   alluvial_banks ? &dd : nullptr);
    Field uncarved(rock_base+soil_base+micro_struct+bed_step,rgx+sgx+hgx,rgz+sgz+hgz);
    if (alluvial_banks) {
        const auto field=[&](const auto &grid) {
            double dx,dz;
            const double h=patch.eval(grid,spacing_m,&dx,&dz);
            return Field(h,dx,dz);
        };
        const Field soil(soil_base,sgx,sgz),coast=field(ctrl_coast_m);
        const auto rh=patch.hessian(local_ctrl_rock_m,spacing_m),sh=patch.hessian(local_ctrl_soil_m,spacing_m);
        grade_x={rgx+sgx,rh[0]+sh[0],rh[1]+sh[1]};
        grade_z={rgz+sgz,rh[1]+sh[1],rh[2]+sh[2]};
        if (bare_w>0.) {
            const auto slope=banks::length({rgx,rh[0],rh[1]},{rgz,rh[1],rh[2]});
            const double e=std::exp(-soil_base/.18);
            const Field bare=Field(e,-sgx*e/.18,-sgz*e/.18)*banks::smooth((slope-.22)/.14)*banks::smooth(coast/140.);
            const auto top=field(local_ctrl_strat_top_m);
            const double gain=dw+bed_step/bare_w;
            uncarved.x+=gain*bare.x+dd*(top.x-rgx)/std::max(1.e-6,strat.scale);
            uncarved.z+=gain*bare.z+dd*(top.z-rgz)/std::max(1.e-6,strat.scale);
        }
        if (soil_base>.12 && macro_grad<.39) {
            relief=banks::terrace(world_x,world_z,soil,field(local_ctrl_alluvium_m),uncarved-field(local_ctrl_wt_m),
                banks::length(grade_x,grade_z),coast,plate_axis_rad,harm.phase[0]);
            // 常水位以下的湖床、咽喉和水下深泓由湖盆冲淤控制。漫滩微地形只在
            // 消落上缘逐渐出现，按距湖框的外扩距离连续退出影响，避免切断湖心通路。
            if (relief.v!=0. && !buckets.empty()) {
                const int ix=std::clamp(int(std::floor((x-x0_m)/CHUNK_SIZE_M)),0,bucket_cols-1);
                const int iz=std::clamp(int(std::floor((z-z0_m)/CHUNK_SIZE_M)),0,bucket_rows-1);
                for (int id:buckets[size_t(iz)*bucket_cols+ix].lake_ids) {
                    const auto &lk=lakes[id];
                    const auto outside=banks::max(banks::max(lk.west-world_x,world_x-lk.east),
                                                  banks::max(lk.north-world_z,world_z-lk.south));
                    const auto exposure=banks::smooth((uncarved-lk.spill_m-.20)/
                        std::max(.1,lk.level_curve_m.back()-lk.spill_m-.20));
                    relief=relief*banks::max(exposure,banks::smooth(outside/96.));
                }
            }
            uncarved=uncarved+relief;
        }
    }
    rock_base += micro_struct + bed_step;
    out.original_rock_y = rock_base;

    double ground_y = alluvial_banks ? uncarved.v : rock_base + soil_base;
    double rock_y = rock_base;
    double alluv_m = alluv_base;
    double gx = uncarved.x;
    double gz = uncarved.z;
    uint8_t zone = (soil_base < 0.14 && std::hypot(gx, gz) > 0.50) ? 4 : 0;

    // 真实成因崖脚崩积倒石堆裙带：仅在顺上坡 45~90 m 确有陡峭裸岩山崖供石的麓坡带连片发育（彻底告别随机山腰麻点！）
    double upslope_cliff_feed = 0.0;
    const double rgrad = std::hypot(rgx, rgz);
    if (surface_details && out.land && soil_base >= 0.08 && rgrad >= 0.21 && rgrad < 0.54) {
        const double ux_dir = rgx / rgrad, uz_dir = rgz / rgrad;
        for (double up_d : {48.0, 92.0}) {
            const double uu = (x + ux_dir * up_d - x0_m) / spacing_m;
            const double uv = (z + uz_dir * up_d - z0_m) / spacing_m;
            double urgx = 0.0, urgz = 0.0;
            (void)eval_bspline(local_ctrl_rock_m, rows, cols, uu, uv, spacing_m, &urgx, &urgz);
            const double usl = std::max(0.0, eval_bspline(local_ctrl_soil_m, rows, cols, uu, uv, spacing_m));
            const double ugrad = std::hypot(urgx, urgz);
            const double cliff_src = smoothstep3((ugrad - 0.28) / 0.14) * (1.0 - smoothstep3((usl - 0.06) / 0.14));
            upslope_cliff_feed = std::max(upslope_cliff_feed, cliff_src);
        }
    }

    // 查所在 256m 空间分块的局部湖盆与连续河段带状冲淤场（O(1) 局部开销）
    if (!buckets.empty()) {
        const int bc = std::clamp(int(std::floor((x - x0_m) / CHUNK_SIZE_M)), 0, bucket_cols - 1);
        const int br = std::clamp(int(std::floor((z - z0_m) / CHUNK_SIZE_M)), 0, bucket_rows - 1);
        const auto& bkt = buckets[size_t(br) * bucket_cols + bc];

        // 连续河段冲淤横断面合成（同一河段找最近投影，多支流汇口用光滑最小值过渡）
        struct BestProj {
            int rid = -1;
            int sid = 0;
            double t = 0.0, n = 0.0, d2 = 1e18;
        };
        std::array<BestProj, 4> bests;
        int n_bests = 0;

        for (int32_t code : bkt.reach_segs) {
            const int rid = code >> 16;
            const int sid = code & 0xFFFF;
            const auto& st = reaches[rid].stations;
            double t = 0.0, n = 0.0, d2 = 0.0;
            project_to_segment(x, z, st[sid].x, st[sid].z, st[sid + 1].x, st[sid + 1].z, t, n, d2);
            // 弦用于粗筛，给曲线离弦距离留出一段弧长的余量。
            const double radius = 0.5 * std::max(st[sid].w_fp_m, st[sid + 1].w_fp_m) + 10.0 +
                                  (st[sid + 1].s_m - st[sid].s_m);
            if (d2 >= radius * radius) continue;
            int slot = -1;
            for (int k = 0; k < n_bests; ++k) {
                if (bests[k].rid == rid) { slot = k; break; }
            }
            if (slot >= 0) {
                if (d2 < bests[slot].d2) bests[slot] = {rid, sid, t, n, d2};
            } else if (n_bests < 4) {
                bests[n_bests++] = {rid, sid, t, n, d2};
            } else {
                int worst = 0;
                for (int k = 1; k < 4; ++k) if (bests[k].d2 > bests[worst].d2) worst = k;
                if (d2 < bests[worst].d2) bests[worst] = {rid, sid, t, n, d2};
            }
        }

        if (solution_bed && !bkt.lake_cores.empty()) {
            double tx, tz, sx, sz;
            const double top = patch.eval(local_ctrl_strat_top_m, spacing_m, &tx, &tz);
            const double skel = patch.eval(local_ctrl_skel_top_m, spacing_m, &sx, &sz);
            const auto cut = banks::solution_depth(strat, Field(top, tx, tz), uncarved,
                Field(soil_base, sgx, sgz), Field(skel, sx, sz), world_x, world_z, bkt.lake_cores, lakes);
            uncarved = uncarved - cut;
            ground_y = uncarved.v;
            gx = uncarved.x;
            gz = uncarved.z;
            rock_y -= cut.v;
        }
        double best_dist = 1e18;
        const double uncut_ground = ground_y;
        const double uncut_rock = rock_y;
        for (int k = 0; k < n_bests; ++k) {
            auto& bp = bests[k];
            const auto axis = project_river_curve(reaches[bp.rid].stations, x, z, bp.sid, bp.t, bp.n, bp.d2);
            const auto& a = reaches[bp.rid].stations[bp.sid];
            const auto& b = reaches[bp.rid].stations[bp.sid + 1];
            const double f = bp.t;
            if (alluvial_banks) {
                const auto &reach=reaches[bp.rid];
                const int bay=receiving_bay(*this,reach);
                double w=0.,alluv=0.,cv=0.;
                uint8_t kind=0;
                const auto h=banks::carve(reach,bp.sid,f,bp.n,axis,world_x,world_z,uncarved,grade_x,grade_z,
                    bay>=0 ? &lakes[bay] : nullptr,relief,w,alluv,cv,kind,solution_bed);
                if (w<=0.) continue;
                if (h.v<ground_y) {
                    ground_y=h.v;gx=h.x;gz=h.z;
                    rock_y=std::min(rock_y,h.v-alluv);
                }
                alluv_m=std::max(alluv_m,w*alluv);
                out.chan_valley_w=std::max(out.chan_valley_w,cv);
                if (std::abs(bp.n)<best_dist && kind) {
                    best_dist=std::abs(bp.n);zone=kind;
                    out.reach_id=bp.rid;out.reach_s_m=a.s_m+f*(b.s_m-a.s_m);out.reach_n_m=bp.n;
                }
                continue;
            }
            RiverStation interp = a;
            interp.s_m = a.s_m + f * (b.s_m - a.s_m);
            interp.x = axis.x;
            interp.z = axis.z;
            interp.z_orig = ground_y;
            interp.z_thalweg = a.z_thalweg + f * (b.z_thalweg - a.z_thalweg);
            interp.z_rock_bed = a.z_rock_bed + f * (b.z_rock_bed - a.z_rock_bed);
            interp.w_bf_m = a.w_bf_m + f * (b.w_bf_m - a.w_bf_m);
            interp.d_bf_m = a.d_bf_m + f * (b.d_bf_m - a.d_bf_m);
            interp.d_max_m = a.d_max_m + f * (b.d_max_m - a.d_max_m);
            interp.w_fp_m = a.w_fp_m + f * (b.w_fp_m - a.w_fp_m);
            interp.asymmetry = a.asymmetry + f * (b.asymmetry - a.asymmetry);

            const auto& reach = reaches[bp.rid];
            // 源头第一站已接纳上游汇水。只在首末站以外的径向端盖退回母床。
            double end_fade = 1.;
            if ((bp.sid == 0 && f == 0.) || (bp.sid + 2 == int(reach.stations.size()) && f == 1.)) {
                const double along = ((x - axis.x) * axis.dx + (z - axis.z) * axis.dz) /
                                     std::max(1.e-9, std::hypot(axis.dx, axis.dz));
                end_fade = 1. - smoothstep3(std::abs(along) / std::max(1., .5 * interp.w_bf_m));
            }

            double ch_bed = ground_y, ch_rock = rock_y, w_ch = 0.0, ch_alluv = 0.0, cv_w = 0.0;
            uint8_t ch_zone = 0;
            const double hard_left = (1.0 - f) * a.hard_left + f * b.hard_left;
            const double hard_right = (1.0 - f) * a.hard_right + f * b.hard_right;
            const double dx = axis.dx, dz = axis.dz;
            const double cross = -dz * (x - interp.x) + dx * (z - interp.z);
            const double endcap_side = bp.d2 > 1e-12
                ? std::clamp(std::abs(cross) / std::max(1e-9, std::sqrt((dx * dx + dz * dz) * bp.d2)), 0.0, 1.0)
                : 1.0;
            evaluate_channel_cross_profile(interp, bp.n, hard_left, hard_right, endcap_side,
                                           ch_bed, ch_rock, w_ch, ch_alluv, ch_zone, &cv_w);
            const int bay = receiving_bay(*this, reach);
            if (bay >= 0) {
                // 浅滩横向随母床起伏，不能用中轴的绝对高程去削平倾斜的湖底。
                const auto& lake = lakes[bay];
                const double flood = lake.level_curve_m.back();
                const double bank_y = a.z_orig + f * (b.z_orig - a.z_orig);
                const double valley = smoothstep5((bank_y - flood) / (lake.natural_flood_ceiling_m() - flood));
                const double relief = (1.0 - valley) * (uncut_ground - bank_y);
                ch_bed += relief;
                ch_rock += relief;
                // 冲刷在常年湖岸接触带展开，造床水深以外的上游河岸沿用普通冲淤断面。
                if (reach.into_lake >= 0 && interp.d_max_m > 0. && bank_y < lake.spill_m + interp.d_max_m) {
                    const double half = .5 * interp.w_bf_m;
                    const double offset = .56 * half * interp.asymmetry * endcap_side;
                    const double side = half + (bp.n < 0. ? offset : -offset);
                    const double gradient = (dx * gz - dz * gx) / std::max(1.e-9, std::hypot(dx, dz));
                    const double cut = mouth_shoulder_cut(interp, std::abs(bp.n) - half, side,
                        .5 * interp.w_fp_m + 10. - half, bp.n < 0. ? -gradient : gradient);
                    const double open = 1. - smoothstep3((bank_y - lake.spill_m) / interp.d_max_m);
                    const double soft = 1. - (bp.n < 0. ? hard_right : hard_left);
                    const double delta = cut * open * soft * endcap_side;
                    ch_bed -= delta;
                    ch_rock -= delta;
                }
            }
            w_ch *= end_fade;
            cv_w *= end_fade;
            if (w_ch > 0.0) {
                ground_y = std::min(ground_y, uncut_ground - w_ch * std::max(0.0, uncut_ground - ch_bed));
                rock_y = std::min(rock_y, uncut_rock - w_ch * std::max(0.0, uncut_rock - ch_rock));
                alluv_m = std::max(alluv_m, w_ch * ch_alluv);
                out.chan_valley_w = std::max(out.chan_valley_w, cv_w);
                if (std::abs(bp.n) < best_dist && ch_zone != 0) {
                    best_dist = std::abs(bp.n);
                    zone = ch_zone;
                    out.reach_id = bp.rid;
                    out.reach_s_m = interp.s_m;
                    out.reach_n_m = bp.n;
                }
            }
        }

        out.river_cut_m = uncut_ground - ground_y;
        // 检查地表落水洞/返泉天然缓漏斗凹陷（圆顺过渡，避免单顶点深刺）
        for (int32_t cid : bkt.cavity_ids) {
            const auto& cv = cavities[cid];
            if (cv.kind != 0 || cv.nodes.empty()) continue;
            auto apply_portal = [&](const SubsurfaceNode& portal, bool open, bool sink) {
                if (!open) return;
                const double d = std::hypot(x - portal.x, z - portal.z);
                const double r_p = std::max(18.0, portal.rx_m * 3.2);
                if (d < r_p) {
                    const double f = 1.0 - smoothstep5(d / r_p);
                    if (subsurface_network) {
                        const auto dist = banks::length(world_x-portal.x,world_z-portal.z);
                        // 溶蚀塌陷形成内陡外缓的落水漏斗，出泉冲刷留下较宽的浅潭。
                        const auto apron = 1.-banks::smoother(dist/r_p);
                        const auto pit = 1.-banks::smoother(dist/(portal.rx_m*(sink ? 1.45 : 2.4)));
                        const auto h = Field(ground_y,gx,gz) - portal.ry_m*(.35*apron+.65*pit);
                        ground_y=h.v; gx=h.x; gz=h.z;
                    } else if (alluvial_banks) {
                        const Field surface(ground_y,gx,gz);
                        const auto h=surface-(1.-banks::smoother(banks::length(world_x-portal.x,world_z-portal.z)/r_p))*
                            banks::clamp(.35*(surface-portal.y),.8,2.8);
                        ground_y=h.v;gx=h.x;gz=h.z;
                    } else ground_y -= f * std::min(2.8, std::max(0.8, 0.35 * (ground_y - portal.y)));
                    rock_y = std::min(rock_y, ground_y);
                    zone = 5;
                }
            };
            apply_portal(cv.nodes.front(), cv.open_inlet, true);
            apply_portal(cv.nodes.back(), cv.open_outlet, false);
        }

        // 到此已合成溶蚀、河槽和洞口的实床及梯度。逐核回溯湖水路径只确定湖区
        // 归属和沉积物，对天然碰撞面没有贡献。走水和全属性查询仍执行原路径。
        if (detail == SurfaceDetail::full || detail == SurfaceDetail::hydraulic) {
            double nearest_ridge = std::numeric_limits<double>::infinity();
            for (int32_t lid : bkt.lake_ids) {
                const auto& lk = spatial_lake(lid);
                const double high = std::min(lk.level_curve_m.back(), lk.spill_m + 0.45);
                if (uncut_ground > high + 0.20 || x < lk.west || x > lk.east || z < lk.north || z > lk.south) continue;
                const double field = lake_storage::sample_lake_access(lk, x, z);
                if (field >= high + 1.15) continue;
                const double ridge = field <= high - 0.35 ? field : lake_path_ridge(lk, bkt, x, z);
                if (ridge > high + 0.35) continue;
                const double w = 2.0 * smoothstep3((high + 0.20 - uncut_ground) / 1.8) *
                                 smoothstep3((high + 0.35 - ridge) / 0.6);
                out.lake_basin_w = std::max(out.lake_basin_w, w);
                if (uncut_ground <= high && ridge < nearest_ridge) {
                    nearest_ridge = ridge;
                    out.lake_id = lid;
                    zone = 3;
                    alluv_m = std::max(alluv_m, std::min(soil_base, 0.45));
                }
            }
        }
    }

    out.ground_y = ground_y;
    if (detail != SurfaceDetail::bed) {
        out.bottom_y = compute_island_bottom(rim_m, cliff_m, max_shore_m, std::max(0.0, out.coast_dist_m),
                                             x, z, harm, rock_base + soil_base, ground_y);
        // 岸线二分的两个端点可能分别落在零岸距两侧，封边必须取同一条连续下界。
        if (sculpted_rim)
            out.bottom_y = sculpt_bottom(*this, x, z, out);
    }
    if (!surface_details) return out;
    rock_y = std::min(ground_y, std::max(out.skel_top_y, rock_y));
    out.rock_y = rock_y;
    out.soil_m = std::max(0.0, ground_y - rock_y);
    out.alluvium_m = std::clamp(alluv_m, 0.0, out.soil_m);
    out.water_table_y = std::clamp(out.water_table_y, out.skel_top_y + 1.0, out.ground_y);
    out.bedrock_lith = lith_at(out.rock_y - 0.05, out.strat_top_y, out.skel_top_y, strat);

    // 旧档保留原有的法线。v3 的梯度随上面各段连续场解析传播。
    if (out.land && !alluvial_banks) {
        constexpr double h = 0.75;
        const auto quick_y = [&](double qx, double qz) {
            return sample_surface_impl(qx, qz, SurfaceDetail::bed).ground_y;
        };
        gx = (quick_y(x + h, z) - quick_y(x - h, z)) / (2.0 * h);
        gz = (quick_y(x, z + h) - quick_y(x, z - h)) / (2.0 * h);
    }

    const double nlen = std::sqrt(gx * gx + 1.0 + gz * gz);
    out.nx = -gx / nlen;
    out.ny = 1.0 / nlen;
    out.nz = -gz / nlen;
    out.slope_deg = std::atan(std::hypot(gx, gz)) * 180.0 / kPi;
    if (out.soil_m < 0.06 && out.slope_deg >= 31.0 && zone == 0) zone = 4;
    out.zone = zone;
    if (zone != 1 && zone != 3 && upslope_cliff_feed > 0.15 && out.soil_m >= 0.08) {
        const double foot_window = smoothstep3((out.macro_slope_deg - 12.5) / 5.5) *
                                   (1.0 - smoothstep3((out.macro_slope_deg - 24.5) / 4.0));
        out.talus_m = upslope_cliff_feed * foot_window * std::min(1.4, 0.85 * out.soil_m + 0.12);
    }

    if (!out.land) out.surface_mat = SUB_AIR;
    else if (out.alluvium_m > 0.12) out.surface_mat = SUB_ALLUVIUM;
    else if (out.talus_m > 0.15) out.surface_mat = SUB_TALUS;
    else if (out.soil_m >= 0.06) out.surface_mat = SUB_REGOLITH;
    else {
        switch (out.bedrock_lith) {
            case LI_LIME: out.surface_mat = SUB_LIMESTONE; break;
            case LI_MARL: out.surface_mat = SUB_MARL; break;
            case LI_GABBRO: out.surface_mat = SUB_GABBRO; break;
            case LI_SERP: out.surface_mat = SUB_SERPENTINITE; break;
            default: out.surface_mat = SUB_PUMICE; break;
        }
    }
    return out;
}

GeologyPoint3D IslandBody3D::sample_geology_3d(double x, double y, double z, const WaterMomentState* water) const {
    return geology_in_column(x,y,z,sample_surface(x,z),water);
}

GeologyPoint3D IslandBody3D::geology_in_column(double x, double y, double z,
        const ContinuousSurfaceSample& surf, const WaterMomentState* water) const {
    GeologyPoint3D pt;
    pt.ground_y = surf.ground_y;
    pt.rock_y = surf.rock_y;
    pt.water_table_y = surf.water_table_y;
    pt.bottom_y = surf.bottom_y;
    if (!surf.land || y > surf.ground_y || y < surf.bottom_y) {
        pt.mat = SUB_AIR;
        pt.inside_island = false;
        return pt;
    }
    pt.inside_island = true;
    pt.pore_head_m = std::max(0.0, surf.water_table_y - y);
    pt.saturated = (pt.pore_head_m > 0.0);

    // 1. 先检查是否落在天然三维地下空间或断层矿脉带内
    if (!buckets.empty()) {
        const int bc = std::clamp(int(std::floor((x - x0_m) / CHUNK_SIZE_M)), 0, bucket_cols - 1);
        const int br = std::clamp(int(std::floor((z - z0_m) / CHUNK_SIZE_M)), 0, bucket_rows - 1);
        const auto& bkt = buckets[size_t(br) * bucket_cols + bc];

        for (int32_t cid : bkt.cavity_ids) {
            const auto& cv = cavities[cid];
            for (size_t path_index=0; path_index<=cv.branches.size(); ++path_index) {
              const auto& path = path_index ? cv.branches[path_index-1] : cv.nodes;
              if (subsurface_network && cv.kind==2 && y>=surf.skel_top_y) continue;
              for (size_t i = 0; i + 1 < path.size(); ++i) {
                const auto& a = path[i];
                const auto& b = path[i + 1];
                const double vx = b.x - a.x, vy = b.y - a.y, vz = b.z - a.z;
                const double l2 = vx * vx + vy * vy + vz * vz;
                const double h2 = vx*vx+vz*vz;
                const bool ore = subsurface_network && cv.kind == 1;
                const double u = (x-a.x)*vx + (z-a.z)*vz;
                if (ore && (u < 0. || u > h2)) continue;
                const double t = ore ? u/std::max(1.e-9,h2) :
                    (l2 > 1e-9 ? std::clamp((u+(y-a.y)*vy)/l2,0.,1.) : 0.);
                const double cx = a.x + t * vx, cy = a.y + t * vy, cz = a.z + t * vz;
                const double rx = std::max(0.5, a.rx_m + t * (b.rx_m - a.rx_m));
                const double ry = std::max(0.5, a.ry_m + t * (b.ry_m - a.ry_m));

                if (cv.kind == 1) {
                    // 倾斜构造断层矿脉片：判断到倾斜断裂平面的法向距离
                    if (y >= surf.rock_y - 2.0 || y <= surf.skel_top_y + 4.0) continue;
                    const double strike_rad = ore ? std::atan2(vz,vx) : cv.strike_deg * kPi / 180.0;
                    const double dip_rad = cv.dip_deg * kPi / 180.0;
                    const double horiz_n = -(x - cx) * std::sin(strike_rad) + (z - cz) * std::cos(strike_rad);
                    const double plane_dist = std::abs(horiz_n * std::sin(dip_rad) + (y - cy) * std::cos(dip_rad));
                    const double vertical_span = std::abs(y - cy) / ry;
                    if (plane_dist <= rx && vertical_span <= 1.0 &&
                        (!ore || std::hypot(plane_dist/rx, vertical_span) <= 1.)) {
                        // 矿脉中心偶有小型张裂晶洞，其余为高硬度热液金属矿脉
                        const double vug = std::sin(0.08 * x + 0.07 * y - 0.06 * z);
                        if (plane_dist < 0.28 * rx && vug > 0.78) {
                            pt.mat = pt.saturated ? SUB_CAVE_WATER : SUB_CAVE_AIR;
                            pt.cavity_id = cv.id;
                            pt.ksat_m_day = subsurface_mat_ksat_m_day(pt.mat);
                            return pt;
                        }
                        if (ore) pt.cavity_id = cv.id;
                        pt.mat = SUB_ORE_VEIN;
                        pt.tensile_mpa = 14.5;
                        pt.repose_deg = 82.0;
                        pt.ksat_m_day = subsurface_mat_ksat_m_day(pt.mat);
                        return pt;
                    }
                } else {
                    // 岩溶溶洞/暗河（拱顶平底自然洞腔）或深部浮石气泡巨洞
                    const double rough = 1.0 + 0.14 * std::sin(0.19 * x + 0.13 * z) * std::cos(0.23 * y);
                    const double dh2 = ((x - cx) * (x - cx) + (z - cz) * (z - cz)) / (rx * rx * rough * rough);
                    // 溶洞下部被暗河掏平，上部呈稳定力学拱形
                    const double dy = (y - cy) / (y >= cy ? ry * rough : 0.72 * ry);
                    if (dh2 + dy * dy <= 1.0) {
                        const double floor_y = cy - 0.72 * ry;
                        double wd = a.water_depth_m + t * (b.water_depth_m - a.water_depth_m);
                        if (subsurface_network && water && cv.kind==0 && size_t(cid)<water->cavity_flow_m3s.size())
                            wd *= std::pow(water->cavity_flow_m3s[cid]/cv.flow_mean_m3s,.6);
                        const bool in_stream = wd > .001 && y <= floor_y + wd;
                        // 有出口的岩溶通道按洞底水带及返泉水头判断壅水，避免整洞被区域潜水面涂满。
                        const double head = subsurface_network ? cv.nodes.back().y : surf.water_table_y-3.;
                        pt.mat = (in_stream || (cv.kind==0 && y<head)) ? SUB_CAVE_WATER : SUB_CAVE_AIR;
                        pt.saturated = (pt.mat == SUB_CAVE_WATER);
                        pt.cavity_id = cv.id;
                        pt.ksat_m_day = subsurface_mat_ksat_m_day(pt.mat);
                        return pt;
                    }
                }
              }
            }
        }
    }

    // 2. 表层松散覆盖层（真三维挖掘无支护会按各自休止角发生坍塌！）
    if (y > surf.rock_y) {
        if (surf.alluvium_m > 0.05 && y <= surf.rock_y + surf.alluvium_m) {
            pt.mat = SUB_ALLUVIUM;
            pt.tensile_mpa = 0.0;
            pt.repose_deg = pt.saturated ? 24.0 : 32.0; // 饱水砂砾流沙化休止角更低！
        } else if (surf.talus_m > 0.1 && surf.slope_deg > 24.0) {
            pt.mat = SUB_TALUS;
            pt.tensile_mpa = 0.0;
            pt.repose_deg = 36.0;
        } else {
            pt.mat = SUB_REGOLITH;
            pt.tensile_mpa = 0.02; // 微弱毛细/黏土内聚力
            pt.repose_deg = pt.saturated ? 19.0 : 27.5;
        }
        pt.ksat_m_day = subsurface_mat_ksat_m_day(pt.mat);
        return pt;
    }

    // 3. 三维褶皱基岩层序与浮石骨架层
    const uint8_t li = lith_at(y, surf.strat_top_y, surf.skel_top_y, strat);
    switch (li) {
        case LI_LIME:
            pt.mat = SUB_LIMESTONE;
            pt.tensile_mpa = 8.2;
            pt.repose_deg = 78.0;
            break;
        case LI_MARL:
            pt.mat = SUB_MARL;
            pt.tensile_mpa = 2.6;
            pt.repose_deg = 54.0;
            break;
        case LI_GABBRO:
            pt.mat = SUB_GABBRO;
            pt.tensile_mpa = 16.0;
            pt.repose_deg = 85.0;
            break;
        case LI_SERP:
            pt.mat = SUB_SERPENTINITE;
            pt.tensile_mpa = 6.4;
            pt.repose_deg = 70.0;
            break;
        default:
            pt.mat = SUB_PUMICE;
            pt.tensile_mpa = 1.9;
            pt.repose_deg = 68.0;
            break;
    }
    pt.ksat_m_day = subsurface_mat_ksat_m_day(pt.mat);
    return pt;
}

namespace {
void validate_calendar_weather(const LocalWaterForcing& weather) {
    weather.validate_antecedent();
    if (weather.rain_mm.empty() || weather.rain_mm.size() != weather.temp_c.size() ||
        !(weather.day_seconds > 0. && std::isfinite(weather.day_seconds))) {
        throw std::invalid_argument("Invalid island weather series or day length");
    }
    for (size_t i = 0; i < weather.rain_mm.size(); ++i) {
        if (!(weather.rain_mm[i] >= 0.) || !std::isfinite(weather.rain_mm[i]) || !std::isfinite(weather.temp_c[i]))
            throw std::invalid_argument("Invalid island rain or temperature");
    }
}
} // namespace

IslandWaterCalendar::IslandWaterCalendar(const IslandBody3D& body, LocalWaterForcing weather, int first_day)
    : body_(body), weather_(std::move(weather)), first_day_(first_day) {
    validate_calendar_weather(weather_);
    if (first_day < 0) throw std::invalid_argument("Negative calendar origin");
}

size_t IslandWaterCalendar::indexed_days() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return starts_.size();
}

WaterMomentState IslandWaterCalendar::solve(int day, double seconds, const std::vector<HydraulicNodeOverride>* overrides) {
    if (day < first_day_) throw std::invalid_argument("Day before calendar origin");
    std::lock_guard<std::mutex> lock(mutex_);
    auto state = body_.solve_calendar_day(weather_, day - first_day_, seconds, overrides, this);
    state.day = day;
    return state;
}

WaterMomentState IslandBody3D::solve_water_moment(const LocalWaterForcing& weather, int day, double seconds,
                                                  const std::vector<HydraulicNodeOverride>* overrides) const {
    validate_calendar_weather(weather);
    return solve_calendar_day(weather, day, seconds, overrides, nullptr);
}

WaterMomentState IslandBody3D::solve_calendar_day(const LocalWaterForcing& weather, int day, double seconds,
        const std::vector<HydraulicNodeOverride>* overrides, IslandWaterCalendar* calendar) const {
    if (day < 0 || size_t(day) >= weather.rain_mm.size() || !(seconds >= 0. && seconds <= weather.day_seconds))
        throw std::invalid_argument("Requested time outside island weather series");
    const double day_s = weather.day_seconds;
    const double frac_day = seconds / day_s;
    const auto* start = calendar && !calendar->starts_.empty()
        ? &calendar->starts_[std::min(size_t(day), calendar->starts_.size() - 1)] : nullptr;

    // 1. 接续上年 336 天前期雨雪 + 当年至目标时刻的快流/融雪/慢基流双水库积分（毫秒级！）
    double snow_pack_mm = 0.0;
    double fast_store_mm = 0.0;
    double slow_store_mm = mean_runoff_mm * bfi * (slow_days / year_days);
    constexpr double kTauFastDays = fast_days;
    constexpr double kTauSlowDays = slow_days;
    constexpr double kBfi = bfi;
    const double runoff_ratio = yield_ratio(mean_runoff_mm, mean_rain_mm);
    const double mean_daily_ro = mean_runoff_mm / 336.0;

    auto step_hydrology = [&](double rain_mm, double temp_ref_c, double dt_days, double& q_total_mm_day, double& q_base_mm_day) {
        // 按本岛有效集水海拔校正气温（融雪在日温 > 0.5°C 时按度日系数释放）
        const double local_temp = temp_ref_c;
        double liquid_mm = 0.0;
        if (local_temp <= snow_c) {
            snow_pack_mm += rain_mm * dt_days;
        } else {
            const double melt = std::min(snow_pack_mm, melt_mm_c_day * (local_temp - snow_c) * dt_days);
            snow_pack_mm -= melt;
            liquid_mm = rain_mm * dt_days + melt;
        }
        const double eff_in = liquid_mm * runoff_ratio;
        fast_store_mm += (1.0 - kBfi) * eff_in;
        slow_store_mm += kBfi * eff_in;

        const double decay_f = -std::expm1(-dt_days / kTauFastDays);
        const double decay_s = -std::expm1(-dt_days / kTauSlowDays);
        const double out_f = fast_store_mm * decay_f;
        const double out_s = slow_store_mm * decay_s;
        fast_store_mm -= out_f;
        slow_store_mm -= out_s;

        q_base_mm_day = out_s / dt_days;
        q_total_mm_day = (out_f + out_s) / dt_days;
    };

    WaterMomentState state;
    state.day = day;
    state.seconds = seconds;
    const size_t n_lakes = lakes.size();
    state.lake_stage_m.resize(n_lakes);
    state.lake_volume_m3.resize(n_lakes);
    state.lake_area_m2.resize(n_lakes);
    state.lake_outflow_m3s.resize(n_lakes);
    const double loss_ms = kLakeLossMDay / day_s;
    const double mean_rain_ms = (mean_rain_mm * 0.001 / 336.0) / day_s;
    std::vector<double> spill_storage_m3(n_lakes);
    for (size_t l = 0; l < n_lakes; ++l) {
        const auto& lake = lakes[l];
        const auto spill = bracket_lake_curve(lake.level_curve_m, lake.spill_m);
        spill_storage_m3[l] = spill.sample(lake.vol_curve_m3);
        if (start) continue;
        const double initial = lake_balance_level(lake, lake.mean_inflow_m3s, loss_ms - mean_rain_ms);
        // 旧 ZIB1 的第七档可能在溢口以下，从档案自身的曲线插值得真满溢库容。
        if (initial >= lake.spill_m) {
            state.lake_volume_m3[l] = lake.level_curve_m[kLakeSpillKnot] == lake.spill_m
                ? lake.max_volume_m3 : spill_storage_m3[l];
        } else {
            state.lake_volume_m3[l] = bracket_lake_curve(lake.level_curve_m, initial).sample(lake.vol_curve_m3);
        }
    }

    auto lake_area = [](const ContinuousLake& lake, double storage) {
        return storage <= 0.0 ? 0.0 : bracket_lake_curve(lake.vol_curve_m3, storage, 1.2).sample(lake.area_curve_m2);
    };
    auto lake_stage = [](const ContinuousLake& lake, double storage) {
        return storage <= 0.0 ? lake.floor_m
            : bracket_lake_curve(lake.vol_curve_m3, storage, ContinuousLake::high_stage_fraction).sample(lake.level_curve_m);
    };
    auto step_lakes = [&](double rain_mm, double dt_days, double factor) {
        const double rain_ms = rain_mm * 0.001 / day_s;
        const int sub = std::max(1, int(std::ceil(dt_days * 6.0)));
        const double sub_s = (dt_days * day_s) / sub;
        for (size_t l = 0; l < n_lakes; ++l) {
            const auto& lake = lakes[l];
            const double inflow = lake.mean_inflow_m3s * factor;
            const double sill_storage = spill_storage_m3[l];
            const auto& volume = lake.vol_curve_m3;
            const auto& level = lake.level_curve_m;
            const double top_span = volume.back() - volume[kLakeSpillKnot];
            const bool single_spill_segment = level[kLakeSpillKnot] <= lake.spill_m && top_span > 0.0;
            const double top_gradient = single_spill_segment ? (level.back() - level[kLakeSpillKnot]) / top_span : 0.0;
            double storage = state.lake_volume_m3[l];
            for (int ss = 0; ss < sub; ++ss) {
                const double net_inflow = inflow + (rain_ms - loss_ms) * lake_area(lake, storage);
                const double available = std::max(0.0, storage + net_inflow * sub_s);
                if (available <= sill_storage) {
                    storage = available;
                    continue;
                }
                // 隐式宽顶堰。溢流解位于满溢库容与本子步可用库容之间。
                double lo = sill_storage, hi = available;
                for (int iter = 0; iter < 24; ++iter) {
                    const double vol = 0.5 * (lo + hi);
                    const double stage = single_spill_segment ? level[kLakeSpillKnot] + top_gradient *
                        std::min(vol - volume[kLakeSpillKnot], ContinuousLake::high_stage_fraction * top_span) : lake_stage(lake, vol);
                    if (vol + sub_s * lake_weir_discharge(lake, stage) < available) lo = vol;
                    else hi = vol;
                }
                storage = 0.5 * (lo + hi);
            }
            state.lake_volume_m3[l] = storage;
        }
    };

    // 陆面产流和湖盆蓄排共用一条时间线，年界不重置库容。
    double q_tot = mean_daily_ro, q_base = mean_daily_ro * kBfi;
    auto step_day = [&](double rain_mm, double temp_c, double dt_days) {
        step_hydrology(rain_mm, temp_c, dt_days, q_tot, q_base);
        step_lakes(rain_mm, dt_days, q_tot / std::max(1e-4, mean_daily_ro));
    };
    auto remember = [&] {
        if (calendar) calendar->starts_.push_back({snow_pack_mm, fast_store_mm, slow_store_mm,
                                                    q_tot, q_base, state.lake_volume_m3});
    };
    int from = 0;
    if (start) {
        from = int(start - calendar->starts_.data());
        snow_pack_mm = start->snow;
        fast_store_mm = start->fast;
        slow_store_mm = start->slow;
        q_tot = start->runoff;
        q_base = start->baseflow;
        state.lake_volume_m3 = start->lakes;
    } else {
        for (size_t i = 0; i < weather.antecedent_rain_mm.size(); ++i)
            step_day(weather.antecedent_rain_mm[i], weather.antecedent_temp_c[i], 1.0);
        remember();
    }
    for (int d = from; d < day; ++d) {
        step_day(weather.rain_mm[d], weather.temp_c[d], 1.);
        remember();
    }
    // 零点继承前一整日结束状态。当天的雨雪只按实际经过的时间参与，部分日永不写回日界。
    if (frac_day > 0.) step_day(weather.rain_mm[day], weather.temp_c[day], frac_day);
    for (size_t l = 0; l < n_lakes; ++l) {
        const auto& lake = lakes[l];
        const double storage = state.lake_volume_m3[l];
        state.lake_stage_m[l] = lake_stage(lake, storage);
        state.lake_area_m2[l] = lake_area(lake, storage);
        state.lake_outflow_m3s[l] = lake_weir_discharge(lake, state.lake_stage_m[l]);
    }

    state.snow_mm = snow_pack_mm;
    state.fast_mm = fast_store_mm;
    state.slow_mm = slow_store_mm;
    state.runoff_mm_day = q_tot;
    state.baseflow_mm_day = q_base;
    state.runoff_factor = std::max(0.04, q_tot / std::max(1e-4, mean_daily_ro));
    state.baseflow_factor = std::max(0.24, q_base / std::max(1e-4, mean_daily_ro * kBfi));
    state.topsoil_saturation = std::clamp(0.14 + 0.58 * (fast_store_mm / std::max(3.5, mean_daily_ro * 2.5)) +
                                          0.24 * std::min(1.25, state.baseflow_factor), 0.0, 1.0);

    // 2. 地下暗河当刻流量
    state.cavity_flow_m3s.resize(cavities.size(), 0.0);
    for (size_t c = 0; c < cavities.size(); ++c) {
        if (!subsurface_network && cavities[c].kind == 0) {
            state.cavity_flow_m3s[c] = cavities[c].flow_mean_m3s * (0.65 * state.baseflow_factor + 0.35 * state.runoff_factor);
        }
    }

    // 3. 求解全岛每条连续河段沿程流量与「正常流 + 浅滩槛托水 + 下游回水曲线」连续水位
    const size_t nr = reaches.size();
    state.reach_flow_m3s.resize(nr);
    std::vector<double> crest_s(nr, 0.0);

    for (size_t r = 0; r < nr; ++r) {
        const auto& rc = reaches[r];
        const size_t ns = rc.stations.size();
        state.reach_flow_m3s[r].resize(ns);

        const double lake_q_add = (rc.from_lake >= 0) ? state.lake_outflow_m3s[rc.from_lake] : 0.0;
        const auto* source = rc.from_lake >= 0 ? &lakes[rc.from_lake] : nullptr;
        const double lake_mean_sub = source ? source->mean_inflow_m3s : 0.0;
        if (source) crest_s[r] = rc.stations[lake_crest_station(rc, *source)].s_m;

        const double storm_excess = smoothstep3((state.runoff_factor - 0.68) / 0.42);
        for (size_t i = 0; i < ns; ++i) {
            const auto& st = rc.stations[i];
            if (rc.is_ephemeral) {
                // 上游暴雨临时山溪：平时雨水全数下渗（干沟 q=0），仅大雨/强融雪超渗时起流走水
                state.reach_flow_m3s[r][i] = (storm_excess > 1e-3) ? (st.q_mean_m3s * state.runoff_factor * storm_excess) : 0.0;
                continue;
            }
            // 常流河由岩溶/裂隙基岩含水层持续补给基流（常态日不干缩成几厘米细水丝；仅久旱极枯日小溪沟水位合理回落）
            const double perennial_w = smoothstep3((st.area_km2 - 0.55) / 2.2);
            const double local_mult = perennial_w * (0.45 * state.runoff_factor + 0.55 * state.baseflow_factor) +
                                      (1.0 - perennial_w) * (0.55 * state.runoff_factor + 0.45 * state.baseflow_factor);
            const double local_release = source ? smoothstep3((st.s_m - crest_s[r] - 2.0) / 14.0) : 1.0;
            const double net_local_q = std::max(0.0, st.q_mean_m3s - lake_mean_sub) * local_mult * local_release;
            const double q_now = std::max(0.0, lake_q_add + net_local_q);
            state.reach_flow_m3s[r][i] = q_now;
        }
    }

    // 同河段并联分流。自然出流在返泉站合流，原有下游与入湖水量不变。
    // 每段只允许一条干路，支洞为盲洞。不得在低水期从断面借水。
    if (subsurface_network) {
        for (size_t i=0; i<nr; ++i) {
            const auto& r = reaches[i];
            if (r.into_cavity < 0) continue;
            auto& q = state.reach_flow_m3s[i];
            const auto& sink = r.stations[r.sink_station];
            const double fraction = cavities[r.into_cavity].flow_mean_m3s / sink.q_mean_m3s;
            const double flow = fraction * *std::min_element(q.begin()+r.sink_station, q.begin()+r.spring_station);
            state.cavity_flow_m3s[r.into_cavity] = flow;
            for (int j=r.sink_station; j<r.spring_station; ++j) q[j] -= flow;
        }
    }

    finalize_water_moment_profiles(state, overrides);
    return state;
}

WaterMomentState IslandBody3D::synthesize_water_moment_from_flows(
        int day, double seconds,
        const std::vector<double>& lake_stage_m,
        const std::vector<double>& lake_volume_m3,
        const std::vector<double>& lake_area_m2,
        const std::vector<double>& lake_outflow_m3s,
        const std::vector<std::vector<double>>& reach_flow_m3s,
        double topsoil_saturation,
        const std::vector<HydraulicNodeOverride>* overrides) const {
    WaterMomentState state;
    state.day = day;
    state.seconds = std::isfinite(seconds) ? std::max(0.0, seconds) : 0.0;
    state.topsoil_saturation = std::isfinite(topsoil_saturation)
            ? std::clamp(topsoil_saturation, 0.0, 1.0)
            : 0.0;

    const size_t nl = lakes.size();
    state.lake_stage_m.resize(nl);
    state.lake_volume_m3.resize(nl, 0.0);
    state.lake_area_m2.resize(nl, 0.0);
    state.lake_outflow_m3s.resize(nl, 0.0);
    for (size_t l = 0; l < nl; ++l) {
        state.lake_stage_m[l] = (l < lake_stage_m.size() && std::isfinite(lake_stage_m[l]))
                ? lake_stage_m[l]
                : lakes[l].floor_m;
        if (l < lake_volume_m3.size() && std::isfinite(lake_volume_m3[l]) && lake_volume_m3[l] > 0.0) {
            state.lake_volume_m3[l] = lake_volume_m3[l];
        }
        if (l < lake_area_m2.size() && std::isfinite(lake_area_m2[l]) && lake_area_m2[l] > 0.0) {
            state.lake_area_m2[l] = lake_area_m2[l];
        }
        if (l < lake_outflow_m3s.size() && std::isfinite(lake_outflow_m3s[l]) && lake_outflow_m3s[l] > 0.0) {
            state.lake_outflow_m3s[l] = lake_outflow_m3s[l];
        }
    }

    const size_t nr = reaches.size();
    state.reach_flow_m3s.resize(nr);
    double sum_q_now = 0.0;
    double sum_q_mean = 0.0;
    for (size_t r = 0; r < nr; ++r) {
        const auto& rc = reaches[r];
        const size_t ns = rc.stations.size();
        state.reach_flow_m3s[r].assign(ns, 0.0);
        if (r < reach_flow_m3s.size()) {
            const auto& src_q = reach_flow_m3s[r];
            const size_t copy_n = std::min(ns, src_q.size());
            for (size_t i = 0; i < copy_n; ++i) {
                if (std::isfinite(src_q[i]) && src_q[i] > 0.0) {
                    state.reach_flow_m3s[r][i] = src_q[i];
                }
            }
            if (copy_n > 0 && copy_n < ns) {
                const double tail_q = state.reach_flow_m3s[r][copy_n - 1];
                for (size_t i = copy_n; i < ns; ++i) {
                    state.reach_flow_m3s[r][i] = tail_q;
                }
            }
        }
        if (!rc.is_ephemeral) {
            for (size_t i = 0; i < ns; ++i) {
                sum_q_now += state.reach_flow_m3s[r][i];
                sum_q_mean += std::max(0.0, rc.stations[i].q_mean_m3s);
            }
        }
    }

    const double est_factor = (sum_q_mean > 1e-4)
            ? std::clamp(sum_q_now / sum_q_mean, 0.04, 8.0)
            : 1.0;
    state.runoff_factor = est_factor;
    state.baseflow_factor = std::clamp(0.24 + 0.76 * est_factor, 0.24, 4.0);

    state.cavity_flow_m3s.assign(cavities.size(), 0.0);
    if (subsurface_network) {
        for (size_t r = 0; r < nr; ++r) {
            const auto& rc = reaches[r];
            if (rc.into_cavity < 0 || size_t(rc.into_cavity) >= cavities.size()) continue;
            if (rc.sink_station < 0 || size_t(rc.sink_station) >= rc.stations.size()) continue;
            const size_t ref_idx = (rc.sink_station > 0) ? size_t(rc.sink_station - 1) : size_t(rc.sink_station);
            const double ref_mean = rc.stations[ref_idx].q_mean_m3s;
            if (ref_mean > 1e-6) {
                const double frac = cavities[rc.into_cavity].flow_mean_m3s / ref_mean;
                state.cavity_flow_m3s[rc.into_cavity] = std::max(0.0, frac * state.reach_flow_m3s[r][ref_idx]);
            }
        }
    } else {
        for (size_t c = 0; c < cavities.size(); ++c) {
            if (cavities[c].kind == 0) {
                state.cavity_flow_m3s[c] = cavities[c].flow_mean_m3s *
                        (0.65 * state.baseflow_factor + 0.35 * state.runoff_factor);
            }
        }
    }

    finalize_water_moment_profiles(state, overrides);
    return state;
}

void IslandBody3D::finalize_water_moment_profiles(
        WaterMomentState& state,
        const std::vector<HydraulicNodeOverride>* overrides) const {
    const size_t nr = reaches.size();
    state.reach_flow_m3s.resize(nr);
    state.reach_stage_m.resize(nr);
    state.reach_max_depth_m.resize(nr);
    state.reach_wet_width_m.resize(nr);
    state.reach_velocity_ms.resize(nr);
    state.reach_overbank_extra_m.clear();
    state.dam_controls.clear();
    state.reach_dam_influence.clear();
    state.max_overbank_extra_m = 0.0;
    state.total_outflow_m3s = 0.0;
    state.total_surface_water_m3 = 0.0;

    std::vector<double> crest_s(nr, 0.0);
    for (size_t r = 0; r < nr; ++r) {
        const auto& rc = reaches[r];
        const size_t ns = rc.stations.size();
        if (state.reach_flow_m3s[r].size() != ns) {
            state.reach_flow_m3s[r].resize(ns, 0.0);
        }
        state.reach_stage_m[r].assign(ns, 0.0);
        state.reach_max_depth_m[r].assign(ns, 0.0);
        state.reach_wet_width_m[r].assign(ns, 0.0);
        state.reach_velocity_ms[r].assign(ns, 0.0);
        if (rc.from_lake >= 0 && size_t(rc.from_lake) < lakes.size() && !rc.stations.empty()) {
            crest_s[r] = rc.stations[lake_crest_station(rc, lakes[rc.from_lake])].s_m;
        }
    }

    // 应用可选动态人工水工节点源汇与关闸截流（抽水器 ±Q 与水坝蓄水控泄，沿下游河段守恒传递）
    struct CrestOverride { double crest = -1e9; double inflow = 0.0; bool closed = false; };
    std::vector<std::vector<CrestOverride>> station_crest_override;
    if (overrides && !overrides->empty()) {
        station_crest_override.resize(nr);
        for (size_t r = 0; r < nr; ++r) station_crest_override[r].resize(reaches[r].stations.size());
        for (const auto& ov : *overrides) {
            if (ov.reach_id < 0 || size_t(ov.reach_id) >= nr) continue;
            const size_t ns = reaches[ov.reach_id].stations.size();
            if (ov.station_id < 0 || size_t(ov.station_id) >= ns) continue;
            if (ov.crest_elev_m > -1e8) {
                if (state.reach_dam_influence.empty()) {
                    state.reach_dam_influence.resize(nr);
                    state.reach_overbank_extra_m.resize(nr);
                    for (size_t r = 0; r < nr; ++r) {
                        state.reach_dam_influence[r].assign(reaches[r].stations.size(), -1);
                        state.reach_overbank_extra_m[r].resize(reaches[r].stations.size());
                    }
                }
                auto& control = station_crest_override[ov.reach_id][ov.station_id];
                control.crest = std::max(control.crest, ov.crest_elev_m);
                control.inflow = std::max(control.inflow, state.reach_flow_m3s[ov.reach_id][ov.station_id]);
                control.closed = control.closed || ov.gate_width_m == 0.0;
            }
            double dq = ov.source_sink_m3s;
            if (ov.gate_width_m == 0.0) {
                dq -= state.reach_flow_m3s[ov.reach_id][ov.station_id];
            }
            if (std::abs(dq) > 1e-6) {
                int cur_r = ov.reach_id, cur_s = ov.station_id;
                for (int hop = 0; hop < 16 && cur_r >= 0 && size_t(cur_r) < nr; ++hop) {
                    auto& qv = state.reach_flow_m3s[cur_r];
                    for (size_t si = size_t(std::max(0, cur_s)); si < qv.size(); ++si) {
                        qv[si] = std::max(0.0, qv[si] + dq);
                    }
                    const auto& rc = reaches[cur_r];
                    cur_s = rc.down_station;
                    cur_r = rc.down_reach;
                }
            }
        }
    }

    // 确保按自下游干流向上游支流的拓扑序遍历（天然生成的 reaches 本身已满足 down_reach < r，保持原序逐比特零偏差）
    std::vector<size_t> reach_order(nr);
    std::iota(reach_order.begin(), reach_order.end(), size_t(0));
    bool already_downstream_first = true;
    for (size_t r = 0; r < nr; ++r) {
        const int dr = reaches[r].down_reach;
        if (dr >= 0 && size_t(dr) < nr && size_t(dr) >= r) {
            already_downstream_first = false;
            break;
        }
    }
    if (!already_downstream_first) {
        std::vector<uint8_t> visit_state(nr, 0);
        std::vector<size_t> sorted;
        sorted.reserve(nr);
        std::function<void(size_t)> visit_downstream = [&](size_t u) {
            visit_state[u] = 1;
            const int dr = reaches[u].down_reach;
            if (dr >= 0 && size_t(dr) < nr && visit_state[size_t(dr)] == 0) {
                visit_downstream(size_t(dr));
            }
            visit_state[u] = 2;
            sorted.push_back(u);
        };
        for (size_t r = 0; r < nr; ++r) {
            if (visit_state[r] == 0) visit_downstream(r);
        }
        reach_order = std::move(sorted);
    }

    // 自下游干流向上游支流反推回水顶托连续水位（保证汇口与湖口处水位 100% 连续无跌落断崖！）
    for (size_t r : reach_order) {
        const auto& rc = reaches[r];
        const size_t ns = rc.stations.size();
        const ContinuousLake* source = (rc.from_lake >= 0 && size_t(rc.from_lake) < lakes.size())
                ? &lakes[rc.from_lake]
                : nullptr;
        const double source_stage = (source && size_t(rc.from_lake) < state.lake_stage_m.size())
                ? state.lake_stage_m[rc.from_lake]
                : -1e9;
        const double source_flow = (source && size_t(rc.from_lake) < state.lake_outflow_m3s.size())
                ? state.lake_outflow_m3s[rc.from_lake]
                : 0.0;
        const double outlet_s = crest_s[r];
        const bool has_into_lake = (rc.into_lake >= 0 &&
                size_t(rc.into_lake) < lakes.size() &&
                size_t(rc.into_lake) < state.lake_stage_m.size());
        double down_stage = -1e9;
        int dam = -1;
        if (has_into_lake) {
            down_stage = state.lake_stage_m[rc.into_lake];
        } else if (rc.down_reach >= 0 && size_t(rc.down_reach) < nr &&
                rc.down_station >= 0 && size_t(rc.down_station) < state.reach_stage_m[rc.down_reach].size()) {
            down_stage = state.reach_stage_m[rc.down_reach][rc.down_station];
            if (!state.reach_dam_influence.empty()) dam = state.reach_dam_influence[rc.down_reach][rc.down_station];
        }

        const double receiving_stage = down_stage;
        bool bay = has_into_lake;
        for (int i = int(ns) - 1; i >= 0; --i) {
            const auto& st = rc.stations[i];
            const double q = state.reach_flow_m3s[r][i];
            // 只从河口连续向上辨认湖湾。越过第一道天然河岸后，局部低洼不能重置边界。
            // 固定几何边界，涨水时不能突然把有流速的断面重置成静水。
            const bool terminal = size_t(i + 1) == ns;
            bay = bay && dam < 0 && (terminal || ((!source || st.s_m > outlet_s) &&
                st.z_orig <= std::min(lakes[rc.into_lake].spill_m, receiving_stage)));
            const bool joined = rc.down_reach >= 0 && receiving_stage > -1.e8;
            // 直排岛缘的天然溢流同样逐段结算摩阻，末站取自由出流的正常水位。
            const bool free_outlet = source && source_flow > 1.e-5 && source_stage > source->spill_m && dam < 0;
            double stage_local;
            bool backwater = false;
            if (bay || (joined && terminal && q > 1.e-4)) {
                stage_local = receiving_stage;
            } else if (q <= 1e-4) {
                const double dry_stage = rc.is_ephemeral
                                             ? (st.z_thalweg - 0.45)
                                             : ((st.z_sill > st.z_thalweg + 0.15) ? (st.z_sill - 0.02) : (st.z_thalweg - 0.05));
                stage_local = dry_stage;
            } else if ((has_into_lake || joined || free_outlet) && dam < 0 && !terminal) {
                // 河口和支流汇口从已知尾水位逐段解复合断面摩阻。
                const double ds = rc.stations[i + 1].s_m - st.s_m;
                backwater = true;
                stage_local = backwater_stage(st, q, ds, down_stage);
            } else {
                // 复合自收束抛物线内槽（A(d) ∝ d^1.65, Rh ∝ d -> Q/Q_bf = (d/d_bf)^2.317）与弯道/浅滩槛水力耦合求解
                const double q_bf = std::max(0.05, st.q_bf_m3s);
                const double q_ratio = q / q_bf;
                const double pool_excess = std::max(0.0, st.d_max_m - st.d_bf_m);
                const double d_norm = (q_ratio <= 1.0)
                                          ? (st.d_bf_m * std::pow(q_ratio, 0.432) + pool_excess)
                                          : (st.d_max_m + 0.52 * st.d_bf_m * (std::pow(q_ratio, 0.60) - 1.0));
                const double stage_norm = st.z_thalweg + d_norm;
                const double sill_b = std::max(1.25, .60 * st.w_bf_m);
                const double h_over_sill = std::pow(q / (1.55 * sill_b), 2.0 / 3.0);
                const double stage_sill = st.z_sill + h_over_sill;
                stage_local = std::max(stage_norm, stage_sill);
            }
            double stage = (rc.is_ephemeral && q <= 1e-4) ? stage_local : std::max(stage_local, down_stage);
            if (source && !bay) {
                if (source_flow > 1e-5 && source_stage > source->spill_m) {
                    // 宽顶堰的临界水深为堰上总水头的 2/3，余下 1/3 转为流速水头。
                    const double funnel = std::clamp(2. * source->outlet_width_m, 15., 40.);
                    const double mix = smoothstep3((st.s_m - outlet_s) / funnel);
                    const double drawdown = (source_stage - source->spill_m) / 3.;
                    const double available = source_stage - mix * drawdown;
                    // 自由跌水段从临界水深进入下游。缓流近似不能把已转换的速度水头加回堰后。
                    if (free_outlet) stage = std::min(stage, available);
                    stage = available + mix * (stage - available);
                } else {
                    const double mix = smoothstep3((st.s_m - outlet_s - 4.0) / 32.0);
                    // 湖面未达溢槛时，湖侧引线仍由湖水水平回填。堰后孤潭以
                    // 本地槽底与下游回水为准，不把湖水跨越干槛送往下游。
                    if (st.s_m <= outlet_s) stage = source_stage;
                    else {
                        const double dry = std::min(source_stage, st.z_thalweg - 0.03);
                        stage = dry + mix * (stage - dry);
                        // 下游孤潭的静水面可向上游回填到实床，不能随退水插值
                        // 在同一潭内反坡。到槛前仍受湖水上限约束。
                        if (dam < 0 && !rc.is_ephemeral)
                            stage = std::max(stage, std::min(source_stage, down_stage));
                    }
                }
            }
            if (has_into_lake) {
                if (source && dam < 0) stage = std::min(source_stage, stage);
                stage = bay ? receiving_stage : std::max(down_stage, stage);
            }
            if (dam >= 0 && !(down_stage > stage_local && stage >= stage_local && (!rc.is_ephemeral || q > 1e-4))) dam = -1;
            const auto* control = station_crest_override.empty() ? nullptr : &station_crest_override[r][i];
            if (control && control->crest > -1e8 &&
                (q > 1e-5 || control->inflow > 1e-5 || stage > st.z_thalweg + 1e-3)) {
                const double weir_b = std::max(2.0, st.w_bf_m);
                const double h_weir = (q > 1e-4) ? std::pow(q / (1.705 * weir_b), 2.0 / 3.0) : 0.0;
                const double crest_head = control->crest + h_weir;
                if (crest_head > stage) {
                    const bool blocks = control->closed || (size_t(i + 1) < ns &&
                        (state.reach_flow_m3s[r][i + 1] <= 1e-5 || crest_head > state.reach_stage_m[r][i + 1] + 0.35));
                    dam = int(state.dam_controls.size());
                    state.dam_controls.push_back({int(r), i, blocks});
                    stage = crest_head;
                }
            }
            if (!state.reach_dam_influence.empty()) state.reach_dam_influence[r][i] = dam;
            state.reach_stage_m[r][i] = stage;
            const double step_s = (i > 0) ? std::max(1.0, st.s_m - rc.stations[i - 1].s_m) : 15.0;
            const double backwater_len = std::max(45.0, 1.8 * st.d_max_m / std::max(0.0015, st.slope));
            const double decay = std::clamp(-std::expm1(-step_s / backwater_len), 0.04, 0.45);
            // 自由排向岛缘的常流河也受下一站实水面顶托。衰减的是人工壅水
            // 的附加影响，不能让同一深潭的上游水位反低于下游。
            down_stage = has_into_lake || joined || free_outlet || (!rc.is_ephemeral && dam < 0)
                ? stage : stage - std::max(0.0, stage - stage_local) * decay;

            const double d_max = std::max(0.0, state.reach_stage_m[r][i] - st.z_thalweg);
            state.reach_max_depth_m[r][i] = d_max;
            if (d_max <= 0.0) {
                state.reach_wet_width_m[r][i] = 0.0;
                state.reach_velocity_ms[r][i] = 0.0;
            } else {
                const double bank_depth = backwater ? st.d_max_m : std::max(0.25, st.d_max_m);
                double w_wet = d_max < bank_depth
                    ? st.w_bf_m * std::pow(d_max / bank_depth, 0.46)
                    : st.w_bf_m + (st.w_fp_m - st.w_bf_m) * inundated_fraction(d_max - bank_depth, bank_depth);
                if (dam >= 0) {
                    const double overbank_h = std::max(0.0, stage - (st.z_thalweg + st.d_max_m));
                    if (overbank_h > 0.05) {
                        const double extra = std::clamp(overbank_h * 28.0, 0.0, 220.0);
                        state.reach_overbank_extra_m[r][i] = extra;
                        state.max_overbank_extra_m = std::max(state.max_overbank_extra_m, extra);
                        const double thal_n = 0.28 * st.w_bf_m * st.asymmetry;
                        const double radius = 0.5 * st.w_fp_m + extra;
                        const int steps = std::max(1, int(std::ceil((radius + std::abs(thal_n)) / 12.0)));
                        double connected_width = 0.0;
                        for (double edge : {-radius, radius}) {
                            double prev_bed = st.z_thalweg;
                            const double step = std::abs(edge - thal_n) / steps;
                            for (int j = 1; j <= steps; ++j) {
                                const double n = thal_n + (edge - thal_n) * j / steps;
                                const auto ground = sample_surface_impl(st.x - st.tz * n, st.z + st.tx * n, SurfaceDetail::bed);
                                if (!ground.land) break;
                                if (ground.ground_y >= stage) {
                                    connected_width += step * (stage - prev_bed) / (ground.ground_y - prev_bed);
                                    break;
                                }
                                connected_width += step;
                                prev_bed = ground.ground_y;
                            }
                        }
                        w_wet = connected_width;
                    }
                }
                const bool flat_sheet = backwater && st.d_max_m == 0.;
                const double area_wet = std::max(0.05, (flat_sheet ? 1. : 0.64) * w_wet * d_max);
                state.reach_wet_width_m[r][i] = w_wet;
                state.reach_velocity_ms[r][i] = bay ? 0.0 : q / area_wet;
                if (!bay) state.total_surface_water_m3 += area_wet * step_s;
            }
        }
        if (rc.down_reach < 0 && rc.into_lake < 0 && !state.reach_flow_m3s[r].empty()) {
            state.total_outflow_m3s += state.reach_flow_m3s[r].back();
        }
    }
    for (double lv : state.lake_volume_m3) state.total_surface_water_m3 += lv;
}

std::vector<DeepReachMetric> IslandBody3D::measure_deep_reaches(const WaterMomentState& water, double depth_threshold_m) const {
    std::vector<DeepReachMetric> results;
    for (size_t r = 0; r < reaches.size(); ++r) {
        const auto& rc = reaches[r];
        if (rc.is_ephemeral || (!rc.is_main_stem && rc.order < 2)) continue;
        const auto& depths = water.reach_max_depth_m[r];
        const auto& widths = water.reach_wet_width_m[r];
        const auto& flows = water.reach_flow_m3s[r];

        DeepReachMetric best;
        best.reach_id = int(r);
        best.threshold_m = depth_threshold_m;

        int run_start = -1;
        for (int i = 0; i <= int(rc.stations.size()); ++i) {
            bool in_lake_backwater = false;
            if (i < int(rc.stations.size()) && rc.into_lake >= 0 && size_t(rc.into_lake) < lakes.size()) {
                const double lk_sp = lakes[rc.into_lake].spill_m;
                if (rc.stations[i].z_thalweg < lk_sp + 1.2 || (rc.length_m - rc.stations[i].s_m) < 180.0) {
                    in_lake_backwater = true;
                }
            }
            const bool deep = (i < int(rc.stations.size())) && !in_lake_backwater &&
                              (depths[i] >= depth_threshold_m) && (flows[i] > 1e-3);
            if (deep && run_start < 0) {
                run_start = i;
            } else if (!deep && run_start >= 0) {
                const int i0 = run_start, i1 = i - 1;
                double len = rc.stations[i1].s_m - rc.stations[i0].s_m;
                // 线性内插两端跨越 threshold_m 的亚站距弧长
                if (i0 > 0 && depths[i0] > depths[i0 - 1]) {
                    len += (rc.stations[i0].s_m - rc.stations[i0 - 1].s_m) *
                           (depths[i0] - depth_threshold_m) / (depths[i0] - depths[i0 - 1]);
                }
                if (i1 + 1 < int(rc.stations.size()) && depths[i1] > depths[i1 + 1]) {
                    len += (rc.stations[i1 + 1].s_m - rc.stations[i1].s_m) *
                           (depths[i1] - depth_threshold_m) / (depths[i1] - depths[i1 + 1]);
                }
                if (len > best.max_continuous_len_m) {
                    const int mid = (i0 + i1) / 2;
                    best.max_continuous_len_m = len;
                    best.mid_wet_width_m = widths[mid];
                    double pk = 0.0;
                    for (int k = i0; k <= i1; ++k) pk = std::max(pk, depths[k]);
                    best.peak_depth_m = pk;
                    best.inflow_m3s = flows[i0];
                    best.outflow_m3s = flows[i1];
                    best.center_x = rc.stations[mid].x;
                    best.center_z = rc.stations[mid].z;
                }
                run_start = -1;
            }
        }
        if (best.max_continuous_len_m > 0.0 || rc.is_main_stem) results.push_back(best);
    }
    std::sort(results.begin(), results.end(), [](const DeepReachMetric& a, const DeepReachMetric& b) {
        return a.max_continuous_len_m > b.max_continuous_len_m;
    });
    return results;
}

std::pair<double, double> IslandBody3D::evaluate_continuous_water(double x, double z,
                                                                  const ContinuousSurfaceSample& surf,
                                                                  const WaterMomentState& water, int32_t* wet_lake,
                                                                  double query_bed_y, bool /*material_only*/, int* flooded_lakes,
                                                                  double* throat_river_w, WaterSection* section) const {
    if (section) *section = {};
    int32_t local_lake;
    if (throat_river_w && !wet_lake) wet_lake = &local_lake;
    if (throat_river_w) *throat_river_w = 1.;
    if (flooded_lakes) *flooded_lakes = 0;
    if (wet_lake) *wet_lake = -1;
    if (!surf.land || buckets.empty()) return {surf.ground_y - 25.0, -25.0};
    const double ground = std::isfinite(query_bed_y) ? std::min(surf.ground_y, query_bed_y) : surf.ground_y;
    const bool excavated = ground < surf.ground_y;

    const int bc = std::clamp(int(std::floor((x - x0_m) / CHUNK_SIZE_M)), 0, bucket_cols - 1);
    const int br = std::clamp(int(std::floor((z - z0_m) / CHUNK_SIZE_M)), 0, bucket_rows - 1);

    // 桶在构建时已包含河槽和湖盆的外缘缓冲，跨块查询仍看到同一批局部要素。
    const auto& bucket = buckets[size_t(br) * bucket_cols + bc];
    struct Cand {
        int rid, sid;
        double t, n, d2, extra;
        double depth = -1.e9, weight = 0.;
    };
    std::array<Cand, 6> cands{};
    int nc = 0;
    auto project = [&](int32_t code, bool overbank, Cand& c) {
        const int rid = code >> 16, sid = code & 0xFFFF;
        if (size_t(rid) >= water.reach_stage_m.size()) return false;
        const auto* extra = overbank ? &water.reach_overbank_extra_m[rid] : nullptr;
        if (extra && std::max((*extra)[sid], (*extra)[sid + 1]) <= 0.0) return false;
        const auto& st = reaches[rid].stations;
        double t = 0.0, n = 0.0, d2 = 0.0;
        project_to_segment(x, z, st[sid].x, st[sid].z, st[sid + 1].x, st[sid + 1].z, t, n, d2);
        if (!water.reach_dam_influence.empty()) {
            int arc = sid;
            project_river_curve(st, x, z, arc, t, n, d2);
            if (arc != sid || !restrict_dam_projection(*this, water, rid, sid, x, z, t)) return false;
        }
        const double extra_r = extra ? (1.0 - t) * (*extra)[sid] + t * (*extra)[sid + 1] : 0.0;
        const double radius = 0.5 * std::max(st[sid].w_fp_m, st[sid + 1].w_fp_m) + 24.0 + extra_r;
        if (d2 > radius * radius || (overbank && extra_r <= 0.0)) return false;
        c = {rid, sid, t, n, d2, extra_r};
        return true;
    };
    if (!bucket.reach_segs.empty()) {
        for (int32_t code : bucket.reach_segs) {
            Cand c;
            if (!project(code, false, c)) continue;
            auto slot = std::find_if(cands.begin(), cands.begin() + nc, [&](const Cand& a) { return a.rid == c.rid; });
            if (slot == cands.begin() + nc && nc < int(cands.size())) {
                cands[nc++] = c;
            } else {
                if (slot == cands.end()) {
                    slot = std::max_element(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.d2 < b.d2; });
                }
                if (c.d2 < slot->d2) *slot = c;
            }
        }
    }
    std::vector<Cand> flooded;
    if (water.max_overbank_extra_m > 0.0) {
        std::vector<int32_t> segments;
        const double pad = water.max_overbank_extra_m;
        const int r0 = std::max(0, int(std::floor((z - z0_m - pad) / CHUNK_SIZE_M)));
        const int r1 = std::min(bucket_rows - 1, int(std::floor((z - z0_m + pad) / CHUNK_SIZE_M)));
        const int c0 = std::max(0, int(std::floor((x - x0_m - pad) / CHUNK_SIZE_M)));
        const int c1 = std::min(bucket_cols - 1, int(std::floor((x - x0_m + pad) / CHUNK_SIZE_M)));
        for (int r = r0; r <= r1; ++r) {
            for (int col = c0; col <= c1; ++col) {
                const auto& entries = buckets[size_t(r) * bucket_cols + col].reach_segs;
                segments.insert(segments.end(), entries.begin(), entries.end());
            }
        }
        std::sort(segments.begin(), segments.end());
        for (auto it = segments.begin(), end = std::unique(segments.begin(), segments.end()); it != end; ++it) {
            Cand c;
            if (project(*it, true, c)) flooded.push_back(c);
        }
    }

    double best_stage = -1e9;
    double best_signed_depth = -1e9;

    // 河口与湖侧使用同一条沿程水线。平水段和河口端斜率为零，保持各站解值且不超调。
    auto channel_stage = [&](int rid, int sid, double t) {
        const auto& reach = reaches[rid];
        const auto& st = reach.stations;
        const auto& h = water.reach_stage_m[rid];
        const double dh = h[sid + 1] - h[sid];
        if (reach.into_lake < 0) return h[sid] + t * dh;
        auto gradient = [&](int i) {
            if (i == 0 || size_t(i + 1) == st.size()) return 0.;
            const double a = (h[i] - h[i-1]) / std::max(1.e-9, st[i].s_m - st[i-1].s_m);
            const double b = (h[i+1] - h[i]) / std::max(1.e-9, st[i+1].s_m - st[i].s_m);
            return a*b > 0. ? 2.*a*b/(a+b) : 0.;
        };
        const double ds = st[sid + 1].s_m - st[sid].s_m;
        return h[sid] + smoothstep3(t)*dh +
            ds*t*(1.-t)*((1.-t)*gradient(sid) - t*gradient(sid+1));
    };
    auto channel_weight = [](double n, double half, double asym) {
        const double side = n < asym ? half + asym : half - asym;
        return 1. - smoothstep3(std::abs(n - asym) / std::max(1.e-6, side));
    };

    // 出口权重和水位归属分别求解。整条槛前引线保持静水，过槛才开始加速。
    // 动水先占据内槽，再展至谷肩。即使湖水与河水相差不足 1 mm，权重仍连续。
    double current = 1.;
    if (surf.reach_id >= 0 && size_t(surf.reach_id) < reaches.size()) {
        const auto& rc = reaches[surf.reach_id];
        if (rc.from_lake >= 0 && size_t(rc.from_lake) < water.lake_stage_m.size()) {
            const auto& lk = lakes[rc.from_lake];
            const double run = std::clamp(2. * lk.outlet_width_m, 15., 40.);
            const double across = std::abs(surf.reach_n_m) / std::max(1., .5 * lk.outlet_width_m);
            const double t = (surf.reach_s_m - lk.outlet_crest_s_m) / run;
            current = smoothstep3(t - .35 * smoothstep3(across) * (1. - smoothstep3(t)));
        }
    }
    int storage = -1;
    // 湖水的带符号深度同时受实床和通往同一湖盆的分水梁约束。
    for (int32_t lid : bucket.lake_ids) {
        if (size_t(lid) >= water.lake_stage_m.size() || water.lake_volume_m3[lid] <= 1.0) continue;
        const auto& lk = spatial_lake(lid);
        const double stg = water.lake_stage_m[lid];
        if (ground > stg + 1.0) continue;
        const double field = lake_storage::sample_lake_access(lk, x, z);
        if (!excavated && field >= stg + 1.15) continue;
        // 动态岸线由同一连通场的连续余头与实床相交。禁止在外域标签交界
        // 把整根水柱判干。挖开终点时仍需从自然种子穿过实际中途阻水脊。
        double ridge = field;
        double crest = field - lake_storage::sample_lake_spill_loss(lk, x, z);
        if (excavated || lk.access.head.empty()) {
            ridge = lake_path_ridge(lk, bucket, x, z, &crest, excavated ? ground :
                std::numeric_limits<double>::quiet_NaN(), stg);
        }
        if (!std::isfinite(ridge)) continue;
        const double head = stg - ridge;
        // 盆内越过局部高点后恢复静水等势面。外坡只保留扣除损失的可用水头。
        const double support = smoothstep3(head / std::max(1.e-6,lk.level_curve_m.back()-lk.spill_m));
        double sd = std::min(stg-ground, head + support * std::max(0.,ridge-ground));
        if (excavated || lk.access.head.empty())
            sd = lake_storage::lake_surface_stage(stg, ground, ridge, crest) - ground;
        // 投影由完整河谷的候选断面给出。地表材质标签在漫滩外缘及多河交叠处
        // 会消失或换河，不能借它决定静水是否允许越槛。
        bool outlet = false;
        if (lk.out_reach >= 0) {
            for (int k=0; k<nc; ++k) {
                auto c=cands[k];
                if (c.rid != lk.out_reach) continue;
                const auto& st=reaches[c.rid].stations;
                project_river_curve(st,x,z,c.sid,c.t,c.n,c.d2);
                const double along=st[c.sid].s_m+c.t*(st[c.sid+1].s_m-st[c.sid].s_m)-lk.outlet_crest_s_m;
                outlet = along > 0.;
                if (outlet) {
                    // 同一断面横向共用水头，谷肩在水位与实床的交线上收尖。
                    // 过堰后的速度水头已在沿程求解，不能再对水深乘横向衰减。
                    const double plain=.5*((1.-c.t)*st[c.sid].w_fp_m+c.t*st[c.sid+1].w_fp_m);
                    const double share=smoothstep3((plain+24.-std::abs(c.n))/14.);
                    sd-=share*std::max(0.,sd-(channel_stage(c.rid,c.sid,c.t)-ground));
                }
                break;
            }
        }
        const bool stored = ridge <= crest + .0005 && !outlet;
        if (flooded_lakes && sd > 0. && stored) ++*flooded_lakes;
        if (sd > best_signed_depth) {
            best_signed_depth = sd;
            best_stage = ground + sd;
            storage = stored ? lid : -1;
            if (wet_lake) *wet_lake = sd > 0. ? storage : -1;
        }
    }

    // 2. 连续河段沿程水位场求交（严格校验分水梁与邻河隔离，绝不跨谷漫淹隔壁河道！）
    auto evaluate_reach = [&](Cand& c) {
        const auto& reach = reaches[c.rid];
        const auto axis = water.reach_dam_influence.empty()
            ? project_river_curve(reach.stations, x, z, c.sid, c.t, c.n, c.d2)
            : river_curve(reach.stations[c.sid], reach.stations[c.sid + 1], c.t);
        const auto& depths = water.reach_max_depth_m[c.rid];
        const auto& flows = water.reach_flow_m3s[c.rid];
        const double d_here = (1.0 - c.t) * depths[c.sid] + c.t * depths[c.sid + 1];
        const double q_here = (1.0 - c.t) * flows[c.sid] + c.t * flows[c.sid + 1];
        if (d_here <= 1e-3 && q_here <= 1e-5) return;
        const auto& st_vec = reaches[c.rid].stations;
        const auto& sa = st_vec[c.sid];
        const auto& sb = st_vec[c.sid + 1];
        const double stg = channel_stage(c.rid, c.sid, c.t);
        const double cx = axis.x, cz = axis.z;
        const double hw_bf = 0.5 * (sa.w_bf_m + c.t * (sb.w_bf_m - sa.w_bf_m));
        const double asym = (sa.asymmetry + c.t * (sb.asymmetry - sa.asymmetry)) * 0.56 * hw_bf;
        const double tx = axis.dx, tz = axis.dz;
        const double tl = std::max(1e-6, std::hypot(tx, tz));
        const double nx_ch = -tz / tl, nz_ch = tx / tl;
        const double thal_x = cx + nx_ch * asym;
        const double thal_z = cz + nz_ch * asym;

        double max_r = 0.5 * (sa.w_fp_m + c.t * (sb.w_fp_m - sa.w_fp_m)) + c.extra;
        if (c.extra > 0.0 && (std::abs(c.n) >= max_r || ground >= stg)) return;
        double max_ridge = -1e9;
        if (c.extra > 0.0) {
            const int steps = std::max(1, int(std::ceil(std::hypot(x - thal_x, z - thal_z) / 12.0)));
            for (int i = 0; i < steps; ++i) {
                const double f = double(i) / steps;
                const auto bed = sample_surface_impl(thal_x + f * (x - thal_x), thal_z + f * (z - thal_z), SurfaceDetail::bed);
                if (!bed.land || bed.ground_y >= stg) return;
                max_ridge = std::max(max_ridge, bed.ground_y);
            }
        } else if (std::abs(c.n) > 0.20 * hw_bf) {
            // 过了平岸线还要复核同一条岸肩。只沿查询距离等分会让采样点随
            // 终点滑离窄脊，在同一干脊背后反复放出和收回整根水柱。
            const double shoulder = std::copysign(hw_bf,c.n)-asym;
            if (solution_bed && std::abs(c.n)>hw_bf && ground<stg) {
                // 平岸过渡带可能在肩线内侧隆起。用肩线及其最后四分段的中点
                // 固定取样，不让外滩的投影跨过这条低脊后重新出现水带。
                for (double part : {.875, 1.}) {
                    const double f = part * shoulder / (c.n - asym);
                    const double y = sample_surface_impl(thal_x + f*(x-thal_x), thal_z + f*(z-thal_z),
                                                         SurfaceDetail::bed).ground_y;
                    max_ridge = std::max(max_ridge, y);
                }
            }
            for (double f : {0.25, 0.5, 0.75}) {
                const double y = sample_surface_impl(thal_x + f * (x - thal_x), thal_z + f * (z - thal_z), SurfaceDetail::bed).ground_y;
                max_ridge = std::max(max_ridge, y);
            }
        }
        // 在实际漫滩接回母床前连续收水。
        const bool valley = reach.into_lake >= 0 && c.extra == 0.;
        const double fade_width = valley ? std::max(.5, max_r - .5 * hw_bf) :
            std::clamp(max_r - .75 * hw_bf, .5, 8.);
        // 洪水可以沿连通实床淹过名义漫滩。在坡肩回接母床的 10 m 内消散余头，
        // 不在低于当日水位的窄槽内收束。人工坝仍使用求解器给出的淹没域。
        const bool natural = solution_bed && water.reach_dam_influence.empty();
        const double edge_at = natural ? (max_r + 10. - std::abs(c.n)) / 10. :
            (max_r - std::abs(c.n)) / fade_width;
        double edge = (natural || valley) ? smoothstep3(edge_at) : smoothstep5(edge_at);
        // 落水漏斗与返泉潭会越出窄河的漫滩线。洞口实床已被同一半径的溶蚀
        // 形态切低，不能在还没到达潭岸时按未溶蚀的河宽把水截断。
        if (solution_bed && subsurface_network && reach.into_cavity >= 0 && c.extra == 0.) {
            const auto& cv=cavities[reach.into_cavity];
            for (const auto* pit : {&cv.nodes.front(), &cv.nodes.back()}) {
                const double radius=std::max(18.,pit->rx_m*3.2);
                const double d=std::hypot(x-pit->x,z-pit->z);
                if (d<radius) edge=std::max(edge,smoothstep3((radius-d)/(.5*radius)));
            }
        }
        double sd = stg - ground;
        // 只让高出水位的干脊降低有效水面，连续过渡到零水深。
        const double bank = smoothstep3((std::abs(c.n) - 0.20 * hw_bf) / std::max(1.0, 0.8 * hw_bf));
        if (c.extra > 0.0) sd = std::min(sd, 2.0 * (stg - max_ridge));
        else sd -= bank * std::max(0.0, sd - 2.0 * (stg - max_ridge));
        // 漫滩入水时仅侧向消散动水高于静水的余头，不缩短湖水水柱。
        const double base = storage >= 0 && receiving_bay(*this, reach) == storage
            ? std::max(-.03, best_signed_depth) : -.03;
        // 接坡段的过水范围由未挖的来水路径决定。仅挖低末点不能让一条
        // 本来已收干的侧向水舌延伸进另一条干沟。槽内仍按改后床高求交。
        if (excavated && natural && std::abs(c.n) > max_r && edge < 1. && base <= 0.) {
            const double supply = std::min(sd, stg - surf.ground_y);
            const double lateral = base + (supply - base) * edge;
            if (lateral <= 0.) sd = std::min(sd, supply);
        }
        if (sd > base) sd = base + (sd - base) * edge;
        c.depth = sd;
        c.weight = channel_weight(c.n, hw_bf, asym);
    };
    for (int k = 0; k < nc; ++k) evaluate_reach(cands[k]);
    for (auto& c : flooded) evaluate_reach(c);

    auto merge_reach = [&](const Cand& c) {
        const auto& reach = reaches[c.rid];
        double sd = c.depth;
        if (sd <= best_signed_depth) return;
        if (reach.down_reach >= 0 && nc > 1 && water.reach_dam_influence.empty()) {
            // 对正在汇流的主、支流，支流高于主河的水头在主河岸内逐渐释放。
            // 以偏心深泓为主河水位边界，避免支流横断面越过汇口覆盖下游。
            for (int k = 0; k < nc; ++k) {
                const auto& host = cands[k];
                // 主槽水柱在零点两侧用同一横向权重。过零就退出会把
                // 支沟整根水柱重新放到主槽肩部，制造湿湿跳变。
                if (host.rid != reach.down_reach) continue;
                // 汇口端盖延伸到汇入点下游时，已在主河断面内的支流水柱
                // 只能受本断面水位支撑。出口两侧也不能把上游支沟水位带过陡段。
                if (solution_bed && reach.down_station >= 0 && host.sid >= reach.down_station &&
                    size_t(reach.down_station) < water.reach_stage_m[host.rid].size() && host.depth > -1.e8) {
                    const auto& v=reaches[host.rid].stations;
                    const double plain=.5*((1.-host.t)*v[host.sid].w_fp_m + host.t*v[host.sid+1].w_fp_m);
                    const double share=smoothstep3((plain+20.-std::abs(host.n))/10.);
                    const double excess=std::max(0.,channel_stage(c.rid,c.sid,c.t)-
                        water.reach_stage_m[host.rid][reach.down_station]);
                    const double limit=channel_stage(host.rid,host.sid,host.t)+excess-ground;
                    sd-=share*(1.-c.weight)*std::max(0.,sd-limit);
                }
                sd -= host.weight * std::max(0., sd - std::max(0., host.depth));
                break;
            }
        }
        const double eff_stage = ground + sd;
        if (sd > best_signed_depth) {
            best_signed_depth = sd;
            best_stage = eff_stage;
            if (section) {
                const auto& v=reach.stations;
                *section={c.rid, v[c.sid].s_m+c.t*(v[c.sid+1].s_m-v[c.sid].s_m), c.n,
                          channel_stage(c.rid,c.sid,c.t)};
            }
            // 按连通湖盆和 2 mm 床高量化精度判定水体归属。保留完整的水动力余头。
            if (wet_lake) *wet_lake = storage >= 0 && receiving_bay(*this,reach) == storage &&
                ground < water.lake_stage_m[storage] && eff_stage <= water.lake_stage_m[storage]+.002 ? storage : -1;
        }
    };
    for (int k = 0; k < nc; ++k) merge_reach(cands[k]);
    for (const auto& c : flooded) merge_reach(c);

    if (throat_river_w) *throat_river_w = wet_lake && *wet_lake >= 0 ? 0. : current;
    if (best_stage < -1e8) return {surf.ground_y - 25.0, -25.0};
    return {best_stage, best_signed_depth};
}

std::vector<uint8_t> IslandBody3D::serialize_zib1(bool paged) const {
    if (pages || (paged && !subsurface_network)) throw std::invalid_argument("ZIB1 分页写出需要完整 v4 实体");
    std::vector<std::vector<uint8_t>> blocks;
    std::vector<uint8_t> payload;
    payload.reserve(size_t(rows) * size_t(cols) * 8);

    pod_write(payload, seed);
    pod_write(payload, node_id);
    pod_write(payload, int32_t(island_id));
    pod_write(payload, int32_t(rows));
    pod_write(payload, int32_t(cols));
    pod_write(payload, x0_m);
    pod_write(payload, z0_m);
    pod_write(payload, spacing_m);
    pod_write(payload, rim_m);
    pod_write(payload, cliff_m);
    pod_write(payload, max_shore_m);
    pod_write(payload, peak_m);
    pod_write(payload, plate_axis_rad);
    pod_write(payload, island_age);
    pod_write(payload, mean_rain_mm);
    pod_write(payload, mean_runoff_mm);
    pod_write(payload, ref_height_m);
    pod_write(payload, lapse_c_km);
    const size_t strat_offset = payload.size();
    pod_write(payload, strat);
    // v1 原位保留 on 与 t_cap 之间的对齐字节，避免将对象未初始化的填充写入档案。
    std::fill(payload.begin() + strat_offset + offsetof(StratRec, on) + sizeof(strat.on),
              payload.begin() + strat_offset + offsetof(StratRec, t_cap), uint8_t{0});

    // 二维 Lorenzo 预测差分编码 8 张连续样条控制场
    encode_field_lorenzo(payload, ctrl_coast_m, rows, cols, 20.0);       // 5 cm 岸距精度
    if (paged) IslandBodyPages::pack_fields(*this, blocks);
    else {
        encode_field_lorenzo(payload, ctrl_rock_m, rows, cols, 500.0);       // 2 mm 高程精度
        encode_field_lorenzo(payload, ctrl_soil_m, rows, cols, 1000.0);      // 1 mm 覆土精度
        encode_field_lorenzo(payload, ctrl_alluvium_m, rows, cols, 1000.0);  // 1 mm 冲积精度
        encode_field_lorenzo(payload, ctrl_strat_top_m, rows, cols, 100.0);  // 1 cm 层界精度
        encode_field_lorenzo(payload, ctrl_skel_top_m, rows, cols, 100.0);   // 1 cm 骨架精度
        encode_field_lorenzo(payload, ctrl_wt_m, rows, cols, 100.0);         // 1 cm 潜水面精度
    }
    encode_field_lorenzo(payload, ctrl_runoff_mm, rows, cols, 10.0);     // 0.1 mm 径流精度

    auto write_zz = [&](int64_t diff) {
        const uint64_t zz = (uint64_t(diff) << 1) ^ uint64_t(diff >> 63);
        write_varint(payload, zz);
    };

    write_varint(payload, reaches.size());
    for (const auto& r : reaches) {
        pod_write(payload, int32_t(r.id));
        pod_write(payload, int32_t(r.order));
        pod_write(payload, uint8_t((r.is_main_stem ? 1u : 0u) | (r.is_ephemeral ? 2u : 0u)));
        pod_write(payload, int32_t(r.down_reach));
        pod_write(payload, int32_t(r.down_station));
        pod_write(payload, int32_t(r.into_lake));
        pod_write(payload, int32_t(r.from_lake));
        if (subsurface_network) {
            pod_write(payload, int32_t(r.into_cavity));
            pod_write(payload, int32_t(r.from_cavity));
            pod_write(payload, int32_t(r.sink_station));
            pod_write(payload, int32_t(r.spring_station));
        }
        pod_write(payload, float(r.length_m));
        write_varint(payload, r.stations.size());
        // 沿程一阶定点差分编码断面站（毫米/厘米级无损几何精度，消除 double 随机尾数膨胀）
        int64_t px = 0, pz = 0, pzo = 0, pzt = 0, pzr = 0, pzs = 0;
        int64_t pa = 0, pqm = 0, pw = 0, pdb = 0, pdm = 0, pwf = 0, pasym = 0, pd50 = 0;
        for (const auto& st : r.stations) {
            const int64_t qx = std::llround(st.x * 100.0);
            const int64_t qz = std::llround(st.z * 100.0);
            const int64_t qzo = std::llround(st.z_orig * 500.0);
            const int64_t qzt = std::llround(st.z_thalweg * 500.0);
            const int64_t qzr = std::llround(st.z_rock_bed * 500.0);
            const int64_t qzs = std::llround(st.z_sill * 500.0);
            const int64_t qa = std::llround(st.area_km2 * 1000.0);
            const int64_t qqm = std::llround(st.q_mean_m3s * 10000.0);
            const int64_t qw = std::llround(st.w_bf_m * 100.0);
            const int64_t qdb = std::llround(st.d_bf_m * 500.0);
            const int64_t qdm = std::llround(st.d_max_m * 500.0);
            const int64_t qwf = std::llround(st.w_fp_m * 50.0);
            const int64_t qasym = std::llround(st.asymmetry * 1000.0);
            const int64_t qd50 = std::llround(st.d50_mm * 10.0);

            write_zz(qx - px); px = qx;
            write_zz(qz - pz); pz = qz;
            write_zz(qzo - pzo); pzo = qzo;
            write_zz(qzt - pzt); pzt = qzt;
            write_zz(qzr - pzr); pzr = qzr;
            write_zz(qzs - pzs); pzs = qzs;
            write_zz(qa - pa); pa = qa;
            write_zz(qqm - pqm); pqm = qqm;
            write_zz(qw - pw); pw = qw;
            write_zz(qdb - pdb); pdb = qdb;
            write_zz(qdm - pdm); pdm = qdm;
            write_zz(qwf - pwf); pwf = qwf;
            write_zz(qasym - pasym); pasym = qasym;
            write_zz(qd50 - pd50); pd50 = qd50;
            const uint8_t flags = uint8_t((st.lith & 0x0Fu) | (st.hard_left ? 0x10u : 0u) | (st.hard_right ? 0x20u : 0u));
            payload.push_back(flags);
        }
    }

    write_varint(payload, lakes.size());
    for (const auto& lk : lakes) {
        pod_write(payload, int32_t(lk.id));
        pod_write(payload, lk.cx); pod_write(payload, lk.cz);
        pod_write(payload, lk.west); pod_write(payload, lk.east);
        pod_write(payload, lk.north); pod_write(payload, lk.south);
        pod_write(payload, lk.floor_m); pod_write(payload, lk.spill_m);
        pod_write(payload, lk.outlet_x); pod_write(payload, lk.outlet_z);
        pod_write(payload, lk.outlet_width_m);
        pod_write(payload, lk.direct_area_km2); pod_write(payload, lk.total_area_km2);
        pod_write(payload, lk.mean_inflow_m3s);
        pod_write(payload, lk.max_area_m2); pod_write(payload, lk.max_volume_m3);
        pod_write(payload, int32_t(lk.out_reach));
        pod_write(payload, lk.level_curve_m);
        pod_write(payload, lk.area_curve_m2);
        pod_write(payload, lk.vol_curve_m3);
        write_varint(payload, lk.core_pts.size());
        for (const auto& p : lk.core_pts) {
            pod_write(payload, float(p[0]));
            pod_write(payload, float(p[1]));
        }
    }

    write_varint(payload, cavities.size());
    for (const auto& cv : cavities) {
        pod_write(payload, int32_t(cv.id));
        pod_write(payload, cv.kind);
        pod_write(payload, uint8_t((cv.open_inlet ? 1 : 0) | (cv.open_outlet ? 2 : 0)));
        pod_write(payload, float(cv.flow_mean_m3s));
        pod_write(payload, float(cv.strike_deg));
        pod_write(payload, float(cv.dip_deg));
        write_varint(payload, cv.nodes.size());
        for (const auto& nd : cv.nodes) pod_write(payload, nd);
        if (subsurface_network) {
            write_varint(payload, cv.branches.size());
            for (const auto& path : cv.branches) {
                write_varint(payload, path.size());
                for (const auto& nd : path) pod_write(payload, nd);
            }
        }
    }

    write_varint(payload, breaklines.size());
    for (const auto& bl : breaklines) {
        pod_write(payload, bl.kind);
        write_varint(payload, bl.pts.size());
        for (const auto& pt : bl.pts) {
            pod_write(payload, float(pt[0]));
            pod_write(payload, float(pt[1]));
            pod_write(payload, float(pt[2]));
        }
    }

    if (sculpted_rim) {
        if (!subsurface_network) throw std::invalid_argument("RIM1 需要地下网络");
        pod_write(payload, rim_profile_tag);
    }
    if (!lakes.empty()) {
        pod_write(payload, solution_bed ? ContinuousLake::solution_cache_tag : ContinuousLake::packed_lake_cache_archive_tag);
        auto write_grid = [&](const auto& grid, size_t size) {
            const auto r = uint32_t(grid.rows), c = uint32_t(grid.cols);
            if (!ContinuousLake::valid_grid_dimensions(r, c) || uint64_t(r) * c != size ||
                !std::isfinite(grid.west) || !std::isfinite(grid.north) ||
                (size && !(std::isfinite(grid.step) && grid.step > 0.0)))
                throw std::invalid_argument("ZIB1 湖盆网格尺寸或步长无效");
            pod_write(payload, grid.west);
            pod_write(payload, grid.north);
            pod_write(payload, r);
            pod_write(payload, c);
            pod_write(payload, grid.step);
        };
        for (const auto& lake : lakes) {
            const auto& basin = lake.basin;
            write_grid(basin, basin.exterior.size());
            std::vector<uint8_t> detail;
            auto& records = paged ? detail : payload;
            for (size_t first = 0; first < basin.exterior.size(); first += 8) {
                uint8_t packed = 0;
                for (size_t bit = 0; bit < 8 && first + bit < basin.exterior.size(); ++bit) {
                    if (basin.exterior[first + bit]) packed |= uint8_t(1u << bit);
                }
                records.push_back(packed);
            }
            const auto& access = lake.access;
            write_grid(access, access.head.size());
            if (access.head.size() != access.spill_loss.size() ||
                (!access.head.empty() && lake.core_access_m.size() != lake.core_pts.size()))
                throw std::invalid_argument("ZIB1 湖盆连通场记录不完整");
            encode_field_lorenzo(records, access.head, access.rows, access.cols, ContinuousLake::access_archive_scale);
            encode_field_lorenzo(records, access.spill_loss, access.rows, access.cols, ContinuousLake::access_archive_scale);
            if (!access.head.empty()) {
                for (const auto& core : lake.core_access_m) pod_write(records, core);
            }
            if (paged) {
                if (access.head.empty()) throw std::invalid_argument("ZIB1 缺少可分页的湖盆连通场");
                blocks.push_back(lzss_pack_blocks(detail));
            }
        }
    }

    if (paged) {
        for (const auto& block : blocks) {
            pod_write(payload, uint32_t(block.size()));
            pod_write(payload, compute_crc32(block.data(), block.size()));
        }
        pod_write(payload, uint32_t(blocks.size()));
    }
    const auto compressed = lzss_pack_blocks(payload);
    std::vector<uint8_t> archive;
    archive.reserve(compressed.size() + 16);
    archive.push_back('Z'); archive.push_back('I'); archive.push_back('B'); archive.push_back('1');
    const uint32_t version = paged ? 5 : subsurface_network ? 4 : (alluvial_banks ? 3 : 2);
    pod_write(archive, version);
    const uint32_t comp_len = uint32_t(compressed.size());
    pod_write(archive, comp_len);
    const uint32_t crc = compute_crc32(compressed.data(), compressed.size());
    pod_write(archive, crc);
    archive.insert(archive.end(), compressed.begin(), compressed.end());
    for (const auto& block : blocks) archive.insert(archive.end(), block.begin(), block.end());
    return archive;
}

IslandBody3D IslandBody3D::deserialize_zib1(const uint8_t* data, size_t size,
    const std::function<void(const std::vector<uint8_t>&)>& validate_payload) {
    if (!data || size < 16) throw std::invalid_argument("ZIB1: archive smaller than header");
    if (std::memcmp(data, "ZIB1", 4) != 0) throw std::invalid_argument("ZIB1: invalid magic header");
    size_t hpos = 4;
    const uint32_t version = pod_read<uint32_t>(data, size, hpos);
    if (version == 5) {
        // 编辑器和离线工具的内存读包保持完整对象语义，调用结束后不依赖输入字节。
        auto b = open_zib1(size, [data](size_t off, size_t n) {
            return std::vector<uint8_t>(data + off, data + off + n);
        }, [&](const auto& index, uint32_t) { if (validate_payload) validate_payload(index); });
        auto& pg = *b.pages;
        for (size_t i = 0; i < pg.grid_count; ++i) pg.grid(int(i / pg.across), int(i % pg.across));
        b.ctrl_rock_m = std::move(pg.fields[0]);
        b.ctrl_soil_m = std::move(pg.fields[1]);
        b.ctrl_alluvium_m = std::move(pg.fields[2]);
        b.ctrl_strat_top_m = std::move(pg.fields[3]);
        b.ctrl_skel_top_m = std::move(pg.fields[4]);
        b.ctrl_wt_m = std::move(pg.fields[5]);
        for (size_t i = 0; i < b.lakes.size(); ++i) {
            b.spatial_lake(i);
            b.lakes[i] = std::move(*pg.lakes[i]);
        }
        b.pages.reset();
        b.rebuild_spatial_index(true);
        return b;
    }
    if (version < 1 || version > 4) throw std::invalid_argument("ZIB1: unsupported format version");
    const uint32_t comp_len = pod_read<uint32_t>(data, size, hpos);
    const uint32_t expected_crc = pod_read<uint32_t>(data, size, hpos);
    if (size != 16 + size_t(comp_len)) throw std::invalid_argument("ZIB1: payload length mismatch");
    if (compute_crc32(data + 16, comp_len) != expected_crc) {
        throw std::invalid_argument("ZIB1: CRC32 checksum verification failed");
    }

    const auto payload = lzss_decompress(data + 16, comp_len, version >= 2);
    if (validate_payload) validate_payload(payload);
    return decode_records(payload, version, {});
}

IslandBody3D IslandBody3D::decode_records(const std::vector<uint8_t>& payload, uint32_t version,
                                         std::shared_ptr<IslandBodyPages> storage) {
    const uint8_t* p = payload.data();
    const size_t n = payload.size();
    size_t pos = 0;

    IslandBody3D body;
    body.pages = std::move(storage);
    body.alluvial_banks = version >= 3;
    body.subsurface_network = version >= 4;
    body.seed = pod_read<uint64_t>(p, n, pos);
    body.node_id = pod_read<int64_t>(p, n, pos);
    body.island_id = int(pod_read<int32_t>(p, n, pos));
    body.rows = int(pod_read<int32_t>(p, n, pos));
    body.cols = int(pod_read<int32_t>(p, n, pos));
    if (body.rows < 4 || body.cols < 4 || body.rows > 8192 || body.cols > 8192) {
        throw std::invalid_argument("ZIB1: invalid control grid dimensions");
    }
    body.x0_m = pod_read<double>(p, n, pos);
    body.z0_m = pod_read<double>(p, n, pos);
    body.spacing_m = pod_read<double>(p, n, pos);
    body.rim_m = pod_read<double>(p, n, pos);
    body.cliff_m = pod_read<double>(p, n, pos);
    body.max_shore_m = pod_read<double>(p, n, pos);
    body.peak_m = pod_read<double>(p, n, pos);
    body.plate_axis_rad = pod_read<double>(p, n, pos);
    body.island_age = pod_read<double>(p, n, pos);
    body.mean_rain_mm = pod_read<double>(p, n, pos);
    body.mean_runoff_mm = pod_read<double>(p, n, pos);
    body.ref_height_m = pod_read<double>(p, n, pos);
    body.lapse_c_km = pod_read<double>(p, n, pos);
    body.strat = pod_read<StratRec>(p, n, pos);

    body.ctrl_coast_m = decode_field_lorenzo(p, n, pos, body.rows, body.cols, 20.0);
    if (!body.pages) {
        body.ctrl_rock_m = decode_field_lorenzo(p, n, pos, body.rows, body.cols, 500.0);
        body.ctrl_soil_m = decode_field_lorenzo(p, n, pos, body.rows, body.cols, 1000.0);
        body.ctrl_alluvium_m = decode_field_lorenzo(p, n, pos, body.rows, body.cols, 1000.0);
        body.ctrl_strat_top_m = decode_field_lorenzo(p, n, pos, body.rows, body.cols, 100.0);
        body.ctrl_skel_top_m = decode_field_lorenzo(p, n, pos, body.rows, body.cols, 100.0);
        body.ctrl_wt_m = decode_field_lorenzo(p, n, pos, body.rows, body.cols, 100.0);
    }
    body.ctrl_runoff_mm = decode_field_lorenzo(p, n, pos, body.rows, body.cols, 10.0);

    auto read_zz = [&]() -> int64_t {
        const uint64_t zz = read_varint(p, n, pos);
        return int64_t((zz >> 1) ^ (~(zz & 1ull) + 1ull));
    };

    const size_t nr = size_t(read_varint(p, n, pos));
    body.reaches.resize(nr);
    for (size_t i = 0; i < nr; ++i) {
        auto& r = body.reaches[i];
        r.id = int(pod_read<int32_t>(p, n, pos));
        r.order = int(pod_read<int32_t>(p, n, pos));
        const uint8_t rflags = pod_read<uint8_t>(p, n, pos);
        r.is_main_stem = (rflags & 1u) != 0;
        r.is_ephemeral = (rflags & 2u) != 0;
        r.down_reach = int(pod_read<int32_t>(p, n, pos));
        r.down_station = int(pod_read<int32_t>(p, n, pos));
        r.into_lake = int(pod_read<int32_t>(p, n, pos));
        r.from_lake = int(pod_read<int32_t>(p, n, pos));
        if (body.subsurface_network) {
            r.into_cavity = pod_read<int32_t>(p,n,pos);
            r.from_cavity = pod_read<int32_t>(p,n,pos);
            r.sink_station = pod_read<int32_t>(p,n,pos);
            r.spring_station = pod_read<int32_t>(p,n,pos);
        }
        r.length_m = double(pod_read<float>(p, n, pos));
        const size_t ns = size_t(read_varint(p, n, pos));
        if (ns < 2) throw std::invalid_argument("ZIB1 河段断面数少于 2");
        r.stations.resize(ns);
        int64_t px = 0, pz = 0, pzo = 0, pzt = 0, pzr = 0, pzs = 0;
        int64_t pa = 0, pqm = 0, pw = 0, pdb = 0, pdm = 0, pwf = 0, pasym = 0, pd50 = 0;
        for (size_t j = 0; j < ns; ++j) {
            auto& st = r.stations[j];
            px += read_zz(); st.x = double(px) / 100.0;
            pz += read_zz(); st.z = double(pz) / 100.0;
            pzo += read_zz(); st.z_orig = double(pzo) / 500.0;
            pzt += read_zz(); st.z_thalweg = double(pzt) / 500.0;
            pzr += read_zz(); st.z_rock_bed = double(pzr) / 500.0;
            pzs += read_zz(); st.z_sill = double(pzs) / 500.0;
            pa += read_zz(); st.area_km2 = double(pa) / 1000.0;
            pqm += read_zz(); st.q_mean_m3s = double(pqm) / 10000.0;
            pw += read_zz(); st.w_bf_m = double(pw) / 100.0;
            pdb += read_zz(); st.d_bf_m = double(pdb) / 500.0;
            pdm += read_zz(); st.d_max_m = double(pdm) / 500.0;
            pwf += read_zz(); st.w_fp_m = double(pwf) / 50.0;
            pasym += read_zz(); st.asymmetry = double(pasym) / 1000.0;
            pd50 += read_zz(); st.d50_mm = double(pd50) / 10.0;
            if (pos >= n) throw std::invalid_argument("ZIB1: truncated station flags");
            const uint8_t flags = p[pos++];
            st.lith = uint8_t(flags & 0x0Fu);
            st.hard_left = (flags & 0x10u) != 0;
            st.hard_right = (flags & 0x20u) != 0;
            st.s_m = (j == 0) ? 0.0 : (r.stations[j - 1].s_m + std::hypot(st.x - r.stations[j - 1].x, st.z - r.stations[j - 1].z));
        }
        recover_channel_hydraulics(r);
    }

    const size_t nl = size_t(read_varint(p, n, pos));
    body.lakes.resize(nl);
    for (size_t i = 0; i < nl; ++i) {
        auto& lk = body.lakes[i];
        lk.id = int(pod_read<int32_t>(p, n, pos));
        lk.cx = pod_read<double>(p, n, pos); lk.cz = pod_read<double>(p, n, pos);
        lk.west = pod_read<double>(p, n, pos); lk.east = pod_read<double>(p, n, pos);
        lk.north = pod_read<double>(p, n, pos); lk.south = pod_read<double>(p, n, pos);
        lk.floor_m = pod_read<double>(p, n, pos); lk.spill_m = pod_read<double>(p, n, pos);
        lk.outlet_x = pod_read<double>(p, n, pos); lk.outlet_z = pod_read<double>(p, n, pos);
        lk.outlet_width_m = pod_read<double>(p, n, pos);
        lk.direct_area_km2 = pod_read<double>(p, n, pos); lk.total_area_km2 = pod_read<double>(p, n, pos);
        lk.mean_inflow_m3s = pod_read<double>(p, n, pos);
        lk.max_area_m2 = pod_read<double>(p, n, pos); lk.max_volume_m3 = pod_read<double>(p, n, pos);
        lk.out_reach = int(pod_read<int32_t>(p, n, pos));
        lk.level_curve_m = pod_read<std::array<double, 9>>(p, n, pos);
        lk.area_curve_m2 = pod_read<std::array<double, 9>>(p, n, pos);
        lk.vol_curve_m3 = pod_read<std::array<double, 9>>(p, n, pos);
        const size_t ncp = size_t(read_varint(p, n, pos));
        lk.core_pts.resize(ncp);
        for (size_t j = 0; j < ncp; ++j) {
            const float sx = pod_read<float>(p, n, pos);
            const float sz = pod_read<float>(p, n, pos);
            lk.core_pts[j] = {double(sx), double(sz)};
        }
    }

    const size_t nc = size_t(read_varint(p, n, pos));
    if (nc > 65535 || nc > (n-pos)/19) throw std::invalid_argument("ZIB1 地下实体数越界");
    body.cavities.resize(nc);
    for (size_t i = 0; i < nc; ++i) {
        auto& cv = body.cavities[i];
        cv.id = int(pod_read<int32_t>(p, n, pos));
        cv.kind = pod_read<uint8_t>(p, n, pos);
        const uint8_t flags = pod_read<uint8_t>(p, n, pos);
        cv.open_inlet = (flags & 1u) != 0;
        cv.open_outlet = (flags & 2u) != 0;
        cv.flow_mean_m3s = double(pod_read<float>(p, n, pos));
        cv.strike_deg = double(pod_read<float>(p, n, pos));
        cv.dip_deg = double(pod_read<float>(p, n, pos));
        auto read_path = [&](std::vector<SubsurfaceNode>& path) {
            const auto count = read_varint(p,n,pos);
            if (count < 2 || count > (n-pos)/sizeof(SubsurfaceNode))
                throw std::invalid_argument("ZIB1 地下路径点数无效");
            path.resize(size_t(count));
            for (auto& nd : path) {
                nd = pod_read<SubsurfaceNode>(p,n,pos);
                if (!std::isfinite(nd.x+nd.y+nd.z+nd.rx_m+nd.ry_m+nd.water_depth_m)
                    || nd.rx_m <= 0. || nd.ry_m <= 0. || nd.water_depth_m < 0.)
                    throw std::invalid_argument("ZIB1 地下路径坐标或半径无效");
            }
        };
        read_path(cv.nodes);
        if (body.subsurface_network) {
            const auto count = read_varint(p,n,pos);
            if (count > (n-pos)/(2*sizeof(SubsurfaceNode))) throw std::invalid_argument("ZIB1 支洞数越界");
            cv.branches.resize(size_t(count));
            for (auto& branch : cv.branches) read_path(branch);
        }
    }
    if (body.subsurface_network) underground::validate(body);

    const size_t nb = size_t(read_varint(p, n, pos));
    body.breaklines.resize(nb);
    for (size_t i = 0; i < nb; ++i) {
        auto& bl = body.breaklines[i];
        bl.kind = pod_read<uint8_t>(p, n, pos);
        const size_t np = size_t(read_varint(p, n, pos));
        bl.pts.resize(np);
        for (size_t j = 0; j < np; ++j) {
            const float x = pod_read<float>(p, n, pos);
            const float y = pod_read<float>(p, n, pos);
            const float z = pod_read<float>(p, n, pos);
            bl.pts[j] = {double(x), double(y), double(z)};
        }
    }

    if (version>=4 && pos<n) {
        size_t next=pos;
        if (pod_read<uint32_t>(p,n,next)==rim_profile_tag) {
            body.sculpted_rim=true;
            pos=next;
            if (!body.lakes.empty() && pos==n) throw std::invalid_argument("RIM1 缺少湖盆记录");
        }
    }
    bool has_lake_cache = false;
    if (pos < n) {
        const auto tag = pod_read<uint32_t>(p, n, pos);
        body.solution_bed = tag == ContinuousLake::solution_cache_tag;
        const bool packed_cache = body.solution_bed || tag == ContinuousLake::packed_lake_cache_archive_tag;
        has_lake_cache = packed_cache || tag == ContinuousLake::lake_cache_archive_tag;
        if (!has_lake_cache && tag != ContinuousLake::basin_archive_tag)
            throw std::invalid_argument("ZIB1 湖盆拓扑记录标记无效");
        auto read_grid = [&](auto& grid) {
            grid.west = pod_read<double>(p, n, pos);
            grid.north = pod_read<double>(p, n, pos);
            const auto r = pod_read<uint32_t>(p, n, pos), c = pod_read<uint32_t>(p, n, pos);
            if (has_lake_cache) grid.step = pod_read<double>(p, n, pos);
            const size_t count = size_t(uint64_t(r) * c);
            if (!ContinuousLake::valid_grid_dimensions(r, c) ||
                !std::isfinite(grid.west) || !std::isfinite(grid.north) ||
                (count && !(std::isfinite(grid.step) && grid.step > 0.0)))
                throw std::invalid_argument("ZIB1 湖盆网格尺寸或步长无效");
            grid.rows = int(r);
            grid.cols = int(c);
            return count;
        };
        auto read_samples = [&](std::vector<float>& samples, size_t count) {
            const size_t bytes = count * sizeof(float);
            if (bytes > n - pos) throw std::invalid_argument("ZIB1 湖盆连通场截断");
            samples.resize(count);
            if (bytes) std::memcpy(samples.data(), p + pos, bytes);
            pos += bytes;
            if (std::any_of(samples.begin(), samples.end(), [](float x) { return !std::isfinite(x); }))
                throw std::invalid_argument("ZIB1 湖盆连通场有非有限样本");
        };
        for (auto& lake : body.lakes) {
            auto& basin = lake.basin;
            const size_t count = read_grid(basin);
            if (body.pages) {
                if (!packed_cache || !read_grid(lake.access)) throw std::invalid_argument("ZIB1 湖盆索引不完整");
                continue;
            }
            const size_t bytes = packed_cache ? (count + 7) / 8 : count;
            if (bytes > n - pos) throw std::invalid_argument("ZIB1 湖盆拓扑网格截断");
            if (packed_cache) {
                basin.exterior.resize(count);
                for (size_t i = 0; i < count; ++i) basin.exterior[i] = (p[pos + i / 8] >> (i % 8)) & 1u;
            } else {
                basin.exterior.assign(p + pos, p + pos + count);
            }
            pos += bytes;
            if (!has_lake_cache) continue;
            auto& access = lake.access;
            const size_t samples = read_grid(access);
            if (packed_cache) {
                access.head = decode_field_lorenzo(p, n, pos, access.rows, access.cols, ContinuousLake::access_archive_scale);
                access.spill_loss = decode_field_lorenzo(p, n, pos, access.rows, access.cols, ContinuousLake::access_archive_scale);
            } else {
                read_samples(access.head, samples);
                read_samples(access.spill_loss, samples);
            }
            if (samples) {
                lake.core_access_m.resize(lake.core_pts.size());
                for (auto& core : lake.core_access_m) core = pod_read<std::array<double, 2>>(p, n, pos);
            }
        }
    }
    if (pos != n) throw std::invalid_argument("ZIB1 子记录流有多余字节");
    if (body.pages) {
        if (!body.lakes.empty() && !has_lake_cache) throw std::invalid_argument("ZIB1 湖盆目录丢失");
        body.pages->prepare(body);
    }
    body.rebuild_spatial_index(has_lake_cache);
    return body;
}

}  // namespace skyisle::island
