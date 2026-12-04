/* =============================================================================
 * matrix_web.h - the iPad/phone grid of Matrix on the shared Force hub (forcehub.h).
 *
 *   GET /  /info  /app          hub, tile info, the grid page (matrix_page.h) - from forcehub.h
 *   GET /state?p=N              everything the page draws for pattern N (kit, steps, patterns, presets)
 *   GET /pos                    transport only (rev, running, playing/queued pattern, track positions);
 *                               the page polls it ~10x a second and refetches /state when rev changes
 *   GET /step?p&t&s[&v][&prob][&rat]   set one step (v 0 = off)
 *   GET /len?p&t&len            track length 1..64 (t=-1: all tracks)
 *   GET /track?t[&note][&ch][&name][&mute][&solo]   kit (t=-1 with mute/solo: all tracks)
 *   GET /learn?t                NOTE LEARN for track t (-1 cancels)
 *   GET /hit?t                  audition the track's note
 *   GET /pat?play=N | clear=N | clearall=1 | copy=A&to=B | p=N&name=X
 *   GET /edit?op=clear|rot|repeat&p&t[&d][&n]
 *   GET /glob?[swing][gate][tv][cc]
 *   GET /notes?map=0|1          note map 36..51 / GM
 *   GET /preset?load=N | save=N[&name=X]   (N 1-based)
 *   GET /chain[?set=1x4.2x2&end=0|1|2][&go=start[&from=i]|stop|next|arr|info]
 *                               scene chain (clipchain.h): config, live state, scene names and lengths
 * Every edit answers {"ok":true,"rev":R}. The engine is only touched with the plugin's mutex held.
 * ========================================================================== */
#ifndef MATRIX_WEB_H
#define MATRIX_WEB_H
#include <functional>
#include <mutex>
#include "forcehub.h"
#include "matrix_core.h"
#include "seqhub.h"
#include "clipchain.h"

