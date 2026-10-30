// DirectSound A sample mixer: 4 effect voices + 1 music voice, 8-bit at
// 13379 Hz (exactly 224 samples per frame). audio_vblank() runs from the
// VBlank IRQ: it restarts DMA1 on the buffer mixed last frame, then mixes the
// next one. Music plays the title cue intro once, then loop 1 -> 2 -> 0.
#include "engine.h"
#include "music.h"
#include "sfx_data.h"

#define REG_DMA1SAD  REG32(0x040000BC)
#define REG_DMA1DAD  REG32(0x040000C0)
#define REG_DMA1CNT  REG32(0x040000C4)
#define REG_TM0CNT_L REG(0x04000100)
#define REG_TM0CNT_H REG(0x04000102)
#define FIFO_A       0x040000A0
#define N            224
#define VOICES       6                         // 0..3 effects, 4 music (in a match: the ambient background), 5 ambient stream

typedef struct { const s8 *pos, *end, *loop; s32 vol; u8 prio; s32 cvol; } Voice;   // loop: restart point (0 = one shot); cvol: ramped volume (ambience)
static Voice voice[VOICES];
EWRAM_BSS static s8 mixbuf[2][N] ALIGN4;           // DMA1 feeds FIFO A from here (IWRAM is kept for the stack)
static s16 acc[N] IWRAM_DATA ALIGN4;           // not on the stack: the IRQ stack is only 160 bytes
static int cur, ready;
// Harness audio tap (tools/mgba_harness.py audiotap): when on, each mixed block
// is copied into dbg_tapbuf; every TAP_BLOCKS blocks audiotap_full() is called,
// where the harness breaks, reads the buffer and resumes (no gaps: emulation is
// stopped meanwhile). dbg_audio_cyc: the slowest mixer run so far (cycles).
#define TAP_BLOCKS 8                 // 1.8 KB of EWRAM (EWRAM is nearly full)
volatile u16 dbg_audiotap, dbg_tap_n;
volatile u32 dbg_audio_cyc;
EWRAM_BSS s8 dbg_tapbuf[TAP_BLOCKS * N] ALIGN4;
__attribute__((noinline)) void audiotap_full(void) { __asm__ volatile("" ::: "memory"); }
__attribute__((noinline)) static void audiotap_copy(const s8 *out) {   // ROM; harness only
    u32 *d = (u32 *)&dbg_tapbuf[dbg_tap_n * N];
    const u32 *sv = (const u32 *)out;
    for (int i = 0; i < N / 4; i++) d[i] = sv[i];
    if (++dbg_tap_n == TAP_BLOCKS) { audiotap_full(); dbg_tap_n = 0; }
}
static const u8 order[] = { 2, 3, 1 };         // loop sequence after the intro
static int music_on, seq;

void audio_init(void) {
    if (ready) return;
    REG_SOUNDCNT_X = 0x0080;
    REG_SOUNDCNT_H = 0x0002 | 0x0004 | 0x0300 | 0x0800;   // PSG 100%, DSA 100%, both speakers, timer 0, reset
    REG_TM0CNT_H = 0;
    // 280896 cycles per frame / 224 = 1254 exactly (16777216 / 13379 truncates to 1253:
    // 224.18 samples a frame, so DMA1 over-reads its buffer by 16 bytes every ~89 frames).
    _Static_assert(280896 % N == 0, "mixer block must divide the frame");
    REG_TM0CNT_L = 65536 - 280896 / N;
    REG_TM0CNT_H = 0x0080;
    ready = 1;
}

static void start_piece(int p) {
    voice[4].loop = 0;
    voice[4].pos = &music_pcm[music_piece_start[p]];
    voice[4].end = voice[4].pos + music_piece_len[p];
    voice[4].vol = 64;
}

void music_play(void) {
    audio_init();
    if (music_on) return;
    seq = 0; start_piece(0); music_on = 1;
}
void music_stop(void) { music_on = 0; voice[4].pos = 0; voice[4].loop = 0; }
void music_update(void) {}                     // the mixer advances pieces itself

