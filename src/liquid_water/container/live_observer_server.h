#pragma once

// 纯容器液态水开发/调试专用本机只读 HTTP 观察服务（header-only，零第三方依赖）。
// 安全红线：
//   1. 仅绑定 127.0.0.1（本机回环），严禁对外网暴露；
//   2. 仅允许 GET 请求（非 GET 返回 405），并校验 Host 为 127.0.0.1:<port>（否则 403）；
//   3. 无人连接时 0 开销：仅在收到请求时调用宿主提供的只读回调，绝不修改模拟态或唤醒休眠岛。

#include <atomic>
#include <cstdint>
#include <functional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace zhouzhu::liquid_water::container {

struct LiveHttpResponse {
    int status = 200;
    std::string body;
};

struct LiveObserverCallbacks {
    std::function<std::string()> status_json;
    std::function<LiveHttpResponse(const std::string &scope)> scene_json;
    std::function<LiveHttpResponse(const std::string &scope)> snapshot_json;
};

inline std::string encode_base64(std::string_view input) {
    static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((input.size() + 2) / 3) * 4);
    uint32_t val = 0;
    int valb = -6;
    for (unsigned char c : input) {
        val = (val << 8) + c;
        valb += 8;
        while (valb >= 0) {
            out.push_back(kTable[(val >> valb) & 0x3fu]);
            valb -= 6;
        }
    }
    if (valb > -6) out.push_back(kTable[((val << 8) >> (valb + 8)) & 0x3fu]);
    while (out.size() % 4) out.push_back('=');
    return out;
}

class LiveObserverServer {
public:
    LiveObserverServer() = default;
    ~LiveObserverServer() { stop(); }
    LiveObserverServer(const LiveObserverServer &) = delete;
    LiveObserverServer &operator=(const LiveObserverServer &) = delete;

    bool start(uint16_t port, LiveObserverCallbacks callbacks, std::string &r_error) {
        stop();
#ifdef _WIN32
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            r_error = "初始化 Winsock2 失败";
            return false;
        }
        wsa_started_ = true;
#endif
        sock_t s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == kInvalidSocket) {
            r_error = "创建本机只读观测 socket 失败";
            cleanup_wsa();
            return false;
        }
#ifdef _WIN32
        BOOL excl = TRUE;
        ::setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&excl), sizeof(excl));
#else
        int reuse = 1;
        ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
#endif
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(s, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0) {
            r_error = "绑定 127.0.0.1:" + std::to_string(port) + " 失败（端口可能已被占用）";
            close_sock(s);
            cleanup_wsa();
            return false;
        }
        if (::listen(s, 8) != 0) {
            r_error = "监听本机只读观测端口失败";
            close_sock(s);
            cleanup_wsa();
            return false;
        }
        listen_sock_ = s;
        port_ = port;
        callbacks_ = std::move(callbacks);
        running_.store(true);
        worker_ = std::thread([this]() { accept_loop(); });
        return true;
    }

    void stop() noexcept {
        running_.store(false);
        if (listen_sock_ != kInvalidSocket) {
            close_sock(listen_sock_);
            listen_sock_ = kInvalidSocket;
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        cleanup_wsa();
    }

    uint16_t port() const noexcept { return port_; }
    bool is_running() const noexcept { return running_.load(); }

private:
#ifdef _WIN32
    using sock_t = SOCKET;
    static constexpr sock_t kInvalidSocket = INVALID_SOCKET;
    static void close_sock(sock_t s) noexcept { ::closesocket(s); }
    bool wsa_started_ = false;
    void cleanup_wsa() noexcept {
        if (wsa_started_) {
            WSACleanup();
            wsa_started_ = false;
        }
    }
#else
    using sock_t = int;
    static constexpr sock_t kInvalidSocket = -1;
    static void close_sock(sock_t s) noexcept { ::close(s); }
    void cleanup_wsa() noexcept {}
#endif

    static std::string to_lower(std::string s) {
        for (char &c : s) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        return s;
    }

    static std::string trim(std::string s) {
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
        size_t p = 0;
        while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) ++p;
        return s.substr(p);
    }

    static std::string url_decode(std::string_view sv) {
        std::string out;
        out.reserve(sv.size());
        auto hex = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        for (size_t i = 0; i < sv.size(); ++i) {
            if (sv[i] == '%' && i + 2 < sv.size()) {
                const int hi = hex(sv[i + 1]);
                const int lo = hex(sv[i + 2]);
                if (hi >= 0 && lo >= 0) {
                    out.push_back(static_cast<char>((hi << 4) | lo));
                    i += 2;
                    continue;
                }
            }
            out.push_back(sv[i] == '+' ? ' ' : sv[i]);
        }
        return out;
    }

    static std::string extract_query_param(std::string_view query, std::string_view key) {
        size_t pos = 0;
        while (pos < query.size()) {
            const size_t amp = query.find('&', pos);
            const std::string_view part = (amp == std::string_view::npos) ? query.substr(pos) : query.substr(pos, amp - pos);
            const size_t eq = part.find('=');
            if (eq != std::string_view::npos && part.substr(0, eq) == key) {
                return url_decode(part.substr(eq + 1));
            }
            if (amp == std::string_view::npos) break;
            pos = amp + 1;
        }
        return {};
    }

    static const char *status_text(int code) {
        switch (code) {
            case 200: return "OK";
            case 400: return "Bad Request";
            case 403: return "Forbidden";
            case 404: return "Not Found";
            case 405: return "Method Not Allowed";
            default: return "Internal Server Error";
        }
    }

    static void send_json(sock_t client, int code, const std::string &body) {
        std::ostringstream hdr;
        hdr << "HTTP/1.1 " << code << ' ' << status_text(code) << "\r\n"
            << "Content-Type: application/json; charset=utf-8\r\n"
            << "Content-Length: " << body.size() << "\r\n"
            << "Cache-Control: no-store\r\n"
            << "X-Content-Type-Options: nosniff\r\n"
            << "Connection: close\r\n\r\n";
        const std::string head = hdr.str();
        ::send(client, head.data(), static_cast<int>(head.size()), 0);
        size_t sent = 0;
        while (sent < body.size()) {
            const int n = ::send(client, body.data() + sent, static_cast<int>(body.size() - sent), 0);
            if (n <= 0) break;
            sent += static_cast<size_t>(n);
        }
    }

    void handle_client(sock_t client) {
#ifdef _WIN32
        DWORD rto = 2000;
        ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&rto), sizeof(rto));
