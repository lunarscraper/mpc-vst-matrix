/* =============================================================================
 * clipchain.h - the scene chain of Matrix: scenes (Clip Matrix rows) one after another, each for a number of
 * passes, played live through mpc-clip-bridge (LAUNCH, quantised by the Force) or written as notes into the
 * Main rows of every note track (ARR = an arrangement without recording).
 *
 *   Config   up to 16 steps {row 1..8, passes 1..64} + what happens after the last step (LOOP / STOP / HOLD)
 *   Tracker  pure state machine fed with POS snapshots -> LAUNCH / STOP_ALL decisions (host-testable)
 *   Runner   worker thread with the bridge connection (bridgeconn.h): polls POS ~25x a second while the
 *            chain runs, runs ARR and the scene info; never blocks the host's audio or UI thread
 *
 * One pass = once through the LONGEST clip of the scene's row. The next scene is launched inside the last
 * bar of the last pass, so the Force's launch quantisation (1 bar) switches exactly at the end of the pass.
 * ARR: per note track, the clips of the chain's rows are repeated over each step's length (polymetric clips
 * keep their own length) and replace the notes in [0, chain length) of the track's Main row (one undo step
 * per track; tracks without a clip in any chain row, and audio tracks, are not touched).
 * ========================================================================== */
#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "bridgeconn.h"

namespace chain {

static const int MAXSTEPS = 16, MAXROW = 8, MAXREP = 64;
static const long long BAR = 3840;   /* 4/4 at 960 PPQ */
enum End { LOOP = 0, STOP = 1, HOLD = 2 };

struct Step { int row = 1, rep = 1; };
struct Config {
    int n = 0;
    Step st[MAXSTEPS];
    int end = LOOP;
    /* "1x4.2x2.3x8" */
    std::string text() const {
        std::string s;
        char b[16];
        for (int i = 0; i < n; i++) { std::snprintf(b, sizeof b, "%s%dx%d", i ? "." : "", st[i].row, st[i].rep); s += b; }
        return s;
    }
    void parse(const std::string &s) {
        n = 0;
        const char *p = s.c_str();
        while (*p && n < MAXSTEPS) {
            char *e = nullptr;
            long r = std::strtol(p, &e, 10);
            if (e == p) break;
            long k = 1;
            if (*e == 'x') { const char *q = e + 1; k = std::strtol(q, &e, 10); if (e == q) k = 1; }
            st[n].row = (int)std::max(1L, std::min((long)MAXROW, r));
            st[n].rep = (int)std::max(1L, std::min((long)MAXREP, k));
            n++;
            while (*e == '.' || *e == ',' || *e == ' ') e++;
            p = e;
        }
    }
    long long total(const long long *row_len) const {   /* chain length in ticks, row_len[1..8] */
        long long t = 0;
        for (int i = 0; i < n; i++) t += std::max(BAR, row_len[st[i].row]) * st[i].rep;
        return t;
    }
};

struct PosClip { int col = 0, row = 0, state = 0; long long tick = 0, len = 0; };
struct Snapshot { bool playing = false; std::vector<PosClip> clips; };
struct Action { enum Kind { NONE, LAUNCH, STOP_ALL } k = NONE; int row = 0; };

class Tracker {
public:
    Config cfg;
    bool run = false;
    int idx = 0, done = 0, pending = -1;
    bool launched = false, seen = false;
    long long last_tick = -1, L = 0, tick = 0;
    std::string msg = "bereit";

    Action begin(const Config &c, int from) {
        cfg = c;
        Action a;
        if (cfg.n <= 0) { run = false; msg = "Kette ist leer"; return a; }
        from = std::max(0, std::min(cfg.n - 1, from));
        run = true; idx = from; pending = from; done = 0; launched = true; seen = false; last_tick = -1; L = 0; tick = 0;
        msg = "startet";
        a.k = Action::LAUNCH; a.row = cfg.st[from].row;
        return a;
    }
    void stop(const char *why = "gestoppt") { run = false; pending = -1; msg = why; }
    int row() const { return cfg.st[idx].row; }
    /* the step after idx, or -1 at the end of a STOP/HOLD chain */
    int after(int i) const { return i + 1 < cfg.n ? i + 1 : (cfg.end == LOOP ? 0 : -1); }

