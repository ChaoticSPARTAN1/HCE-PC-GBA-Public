// HUD, first-person weapon and overlay text as hardware sprites.
#include "engine.h"
#include "hud.h"
#include "art_data.h"
#include "radial.h"
#include "radial_data.h"

// OBJ tile map (bitmap modes: tiles 512..1023).
#define VM_CELLS (VM_MAX_TILES / 16)
#define T_VM    512                          // one viewmodel frame resident at a time
#define T_HUD   (T_VM + VM_MAX_TILES)        // source pixels packed as sparse legal OBJ rectangles
#define T_WPN   (T_HUD + sizeof(obj_hud_tiles) / 32)   // current weapon: icon 2, reticle 4, on-target reticle 4
#define T_DOT   (T_WPN + HUD_WPN_TILES)
#define T_BAR   (T_DOT + 1)                  // heat bar segment: full, empty
#define T_ARS   (T_BAR + 2)
const int HUD_T_BAR_FULL = T_BAR;                  // assault rifle screen: 2 digit cells + arrow cell (up to 4 tiles each)
#define T_RADIAL T_VM                       // radial and viewmodel are mutually exclusive
#if AR_SCREEN
#define AR_TILES (2 * AR_DIGIT_TILES + AR_ARROW_TILES)
#else
#define AR_TILES 0
#endif
#define T_TXT   (T_ARS + AR_TILES)
#define TXT_LINES ((1024 - T_TXT) / 16)
_Static_assert(TXT_LINES >= 6, "OBJ tiles overflow: no room for the HUD text lines");
_Static_assert(T_TXT + TXT_LINES * 16 <= 1024, "OBJ tiles overflow: shrink the viewmodel cells or the HUD sheet");
// Full-page overlays (pause -> CONTROLS) hide the viewmodel and borrow its
// tiles for more text strips: hud_text_wide(1).
#define TXT_VM_LINES (VM_CELLS * 16 / 16)
#define TXT_MAX (TXT_LINES + TXT_VM_LINES)
static int txt_lines = TXT_LINES;            // strips in use: TXT_LINES, or TXT_MAX while wide
static inline int txt_tile(int slot) { return slot < TXT_LINES ? T_TXT + slot * 16 : T_VM + (slot - TXT_LINES) * 16; }

EWRAM_BSS u16 oam_shadow[128 * 4] ALIGN4;    // EWRAM: IWRAM is kept for the stack (>= 3 KB headroom)
#define PAL_ARS 12
static s8 ars_shown[3];                      // AR screen glyphs resident at T_ARS (-1 none)
static int nobj;
volatile int oam_ready;
EWRAM_BSS static u32 txt_key[TXT_MAX];            // small-font strips: content hash, frame last shown, width
EWRAM_BSS static u16 txt_seen[TXT_MAX], txt_width[TXT_MAX];
static u16 txt_frame = 1;

static const unsigned int *const vm_tiles[VM_WEAPONS] = { vm_pistol_tiles, vm_assault_rifle_tiles, vm_sniper_rifle_tiles,
    vm_rocket_launcher_tiles, vm_needler_tiles, vm_plasma_rifle_tiles, vm_shotgun_tiles, vm_plasma_pistol_tiles,
    vm_fuel_rod_tiles, vm_flamethrower_tiles };
static const u16 *const vm_pals[VM_WEAPONS] = { vm_pistol_pal, vm_assault_rifle_pal, vm_sniper_rifle_pal,
    vm_rocket_launcher_pal, vm_needler_pal, vm_plasma_rifle_pal, vm_shotgun_pal, vm_plasma_pistol_pal,
    vm_fuel_rod_pal, vm_flamethrower_pal };
static const short *const vm_cells[VM_WEAPONS] = { vm_pistol_cells, vm_assault_rifle_cells, vm_sniper_rifle_cells,
    vm_rocket_launcher_cells, vm_needler_cells, vm_plasma_rifle_cells, vm_shotgun_cells, vm_plasma_pistol_cells,
    vm_fuel_rod_cells, vm_flamethrower_cells };