// Play a baked sample; returns 0 if the event has no sample (caller falls back).
int audio_play(int event, s32 vol, u8 prio) {
    if (event < 0 || event >= SFX_EVENTS || !sfx_len[event]) return 0;
    audio_init();
    int best = -1;
    for (int i = 0; i < 4; i++) if (!voice[i].pos) { best = i; break; }
    if (best < 0) {                            // steal the lowest-priority, then the most finished (never a loop)
        for (int i = 0; i < 4; i++)
            if (!voice[i].loop && voice[i].prio <= prio && (best < 0 || voice[i].prio < voice[best].prio ||
                (voice[i].prio == voice[best].prio && voice[i].end - voice[i].pos < voice[best].end - voice[best].pos))) best = i;
        if (best < 0) return 1;
    }
    Voice *v = &voice[best];
    v->pos = 0;                                // the IRQ ignores the voice while we rewrite it
    __asm__ volatile("" ::: "memory");         // keep this store (voice[] is not volatile) and its order
    v->end = &sfx_pcm[sfx_start[event] + sfx_len[event]];
    v->vol = vol; v->prio = prio; v->loop = 0;
    __asm__ volatile("" ::: "memory");
    v->pos = &sfx_pcm[sfx_start[event]];
    return 1;
}

// Seamless loop on its own voice until audio_stop(). Returns a handle
// (voice + 1), or 0 if the event has no sample or every voice is busy with
// something more important. Loops are never stolen by one-shot effects.
int audio_loop(int event, s32 vol) {
    if (event < 0 || event >= SFX_EVENTS || !sfx_len[event]) return 0;
    audio_init();
    int best = -1;
    for (int i = 0; i < 4; i++) if (!voice[i].pos) { best = i; break; }
    if (best < 0)
        for (int i = 0; i < 4; i++) if (!voice[i].loop && voice[i].prio < 4 && (best < 0 || voice[i].prio < voice[best].prio)) best = i;
    if (best < 0) return 0;
    Voice *v = &voice[best];
    v->pos = 0;
    __asm__ volatile("" ::: "memory");
    v->end = &sfx_pcm[sfx_start[event] + sfx_len[event]];
    v->loop = &sfx_pcm[sfx_start[event]];
    v->vol = vol; v->prio = 5;
    __asm__ volatile("" ::: "memory");
    v->pos = v->loop;
    return best + 1;
}

// Ambience on its own voices, so effects never cut it: slot 0 = the BSP
// background loop on the music voice (only while no music plays: matches),
// slot 1 = the nearest stream emitter on voice 5. vol <= 0 stops the slot.
// Each slot plays its permutations back to back (CE shuffle without repeat:
// a different one at the exact next sample), picked with a local generator
// that never touches the sim's rng(). Volume changes ramp per sample in the
// mixer, so a fade, a duck or a nearer emitter never steps (no zipper noise).
static u8 amb_on[2], amb_cur[2], amb_bag[2];       // amb_bag: permutations played at least once (bits)
static u16 amb_age[2][8];                          // starts since each permutation last started
volatile u16 dbg_amb_starts[2];                    // harness: permutation starts per slot (sequence logging)
static u32 amb_seed = 0x2545F491u;
static void amb_start(Voice *v, int slot, int k) {
    int ev = ambient_perm_ev[slot][k];
    amb_cur[slot] = k; amb_bag[slot] |= 1 << k; dbg_amb_starts[slot]++;
    for (int i = 0; i < 8; i++) if (amb_age[slot][i] < 0xFFFF) amb_age[slot][i]++;
    amb_age[slot][k] = 0;
    v->end = &sfx_pcm[sfx_start[ev] + sfx_len[ev]];
    v->loop = &sfx_pcm[sfx_start[ev]];
    v->pos = v->loop;
}
// First cycle: the permutations in a random order; after that, always the
// least recently played. The same permutation then recurs only after every
// other one (about 12-13 s with these 4-6.5 s loops: the most the material allows).
static int amb_next(int slot) {
    int n = ambient_perm_n[slot];
    if (n < 2) return 0;
    u32 full = (1u << n) - 1;
    if ((amb_bag[slot] & full) != full) {               // not all heard yet: a random unheard one
        int free = 0;
        for (int k = 0; k < n; k++) free += !(amb_bag[slot] & (1 << k));
        amb_seed = amb_seed * 1664525u + 1013904223u;
        int pick = (amb_seed >> 16) % free;
        for (int k = 0; k < n; k++) if (!(amb_bag[slot] & (1 << k)) && !pick--) return k;
    }
    int best = amb_cur[slot] ? 0 : 1;
    for (int k = 0; k < n; k++) if (k != amb_cur[slot] && amb_age[slot][k] > amb_age[slot][best]) best = k;
    return best;
}
void audio_ambient(int slot, int event, s32 vol) {
    Voice *v = &voice[slot ? 5 : 4];
    (void)event;
    if (!slot && music_on) return;
    if (vol <= 0 || !ambient_perm_n[slot] || !sfx_len[ambient_perm_ev[slot][0]]) {
        if (amb_on[slot]) { amb_on[slot] = 0; v->pos = 0; v->loop = 0; v->vol = v->cvol = 0; }
        return;
    }
    audio_init();
    if (!amb_on[slot] || !v->pos) {                         // start silent and ramp up
        v->pos = 0; v->cvol = 0; v->vol = vol; v->prio = 5;
        amb_start(v, slot, amb_next(slot));
        amb_on[slot] = 1;
        return;
    }
    v->vol = vol;
}