    /* manual: next step now (switches at the next bar) */
    Action skip() {
        Action a;
        if (!run) return a;
        const int nx = after(pending >= 0 ? pending : idx);
        if (nx < 0) { stop("Ende"); return a; }
        if (cfg.st[nx].row == row() && pending < 0) { enter(nx); return a; }
        pending = nx; launched = true;
        a.k = Action::LAUNCH; a.row = cfg.st[nx].row;
        return a;
    }

    Action feed(const Snapshot &s) {
        Action a;
        if (!run) return a;
        /* the pending scene is playing: its step begins (a different row; the same row switches at the wrap) */
        if (pending >= 0 && (!seen || cfg.st[pending].row != row())) {
            for (auto &c : s.clips)
                if (c.row == cfg.st[pending].row) { enter(pending); break; }
        }
        if (!s.playing) {
            if (seen) stop("gestoppt (Force gestoppt)");   /* Stop on the Force ends the chain too */
            else msg = "wartet auf Play";
            return a;
        }
        const PosClip *ref = nullptr;
        for (auto &c : s.clips)
            if (c.row == row() && (!ref || c.len > ref->len)) ref = &c;
        if (!ref) {
            if (seen && pending < 0) stop("gestoppt: Szene von Hand gewechselt");
            return a;
        }
        seen = true;
        L = std::max(1LL, ref->len);
        tick = ref->tick;
        if (last_tick >= 0 && tick + L / 2 < last_tick) {          /* wrapped: one pass done */
            done++;
            if (pending >= 0 && cfg.st[pending].row == row()) { enter(pending); tick = ref->tick; }
        }
        last_tick = tick;
        const int rep = cfg.st[idx].rep;
        char b[96];
        std::snprintf(b, sizeof b, "Schritt %d/%d  Szene %d  Durchlauf %d/%d", idx + 1, cfg.n, row(), std::min(done + 1, rep), rep);
        msg = b;
        const long long last_bar = std::max(0LL, L - BAR);
        if (!launched && done >= rep - 1 && tick >= last_bar + 60) {
            const int nx = after(idx);
            launched = true;
            if (nx < 0) {
                if (cfg.end == STOP) { a.k = Action::STOP_ALL; stop("Ende: gestoppt"); }
                else stop("Ende: Szene haelt");
                return a;
            }
            pending = nx;
            if (cfg.st[nx].row != row()) { a.k = Action::LAUNCH; a.row = cfg.st[nx].row; }
        }
        return a;
    }

private:
    void enter(int i) { idx = i; pending = -1; done = 0; launched = false; last_tick = -1; }
};

/* ---- ARR: the chain as notes, per track (pure, host-testable) ------------------------------------------ */
struct Note { long long tick, len; int note, vel, prob; };
/* clips[row] = notes of this track's clip in that row (empty map entry = no clip), clip_len[row] its length,
   row_len[row] = longest clip of the row over all tracks. Returns the notes for the Main row. */
static inline std::vector<Note> arrange_track(const Config &c, const std::map<int, std::vector<Note>> &clips,
                                              const std::map<int, long long> &clip_len, const long long *row_len) {
    std::vector<Note> out;
    long long base = 0;
    for (int i = 0; i < c.n; i++) {
        const int r = c.st[i].row;
        const long long span = std::max(BAR, row_len[r]) * c.st[i].rep;
        auto it = clips.find(r);
        auto lt = clip_len.find(r);
        if (it != clips.end() && lt != clip_len.end() && lt->second > 0)
            for (long long k = 0; k * lt->second < span; k++)
                for (const Note &n : it->second) {
                    if (n.tick < 0 || n.tick >= lt->second) continue;   /* notes past the clip's end don't play */
                    const long long t = k * lt->second + n.tick;
                    if (t < span) out.push_back({base + t, std::min(n.len, span - t), n.note, n.vel, n.prob});
                }
        base += span;
    }
    std::sort(out.begin(), out.end(), [](const Note &a, const Note &b) { return a.tick != b.tick ? a.tick < b.tick : a.note < b.note; });
    return out;
}

/* ---- the worker ---------------------------------------------------------------------------------------- */
struct RowInfo { std::string name; long long len = 0; int clips = 0; };
struct View {
    bool run = false, busy = false;
    int step = 0, done = 0, pending = -1;
    long long tick = 0, len = 0;
    std::string status;
    unsigned rev = 0;
    RowInfo rows[MAXROW + 1];
    bool info = false;
};

class Runner {
public:
    Runner() { thr_ = std::thread([this] { loop(); }); }
    ~Runner() {
        { std::lock_guard<std::mutex> lk(mx_); quit_ = true; }
        cv_.notify_all();
        if (thr_.joinable()) thr_.join();
    }
    Runner(const Runner &) = delete;
    Runner &operator=(const Runner &) = delete;