static int loaded_weapon = -1, loaded_frame = -1;
EWRAM_BSS static s8 mounted_reticle;
EWRAM_BSS static u16 vm_palette[16];
EWRAM_BSS static const unsigned int *vm_pending;
EWRAM_BSS static u16 vm_pending_words;
EWRAM_BSS static u8 weapon_pending, overlay_pending, radial_loaded;
EWRAM_BSS volatile u16 dbg_vm_uploads, dbg_vm_unsafe_uploads;
EWRAM_BSS volatile u16 dbg_oam_dropped;
EWRAM_BSS volatile u32 dbg_vm_last_src;
EWRAM_BSS volatile u16 dbg_vm_last_words;
EWRAM_BSS volatile u16 dbg_vm_reload_decodes, dbg_vm_reload_bad, dbg_vm_reload_max_bytes;
EWRAM_BSS volatile u16 dbg_vm_reload_unsafe_commits;
EWRAM_BSS volatile u32 dbg_vm_reload_max_cycles, dbg_vm_reload_commit_max_cycles;
// render_end has finished with its transformed vehicle vertices/triangles.
// Foreground reload decoding borrows that VRAM until this frame's VBlank DMA;
// video_flip fences this exceptional frame before the next renderer can reuse it.
#define VM_RELOAD_STAGE ((u16 *)0x0600EB00)
_Static_assert(VM_MAX_TILES * 32 <= 0x4B00, "Reload staging leaves renderer VRAM scratch");
// Snapshot alongside sys.c's queued OAM. The next frame may already be
// preparing a different weapon when VBlank displays this one.
EWRAM_BSS static struct {
    const unsigned int *tiles;
    u16 words, pal[16];
    s8 weapon, ars[3], mounted;
    u8 overlay, weapon_dirty;
} queued;

static void obj_copy(void *dst, const void *src, u32 words) {
    if (!words) return;
    REG32(0x040000C8) = (u32)src;
    REG32(0x040000CC) = (u32)dst;
    REG32(0x040000D0) = DMA_ENABLE | DMA_32 | words;
    __asm__ volatile("nop\n\tnop\n\tnop" ::: "memory");
}

void hud_init(void) {
    dma3_copy32((void *)&OBJ_TILES[(T_HUD - 512) * 8], obj_hud_tiles, sizeof(obj_hud_tiles) / 4);
    for (int i = 0; i < TXT_MAX; i++) { txt_key[i] = 0; txt_seen[i] = 0; }
    txt_lines = TXT_LINES;
    // Radar dot: 3x3 in colour 1. Heat bar segments: solid, and an outline box.
    static const unsigned int dot[8] = { 0, 0, 0x00011100, 0x00011100, 0x00011100, 0, 0, 0 };
    static const unsigned int bar[16] = { 0, 0x01111111, 0x01111111, 0x01111111, 0x01111111, 0x01111111, 0x01111111, 0,
                                          0, 0x01111111, 0x01000001, 0x01000001, 0x01000001, 0x01000001, 0x01111111, 0 };
    dma3_copy32((void *)&OBJ_TILES[(T_DOT - 512) * 8], dot, 8);
    dma3_copy32((void *)&OBJ_TILES[(T_BAR - 512) * 8], bar, 16);
    for (int i = 0; i < 16; i++) PAL_OBJ[i] = obj_hud_pal[i];
    // Font banks: 1 white, 3 yellow, 4 red, 5 cyan, 6 grey. Radar dot banks 7 red, 8 yellow.
    static const u16 cols[] = { 0, 0x7FFF, 0, 0x2B9F, 0x295F, 0x7F6F, 0x5294, 0x109F, 0x2BFF };
    for (int b = 1; b <= 8; b++) if (b != 2) { PAL_OBJ[b * 16] = 0; PAL_OBJ[b * 16 + 1] = cols[b]; }
    // Radial plates: banks 9 normal, 10 pointed, 11 disabled (same tiles).
    dma3_copy32((void *)&OBJ_TILES[(T_RADIAL - 512) * 8], radial_tiles, RADIAL_TILE_COUNT * 8);
    for (int i = 0; i < 48; i++) PAL_OBJ[9 * 16 + i] = radial_pals[i];
    // Shield bar layers (tools/cook_art.py): banks 13 overshield layer 1 (red), 14 layer 2 (green), 15 depleted flash.
    for (int i = 0; i < 48; i++) PAL_OBJ[13 * 16 + i] = hud_shield_layer_pal[i];
    loaded_weapon = -1;
    mounted_reticle = -1;
    ars_shown[0] = ars_shown[1] = ars_shown[2] = -1;
#if AR_SCREEN
    for (int i = 0; i < 16; i++) PAL_OBJ[PAL_ARS * 16 + i] = ar_screen_pal[i];
#endif
}

// Weapon change: its viewmodel palette and its icon / reticle tiles.
void hud_set_weapon(int w) {
    if (w == loaded_weapon || w < 0 || w >= VM_WEAPONS) return;
    loaded_weapon = w; loaded_frame = -1;
    for (int i = 0; i < 16; i++) vm_palette[i] = vm_pals[w][i];
    u16 armour[4]; armor_ramp(profile.armor, armour);
    for (int i = 0; i < 3; i++) vm_palette[1 + i] = armour[i];
    weapon_pending = 1;
}

