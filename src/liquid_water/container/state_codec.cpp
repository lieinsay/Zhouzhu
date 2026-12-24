#include "liquid_water/container/state_codec.h"

#include <array>
#include <cmath>
#include <cstring>

namespace zhouzhu::liquid_water::container {
namespace {

constexpr char kMagic[4] = {'Z', 'Z', 'C', 'W'};
constexpr size_t kHeaderSize = 4 + 4 + 8 + 4 + 4; // magic + ver + schema_hash + payload_len + crc32

uint32_t crc32_local(std::string_view data) {
    static const auto table = [] {
        std::array<uint32_t, 256> values{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t v = i;
            for (int j = 0; j < 8; ++j) v = (v >> 1) ^ ((v & 1) ? 0xedb88320u : 0u);
            values[i] = v;
        }
        return values;
    }();
    uint32_t crc = 0xffffffffu;
    for (unsigned char c : data) crc = table[(crc ^ c) & 255u] ^ (crc >> 8);
    return ~crc;
}

class Writer {
public:
    std::string buf;

    void u8(uint8_t v) { buf.push_back(static_cast<char>(v)); }

    void u32(uint32_t v) {
        for (int i = 0; i < 4; ++i) buf.push_back(static_cast<char>((v >> (i * 8)) & 0xffu));
    }

    void i32(int32_t v) { u32(static_cast<uint32_t>(v)); }

    void u64(uint64_t v) {
        for (int i = 0; i < 8; ++i) buf.push_back(static_cast<char>((v >> (i * 8)) & 0xffu));
    }

    void f64(double v) {
        uint64_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        u64(bits);
    }

    void str(const std::string &s) {
        u32(static_cast<uint32_t>(s.size()));
        buf.append(s.data(), s.size());
    }
};

class Reader {
public:
    const char *p = nullptr;
    size_t rem = 0;

    Reader(const char *ptr, size_t n) : p(ptr), rem(n) {}

    bool read_bytes(void *dst, size_t n) {
        if (rem < n) return false;
        std::memcpy(dst, p, n);
        p += n;
        rem -= n;
        return true;
    }

    bool u8(uint8_t &v) { return read_bytes(&v, 1); }

    bool u32(uint32_t &v) {
        unsigned char b[4]{};
        if (!read_bytes(b, 4)) return false;
        v = uint32_t(b[0]) | (uint32_t(b[1]) << 8) | (uint32_t(b[2]) << 16) | (uint32_t(b[3]) << 24);
        return true;
    }

    bool i32(int32_t &v) {
        uint32_t raw = 0;
        if (!u32(raw)) return false;
        v = static_cast<int32_t>(raw);
        return true;
    }

    bool u64(uint64_t &v) {
        unsigned char b[8]{};
        if (!read_bytes(b, 8)) return false;
        v = 0;
        for (int i = 0; i < 8; ++i) v |= (uint64_t(b[i]) << (i * 8));
        return true;
    }

    bool f64(double &v) {
        uint64_t bits = 0;
        if (!u64(bits)) return false;
        std::memcpy(&v, &bits, sizeof(v));
        return true;
    }