    void set_config(const Config &c) { std::lock_guard<std::mutex> lk(mx_); cfg_ = c; rev_++; }
    Config config() const { std::lock_guard<std::mutex> lk(mx_); return cfg_; }
    void start(int from = 0) { push({START, from}); }
    void stop() { push({STOP, 0}); }
    void next() { push({NEXT, 0}); }
    void toggle() { push({TOGGLE, 0}); }
    void arrange() { push({ARR, 0}); }
    void refresh() { push({INFO, 0}); }
    bool running() const { return running_.load(); }
    View view() const { std::lock_guard<std::mutex> lk(mx_); View v = view_; v.rev = rev_; return v; }
    unsigned rev() const { std::lock_guard<std::mutex> lk(mx_); return rev_; }

private:
    enum Kind { START, STOP, NEXT, TOGGLE, ARR, INFO };
    struct Cmd { Kind k; int arg; };
    void push(Cmd c) { { std::lock_guard<std::mutex> lk(mx_); q_.push_back(c); } cv_.notify_all(); }
    void publish(const std::string &status, bool busy = false) {
        std::lock_guard<std::mutex> lk(mx_);
        view_.run = tr_.run; view_.step = tr_.idx; view_.done = tr_.done; view_.pending = tr_.pending;
        view_.tick = tr_.tick; view_.len = tr_.L; view_.busy = busy;
        if (view_.status != status) { view_.status = status; rev_++; }
        running_.store(tr_.run);
    }
    void bump() { std::lock_guard<std::mutex> lk(mx_); rev_++; }

    bool connect(bridge::Hello *h, std::string *err) {
        if (!c_.is_open() && !c_.open()) { *err = "Clip Bridge nicht installiert"; return false; }
        std::string r;
        if (!c_.call("HELLO", &r)) { *err = "keine Antwort"; return false; }
        *h = bridge::parse_hello(r);
        if (!h->ok) { *err = r; return false; }
        if (!h->ready) { *err = "kein Projekt geladen"; return false; }
        return true;
    }
    std::string ep(unsigned e) { char b[32]; std::snprintf(b, sizeof b, " if_epoch=%u", e); return b; }

    bool info(std::string *err) {
        bridge::Hello h;
        if (!connect(&h, err)) return false;
        std::vector<std::string> ls;
        RowInfo rows[MAXROW + 1];
        if (c_.call_list("SCENES", &ls, err))
            for (auto &l : ls) {
                const int r = (int)bridge::ifield(l, "row", -1);
                if (r >= 1 && r <= MAXROW) bridge::field(l, "name", &rows[r].name);
            }
        if (!c_.call_list("LIST", &ls, err)) return false;
        for (auto &l : ls) {
            const int r = (int)bridge::ifield(l, "row", -1);
            if (r < 1 || r > MAXROW) continue;
            rows[r].len = std::max(rows[r].len, bridge::ifield(l, "len", 0));
            rows[r].clips++;
        }
        std::lock_guard<std::mutex> lk(mx_);
        for (int r = 0; r <= MAXROW; r++) view_.rows[r] = rows[r];
        view_.info = true;
        rev_++;
        return true;
    }

    bool launch(const chain::Action &a, unsigned epoch, std::string *err) {
        if (a.k == Action::NONE) return true;
        std::string r, cmd = a.k == Action::LAUNCH ? "LAUNCH " + std::to_string(a.row) : std::string("STOP_ALL");
        if (!c_.call(cmd + ep(epoch), &r) || !bridge::ok(r)) { *err = (a.k == Action::LAUNCH ? "Szene " + std::to_string(a.row) + ": " : "") + r; return false; }
        return true;
    }

