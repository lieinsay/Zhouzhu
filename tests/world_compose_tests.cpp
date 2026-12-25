// 纯 C++17 世界组合层（world_compose）与实岛纯容器液态水宿主（6068-1）全链路自动化验收测试。
// 覆盖范围：
//   Test 1: DOD 唯一静态配方表 RecipeCatalog、实体注册、SpatialGrid2D 与 IWaterSurfaceView 查询
//   Test 2: Stage A LiveObserverServer 本机只读 HTTP（status / scene / snapshot / 405）与零干扰休眠保护
//   Test 3: Stage A 只读三维网格生成（水面 / 悬崖瀑布 / 结构物，有限性与只读不变量）
//   Test 4: Stage B 挖水渠只读预览、动态改图施工、实时进水、水面网格更新与实况观察口同步
//   Test 5: Stage B 筑造可冲刷夯土拦河坝、结构物网格生成与上游蓄水雍高对照
//   Test 6: Stage B 放置露天接雨木桶、实岛降雨接水与倾倒全系统严格质量守恒
//   Test 7: Stage B world_data 原子两阶段（2PC）快照存读一致性（max_diff == 0）与续算等价
//   Test 8: 纯容器实时状态 -> WaterMomentState 只读投影精度、悬崖出流与筑坝雍高联动

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <process.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#include "world_compose/container_water_island_host.h"
#include "world_compose/container_water_mesh.h"
#include "world_compose/entity_registry.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace fs = std::filesystem;
namespace cw = zhouzhu::liquid_water::container;
namespace wc = zhouzhu::world_compose;
namespace kr = zhouzhu::kernel;

namespace {

int g_failures = 0;

void check_impl(bool cond, const char *expr, int line, const std::string &reason_zh) {
    if (!cond) {
        ++g_failures;
        std::cerr << "[FAIL] 行 " << line << ": " << reason_zh
                  << " | 断言表达式: (" << expr << ")\n";
    }
}

#define CHECK_ZH(cond, reason_zh) \
    check_impl(static_cast<bool>(cond), #cond, __LINE__, (reason_zh))

struct TempDir {
    fs::path path;

    explicit TempDir(const std::string &tag) {
        const auto ns = std::chrono::steady_clock::now().time_since_epoch().count();
#ifdef _WIN32
        const unsigned long pid = static_cast<unsigned long>(_getpid());
#else
        const unsigned long pid = static_cast<unsigned long>(::getpid());
#endif
        path = fs::temp_directory_path() /
                ("zhouzhu_wc_" + tag + "_" + std::to_string(pid) + "_" + std::to_string(ns));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }

    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }

    TempDir(const TempDir &) = delete;
    TempDir &operator=(const TempDir &) = delete;
};

struct LiveObserverStopGuard {
    wc::ContainerWaterIslandHost &host;

    explicit LiveObserverStopGuard(wc::ContainerWaterIslandHost &h) noexcept : host(h) {}
    ~LiveObserverStopGuard() noexcept {
        host.stop_live_observer();
    }

    LiveObserverStopGuard(const LiveObserverStopGuard &) = delete;
    LiveObserverStopGuard &operator=(const LiveObserverStopGuard &) = delete;
};

#ifdef _WIN32
struct WsaSessionGuard {
    bool active = false;

    WsaSessionGuard() noexcept {
        WSADATA wsa{};
        active = (::WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    }
    ~WsaSessionGuard() noexcept {
        if (active) {
            ::WSACleanup();
        }
    }

    WsaSessionGuard(const WsaSessionGuard &) = delete;
    WsaSessionGuard &operator=(const WsaSessionGuard &) = delete;
};
#endif

struct HttpReply {
    bool ok_transport = false;
    int status_code = 0;
    std::string headers;
    std::string body;
    std::string error_zh;
};

HttpReply http_request_loopback(uint16_t port, const std::string &method, const std::string &target) {
    HttpReply out;
#ifdef _WIN32
    using sock_t = SOCKET;
    constexpr sock_t kBadSock = INVALID_SOCKET;
    auto close_fn = [](sock_t s) noexcept { ::closesocket(s); };
    WsaSessionGuard wsa;
    if (!wsa.active) {
        out.error_zh = "Winsock2 WSAStartup 初始化失败";
        return out;
    }
#else
    using sock_t = int;
    constexpr sock_t kBadSock = -1;
    auto close_fn = [](sock_t s) noexcept { ::close(s); };
#endif

    const sock_t s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kBadSock) {
        out.error_zh = "创建本机 HTTP 客户端 socket 失败";
        return out;
    }

#ifdef _WIN32
    DWORD timeout_ms = 5000;
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeout_ms), sizeof(timeout_ms));
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&timeout_ms), sizeof(timeout_ms));
#else
    timeval tv{};
    tv.tv_sec = 5;
    tv.tv_usec = 0;
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(s, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0) {
        out.error_zh = "连接 127.0.0.1:" + std::to_string(port) + " 失败";
        close_fn(s);
        return out;
    }

    std::ostringstream req_os;
    req_os << method << ' ' << target << " HTTP/1.1\r\n"
           << "Host: 127.0.0.1:" << port << "\r\n"
           << "Connection: close\r\n\r\n";
    const std::string req = req_os.str();

    size_t sent = 0;
    while (sent < req.size()) {
        const int n = ::send(s, req.data() + sent, static_cast<int>(req.size() - sent), 0);
        if (n <= 0) {
            out.error_zh = "发送 HTTP 请求字节流失败";
            close_fn(s);
            return out;
        }
        sent += static_cast<size_t>(n);
    }

    std::string raw;
    raw.reserve(16384);
    char buf[4096];
    for (;;) {
        const int n = ::recv(s, buf, static_cast<int>(sizeof(buf)), 0);
        if (n > 0) {
            raw.append(buf, static_cast<size_t>(n));
        } else {
            break;
        }
    }
    close_fn(s);

    const size_t sep = raw.find("\r\n\r\n");
    if (sep == std::string::npos) {
        out.error_zh = "HTTP 响应未包含完整的头部结束分隔符";
        return out;
    }
    out.headers = raw.substr(0, sep);
    out.body = raw.substr(sep + 4);

    const size_t eol = out.headers.find("\r\n");
    const std::string status_line = (eol == std::string::npos) ? out.headers : out.headers.substr(0, eol);
    std::istringstream sl(status_line);
    std::string http_ver;
    int code = 0;
    sl >> http_ver >> code;
    if (code <= 0) {
        out.error_zh = "解析 HTTP 状态码失败: " + status_line;
        return out;
    }

    out.status_code = code;
    out.ok_transport = true;
    return out;
}

bool start_live_with_fallback(
        wc::ContainerWaterIslandHost &host,
        const std::vector<uint16_t> &candidate_ports,
        uint16_t &r_bound_port,
        std::string &r_error) {
    r_bound_port = 0;
    std::string last_err;
    for (uint16_t p : candidate_ports) {
        if (host.start_live_observer(p, last_err)) {
            r_bound_port = p;
            return true;
        }
    }
    r_error = last_err;
    return false;
}

bool has_island_6068_quartet(const fs::path &dir) {
    std::error_code ec;
    const fs::path ws = dir / "watershed";
    const std::array<const char *, 4> required = {
        "config.tsv",
        "island-1.zib",
        "weather.bin",
        "island-1.hydro",
    };
    for (const char *fname : required) {
        const fs::path fp = ws / fname;
        if (!fs::is_regular_file(fp, ec)) {
            return false;
        }
        const auto fsz = fs::file_size(fp, ec);
        if (ec || fsz < 256u) { // 拒绝空文件或未拉取的 LFS 指针文件
            return false;
        }
    }
    return true;
}

bool locate_island_6068_package_dir(std::string &r_dir_u8, std::string &r_reason_zh) {
    std::vector<fs::path> candidates;
#ifdef ZHOUZHU_SOURCE_DIR
    const fs::path src_root = fs::u8path(ZHOUZHU_SOURCE_DIR);
    candidates.push_back(src_root / "build/island-body-6068-hydro2/game/groups/6068");
    candidates.push_back(src_root / "build/p1-review-20261224/all");
#endif
    candidates.push_back(fs::u8path("build/island-body-6068-hydro2/game/groups/6068"));
    candidates.push_back(fs::u8path("../build/island-body-6068-hydro2/game/groups/6068"));
    candidates.push_back(fs::u8path("../../build/island-body-6068-hydro2/game/groups/6068"));
    candidates.push_back(fs::u8path("build/p1-review-20261224/all"));
    candidates.push_back(fs::u8path("../build/p1-review-20261224/all"));
    candidates.push_back(fs::u8path("../../build/p1-review-20261224/all"));

    for (const auto &cand : candidates) {
        if (has_island_6068_quartet(cand)) {
            std::error_code ec;
            const fs::path abs_p = fs::absolute(cand, ec);
            r_dir_u8 = (ec ? cand : abs_p).u8string();
            return true;
        }
    }

    std::ostringstream oss;
    oss << "未找到包含完整四件套 (watershed/config.tsv, island-1.zib, weather.bin, island-1.hydro) "
        << "的 6068-1 实岛数据包目录；已按优先级探测 " << candidates.size() << " 个候选路径";
    r_reason_zh = oss.str();
    return false;
}