// Mix an ambience voice: per-sample wrap into the next permutation and a
// linear volume ramp toward the target across the block.
IWRAM_CODE __attribute__((noinline, target("arm"))) static void mix_ambient(Voice *v, int slot) {   // IWRAM ARM: 2 voices x 224 samples per VBlank
    const s8 *p = v->pos;
    s32 cv = v->cvol, dv = v->vol - cv;
    for (int i = 0; i < N; i++) {
        if (p >= v->end) { amb_start(v, slot, amb_next(slot)); p = v->pos; }
        acc[i] += (*p++ * (cv + ((dv * i) >> 8))) >> 6;
    }
    v->pos = p;
    s32 nv = cv + ((dv * N) >> 8);
    v->cvol = nv == cv ? v->vol : nv;                       // settle the last step
}
// Effect voices in use (ambience ducks a little under heavy fire).
int audio_busy(void) { int n = 0; for (int i = 0; i < 4; i++) n += voice[i].pos != 0; return n; }

void audio_loop_volume(int h, s32 vol) { if (h > 0 && h <= 4 && voice[h - 1].loop) voice[h - 1].vol = vol; }

void audio_stop(int h) {
    if (h <= 0 || h > 4 || !voice[h - 1].loop) return;
    voice[h - 1].pos = 0; voice[h - 1].loop = 0;
}

IWRAM_CODE void audio_vblank(void) {
    if (!ready) return;
    u32 t_in = timer_cycles();
    REG_DMA1CNT = 0;
    REG_DMA1SAD = (u32)mixbuf[cur];
    REG_DMA1DAD = FIFO_A;
    REG_DMA1CNT = 0xB6400000;                  // enable, FIFO timing, repeat, 32-bit, fixed dest
    cur ^= 1;
    for (int i = 0; i < N; i++) acc[i] = 0;
    for (int k = 0; k < VOICES; k++) {
        Voice *v = &voice[k];
        const s8 *p = v->pos;
        if (!p) continue;
        if (k == 5 || (k == 4 && !music_on)) { mix_ambient(v, k - 4); continue; }
        int n = v->end - p;
        if (n > N) n = N;
        s32 vol = v->vol;
        for (int i = 0; i < n; i++) acc[i] += (p[i] * vol) >> 6;
        p += n;
        if (p >= v->end) {
            if (k == 4 && music_on) {          // chain the next music piece seamlessly
                start_piece(order[seq]); seq = (seq + 1) % 3;
                const s8 *q = voice[4].pos;
                for (int i = n; i < N; i++) acc[i] += (*q++ * vol) >> 6;
                voice[4].pos = q;
                continue;
            }
            if (v->loop) {                     // looping effect: wrap to the start (loops are longer than a frame)
                const s8 *q = v->loop;
                for (int i = n; i < N; i++) acc[i] += (*q++ * vol) >> 6;
                v->pos = q;
                continue;
            }
            v->pos = 0;
        } else v->pos = p;
    }
    // Soft knee above +-96 (a quarter of the overshoot passes), then the hard
    // limit: stacked gunfire over the ambience no longer flat-tops into harsh clipping.
    s8 *out = mixbuf[cur];
    for (int i = 0; i < N; i++) {
        s32 a = acc[i];
        if (a > 96) a = 96 + ((a - 96) >> 2);
        else if (a < -96) a = -96 + ((a + 96) >> 2);
        out[i] = a > 127 ? 127 : a < -128 ? -128 : a;
    }
    u32 dt = timer_cycles() - t_in;
    if (dt > dbg_audio_cyc && dt < 1000000) dbg_audio_cyc = dt;
    if (dbg_audiotap) audiotap_copy(out);
}