    bool poll(Snapshot *s, std::string *err) {
        std::vector<std::string> ls;
        if (!c_.call_list("POS", &ls, err)) return false;
        s->clips.clear();
        for (auto &l : ls) {
            if (!l.compare(0, 9, "TRANSPORT")) s->playing = bridge::ifield(l, "playing", 0) != 0;
            else if (!l.compare(0, 4, "CLIP")) {
                PosClip c;
                c.col = (int)bridge::ifield(l, "col", -1); c.row = (int)bridge::ifield(l, "row", -1);
                c.state = (int)bridge::ifield(l, "state", 0); c.tick = bridge::ifield(l, "tick", 0); c.len = bridge::ifield(l, "len", 0);
                if (c.row >= 1) s->clips.push_back(c);
            }
        }
        return true;
    }

    bool arr(std::string *msg) {
        bridge::Hello h;
        if (!connect(&h, msg)) return false;
        const Config cfg = config();
        if (cfg.n <= 0) { *msg = "Kette ist leer"; return false; }
        std::vector<std::string> ls, tl;
        if (!c_.call_list("TRACKS", &tl, msg) || !c_.call_list("LIST", &ls, msg)) return false;
        long long row_len[MAXROW + 1] = {0}, seq_len = 0;
        std::map<int, std::map<int, long long>> clen;   /* col -> row -> clip length */
        std::map<int, std::map<int, int>> cnotes;
        for (auto &l : ls) {
            const int c = (int)bridge::ifield(l, "col", -1), r = (int)bridge::ifield(l, "row", -1);
            const long long len = bridge::ifield(l, "len", 0);
            if (r == 0) { seq_len = std::max(seq_len, len); continue; }
            if (r < 1 || r > MAXROW) continue;
            row_len[r] = std::max(row_len[r], len);
            clen[c][r] = len;
            cnotes[c][r] = (int)bridge::ifield(l, "notes", 0);
        }
        std::vector<std::string> pl;
        if (c_.call_list("POS", &pl, msg))
            for (auto &l : pl) if (!l.compare(0, 9, "TRANSPORT")) seq_len = std::max(seq_len, bridge::ifield(l, "seq_len", 0));
        for (int i = 0; i < cfg.n; i++)
            if (!row_len[cfg.st[i].row]) { *msg = "Szene " + std::to_string(cfg.st[i].row) + " ist leer"; return false; }
        const long long total = cfg.total(row_len);
        if (seq_len > 0 && total > seq_len) {
            char b[120];
            std::snprintf(b, sizeof b, "Sequenz zu kurz: Kette braucht %lld Takte, Sequenz hat %lld", (total + BAR - 1) / BAR, seq_len / BAR);
            *msg = b;
            return false;
        }
        int tracks = 0, notes = 0;
        for (auto &t : tl) {
            const int col = (int)bridge::ifield(t, "col", -1);
            std::string type;
            bridge::field(t, "type", &type);
            if (col < 0 || type == "audio" || !clen.count(col)) continue;
            std::map<int, std::vector<Note>> clips;
            std::map<int, long long> clip_len;
            bool any = false;
            for (int i = 0; i < cfg.n; i++) {
                const int r = cfg.st[i].row;
                if (clips.count(r) || !clen[col].count(r)) continue;
                any = true;
                clip_len[r] = clen[col][r];
                std::vector<Note> &v = clips[r];
                if (cnotes[col][r] <= 0) continue;
                std::vector<std::string> nl;
                if (!c_.call_list("READ " + std::to_string(col) + " " + std::to_string(r), &nl, msg)) return false;
                for (auto &x : nl)
                    v.push_back({bridge::ifield(x, "tick", 0), bridge::ifield(x, "len", 1), (int)bridge::ifield(x, "note", 60),
                                 (int)bridge::ifield(x, "vel", 100), (int)bridge::ifield(x, "prob", 100)});
            }
            if (!any) continue;
            const std::vector<Note> out = arrange_track(cfg, clips, clip_len, row_len);
            const size_t CH = 512, first = std::min(out.size(), CH);
            char b[160];
            std::snprintf(b, sizeof b, "REPLACE %d 0 -1 0 %lld %zu%s\n", col, total, first, ep(h.epoch).c_str());
            std::string m = b, r;
            auto line = [&](const Note &n) {
                std::snprintf(b, sizeof b, "%d %lld %d %lld %d\n", n.note, n.tick, std::max(1, std::min(127, n.vel)), std::max(1LL, n.len),
                              std::max(0, std::min(100, n.prob)));
                m += b;
            };
            for (size_t i = 0; i < first; i++) line(out[i]);
            if (!c_.write_all(m) || !c_.read_line(&r) || !bridge::ok(r)) { *msg = "Spur " + std::to_string(col + 1) + ": " + r; return false; }
            for (size_t at = first; at < out.size(); at += CH) {
                const size_t k = std::min(CH, out.size() - at);
                std::snprintf(b, sizeof b, "WRITE_BATCH %d 0 %zu%s\n", col, k, ep(h.epoch).c_str());
                m = b;
                for (size_t i = at; i < at + k; i++) line(out[i]);
                if (!c_.write_all(m) || !c_.read_line(&r) || !bridge::ok(r)) { *msg = "Spur " + std::to_string(col + 1) + ": " + r; return false; }
            }
            tracks++;
            notes += (int)out.size();
        }
        char b[120];
        std::snprintf(b, sizeof b, "ARR: %d Spuren, %d Noten, %lld Takte", tracks, notes, total / BAR);
        *msg = b;
        return true;
    }