#endif
        std::string req;
        req.reserve(1024);
        char buf[1024];
        while (req.find("\r\n\r\n") == std::string::npos && req.size() < 8192) {
            const int n = ::recv(client, buf, sizeof(buf), 0);
            if (n <= 0) {
                close_sock(client);
                return;
            }
            req.append(buf, static_cast<size_t>(n));
        }
        const size_t eol = req.find("\r\n");
        if (eol == std::string::npos) {
            send_json(client, 400, "{\"error\":\"请求头格式非法\"}");
            close_sock(client);
            return;
        }
        std::istringstream rl(req.substr(0, eol));
        std::string method, target, ver;
        rl >> method >> target >> ver;

        // 严格校验 Host 为 127.0.0.1:<port>
        const std::string expected_host = "127.0.0.1:" + std::to_string(port_);
        std::string host_val;
        size_t pos = eol + 2;
        while (pos < req.size()) {
            const size_t next = req.find("\r\n", pos);
            if (next == std::string::npos || next == pos) break;
            const std::string line = req.substr(pos, next - pos);
            const size_t colon = line.find(':');
            if (colon != std::string::npos && to_lower(trim(line.substr(0, colon))) == "host") {
                host_val = trim(line.substr(colon + 1));
                break;
            }
            pos = next + 2;
        }
        if (host_val != expected_host) {
            send_json(client, 403, "{\"error\":\"仅允许本机 127.0.0.1 同源只读访问\"}");
            close_sock(client);
            return;
        }
        if (method != "GET") {
            send_json(client, 405, "{\"error\":\"实时观察口严格只读，仅允许 GET 请求\"}");
            close_sock(client);
            return;
        }

        std::string path = target;
        std::string query;
        const size_t qm = target.find('?');
        if (qm != std::string::npos) {
            path = target.substr(0, qm);
            query = target.substr(qm + 1);
        }
        const std::string scope = extract_query_param(query, "scope");

        if (path == "/api/live/status") {
            const std::string body = callbacks_.status_json
                    ? callbacks_.status_json()
                    : "{\"service\":\"zhouzhu.liquid_water.live.v1\",\"readonly\":true}";
            send_json(client, 200, body);
        } else if (path == "/api/live/scene") {
            if (!callbacks_.scene_json) {
                send_json(client, 404, "{\"error\":\"未挂载场景只读回调\"}");
            } else {
                const auto resp = callbacks_.scene_json(scope);
                send_json(client, resp.status, resp.body);
            }
        } else if (path == "/api/live/snapshot") {
            if (!callbacks_.snapshot_json) {
                send_json(client, 404, "{\"error\":\"未挂载快照只读回调\"}");
            } else {
                const auto resp = callbacks_.snapshot_json(scope);
                send_json(client, resp.status, resp.body);
            }
        } else {
            send_json(client, 404, "{\"error\":\"未知实时观察路径\"}");
        }
        close_sock(client);
    }

    void accept_loop() {
        while (running_.load()) {
            sock_t ls = listen_sock_;
            if (ls == kInvalidSocket) break;
            sock_t client = ::accept(ls, nullptr, nullptr);
            if (client == kInvalidSocket) {
                if (!running_.load()) break;
                continue;
            }
            handle_client(client);
        }
    }

    sock_t listen_sock_ = kInvalidSocket;
    uint16_t port_ = 0;
    std::atomic<bool> running_{false};
    LiveObserverCallbacks callbacks_;
    std::thread worker_;
};

} // namespace zhouzhu::liquid_water::container