// Baked viewmodel meter (weapons/<name>[_fire|_charge]_meter.png + json):
// bank entries 12..15 are bands 1..4. Band b is lit when the value reaches
// b/4, in its cooked colour (lerp(min, max) at the band's fill position x
// tint); otherwise it shows the empty colour. At overheat, a json flash flag
// blinks the lit bands. Weapons without a meter keep 15 gun colours.
static void vm_meter_update(const HudState *h) {
    const u16 *m = &vm_meter[h->weapon * 7];
    if (!m[0]) return;
    static u8 blink;
    blink++;
    int v = m[0] == 1 ? h->meter_heat : m[0] == 2 ? h->meter_battery : h->meter_charge;
    int off = h->overheat && (m[1] & 1) && (blink & 8);
    for (int b = 1; b <= 4; b++) vm_palette[11 + b] = !off && v * 4 >= b * 100 ? m[2 + b] : m[2];
}

// Assault rifle ammo counter and compass (CE's AR screen), drawn over the
// viewmodel at the baked positions plus the clamped bob. Glyph tiles stream into
// a 3-cell block when they change; palette bank 12. AR_SCREEN 0: not baked.
static void ar_screen_draw(const HudState *h, int bx, int by) {
#if AR_SCREEN
    s8 *shown = ars_shown;
    int m = h->mag < 0 ? 0 : h->mag > 99 ? 99 : h->mag;
    // Compass (CE object function 'compass'): frame 0 points up when facing the
    // map's north (+z); turning right swings the arrow left. Strip assumed clockwise.
    int rot = ((u32)(u16)(-h->yaw + 32768 / AR_ARROW_ROTS) * AR_ARROW_ROTS) >> 16;
    s8 want[3] = { (s8)(m / 10), (s8)(m % 10), (s8)rot };
    for (int i = 0; i < 3; i++) if (want[i] != shown[i]) {
        shown[i] = want[i];
    }
    const short *p = &ar_screen_pos[h->fire_frame ? 6 : 0];
    for (int i = 0; i < 3; i++)
        obj_add(p[i * 2] + bx, p[i * 2 + 1] + by, i < 2 ? AR_DIGIT_SHAPE : AR_ARROW_SHAPE,
                i < 2 ? AR_DIGIT_SIZE : AR_ARROW_SIZE, T_ARS + (i < 2 ? i * AR_DIGIT_TILES : 2 * AR_DIGIT_TILES), PAL_ARS, 1);
#else
    (void)h; (void)bx; (void)by;
#endif
}

// The shown source pose's first cell and count: idle/fire/charge, melee, flash
// variants or shotgun reload phases. Needler magazine states deplete crystals.
static void vm_frame_cells(const HudState *h, int *first, int *count, int *id) {
    int f = h->fire_frame;
#if VM_STATE_ROUNDS
    if (h->weapon == VM_STATE_WEAPON && f < 3) {
        int r = h->mag < 0 ? 0 : h->mag >= VM_STATE_ROUNDS ? VM_STATE_ROUNDS - 1 : h->mag;
        int k = vm_state_of_rounds[r] * 2 + (f ? 1 : 0);
        *first = vm_state_first[k]; *count = vm_state_count[k]; *id = VM_ANIM_FRAMES + k;
        return;
    }
#endif
    if (f < 0 || f >= VM_ANIM_FRAMES) f = 0;
    int k = h->weapon * VM_ANIM_FRAMES + f;
    *first = vm_frame_first[k]; *count = vm_frame_count[k]; *id = f;
}

// Keep only the shown frame's cells in OBJ VRAM; swap when the frame changes.
// Interruptible IWRAM ARM halfword LZ77 decoder for VRAM staging (0x0600EB00).
// GBA VRAM supports 8-bit LDRB / 16-bit LDRH reads and requires 16-bit STRH
// writes; distance >= 2 guarantees every backreference reads already-flushed data.
IWRAM_CODE static int reload_decode_fast(const u8 *at, u8 *dst_start, u32 size) {
    u8 *dst = dst_start, *end = dst_start + size;
    u32 pair = 0;
    while (dst < end) {
        u32 flags = *at++;
        if (!flags && !((u32)dst & 1) && (u32)(end - dst) >= 8) {
            *(vu16 *)(dst + 0) = (u16)(at[0] | ((u32)at[1] << 8));
            *(vu16 *)(dst + 2) = (u16)(at[2] | ((u32)at[3] << 8));
            *(vu16 *)(dst + 4) = (u16)(at[4] | ((u32)at[5] << 8));
            *(vu16 *)(dst + 6) = (u16)(at[6] | ((u32)at[7] << 8));
            at += 8; dst += 8;
            continue;
        }
        for (int bit = 8; bit > 0 && dst < end; bit--, flags <<= 1) {
            if (!(flags & 0x80)) {
                u32 v = *at++;
                if ((u32)dst & 1) *(vu16 *)(dst - 1) = (u16)(pair | (v << 8));
                else pair = v;
                dst++;
            } else {
                u32 b0 = at[0], b1 = at[1]; at += 2;
                u32 len = (b0 >> 4) + 3;
                u32 dist = (((b0 & 15) << 8) | b1) + 1;
                if (dist < 2 || (u32)(dst - dst_start) < dist || len > (u32)(end - dst)) return 0;
                const u8 *src = dst - dist;
                if (!(((u32)dst | dist) & 1)) {
                    while (len >= 2) {
                        *(vu16 *)dst = *(const u16 *)src;
                        dst += 2; src += 2; len -= 2;
                    }
                    if (len) { pair = *src; dst++; }
                } else {
                    if ((u32)dst & 1) {
                        *(vu16 *)(dst - 1) = (u16)(pair | ((u32)(*src++) << 8));
                        dst++; len--;
                    }
                    while (len >= 2) {
                        u32 lo = src[0], hi = src[1];
                        *(vu16 *)dst = (u16)(lo | (hi << 8));
                        dst += 2; src += 2; len -= 2;
                    }
                    if (len) { pair = *src; dst++; }
                }
            }
        }
    }
    return 1;
}

