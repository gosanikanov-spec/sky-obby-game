// portmap.h: asks your home router to let internet players reach the game server.
//
// Tries UPnP first (most home routers), then NAT-PMP (Apple and some other routers).
// The opening is removed again when hosting stops. Nothing here contacts anything
// outside your own network: your public address comes from the router itself.

#pragma once
#include "platform.h"
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace portmap {

struct Url { std::string host; int port = 80; std::string path = "/"; };

inline bool ParseUrl(const std::string& u, Url& out) {
    if (u.compare(0, 7, "http://") != 0) return false;
    size_t slash = u.find('/', 7);
    std::string hp = u.substr(7, slash == std::string::npos ? std::string::npos : slash - 7);
    out.path = slash == std::string::npos ? "/" : u.substr(slash);
    size_t colon = hp.find(':');
    out.host = colon == std::string::npos ? hp : hp.substr(0, colon);
    out.port = colon == std::string::npos ? 80 : atoi(hp.c_str() + colon + 1);
    return !out.host.empty() && out.port > 0;
}

inline std::string Lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }

// Text between <tag> and </tag>, ignoring any namespace prefix such as <u:tag>.
inline std::string Tag(const std::string& xml, const std::string& tag, size_t from = 0, size_t* after = nullptr) {
    std::string lx = Lower(xml), lt = Lower(tag) + ">";
    size_t p = from;
    while ((p = lx.find(lt, p)) != std::string::npos) {
        if (p > 0 && (lx[p - 1] == '<' || lx[p - 1] == ':')) {
            size_t open = lx.rfind('<', p);
            if (open != std::string::npos && lx[open + 1] != '/') {
                size_t start = p + lt.size();
                size_t end = lx.find('<', start);
                if (end == std::string::npos) return "";
                if (after) *after = end;
                return xml.substr(start, end - start);
            }
        }
        p += lt.size();
    }
    return "";
}

inline bool ConnectTimeout(int fd, const sockaddr_in& a, int ms) {
    SetNonBlocking(fd, true);
    int r = connect(fd, (const sockaddr*)&a, sizeof a);
    if (r < 0 && !WouldBlock()) return false;
    if (r < 0) {
        if (PollOne(fd, POLLOUT, ms) <= 0) return false;
        int err = 0;
        socklen_t len = sizeof err;
        getsockopt(fd, SOL_SOCKET, SO_ERROR, (char*)&err, &len);
        if (err) return false;
    }
    SetNonBlocking(fd, false);
    return true;
}

inline bool Resolve(const std::string& host, int port, sockaddr_in& out) {
    addrinfo hints = {}, *res = nullptr;
    hints.ai_family = AF_INET;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) return false;
    out = *(sockaddr_in*)res->ai_addr;
    out.sin_port = htons((uint16_t)port);
    freeaddrinfo(res);
    return true;
}

// A small HTTP request to the router. Returns the whole response (headers and body).
inline bool Http(const Url& u, const std::string& method, const std::string& headers, const std::string& body,
                 std::string& response, std::string* localIp = nullptr, int timeoutMs = 2500) {
    sockaddr_in a;
    if (!Resolve(u.host, u.port, a)) return false;
    int fd = OpenRawSocket(SOCK_STREAM);
    if (fd < 0) return false;
    SetSockTimeout(fd, timeoutMs);
    if (!ConnectTimeout(fd, a, timeoutMs)) { CloseSocket(fd); return false; }
    if (localIp) {
        sockaddr_in me;
        socklen_t len = sizeof me;
        getsockname(fd, (sockaddr*)&me, &len);
        char buf[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &me.sin_addr, buf, sizeof buf);
        *localIp = buf;
    }
    std::string req = method + " " + u.path + " HTTP/1.1\r\nHost: " + u.host + ":" + std::to_string(u.port) +
                      "\r\nConnection: close\r\nUser-Agent: SkyObby/1.0 UPnP/1.1\r\n" + headers +
                      "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    if (send(fd, req.data(), (int)req.size(), 0) != (int)req.size()) { CloseSocket(fd); return false; }
    response.clear();
    char buf[4096];
    int n;
    while ((n = (int)recv(fd, buf, sizeof buf, 0)) > 0 && response.size() < 512 * 1024) response.append(buf, n);
    CloseSocket(fd);
    return !response.empty();
}

inline int HttpStatus(const std::string& r) { return r.size() > 12 ? atoi(r.c_str() + 9) : 0; }

inline bool IsPrivate(const std::string& ip) {
    in_addr a;
    if (inet_pton(AF_INET, ip.c_str(), &a) != 1) return true;
    uint32_t v = ntohl(a.s_addr);
    return (v >> 24) == 10 || (v >> 20) == 0xAC1 || (v >> 16) == 0xC0A8 || (v >> 22) == (0x64400000u >> 22) ||
           (v >> 24) == 127 || v == 0;
}

