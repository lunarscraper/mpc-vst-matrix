/* =============================================================================
 * bridgeconn.h - one connection to mpc-clip-bridge (socket /run/mpc-ext.sock, protocol 2): line I/O with
 * timeouts and small parsers for the bridge's "key=value" replies. No threads here: the caller runs it on
 * its own worker thread, never on the host's audio or UI thread (the bridge serves requests on MPC's UI
 * thread, so a synchronous call from a host callback could deadlock MPC).
 * MPC_EXT_SOCK overrides the socket path (host tests).
 * ========================================================================== */
#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace bridge {

/* value of key=... in a reply line ("..." quoted values without the quotes) */
static inline bool field(const std::string &line, const char *key, std::string *out) {
    const std::string k = std::string(" ") + key + "=", l = " " + line;
    size_t p = l.find(k);
    if (p == std::string::npos) return false;
    p += k.size();
    if (p < l.size() && l[p] == '"') {
        const size_t q = l.find('"', p + 1);
        *out = l.substr(p + 1, q == std::string::npos ? std::string::npos : q - p - 1);
        return true;
    }
    size_t e = p;
    while (e < l.size() && l[e] != ' ') e++;
    *out = l.substr(p, e - p);
    return true;
}
static inline long long ifield(const std::string &line, const char *key, long long dflt) {
    std::string v;
    if (!field(line, key, &v) || v.empty()) return dflt;
    return std::strtoll(v.c_str(), nullptr, 10);
}
static inline bool ok(const std::string &r) { return r.compare(0, 2, "OK") == 0; }

struct Hello {
    bool ok = false, ready = false, seq_mode = false, launch = false;
    unsigned epoch = 0;
    int cols = 0, rows = 0, sel_col = -1, sel_row = -1;
};
static inline Hello parse_hello(const std::string &line) {
    Hello h;
    h.ok = line.compare(0, 3, "OK ") == 0;
    if (!h.ok) return h;
    h.ready = ifield(line, "ready", 0) == 1;
    h.epoch = (unsigned)ifield(line, "epoch", 0);
    h.cols = (int)ifield(line, "cols", 0);
    h.rows = (int)ifield(line, "rows", 0);
    h.sel_col = (int)ifield(line, "sel_col", -1);
    h.sel_row = (int)ifield(line, "sel_row", -1);
    h.seq_mode = ifield(line, "seq_mode", 0) != 0;
    std::string caps;
    field(line, "caps", &caps);
    h.launch = ("," + caps + ",").find(",launch,") != std::string::npos;
    return h;
}

struct Conn {
    int fd = -1;
    std::string buf;
    ~Conn() { close(); }
    void close() { if (fd >= 0) ::close(fd); fd = -1; buf.clear(); }
    bool open() {
        close();
        const char *path = std::getenv("MPC_EXT_SOCK");
        if (!path || !*path) path = "/run/mpc-ext.sock";
        fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return false;
        sockaddr_un a;
        std::memset(&a, 0, sizeof a);
        a.sun_family = AF_UNIX;
        std::snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
        if (::connect(fd, (sockaddr *)&a, sizeof a) != 0) { close(); return false; }
        return true;
    }
    bool is_open() const { return fd >= 0; }
    bool write_all(const std::string &s) {
        size_t off = 0;
        while (off < s.size()) {
            const ssize_t n = ::send(fd, s.data() + off, s.size() - off, MSG_NOSIGNAL);
            if (n <= 0) { close(); return false; }
            off += (size_t)n;
        }
        return true;
    }
    bool read_line(std::string *line, int timeout_ms = 4000) {
        for (;;) {
            const size_t nl = buf.find('\n');
            if (nl != std::string::npos) {
                *line = buf.substr(0, nl);
                buf.erase(0, nl + 1);
                if (!line->empty() && line->back() == '\r') line->pop_back();
                return true;
            }
            pollfd p = {fd, POLLIN, 0};
            if (fd < 0 || ::poll(&p, 1, timeout_ms) <= 0) { close(); return false; }
            char tmp[8192];
            const ssize_t n = ::recv(fd, tmp, sizeof tmp, 0);
            if (n <= 0) { close(); return false; }
            buf.append(tmp, (size_t)n);
        }
    }
    /* one-line command -> one-line reply */
    bool call(const std::string &cmd, std::string *reply) { return write_all(cmd + "\n") && read_line(reply); }
    /* command with a multi-line answer ending in "END ..." (or one "ERR ..." line) */
    bool call_list(const std::string &cmd, std::vector<std::string> *lines, std::string *err) {
        lines->clear();
        if (!write_all(cmd + "\n")) { *err = "Verbindung verloren"; return false; }
        std::string r;
        for (;;) {
            if (!read_line(&r)) { *err = "keine Antwort (" + cmd + ")"; return false; }
            if (r.compare(0, 4, "ERR ") == 0) { *err = r.substr(4); return false; }
            if (r.compare(0, 3, "END") == 0) return true;
            lines->push_back(r);
        }
    }
};

}   // namespace bridge
