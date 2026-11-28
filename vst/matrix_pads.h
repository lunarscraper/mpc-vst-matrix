/* =============================================================================
 * matrix_pads.h - Matrix on the Force's own pads (8 x 8) through mpc-addin-surface (forcepads.h).
 * No threads, no I/O: matrix_vst.cpp feeds it the addin's events and copies the picture out.
 *
 *   PADS     8 tracks x 8 steps of the playing pattern: row = track (bank 1-8 or 9-16), column =
 *            step of the page (steps 1-8, 9-16, ... 57-64). A pad toggles its step (TAP VELOCITY).
 *            Colours: each track its own; a step on = bright (velocity), off = dim, beyond the
 *            track's length = dark, the playhead = white, a muted track = grey.
 *   LAUNCH   1 tracks 1-8, 2 tracks 9-16, 3 FOLLOW on/off (the page runs with the playhead),
 *            4 / 5 page back / forward, 6 / 7 pattern back / forward (on the next bar while
 *            playing), 8 held: a pad mutes / unmutes its row's track.
 * ========================================================================== */
#ifndef MATRIX_PADS_H
#define MATRIX_PADS_H
#include "forcepads.h"
#include "matrix_core.h"

namespace mtx {

static const uint8_t TRACK_RGB[NTRK][3] = {
    {127, 10, 0},  {127, 60, 0},  {120, 110, 0}, {40, 127, 0},  {0, 127, 50},  {0, 110, 127}, {0, 40, 127}, {70, 0, 127},
    {127, 0, 90},  {127, 30, 30}, {127, 90, 20}, {90, 127, 40}, {20, 127, 100}, {40, 80, 127}, {90, 60, 127}, {127, 50, 110}};

struct PadView {
    int bank = 0, page = 0;
    bool follow = true, mute_held = false;

    static int max_len(const Engine &e) {
        int m = 1;
        for (int t = 0; t < NTRK; t++) m = std::max(m, clampi(e.pat[e.play].len[t], 1, NSTEP));
        return m;
    }
    static int pages(const Engine &e) { return (max_len(e) + 7) / 8; }

    /* one event from the addin; caller holds the engine's lock */
    void apply(Engine &e, const forcepads_ev &ev) {
        const int P = pages(e);
        if (ev.kind == FP_PAD_ON && ev.idx < 64) {
            const int t = bank * 8 + ev.idx / 8, i = page * 8 + ev.idx % 8;
            if (mute_held) { e.set_mute(t, !e.trk[t].mute); return; }
            if (i < clampi(e.pat[e.play].len[t], 1, NSTEP)) e.toggle(e.play, t, i);
        } else if (ev.kind == FP_LAUNCH_ON) {
            const int cur = e.queued >= 0 ? e.queued : e.play;
            switch (ev.idx) {
            case 0: bank = 0; break;
            case 1: bank = 1; break;
            case 2: follow = !follow; break;
            case 3: follow = false; page = std::max(0, page - 1); break;
            case 4: follow = false; page = std::min(P - 1, page + 1); break;
            case 5: e.select_play((cur + NPAT - 1) % NPAT); break;
            case 6: e.select_play((cur + 1) % NPAT); break;
            case 7: mute_held = true; break;
            }
        } else if (ev.kind == FP_LAUNCH_OFF && ev.idx == 7) mute_held = false;
    }

    /* the picture; caller holds the engine's lock */
    void render(const Engine &e, uint8_t rgb[64][3], uint8_t launch[8]) {
        const int P = pages(e), L = max_len(e);
        if (follow && e.running && e.step >= 0) page = (int)((e.step % L) / 8);
        page = clampi(page, 0, P - 1);
        const Pattern &pt = e.pat[e.play];
        for (int r = 0; r < 8; r++) {
            const int t = bank * 8 + r, len = clampi(pt.len[t], 1, NSTEP);
            const bool muted = !e.audible(t);
            for (int c = 0; c < 8; c++) {
                uint8_t *o = rgb[r * 8 + c];
                const int i = page * 8 + c;
                if (i >= len) { o[0] = o[1] = o[2] = 0; continue; }
                const int vel = pt.s[t][i].vel;
                if (e.running && e.step >= 0 && e.pos[t] == i) { o[0] = o[1] = o[2] = (uint8_t)(vel ? 127 : 30); continue; }
                if (muted) { o[0] = o[1] = o[2] = (uint8_t)(vel ? 24 : 3); continue; }
                const int num = vel ? 45 + 82 * vel / 127 : 9;   /* on: 45..127 % of the colour, off: dim */
                for (int k = 0; k < 3; k++) o[k] = (uint8_t)(TRACK_RGB[t][k] * num / 127);
            }
        }
        launch[0] = bank == 0 ? FP_LIGHT_ON : FP_LIGHT_DIM;
        launch[1] = bank == 1 ? FP_LIGHT_ON : FP_LIGHT_DIM;
        launch[2] = follow ? FP_LIGHT_ON : FP_LIGHT_DIM;
        launch[3] = page > 0 ? FP_LIGHT_DIM : FP_LIGHT_OFF;
        launch[4] = page < P - 1 ? FP_LIGHT_DIM : FP_LIGHT_OFF;
        launch[5] = launch[6] = FP_LIGHT_DIM;
        launch[7] = mute_held ? FP_LIGHT_ON : FP_LIGHT_DIM;
    }
};

}   // namespace mtx
#endif