// ---------------- UPnP ----------------

struct Upnp {
    Url control;
    std::string service, localIp;
};

inline std::vector<std::string> DiscoverLocations(int waitMs) {
    std::vector<std::string> out;
    int fd = OpenRawSocket(SOCK_DGRAM);
    if (fd < 0) return out;
    sockaddr_in m = {};
    m.sin_family = AF_INET;
    m.sin_port = htons(1900);
    inet_pton(AF_INET, "239.255.255.250", &m.sin_addr);
    const char* targets[] = {"urn:schemas-upnp-org:device:InternetGatewayDevice:1",
                             "urn:schemas-upnp-org:device:InternetGatewayDevice:2",
                             "urn:schemas-upnp-org:service:WANIPConnection:1"};
    for (int rep = 0; rep < 2; rep++)
        for (auto t : targets) {
            std::string msg = std::string("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nST: ") + t +
                              "\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\n\r\n";
            sendto(fd, msg.data(), (int)msg.size(), 0, (sockaddr*)&m, sizeof m);
        }
    auto start = std::chrono::steady_clock::now();
    while (true) {
        int left = waitMs - (int)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        if (left <= 0) break;
        if (PollOne(fd, POLLIN, left) <= 0) break;
        char buf[2048];
        int n = (int)recv(fd, buf, sizeof buf - 1, 0);
        if (n <= 0) continue;
        buf[n] = 0;
        std::string r(buf), lr = Lower(r);
        size_t p2 = lr.find("\nlocation:");
        if (p2 == std::string::npos) continue;
        size_t s = p2 + 10, e = r.find('\r', s);
        std::string loc = r.substr(s, e == std::string::npos ? std::string::npos : e - s);
        while (!loc.empty() && loc[0] == ' ') loc.erase(0, 1);
        bool dup = false;
        for (auto& o : out) dup |= o == loc;
        if (!dup && !loc.empty()) out.push_back(loc);
    }
    CloseSocket(fd);
    return out;
}

inline bool Soap(const Upnp& u, const std::string& action, const std::string& args, std::string& resp) {
    std::string body = "<?xml version=\"1.0\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                       "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:" + action +
                       " xmlns:u=\"" + u.service + "\">" + args + "</u:" + action + "></s:Body></s:Envelope>\r\n";
    std::string headers = "Content-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: \"" + u.service + "#" + action + "\"\r\n";
    return Http(u.control, "POST", headers, body, resp) && HttpStatus(resp) == 200;
}

inline bool FindGateway(Upnp& out) {
    for (auto& loc : DiscoverLocations(2500)) {
        Url base;
        if (!ParseUrl(loc, base)) continue;
        std::string resp;
        if (!Http(base, "GET", "", "", resp, &out.localIp) || HttpStatus(resp) != 200) continue;
        std::string urlBase = Tag(resp, "URLBase");
        size_t pos = 0;
        while ((pos = Lower(resp).find("<service>", pos)) != std::string::npos) {
            size_t end = Lower(resp).find("</service>", pos);
            if (end == std::string::npos) break;
            std::string svc = resp.substr(pos, end - pos);
            pos = end;
            std::string type = Tag(svc, "serviceType"), ctrl = Tag(svc, "controlURL");
            if (type.find("WANIPConnection") == std::string::npos && type.find("WANPPPConnection") == std::string::npos) continue;
            if (ctrl.empty()) continue;
            Url c = base;
            if (ctrl.compare(0, 7, "http://") == 0) ParseUrl(ctrl, c);
            else {
                if (!urlBase.empty()) ParseUrl(urlBase, c);
                c.path = ctrl[0] == '/' ? ctrl : "/" + ctrl;
            }
            out.control = c;
            out.service = type;
            return true;
        }
    }
    return false;
}

inline std::string MapArgs(int port, const std::string& ip, int lease) {
    std::string p = std::to_string(port);
    return "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + p + "</NewExternalPort><NewProtocol>UDP</NewProtocol>"
           "<NewInternalPort>" + p + "</NewInternalPort><NewInternalClient>" + ip + "</NewInternalClient>"
           "<NewEnabled>1</NewEnabled><NewPortMappingDescription>Sky Obby</NewPortMappingDescription>"
           "<NewLeaseDuration>" + std::to_string(lease) + "</NewLeaseDuration>";
}

// ---------------- NAT-PMP ----------------

inline std::string DefaultGateway() {
    std::string gw;
    Adapters(&gw);
    return gw;
}