static int reload_decode(const u8 *source, u32 expected) {
    u32 size = source[1] | ((u32)source[2] << 8) | ((u32)source[3] << 16);
    if (source[0] != 0x10 || size != expected || !size || size > VM_MAX_TILES * 32 || (size & 1)) return 0;
    return reload_decode_fast(source + 4, (u8 *)VM_RELOAD_STAGE, size);
}

static int vm_frame(int id, int first, int count) {
    if (loaded_weapon < 0 || id == loaded_frame) return 1;
    if (!count) { vm_pending = 0; loaded_frame = id; return 1; }
    if (id >= 0 && id < VM_ANIM_FRAMES) {
        int index = loaded_weapon * VM_ANIM_FRAMES + id;
        u32 offset = vm_reload_offsets[index];
        if (offset != 0xFFFFFFFFu) {
            // Never overwrite a staging range still referenced by a queued frame.
            video_flush();
            u32 start = timer_cycles(), bytes = (u32)vm_reload_words[index] * 4;
            if (!reload_decode(vm_reload_lz + offset, bytes)) { dbg_vm_reload_bad++; vm_pending = 0; return 0; }
            u32 elapsed = timer_cycles() - start;
            if (elapsed > dbg_vm_reload_max_cycles) dbg_vm_reload_max_cycles = elapsed;
            if (bytes > dbg_vm_reload_max_bytes) dbg_vm_reload_max_bytes = bytes;
            dbg_vm_reload_decodes++;
            vm_pending = (const unsigned int *)VM_RELOAD_STAGE;
            vm_pending_words = vm_reload_words[index];
            loaded_frame = id;
            return 1;
        }
    }
    const short *cells = vm_cells[loaded_weapon];
    int begin = cells[first * 6 + 4], end = begin;
    for (int i = first; i < first + count; i++) {
        int finish = cells[i * 6 + 4] + cells[i * 6 + 5];
        if (finish > end) end = finish;
    }
    vm_pending = vm_tiles[loaded_weapon] + begin * 8;
    vm_pending_words = (end - begin) * 8;
    loaded_frame = id;
    return 1;
}

void oam_begin(void) { nobj = 0; oam_ready = 0; if (++txt_frame == 0) txt_frame = 1; }

void obj_add(int x, int y, int shape, int size, int tile, int pal, int prio) {
    if (nobj >= 128) { dbg_oam_dropped++; return; }
    u16 *o = &oam_shadow[nobj++ * 4];
    o[0] = (y & 0xFF) | (shape << 14);
    o[1] = (x & 0x1FF) | (size << 14);
    o[2] = (tile & 0x3FF) | (prio << 10) | (pal << 12);
}

// ---- small proportional text (hud/font_small). Each distinct line is drawn
// once into a 128x8 4bpp strip of OBJ tiles (HUD palette bank 0) and shown as
// 32x8 sprites; strips are cached by content and reused while the text stays
// the same, so only changed lines cost CPU. Markup inside a line: bytes 1..15
// pick a HUD bank colour, TXT_ICON + n draws 16x8 icon n (0..9 weapons, then
// the kill-feed icons). Out of strips, a line is simply not drawn this frame.
EWRAM_BSS static u32 txt_buf[16 * 8];

static void txt_pixel(int x, int y, int c) {
    if (x < 0 || x >= 128 || y < 0 || y >= 8) return;
    u32 *w = &txt_buf[(x >> 3) * 8 + y];
    int sh = (x & 7) * 4;
    *w = (*w & ~(15u << sh)) | ((u32)c << sh);
}

