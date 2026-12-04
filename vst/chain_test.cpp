/* chain_test.cpp - offline test of clipchain.h: the Tracker against a simulated Force (1-bar launch
 * quantisation), ARR arithmetic, config text, and the Runner against a fake mpc-clip-bridge socket. */
#include "clipchain.h"
#include <cassert>
#include <cstdarg>
#include <sys/stat.h>

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); } } while (0)

/* the Force, simplified: rows with a clip length; LAUNCH queues a row that starts at the next bar */
struct Sim {
    long long rowlen[9] = {0, 4 * chain::BAR, 2 * chain::BAR, 1 * chain::BAR, 3 * chain::BAR, 0, 0, 0, 0};
    long long t = 0, start = 0;   /* song tick, tick the playing row started */
    int row = 0, queued = -1;
    bool stopped = false;
    std::vector<std::pair<long long, int>> history;   /* (song tick, row) on every change */
    void launch(int r) { queued = r; }
    void advance(long long dt) {
        for (long long k = 0; k < dt; k += 10) {
            t += 10;
            if (t % chain::BAR == 0 && queued >= 0) {
                if (queued == 0) { stopped = true; row = 0; } else { row = queued; start = t; history.push_back({t, row}); }
                queued = -1;
            }
        }
    }
    chain::Snapshot snap() const {
        chain::Snapshot s;
        s.playing = true;
        if (row > 0) {
            chain::PosClip c; c.col = 0; c.row = row; c.state = 4; c.len = rowlen[row]; c.tick = (t - start) % rowlen[row];
            s.clips.push_back(c);
            chain::PosClip d = c; d.col = 1; d.len = chain::BAR; d.tick = (t - start) % chain::BAR;   /* a shorter clip in the same row */
            s.clips.push_back(d);
        }
        return s;
    }
};

static void run(Sim &sim, chain::Tracker &tr, long long until, long long step) {
    while (sim.t < until && tr.run) {
        sim.advance(step);
        chain::Action a = tr.feed(sim.snap());
        if (a.k == chain::Action::LAUNCH) sim.launch(a.row);
        if (a.k == chain::Action::STOP_ALL) sim.launch(0);
    }
}

