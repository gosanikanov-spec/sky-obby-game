// platform.h: the few things that differ between macOS and Windows (sockets, sleeping,
// folders, network adapters). Include this before raylib.h.

#pragma once

#ifdef _WIN32
    #ifndef _WIN32_WINNT
        #define _WIN32_WINNT 0x0A00
    #endif
    #define WIN32_LEAN_AND_MEAN
    #define NOGDI      // keep Windows' Rectangle, DrawText... from clashing with raylib's
    #define NOUSER
    #define NOMINMAX
    #include <winsock2.h>
    #include <ws2tcpip.h>
    #include <windows.h>
    #include <direct.h>
    #undef near
    #undef far
    #include <cstdint>
    #include <cstdlib>
    #include <string>
    #include <vector>

    #define EXE_NAME "SkyObby.exe"
    typedef int socklen_t;

    inline bool NetInit() {
        static bool ok = [] { WSADATA w; return WSAStartup(MAKEWORD(2, 2), &w) == 0; }();
        return ok;
    }
    inline int OpenRawSocket(int type) { NetInit(); SOCKET s = socket(AF_INET, type, 0); return s == INVALID_SOCKET ? -1 : (int)s; }
    inline void CloseSocket(int s) { closesocket((SOCKET)s); }
    inline void SetNonBlocking(int s, bool on = true) { u_long m = on ? 1 : 0; ioctlsocket((SOCKET)s, FIONBIO, &m); }
    inline bool WouldBlock() { int e = WSAGetLastError(); return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS; }
    inline void SetSockTimeout(int s, int ms) {
        DWORD t = (DWORD)ms;
        setsockopt((SOCKET)s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&t, sizeof t);
        setsockopt((SOCKET)s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&t, sizeof t);
    }
    inline int PollOne(int s, short events, int ms) { WSAPOLLFD p = {(SOCKET)s, events, 0}; return WSAPoll(&p, 1, ms); }
    inline void SleepMs(int ms) { Sleep((DWORD)ms); }
    inline void MakeDir(const std::string& d) { _mkdir(d.c_str()); }
    inline unsigned long ProcessId() { return GetCurrentProcessId(); }
    inline std::string SettingsDir() {
        const char* app = getenv("APPDATA");
        return std::string(app ? app : ".") + "\\SkyObby";
    }

    // Implemented in platform_win.cpp (Windows' adapter API can't share a file with raylib).
    #include "adapter.h"
#else
    #include <arpa/inet.h>
    #include <netdb.h>
    #include <netinet/in.h>
    #include <poll.h>
    #include <sys/socket.h>
    #include <sys/stat.h>
    #include <fcntl.h>
    #include <unistd.h>
    #include <ifaddrs.h>
    #include <net/if.h>
    #include <cerrno>
    #include <cstdint>
    #include <cstdio>
    #include <cstdlib>
    #include <cstring>
    #include <string>
    #include <vector>

    #define EXE_NAME "./obby"

    inline bool NetInit() { return true; }
    inline int OpenRawSocket(int type) {
        int s = socket(AF_INET, type, 0);
#ifdef SO_NOSIGPIPE
        if (s >= 0) { int one = 1; setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one); }
#endif
        return s;
    }
    inline void CloseSocket(int s) { close(s); }
    inline void SetNonBlocking(int s, bool on = true) {
        int fl = fcntl(s, F_GETFL, 0);
        fcntl(s, F_SETFL, on ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK));
    }
    inline bool WouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS; }
    inline void SetSockTimeout(int s, int ms) {
        timeval tv = {ms / 1000, (ms % 1000) * 1000};
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    }
    inline int PollOne(int s, short events, int ms) { pollfd p = {s, events, 0}; return poll(&p, 1, ms); }
    inline void SleepMs(int ms) { usleep(ms * 1000); }
    inline void MakeDir(const std::string& d) { mkdir(d.c_str(), 0755); }
    inline unsigned long ProcessId() { return (unsigned long)getpid(); }
    inline std::string SettingsDir() {
        const char* home = getenv("HOME");
        std::string h = home ? home : ".";
    #ifdef __APPLE__
        return h + "/Library/Application Support/SkyObby";
    #else
        const char* xdg = getenv("XDG_CONFIG_HOME");
        std::string base = xdg && *xdg ? xdg : h + "/.config";
        mkdir(base.c_str(), 0755);
        return base + "/SkyObby";
    #endif
    }

    #include "adapter.h"
    inline std::vector<Adapter> Adapters(std::string* gateway) {
        std::vector<Adapter> out;
        ifaddrs* list = nullptr;
        if (getifaddrs(&list) == 0) {
            for (ifaddrs* i = list; i; i = i->ifa_next) {
                if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP)) continue;
                uint32_t a = ((sockaddr_in*)i->ifa_addr)->sin_addr.s_addr, b = 0;
                if ((i->ifa_flags & IFF_BROADCAST) && i->ifa_broadaddr) b = ((sockaddr_in*)i->ifa_broadaddr)->sin_addr.s_addr;
                out.push_back({a, b, (i->ifa_flags & IFF_LOOPBACK) != 0});
            }
            freeifaddrs(list);
        }
        if (gateway) {
    #ifndef __APPLE__
            FILE* r = fopen("/proc/net/route", "r");   // Linux: the default route has destination 0
            if (r) {
                char ifn[64];
                unsigned dest, gw, flags;
                char line[512];
                fgets(line, sizeof line, r);
                while (fgets(line, sizeof line, r))
                    if (sscanf(line, "%63s %x %x %x", ifn, &dest, &gw, &flags) == 4 && dest == 0 && gw) {
                        char s[INET_ADDRSTRLEN];
                        inet_ntop(AF_INET, &gw, s, sizeof s);
                        *gateway = s;
                        break;
                    }
                fclose(r);
            }
    #else
            FILE* p = popen("/sbin/route -n get default 2>/dev/null", "r");
            if (p) {
                char line[256];
                while (fgets(line, sizeof line, p)) {
                    const char* g = strstr(line, "gateway:");
                    char ip[64] = {};
                    if (g && sscanf(g + 8, "%63s", ip) == 1) *gateway = ip;
                }
                pclose(p);
            }
    #endif
        }
        return out;
    }
#endif