static int txt_render(const char *s) {               // returns the width in pixels
    for (int i = 0; i < 16 * 8; i++) txt_buf[i] = 0;
    int x = 0, col = HUD_C_BLUE;
    for (; *s && x < 128; s++) {
        int ch = (u8)*s;
        if (ch >= 1 && ch <= 15) { col = ch; continue; }
        if (ch >= TXT_ICON && ch < TXT_ICON + 17) {   // 16x8 icon from the HUD sheet
            int n = ch - TXT_ICON;
            const unsigned int *t = n < 10 ? &obj_hud_feed_tiles[n * 16] : &obj_hud_kill_tiles[(n - 10) * 16];
            for (int tx = 0; tx < 2; tx++)
                for (int y = 0; y < 8; y++) {
                    u32 r = t[tx * 8 + y];
                    for (int px = 0; px < 8; px++) { int c = (r >> (px * 4)) & 15; if (c) txt_pixel(x + tx * 8 + px, y, c); }
                }
            x += 17; continue;
        }
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        if (ch < 32 || ch > 127) continue;
        const u16 *g = &font_small_glyph[(ch - 32) * 3];
        for (int y = 0; y < FONT_SMALL_H; y++) {
            const u8 *row = &font_small_bits[y * FONT_SMALL_STRIDE];
            for (int i = 0; i < g[1]; i++) { int sx = g[0] + i; if ((row[sx >> 3] >> (sx & 7)) & 1) txt_pixel(x + i, y + 1, col); }
        }
        x += g[2];
    }
    return x > 128 ? 128 : x;
}

static int txt_width_of(const char *s) {
    int x = 0;
    for (; *s; s++) {
        int ch = (u8)*s;
        if (ch >= 1 && ch <= 15) continue;
        if (ch >= TXT_ICON && ch < TXT_ICON + 17) { x += 17; continue; }
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        if (ch >= 32 && ch <= 127) x += font_small_glyph[(ch - 32) * 3 + 2];
    }
    return x > 128 ? 128 : x;
}

void hud_text(int x, int y, const char *s) {
    u32 key = 2166136261u;
    for (const char *p = s; *p; p++) key = (key ^ (u8)*p) * 16777619u;
    int slot = -1, n = txt_lines;
    for (int i = 0; i < n; i++) if (txt_key[i] == key && txt_seen[i]) { slot = i; break; }
    if (slot < 0) {                                    // a strip not shown last or this frame
        for (int i = 0; i < n; i++)
            if (txt_seen[i] != txt_frame && (u16)(txt_frame - txt_seen[i]) > 2) { slot = i; break; }   // queued + shown frames keep theirs
        if (slot < 0) for (int i = 0; i < n; i++) if (txt_seen[i] != txt_frame) { slot = i; break; }
        if (slot < 0) return;
        txt_width[slot] = txt_render(s);
        txt_key[slot] = key;
        dma3_copy32((void *)&OBJ_TILES[(txt_tile(slot) - 512) * 8], txt_buf, 16 * 8);
    }
    txt_seen[slot] = txt_frame;
    int t = txt_tile(slot);
    for (int i = 0; i * 32 < txt_width[slot]; i++) obj_add(x + i * 32, y, 1, 1, t + i * 4, 0, 0);
}

void hud_text_center(int y, const char *s) { hud_text((240 - txt_width_of(s)) / 2, y, s); }
int hud_text_width(const char *s) { return txt_width_of(s); }

// Wide text (full-page overlays): the viewmodel's tiles become 19 more strips.
// The caller must not draw the viewmodel meanwhile; turning it off drops
// those strips and reloads the viewmodel frame.
void hud_text_wide(int on) {
    if (on == (txt_lines == TXT_MAX)) return;
    txt_lines = on ? TXT_MAX : TXT_LINES;
    for (int i = TXT_LINES; i < TXT_MAX; i++) { txt_key[i] = 0; txt_seen[i] = 0; }
    if (!on) loaded_frame = -1;
}

// The old 8x8 calls map onto the small font with a colour per bank.
static char *txt_colour(char *buf, const char *s, int pal) {
    buf[0] = pal == PAL_WHITE ? HUD_C_WHITE : pal == PAL_YELLOW ? HUD_C_GOLD : pal == PAL_RED ? HUD_C_RED :
             pal == PAL_GREY ? HUD_C_GREY : HUD_C_BLUE;
    int n = 1; while (*s && n < 46) buf[n++] = *s++;
    buf[n] = 0;
    return buf;
}
void obj_text(int x, int y, const char *s, int pal) { char b[48]; hud_text(x, y, txt_colour(b, s, pal)); }
void obj_text_center(int y, const char *s, int pal) { char b[48]; hud_text_center(y, txt_colour(b, s, pal)); }

