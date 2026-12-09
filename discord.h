// discord.h: shows Sky Obby in your Discord status and lets friends join from Discord.
//
// Talks to the Discord app running on this computer through its local connection
// (no Discord SDK needed). You need a free Discord application: create one at
// https://discord.com/developers/applications, name it "Sky Obby", and paste its
// Application ID into the game's Discord settings.
//
// When you're in a game, your status shows the server and your stage, with a Join
// button. Friends who click Join, or accept your invite, are connected automatically
// if their Sky Obby is open.

#pragma once
#include "platform.h"
#ifndef _WIN32
#include <sys/un.h>
#endif
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

namespace discord {

inline std::string Json(const std::string& s) {
    std::string o = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += c; }
        else if ((unsigned char)c < 32) continue;
        else o += c;
    }
    return o + "\"";
}

// The text value of "key":"..." in a JSON message (simple, enough for Discord's replies).
inline std::string Field(const std::string& j, const std::string& key) {
    size_t p = j.find("\"" + key + "\"");
    if (p == std::string::npos) return "";
    p = j.find(':', p);
    if (p == std::string::npos) return "";
    p = j.find('"', p);
    if (p == std::string::npos) return "";
    std::string out;
    for (size_t i = p + 1; i < j.size() && j[i] != '"'; i++) {
        if (j[i] == '\\' && i + 1 < j.size()) i++;
        out += j[i];
    }
    return out;
}

class Presence {
public:
    std::string status = "Off";
    std::string joinRequest;   // set when a friend's invite or Join button should connect us

    ~Presence() { Close(); }

    // Call every frame.
    void Update(bool enabled, const std::string& appId, double now) {
        if (!enabled || appId.empty()) {
            if (IsOpen()) Close();
            status = appId.empty() ? "Add your Discord application ID below" : "Off";
            return;
        }
        if (appId != appId_) { Close(); appId_ = appId; nextTry_ = 0; }
        if (!IsOpen()) {
            if (now < nextTry_) return;
            nextTry_ = now + 10;
            if (!Connect()) { status = "Discord isn't open on this computer"; return; }
            status = "Connecting to Discord...";
        }
        Read();
    }

    bool Ready() const { return ready_; }

    // details/state: the two lines under the game's name. joinSecret: address friends connect to.
    void SetActivity(const std::string& details, const std::string& state, int64_t startTime,
                     const std::string& partyId, int size, int max, const std::string& joinSecret, double now) {
        if (!ready_) return;
        std::string key = details + "|" + state + "|" + partyId + "|" + std::to_string(size) + "|" + joinSecret;
        if (key == lastKey_ && now - lastSent_ < 60) return;
        if (now - lastSent_ < 4.5) return;   // Discord allows about 5 updates per 20 seconds
        lastKey_ = key;
        lastSent_ = now;
        std::string a = "{\"details\":" + Json(details) + ",\"state\":" + Json(state) +
                        ",\"timestamps\":{\"start\":" + std::to_string(startTime) + "},\"instance\":false";
        if (!partyId.empty() && !joinSecret.empty())
            a += ",\"party\":{\"id\":" + Json(partyId) + ",\"size\":[" + std::to_string(size) + "," + std::to_string(max) +
                 "]},\"secrets\":{\"join\":" + Json(joinSecret) + "}";
        a += "}";
        Send(1, "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(ProcessId()) + ",\"activity\":" + a +
                    "},\"nonce\":\"" + std::to_string(++nonce_) + "\"}");
    }

private:
#ifdef _WIN32
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    bool IsOpen() const { return pipe_ != INVALID_HANDLE_VALUE; }
    bool OpenTransport() {
        for (int i = 0; i < 10; i++) {
            std::string path = "\\\\.\\pipe\\discord-ipc-" + std::to_string(i);
            HANDLE h = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) { pipe_ = h; return true; }
        }
        return false;
    }
    bool WriteAll(const char* d, size_t n) { DWORD w = 0; return WriteFile(pipe_, d, (DWORD)n, &w, nullptr) && w == n; }
    int ReadSome(char* b, int n) {   // >0 bytes, 0 nothing waiting, -1 closed
        DWORD avail = 0, got = 0;
        if (!PeekNamedPipe(pipe_, nullptr, 0, nullptr, &avail, nullptr)) return -1;
        if (!avail) return 0;
        if (!ReadFile(pipe_, b, avail < (DWORD)n ? avail : (DWORD)n, &got, nullptr)) return -1;
        return (int)got;
    }
    void CloseTransport() { CloseHandle(pipe_); pipe_ = INVALID_HANDLE_VALUE; }
