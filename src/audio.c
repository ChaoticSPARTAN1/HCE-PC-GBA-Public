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
#define VOICES       8                         // 0..3 effects, 4 background/music, 5 stream, 6..7 nearest vehicle

typedef struct { const s8 *pos, *end, *loop; s32 vol; u8 prio, owner; u16 event; s32 cvol; } Voice;   // owner/event use existing alignment padding
_Static_assert(sizeof(Voice) == 24, "owner-tagged effects must not expand mixer RAM");
EWRAM_BSS static Voice voice[VOICES];
EWRAM_BSS static s8 mixbuf[2][N] ALIGN4;           // DMA1 feeds FIFO A from here (IWRAM is kept for the stack)
EWRAM_BSS static s16 acc[N] ALIGN4;            // persistent scratch, not on the interrupt/user stack
static int cur, ready;
// Harness audio tap (tools/mgba_harness.py audiotap): when on, each mixed block
// is copied into dbg_tapbuf; every TAP_BLOCKS blocks audiotap_full() is called,
// where the harness breaks, reads the buffer and resumes (no gaps: emulation is
// stopped meanwhile). dbg_audio_cyc: the slowest mixer run so far (cycles).
#define TAP_BLOCKS 4
const unsigned short dbg_tap_blocks = TAP_BLOCKS;
volatile u16 dbg_audiotap, dbg_tap_n;
volatile u32 dbg_audio_cyc;
// Observer only, no FIFO or scheduling changes. dma_phase low15 is SAD-reset
// entry-time drift modulo16 sample periods, relative to the first observation;
// bits16..26 are Timer0 phase just after SAD reset. This is not a DMA cursor.
// Flags:15 counter discontinuity,27 period drift>=16 samples,28 interval>=2
// VBlanks,29 Timer0 stopped,30 mixer exceeded one frame,31 timer phase invalid.
volatile u32 dbg_audio_calls, dbg_audio_period_min, dbg_audio_period_max;
volatile u32 dbg_audio_overruns, dbg_audio_dma_phase;
EWRAM_BSS static u32 audio_last_at;
EWRAM_BSS s8 dbg_tapbuf[TAP_BLOCKS * N] ALIGN4;
__attribute__((noinline)) void audiotap_full(void) { __asm__ volatile("" ::: "memory"); }
__attribute__((noinline)) static void audiotap_copy(const s8 *out) {   // ROM; harness only
    u32 *d = (u32 *)&dbg_tapbuf[dbg_tap_n * N];
    const u32 *sv = (const u32 *)out;
    for (int i = 0; i < N / 4; i++) d[i] = sv[i];
    if (++dbg_tap_n == TAP_BLOCKS) { audiotap_full(); dbg_tap_n = 0; }
}

__attribute__((noinline)) static void audio_observe_begin(u32 entry) {
    const u32 frame = 280896, sample = 1254, block = 16 * 1254;
    u32 timer0 = (u16)(REG_TM0CNT_L - (65536 - 1254));
    u32 flags = dbg_audio_dma_phase & 0xF8008000u;
    u32 phase = dbg_audio_dma_phase & 0x7FFFu;
    if (dbg_audio_calls) {
        u32 period = entry - audio_last_at;
        if (!dbg_audio_period_min || period < dbg_audio_period_min) dbg_audio_period_min = period;
        if (period > dbg_audio_period_max) dbg_audio_period_max = period;
        if (period < frame / 2 || period > frame * 8) { flags |= 1u << 15; phase = 0; }
        else phase = (phase + period) % block;
        if (period >= frame * 2) flags |= 1u << 28;
        if (period > frame + block || period + block < frame) flags |= 1u << 27;
    } else phase = 0;
    if (timer0 >= sample) flags |= 1u << 31;
    if (!(REG_TM0CNT_H & 0x80)) flags |= 1u << 29;
    dbg_audio_dma_phase = flags | ((timer0 & 0x7FF) << 16) | phase;
    audio_last_at = entry;
    dbg_audio_calls++;
}