// Nearest HUD bank colour to an RGB triple (kill feed names in armour colours).
int hud_colour(const u8 *rgb) {
    int best = HUD_C_WHITE, bd = 1 << 30;
    for (int i = 1; i < 16; i++) {
        u16 c = obj_hud_pal[i];
        int dr = (c & 31) * 8 - rgb[0], dg = ((c >> 5) & 31) * 8 - rgb[1], db = ((c >> 10) & 31) * 8 - rgb[2];
        int d = dr * dr * 2 + dg * dg * 4 + db * db * 3;
        int mx = (c & 31) > ((c >> 5) & 31) ? (c & 31) : ((c >> 5) & 31);
        if (((c >> 10) & 31) > mx) mx = (c >> 10) & 31;
        if (c && mx >= 20 && d < bd) { bd = d; best = i; }   // readable (bright) entries only
    }
    return best;
}

static void digits(int x, int y, int v, int width) {
    char b[8]; fmt_int(b, v);
    int n = 0; while (b[n]) n++;
    for (int i = n; i < width; i++) { x += 8; }
    for (int i = 0; i < n; i++) obj_add(x + i * 8, y, 0, 0, T_HUD + HUD_T_DIGITS + (b[i] - '0'), 0, 0);
}

EWRAM_BSS unsigned short dbg_vm_drawn;
void hud_draw(const HudState *h) {
    if (mounted_reticle != h->mounted_reticle) { mounted_reticle = h->mounted_reticle; weapon_pending = 1; }
    // Reticle centre (screen 120,80).
    if (mounted_reticle >= 0) obj_add(112, 72, 0, 1, T_WPN + HUD_ICON_TILES, 0, 0);
    else if (h->weapon >= 0 && !h->vm_hidden) obj_add(112, 72, 0, 1, T_WPN + HUD_ICON_TILES + (h->on_target ? 4 : 0), 0, 0);
    if (h->zoom > 1 && !h->vm_hidden) { char z[4] = { '0' + h->zoom, 'X', 0 }; obj_text(126, 90, z, PAL_CYAN); }
    // Shield bar top-right: caps + 6 segments; health bar below.
    int sx = 240 - 8 * 8 - 4;
    int cap_l = h->overshield > h->shield_max ? 14 : h->overshield > 0 ? 13 : h->shield_flash ? 15 : 0;
    int cap_r = h->overshield * 6 > 11 * h->shield_max ? 14 : h->overshield * 6 > 5 * h->shield_max ? 13 : h->shield_flash ? 15 : 0;
    obj_add(sx, 4, 0, 0, T_HUD + HUD_T_SHIELD_L, cap_l, 0);
    for (int i = 0; i < 6; i++) {
        // CE hud_unit: overshield layer k draws (vitality - k) of the bar over the shield in a fixed colour.
        int mid = i * h->shield_max + h->shield_max / 2;
        int full = h->shield * 6 > mid;
        int bank = h->overshield * 6 > mid + 6 * h->shield_max ? 14 : h->overshield * 6 > mid ? 13 : !full && h->shield_flash ? 15 : 0;
        obj_add(sx + 8 + i * 8, 4, 0, 0, T_HUD + (full || bank == 13 || bank == 14 ? HUD_T_SHIELD_FULL : HUD_T_SHIELD_EMPTY), bank, 0);
    }
    obj_add(sx + 56, 4, 0, 0, T_HUD + HUD_T_SHIELD_R, cap_r, 0);
    {   // health is always shown under the shield, as on Xbox
        obj_add(sx, 13, 0, 0, T_HUD + HUD_T_HEALTH_L, 0, 0);
        for (int i = 0; i < 6; i++) {
            int full = h->health * 6 > i * h->health_max + h->health_max / 2;
            obj_add(sx + 8 + i * 8, 13, 0, 0, T_HUD + (full ? HUD_T_HEALTH_FULL : HUD_T_HEALTH_EMPTY), 0, 0);
        }
        obj_add(sx + 56, 13, 0, 0, T_HUD + HUD_T_HEALTH_R, 0, 0);
    }
    // Ammo top-left: icon, loaded / reserve (energy weapons: battery %), heat bar, grenades.
    if (h->weapon >= 0 && !h->vm_hidden) {
        obj_add(4, 4, 1, 1, T_WPN, 0, 0);
        if (h->mag >= 0) digits(40, 4, h->mag, 3);
        if (h->reserve >= 0) {
            obj_add(68, 4, 0, 0, T_HUD + HUD_T_SLASH, 0, 0);
            digits(76, 4, h->reserve, 0);
        }
        if (h->heat >= 0) {                  // heat: 6 segments, red when overheated
            int n = (h->heat * 6 + 99) / 100;
            int pal = h->overheat ? PAL_RED : h->heat >= 67 ? PAL_YELLOW : PAL_CYAN;
            int bx = h->reserve >= 0 ? 46 : 58, by = h->reserve >= 0 ? 14 : 4;   // magazine weapons: beside the grenades
            for (int i = 0; i < 6; i++) obj_add(bx + i * 7, by, 0, 0, T_BAR + (i < n ? 0 : 1), pal, 0);
        }
    }
    obj_add(h->nade_type == 0 ? 2 : 22, 20, 0, 0, T_DOT, PAL_CYAN, 0);       // selected grenade: a dot under it
    obj_add(4, 14, 0, 0, T_HUD + HUD_T_FRAG, 0, 0);
    obj_add(12, 14, 0, 0, T_HUD + HUD_T_DIGITS + (h->frags % 10), 0, 0);
    obj_add(24, 14, 0, 0, T_HUD + HUD_T_PLASMA_NADE, 0, 0);
    obj_add(32, 14, 0, 0, T_HUD + HUD_T_DIGITS + (h->plasmas % 10), 0, 0);
    // Motion tracker bottom-left with dots.
    for (int i = 0; i < h->ndots; i++)
        obj_add(4 + 16 + h->dot_x[i] - 4, 160 - 36 + 16 + h->dot_y[i] - 4, 0, 0, T_DOT, h->dot_pal[i], 0);
    obj_add(4, 160 - 36, 0, 2, T_HUD + HUD_T_RADAR, 0, 1);
    // Viewmodel last so it sits under the HUD: 32x32 cells at the source framing.
    overlay_pending = h->vm_overlay;
    dbg_vm_drawn = h->weapon >= 0 && h->zoom <= 1 && !h->vm_hidden && !h->vm_overlay;
    if (h->vm_overlay) { vm_pending = 0; loaded_frame = -1; }
    if (dbg_vm_drawn) {
        int first, n, id;
        vm_frame_cells(h, &first, &n, &id);
        if (!vm_frame(id, first, n)) n = 0;
        vm_meter_update(h);
        const short *c = vm_cells[h->weapon] + first * 6;
        int base_tile = n ? c[4] : 0;
        // Suppress walk bob on full melee/reload animations and clamp edge-touching
        // idle/fire poses so no screen-cropped sprite edge ever pulls away from the border.
        static const u8 obj_w[12] = { 8, 16, 32, 64, 16, 32, 32, 64, 8, 8, 16, 32 };
        int bx = h->bob_x, by = h->bob_y;
        int is_anim = (h->fire_frame >= VM_MELEE_FIRST && h->fire_frame < VM_MELEE_FIRST + VM_MELEE_FRAMES)
                   || (h->fire_frame >= VM_RELOAD_FIRST && h->fire_frame < VM_ANIM_FRAMES);
        if (is_anim) {
            bx = 0; by = 0;
        } else if (n > 0) {
            int touch_l = 0, touch_r = 0, touch_t = 0;
            for (int i = 0; i < n; i++) {
                const short *cell = c + i * 6;
                int cw = obj_w[(cell[2] & 3) * 4 + (cell[3] & 3)];
                if (cell[0] <= 0) touch_l = 1;
                if (cell[0] + cw >= 240) touch_r = 1;
                if (cell[1] <= 0) touch_t = 1;
            }
            if (touch_t && by > 0) by = 0;
            if (touch_l && bx > 0) bx = 0;
            if (touch_r && bx < 0) bx = 0;
        }
        if (h->weapon == 1 && (h->fire_frame < 3 || (h->fire_frame >= VM_AR_FLASH_FIRST && h->fire_frame < VM_RELOAD_FIRST)))
            ar_screen_draw(h, bx, by);
        for (int i = 0; i < n; i++) {
            const short *cell = c + i * 6;
            int previous = nobj;
            obj_add(cell[0] + bx, cell[1] + by, cell[2], cell[3], T_VM + cell[4] - base_tile, 2, 2);
            if (h->vm_alpha && nobj > previous) oam_shadow[(nobj - 1) * 4] |= 0x0400;
        }
    }
}