#else
    int fd_ = -1;
    bool IsOpen() const { return fd_ >= 0; }
    bool OpenTransport() {
        std::vector<std::string> dirs;
        const char* bases[] = {getenv("XDG_RUNTIME_DIR"), getenv("TMPDIR"), "/tmp"};
        for (const char* d : bases) {
            if (!d) continue;
            std::string dir = d;
            if (!dir.empty() && dir.back() != '/') dir += '/';
            dirs.push_back(dir);
            dirs.push_back(dir + "app/com.discordapp.Discord/");   // Flatpak Discord
            dirs.push_back(dir + "snap.discord/");                 // Snap Discord
        }
        for (const std::string& dir : dirs) {
            for (int i = 0; i < 10; i++) {
                std::string path = dir + "discord-ipc-" + std::to_string(i);
                if (path.size() >= sizeof(sockaddr_un{}.sun_path)) continue;
                int fd = socket(AF_UNIX, SOCK_STREAM, 0);
                if (fd < 0) continue;
                sockaddr_un a = {};
                a.sun_family = AF_UNIX;
                strncpy(a.sun_path, path.c_str(), sizeof a.sun_path - 1);
                if (connect(fd, (sockaddr*)&a, sizeof a) == 0) {
#ifdef SO_NOSIGPIPE
                    int one = 1;
                    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
                    SetNonBlocking(fd);
                    fd_ = fd;
                    return true;
                }
                close(fd);
            }
        }
        return false;
    }
    bool WriteAll(const char* d, size_t n) {
        size_t off = 0;
        while (off < n) {
#ifdef MSG_NOSIGNAL
            ssize_t w = send(fd_, d + off, n - off, MSG_NOSIGNAL);
#else
            ssize_t w = send(fd_, d + off, n - off, 0);
#endif
            if (w <= 0) { if (errno == EAGAIN) { SleepMs(1); continue; } return false; }
            off += w;
        }
        return true;
    }
    int ReadSome(char* b, int n) {
        ssize_t r = recv(fd_, b, n, 0);
        if (r > 0) return (int)r;
        if (r == 0) return -1;
        return (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : -1;
    }
    void CloseTransport() { close(fd_); fd_ = -1; }
#endif

    bool Connect() {
        if (!OpenTransport()) return false;
        Send(0, "{\"v\":1,\"client_id\":" + Json(appId_) + "}");
        return IsOpen();
    }

    void Send(int op, const std::string& j) {
        if (!IsOpen()) return;
        std::string frame(8, '\0');
        int32_t hdr[2] = {op, (int32_t)j.size()};
        memcpy(&frame[0], hdr, 8);
        frame += j;
        if (!WriteAll(frame.data(), frame.size())) Close();
    }

    void Read() {
        char buf[4096];
        int n;
        while ((n = ReadSome(buf, sizeof buf)) > 0) in_.append(buf, n);
        if (n < 0) { Close(); status = "Discord closed the connection"; return; }
        while (in_.size() >= 8) {
            int32_t hdr[2];
            memcpy(hdr, in_.data(), 8);
            if (hdr[1] < 0 || hdr[1] > 1 << 20) { Close(); return; }
            if (in_.size() < 8 + (size_t)hdr[1]) break;
            std::string j = in_.substr(8, hdr[1]);
            in_.erase(0, 8 + hdr[1]);
            Handle(hdr[0], j);
            if (!IsOpen()) return;
        }
    }

    void Handle(int op, const std::string& j) {
        if (op == 2) {   // closed by Discord, usually a wrong application ID
            std::string msg = Field(j, "message");
            Close();
            status = msg.empty() ? "Discord refused the connection: check the application ID" : "Discord: " + msg;
            nextTry_ += 50;
            return;
        }
        if (op == 3) { Send(4, j); return; }
        std::string evt = Field(j, "evt"), cmd = Field(j, "cmd");
        if (cmd == "DISPATCH" && evt == "READY") {
            ready_ = true;
            status = "Connected to Discord";
            Send(1, "{\"cmd\":\"SUBSCRIBE\",\"evt\":\"ACTIVITY_JOIN\",\"nonce\":\"" + std::to_string(++nonce_) + "\"}");
        } else if (evt == "ACTIVITY_JOIN") {
            joinRequest = Field(j, "secret");
        } else if (evt == "ERROR") {
            std::string msg = Field(j, "message");
            if (!msg.empty()) status = "Discord: " + msg;
        }
    }

    void Close() {
        if (IsOpen()) CloseTransport();
        ready_ = false;
        in_.clear();
        lastKey_.clear();
    }

    bool ready_ = false;
    std::string appId_, in_, lastKey_;
    double nextTry_ = 0, lastSent_ = -100;
    int nonce_ = 0;
};

}  // namespace discord