inline bool NatPmpRequest(const std::string& gw, const uint8_t* req, size_t reqLen, uint8_t* resp, size_t respLen) {
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(5351);
    if (inet_pton(AF_INET, gw.c_str(), &a.sin_addr) != 1) return false;
    int fd = OpenRawSocket(SOCK_DGRAM);
    if (fd < 0) return false;
    bool ok = false;
    int wait = 250;
    for (int tries = 0; tries < 4 && !ok; tries++, wait *= 2) {
        sendto(fd, (const char*)req, (int)reqLen, 0, (sockaddr*)&a, sizeof a);
        if (PollOne(fd, POLLIN, wait) > 0 && recv(fd, (char*)resp, (int)respLen, 0) >= (int)respLen) ok = true;
    }
    CloseSocket(fd);
    return ok;
}

inline bool NatPmpMap(const std::string& gw, int port, uint32_t lifetime, std::string* publicIp) {
    if (publicIp) {
        uint8_t req[2] = {0, 0}, resp[12];
        if (!NatPmpRequest(gw, req, 2, resp, 12) || resp[1] != 128 || resp[2] || resp[3]) return false;
        char buf[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, resp + 8, buf, sizeof buf);
        *publicIp = buf;
    }
    uint8_t req[12] = {0, 1, 0, 0}, resp[16];
    uint16_t p = htons((uint16_t)port);
    uint32_t life = htonl(lifetime);
    memcpy(req + 4, &p, 2);
    memcpy(req + 6, &p, 2);
    memcpy(req + 8, &life, 4);
    return NatPmpRequest(gw, req, 12, resp, 16) && resp[1] == 129 && !resp[2] && !resp[3];
}

// ---------------- the background worker ----------------

class Mapper {
public:
    enum State { IDLE, WORKING, OPEN, FAILED };

    ~Mapper() { Stop(); }

    void Start(int port) {
        Stop();
        port_ = port;
        stop_ = false;
        Set(WORKING, "", "Asking your router to let internet players in...");
        thread_ = std::thread([this] { Run(); });
    }

    void Stop() {
        if (!thread_.joinable()) return;
        stop_ = true;
        thread_.join();
        Set(IDLE, "", "");
    }

    State GetState() { std::lock_guard<std::mutex> l(mu_); return state_; }
    std::string PublicIp() { std::lock_guard<std::mutex> l(mu_); return ip_; }
    std::string Message() { std::lock_guard<std::mutex> l(mu_); return msg_; }

private:
    void Set(State s, const std::string& ip, const std::string& m) {
        std::lock_guard<std::mutex> l(mu_);
        state_ = s; ip_ = ip; msg_ = m;
    }

    bool Sleep(int seconds) {
        for (int i = 0; i < seconds * 5 && !stop_; i++) SleepMs(200);
        return !stop_;
    }

    void Run() {
        Upnp u;
        std::string ip, resp;
        int method = 0, lease = 3600;   // method 1 = UPnP, 2 = NAT-PMP
        std::string gw;

        if (FindGateway(u)) {
            if (Soap(u, "GetExternalIPAddress", "", resp)) ip = Tag(resp, "NewExternalIPAddress");
            if (Soap(u, "AddPortMapping", MapArgs(port_, u.localIp, lease), resp)) method = 1;
            else if (Soap(u, "AddPortMapping", MapArgs(port_, u.localIp, 0), resp)) { method = 1; lease = 0; }
        }
        if (!method && !stop_) {
            gw = DefaultGateway();
            if (!gw.empty() && NatPmpMap(gw, port_, 7200, &ip)) method = 2;
        }
        if (stop_) { Cleanup(method, u, gw); return; }
        if (!method) {
            Set(FAILED, "", "Your router didn't open the port. Turn on UPnP in its settings, or forward UDP port " +
                                std::to_string(port_) + " to this Mac.");
            return;
        }
        if (ip.empty() || IsPrivate(ip))
            Set(OPEN, ip, "The port is open, but your internet provider shares one address between homes, "
                          "so players outside may still not reach you.");
        else
            Set(OPEN, ip, "Open to the internet.");

        // keep the opening alive until hosting stops
        while (true) {
            int wait = method == 1 ? (lease ? lease / 2 : 3600) : 3600;
            if (!Sleep(wait)) break;
            if (method == 1 && lease) Soap(u, "AddPortMapping", MapArgs(port_, u.localIp, lease), resp);
            if (method == 2) NatPmpMap(gw, port_, 7200, nullptr);
        }
        Cleanup(method, u, gw);
    }

    void Cleanup(int method, const Upnp& u, const std::string& gw) {
        std::string resp, p = std::to_string(port_);
        if (method == 1)
            Soap(u, "DeletePortMapping", "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + p +
                                             "</NewExternalPort><NewProtocol>UDP</NewProtocol>", resp);
        if (method == 2) NatPmpMap(gw, port_, 0, nullptr);
    }

    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::mutex mu_;
    State state_ = IDLE;
    std::string ip_, msg_;
    int port_ = 0;
};

}  // namespace portmap
