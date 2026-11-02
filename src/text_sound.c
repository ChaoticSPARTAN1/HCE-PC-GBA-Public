// Bitmap text for Mode 4 pages, and source-derived sample events.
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
    REG_SOUNDCNT_L = 0;               // no synthesized substitutes for missing game audio
    REG_SOUNDCNT_H = 0;
    void audio_init(void);
    audio_init();                     // DirectSound mixer for music and baked effects
}

// Missing source samples remain silent and are reported by the asset cooker.
int audio_play(int event, s32 vol, u8 prio);
int audio_play_owner(int event, s32 vol, u8 prio, u8 owner);
static const s16 sample_for[] = {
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

void sfx_event_owner(int event, s32 dist_q8, int prio, u8 owner) {
    s32 vol = 64 - (dist_q8 >> 7);
    if (vol > 4) audio_play_owner(event, vol, prio, owner);
}

void sfx(int id, s32 dist_q8) {
    if (id >= 0 && id < (int)(sizeof(sample_for) / sizeof(sample_for[0]))) {
        s32 svol = 64 - (dist_q8 >> 7);
        if (svol <= 4) return;
        int prio = dist_q8 < 256 ? 3 : (id == SFX_EXPLODE ? 2 : 1);
        audio_play(sample_for[id], svol, prio);
    }
}
