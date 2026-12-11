// net.h: a small UDP multiplayer layer for Sky Obby.
//
// The server keeps a list of players and, 20 times a second, sends everyone the state
// of everyone else. Each game simulates its own player and sends its state 30 times a
// second. The server's clock drives the moving obstacles, so every player sees the
// same spinner, pendulum and platform positions.
//
// Creative builds: the server keeps an ordered log of every block change. A player's own
// changes are sent until the server confirms them; everyone reports how much of the log
// they have and is sent what they are missing, so late joiners get the whole build too.
//
// Admin: a player connecting from the same Mac as the server is the admin. Only the
// admin's commands (kick, ban, bring, rename, announce, lock...) are carried out.

#pragma once
#include "platform.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace net {

static const int DEFAULT_PORT = 7777;
static const int MAX_PLAYERS = 12;
static const uint32_t VERSION = 6;

enum : uint8_t { HELLO = 1, WELCOME, STATE, SNAPSHOT, TRIGGER, BYE, FULL, INFO, INFO_REPLY, ADMIN, KICKED, FORCE, ANNOUNCE, LOCKED,
                 BLOCK, BLOCK_ACK, VOX_HAVE, VOX_EDITS, HOOP };
enum : uint8_t { CMD_KICK = 1, CMD_BAN, CMD_BRING, CMD_CHECKPOINT, CMD_RENAME, CMD_ANNOUNCE, CMD_LOCK, CMD_UNBAN_ALL, CMD_RESET_ALL };
enum : uint8_t { FORCE_TELEPORT = 1, FORCE_CHECKPOINT, FORCE_RESET };
static const uint8_t EVERYONE = 255;

#pragma pack(push, 1)
struct PlayerState {
    float x, y, z;
    float facing, walk, amt, vy;
    float tumbleAngle, tax, taz;
    uint8_t flags;        // 1 grounded, 2 tumbling, 4 dead, 8 finished
    uint8_t checkpoint;
    uint16_t deaths;
    float time;
    uint8_t level;        // which mode the player is in, plus one (0 the lobby)
};
struct HelloMsg { uint8_t type; uint32_t version; char name[16]; };
struct WelcomeMsg { uint8_t type; uint8_t id; uint8_t isAdmin; double serverTime; char serverName[32]; char discordApp[24]; };
struct StateMsg { uint8_t type; PlayerState s; };
struct SnapHeader { uint8_t type; double serverTime; uint8_t count; uint8_t locked; char serverName[32]; };
struct SnapEntry { uint8_t id; char name[16]; PlayerState s; };
struct TriggerMsg { uint8_t type; uint16_t platform; };
struct InfoReply { uint8_t type; uint32_t version; char serverName[32]; uint8_t players, maxPlayers, locked; uint16_t port; };
struct AdminMsg { uint8_t type; uint8_t cmd; uint8_t target; float x, y, z; int32_t value; char text[64]; };
struct KickedMsg { uint8_t type; uint8_t banned; };
struct ForceMsg { uint8_t type; uint8_t kind; float x, y, z; int32_t value; };
struct AnnounceMsg { uint8_t type; char text[64]; };
struct VoxEdit { uint8_t x, y, z, b; };
struct BlockMsg { uint8_t type; uint16_t id; VoxEdit e; };          // a player's change, id counts that player's changes
struct BlockAck { uint8_t type; uint16_t id; };
struct VoxHave { uint8_t type; uint32_t have; };                    // how many log entries this player has applied
struct VoxEditsHdr { uint8_t type; uint32_t first; uint16_t count; };   // followed by count VoxEdits from log entry first
static const int VOX_BATCH = 300;
// Basketball 1 on 1: each player sends its arms (and a steal attempt); whoever has the ball, or last touched it,
// referees the game and sends the ball, score and clocks too. The server passes these on to everyone else.
enum : uint8_t { HOOP_ARMS = 0, HOOP_GAME = 1, HOOP_STEAL = 2 };
struct HoopMsg {
    uint8_t type, from, kind, game;
    uint8_t lo, hi;                      // the two players' ids
    uint32_t seq;
    uint8_t holder, owner, state, needClear, pts, checkTo, scoreLo, scoreHi;   // holder/owner/checkTo are player ids, 255 none
    uint16_t checkSeq, fbSeq;
    float bx, by, bz, vx, vy, vz, shotClock, gameClock, wait;
    uint8_t action, dunkType;
    float meter, dunkT, swipe;
    uint8_t fbColor[4];
    char fb[40];
};
#pragma pack(pop)