void oam_end(void) {
    for (int i = nobj; i < 128; i++) oam_shadow[i * 4] = 0x0200;   // hidden
    __asm__ volatile("" ::: "memory");
    oam_ready = 1;
}

void hud_queue(void) {
    queued.tiles = vm_pending; queued.words = vm_pending_words;
    vm_pending = 0;
    queued.weapon = loaded_weapon;
    queued.mounted = mounted_reticle;
    queued.weapon_dirty = weapon_pending; weapon_pending = 0;
    queued.overlay = overlay_pending;
    for (int i = 0; i < 16; i++) queued.pal[i] = vm_palette[i];
    for (int i = 0; i < 3; i++) queued.ars[i] = ars_shown[i];
}

int hud_reload_stage_pending(void) { return queued.tiles == (const unsigned int *)VM_RELOAD_STAGE; }

void oam_commit(void) {
    int staged_reload = hud_reload_stage_pending();
    u32 reload_started = staged_reload ? timer_cycles() : 0;
    // DMA2 can read cartridge ROM (DMA0 cannot). DMA0 remains reserved for
    // EWRAM -> OAM, DMA1 feeds audio, and main-thread rendering owns DMA3.
    if (REG_VCOUNT < 160) dbg_vm_unsafe_uploads++;
    if (queued.overlay) {
        int mode = profile.sandbox_radial && !link_match.active ? 2 : 1;
        if (radial_loaded != mode) {
            obj_copy((void *)&OBJ_TILES[(T_RADIAL - 512) * 8], radial_tiles, RADIAL_TILE_COUNT * 8);
            if (mode == 2) obj_copy((void *)&OBJ_TILES[(T_RADIAL + W_RPAUSE * 4 - 512) * 8], radial_weapon_tiles, 32);
        }
        radial_loaded = mode;
    } else if (queued.tiles) {
        obj_copy((void *)&OBJ_TILES[(T_VM - 512) * 8], queued.tiles, queued.words);
        dbg_vm_last_src = (u32)queued.tiles; dbg_vm_last_words = queued.words;
        radial_loaded = 0; dbg_vm_uploads++;
    }
    if (queued.weapon >= 0) {
        for (int i = 0; i < 16; i++) PAL_OBJ[32 + i] = queued.pal[i];
        if (queued.weapon_dirty) {
            obj_copy((void *)&OBJ_TILES[(T_WPN - 512) * 8], &obj_hud_wpn_tiles[queued.weapon * HUD_WPN_TILES * 8], HUD_WPN_TILES * 8);
            if (queued.mounted >= 0) obj_copy((void *)&OBJ_TILES[(T_WPN + HUD_ICON_TILES - 512) * 8], &obj_vehicle_reticle_tiles[queued.mounted * 32], 32);
        }
    }
#if AR_SCREEN
    for (int i = 0; i < 3; i++) if (queued.ars[i] >= 0) {
        const unsigned int *src = i < 2 ? &ar_digit_tiles[queued.ars[i] * AR_DIGIT_TILES * 8] : &ar_arrow_tiles[queued.ars[i] * AR_ARROW_TILES * 8];
        int tile = T_ARS + (i < 2 ? i * AR_DIGIT_TILES : 2 * AR_DIGIT_TILES);
        obj_copy((void *)&OBJ_TILES[(tile - 512) * 8], src, (i < 2 ? AR_DIGIT_TILES : AR_ARROW_TILES) * 8);
    }
#endif
    if (staged_reload) {
        u32 elapsed = timer_cycles() - reload_started;
        if (elapsed > dbg_vm_reload_commit_max_cycles) dbg_vm_reload_commit_max_cycles = elapsed;
        if (REG_VCOUNT < 160) dbg_vm_reload_unsafe_commits++;
    }
    queued.tiles = 0;
}