template <size_t N>
bool all_vec_finite(const std::vector<std::array<float, N>> &arr) noexcept {
    for (const auto &v : arr) {
        for (size_t k = 0; k < N; ++k) {
            if (!std::isfinite(v[k])) {
                return false;
            }
        }
    }
    return true;
}

bool all_indices_valid(const std::vector<int32_t> &indices, size_t vertex_count) noexcept {
    if (indices.empty() || (indices.size() % 3u) != 0u) {
        return false;
    }
    for (int32_t idx : indices) {
        if (idx < 0 || static_cast<size_t>(idx) >= vertex_count) {
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Test 1: DOD 配方共享、实体登记与 IWaterSurfaceView 查询
// ---------------------------------------------------------------------------
void test_1_dod_recipes_registry_and_water_view(const cw::IslandPackageSpec &spec) {
    std::cout << "[Test 1] DOD 配方共享、实体登记与 IWaterSurfaceView 只读查询\n";

    wc::ContainerWaterIslandHost host;
    std::string err;
    const bool loaded = host.load_island(spec, cw::IslandAdapterOptions{}, 0, err);
    CHECK_ZH(loaded, "加载 6068-1 实岛数据包失败: " + err);
    if (!loaded) return;

    const wc::HostStats stats = host.get_stats();
    CHECK_ZH(stats.loaded, "宿主加载后 stats.loaded 必须为 true");
    CHECK_ZH(stats.container_count > 0, "实岛容器总数 container_count 必须大于 0");
    CHECK_ZH(stats.door_count > 0, "实岛接触门总数 door_count 必须大于 0");
    CHECK_ZH(stats.entity_count > 0, "自动登记天然水体实体数 entity_count 必须大于 0");
    CHECK_ZH(stats.recipe_count == 5u,
            "全局静态配方数量 recipe_count 必须为 5，实际=" + std::to_string(stats.recipe_count));
    CHECK_ZH(stats.dormant_containers > 0u,
            "6068-1 开局侧向干漫滩休眠容器数 dormant_containers 必须大于 0");
    CHECK_ZH(stats.river_segment_count + stats.lake_count == stats.entity_count,
            "天然河段与天然湖泊实体之和应等于初始 entity_count");
    CHECK_ZH(!stats.live_running && stats.live_port == 0u,
            "live_port=0 时不应启动后台 HTTP 监听线程");

    // 核验全宇宙唯一静态只读 RecipeCatalog
    const wc::RecipeCatalog &catalog = wc::RecipeCatalog::instance();
    CHECK_ZH(&wc::RecipeCatalog::instance() == &catalog, "RecipeCatalog::instance() 必须返回全局唯一静态实例");
    CHECK_ZH(catalog.count() == 5u && catalog.all().size() == 5u, "RecipeCatalog 必须严格只包含 5 份静态配方");
    CHECK_ZH(catalog.find(wc::kRecipeRiverSegment) != nullptr &&
             catalog.find(wc::kRecipeLakeBasin) != nullptr &&
             catalog.find(wc::kRecipeExcavatedCanal) != nullptr &&
             catalog.find(wc::kRecipeEarthDam) != nullptr &&
             catalog.find(wc::kRecipeWaterBarrel) != nullptr,
            "5 类内置配方 ID 均须可按 O(1) 查表命中");
    CHECK_ZH(catalog.find(0u) == nullptr && catalog.find(999u) == nullptr,
            "未定义的 recipe_id 查表必须返回 nullptr");

    // 核验所有已登记实体的 recipe_id 合法、ID 唯一、水体绑定下标不越界
    const wc::EntityRegistry reg = host.snapshot_registry();
    CHECK_ZH(reg.entity_count() == stats.entity_count, "快照注册表实体数与 HostStats 不一致");

    std::unordered_set<wc::EntityId> unique_ids;
    unique_ids.reserve(reg.entity_count());
    for (const auto &tr : reg.transforms().dense()) {
        CHECK_ZH(tr.entity_id != wc::kInvalidEntityId, "已登记实体不得包含无效 ID 0");
        CHECK_ZH(unique_ids.insert(tr.entity_id).second,
                "发现重复的 EntityId: " + std::to_string(tr.entity_id));
        const wc::RecipeDef *rec = catalog.find(tr.recipe_id);
        CHECK_ZH(rec != nullptr, "实体引用了非法 recipe_id: " + std::to_string(tr.recipe_id));
        CHECK_ZH(reg.find_recipe_of(tr.entity_id) == rec,
                "EntityRegistry::find_recipe_of 必须直接指向静态 RecipeCatalog 条目（零每实体拷贝）");
        CHECK_ZH(std::isfinite(tr.x_m) && std::isfinite(tr.y_m) &&
                 std::isfinite(tr.z_m) && std::isfinite(tr.radius_m) && tr.radius_m > 0.0,
                "实体空间包围圆变换参数必须为有限正值");

        const wc::WaterBindingEntry *wb = reg.find_water_binding(tr.entity_id);
        CHECK_ZH(wb != nullptr && wb->container_idx >= 0 &&
                 static_cast<uint32_t>(wb->container_idx) < stats.container_count,
                "天然水体实体必须绑定合法容器槽位下标");
    }

    // 核验 SpatialGrid2D::query_radius 在代表性断面站命中非空且确定性升序去重
    std::vector<wc::EntityId> grid_hits;
    reg.spatial_grid().query_radius(stats.sample_station_x, stats.sample_station_z, 32.0, grid_hits);
    CHECK_ZH(!grid_hits.empty(),
            "SpatialGrid2D::query_radius 在 (sample_station_x, sample_station_z) 处命中结果不能为空");
    for (size_t i = 1; i < grid_hits.size(); ++i) {
        CHECK_ZH(grid_hits[i - 1] < grid_hits[i], "SpatialGrid2D 查询结果必须严格升序且无重复");
    }

    // 核验 IWaterSurfaceView 多态点查与最近河道检索
    const kr::IWaterSurfaceView &water_view = host;
    const kr::WaterPointSample ws = water_view.sample_water(stats.sample_station_x, stats.sample_station_z);
    CHECK_ZH(ws.has_water, "sample_water 在代表性主河道断面站处必须返回 has_water == true");
    CHECK_ZH(std::isfinite(ws.water_surface_y_m) &&
             std::isfinite(ws.water_depth_m) &&
             std::isfinite(ws.flow_speed_mps) &&
             std::isfinite(ws.flow_dir_x) &&
             std::isfinite(ws.flow_dir_z) &&
             std::isfinite(ws.floodplain_risk_01) &&
             std::isfinite(ws.available_stream_power_kw),
            "sample_water 返回的所有水力物理量必须为有限值");
    CHECK_ZH(ws.water_depth_m > 0.0,
            "sample_water 在代表性河道断面站处水深必须 > 0，实际=" + std::to_string(ws.water_depth_m));

    kr::NearestChannelHit hit;
    const bool found_ch = water_view.find_nearest_channel(
            stats.sample_station_x, stats.sample_station_z, 500.0, hit);
    CHECK_ZH(found_ch && hit.found,
            "find_nearest_channel(sx, sz, 500.0) 必须返回 true 且 hit.found == true");
    CHECK_ZH(std::isfinite(hit.distance_m) && hit.distance_m <= 500.0 &&
             std::isfinite(hit.water_surface_y_m) && hit.water_depth_m > 0.0 && hit.width_m > 0.0,
            "find_nearest_channel 命中结果几何与水深字段必须合法有效");

    std::cout << "  PASS (containers=" << stats.container_count
              << ", entities=" << stats.entity_count
              << ", dormant=" << stats.dormant_containers
              << ", depth=" << ws.water_depth_m << " m)\n";
}

// ---------------------------------------------------------------------------
// Test 2: Stage A LiveObserverServer 只读 HTTP 与零干扰
// ---------------------------------------------------------------------------
void test_2_live_observer_readonly_http_and_zero_interference(const cw::IslandPackageSpec &spec) {
    std::cout << "[Test 2] Stage A LiveObserverServer 本机只读 HTTP 与双宿主零干扰对拍\n";

    wc::ContainerWaterIslandHost host_a;
    wc::ContainerWaterIslandHost host_b;
    LiveObserverStopGuard stop_guard_a(host_a);

    std::string err;
    CHECK_ZH(host_a.load_island(spec, cw::IslandAdapterOptions{}, 0, err),
            "宿主 A 加载 6068-1 失败: " + err);
    CHECK_ZH(host_b.load_island(spec, cw::IslandAdapterOptions{}, 0, err),
            "宿主 B 加载 6068-1 失败: " + err);
    if (!host_a.is_loaded() || !host_b.is_loaded()) return;

    uint16_t bound_port = 0;
    const bool live_ok = start_live_with_fallback(host_a, {14194u, 14294u, 14394u, 14494u}, bound_port, err);
    CHECK_ZH(live_ok && bound_port > 0u && host_a.is_live_observer_running(),
            "宿主 A 启动本机只读观察端口失败: " + err);
    if (!live_ok) return;

    // 1. 核验 4 个 HTTP 端点契约
    const HttpReply r_status = http_request_loopback(bound_port, "GET", "/api/live/status");
    CHECK_ZH(r_status.ok_transport && r_status.status_code == 200,
            "GET /api/live/status 应返回 HTTP 200，实际=" +
            std::to_string(r_status.status_code) + " " + r_status.error_zh);
    CHECK_ZH(r_status.body.find("zhouzhu.liquid_water.live.v1") != std::string::npos,
            "GET /api/live/status 响应必须包含服务标识 zhouzhu.liquid_water.live.v1");

    const HttpReply r_scene = http_request_loopback(bound_port, "GET", "/api/live/scene");
    CHECK_ZH(r_scene.ok_transport && r_scene.status_code == 200,
            "GET /api/live/scene 应返回 HTTP 200，实际=" +
            std::to_string(r_scene.status_code) + " " + r_scene.error_zh);
    CHECK_ZH(r_scene.body.find("\"containers\"") != std::string::npos &&
             r_scene.body.find("\"fold_summary\"") != std::string::npos,
            "GET /api/live/scene 响应必须包含 \"containers\" 与 \"fold_summary\" 字段");

    const HttpReply r_snap = http_request_loopback(bound_port, "GET", "/api/live/snapshot");
    CHECK_ZH(r_snap.ok_transport && r_snap.status_code == 200,
            "GET /api/live/snapshot 应返回 HTTP 200，实际=" +
            std::to_string(r_snap.status_code) + " " + r_snap.error_zh);
    // container_water_island_host.cpp 中快照 Base64 实际字段名为 "zzcw_b64"
    CHECK_ZH(r_snap.body.find("\"zzcw_b64\"") != std::string::npos,
            "GET /api/live/snapshot 响应必须包含 Base64 快照字段 \"zzcw_b64\"");

    const HttpReply r_post = http_request_loopback(bound_port, "POST", "/api/live/status");
    CHECK_ZH(r_post.ok_transport && r_post.status_code == 405,
            "POST /api/live/status 非只读方法必须被拒绝并返回 HTTP 405，实际=" +
            std::to_string(r_post.status_code));

    // 2. 多次高频轮询 HTTP 的同时推进宿主 A 与无监听宿主 B，断言零物理干扰与零虚假唤醒
    double max_diff = 0.0;
    for (int step = 0; step < 3; ++step) {
        const HttpReply poll_scene = http_request_loopback(bound_port, "GET", "/api/live/scene");
        const HttpReply poll_snap = http_request_loopback(bound_port, "GET", "/api/live/snapshot");
        CHECK_ZH(poll_scene.status_code == 200 && poll_snap.status_code == 200,
                "推进期间并发轮询 /api/live/scene 与 /api/live/snapshot 必须稳定返回 200");

        CHECK_ZH(host_a.advance(60.0, err), "宿主 A 第 " + std::to_string(step + 1) + " 步推进失败: " + err);
        CHECK_ZH(host_b.advance(60.0, err), "宿主 B 第 " + std::to_string(step + 1) + " 步推进失败: " + err);

        const HttpReply poll_status = http_request_loopback(bound_port, "GET", "/api/live/status");
        CHECK_ZH(poll_status.status_code == 200, "推进后轮询 /api/live/status 应返回 200");

        const wc::HostStats sa = host_a.get_stats();
        const wc::HostStats sb = host_b.get_stats();
        const double d_tot = std::abs(sa.total_volume_m3 - sb.total_volume_m3);
        const double d_inf = std::abs(sa.inflight_volume_m3 - sb.inflight_volume_m3);
        const double d_exp = std::abs(sa.total_export_m3 - sb.total_export_m3);
        max_diff = std::max({max_diff, d_tot, d_inf, d_exp});

        CHECK_ZH(sa.active_containers == sb.active_containers,
                "HTTP 实时观察不得改变活跃容器计数 active_containers");
        CHECK_ZH(sa.dormant_containers == sb.dormant_containers && sa.dormant_containers > 0u,
                "HTTP 实时观察绝不能唤醒任何休眠容器 dormant_containers");
    }

    CHECK_ZH(max_diff == 0.0,
            "开启 LiveObserverServer 轮询的宿主 A 与静默宿主 B 水量状态必须逐比特零偏差，实际 max_diff=" +
            std::to_string(max_diff));

    host_a.stop_live_observer();
    CHECK_ZH(!host_a.is_live_observer_running() && host_a.live_observer_port() == 0u,
            "调用 stop_live_observer() 后监听状态必须立即关闭");

    std::cout << "  PASS (port=127.0.0.1:" << bound_port
              << ", 3x60s max_diff=" << max_diff
              << ", dormant=" << host_b.get_stats().dormant_containers << ")\n";
}

// ---------------------------------------------------------------------------
// Test 3: Stage A 只读三维网格生成
// ---------------------------------------------------------------------------
void test_3_readonly_3d_mesh_generation(const cw::IslandPackageSpec &spec) {
    std::cout << "[Test 3] Stage A 只读三维网格生成（水面 / 悬崖瀑布 / 结构物）\n";

    wc::ContainerWaterIslandHost host;
    std::string err;
    CHECK_ZH(host.load_island(spec, cw::IslandAdapterOptions{}, 0, err),
            "加载 6068-1 失败: " + err);
    if (!host.is_loaded()) return;

    CHECK_ZH(host.advance(60.0, err), "推进 60s 失败: " + err);
    const wc::HostStats stats_before = host.get_stats();

    wc::WaterSurfaceMeshData surface;
    wc::WaterfallMeshData falls;
    wc::StructureOverlayMeshData structures;
    host.build_meshes(surface, falls, structures);

    const wc::HostStats stats_after = host.get_stats();
    CHECK_ZH(stats_before.sim_time_s == stats_after.sim_time_s &&
             stats_before.total_volume_m3 == stats_after.total_volume_m3 &&
             stats_before.dormant_containers == stats_after.dormant_containers,
            "build_meshes 必须严格只读，不得改变模拟时钟、总水量或休眠容器数");

    CHECK_ZH(!surface.positions.empty() && !surface.indices.empty(),
            "实岛水面网格 positions 与 indices 均不能为空");
    CHECK_ZH(surface.normals.size() == surface.positions.size() &&
             surface.tangents.size() == surface.positions.size() &&
             surface.custom0.size() == surface.positions.size() &&
             surface.custom1.size() == surface.positions.size(),
            "水面网格各顶点属性数组长度必须与 positions 完全一致");
    CHECK_ZH(all_vec_finite(surface.positions) &&
             all_vec_finite(surface.normals) &&
             all_vec_finite(surface.tangents) &&
             all_vec_finite(surface.custom0) &&
             all_vec_finite(surface.custom1),
            "水面网格全部顶点坐标、法线、切线与 custom0/custom1 必须为有限浮点数");
    CHECK_ZH(all_indices_valid(surface.indices, surface.positions.size()),
            "水面网格三角形索引数量须为 3 的倍数且无越界下标");

    size_t positive_depth_verts = 0;
    for (const auto &c0 : surface.custom0) {
        if (c0[3] > 0.0f) {
            ++positive_depth_verts;
        }
    }
    CHECK_ZH(positive_depth_verts > 0u,
            "水面网格必须存在 custom0[3] > 0.0（正水深）的河道/湖泊顶点");

    if (stats_before.active_waterfall_doors > 0u) {
        CHECK_ZH(!falls.positions.empty() && !falls.indices.empty(),
                "存在活跃悬崖外流门时，瀑布水帘网格 falls.positions / indices 不能为空");
        CHECK_ZH(falls.normals.size() == falls.positions.size() &&
                 falls.uvs.size() == falls.positions.size() &&
                 falls.custom0.size() == falls.positions.size(),
                "瀑布水帘网格法线、UV、custom0 长度必须与 positions 一致");
        CHECK_ZH(all_vec_finite(falls.positions) &&
                 all_vec_finite(falls.normals) &&
                 all_vec_finite(falls.uvs) &&
                 all_vec_finite(falls.custom0),
                "瀑布水帘网格全部顶点属性必须为有限浮点数");
        CHECK_ZH(all_indices_valid(falls.indices, falls.positions.size()),
                "瀑布水帘网格三角形索引必须合法且不越界");
    }

    CHECK_ZH(structures.empty(), "未放置土坝或接水桶前结构物叠加网格应为空");

    std::cout << "  PASS (surface_verts=" << surface.positions.size()
              << ", positive_depth_verts=" << positive_depth_verts
              << ", active_waterfalls=" << stats_before.active_waterfall_doors
              << ", fall_verts=" << falls.positions.size() << ")\n";
}

// ---------------------------------------------------------------------------
// Test 4: Stage B 挖水渠只读预览 + 施工 + 进水 + 水面网格 + 实况观察同步
// ---------------------------------------------------------------------------
void test_4_dig_canal_preview_execute_inflow_and_mesh(const cw::IslandPackageSpec &spec) {
    std::cout << "[Test 4] Stage B 开挖引水渠只读预览、动态拓扑施工、进水与水面网格增量\n";

    wc::ContainerWaterIslandHost host;
    LiveObserverStopGuard stop_guard(host);

    std::string err;
    CHECK_ZH(host.load_island(spec, cw::IslandAdapterOptions{}, 0, err),
            "加载 6068-1 失败: " + err);
    if (!host.is_loaded()) return;

    uint16_t live_port = 0;
    const bool live_ok = start_live_with_fallback(host, {14195u, 14295u, 14395u, 14495u}, live_port, err);
    CHECK_ZH(live_ok, "Test 4 启动本机只读观察端口失败: " + err);

    const wc::HostStats stats0 = host.get_stats();
    wc::WaterSurfaceMeshData surf_before;
    wc::WaterfallMeshData falls_before;
    wc::StructureOverlayMeshData struct_before;
    host.build_meshes(surf_before, falls_before, struct_before);

    const double sx = stats0.sample_station_x;
    const double sz = stats0.sample_station_z;
    const double x0 = sx + 8.0;
    const double z0 = sz;
    const double x1 = sx + 38.0;
    const double z1 = sz;
    const double canal_w = 3.0;
    const double canal_d = 2.0;

    // 先做一次只读探测获取将要连通的源河段容器实时水位 source_head_m，
    // 再构造地面高度为 source_head_m + 0.8m，使得挖深 2.0m 后渠底为 source_head_m - 1.2m，严格低于源河面。
    const wc::CanalPreview probe = host.preview_dig_canal(x0, z0, x1, z1, canal_w, canal_d);
    CHECK_ZH(probe.valid && probe.source_container_idx >= 0,
            "探测源河道失败: " + probe.reject_reason);
    const double custom_ground_y = probe.source_head_m + 0.8;
    const auto ground_fn = [custom_ground_y](double, double) -> double {
        return custom_ground_y;
    };

    const wc::CanalPreview preview = host.preview_dig_canal(
            x0, z0, x1, z1, canal_w, canal_d, ground_fn);
    CHECK_ZH(preview.valid, "preview_dig_canal 必须合法通过，拒绝原因: " + preview.reject_reason);
    CHECK_ZH(preview.will_receive_water_immediately,
            "渠底低于源河道实时水位时 preview.will_receive_water_immediately 必须为 true");

    const wc::HostStats stats_after_preview = host.get_stats();
    CHECK_ZH(stats_after_preview.container_count == stats0.container_count &&
             stats_after_preview.door_count == stats0.door_count &&
             stats_after_preview.entity_count == stats0.entity_count &&
             stats_after_preview.canal_count == 0u &&
             stats_after_preview.total_volume_m3 == stats0.total_volume_m3,
            "preview_dig_canal 必须严格只读，绝不能改动容器数、门数、实体数或总水量");

    // 执行开挖
    wc::EntityId canal_id = wc::kInvalidEntityId;
    const bool dug = host.execute_dig_canal(
            x0, z0, x1, z1, canal_w, canal_d, ground_fn, canal_id, err);
    CHECK_ZH(dug && canal_id != wc::kInvalidEntityId, "execute_dig_canal 执行失败: " + err);
    if (!dug) return;

    const wc::HostStats stats_dug = host.get_stats();
    CHECK_ZH(stats_dug.canal_count == 1u, "挖渠后 canal_count 必须为 1");
    CHECK_ZH(stats_dug.container_count == stats0.container_count + 1u,
            "挖渠后 container_count 必须增加 1");
    CHECK_ZH(stats_dug.door_count == stats0.door_count + 1u,
            "挖渠后 door_count 必须增加 1");
    CHECK_ZH(stats_dug.entity_count == stats0.entity_count + 1u,
            "挖渠后 entity_count 必须增加 1");

    // 推进 5 x 60s 让河水经双向接触门流入新水渠容器 C1
    for (int i = 0; i < 5; ++i) {
        CHECK_ZH(host.advance(60.0, err), "挖渠后第 " + std::to_string(i + 1) + " 步推进失败: " + err);
    }

    double canal_vol = 0.0;
    double canal_head = 0.0;
    CHECK_ZH(host.query_entity_water(canal_id, canal_vol, canal_head),
            "query_entity_water 查询新水渠实体失败");
    CHECK_ZH(canal_vol > 0.0 && canal_head > preview.bed_y_m + 1e-3,
            "推进 300s 后新水渠必须进水（canal_vol > 0 且水位高于渠底），实测 vol=" +
            std::to_string(canal_vol));

    const kr::WaterPointSample canal_mid_sample = host.sample_water(0.5 * (x0 + x1), 0.5 * (z0 + z1));
    CHECK_ZH(canal_mid_sample.has_water && canal_mid_sample.water_depth_m > 0.0,
            "新水渠中点处 sample_water 必须命中正水深水面");

    wc::WaterSurfaceMeshData surf_after;
    wc::WaterfallMeshData falls_after;
    wc::StructureOverlayMeshData struct_after;
    host.build_meshes(surf_after, falls_after, struct_after);
    // 全岛河湖采用动态贴岸 Marching Triangles，推进 300s 后远端湖岸顶点数会随水位微调；
    // 这里精确核验新水渠包围盒内确实生成了带正水深且贴合新渠底的三维水面顶点。
    size_t canal_wet_verts = 0;
    const double min_cx = std::min(x0, x1) - 4.0;
    const double max_cx = std::max(x0, x1) + 4.0;
    const double min_cz = std::min(z0, z1) - 4.0;
    const double max_cz = std::max(z0, z1) + 4.0;
    for (size_t vi = 0; vi < surf_after.positions.size(); ++vi) {
        const auto &p = surf_after.positions[vi];
        const auto &c0 = surf_after.custom0[vi];
        if (p[0] >= min_cx && p[0] <= max_cx &&
            p[2] >= min_cz && p[2] <= max_cz &&
            std::abs(p[1] - canal_head) < 0.15 &&
            c0[3] > 0.0f) {
            ++canal_wet_verts;
        }
    }
    CHECK_ZH(canal_wet_verts >= 6u && surf_after.indices.size() > 0u,
            "新水渠进水后渠线范围内必须生成贴槽正水深水面顶点 (>=6)，实测=" + std::to_string(canal_wet_verts));
    CHECK_ZH(all_vec_finite(surf_after.positions) && all_vec_finite(surf_after.custom0),
            "包含新水渠的三维水面网格顶点与 custom0 必须全部有限");

    if (live_ok && live_port > 0u) {
        const HttpReply scene_rep = http_request_loopback(live_port, "GET", "/api/live/scene");
        CHECK_ZH(scene_rep.ok_transport && scene_rep.status_code == 200,
                "挖渠后请求 GET /api/live/scene 应返回 200");
        CHECK_ZH(scene_rep.body.find("\"name\":\"C1\"") != std::string::npos,
                "GET /api/live/scene 必须实时可见新增水渠容器名 \"C1\"");
    }
    host.stop_live_observer();

    std::cout << "  PASS (canal_id=" << canal_id
              << ", canal_vol=" << canal_vol << " m3"
              << ", canal_depth=" << (canal_head - preview.bed_y_m) << " m"
              << ", canal_wet_verts=" << canal_wet_verts << ")\n";
}

// ---------------------------------------------------------------------------
// Test 5: Stage B 筑土坝蓄水抬高
// ---------------------------------------------------------------------------
void test_5_place_earth_dam_impoundment(const cw::IslandPackageSpec &spec) {
    std::cout << "[Test 5] Stage B 筑造夯土拦河坝、结构物网格生成与蓄水雍高对照\n";

    wc::ContainerWaterIslandHost host_ctrl;
    wc::ContainerWaterIslandHost host_dam;
    std::string err;
    CHECK_ZH(host_ctrl.load_island(spec, cw::IslandAdapterOptions{}, 0, err),
            "对照组加载 6068-1 失败: " + err);
    CHECK_ZH(host_dam.load_island(spec, cw::IslandAdapterOptions{}, 0, err),
            "实验组加载 6068-1 失败: " + err);
    if (!host_ctrl.is_loaded() || !host_dam.is_loaded()) return;

    const wc::HostStats s0 = host_dam.get_stats();
    wc::EntityId dam_id = wc::kInvalidEntityId;
    const bool placed = host_dam.execute_place_earth_dam(
            s0.sample_station_x, s0.sample_station_z, 1.5, dam_id, err);
    CHECK_ZH(placed && dam_id != wc::kInvalidEntityId, "execute_place_earth_dam 执行失败: " + err);
    if (!placed) return;

    const wc::HostStats s_dam = host_dam.get_stats();
    CHECK_ZH(s_dam.dam_count == 1u, "筑坝后 dam_count 必须为 1");

    wc::WaterSurfaceMeshData surf;
    wc::WaterfallMeshData falls;
    wc::StructureOverlayMeshData structs;
    host_dam.build_meshes(surf, falls, structs);
    CHECK_ZH(!structs.positions.empty() && !structs.indices.empty(),
            "筑坝后 build_meshes 必须产出非空 structures.positions 与 indices");
    CHECK_ZH(structs.normals.size() == structs.positions.size() &&
             structs.colors.size() == structs.positions.size() &&
             all_vec_finite(structs.positions) &&
             all_vec_finite(structs.normals) &&
             all_vec_finite(structs.colors) &&
             all_indices_valid(structs.indices, structs.positions.size()),
            "土坝结构物网格属性与三角形索引必须完整且全为有限值");

    // 定位土坝拦截的河段容器下标，并在对照组注册表中找到对应的天然河段实体以精确对比同容器水位
    const wc::EntityRegistry reg_dam = host_dam.snapshot_registry();
    const wc::WaterBindingEntry *dam_wb = reg_dam.find_water_binding(dam_id);
    CHECK_ZH(dam_wb != nullptr && dam_wb->container_idx >= 0, "土坝实体必须绑定被拦截的河道容器槽位");
    if (!dam_wb || dam_wb->container_idx < 0) return;

    wc::EntityId ctrl_river_eid = wc::kInvalidEntityId;
    const wc::EntityRegistry reg_ctrl = host_ctrl.snapshot_registry();
    for (const auto &wb : reg_ctrl.water_bindings().dense()) {
        if (wb.container_idx == dam_wb->container_idx) {
            ctrl_river_eid = wb.entity_id;
            break;
        }
    }
    CHECK_ZH(ctrl_river_eid != wc::kInvalidEntityId, "对照组中必须存在与实验组同一下标的天然河段实体");
    if (ctrl_river_eid == wc::kInvalidEntityId) return;

    // 两组各推进 10 x 60s = 600s
    for (int i = 0; i < 10; ++i) {
        CHECK_ZH(host_ctrl.advance(60.0, err), "对照组推进失败: " + err);
        CHECK_ZH(host_dam.advance(60.0, err), "实验组推进失败: " + err);
    }

    double vol_ctrl = 0.0, head_ctrl = 0.0;
    double vol_dam = 0.0, head_dam = 0.0;
    CHECK_ZH(host_ctrl.query_entity_water(ctrl_river_eid, vol_ctrl, head_ctrl),
            "查询对照组河段容器水位失败");
    CHECK_ZH(host_dam.query_entity_water(dam_id, vol_dam, head_dam),
            "查询实验组筑坝河段容器水位失败");

    const double head_raise_m = head_dam - head_ctrl;
    CHECK_ZH(head_dam > head_ctrl && head_raise_m > 0.001,
            "筑造 1.5m 土坝推进 600s 后上游/本地水位必须显著抬升 (> 0.001m)，实测 head_ctrl=" +
            std::to_string(head_ctrl) + ", head_dam=" + std::to_string(head_dam));
    CHECK_ZH(vol_dam > vol_ctrl,
            "实验组拦河蓄水体积必须大于未筑坝对照组");

    std::cout << "  PASS (container_idx=" << dam_wb->container_idx
              << ", head_ctrl=" << head_ctrl << " m -> head_dam=" << head_dam
              << " m, +dh=" << head_raise_m << " m"
              << ", struct_verts=" << structs.positions.size() << ")\n";
}

// ---------------------------------------------------------------------------
// Test 6: Stage B 接水木桶 + 倒水质量守恒
// ---------------------------------------------------------------------------
void test_6_water_barrel_rain_catch_and_tip_conservation(const cw::IslandPackageSpec &spec) {
    std::cout << "[Test 6] Stage B 露天接雨木桶接水与倾倒全系统严格质量守恒\n";

    wc::ContainerWaterIslandHost host;
    std::string err;
    CHECK_ZH(host.load_island(spec, cw::IslandAdapterOptions{}, 0, err),
            "加载 6068-1 失败: " + err);
    if (!host.is_loaded()) return;

    const wc::HostStats s0 = host.get_stats();
    const double bx = s0.sample_station_x + 5.0;
    const double bz = s0.sample_station_z + 5.0;
    const double by = s0.sample_station_bed_y + 2.0;

    wc::EntityId barrel_id = wc::kInvalidEntityId;
    const bool placed = host.execute_place_water_barrel(bx, bz, by, barrel_id, err);
    CHECK_ZH(placed && barrel_id != wc::kInvalidEntityId,
            "execute_place_water_barrel 执行失败: " + err);
    if (!placed) return;
    CHECK_ZH(host.get_stats().barrel_count == 1u, "放置木桶后 barrel_count 必须为 1");

    wc::WaterSurfaceMeshData surf;
    wc::WaterfallMeshData falls;
    wc::StructureOverlayMeshData structs_empty;
    host.build_meshes(surf, falls, structs_empty);
    CHECK_ZH(!structs_empty.positions.empty() && !structs_empty.indices.empty() &&
             all_vec_finite(structs_empty.positions) &&
             all_indices_valid(structs_empty.indices, structs_empty.positions.size()),
            "空木桶状态 build_meshes 必须生成合法的木桶桶身结构网格");

    // 6068-1 开局锚定第 85 天 07:30（当日起即处于春汛雨带 rain_zone=0 > 0），按 3600s 步进直至接到雨水
    double barrel_vol = 0.0;
    double barrel_head = 0.0;
    int hours_advanced = 0;
    for (int step = 1; step <= 100; ++step) {
        CHECK_ZH(host.advance(3600.0, err), "木桶接雨推进失败: " + err);
        hours_advanced = step;
        CHECK_ZH(host.query_entity_water(barrel_id, barrel_vol, barrel_head),
                "查询木桶实时水量失败");
        if (barrel_vol > 1e-4) {
            break;
        }
    }
    CHECK_ZH(barrel_vol > 0.0 && barrel_head > by,
            "实岛降雨时段推进后木桶必须接到雨水 (barrel_vol > 0)，实测 vol=" +
            std::to_string(barrel_vol));

    wc::StructureOverlayMeshData structs_wet;
    host.build_meshes(surf, falls, structs_wet);
    CHECK_ZH(structs_wet.positions.size() > structs_empty.positions.size(),
            "木桶内有积水时结构物网格应额外生成桶内实时水面圆盘顶点");

    // 记录倾倒前全系统总水量（岛内存储 + 悬崖在途 + 累计离岛导出）与总账守恒残差
    const wc::HostStats stats_before_tip = host.get_stats();
    const double sys_mass_before = stats_before_tip.total_volume_m3 + stats_before_tip.total_export_m3;
    const double barrel_vol_before = barrel_vol;

    double transferred_m3 = 0.0;
    const bool tipped = host.execute_tip_water_barrel(barrel_id, transferred_m3, err);
    CHECK_ZH(tipped, "execute_tip_water_barrel 倾倒失败: " + err);

    double barrel_vol_after = -1.0;
    double barrel_head_after = 0.0;
    CHECK_ZH(host.query_entity_water(barrel_id, barrel_vol_after, barrel_head_after),
            "倾倒后查询木桶水量失败");

    const wc::HostStats stats_after_tip = host.get_stats();
    const double sys_mass_after = stats_after_tip.total_volume_m3 + stats_after_tip.total_export_m3;
    const double sys_mass_diff = std::abs(sys_mass_after - sys_mass_before);
    const double residual_diff = std::abs(stats_after_tip.mass_residual_m3 - stats_before_tip.mass_residual_m3);

    CHECK_ZH(std::abs(transferred_m3 - barrel_vol_before) <= 1e-12,
            "倾倒转移水量 transferred 必须严格等于倾倒前木桶蓄水量");
    CHECK_ZH(barrel_vol_after == 0.0,
            "倾倒后木桶内残余水量必须归零，实测=" + std::to_string(barrel_vol_after));
    CHECK_ZH(sys_mass_diff <= 1e-9 && residual_diff <= 1e-9,
            "倾倒木桶前后全系统总水量（含导出）差值必须 <= 1e-9 m3，实测 diff=" +
            std::to_string(sys_mass_diff));

    std::cout << "  PASS (rain_hours=" << hours_advanced
              << ", caught=" << (barrel_vol_before * 1000.0) << " L"
              << ", transferred=" << (transferred_m3 * 1000.0) << " L"
              << ", sys_mass_diff=" << std::scientific << sys_mass_diff << std::fixed << " m3)\n";
}

// ---------------------------------------------------------------------------
// Test 7: Stage B world_data 原子 2PC 存读一致性与续算等价
// ---------------------------------------------------------------------------
void test_7_world_data_2pc_persistence_and_continuation(const cw::IslandPackageSpec &spec) {
    std::cout << "[Test 7] Stage B world_data 原子 2PC 存读一致性与 +3600s 续算等价\n";

    fs::path removed_path_probe;
    {
        TempDir tmp("2pc_island_compose");
        removed_path_probe = tmp.path;
        const std::string save_dir = (tmp.path / "world_save").u8string();

        wc::ContainerWaterIslandHost host_orig;
        std::string err;
        CHECK_ZH(host_orig.load_island(spec, cw::IslandAdapterOptions{}, 0, err),
                "原宿主加载 6068-1 失败: " + err);
        if (!host_orig.is_loaded()) return;

        const wc::HostStats s0 = host_orig.get_stats();
        const double sx = s0.sample_station_x;
        const double sz = s0.sample_station_z;

        // 1. 依次执行：挖水渠 + 筑土坝 + 放接水桶 + 推进 120s
        const wc::CanalPreview probe = host_orig.preview_dig_canal(sx + 8.0, sz, sx + 38.0, sz, 3.0, 2.0);
        CHECK_ZH(probe.valid, "2PC 测试探测源河道失败: " + probe.reject_reason);
        const double g_y = probe.source_head_m + 0.8;
        const auto ground_fn = [g_y](double, double) -> double { return g_y; };

        wc::EntityId canal_id = wc::kInvalidEntityId;
        wc::EntityId dam_id = wc::kInvalidEntityId;
        wc::EntityId barrel_id = wc::kInvalidEntityId;
        CHECK_ZH(host_orig.execute_dig_canal(sx + 8.0, sz, sx + 38.0, sz, 3.0, 2.0, ground_fn, canal_id, err),
                "2PC 测试挖水渠失败: " + err);
        CHECK_ZH(host_orig.execute_place_earth_dam(sx, sz, 1.5, dam_id, err),
                "2PC 测试筑土坝失败: " + err);
        CHECK_ZH(host_orig.execute_place_water_barrel(sx + 5.0, sz + 5.0, s0.sample_station_bed_y + 2.0, barrel_id, err),
                "2PC 测试放接水木桶失败: " + err);
        CHECK_ZH(host_orig.advance(120.0, err),
                "2PC 测试存档前推进 120s 失败: " + err);

        // 2. 记录存盘时刻（t = 120s）完整状态摘要
        const wc::HostStats snap_stats = host_orig.get_stats();
        double snap_canal_vol = 0.0, snap_canal_head = 0.0;
        double snap_dam_vol = 0.0, snap_dam_head = 0.0;
        double snap_barrel_vol = 0.0, snap_barrel_head = 0.0;
        CHECK_ZH(host_orig.query_entity_water(canal_id, snap_canal_vol, snap_canal_head) &&
                 host_orig.query_entity_water(dam_id, snap_dam_vol, snap_dam_head) &&
                 host_orig.query_entity_water(barrel_id, snap_barrel_vol, snap_barrel_head),
                "存档时刻查询动态实体水量失败");
        CHECK_ZH(snap_canal_vol > 0.0, "存档时刻水渠应已有进水");

        // 3. 原子 2PC 保存至临时世界存档目录
        const bool saved = host_orig.save_snapshot_to_dir(save_dir, err);
        CHECK_ZH(saved, "save_snapshot_to_dir 原子 2PC 存档失败: " + err);
        if (!saved) return;

        // 4. 原宿主连续推进 +3600s 作为连续展开基准
        CHECK_ZH(host_orig.advance(3600.0, err), "原宿主连续推进 3600s 失败: " + err);
        const wc::HostStats cont_stats = host_orig.get_stats();
        double cont_canal_vol = 0.0, cont_canal_head = 0.0;
        double cont_dam_vol = 0.0, cont_dam_head = 0.0;
        double cont_barrel_vol = 0.0, cont_barrel_head = 0.0;
        CHECK_ZH(host_orig.query_entity_water(canal_id, cont_canal_vol, cont_canal_head) &&
                 host_orig.query_entity_water(dam_id, cont_dam_vol, cont_dam_head) &&
                 host_orig.query_entity_water(barrel_id, cont_barrel_vol, cont_barrel_head),
                "原宿主连续推进后查询动态实体水量失败");

        // 5. 新建全新空宿主执行 2PC 读档，先核验读档瞬间严格相等（max_diff == 0.0）
        wc::ContainerWaterIslandHost host_reload;
        const bool loaded = host_reload.load_snapshot_from_dir(save_dir, err);
        CHECK_ZH(loaded && host_reload.is_loaded(),
                "全新空宿主 load_snapshot_from_dir 原子 2PC 读档失败: " + err);
        if (!loaded) return;

        const wc::HostStats reload_stats = host_reload.get_stats();
        double rel_canal_vol = 0.0, rel_canal_head = 0.0;
        double rel_dam_vol = 0.0, rel_dam_head = 0.0;
        double rel_barrel_vol = 0.0, rel_barrel_head = 0.0;
        CHECK_ZH(host_reload.query_entity_water(canal_id, rel_canal_vol, rel_canal_head) &&
                 host_reload.query_entity_water(dam_id, rel_dam_vol, rel_dam_head) &&
                 host_reload.query_entity_water(barrel_id, rel_barrel_vol, rel_barrel_head),
                "读档宿主查询恢复后的动态实体水量失败");

        CHECK_ZH(reload_stats.container_count == snap_stats.container_count &&
                 reload_stats.door_count == snap_stats.door_count &&
                 reload_stats.component_count == snap_stats.component_count &&
                 reload_stats.entity_count == snap_stats.entity_count &&
                 reload_stats.canal_count == snap_stats.canal_count &&
                 reload_stats.dam_count == snap_stats.dam_count &&
                 reload_stats.barrel_count == snap_stats.barrel_count &&
                 reload_stats.active_containers == snap_stats.active_containers &&
                 reload_stats.dormant_containers == snap_stats.dormant_containers &&
                 reload_stats.retired_containers == snap_stats.retired_containers,
                "读档瞬间所有拓扑、实体与活跃/休眠计数必须与存档时刻完全相等");

        const double max_load_diff = std::max({
            std::abs(reload_stats.sim_time_s - snap_stats.sim_time_s),
            std::abs(reload_stats.total_volume_m3 - snap_stats.total_volume_m3),
            std::abs(reload_stats.containers_volume_m3 - snap_stats.containers_volume_m3),
            std::abs(reload_stats.inflight_volume_m3 - snap_stats.inflight_volume_m3),
            std::abs(reload_stats.total_export_m3 - snap_stats.total_export_m3),
            std::abs(rel_canal_vol - snap_canal_vol),
            std::abs(rel_canal_head - snap_canal_head),
            std::abs(rel_dam_vol - snap_dam_vol),
            std::abs(rel_dam_head - snap_dam_head),
            std::abs(rel_barrel_vol - snap_barrel_vol),
            std::abs(rel_barrel_head - snap_barrel_head),
        });
        CHECK_ZH(max_load_diff == 0.0,
                "读档瞬间模拟时刻与全部水量/水位必须与存盘时刻严格零误差相等 (max_diff == 0.0)，实测=" +
                std::to_string(max_load_diff));

        // 6. 读档宿主继续推进 +3600s，断言与连续运行基准完全一致
        CHECK_ZH(host_reload.advance(3600.0, err), "读档宿主续算推进 3600s 失败: " + err);
        const wc::HostStats reload_cont = host_reload.get_stats();
        double rc_canal_vol = 0.0, rc_canal_head = 0.0;
        double rc_dam_vol = 0.0, rc_dam_head = 0.0;
        double rc_barrel_vol = 0.0, rc_barrel_head = 0.0;
        CHECK_ZH(host_reload.query_entity_water(canal_id, rc_canal_vol, rc_canal_head) &&
                 host_reload.query_entity_water(dam_id, rc_dam_vol, rc_dam_head) &&
                 host_reload.query_entity_water(barrel_id, rc_barrel_vol, rc_barrel_head),
                "读档宿主续算后查询动态实体水量失败");

        const double max_cont_diff = std::max({
            std::abs(reload_cont.sim_time_s - cont_stats.sim_time_s),
            std::abs(reload_cont.total_volume_m3 - cont_stats.total_volume_m3),
            std::abs(reload_cont.containers_volume_m3 - cont_stats.containers_volume_m3),
            std::abs(reload_cont.inflight_volume_m3 - cont_stats.inflight_volume_m3),
            std::abs(reload_cont.total_export_m3 - cont_stats.total_export_m3),
            std::abs(rc_canal_vol - cont_canal_vol),
            std::abs(rc_dam_vol - cont_dam_vol),
            std::abs(rc_barrel_vol - cont_barrel_vol),
        });
        CHECK_ZH(max_cont_diff <= 1e-9,
                "2PC 读档后推进 3600s 必须与连续运行基准等价 (|diff| <= 1e-9)，实测 max_cont_diff=" +
                std::to_string(max_cont_diff));

        std::cout << "  PASS (load_max_diff=" << max_load_diff
                  << ", +3600s_max_diff=" << std::scientific << max_cont_diff << std::fixed << " m3)\n";
    }

    std::error_code ec;
    CHECK_ZH(!fs::exists(removed_path_probe, ec), "退出作用域后临时存档目录必须自动清理干净");
}

// ---------------------------------------------------------------------------
// Test 8: 纯容器 -> WaterMomentState 只读投影精度、悬崖末站出流与筑坝雍高联动
// ---------------------------------------------------------------------------
void test_8_export_water_moment_state(const cw::IslandPackageSpec &spec) {
    std::cout << "[Test 8] 纯容器 -> WaterMomentState 只读投影精度、悬崖出流与筑坝雍高联动\n";

    wc::ContainerWaterIslandHost host;
    std::string err;
    CHECK_ZH(host.load_island(spec, cw::IslandAdapterOptions{}, 0, err),
            "加载 6068-1 失败: " + err);
    if (!host.is_loaded()) return;

    CHECK_ZH(host.advance(60.0, err), "推进 60s 失败: " + err);

    const auto body_ptr = host.island_body_ptr();
    CHECK_ZH(body_ptr != nullptr, "加载后 island_body_ptr() 不能为空");
    if (!body_ptr) return;
    const auto &body = *body_ptr;

    const wc::HostStats stats_before = host.get_stats();
    skyisle::island::WaterMomentState wm;
    double cal_day = -1.0;
    const bool exported = host.export_water_moment_state(wm, cal_day);
    const wc::HostStats stats_after = host.get_stats();

    CHECK_ZH(exported, "export_water_moment_state 必须返回 true");
    if (!exported) return;
    CHECK_ZH(std::isfinite(cal_day) && cal_day > 0.0,
            "导出的连续历日 cal_day 必须为有限正值，实测=" + std::to_string(cal_day));
    CHECK_ZH(stats_before.sim_time_s == stats_after.sim_time_s &&
             stats_before.total_volume_m3 == stats_after.total_volume_m3 &&
             stats_before.dormant_containers == stats_after.dormant_containers,
            "export_water_moment_state 必须严格只读，不得改动时钟、总水量或休眠容器数");
    CHECK_ZH(std::isfinite(wm.topsoil_saturation) &&
             wm.topsoil_saturation >= 0.0 && wm.topsoil_saturation <= 1.0,
            "topsoil_saturation 必须落在 [0, 1] 合法范围内");

    // 1. 断言湖泊与河道各剖面数组维度严格匹配 IslandBody3D
    const size_t n_lakes = body.lakes.size();
    const size_t n_reaches = body.reaches.size();
    CHECK_ZH(wm.lake_stage_m.size() == n_lakes &&
             wm.lake_volume_m3.size() == n_lakes &&
             wm.lake_area_m2.size() == n_lakes &&
             wm.lake_outflow_m3s.size() == n_lakes,
            "导出的 lake_* 四个数组长度必须严格等于 body.lakes.size()");
    CHECK_ZH(wm.reach_flow_m3s.size() == n_reaches &&
             wm.reach_stage_m.size() == n_reaches &&
             wm.reach_max_depth_m.size() == n_reaches &&
             wm.reach_wet_width_m.size() == n_reaches &&
             wm.reach_velocity_ms.size() == n_reaches,
            "导出的 reach_* 五个二维数组外层长度必须严格等于 body.reaches.size()");

    bool all_stations_match = true;
    for (size_t r = 0; r < n_reaches; ++r) {
        const size_t ns = body.reaches[r].stations.size();
        if (wm.reach_flow_m3s[r].size() != ns ||
                wm.reach_stage_m[r].size() != ns ||
                wm.reach_max_depth_m[r].size() != ns ||
                wm.reach_wet_width_m[r].size() != ns ||
                wm.reach_velocity_ms[r].size() != ns) {
            all_stations_match = false;
            break;
        }
    }
    CHECK_ZH(all_stations_match, "每条河段的 reach_* 内层长度均必须严格等于对应 stations.size()");

    // 2. 逐湖断言 wm.lake_stage_m[l] 与纯容器实时水位 container_head_m 精确相等 (<= 1e-9)
    const wc::EntityRegistry reg = host.snapshot_registry();
    std::vector<wc::EntityId> lake_eids;
    for (const auto &tr : reg.transforms().dense()) {
        wc::EntityKind kind = wc::EntityKind::RiverSegment;
        if (reg.try_get_kind(tr.entity_id, kind) && kind == wc::EntityKind::LakeBasin) {
            lake_eids.push_back(tr.entity_id);
        }
    }
    CHECK_ZH(lake_eids.size() == n_lakes,
            "注册表中 LakeBasin 实体数应等于 body.lakes.size()");

    double max_lake_head_diff = 0.0;
    for (size_t l = 0; l < n_lakes; ++l) {
        const auto &lk = body.lakes[l];
        wc::EntityId matched_eid = wc::kInvalidEntityId;
        double best_dist = std::numeric_limits<double>::infinity();
        for (wc::EntityId eid : lake_eids) {
            const auto *tr = reg.find_transform(eid);
            if (!tr) continue;
            const double d = std::hypot(tr->x_m - lk.cx, tr->z_m - lk.cz);
            if (d < best_dist) {
                best_dist = d;
                matched_eid = eid;
            }
        }
        CHECK_ZH(matched_eid != wc::kInvalidEntityId && best_dist <= 1e-6,
                "第 " + std::to_string(l) + " 号湖泊必须匹配对应的 LakeBasin 实体");
        if (matched_eid == wc::kInvalidEntityId) continue;

        double container_vol_m3 = 0.0;
        double container_head_m = 0.0;
        CHECK_ZH(host.query_entity_water(matched_eid, container_vol_m3, container_head_m),
                "查询第 " + std::to_string(l) + " 号湖泊容器实时水位失败");
        const double diff = std::abs(wm.lake_stage_m[l] - container_head_m);
        max_lake_head_diff = std::max(max_lake_head_diff, diff);
        CHECK_ZH(diff <= 1e-9,
                "第 " + std::to_string(l) + " 号湖泊导出水位必须与纯容器 head_m 精确相等 (<= 1e-9)，实测 diff=" +
                std::to_string(diff));
    }

    // 3. 定位主河代表测站所在河段，断言 reach_stage_m / reach_max_depth_m / reach_flow_m3s 全有限且有正水深正流量
    int sample_reach_id = -1;
    int sample_station_id = -1;
    double best_st_dist = std::numeric_limits<double>::infinity();
    for (size_t r = 0; r < n_reaches; ++r) {
        const auto &rc = body.reaches[r];
        for (size_t i = 0; i < rc.stations.size(); ++i) {
            const double d = std::hypot(
                    rc.stations[i].x - stats_before.sample_station_x,
                    rc.stations[i].z - stats_before.sample_station_z);
            if (d < best_st_dist) {
                best_st_dist = d;
                sample_reach_id = static_cast<int>(r);
                sample_station_id = static_cast<int>(i);
            }
        }
    }
    CHECK_ZH(sample_reach_id >= 0 && sample_station_id >= 0 && best_st_dist <= 1e-3,
            "必须在 body.reaches 中精确定位到代表性测站 sample_station");

    if (sample_reach_id >= 0 && sample_station_id >= 0) {
        const size_t sr = static_cast<size_t>(sample_reach_id);
        const size_t ss = static_cast<size_t>(sample_station_id);
        bool all_finite = true;
        for (size_t i = 0; i < body.reaches[sr].stations.size(); ++i) {
            if (!std::isfinite(wm.reach_stage_m[sr][i]) ||
                    !std::isfinite(wm.reach_max_depth_m[sr][i]) ||
                    !std::isfinite(wm.reach_flow_m3s[sr][i]) ||
                    !std::isfinite(wm.reach_wet_width_m[sr][i]) ||
                    !std::isfinite(wm.reach_velocity_ms[sr][i])) {
                all_finite = false;
                break;
            }
        }
        CHECK_ZH(all_finite, "代表测站所在主河段全线剖面物理量必须全部为有限浮点数");
        CHECK_ZH(wm.reach_max_depth_m[sr][ss] > 0.0 && wm.reach_flow_m3s[sr][ss] > 0.0,
                "代表测站处必须具有正水深与正流量，实测 depth=" +
                std::to_string(wm.reach_max_depth_m[sr][ss]) + ", q=" +
                std::to_string(wm.reach_flow_m3s[sr][ss]));
    }

    // 4. 断言至少一条活跃外流悬崖河段末站 reach_flow_m3s.back() > 1e-4
    size_t active_exit_reaches = 0;
    for (size_t r = 0; r < n_reaches; ++r) {
        if (body.reaches[r].exits_island() &&
                !wm.reach_flow_m3s[r].empty() &&
                wm.reach_flow_m3s[r].back() > 1e-4) {
            ++active_exit_reaches;
        }
    }
    CHECK_ZH(active_exit_reaches >= 1u,
            "至少应有一条活跃外流悬崖河段末站 reach_flow_m3s.back() > 1e-4，实测条数=" +
            std::to_string(active_exit_reaches));

    // 5. 在 sample_station 筑 1.5m 土坝后再导出 wm_dam，验证 dam_controls 非空、上游水位真实雍高及轻量叠加网格接口
    wc::EntityId dam_id = wc::kInvalidEntityId;
    const bool placed = host.execute_place_earth_dam(
            stats_before.sample_station_x, stats_before.sample_station_z, 1.5, dam_id, err);
    CHECK_ZH(placed && dam_id != wc::kInvalidEntityId,
            "Test 8 在 sample_station 筑 1.5m 土坝失败: " + err);
    if (!placed) return;

    skyisle::island::WaterMomentState wm_dam;
    double cal_day_dam = -1.0;
    CHECK_ZH(host.export_water_moment_state(wm_dam, cal_day_dam),
            "筑坝后再次调用 export_water_moment_state 必须成功");
    CHECK_ZH(!wm_dam.dam_controls.empty(),
            "筑造 1.5m 土坝后导出的 wm_dam.dam_controls 不能为空");

    double max_upstream_stage_rise_m = 0.0;
    if (!wm_dam.dam_controls.empty()) {
        const auto &dc = wm_dam.dam_controls.front();
        CHECK_ZH(dc.reach_id >= 0 && static_cast<size_t>(dc.reach_id) < n_reaches,
                "dam_controls.reach_id 必须在合法河段范围内");
        if (dc.reach_id >= 0 && static_cast<size_t>(dc.reach_id) < n_reaches) {
            const size_t dr = static_cast<size_t>(dc.reach_id);
            const int max_si = std::min(dc.station_id, static_cast<int>(wm_dam.reach_stage_m[dr].size()) - 1);
            const int min_si = std::max(0, max_si - 8);
            for (int si = min_si; si <= max_si; ++si) {
                const double rise = wm_dam.reach_stage_m[dr][static_cast<size_t>(si)] -
                        wm.reach_stage_m[dr][static_cast<size_t>(si)];
                max_upstream_stage_rise_m = std::max(max_upstream_stage_rise_m, rise);
            }
            const int up_probe = std::max(0, max_si - 1);
            const double probe_rise = wm_dam.reach_stage_m[dr][static_cast<size_t>(up_probe)] -
                    wm.reach_stage_m[dr][static_cast<size_t>(up_probe)];
            CHECK_ZH(max_upstream_stage_rise_m > 0.25 && probe_rise > 0.05,
                    "筑坝后被拦河段坝前及上游断面 reach_stage_m 必须较筑坝前真实雍高，实测 max_rise=" +
                    std::to_string(max_upstream_stage_rise_m) + ", upstream_probe_rise=" +
                    std::to_string(probe_rise));
        }
    }

    wc::WaterSurfaceMeshData canal_only;
    wc::StructureOverlayMeshData struct_only;
    host.build_canal_and_structure_meshes(canal_only, struct_only);
    CHECK_ZH(canal_only.empty() && !struct_only.empty() &&
             all_vec_finite(struct_only.positions) &&
             all_indices_valid(struct_only.indices, struct_only.positions.size()),
            "build_canal_and_structure_meshes 应跳过瀑布建网并生成合法的土坝结构网格");

    std::cout << "  PASS (cal_day=" << cal_day
              << ", max_lake_head_diff=" << std::scientific << max_lake_head_diff << std::fixed
              << ", active_exit_reaches=" << active_exit_reaches
              << ", dam_controls=" << wm_dam.dam_controls.size()
              << ", upstream_rise=" << max_upstream_stage_rise_m << " m)\n";
}

} // namespace

int main() {
    std::cout << std::unitbuf << std::fixed << std::setprecision(4);
    std::cout << "=====================================================================\n";
    std::cout << "  Zhouzhu WorldCompose & ContainerWaterIslandHost Full-Chain Tests\n";
    std::cout << "=====================================================================\n";

    std::string pkg_dir;
    std::string locate_err;
    if (!locate_island_6068_package_dir(pkg_dir, locate_err)) {
        std::cerr << "[FAIL] 定位 6068-1 实岛数据包失败: " << locate_err << "\n";
        return 1;
    }
    std::cout << "使用 6068-1 实岛数据包目录: " << pkg_dir << "\n\n";

    cw::IslandPackageSpec spec;
    spec.dir_path = pkg_dir;

    test_1_dod_recipes_registry_and_water_view(spec);
    test_2_live_observer_readonly_http_and_zero_interference(spec);
    test_3_readonly_3d_mesh_generation(spec);
    test_4_dig_canal_preview_execute_inflow_and_mesh(spec);
    test_5_place_earth_dam_impoundment(spec);
    test_6_water_barrel_rain_catch_and_tip_conservation(spec);
    test_7_world_data_2pc_persistence_and_continuation(spec);
    test_8_export_water_moment_state(spec);

    if (g_failures > 0) {
        std::cerr << "\n世界组合全链路测试失败: 共 " << g_failures << " 项断言未通过。\n";
        return 1;
    }
    std::cout << "\nALL WORLD_COMPOSE TESTS PASSED (8/8)!\n";
    return 0;
}