inline double Now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// Copy text into a fixed field, keeping only printable characters.
inline void CopyText(char* dst, size_t n, const char* src) {
    size_t j = 0;
    for (size_t i = 0; src && src[i] && j + 1 < n; i++)
        if ((unsigned char)src[i] >= 32 && (unsigned char)src[i] < 127) dst[j++] = src[i];
    memset(dst + j, 0, n - j);
}

inline int OpenSocket(int bindPort) {
    int fd = OpenRawSocket(SOCK_DGRAM);
    if (fd < 0) return -1;
    SetNonBlocking(fd);
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, (const char*)&yes, sizeof yes);
    if (bindPort > 0) {
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof yes);
        sockaddr_in a = {};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)bindPort);
        a.sin_addr.s_addr = INADDR_ANY;
        if (bind(fd, (sockaddr*)&a, sizeof a) < 0) { CloseSocket(fd); return -1; }
    }
    return fd;
}

// This computer's addresses on the local network (and, optionally, their broadcast addresses).
inline std::vector<std::string> LocalAddresses(std::vector<uint32_t>* broadcasts = nullptr, std::vector<uint32_t>* raw = nullptr) {
    std::vector<std::string> out;
    for (auto& ad : Adapters()) {
        if (raw) raw->push_back(ad.addr);
        if (ad.loopback) continue;
        char buf[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &ad.addr, buf, sizeof buf);
        out.push_back(buf);
        if (broadcasts && ad.broadcast) broadcasts->push_back(ad.broadcast);
    }
    return out;
}

inline bool SameAddr(const sockaddr_in& a, const sockaddr_in& b) {
    return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
}

// ---------------- server ----------------

struct ServerOptions {
    std::string name = "Sky Obby server";
    std::string discordApp;
};