void oam_hide_all(void) {
    for (int i = 0; i < 128; i++) { oam_shadow[i * 4] = 0x0200; OAM[i * 4] = 0x0200; }
}

// Radial ring: 8 plates on an ellipse round the reticle; the pointed plate pops
// outward with a pointer dot 45% of the way from the hub.
void hud_draw_radial(int pointed, u8 disabled, const char *label, const char *hint) {
    static const s8 dx[8] = { 0, 31, 44, 31, 0, -31, -44, -31 };
    static const s8 dy[8] = { -40, -28, 0, 28, 40, 28, 0, -28 };
    const int cx = 120, cy = 72;
    for (int i = 0; i < 8; i++) {
        int x = cx + dx[i], y = cy + dy[i];
        if (i == pointed) { x += dx[i] / 8; y += dy[i] / 8; }
        int bank = (disabled & (1 << i)) ? 11 : i == pointed ? 10 : 9;
        obj_add(x - 8, y - 8, 0, 1, T_RADIAL + i * 4, bank, 0);
    }
    if (pointed >= 0) obj_add(cx + dx[pointed] * 45 / 100 - 4, cy + dy[pointed] * 45 / 100 - 4, 0, 0, T_RADIAL + 32, 10, 0);
    if (label) obj_text_center(126, label, PAL_WHITE);
    if (hint) obj_text_center(136, hint, PAL_GREY);
}

// World dimming under the ring (darken) or flashlight (brighten), BG2 only.
// Semi-transparent OBJs (the camouflaged viewmodel) blend over BG2 and the
// backdrop, the second targets, whatever the BLDCNT mode.
void hud_world_blend(int dim, int flashlight, int vm_alpha, int flash) {
    u16 t2 = vm_alpha ? 0x2400 : 0;
    if (vm_alpha) REG_BLDALPHA = vm_alpha | ((16 - vm_alpha) << 8);
    if (dim) { REG_BLDCNT = 0x0004 | (3 << 6) | t2; REG_BLDY = 7; }
    else if (flashlight || flash) { REG_BLDCNT = 0x0004 | (2 << 6) | t2; REG_BLDY = flash > 5 || !flashlight ? flash : 5; }
    else REG_BLDCNT = t2;
}