__attribute__((noinline)) static void audio_observe_end(u32 entry) {
    u32 duration = timer_cycles() - entry;
    if (duration > dbg_audio_cyc) dbg_audio_cyc = duration; // never suppress a real long IRQ
    if (duration >= 280896) { dbg_audio_overruns++; dbg_audio_dma_phase |= 1u << 30; }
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
int audio_play_owner(int event, s32 vol, u8 prio, u8 owner) {
    if (event < 0 || event >= SFX_EVENTS || !sfx_len[event]) return 0;
    int base_event = event;
    static u32 sample_rng = 0xA17D3E59;
    static u16 last_base = 0xFFFF, last_perm;
    if (sfx_perm_count[event] > 1) {
        sample_rng = sample_rng * 1664525u + 1013904223u;
        int n = sfx_perm_count[event], pick = (sample_rng >> 16) % n;
        if (last_base == event && pick == last_perm) pick = (pick + 1) % n;
        last_base = event; last_perm = pick;
        event = sfx_perm_events[sfx_perm_first[event] + pick];
    }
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
    v->vol = vol; v->prio = prio; v->loop = 0; v->owner = owner; v->event = base_event;
    __asm__ volatile("" ::: "memory");
    v->pos = &sfx_pcm[sfx_start[event]];
    return 1;
}

int audio_play(int event, s32 vol, u8 prio) { return audio_play_owner(event, vol, prio, 0); }

// Only the named actor's named one-shot is cancelled. Other players, weapon
// reports and persistent loops keep playing when a reload is interrupted.
void audio_stop_owner_event(u8 owner, int event) {
    if (!owner || event < 0) return;
    for (int i = 0; i < 4; i++) {
        Voice *v = &voice[i];
        if (v->pos && !v->loop && v->owner == owner && v->event == event) v->pos = 0;
    }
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
    if (dv == 0 && v->end - p >= N) {
        s16 *a = acc;
        for (int i = 0; i < N; i += 4, p += 4, a += 4) {
            a[0] += (p[0] * cv) >> 6;
            a[1] += (p[1] * cv) >> 6;
            a[2] += (p[2] * cv) >> 6;
            a[3] += (p[3] * cv) >> 6;
        }
        v->pos = p;
        return;
    }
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

// Dedicated mounted-engine tracks. A source start sample leads into its
// complete source loop; stopping plays the source end. Presentation only.
EWRAM_BSS static s16 engine_event[2];
EWRAM_BSS static u8 engine_on[2];
EWRAM_BSS static u16 engine_pitch[2][3];  // source start/loop/end playback step Q12
void audio_engine(int slot, int start, int loop, int end, s32 vol, const short *mod, int scale) {
    if ((unsigned)slot >= 2) return;
    Voice *v = &voice[6 + slot];
    if (vol <= 0 || loop < 0 || loop >= SFX_EVENTS || !sfx_len[loop]) {
        if (!engine_on[slot]) return;
        engine_on[slot] = 0; v->pos = 0;
        __asm__ volatile("" ::: "memory");
        v->loop = 0;
        if (end >= 0 && end < SFX_EVENTS && sfx_len[end]) {
            v->end = &sfx_pcm[sfx_start[end] + sfx_len[end]];
            v->prio = 2; v->event = end; v->cvol = 0;
            __asm__ volatile("" ::: "memory");
            v->pos = &sfx_pcm[sfx_start[end]];
        }
        return;
    }
    if (scale < 0) scale = 0;
    if (scale > 4096) scale = 4096;
    for (int phase = 0; phase < 3; phase++)
        engine_pitch[slot][phase] = mod[1 + phase * 2] + (((mod[2 + phase * 2] - mod[1 + phase * 2]) * scale) >> 12);
    audio_init();
    if (!engine_on[slot] || engine_event[slot] != loop) {
        v->pos = 0;
        __asm__ volatile("" ::: "memory");
        int first = start >= 0 && start < SFX_EVENTS && sfx_len[start] ? start : loop;
        v->loop = &sfx_pcm[sfx_start[loop]];
        v->end = &sfx_pcm[sfx_start[first] + sfx_len[first]];
        // Once the start has ended, the mixer changes end to the loop end.
        engine_event[slot] = loop; engine_on[slot] = 1;
        v->vol = vol;
        v->prio = first == loop ? 1 : 0; v->event = first; v->cvol = 0;
        __asm__ volatile("" ::: "memory");
        v->pos = &sfx_pcm[sfx_start[first]];
    } else v->vol = vol;
}

// ROM ARM, leaving the reserved IWRAM stack unchanged. Engine-only cvol is a
// fractional source-sample cursor (ambience uses its own cvol as a gain ramp).
// Linear interpolation preserves full start/loop/end samples at source pitch.
__attribute__((noinline, target("arm"))) static void mix_engine(Voice *v, int slot) {
    const s8 *p = v->pos;
    unsigned fraction = v->cvol;
    unsigned step = engine_pitch[slot][v->prio];
    for (int i = 0; i < N; i++) {
        if (p >= v->end) {
            if (!v->loop) { v->pos = 0; return; }
            p = v->loop + (p - v->end);
            v->end = v->loop + sfx_len[engine_event[slot]];
            v->prio = 1; v->event = engine_event[slot];
            step = engine_pitch[slot][1];
        }
        int a = *p, b = p + 1 < v->end ? p[1] : v->loop ? *v->loop : a;
        acc[i] += ((a + (((b - a) * (int)fraction) >> 12)) * v->vol) >> 6;
        fraction += step; p += fraction >> 12; fraction &= 4095;
    }
    v->pos = p; v->cvol = fraction;
}

IWRAM_CODE void audio_vblank(void) {
    if (!ready) return;
    u32 t_in = timer_cycles();
    REG_DMA1CNT = 0;
    REG_DMA1SAD = (u32)mixbuf[cur];
    REG_DMA1DAD = FIFO_A;
    REG_DMA1CNT = 0xB6400000;                  // enable, FIFO timing, repeat, 32-bit, fixed dest
    cur ^= 1;
    audio_observe_begin(t_in);
    { u32 *z = (u32 *)acc; for (int i = 0; i < N / 2; i += 4, z += 4) { z[0] = 0; z[1] = 0; z[2] = 0; z[3] = 0; } }
    for (int k = 0; k < VOICES; k++) {
        Voice *v = &voice[k];
        const s8 *p = v->pos;
        if (!p) continue;
        if (k >= 6) { mix_engine(v, k - 6); continue; }
        if (k == 5 || (k == 4 && !music_on)) { mix_ambient(v, k - 4); continue; }
        int n = v->end - p;
        if (n > N) n = N;
        s32 vol = v->vol;
        int i = 0;
        for (; i + 4 <= n; i += 4) {
            acc[i]     += (p[i]     * vol) >> 6;
            acc[i + 1] += (p[i + 1] * vol) >> 6;
            acc[i + 2] += (p[i + 2] * vol) >> 6;
            acc[i + 3] += (p[i + 3] * vol) >> 6;
        }
        for (; i < n; i++) acc[i] += (p[i] * vol) >> 6;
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
    u32 *out32 = (u32 *)out;
    const s16 *ap = acc;
    for (int i = 0; i < N; i += 4, ap += 4) {
        u32 pack = 0;
        for (int j = 0; j < 4; j++) {
            s32 a = ap[j];
            if (a > 96) a = 96 + ((a - 96) >> 2);
            else if (a < -96) a = -96 + ((a + 96) >> 2);
            if (a > 127) a = 127; else if (a < -128) a = -128;
            pack |= ((u32)(u8)(s8)a) << (j << 3);
        }
        *out32++ = pack;
    }
    audio_observe_end(t_in);
    if (dbg_audiotap) audiotap_copy(out);
}