// state (optional) becomes 1 once the server is running, or -1 if it could not start.
inline void RunServer(int port, std::atomic<bool>* stop, bool verbose, std::atomic<int>* state, ServerOptions opt) {
    int fd = OpenSocket(port);
    if (fd < 0) {
        if (verbose) printf("Could not open port %d. Is another server already running?\n", port);
        if (state) *state = -1;
        return;
    }
    if (state) *state = 1;

    struct Slot { bool used, admin, hasState; sockaddr_in addr; double lastSeen; char name[16]; PlayerState s; };
    Slot slots[MAX_PLAYERS] = {};
    std::vector<VoxEdit> voxLog;               // every block change, in order
    std::set<uint16_t> voxSeen[MAX_PLAYERS];   // change ids already logged, per player
    auto sendEdits = [&](uint32_t first, const sockaddr_in& to) {   // a batch of the log, from entry first
        if (first >= voxLog.size()) return;
        uint8_t out[sizeof(VoxEditsHdr) + VOX_BATCH * sizeof(VoxEdit)];
        uint16_t count = (uint16_t)std::min<size_t>(VOX_BATCH, voxLog.size() - first);
        VoxEditsHdr h = {VOX_EDITS, first, count};
        memcpy(out, &h, sizeof h);
        memcpy(out + sizeof h, voxLog.data() + first, count * sizeof(VoxEdit));
        sendto(fd, (const char*)out, (int)(sizeof h + count * sizeof(VoxEdit)), 0, (const sockaddr*)&to, sizeof to);
    };
    char serverName[32];
    CopyText(serverName, sizeof serverName, opt.name.c_str());
    std::set<uint32_t> bans;
    bool locked = false;
    std::vector<uint32_t> myAddrs;
    LocalAddresses(nullptr, &myAddrs);
    double start = Now(), nextSnap = 0, nextAddrCheck = 0;

    auto sendTo = [&](const void* p, size_t n, const sockaddr_in& a) { sendto(fd, (const char*)p, n, 0, (const sockaddr*)&a, sizeof a); };
    auto isLocal = [&](const sockaddr_in& a) {
        if ((ntohl(a.sin_addr.s_addr) >> 24) == 127) return true;
        for (uint32_t m : myAddrs) if (m == a.sin_addr.s_addr) return true;
        return false;
    };

    if (verbose) {
        printf("Sky Obby server \"%s\" running on port %d.\n", serverName, port);
        auto ips = LocalAddresses();
        if (ips.empty()) printf("No network connection found: only this Mac can join (" EXE_NAME " join 127.0.0.1).\n");
        for (auto& ip : ips) printf("Players on your network join with:  " EXE_NAME " join %s\n", ip.c_str());
        printf("Press Ctrl+C to stop the server.\n");
        fflush(stdout);
    }

    while (!stop || !stop->load()) {
        uint8_t buf[1500];
        sockaddr_in from;
        socklen_t fl = sizeof from;
        ssize_t n;
        while ((n = recvfrom(fd, (char*)buf, sizeof buf, 0, (sockaddr*)&from, &fl)) > 0) {
            fl = sizeof from;
            double t = Now() - start;
            int idx = -1;
            for (int i = 0; i < MAX_PLAYERS; i++) if (slots[i].used && SameAddr(slots[i].addr, from)) idx = i;

            if (buf[0] == INFO) {
                InfoReply r = {INFO_REPLY, VERSION, {}, 0, MAX_PLAYERS, (uint8_t)locked, (uint16_t)port};
                memcpy(r.serverName, serverName, 32);
                for (auto& s : slots) r.players += s.used;
                sendTo(&r, sizeof r, from);
            } else if (buf[0] == HELLO && n >= (ssize_t)sizeof(HelloMsg)) {
                HelloMsg h;
                memcpy(&h, buf, sizeof h);
                if (h.version != VERSION) continue;
                if (idx < 0) {
                    if (bans.count(from.sin_addr.s_addr)) { KickedMsg k = {KICKED, 1}; sendTo(&k, sizeof k, from); continue; }
                    if (locked && !isLocal(from)) { uint8_t m = LOCKED; sendTo(&m, 1, from); continue; }
                    for (int i = 0; i < MAX_PLAYERS && idx < 0; i++) if (!slots[i].used) idx = i;
                    if (idx < 0) { uint8_t full = FULL; sendTo(&full, 1, from); continue; }
                    slots[idx] = {};
                    slots[idx].used = true;
                    slots[idx].admin = isLocal(from);
                    slots[idx].addr = from;
                    voxSeen[idx].clear();
                    CopyText(slots[idx].name, 16, h.name);
                    if (verbose) { printf("%s joined%s.\n", slots[idx].name, slots[idx].admin ? " (admin)" : ""); fflush(stdout); }
                }
                slots[idx].lastSeen = t;
                WelcomeMsg w = {WELCOME, (uint8_t)idx, (uint8_t)slots[idx].admin, t, {}, {}};
                memcpy(w.serverName, serverName, 32);
                CopyText(w.discordApp, sizeof w.discordApp, opt.discordApp.c_str());
                sendTo(&w, sizeof w, from);
            } else if (buf[0] == STATE && idx >= 0 && n >= (ssize_t)sizeof(StateMsg)) {
                memcpy(&slots[idx].s, buf + 1, sizeof(PlayerState));
                slots[idx].hasState = true;
                slots[idx].lastSeen = t;
            } else if (buf[0] == BLOCK && idx >= 0 && n >= (ssize_t)sizeof(BlockMsg)) {
                BlockMsg m;
                memcpy(&m, buf, sizeof m);
                slots[idx].lastSeen = t;
                BlockAck a = {BLOCK_ACK, m.id};
                sendTo(&a, sizeof a, from);
                if (voxSeen[idx].insert(m.id).second) {   // new: log it and send it to everyone at once
                    voxLog.push_back(m.e);
                    for (int i = 0; i < MAX_PLAYERS; i++)
                        if (slots[i].used) sendEdits((uint32_t)voxLog.size() - 1, slots[i].addr);
                }
            } else if (buf[0] == VOX_HAVE && idx >= 0 && n >= (ssize_t)sizeof(VoxHave)) {
                VoxHave m;
                memcpy(&m, buf, sizeof m);
                slots[idx].lastSeen = t;
                sendEdits(m.have, from);   // whatever they are missing
            } else if (buf[0] == HOOP && idx >= 0 && n >= (ssize_t)sizeof(HoopMsg)) {
                slots[idx].lastSeen = t;
                buf[1] = (uint8_t)idx;   // who sent it
                for (int i = 0; i < MAX_PLAYERS; i++)
                    if (slots[i].used && i != idx) sendTo(buf, sizeof(HoopMsg), slots[i].addr);
            } else if (buf[0] == TRIGGER && idx >= 0 && n >= (ssize_t)sizeof(TriggerMsg)) {
                slots[idx].lastSeen = t;
                for (int i = 0; i < MAX_PLAYERS; i++)
                    if (slots[i].used && i != idx) sendTo(buf, sizeof(TriggerMsg), slots[i].addr);
            } else if (buf[0] == ADMIN && idx >= 0 && slots[idx].admin && n >= (ssize_t)sizeof(AdminMsg)) {
                AdminMsg a;
                memcpy(&a, buf, sizeof a);
                a.text[63] = 0;
                bool all = a.target == EVERYONE;
                bool validTarget = a.target < MAX_PLAYERS && slots[a.target].used;
                auto forEachTarget = [&](auto fn) {
                    for (int i = 0; i < MAX_PLAYERS; i++)
                        if (slots[i].used && i != idx && (all || i == a.target)) fn(i);
                };
                switch (a.cmd) {
                    case CMD_KICK:
                    case CMD_BAN:
                        if (validTarget && a.target != idx) {
                            KickedMsg k = {KICKED, (uint8_t)(a.cmd == CMD_BAN)};
                            for (int r = 0; r < 3; r++) sendTo(&k, sizeof k, slots[a.target].addr);
                            if (a.cmd == CMD_BAN) bans.insert(slots[a.target].addr.sin_addr.s_addr);
                            if (verbose) { printf("%s was %s.\n", slots[a.target].name, a.cmd == CMD_BAN ? "banned" : "kicked"); fflush(stdout); }
                            slots[a.target].used = false;
                        }
                        break;
                    case CMD_BRING: {
                        ForceMsg f = {FORCE, FORCE_TELEPORT, a.x, a.y, a.z, 0};
                        forEachTarget([&](int i) { sendTo(&f, sizeof f, slots[i].addr); });
                        break;
                    }
                    case CMD_CHECKPOINT: {
                        ForceMsg f = {FORCE, FORCE_CHECKPOINT, 0, 0, 0, a.value};
                        forEachTarget([&](int i) { sendTo(&f, sizeof f, slots[i].addr); });
                        break;
                    }
                    case CMD_RESET_ALL: {
                        ForceMsg f = {FORCE, FORCE_RESET, 0, 0, 0, 0};
                        for (auto& s : slots) if (s.used) sendTo(&f, sizeof f, s.addr);
                        break;
                    }
                    case CMD_RENAME:
                        if (a.text[0]) CopyText(serverName, sizeof serverName, a.text);
                        break;
                    case CMD_ANNOUNCE: {
                        AnnounceMsg m = {ANNOUNCE, {}};
                        CopyText(m.text, sizeof m.text, a.text);
                        for (auto& s : slots) if (s.used) sendTo(&m, sizeof m, s.addr);
                        break;
                    }
                    case CMD_LOCK: locked = a.value != 0; break;
                    case CMD_UNBAN_ALL: bans.clear(); break;
                }
            } else if (buf[0] == BYE && idx >= 0) {
                if (verbose) { printf("%s left.\n", slots[idx].name); fflush(stdout); }
                slots[idx].used = false;
            }
        }

        double t = Now() - start;
        if (t >= nextAddrCheck) { myAddrs.clear(); LocalAddresses(nullptr, &myAddrs); nextAddrCheck = t + 10; }
        for (auto& s : slots)
            if (s.used && t - s.lastSeen > 5.0) {
                if (verbose) { printf("%s timed out.\n", s.name); fflush(stdout); }
                s.used = false;
            }

        if (t >= nextSnap) {
            nextSnap = t + 1.0 / 20.0;
            uint8_t out[sizeof(SnapHeader) + MAX_PLAYERS * sizeof(SnapEntry)];
            SnapHeader hdr = {SNAPSHOT, t, 0, (uint8_t)locked, {}};
            memcpy(hdr.serverName, serverName, 32);
            size_t off = sizeof hdr;
            for (int i = 0; i < MAX_PLAYERS; i++) {
                if (!slots[i].used || !slots[i].hasState) continue;
                SnapEntry e;
                e.id = (uint8_t)i;
                memcpy(e.name, slots[i].name, 16);
                e.s = slots[i].s;
                memcpy(out + off, &e, sizeof e);
                off += sizeof e;
                hdr.count++;
            }
            memcpy(out, &hdr, sizeof hdr);
            for (auto& s : slots) if (s.used) sendTo(out, off, s.addr);
        }
        SleepMs(2);
    }
    CloseSocket(fd);
}

