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
 *   HUB      (seqhub.h) pressing launch 2 again steps on through the other sequencers that publish
 *            to the hub (tracks 9-16 -> Euclidier -> DrumGen -> V-Filter -> ... -> tracks 9-16),
 *            display only: a drum sequencer shows lanes x steps in its own colour, a mono one
 *            (V-Filter) its notes as a piano roll over the 8 rows. Launch 3-5 work there too.
 * ========================================================================== */
#ifndef MATRIX_PADS_H
#define MATRIX_PADS_H
#include "forcepads.h"
#include "matrix_core.h"
#include "seqhub.h"

namespace mtx {

static const uint8_t TRACK_RGB[NTRK][3] = {
    {127, 10, 0},  {127, 60, 0},  {120, 110, 0}, {40, 127, 0},  {0, 127, 50},  {0, 110, 127}, {0, 40, 127}, {70, 0, 127},
    {127, 0, 90},  {127, 30, 30}, {127, 90, 20}, {90, 127, 40}, {20, 127, 100}, {40, 80, 127}, {90, 60, 127}, {127, 50, 110}};

struct PadView {
    int bank = 0, page = 0;
    bool follow = true, mute_held = false;
    int hub = -1;           /* hub slot shown instead of Matrix's own tracks, -1 = Matrix */

    static int hub_max_len(const SeqHubData &d) {
        int m = 1;
        for (int l = 0; l < d.nlanes && l < SEQHUB_LANES; l++) m = std::max(m, (int)d.lane[l].len);
        return std::min(m, SEQHUB_STEPS);
    }
    /* launch 2: tracks 9-16, then each hub source in turn (srcs: live slots, ascending), then 9-16 again */
    void next_bank(const int *srcs, int nsrc) {
        page = 0;
        if (hub < 0) {
            if (bank == 0) { bank = 1; return; }
            if (nsrc > 0) hub = srcs[0];
            return;
        }
        int i = 0;
        while (i < nsrc && srcs[i] != hub) i++;
        if (i + 1 < nsrc) hub = srcs[i + 1];
        else { hub = -1; bank = 1; }
    }
    /* the hub source vanished (plugin closed): back to Matrix's tracks 9-16 */
    void lost_hub() { if (hub >= 0) { hub = -1; bank = 1; page = 0; } }

    static int max_len(const Engine &e) {
        int m = 1;
        for (int t = 0; t < NTRK; t++) m = std::max(m, clampi(e.pat[e.play].len[t], 1, NSTEP));
        return m;
    }
    static int pages(const Engine &e) { return (max_len(e) + 7) / 8; }

    /* one event from the addin; caller holds the engine's lock. srcs/nsrc: the live hub slots, cur: the
       shown hub source (when hub >= 0) */
    void apply(Engine &e, const forcepads_ev &ev, const int *srcs = nullptr, int nsrc = 0, const SeqHubData *cur = nullptr) {
        if (ev.kind == FP_LAUNCH_ON && ev.idx == 1) { next_bank(srcs, nsrc); return; }
        if (ev.kind == FP_LAUNCH_ON && ev.idx == 0) { hub = -1; bank = 0; page = 0; return; }
        if (hub >= 0) {   /* display only: pages and follow, nothing that edits */
            const int P = cur ? (hub_max_len(*cur) + 7) / 8 : 1;
            if (ev.kind != FP_LAUNCH_ON) return;
            if (ev.idx == 2) follow = !follow;
            else if (ev.idx == 3) { follow = false; page = std::max(0, page - 1); }
            else if (ev.idx == 4) { follow = false; page = std::min(P - 1, page + 1); }
            return;
        }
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

    /* a hub source's picture (display only) */
    void render_hub(const SeqHubData &d, uint8_t rgb[64][3], uint8_t launch[8]) {
        const int L = hub_max_len(d), P = (L + 7) / 8;
        if (follow && d.running) {
            int best = -1, bl = 0;
            for (int l = 0; l < d.nlanes && l < SEQHUB_LANES; l++)
                if (d.lane[l].pos >= 0 && d.lane[l].len > bl) { bl = d.lane[l].len; best = l; }
            if (best >= 0) page = d.lane[best].pos / 8;
        }
        page = clampi(page, 0, P - 1);
        std::memset(rgb, 0, 64 * 3);
        const uint8_t *col = d.rgb;
        auto shade = [&](uint8_t *o, int num) { for (int k = 0; k < 3; k++) o[k] = (uint8_t)(col[k] * num / 127); };
        if (d.kind == SEQHUB_MONO) {   /* notes as a piano roll: rows = pitch (top = high), columns = steps */
            const SeqHubLane &ln = d.lane[0];
            int lo = 127, hi = 0;
            for (int s = 0; s < ln.len && s < SEQHUB_STEPS; s++) if (d.vel[0][s]) { lo = std::min(lo, (int)d.note[0][s]); hi = std::max(hi, (int)d.note[0][s]); }
            for (int c = 0; c < 8; c++) {
                const int i = page * 8 + c;
                if (i >= ln.len) continue;
                const bool head = d.running && ln.pos == i;
                for (int r = 0; r < 8; r++) { uint8_t *o = rgb[r * 8 + c]; if (head) o[0] = o[1] = o[2] = 22; else shade(o, 6); }
                if (!d.vel[0][i]) continue;
                const int row = hi > lo ? 7 - (d.note[0][i] - lo) * 7 / (hi - lo) : 4;
                uint8_t *o = rgb[row * 8 + c];
                if (head) { o[0] = o[1] = o[2] = 127; continue; }
                shade(o, ln.mute ? 20 : 50 + 77 * d.aux[1][i] / 127);   /* brighter with the step's level */
            }
        } else {
            for (int r = 0; r < 8; r++) {
                if (r >= d.nlanes) continue;
                const SeqHubLane &ln = d.lane[r];
                for (int c = 0; c < 8; c++) {
                    uint8_t *o = rgb[r * 8 + c];
                    const int i = page * 8 + c;
                    if (i >= ln.len) continue;
                    const int vel = d.vel[r][i];
                    if (d.running && ln.pos == i) { o[0] = o[1] = o[2] = (uint8_t)(vel ? 127 : 30); continue; }
                    if (ln.mute) { o[0] = o[1] = o[2] = (uint8_t)(vel ? 24 : 3); continue; }
                    shade(o, vel ? 45 + 82 * vel / 127 : 9);
                }
            }
        }
        launch[0] = FP_LIGHT_DIM;
        launch[1] = FP_LIGHT_ON;
        launch[2] = follow ? FP_LIGHT_ON : FP_LIGHT_DIM;
        launch[3] = page > 0 ? FP_LIGHT_DIM : FP_LIGHT_OFF;
        launch[4] = page < P - 1 ? FP_LIGHT_DIM : FP_LIGHT_OFF;
        launch[5] = launch[6] = launch[7] = FP_LIGHT_OFF;
    }

    /* the picture; caller holds the engine's lock. cur: the shown hub source (when hub >= 0) */
    void render(const Engine &e, uint8_t rgb[64][3], uint8_t launch[8], const SeqHubData *cur = nullptr) {
        if (hub >= 0 && cur) { render_hub(*cur, rgb, launch); return; }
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