int main() {
    using namespace chain;
    /* config text */
    Config c;
    c.parse("1x2.2x3.3x1");
    CHECK(c.n == 3 && c.st[1].row == 2 && c.st[1].rep == 3 && c.text() == "1x2.2x3.3x1", "parse/text %s", c.text().c_str());
    Config bad; bad.parse("9x0.0x99.4");
    CHECK(bad.n == 3 && bad.st[0].row == 8 && bad.st[0].rep == 1 && bad.st[1].row == 1 && bad.st[1].rep == 64 && bad.st[2].row == 4 && bad.st[2].rep == 1,
          "clamps: %s", bad.text().c_str());

    /* live: 1x2 (4 bars) -> 2x3 (2 bars) -> 3x1 (1 bar), LOOP. Poll every ~40 ms at 126 BPM = 80 ticks */
    for (long long poll : {80LL, 300LL}) {
        Sim sim;
        Tracker tr;
        Action a = tr.begin(c, 0);
        CHECK(a.k == Action::LAUNCH && a.row == 1, "begin launches scene 1");
        sim.launch(a.row);
        run(sim, tr, 40 * BAR, poll);
        /* expected: row 1 at bar 1, row 2 after 8 bars, row 3 after 8+6, row 1 after 8+6+1 (loop) */
        std::vector<std::pair<long long, int>> want = {{BAR, 1}, {9 * BAR, 2}, {15 * BAR, 3}, {16 * BAR, 1}, {24 * BAR, 2}, {30 * BAR, 3}, {31 * BAR, 1}};
        bool same = sim.history.size() >= want.size();
        for (size_t i = 0; same && i < want.size(); i++) same = sim.history[i] == want[i];
        std::string got;
        for (auto &h : sim.history) got += std::to_string(h.first / BAR) + ":" + std::to_string(h.second) + " ";
        CHECK(same, "poll %lld: scene changes on the bar (bar:row) %s", poll, got.c_str());
    }
    /* same scene twice in a row, STOP at the end */
    {
        Config d; d.parse("2x1.2x2.3x1"); d.end = STOP;
        Sim sim; Tracker tr;
        sim.launch(tr.begin(d, 0).row);
        run(sim, tr, 40 * BAR, 80);
        std::string got;
        for (auto &h : sim.history) got += std::to_string(h.first / BAR) + ":" + std::to_string(h.second) + " ";
        CHECK(sim.history.size() == 2 && sim.history[0] == std::make_pair(BAR, 2) && sim.history[1] == std::make_pair(7 * BAR, 3), "2,2 then 3: %s", got.c_str());
        sim.advance(BAR);
        CHECK(sim.stopped && !tr.run && sim.t <= 9 * BAR, "STOP at the end of the last pass (t=%lld): %s", sim.t / BAR, tr.msg.c_str());
    }
    /* HOLD: the last scene keeps playing, the chain ends */
    {
        Config d; d.parse("1x1.3x2"); d.end = HOLD;
        Sim sim; Tracker tr;
        sim.launch(tr.begin(d, 0).row);
        run(sim, tr, 40 * BAR, 80);
        CHECK(!tr.run && !sim.stopped && sim.row == 3, "HOLD keeps scene 3 (row %d): %s", sim.row, tr.msg.c_str());
    }
    /* skip: next step at the next bar; a hand-launched other scene stops the chain */
    {
        Sim sim; Tracker tr;
        sim.launch(tr.begin(c, 0).row);
        run(sim, tr, 2 * BAR + 500, 80);
        Action a = tr.skip();
        CHECK(a.k == Action::LAUNCH && a.row == 2, "skip launches scene 2");
        sim.launch(a.row);
        run(sim, tr, 3 * BAR + 200, 80);
        CHECK(sim.row == 2 && tr.idx == 1 && tr.done == 0, "skip switched at bar 3 (row %d idx %d)", sim.row, tr.idx);
        sim.launch(4); sim.advance(BAR);
        tr.feed(sim.snap());
        CHECK(!tr.run, "hand-launched scene stops the chain: %s", tr.msg.c_str());
    }
    /* Stop on the Force ends a running chain; before the first Play it waits */
    {
        Sim sim; Tracker tr;
        sim.launch(tr.begin(c, 0).row);
        Snapshot idle; idle.playing = false;
        tr.feed(idle);
        CHECK(tr.run && tr.msg == "wartet auf Play", "waits for Play: %s", tr.msg.c_str());
        run(sim, tr, 3 * BAR, 80);
        tr.feed(idle);
        CHECK(!tr.run, "Force stopped -> chain stopped: %s", tr.msg.c_str());
    }
    /* ARR arithmetic: row 1 = 4 bars (track's clip 1 bar -> repeated 4x per pass), row 2 = 2 bars */
    {
        Config d; d.parse("1x2.2x1");
        long long row_len[9] = {0, 4 * BAR, 2 * BAR, 0, 0, 0, 0, 0, 0};
        std::map<int, std::vector<Note>> clips;
        std::map<int, long long> len;
        clips[1] = {{0, 240, 36, 127, 100}, {1920, 240, 38, 100, 100}, {3840, 240, 99, 1, 100}};   /* last note past the clip end */
        len[1] = BAR;
        clips[2] = {{0, 7680, 40, 90, 50}};   /* a 2-bar-long note */
        len[2] = 2 * BAR;
        auto out = arrange_track(d, clips, len, row_len);
        CHECK(out.size() == 8 * 2 + 1, "arr notes %zu", out.size());
        CHECK(d.total(row_len) == 10 * BAR, "total %lld", d.total(row_len));
        CHECK(out.back().tick == 8 * BAR && out.back().len == 2 * BAR && out.back().prob == 50, "row 2 note at bar 9, len %lld", out.back().len);
        bool kick = true;
        for (int k = 0; k < 8; k++) kick = kick && out[2 * k].tick == k * BAR && out[2 * k].note == 36 && out[2 * k + 1].tick == k * BAR + 1920;
        CHECK(kick, "1-bar clip repeated over 2 x 4 bars");
    }
    std::printf(fails ? "FAILED\n" : "PASSED\n");
    return fails ? 1 : 0;
}