    void loop() {
        unsigned epoch = 0;
        for (;;) {
            Cmd c{INFO, -1};
            bool have = false;
            {
                std::unique_lock<std::mutex> lk(mx_);
                if (q_.empty()) cv_.wait_for(lk, std::chrono::milliseconds(tr_.run ? 40 : 1000), [this] { return quit_ || !q_.empty(); });
                if (quit_) return;
                if (!q_.empty()) { c = q_.front(); q_.pop_front(); have = true; }
            }
            std::string err;
            if (have) {
                if (c.k == TOGGLE) c = {tr_.run ? STOP : START, 0};
                if (c.k == STOP) { tr_.stop(); publish(tr_.msg); continue; }
                if (c.k == INFO) { publish(info(&err) ? tr_.msg : "Fehler: " + err); continue; }
                if (c.k == ARR) {
                    if (tr_.run) { publish("ARR geht nur bei gestoppter Kette"); continue; }
                    publish("ARR: schreibt ...", true);
                    std::string m;
                    const bool ok = arr(&m);
                    publish(ok ? m : "ARR: " + m);
                    continue;
                }
                bridge::Hello h;
                if (!connect(&h, &err)) { tr_.stop(); publish("Fehler: " + err); continue; }
                if (!h.launch) { tr_.stop(); publish("Fehler: Clip Bridge ohne LAUNCH (ab 1.3.1)"); continue; }
                epoch = h.epoch;
                if (c.k == START) {
                    info(&err);
                    const Action a = tr_.begin(config(), c.arg);
                    if (!launch(a, epoch, &err)) tr_.stop(("Fehler: " + err).c_str());
                } else if (c.k == NEXT) {
                    if (!launch(tr_.skip(), epoch, &err)) tr_.stop(("Fehler: " + err).c_str());
                }
                publish(tr_.msg);
                continue;
            }
            if (!tr_.run) continue;
            Snapshot s;
            if (!poll(&s, &err)) { tr_.stop(("Fehler: " + err).c_str()); publish(tr_.msg); continue; }
            const Action a = tr_.feed(s);
            if (!launch(a, epoch, &err)) tr_.stop(("Fehler: " + err).c_str());
            publish(tr_.msg);
        }
    }

    mutable std::mutex mx_;
    std::condition_variable cv_;
    std::deque<Cmd> q_;
    bool quit_ = false;
    Config cfg_;
    Tracker tr_;   /* worker thread only */
    bridge::Conn c_;
    View view_;
    unsigned rev_ = 1;
    std::atomic<bool> running_{false};
    std::thread thr_;
};

}   // namespace chain