namespace mweb {

using forcehub::js;

struct Hooks {
    mtx::Engine *e = nullptr;
    std::mutex *mu = nullptr;
    std::function<std::string()> presets;            /* JSON array of the 32 preset names (own lock) */
    std::function<int()> preset_cur;
    std::function<bool(int)> preset_load;            /* 0-based; lock themselves */
    std::function<bool(int, const std::string &)> preset_save;
    std::function<void(int)> hit;                    /* audition track t */
    std::function<void()> changed;                   /* after an edit: tell the host / redraw */
    const SeqHubReader *hub = nullptr;               /* the other sequencers (seqhub.h), display only */
    chain::Runner *chain = nullptr;                  /* scene chain (own lock, own thread) */
};

/* /chain: {"rev","run","busy","step","done","pending","tick","len","status","end","steps":[[row,rep],..],
   "info":bool,"rows":[{"n","len","clips"} x 9 (index = row)]} */
static inline std::string chain_json(chain::Runner *r) {
    const chain::View v = r->view();
    const chain::Config c = r->config();
    char b[200];
    std::snprintf(b, sizeof b, "{\"rev\":%u,\"run\":%s,\"busy\":%s,\"step\":%d,\"done\":%d,\"pending\":%d,\"tick\":%lld,\"len\":%lld,\"end\":%d,\"info\":%s,\"status\":",
                  v.rev, v.run ? "true" : "false", v.busy ? "true" : "false", v.step, v.done, v.pending, v.tick, v.len, c.end,
                  v.info ? "true" : "false");
    std::string j = b + js(v.status) + ",\"steps\":[";
    for (int i = 0; i < c.n; i++) { std::snprintf(b, sizeof b, "%s[%d,%d]", i ? "," : "", c.st[i].row, c.st[i].rep); j += b; }
    j += "],\"rows\":[";
    for (int i = 0; i <= chain::MAXROW; i++) {
        std::snprintf(b, sizeof b, "%s{\"len\":%lld,\"clips\":%d,\"n\":", i ? "," : "", v.rows[i].len, v.rows[i].clips);
        j += b + js(v.rows[i].name) + "}";
    }
    return j + "]}";
}


static inline void hex2(std::string &o, int v) {
    static const char H[] = "0123456789abcdef";
    o += H[(v >> 4) & 15];
    o += H[v & 15];
}

/* /hub: every live sequencer in the hub. {"src":[{"slot","name","kind":"drum"|"mono","rgb","run","bpm",
   "lanes":[{"n","len","pos","mute","note","ch","v":hex of len velocities}], mono also "notes","lvl"}]} */
static inline std::string hub_name(const char *p, int n) {
    std::string o;
    for (int i = 0; i < n && p[i]; i++) { const char ch = p[i]; o += (ch >= 32 && ch < 127 && ch != '"' && ch != '\\') ? ch : '_'; }
    return o;
}
static inline std::string hub_json(const SeqHubReader *r) {
    std::string j = "{\"src\":[";
    bool first = true;
    for (int i = 0; r && i < SEQHUB_SLOTS; i++) {
        SeqHubData dd;
        if (!r->read(i, dd)) continue;
        if (!first) j += ',';
        first = false;
        char b[160];
        std::snprintf(b, sizeof b, "{\"slot\":%d,\"name\":\"%s\",\"kind\":\"%s\",\"rgb\":\"#", i, hub_name(dd.name, 16).c_str(),
                      dd.kind == SEQHUB_MONO ? "mono" : "drum");
        j += b;
        for (int k = 0; k < 3; k++) hex2(j, std::min(255, dd.rgb[k] * 2));
        std::snprintf(b, sizeof b, "\",\"run\":%d,\"bpm\":%.1f,\"lanes\":[", dd.running ? 1 : 0, (double)dd.bpm);
        j += b;
        const int nl = std::min((int)dd.nlanes, SEQHUB_LANES);
        for (int l = 0; l < nl; l++) {
            const SeqHubLane &ln = dd.lane[l];
            const int len = std::max(1, std::min((int)ln.len, SEQHUB_STEPS));
            std::snprintf(b, sizeof b, "%s{\"n\":\"%s\",\"len\":%d,\"pos\":%d,\"mute\":%d,\"note\":%d,\"ch\":%d,\"v\":\"", l ? "," : "",
                          hub_name(ln.name, 8).c_str(), len, (int)ln.pos, ln.mute ? 1 : 0, (int)ln.note, (int)ln.ch);
            j += b;
            for (int s = 0; s < len; s++) hex2(j, dd.vel[l][s]);
            j += "\"}";
        }
        j += ']';
        if (dd.kind == SEQHUB_MONO && nl > 0) {
            const int len = std::max(1, std::min((int)dd.lane[0].len, SEQHUB_STEPS));
            j += ",\"notes\":\"";
            for (int s = 0; s < len; s++) hex2(j, dd.note[0][s]);
            j += "\",\"lvl\":\"";
            for (int s = 0; s < len; s++) hex2(j, dd.aux[1][s]);
            j += '"';
        }
        j += '}';
    }
    return j + "]}";
}

/* caller holds the mutex */
static inline std::string state_json(const mtx::Engine &e, int p) {
    using namespace mtx;
    p = clampi(p, 0, NPAT - 1);
    const Pattern &P = e.pat[p];
    std::string j;
    char b[200];
    std::snprintf(b, sizeof b, "{\"rev\":%u,\"p\":%d,\"play\":%d,\"queued\":%d,\"run\":%s,\"step\":%lld,\"swing\":%d,\"gate\":%d,"
                  "\"tv\":%d,\"cc\":%d,\"learn\":%d,\"sel\":%d,\"tracks\":[",
                  e.rev, p, e.play, e.queued, e.running ? "true" : "false", e.step, e.swing, e.gate, e.tap_vel, e.ctl_ch, e.learn, e.sel);
    j = b;
    for (int t = 0; t < NTRK; t++) {
        std::snprintf(b, sizeof b, "%s{\"note\":%d,\"ch\":%d,\"m\":%d,\"s\":%d,\"n\":", t ? "," : "", e.trk[t].note, e.trk[t].ch + 1,
                      e.trk[t].mute, e.trk[t].solo);
        j += b;
        j += js(e.trk[t].name) + "}";
    }
    j += "],\"pats\":[";
    for (int q = 0; q < NPAT; q++) {
        j += q ? "," : "";
        j += "{\"n\":" + js(e.pat[q].name) + (e.pat[q].used() ? ",\"u\":1}" : ",\"u\":0}");
    }
    j += "],\"len\":[";
    for (int t = 0; t < NTRK; t++) { std::snprintf(b, sizeof b, "%s%d", t ? "," : "", P.len[t]); j += b; }
    std::string vel = "],\"vel\":[", prob = "],\"prob\":[", rat = "],\"rat\":[";
    for (int t = 0; t < NTRK; t++) {
        const char *sep = t ? "," : "";
        vel += sep; prob += sep; rat += sep;
        vel += '"'; prob += '"'; rat += '"';
        for (int i = 0; i < NSTEP; i++) {
            hex2(vel, P.s[t][i].vel);
            hex2(prob, P.s[t][i].prob);
            rat += (char)('0' + P.s[t][i].rat);
        }
        vel += '"'; prob += '"'; rat += '"';
    }
    j += vel + prob + rat + "]}";
    return j;
}
static inline std::string pos_json(const mtx::Engine &e) {
    char b[320];
    int k = std::snprintf(b, sizeof b, "{\"rev\":%u,\"run\":%s,\"play\":%d,\"queued\":%d,\"step\":%lld,\"pos\":[", e.rev,
                          e.running ? "true" : "false", e.play, e.queued, e.step);
    for (int t = 0; t < mtx::NTRK && k < (int)sizeof b - 8; t++) k += std::snprintf(b + k, sizeof b - k, "%s%d", t ? "," : "", e.pos[t]);
    std::snprintf(b + k, sizeof b - k, "]}");
    return b;
}

static inline int route(const Hooks &h, int c, const forcehub::Request &r) {
    using namespace forcehub;
    mtx::Engine &e = *h.e;
    auto done = [&](bool ok_) {
        char b[48];
        uint32_t rv;
        { std::lock_guard<std::mutex> lk(*h.mu); rv = e.rev; }
        std::snprintf(b, sizeof b, "{\"ok\":%s,\"rev\":%u}", ok_ ? "true" : "false", rv);
        if (ok_ && h.changed) h.changed();
        ok_json(c, b);
        return DONE;
    };
    const int p = r.num("p", -1), t = r.num("t", -1), s = r.num("s", -1);
    if (r.route == "/state") {
        std::string j;
        { std::lock_guard<std::mutex> lk(*h.mu); j = state_json(e, p < 0 ? e.play : p); }
        j.pop_back();   /* add the presets (their own lock) */
        char b[48];
        std::snprintf(b, sizeof b, ",\"preset\":%d,\"presets\":", h.preset_cur ? h.preset_cur() + 1 : 1);
        j += b + (h.presets ? h.presets() : std::string("[]")) + "}";
        ok_json(c, j);
        return DONE;
    }
    if (r.route == "/pos") {
        std::string j;
        { std::lock_guard<std::mutex> lk(*h.mu); j = pos_json(e); }
        ok_json(c, j);
        return DONE;
    }
    if (r.route == "/step") {
        {
            std::lock_guard<std::mutex> lk(*h.mu);
            if (!e.ok(p, t, s)) { bad(c, "p 0..15, t 0..15, s 0..63"); return DONE; }
            if (!r.has("v") && !r.has("prob") && !r.has("rat")) e.toggle(p, t, s);
            else e.set_step(p, t, s, r.has("v") ? r.num("v") : -1, r.has("prob") ? r.num("prob") : -1, r.has("rat") ? r.num("rat") : -1);
        }
        return done(true);
    }
    if (r.route == "/len") {
        {
            std::lock_guard<std::mutex> lk(*h.mu);
            if (p < 0 || p >= mtx::NPAT) { bad(c, "p 0..15"); return DONE; }
            if (t < 0) e.set_len_all(p, r.num("len", 16)); else e.set_len(p, t, r.num("len", 16));
        }
        return done(true);
    }
    if (r.route == "/track") {
        {
            std::lock_guard<std::mutex> lk(*h.mu);
            if (t < -1 || t >= mtx::NTRK) { bad(c, "t 0..15"); return DONE; }
            for (int k = (t < 0 ? 0 : t); k <= (t < 0 ? mtx::NTRK - 1 : t); k++) {
                if (r.has("mute")) e.set_mute(k, r.num("mute"));
                if (r.has("solo")) e.set_solo(k, r.num("solo"));
            }
            if (t >= 0) {
                if (r.has("note")) e.set_note(t, r.num("note"));
                if (r.has("ch")) e.set_ch(t, r.num("ch") - 1);
                if (r.has("name")) e.set_track_name(t, r.arg("name"));
                e.sel = t;
            }
        }
        return done(true);
    }
    if (r.route == "/learn") {
        { std::lock_guard<std::mutex> lk(*h.mu); e.learn = (t >= 0 && t < mtx::NTRK) ? t : -1; if (t >= 0 && t < mtx::NTRK) e.sel = t; e.touch(); }
        return done(true);
    }
    if (r.route == "/hit") {
        if (t < 0 || t >= mtx::NTRK) { bad(c, "t 0..15"); return DONE; }
        if (h.hit) h.hit(t);
        return done(true);
    }
    if (r.route == "/pat") {
        {
            std::lock_guard<std::mutex> lk(*h.mu);
            if (r.has("play")) e.select_play(r.num("play"));
            else if (r.has("clearall")) { e.all_off(); for (int q = 0; q < mtx::NPAT; q++) e.clear_pattern(q); }
            else if (r.has("clear")) { const int q = r.num("clear"); if (q == e.play) e.all_off(); e.clear_pattern(q); }
            else if (r.has("copy")) e.copy_pattern(r.num("copy"), r.num("to", -1));
            else if (r.has("name")) e.set_pattern_name(p, r.arg("name"));
            else { bad(c, "play, clear, copy or name"); return DONE; }
        }
        return done(true);
    }
    if (r.route == "/edit") {
        {
            std::lock_guard<std::mutex> lk(*h.mu);
            const std::string op = r.arg("op");
            if (!e.ok(p, t)) { bad(c, "p, t"); return DONE; }
            if (op == "clear") e.clear_track(p, t);
            else if (op == "rot") e.rotate(p, t, r.num("d", 1));
            else if (op == "repeat") e.fill_repeat(p, t, r.num("n", 16));
            else { bad(c, "op clear|rot|repeat"); return DONE; }
        }
        return done(true);
    }
    if (r.route == "/glob") {
        {
            std::lock_guard<std::mutex> lk(*h.mu);
            if (r.has("swing")) e.swing = mtx::clampi(r.num("swing"), 50, 75);
            if (r.has("gate")) e.gate = mtx::clampi(r.num("gate"), 5, 95);
            if (r.has("tv")) e.tap_vel = mtx::clampi(r.num("tv"), 1, 127);
            if (r.has("cc")) e.ctl_ch = mtx::clampi(r.num("cc"), 0, 16);
            e.touch();
        }
        return done(true);
    }
    if (r.route == "/chain") {
        if (!h.chain) { bad(c, "no chain"); return DONE; }
        if (r.has("set")) {
            chain::Config cc;
            cc.parse(r.arg("set"));
            cc.end = r.has("end") ? mtx::clampi(r.num("end"), 0, 2) : h.chain->config().end;
            h.chain->set_config(cc);
            if (h.changed) h.changed();
        } else if (r.has("end")) {
            chain::Config cc = h.chain->config();
            cc.end = mtx::clampi(r.num("end"), 0, 2);
            h.chain->set_config(cc);
        }
        const std::string go = r.arg("go");
        if (go == "start") h.chain->start(r.num("from", 0));
        else if (go == "stop") h.chain->stop();
        else if (go == "next") h.chain->next();
        else if (go == "arr") h.chain->arrange();
        else if (go == "info") h.chain->refresh();
        ok_json(c, chain_json(h.chain));
        return DONE;
    }
    if (r.route == "/hub") {
        ok_json(c, hub_json(h.hub));
        return DONE;
    }
    if (r.route == "/notes") {
        { std::lock_guard<std::mutex> lk(*h.mu); e.note_map(r.num("map")); }
        return done(true);
    }
    if (r.route == "/preset") {
        bool ok_ = false;
        if (r.has("load") && h.preset_load) ok_ = h.preset_load(r.num("load") - 1);
        else if (r.has("save") && h.preset_save) ok_ = h.preset_save(r.num("save") - 1, r.arg("name"));
        else { bad(c, "load or save"); return DONE; }
        return done(ok_);
    }
    return NOT_MINE;
}

}   // namespace mweb
#endif