    bool str(std::string &s, size_t max_len = 1024 * 1024) {
        uint32_t len = 0;
        if (!u32(len) || len > max_len || rem < len) return false;
        s.assign(p, len);
        p += len;
        rem -= len;
        return true;
    }
};

bool finite_nonneg(double v) {
    return std::isfinite(v) && v >= 0.0;
}

size_t total_threshold_count(const GraphDef &g) {
    size_t c = 0;
    for (const auto &ct : g.containers) c += ct.threshold_events.size();
    return c;
}

} // namespace

std::string serialize_state(const GraphDef &graph, const WorldState &state) {
    Writer payload;
    payload.f64(state.t_s);
    payload.u32(state.next_action_idx);

    payload.u32(static_cast<uint32_t>(state.volumes_m3.size()));
    for (double v : state.volumes_m3) payload.f64(v);
    for (double ef : state.evap_factors) payload.f64(ef);
    for (size_t i = 0; i < state.volumes_m3.size(); ++i) {
        const double ps = (i < state.point_sources_m3s.size()) ? state.point_sources_m3s[i] : 0.0;
        payload.f64(ps);
    }

    payload.u32(static_cast<uint32_t>(state.doors.size()));
    for (const auto &d : state.doors) {
        payload.f64(d.sill_m);
        payload.f64(d.init_sill_m);
        payload.f64(d.conductance);
        payload.f64(d.init_conductance);
        payload.f64(d.erode_rate);
        payload.f64(d.pressure_limit_head_m);
        payload.u8(static_cast<uint8_t>((d.breached ? 1u : 0u) | (d.eroding ? 2u : 0u)));
    }

    payload.u32(static_cast<uint32_t>(state.threshold_active.size()));
    for (uint8_t a : state.threshold_active) payload.u8(a ? 1u : 0u);

    payload.u32(static_cast<uint32_t>(state.waterfall_queues.size()));
    for (size_t e = 0; e < state.waterfall_queues.size(); ++e) {
        const auto &q = state.waterfall_queues[e];
        payload.u32(static_cast<uint32_t>(q.size()));
        for (const auto &sl : q) {
            payload.f64(sl.t0_s);
            payload.f64(sl.t1_s);
            payload.f64(sl.volume_m3);
        }
        const double inflight = e < state.waterfall_inflight_m3.size() ? state.waterfall_inflight_m3[e] : 0.0;
        payload.f64(inflight);
    }

    payload.f64(state.total_rain_in_m3);
    payload.f64(state.total_external_in_m3);
    payload.f64(state.total_evap_out_m3);
    payload.f64(state.total_deep_seep_out_m3);
    payload.f64(state.total_cliff_in_m3);
    payload.f64(state.total_waterfall_landed_m3);
    payload.f64(state.total_island_export_m3);
    payload.f64(state.total_point_in_m3);
    payload.f64(state.total_point_out_m3);

    payload.u32(static_cast<uint32_t>(state.events.size()));
    for (const auto &ev : state.events) {
        payload.f64(ev.t_s);
        payload.u8(static_cast<uint8_t>(ev.kind));
        payload.i32(ev.subject_id);
        payload.i32(ev.sub_id);
        payload.f64(ev.value);
        payload.str(ev.detail);
    }

    const uint64_t schema = graph_schema_hash(graph);
    const uint32_t crc = crc32_local(payload.buf);

    Writer full;
    full.buf.reserve(kHeaderSize + payload.buf.size());
    full.buf.append(kMagic, 4);
    full.u32(kStateFormatVersion);
    full.u64(schema);
    full.u32(static_cast<uint32_t>(payload.buf.size()));
    full.u32(crc);
    full.buf.append(payload.buf);
    return full.buf;
}

bool try_deserialize_state(std::string_view bytes, const GraphDef &expected_graph,
        WorldState &r_out, std::string &r_error) {
    if (bytes.size() < kHeaderSize) {
        r_error = "存档字节过短，无法读取文件头";
        return false;
    }
    if (std::memcmp(bytes.data(), kMagic, 4) != 0) {
        r_error = "存档魔数不匹配（非 ZZCW 纯容器水存档）";
        return false;
    }
    Reader hr(bytes.data() + 4, kHeaderSize - 4);
    uint32_t version = 0;
    uint64_t schema = 0;
    uint32_t payload_len = 0;
    uint32_t expected_crc = 0;
    if (!hr.u32(version) || !hr.u64(schema) || !hr.u32(payload_len) || !hr.u32(expected_crc)) {
        r_error = "存档文件头字段损坏";
        return false;
    }
    if (version != kStateFormatVersion) {
        r_error = "存档版本号不兼容: " + std::to_string(version);
        return false;
    }
    if (bytes.size() != kHeaderSize + payload_len) {
        r_error = "存档长度与文件头声明不一致";
        return false;
    }
    const std::string_view payload_view = bytes.substr(kHeaderSize, payload_len);
    const uint32_t actual_crc = crc32_local(payload_view);
    if (actual_crc != expected_crc) {
        r_error = "存档 CRC32 校验失败";
        return false;
    }
    if (schema != graph_schema_hash(expected_graph)) {
        r_error = "存档拓扑指纹与当前容器图不匹配";
        return false;
    }

    Reader rd(payload_view.data(), payload_view.size());
    WorldState tmp;
    if (!rd.f64(tmp.t_s) || !finite_nonneg(tmp.t_s) || !rd.u32(tmp.next_action_idx)) {
        r_error = "存档时间或动作游标损坏";
        return false;
    }

    uint32_t nv = 0;
    if (!rd.u32(nv) || nv != expected_graph.containers.size()) {
        r_error = "存档容器数量与当前图不一致";
        return false;
    }
    tmp.volumes_m3.resize(nv);
    tmp.evap_factors.resize(nv);
    tmp.point_sources_m3s.resize(nv);
    for (uint32_t i = 0; i < nv; ++i) {
        if (!rd.f64(tmp.volumes_m3[i]) || !finite_nonneg(tmp.volumes_m3[i])) {
            r_error = "存档容器水量非法";
            return false;
        }
    }
    for (uint32_t i = 0; i < nv; ++i) {
        if (!rd.f64(tmp.evap_factors[i]) || !finite_nonneg(tmp.evap_factors[i])) {
            r_error = "存档容器蒸发系数非法";
            return false;
        }
    }
    for (uint32_t i = 0; i < nv; ++i) {
        if (!rd.f64(tmp.point_sources_m3s[i]) || !std::isfinite(tmp.point_sources_m3s[i]) ||
                std::abs(tmp.point_sources_m3s[i]) > 1.0e6) {
            r_error = "存档容器持续源汇非法";
            return false;
        }
    }

    uint32_t nd = 0;
    if (!rd.u32(nd) || nd != expected_graph.doors.size()) {
        r_error = "存档门数量与当前图不一致";
        return false;
    }
    tmp.doors.resize(nd);
    for (uint32_t e = 0; e < nd; ++e) {
        auto &d = tmp.doors[e];
        uint8_t flags = 0;
        if (!rd.f64(d.sill_m) || !rd.f64(d.init_sill_m) ||
                !rd.f64(d.conductance) || !rd.f64(d.init_conductance) ||
                !rd.f64(d.erode_rate) || !rd.f64(d.pressure_limit_head_m) || !rd.u8(flags)) {
            r_error = "存档门状态截断";
            return false;
        }
        if (!std::isfinite(d.sill_m) || !std::isfinite(d.init_sill_m) ||
                !finite_nonneg(d.conductance) || !finite_nonneg(d.init_conductance) ||
                !finite_nonneg(d.erode_rate) || std::isnan(d.pressure_limit_head_m)) {
            r_error = "存档门数值非法";
            return false;
        }
        d.breached = (flags & 1u) != 0;
        d.eroding = (flags & 2u) != 0;
    }

    uint32_t nt = 0;
    if (!rd.u32(nt) || nt != total_threshold_count(expected_graph)) {
        r_error = "存档阈值事件状态数量与当前图不一致";
        return false;
    }
    tmp.threshold_active.resize(nt);
    for (uint32_t i = 0; i < nt; ++i) {
        if (!rd.u8(tmp.threshold_active[i]) || tmp.threshold_active[i] > 1) {
            r_error = "存档阈值事件激活标记非法";
            return false;
        }
    }

    uint32_t nw = 0;
    if (!rd.u32(nw) || nw != expected_graph.doors.size()) {
        r_error = "存档瀑布延迟队列数量与门数量不一致";
        return false;
    }
    tmp.waterfall_queues.resize(nw);
    tmp.waterfall_inflight_m3.resize(nw);
    for (uint32_t e = 0; e < nw; ++e) {
        uint32_t qn = 0;
        if (!rd.u32(qn) || qn > 1000000u) {
            r_error = "存档瀑布延迟切片数量非法";
            return false;
        }
        tmp.waterfall_queues[e].resize(qn);
        double prev_t1 = -1.0;
        for (uint32_t k = 0; k < qn; ++k) {
            auto &sl = tmp.waterfall_queues[e][k];
            if (!rd.f64(sl.t0_s) || !rd.f64(sl.t1_s) || !rd.f64(sl.volume_m3) ||
                    !std::isfinite(sl.t0_s) || !std::isfinite(sl.t1_s) ||
                    !(sl.t1_s >= sl.t0_s) || !finite_nonneg(sl.volume_m3)) {
                r_error = "存档瀑布延迟切片数据非法";
                return false;
            }
            if (k > 0 && sl.t0_s < prev_t1 - 1e-9) {
                r_error = "存档瀑布延迟切片时间倒序";
                return false;
            }
            prev_t1 = sl.t1_s;
        }
        if (!rd.f64(tmp.waterfall_inflight_m3[e]) || !finite_nonneg(tmp.waterfall_inflight_m3[e])) {
            r_error = "存档瀑布在途水量非法";
            return false;
        }
    }

    if (!rd.f64(tmp.total_rain_in_m3) || !rd.f64(tmp.total_external_in_m3) ||
            !rd.f64(tmp.total_evap_out_m3) || !rd.f64(tmp.total_deep_seep_out_m3) ||
            !rd.f64(tmp.total_cliff_in_m3) || !rd.f64(tmp.total_waterfall_landed_m3) ||
            !rd.f64(tmp.total_island_export_m3) ||
            !rd.f64(tmp.total_point_in_m3) || !rd.f64(tmp.total_point_out_m3)) {
        r_error = "存档账本字段截断";
        return false;
    }
    if (!std::isfinite(tmp.total_rain_in_m3) || !std::isfinite(tmp.total_external_in_m3) ||
            !std::isfinite(tmp.total_evap_out_m3) || !std::isfinite(tmp.total_deep_seep_out_m3) ||
            !std::isfinite(tmp.total_cliff_in_m3) || !std::isfinite(tmp.total_waterfall_landed_m3) ||
            !std::isfinite(tmp.total_island_export_m3) ||
            !std::isfinite(tmp.total_point_in_m3) || tmp.total_point_in_m3 < -1e-9 ||
            !std::isfinite(tmp.total_point_out_m3) || tmp.total_point_out_m3 < -1e-9) {
        r_error = "存档账本字段包含 NaN/Inf 或非法负值";
        return false;
    }

    uint32_t ne = 0;
    if (!rd.u32(ne) || ne > 1000000u) {
        r_error = "存档事件数量非法";
        return false;
    }
    tmp.events.resize(ne);
    for (uint32_t i = 0; i < ne; ++i) {
        auto &ev = tmp.events[i];
        uint8_t kind_raw = 0;
        if (!rd.f64(ev.t_s) || !std::isfinite(ev.t_s) || !rd.u8(kind_raw) ||
                kind_raw > static_cast<uint8_t>(EventKind::ActionApplied) ||
                !rd.i32(ev.subject_id) || !rd.i32(ev.sub_id) ||
                !rd.f64(ev.value) || !std::isfinite(ev.value) || !rd.str(ev.detail, 4096)) {
            r_error = "存档事件记录损坏";
            return false;
        }
        ev.kind = static_cast<EventKind>(kind_raw);
    }

    if (rd.rem != 0) {
        r_error = "存档尾部存在未解析的多余字节";
        return false;
    }

    r_out = std::move(tmp);
    return true;
}

} // namespace zhouzhu::liquid_water::container