// ---------------- finding games on the local network ----------------

struct FoundServer { std::string address, name; int players, maxPlayers; bool locked; double seen; };

struct LanBrowser {
    int fd = -1;
    std::vector<FoundServer> found;
    double lastScan = -100;

    void Scan(int port) {
        if (fd < 0) fd = OpenSocket(0);
        if (fd < 0) return;
        found.clear();
        lastScan = Now();
        std::vector<uint32_t> bcast;
        LocalAddresses(&bcast);
        bcast.push_back(htonl(INADDR_BROADCAST));
        bcast.push_back(htonl(INADDR_LOOPBACK));
        uint8_t q = INFO;
        for (uint32_t b : bcast) {
            sockaddr_in a = {};
            a.sin_family = AF_INET;
            a.sin_port = htons((uint16_t)port);
            a.sin_addr.s_addr = b;
            sendto(fd, (const char*)&q, (int)1, 0, (sockaddr*)&a, sizeof a);
        }
    }

    void Poll() {
        if (fd < 0) return;
        uint8_t buf[256];
        sockaddr_in from;
        socklen_t fl = sizeof from;
        ssize_t n;
        while ((n = recvfrom(fd, (char*)buf, sizeof buf, 0, (sockaddr*)&from, &fl)) > 0) {
            fl = sizeof from;
            if (buf[0] != INFO_REPLY || n < (ssize_t)sizeof(InfoReply)) continue;
            InfoReply r;
            memcpy(&r, buf, sizeof r);
            if (r.version != VERSION) continue;
            r.serverName[31] = 0;
            char ip[INET_ADDRSTRLEN];
            inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
            std::string addr = ip;
            if ((ntohl(from.sin_addr.s_addr) >> 24) == 127) addr = "127.0.0.1";
            if (r.port != DEFAULT_PORT) addr += ":" + std::to_string(r.port);
            bool dup = false;
            for (auto& f : found) {
                // the same server can answer on several addresses; keep the first
                if (f.name == r.serverName && f.players == r.players) dup = true;
                if (f.address == addr) dup = true;
            }
            if (!dup) found.push_back({addr, r.serverName, r.players, r.maxPlayers, r.locked != 0, Now()});
        }
    }
};

