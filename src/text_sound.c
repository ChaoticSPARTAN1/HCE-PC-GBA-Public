// Bitmap text for Mode 4 pages, and PSG sound effects.
#include "engine.h"
#include "art_data.h"
#include "sfx_data.h"

// ---- text: 8x8 glyphs, one byte per pixel at 240x160 (menu pages are 1:1)
void text_draw(u16 *page, int x, int y, const char *s, u8 colour) {
    for (; *s; s++, x += 8) {
        int ch = (u8)*s;
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        if (ch < 32 || ch > 127) continue;
        const u8 *g = &font_bits[(ch - 32) * 8];
        for (int r = 0; r < 8; r++) {
            int yy = y + r;
            if (yy < 0 || yy >= 160) continue;
            u8 bits = g[r];
            if (!bits) continue;
            for (int c = 0; c < 8; c++) {
                if (!(bits & (1 << c))) continue;
                int xx = x + c;
                if (xx < 0 || xx >= 240) continue;
                vu16 *p = (vu16 *)&page[(yy * 240 + xx) >> 1];
                if (xx & 1) *p = (*p & 0x00FF) | (colour << 8);
                else *p = (*p & 0xFF00) | colour;
            }
        }
    }
}

int text_width(const char *s) { int n = 0; while (*s++) n++; return n * 8; }

void text_draw_center(u16 *page, int y, const char *s, u8 colour) {
    text_draw(page, (240 - text_width(s)) / 2, y, s, colour);
}

void fmt_int(char *out, int v) {
    char tmp[12]; int n = 0, neg = v < 0;
    if (neg) v = -v;
    do { tmp[n++] = '0' + v % 10; v /= 10; } while (v);
    if (neg) *out++ = '-';
    while (n) *out++ = tmp[--n];
    *out = 0;
}

// ---- sound
void sound_init(void) {
    REG_SOUNDCNT_X = 0x0080;
    REG_SOUNDCNT_L = 0xFF77;          // all four PSG channels, both speakers, max volume
    REG_SOUNDCNT_H = 0x0002;          // PSG at 100%
    REG_SOUND1CNT_L = 0x0008;
    void audio_init(void);
    audio_init();                     // DirectSound mixer for music and baked effects
}

static void noise(int vol, int step, int ratio, int shift, int width7) {
    REG_SOUND4CNT_L = (vol << 12) | (step & 7);
    REG_SOUND4CNT_H = 0x8000 | (shift << 4) | (width7 ? 8 : 0) | (ratio & 7);
}
static void square1(int vol, int step, int freq, int sweep, int duty) {
    REG_SOUND1CNT_L = sweep;
    REG_SOUND1CNT_H = (vol << 12) | (step << 8) | (duty << 6);
    REG_SOUND1CNT_X = 0x8000 | (freq & 0x7FF);
}
static void square2(int vol, int step, int freq, int duty) {
    REG_SOUND2CNT_L = (vol << 12) | (step << 8) | (duty << 6);
    REG_SOUND2CNT_H = 0x8000 | (freq & 0x7FF);
}

// Game sound ids -> baked Halo sample events (sfx_data.h); PSG is the fallback
// when the bake hasn't produced that event.
int audio_play(int event, s32 vol, u8 prio);
static const s8 sample_for[] = {
    [SFX_PISTOL] = EV_FIRE_PISTOL, [SFX_RIFLE] = EV_FIRE_ASSAULT_RIFLE, [SFX_SNIPER] = EV_FIRE_SNIPER_RIFLE,
    [SFX_ROCKET] = EV_FIRE_ROCKET_LAUNCHER, [SFX_EXPLODE] = EV_EXPLODE_ROCKET, [SFX_PLASMA] = EV_FIRE_PLASMA_RIFLE,
    [SFX_NEEDLE] = EV_FIRE_NEEDLER, [SFX_HIT] = EV_HIT_FLESH, [SFX_SHIELD] = EV_SHIELD_DOWN,
    [SFX_MENU_MOVE] = EV_MENU_MOVE, [SFX_MENU_OK] = EV_MENU_SELECT, [SFX_PICKUP] = EV_PICKUP_WEAPON,
    [SFX_DIE] = EV_DEATH, [SFX_RELOAD] = EV_RELOAD_ASSAULT_RIFLE, [SFX_MELEE] = EV_MELEE, [SFX_THROW] = EV_FRAG_THROW,
};

// Play a sample event directly (per-weapon reloads, pickups, announcer).
void sfx_event(int event, s32 dist_q8, int prio) {
    s32 vol = 64 - (dist_q8 >> 7);   // full within ~2 units, silent past ~16
    if (vol > 4) audio_play(event, vol, prio);
}

void sfx(int id, s32 dist_q8) {
    if (id >= 0 && id < (int)sizeof(sample_for)) {
        s32 svol = 64 - (dist_q8 >> 7);
        if (svol <= 4) return;
        int prio = dist_q8 < 256 ? 3 : (id == SFX_EXPLODE ? 2 : 1);
        if (audio_play(sample_for[id], svol, prio)) return;
    }
    int vol = 15 - (dist_q8 >> 9);   // fade with distance (2 units per step)
    if (vol < 2) return;
    switch (id) {
    case SFX_PISTOL:  noise(vol, 1, 1, 3, 0); break;
    case SFX_RIFLE:   noise(vol > 12 ? 12 : vol, 1, 2, 2, 0); break;
    case SFX_SNIPER:  noise(vol, 3, 0, 4, 0); break;
    case SFX_ROCKET:  noise(vol, 4, 3, 6, 0); break;
    case SFX_EXPLODE: noise(vol, 6, 5, 7, 0); break;
    case SFX_PLASMA:  square1(vol, 1, 1900, 0x0017, 2); break;
    case SFX_NEEDLE:  square1(vol > 10 ? 10 : vol, 1, 1980, 0x0013, 1); break;
    case SFX_HIT:     square2(vol, 1, 1700, 1); break;
    case SFX_SHIELD:  square1(vol, 2, 1600, 0x001D, 2); break;
    case SFX_MENU_MOVE: square2(10, 1, 1850, 2); break;
    case SFX_MENU_OK: square1(12, 2, 1750, 0x0016, 2); break;
    case SFX_PICKUP:  square2(vol, 2, 1900, 2); break;
    case SFX_DIE:     square1(vol, 4, 1500, 0x007F, 2); break;
    case SFX_RELOAD:  noise(vol > 8 ? 8 : vol, 1, 0, 1, 1); break;
    case SFX_MELEE:   noise(vol, 2, 6, 5, 0); break;
    case SFX_THROW:   square2(vol > 8 ? 8 : vol, 1, 1500, 0); break;
    }
}