// ---------------- client ----------------

struct Remote {
    bool active = false;
    char name[16] = {};
    struct Sample { double t; PlayerState s; } samples[16];
    int count = 0;
    double lastSeen = 0;
};

struct Client {
    int fd = -1;
    sockaddr_in server = {};
    char name[16] = {};
    int myId = -1;
    bool connected = false, full = false, refusedLocked = false, isAdmin = false, serverLocked = false;
    int kicked = 0;              // 1 kicked, 2 banned
    char serverName[32] = {};
    char discordApp[24] = {};
    bool haveClock = false;
    double clockOffset = 0;      // server time minus local time
    double lastHeard = 0, nextHello = 0;
    Remote remotes[MAX_PLAYERS];
    std::vector<int> triggers;
    std::vector<HoopMsg> hoops;
    std::vector<ForceMsg> forces;
    std::vector<std::string> announcements;
    // creative: changes to apply (in log order), and our own changes not yet confirmed
    std::vector<VoxEdit> voxIncoming;
    uint32_t voxHave = 0;
    struct Pending { uint16_t id; VoxEdit e; double sent; };
    std::vector<Pending> voxPending;
    uint16_t voxNextId = 1;
    double nextVoxHave = 0;

    bool Start(const char* host, int port, const char* playerName) {
        CopyText(name, sizeof name, playerName);
        addrinfo hints = {}, *res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(host, nullptr, &hints, &res) != 0 || !res) return false;
        server = *(sockaddr_in*)res->ai_addr;
        server.sin_port = htons((uint16_t)port);
        freeaddrinfo(res);
        fd = OpenSocket(0);
        return fd >= 0;
    }

    double ServerTime() const { return Now() + clockOffset; }

    void Send(const void* p, size_t n) { sendto(fd, (const char*)p, (int)n, 0, (sockaddr*)&server, sizeof server); }

    void Poll() {
        double now = Now();
        if (!connected && !kicked && now >= nextHello) {
            HelloMsg h = {HELLO, VERSION, {}};
            memcpy(h.name, name, 16);
            Send(&h, sizeof h);
            nextHello = now + 0.5;
        }
        uint8_t buf[1500];
        sockaddr_in from;
        socklen_t fl = sizeof from;
        ssize_t n;
        while ((n = recvfrom(fd, (char*)buf, sizeof buf, 0, (sockaddr*)&from, &fl)) > 0) {
            fl = sizeof from;
            if (from.sin_addr.s_addr != server.sin_addr.s_addr || from.sin_port != server.sin_port) continue;
            lastHeard = now;
            if (buf[0] == WELCOME && n >= (ssize_t)sizeof(WelcomeMsg)) {
                WelcomeMsg w;
                memcpy(&w, buf, sizeof w);
                myId = w.id;
                isAdmin = w.isAdmin != 0;
                connected = true;
                full = refusedLocked = false;
                CopyText(serverName, sizeof serverName, w.serverName);
                CopyText(discordApp, sizeof discordApp, w.discordApp);
                UpdateClock(w.serverTime, now);
            } else if (buf[0] == FULL) {
                full = true;
            } else if (buf[0] == LOCKED) {
                refusedLocked = true;
            } else if (buf[0] == KICKED && n >= (ssize_t)sizeof(KickedMsg)) {
                kicked = buf[1] ? 2 : 1;
                connected = false;
            } else if (buf[0] == FORCE && n >= (ssize_t)sizeof(ForceMsg)) {
                ForceMsg f;
                memcpy(&f, buf, sizeof f);
                forces.push_back(f);
            } else if (buf[0] == ANNOUNCE && n >= (ssize_t)sizeof(AnnounceMsg)) {
                AnnounceMsg m;
                memcpy(&m, buf, sizeof m);
                m.text[63] = 0;
                announcements.push_back(m.text);
            } else if (buf[0] == SNAPSHOT && n >= (ssize_t)sizeof(SnapHeader)) {
                SnapHeader h;
                memcpy(&h, buf, sizeof h);
                UpdateClock(h.serverTime, now);
                CopyText(serverName, sizeof serverName, h.serverName);
                serverLocked = h.locked != 0;
                bool seen[MAX_PLAYERS] = {};
                size_t off = sizeof h;
                for (int i = 0; i < h.count && off + sizeof(SnapEntry) <= (size_t)n; i++, off += sizeof(SnapEntry)) {
                    SnapEntry e;
                    memcpy(&e, buf + off, sizeof e);
                    if (e.id >= MAX_PLAYERS || e.id == myId) continue;
                    Remote& r = remotes[e.id];
                    if (!r.active) r.count = 0;
                    r.active = true;
                    CopyText(r.name, 16, e.name);
                    r.lastSeen = now;
                    if (r.count == 16) { memmove(r.samples, r.samples + 1, sizeof(r.samples[0]) * 15); r.count = 15; }
                    r.samples[r.count++] = {h.serverTime, e.s};
                    seen[e.id] = true;
                }
                for (int i = 0; i < MAX_PLAYERS; i++)
                    if (remotes[i].active && !seen[i] && now - remotes[i].lastSeen > 1.0) remotes[i].active = false;
            } else if (buf[0] == VOX_EDITS && n >= (ssize_t)sizeof(VoxEditsHdr)) {
                VoxEditsHdr h;
                memcpy(&h, buf, sizeof h);
                if (n < (ssize_t)(sizeof h + h.count * sizeof(VoxEdit))) continue;
                if (h.first <= voxHave && voxHave < h.first + h.count) {   // in order: take the part we lack
                    for (uint32_t k = voxHave - h.first; k < h.count; k++) {
                        VoxEdit e;
                        memcpy(&e, buf + sizeof h + k * sizeof(VoxEdit), sizeof e);
                        voxIncoming.push_back(e);
                    }
                    voxHave = h.first + h.count;
                }
            } else if (buf[0] == BLOCK_ACK && n >= (ssize_t)sizeof(BlockAck)) {
                BlockAck a;
                memcpy(&a, buf, sizeof a);
                for (size_t k = 0; k < voxPending.size(); k++)
                    if (voxPending[k].id == a.id) { voxPending.erase(voxPending.begin() + k); break; }
            } else if (buf[0] == HOOP && n >= (ssize_t)sizeof(HoopMsg)) {
                HoopMsg h;
                memcpy(&h, buf, sizeof h);
                h.fb[39] = 0;
                hoops.push_back(h);
            } else if (buf[0] == TRIGGER && n >= (ssize_t)sizeof(TriggerMsg)) {
                TriggerMsg t;
                memcpy(&t, buf, sizeof t);
                triggers.push_back(t.platform);
            }
        }
        if (connected) {   // resend unconfirmed changes; ask for anything missed
            for (auto& p : voxPending)
                if (now - p.sent > 0.3) { BlockMsg m = {BLOCK, p.id, p.e}; Send(&m, sizeof m); p.sent = now; }
            if (now >= nextVoxHave) { VoxHave m = {VOX_HAVE, voxHave}; Send(&m, sizeof m); nextVoxHave = now + 0.5; }
        }
        if (connected && now - lastHeard > 5.0) {
            connected = false;
            for (auto& r : remotes) r.active = false;
        }
    }

    // Packets arrive late, never early, so the largest estimate is the most accurate.
    void UpdateClock(double serverTime, double now) {
        double est = serverTime - now;
        if (!haveClock || est > clockOffset) clockOffset = est;
        else clockOffset -= 0.00005;
        haveClock = true;
    }

    void SendState(const PlayerState& s) {
        if (!connected) return;
        StateMsg m = {STATE, s};
        Send(&m, sizeof m);
    }

    void SendBlock(int x, int y, int z, int b) {
        if (!connected) return;
        Pending p = {voxNextId++, {(uint8_t)x, (uint8_t)y, (uint8_t)z, (uint8_t)b}, Now()};
        BlockMsg m = {BLOCK, p.id, p.e};
        Send(&m, sizeof m);
        voxPending.push_back(p);
    }
    void ResetVox() { voxIncoming.clear(); voxPending.clear(); voxHave = 0; }

    void SendHoop(HoopMsg m) {
        if (!connected) return;
        m.type = HOOP;
        Send(&m, sizeof m);
    }

    void SendTrigger(int platform) {
        if (!connected) return;
        TriggerMsg m = {TRIGGER, (uint16_t)platform};
        Send(&m, sizeof m);
    }

    void SendAdmin(uint8_t cmd, uint8_t target = EVERYONE, float x = 0, float y = 0, float z = 0, int value = 0, const char* text = "") {
        if (!connected || !isAdmin) return;
        AdminMsg a = {ADMIN, cmd, target, x, y, z, value, {}};
        CopyText(a.text, sizeof a.text, text);
        Send(&a, sizeof a);
    }

    void Stop() {
        if (fd < 0) return;
        uint8_t bye = BYE;
        for (int i = 0; i < 3; i++) Send(&bye, 1);
        CloseSocket(fd);
        fd = -1;
    }

    // Where a remote player was a moment ago, smoothly blended between updates.
    bool Sample(int id, double t, PlayerState& out) const {
        const Remote& r = remotes[id];
        if (!r.active || r.count == 0) return false;
        if (t <= r.samples[0].t || r.count == 1) { out = r.samples[0].s; return true; }
        for (int i = r.count - 1; i > 0; i--) {
            const auto& a = r.samples[i - 1];
            const auto& b = r.samples[i];
            if (t >= a.t) {
                if (t >= b.t) { out = b.s; return true; }
                float k = (float)((t - a.t) / (b.t - a.t));
                out = b.s;
                out.x = a.s.x + (b.s.x - a.s.x) * k;
                out.y = a.s.y + (b.s.y - a.s.y) * k;
                out.z = a.s.z + (b.s.z - a.s.z) * k;
                float df = atan2f(sinf(b.s.facing - a.s.facing), cosf(b.s.facing - a.s.facing));
                out.facing = a.s.facing + df * k;
                out.walk = a.s.walk + (b.s.walk - a.s.walk) * k;
                out.amt = a.s.amt + (b.s.amt - a.s.amt) * k;
                out.tumbleAngle = a.s.tumbleAngle + (b.s.tumbleAngle - a.s.tumbleAngle) * k;
                return true;
            }
        }
        out = r.samples[0].s;
        return true;
    }
};

}  // namespace net
