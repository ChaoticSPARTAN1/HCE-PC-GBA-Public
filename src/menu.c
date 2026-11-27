// Front end: title -> main menu -> Quick Battle setup / controls / credits.
#include "engine.h"
#include "hud.h"
#include "art_data.h"
#include "overhead_data.h"
#include "sfx_data.h"
#include "link.h"
#include "net.h"
#include "motion.h"
#include "controls.h"
#include "vehicle.h"
#include "map.h"

#define C_WHITE  (MENU_TEXT_BASE + 0)
#define C_CYAN   (MENU_TEXT_BASE + 1)
#define C_GREY   (MENU_TEXT_BASE + 2)
#define C_DARK   (MENU_TEXT_BASE + 3)
#define C_YELLOW (MENU_TEXT_BASE + 4)

static int page_sel;   // page being drawn

void music_play(void);
void music_update(void);
void music_stop(void);
void sfx_event(int event, s32 dist_q8, int prio);

// Baked animated background, ~10 fps; shares its palette with the text colours.
static void draw_anim(u16 *destination) {
    register const void *source __asm__("r0") = menu_anim_lz + menu_anim_offsets[(vblank_count / 6) % MENU_ANIM_FRAMES];
    register void *target __asm__("r1") = destination;
    __asm__ volatile("swi 0x12" : "+r"(source), "+r"(target) : : "r2", "r3", "memory");
}

static u8 menu_background_ready;
void menu_background_invalidate(void) { menu_background_ready = 0; }
static void menu_background_copy(u16 *destination, const u16 *source) {
    // Retain the results screen's short DMA bursts so link IRQs stay timely.
    for (int k = 0; k < 8; k++) dma3_copy32(destination + k * 2400, source + k * 2400, 1200);
}

// Menu and match rendering are mutually exclusive. Decode once into the existing
// texture cache, then retain the original DMA speed for interactive menu frames.
// map_select invalidates this cache and rebuilds every world texture on entry.
void menu_background(u16 *destination) {
    u16 *cache = render_menu_buffer();
    if (cache && menu_background_ready) {
        menu_background_copy(destination, cache);
        return;
    }
    const u8 *source = menu_bitmap_lz + 4;
    volatile u16 *out = cache ? cache : destination;
    unsigned at = 0;
    u16 pending = 0;
    while (at < 240 * 160) {
        unsigned flags = *source++;
        for (unsigned bit = 128; bit && at < 240 * 160; bit >>= 1) {
            unsigned count = 1, distance = 0;
            if (flags & bit) {
                unsigned ref = (source[0] << 8) | source[1]; source += 2;
                count = (ref >> 12) + 3; distance = (ref & 4095) + 1;
            }
            while (count--) {
                // The producer forbids distance 1: references always point to
                // committed halfwords, including overlapping copy sequences.
                unsigned old = at - distance;
                u16 value = distance ? (out[old >> 1] >> ((old & 1) * 8)) & 255 : *source++;
                if (at & 1) out[at >> 1] = pending | (value << 8);
                else pending = value;
                at++;
            }
        }
    }
    if (cache) {
        menu_background_ready = 1;
        menu_background_copy(destination, cache);
    }
}

static u16 *menu_page(void) { return (u16 *)(page_sel ? VRAM_PAGE1 : VRAM); }
static void menu_show(void) {
    video_wait_vblank();
    if (page_sel) REG_DISPCNT |= DCNT_PAGE; else REG_DISPCNT &= ~DCNT_PAGE;
    page_sel ^= 1;
}

static void menu_video(const u16 *pal) {
    video_init_menu(pal);
}

static void fill_rect(u16 *pg, int x, int y, int w, int h, u8 c) {
    u16 cc = c | (c << 8);
    for (int yy = y; yy < y + h; yy++) for (int xx = x & ~1; xx < x + w; xx += 2) pg[(yy * 240 + xx) >> 1] = cc;
}

static void wait_tick(void) { video_wait_vblank(); video_wait_vblank(); music_update(); input_frame(); }

static void title_screen(void) {
    menu_video(menu_anim_pal);
    music_play();
    for (int t = 0;; t++) {
        u16 *pg = menu_page();
        draw_anim(pg);
        if ((t / 15) & 1) text_draw_center(pg, 128, "PRESS START", C_WHITE);
        menu_show();
        wait_tick();
        if (key_hit & (KEY_START | KEY_A)) { sfx(SFX_MENU_OK, 0); return; }
    }
}

// Xbox main-menu list: Halo-blue items at the source rows over the animated
// ring scene; the focused row gets the lit bar and white text.
static int list_menu(const char *title, const char *const *items, int n, const u8 *disabled, int *sel) {
    menu_video(menu_anim_pal);
    (void)title;
    for (;;) {
        u16 *pg = menu_page();
        draw_anim(pg);
        for (int i = 0; i < n; i++) {
            int y = MENU_ITEM_Y + i * MENU_ITEM_DY;
            int w = text_width(items[i]) + 6;
            if (w < MENU_HL_W) w = MENU_HL_W;
            if (i == *sel) fill_rect(pg, MENU_HL_X, y - 2, w, MENU_HL_H - 1, C_DARK);
            text_draw(pg, MENU_ITEM_X, y, items[i], disabled && disabled[i] ? C_GREY : (i == *sel ? C_WHITE : C_CYAN));
        }
        if (disabled && disabled[*sel]) text_draw_center(pg, 152, "NOT IN THIS BUILD YET", C_GREY);
        menu_show();
        wait_tick();
        if (key_hit & KEY_UP) { *sel = (*sel + n - 1) % n; sfx(SFX_MENU_MOVE, 0); }
        if (key_hit & KEY_DOWN) { *sel = (*sel + 1) % n; sfx(SFX_MENU_MOVE, 0); }
        if (key_hit & KEY_B) { sfx_event(EV_MENU_BACK, 0, 3); return -1; }
        if (key_hit & (KEY_A | KEY_START)) {
            if (disabled && disabled[*sel]) sfx_event(EV_MENU_ERROR, 0, 3);
            else { sfx(SFX_MENU_OK, 0); return *sel; }
        }
    }
}

// Map card: the cooked 96x64 preview (menu palette), else a dark plate.
static void draw_map_card(u16 *pg, int mx, int my, int m) {
    const u8 *pv = map_table[m]->preview;
    if (!pv) {
        fill_rect(pg, mx, my, 96, 64, C_DARK);
        text_draw(pg, mx + (96 - text_width("NO PREVIEW")) / 2, my + 28, "NO PREVIEW", C_GREY);
        return;
    }
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 96; x += 2)
            pg[((my + y) * 240 + mx + x) >> 1] = pv[y * 96 + x] | (pv[y * 96 + x + 1] << 8);
}

// Map name in at most two lines of a w-pixel column (split at the last space that fits).
static void draw_map_name(u16 *pg, int x, int y, int w, const char *s, u8 col) {
    char a[24]; int n = 0, cut = -1;
    while (s[n] && n < 23) { a[n] = s[n]; n++; }
    a[n] = 0;
    if (text_width(a) <= w) { text_draw(pg, x, y, a, col); return; }
    for (int i = 0; i < n; i++) if (a[i] == ' ') { a[i] = 0; if (text_width(a) <= w) cut = i; a[i] = ' '; }
    if (cut < 0) { text_draw(pg, x, y, a, col); return; }
    a[cut] = 0;
    text_draw(pg, x, y, a, col);
    text_draw(pg, x, y + 10, a + cut + 1, col);
}

// Starting weapons (game.c weapon ids), short names for the setup column.
#define NUM_WEAPONS 10
static const char *const gun_names[NUM_WEAPONS + 1] = { "PISTOL", "AR", "SNIPER", "ROCKETS", "NEEDLER", "PL.RIFLE",
                                                         "SHOTGUN", "PL.PISTOL", "FUEL ROD", "FLAMER", "NONE" };

// VEHICLE OPTIONS: Halo PC's game-variant vehicle options, names as in its ui.map.
static const char *const vset_names[VSET_COUNT] = { "DEFAULT", "NONE", "WARTHOGS", "GHOSTS", "SCORPIONS",
                                                    "ROCKET HOGS", "BANSHEES", "GUN TURRETS", "CUSTOM" };
static const char *const vset_short[VSET_COUNT] = { "DEF", "NONE", "HOG", "GHOST", "TANK", "RHOG", "BANSH", "TURR", "CUST" };
static const char *const vtype_names[VCUSTOM_TYPES] = { "WARTHOG:", "GHOST:", "SCORPION:", "ROCKET WARTHOG:", "BANSHEE:", "GUN TURRET:" };
static const char *const vresp_names[VRESPAWN_OPTS] = { "NEVER", "30 SECONDS", "60 SECONDS", "90 SECONDS", "2 MINUTES", "3 MINUTES", "5 MINUTES" };
static void veh_summary(char *out, const VehSettings *v) {     // "DEF/DEF"
    int k = 0;
    for (const char *s = vset_short[v->vset[0] % VSET_COUNT]; *s; s++) out[k++] = *s;
    out[k++] = '/';
    for (const char *s = vset_short[v->vset[1] % VSET_COUNT]; *s; s++) out[k++] = *s;
    out[k] = 0;
}
// SIDE (red/blue team), its VEHICLE SET, the CUSTOM counts (0..4 each) and
// VEHICLE RESPAWN TIME. poll runs once a frame (the lobby keeps its link alive).
// Keep the user's requested counts across map changes, but show/edit only what
// the current map's actual source-supported parking records can accommodate.
static int vehicle_option_count(int requested, int capacity) {
    return requested < capacity ? requested : capacity;
}
static void vehicle_options(VehSettings *vs, int map, void (*poll)(void)) {
    int sel = 0, side = 0;
    int enabled = 0;
    for (int team = 0; team < 2; team++)
        for (int type = 0; type < VEH_TYPES; type++) enabled += veh_custom_capacity(map, team, type);
    if (!enabled) {
        // Keep the chosen outdoor settings while showing why they are inactive.
        for (;;) {
            u16 *pg = menu_page(); menu_background(pg);
            text_draw(pg, 16, 12, "VEHICLE OPTIONS", C_YELLOW);
            text_draw_center(pg, 62, "NO VEHICLES ON THIS MAP", C_GREY);
            text_draw_center(pg, 80, "INDOOR / SMALL MAP", C_GREY);
            text_draw_center(pg, 102, "OUTDOOR SETTINGS RETAINED", C_CYAN);
            text_draw(pg, 10, 146, "A/B BACK", C_GREY);
            menu_show(); wait_tick(); if (poll) poll();
            if (key_hit & (KEY_A | KEY_B)) { sfx(SFX_MENU_OK, 0); return; }
        }
    }
    for (;;) {
        int custom = vs->vset[side] == VSET_CUSTOM, rows = 3 + (custom ? VCUSTOM_TYPES + 1 : 0);
        int wanted = 0;
        for (int team = 0; team < 2; team++) if (vs->vset[team] == VSET_CUSTOM) {
            wanted += vehicle_option_count(vs->wraith[team], veh_custom_capacity(map, team, VT_WRAITH));
            for (int k = 0; k < VCUSTOM_TYPES; k++)
                wanted += vehicle_option_count(vs->vcount[team][k], veh_custom_capacity(map, team, vset_type[k]));
        }
        u8 counted[2][VEH_TYPES] = { { 0 } };
        for (int i = 0; i < veh_nplaces[map]; i++) if (!(veh_places[map][i].flags & VEH_PLACE_CUSTOM))
            wanted += veh_spawn_allowed(map, i, vs, GT_SLAYER, counted);
        if (sel >= rows) sel = rows - 1;
        u16 *pg = menu_page();
        menu_background(pg);
        text_draw(pg, 16, 12, "VEHICLE OPTIONS", C_YELLOW);
        fill_rect(pg, 16, 23, 208, 1, C_CYAN);
        char cb[12];
        for (int i = 0; i < rows; i++) {
            int y = 28 + i * 10;
            const char *l, *v;
            int available = 1;
            if (i == 0) { l = "SIDE:"; v = side ? "BLUE TEAM" : "RED TEAM"; }
            else if (i == 1) { l = "VEHICLE SET:"; v = vset_names[vs->vset[side] % VSET_COUNT]; }
            else if (i == rows - 1) { l = "RESPAWN TIME:"; v = vresp_names[vs->vresp % VRESPAWN_OPTS]; }
            else {
                int extra = i == 2 + VCUSTOM_TYPES;
                int type = extra ? VT_WRAITH : vset_type[i - 2];
                int capacity = veh_custom_capacity(map, side, type);
                int count = vehicle_option_count(extra ? vs->wraith[side] : vs->vcount[side][i - 2], capacity);
                available = capacity != 0;
                l = extra ? "WRAITH:" : vtype_names[i - 2];
                fmt_int(cb, count); cb[1] = '/'; cb[2] = '0' + capacity; cb[3] = 0; v = cb;
            }
            if (i == sel) fill_rect(pg, 6, y - 2, 228, 11, C_DARK);
            text_draw(pg, 10, y, l, available && i == sel ? C_WHITE : C_GREY);
            text_draw(pg, 140, y, v, available ? C_CYAN : C_GREY);
        }
        if (custom) {
            text_draw(pg, 10, 133, wanted > VEH_MAX ? "32 LIMIT - RED/BLUE FAIR" : "COUNT / MAP LIMIT - 32 TOTAL", wanted > VEH_MAX ? C_YELLOW : C_GREY);
        }
        text_draw(pg, 10, 146, "<> CHANGE  A/B DONE", C_GREY);
        menu_show();
        wait_tick();
        if (poll) poll();
        if (key_hit & KEY_UP) { sel = (sel + rows - 1) % rows; sfx(SFX_MENU_MOVE, 0); }
        if (key_hit & KEY_DOWN) { sel = (sel + 1) % rows; sfx(SFX_MENU_MOVE, 0); }
        int d = (key_hit & KEY_RIGHT) ? 1 : (key_hit & KEY_LEFT) ? -1 : 0;
        if (d) {
            int available = 1;
            if (sel == 0) side ^= 1;
            else if (sel == 1) vs->vset[side] = (vs->vset[side] + d + VSET_COUNT) % VSET_COUNT;
            else if (sel == rows - 1) vs->vresp = (vs->vresp + d + VRESPAWN_OPTS) % VRESPAWN_OPTS;
            else if (custom) {
                int extra = sel == 2 + VCUSTOM_TYPES;
                int type = extra ? VT_WRAITH : vset_type[sel - 2];
                int capacity = veh_custom_capacity(map, side, type);
                u8 *count = extra ? &vs->wraith[side] : &vs->vcount[side][sel - 2];
                available = capacity != 0;
                int value = vehicle_option_count(*count, capacity) + d;
                if (available && (d < 0 || wanted < VEH_MAX) && value >= 0 && value <= capacity) *count = value;
            }
            if (available) sfx(SFX_MENU_MOVE, 0);
            else sfx_event(EV_MENU_ERROR, 0, 3);
        }
        if (key_hit & (KEY_A | KEY_B)) { sfx(SFX_MENU_OK, 0); return; }
    }
}

__attribute__((noinline)) static int quick_battle(void) {
    static const char *const diffs[4] = { "EASY", "NORMAL", "HEROIC", "LEGENDARY" };
    static const u8 limits[5] = { 5, 10, 15, 25, 50 };
    enum { ROWS = 11, R_START = 11 };
    int sel = R_START;
    int li = 2;
    for (int i = 0; i < 5; i++) if (limits[i] == setup.score_limit) li = i;
    menu_video(menu_pal);
    for (;;) {
        u16 *pg = menu_page();
        menu_background(pg);
        text_draw(pg, 16, 12, "QUICK BATTLE", C_YELLOW);
        fill_rect(pg, 16, 23, 208, 1, C_CYAN);
        if (setup.map >= MAP_COUNT) setup.map = 0;
        draw_map_card(pg, 128, 30, setup.map);
        fill_rect(pg, 128, 96, 96, 1, C_CYAN);
        draw_map_name(pg, 128, 100, 96, map_table[setup.map]->name, C_WHITE);
        text_draw(pg, 128, 122, "2-4 PLAYERS", C_GREY);
        char b[16];
        // STARTING WEAPONS: GUN 1 / GUN 2 (default assault rifle + pistol; GUN 2 may be NONE)
        // VEHICLES: Halo PC's game-variant vehicle options (A or <> opens VEHICLE OPTIONS)
        // SUICIDE: the suicide penalty (CE Slayer: a suicide or fall costs a kill), saved in the profile
        // LADDERS: LIFT (Halo 2 style lift, the user's design) or CLASSIC (CE climbing), saved in the profile
        const char *labels[ROWS] = { "MAP", "GAME", "BOTS", "SKILL", "SCORE", "GUN 1", "GUN 2", "VEHICLES", "SUICIDE", "LADDERS", "PISTOL" };
        const char *vals[ROWS];
        char mb[12]; fmt_int(mb, setup.map + 1);
        { int k = 0; while (mb[k]) k++; const char *of = " OF "; for (int j = 0; of[j]; j++) mb[k++] = of[j]; fmt_int(mb + k, MAP_COUNT); }
        vals[0] = mb; vals[1] = "SLAYER";
        fmt_int(b, setup.bots); vals[2] = b;
        vals[3] = diffs[setup.difficulty];
        char s2[8]; fmt_int(s2, limits[li]); vals[4] = s2;
        vals[5] = gun_names[setup.loadout[0] < NUM_WEAPONS ? setup.loadout[0] : 1];
        vals[6] = gun_names[setup.loadout[1] < NUM_WEAPONS ? setup.loadout[1] : NUM_WEAPONS];
        char vsb[16]; veh_summary(vsb, &setup.veh); vals[7] = vsb;
        vals[8] = setup.suicide_penalty ? "ON" : "OFF";
        vals[9] = setup.ladders == LADDERS_CLASSIC ? "CLASSIC" : "LIFT";
        vals[10] = setup.pistol_auto ? "AUTO" : "SEMI";
        for (int i = 0; i < ROWS; i++) {
            int y = 25 + i * 8;
            if (i == sel) fill_rect(pg, 6, y - 2, 118, 11, C_DARK);
            text_draw(pg, 10, y, labels[i], i == sel ? C_WHITE : C_GREY);
            text_draw(pg, i >= 7 ? 74 : i >= 5 ? 58 : 56, y, vals[i], i == 1 ? C_GREY : C_CYAN);
        }
        if (sel == 8) text_draw_center(pg, 135, setup.suicide_penalty ? "SUICIDE PENALTY: ON (-1)" : "SUICIDE PENALTY: OFF", C_GREY);
        if (sel == 9) text_draw_center(pg, 135, setup.ladders == LADDERS_CLASSIC ? "LADDERS: CLIMB (CE)" : "LADDERS: LIFT YOU UP", C_GREY);
        int sy = 122;
        if (sel == R_START) fill_rect(pg, 6, sy - 4, 118, 16, C_DARK);
        text_draw(pg, 18, sy, "START GAME", sel == R_START ? C_YELLOW : C_WHITE);
        text_draw(pg, 10, 146, "A START  B BACK  <> CHANGE", C_GREY);
        menu_show();
        wait_tick();
        // The game type is fixed in this slice (row 1); the map and rows 2..9 are selectable.
        if (key_hit & KEY_UP) { sel = sel == 0 ? R_START : sel == 2 ? 0 : sel - 1; sfx(SFX_MENU_MOVE, 0); }
        if (key_hit & KEY_DOWN) { sel = sel == R_START ? 0 : sel == 0 ? 2 : sel + 1; sfx(SFX_MENU_MOVE, 0); }
        int d = (key_hit & KEY_RIGHT) ? 1 : (key_hit & KEY_LEFT) ? -1 : 0;
        if (d) {
            if (sel == 0) setup.map = (setup.map + d + MAP_COUNT) % MAP_COUNT;
            if (sel == 7) { vehicle_options(&setup.veh, setup.map, 0); menu_video(menu_pal); }
            if (sel == 2) { int v = setup.bots + d; if (v >= 1 && v <= 3) setup.bots = v; }
            if (sel == 3) { int v = setup.difficulty + d; if (v >= 0 && v <= 3) setup.difficulty = v; }
            if (sel == 4) { int v = li + d; if (v >= 0 && v <= 4) li = v; }
            if (sel == 5) {                    // GUN 1 cycles the 10 weapons, skipping GUN 2's
                int v = setup.loadout[0] < NUM_WEAPONS ? setup.loadout[0] : 1;
                do v = (v + d + NUM_WEAPONS) % NUM_WEAPONS; while (v == setup.loadout[1]);
                setup.loadout[0] = v;
            }
            if (sel == 6) {                    // GUN 2: the 10 weapons or NONE (index 10 = 255)
                int v = setup.loadout[1] < NUM_WEAPONS ? setup.loadout[1] : NUM_WEAPONS;
                do v = (v + d + NUM_WEAPONS + 1) % (NUM_WEAPONS + 1); while (v == setup.loadout[0]);
                setup.loadout[1] = v == NUM_WEAPONS ? 255 : v;
            }
            if (sel == 8) setup.suicide_penalty ^= 1;
            if (sel == 9) setup.ladders ^= 1;
            if (sel == 10) setup.pistol_auto ^= 1;
            setup.score_limit = limits[li];
            sfx(SFX_MENU_MOVE, 0);
        }
        if ((key_hit & (KEY_B | KEY_START)) || ((key_hit & KEY_A) && sel == R_START)) {
            if (profile.suicide_penalty != setup.suicide_penalty || profile.ladders != setup.ladders || profile.pistol_auto != setup.pistol_auto) {
                profile.suicide_penalty = setup.suicide_penalty; profile.ladders = setup.ladders; profile.pistol_auto = setup.pistol_auto; profile_save();
            }
        }
        if (key_hit & KEY_B) { sfx_event(EV_MENU_BACK, 0, 3); return 0; }
        if ((key_hit & KEY_A) && sel == 7) { vehicle_options(&setup.veh, setup.map, 0); menu_video(menu_pal); continue; }
        if ((key_hit & KEY_START) || ((key_hit & KEY_A) && sel == R_START)) { sfx(SFX_MENU_OK, 0); return 1; }
    }
}

// Player profile, like the original: rotating soldier preview recoloured
// live, armour colour and an 11-character name, saved to SRAM. The preview is
// OBJ sprites (8 facings, one resident at a time) over the menu bitmap.
static void preview_facing(int f) {
    dma3_copy32((void *)OBJ_TILES, &profile_preview_tiles[f * 96 * 8], 96 * 8);
}

__attribute__((noinline)) static void name_keyboard(char *name) {
    static const char keys[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-. ";
    const int cols = 10, nkeys = sizeof(keys) - 1, total = nkeys + 2;   // + DEL, DONE
    int sel = 0, len = 0;
    while (name[len]) len++;
    for (;;) {
        u16 *pg = menu_page();
        draw_anim(pg);
        text_draw(pg, 96, 62, "NAME", C_YELLOW);
        fill_rect(pg, 134, 60, 96, 12, C_DARK);
        text_draw(pg, 136, 62, name, C_WHITE);
        if ((vblank_count >> 4) & 1) text_draw(pg, 136 + len * 8, 62, "_", C_CYAN);
        for (int k = 0; k < total; k++) {
            int x = 92 + (k % cols) * 14, y = 82 + (k / cols) * 14;
            const char *lab; char one[2] = { 0, 0 };
            if (k < nkeys) { one[0] = keys[k] == ' ' ? '_' : keys[k]; lab = one; }
            else lab = k == nkeys ? "DEL" : "DONE";
            if (k == sel) fill_rect(pg, x - 2, y - 2, k < nkeys ? 12 : text_width(lab) + 4, 12, C_DARK);
            text_draw(pg, x, y, lab, k == sel ? C_WHITE : C_CYAN);
        }
        text_draw_center(pg, 148, "A TYPE  B DELETE  START DONE", C_GREY);
        menu_show();
        wait_tick();
        if (key_hit & KEY_LEFT) { sel = (sel + total - 1) % total; sfx(SFX_MENU_MOVE, 0); }
        if (key_hit & KEY_RIGHT) { sel = (sel + 1) % total; sfx(SFX_MENU_MOVE, 0); }
        if (key_hit & KEY_UP) { sel = (sel + total - cols) % total; sfx(SFX_MENU_MOVE, 0); }
        if (key_hit & KEY_DOWN) { sel = (sel + cols) % total; sfx(SFX_MENU_MOVE, 0); }
        if ((key_hit & KEY_B) || ((key_hit & KEY_A) && sel == nkeys)) {
            if (len) { name[--len] = 0; sfx_event(EV_MENU_BACK, 0, 3); }
        } else if ((key_hit & KEY_START) || ((key_hit & KEY_A) && sel == nkeys + 1)) {
            if (len) { sfx(SFX_MENU_OK, 0); return; }
            sfx_event(EV_MENU_ERROR, 0, 3);
        } else if ((key_hit & KEY_A) && sel < nkeys) {
            if (len < 11) { name[len++] = keys[sel]; name[len] = 0; sfx(SFX_MENU_MOVE, 0); }
            else sfx_event(EV_MENU_ERROR, 0, 3);
        }
    }
}

__attribute__((noinline)) static void profile_page(void) {
    menu_video(menu_anim_pal);
    REG_DISPCNT |= DCNT_OBJ | DCNT_OBJ_1D;
    for (int i = 0; i < 16; i++) PAL_OBJ[i] = profile_preview_pal[i];
    PlayerProfile edit = profile;
    int row = 0, facing = -1;
    for (;;) {
        int f = (vblank_count / 10) & 7;                // turn the preview like the original
        if (f != facing) { facing = f; preview_facing(f); }
        armor_ramp(edit.armor, &PAL_OBJ[1]);           // keys 1..3 take the chosen colour
        OAM[0] = 62 | (0 << 14); OAM[1] = 16 | (3 << 14); OAM[2] = 512;        // 64x64 top (bitmap modes: tiles from 512)
        OAM[4] = 126 | (1 << 14); OAM[5] = 16 | (3 << 14); OAM[6] = 576;        // 64x32 legs (wide)
        for (int i = 2; i < 128; i++) OAM[i * 4] = 0x0200;
        u16 *pg = menu_page();
        draw_anim(pg);
        text_draw(pg, 96, 64, "PLAYER PROFILE", C_YELLOW);
        static const char *const rows[3] = { "NAME", "COLOR", "SAVE" };
        for (int r = 0; r < 3; r++) {
            int y = 82 + r * 18;
            if (r == row) fill_rect(pg, 92, y - 3, 144, 14, C_DARK);
            text_draw(pg, 96, y, rows[r], r == row ? C_WHITE : C_CYAN);
        }
        text_draw(pg, 144, 82, edit.name, C_WHITE);
        text_draw(pg, 144, 100, "<", C_CYAN);
        text_draw(pg, 156, 100, armor_names[edit.armor], C_WHITE);
        text_draw(pg, 156 + text_width(armor_names[edit.armor]) + 4, 100, ">", C_CYAN);
        text_draw_center(pg, 148, "A SELECT  B BACK", C_GREY);
        menu_show();
        wait_tick();
        if (key_hit & KEY_UP) { row = (row + 2) % 3; sfx(SFX_MENU_MOVE, 0); }
        if (key_hit & KEY_DOWN) { row = (row + 1) % 3; sfx(SFX_MENU_MOVE, 0); }
        if (row == 1 && (key_hit & KEY_LEFT)) { edit.armor = (edit.armor + ARMOR_COLOURS - 1) % ARMOR_COLOURS; sfx(SFX_MENU_MOVE, 0); }
        if (row == 1 && (key_hit & KEY_RIGHT)) { edit.armor = (edit.armor + 1) % ARMOR_COLOURS; sfx(SFX_MENU_MOVE, 0); }
        if ((key_hit & KEY_A) && row == 0) { sfx(SFX_MENU_OK, 0); name_keyboard(edit.name); }
        if ((key_hit & KEY_A) && row == 2) { profile = edit; profile_save(); sfx(SFX_MENU_OK, 0); break; }
        if (key_hit & KEY_B) { sfx_event(EV_MENU_BACK, 0, 3); break; }
    }
    for (int i = 0; i < 128; i++) OAM[i * 4] = 0x0200;
    REG_DISPCNT &= ~DCNT_OBJ;
}

static void text_page(const char *title, const char *const *lines, int n) {
    menu_video(menu_pal);
    u16 *pg = menu_page();
    menu_background(pg);
    text_draw(pg, 16, 16, title, C_YELLOW);
    fill_rect(pg, 16, 27, 208, 1, C_CYAN);
    int dy = n > 10 ? 9 : 11, y0 = n > 10 ? 34 : 38;
    for (int i = 0; i < n; i++) text_draw(pg, 16, y0 + i * dy, lines[i], lines[i][0] == '-' ? C_GREY : C_WHITE);
    text_draw_center(pg, 146, "B BACK", C_GREY);
    menu_show();
    for (;;) { wait_tick(); if (key_hit & (KEY_A | KEY_B | KEY_START)) { sfx(SFX_MENU_MOVE, 0); return; } }
}

// CREDITS (main menu, below GAME DEMOS; also under SETTINGS): the menu's small Halo-blue
// font, scrolled a line at a time with UP/DOWN (L/R a page), B back. No original-game
// staff section: the owned caches hold no credits text (the game plays its credits as a
// movie), so nothing is listed from memory.
static const char *const credit_lines[] = {
    "HCE+PC GBA", "BY CHAOTICSPARTAN1", "AND CONTRIBUTORS", "A FREE FAN PROJECT", "",
    "LINK: GBA-LINK-CONNECTION", "- MIT, (C) RODRIGO ALFONSO", "",
    "MAP DATA FROM YOUR OWN", "LEGALLY OBTAINED COPIES", "",
    "NOT AFFILIATED WITH", "MICROSOFT" };
#define CREDIT_LINES ((int)(sizeof(credit_lines) / sizeof(credit_lines[0])))
#define CREDIT_ROWS 9
EWRAM_BSS volatile u16 dbg_credits_top;      // harness: first line shown (read back)
__attribute__((noinline)) static void credits_page(void) {
    menu_video(menu_pal);
    int top = 0, last = CREDIT_LINES - CREDIT_ROWS;
    for (;;) {
        u16 *pg = menu_page();
        menu_background(pg);
        text_draw(pg, 16, 16, "CREDITS", C_YELLOW);
        fill_rect(pg, 16, 27, 208, 1, C_CYAN);
        for (int i = 0; i < CREDIT_ROWS && top + i < CREDIT_LINES; i++) {
            const char *s = credit_lines[top + i];
            text_draw(pg, 16, 34 + i * 11, s, s[0] == '-' ? C_GREY : top + i < 3 ? C_WHITE : C_CYAN);
        }
        if (top > 0) text_draw(pg, 228, 34, "^", C_GREY);
        if (top < last) text_draw(pg, 228, 34 + (CREDIT_ROWS - 1) * 11, "v", C_GREY);
        text_draw_center(pg, 146, top < last ? "UP/DOWN SCROLL  B BACK" : "B BACK", C_GREY);
        dbg_credits_top = top;
        menu_show();
        wait_tick();
        int d = (key_hit & KEY_DOWN) ? 1 : (key_hit & KEY_UP) ? -1 : (key_hit & KEY_R) ? CREDIT_ROWS : (key_hit & KEY_L) ? -CREDIT_ROWS : 0;
        if (d) {
            int v = top + d; v = v < 0 ? 0 : v > last ? last : v;
            if (v != top) { top = v; sfx(SFX_MENU_MOVE, 0); }
        }
        if (key_hit & (KEY_B | KEY_A | KEY_START)) { sfx_event(EV_MENU_BACK, 0, 3); return; }
    }
}

// The label is derived from the actual options; CUSTOM never changes them.
static void quality_step(int direction) {
    int quality=profile_quality_current();
    if (quality==QUALITY_CUSTOM) quality=direction<0 ? QUALITY_CINEMATIC : QUALITY_SUPER_LOW;
    else quality=(quality+QUALITY_PRESETS+direction)%QUALITY_PRESETS;
    profile_quality_apply(quality);
}

EWRAM_BSS u8 dbg_performance_row, dbg_performance_top, dbg_quality_preset, dbg_settings_row;

// Keep the global quality selector first, visible without opening a submenu.
static int settings_menu(int *selection) {
    static const char *const items[5]={0,"PLAYER PROFILE","CONTROLS","PERFORMANCE","SANDBOX"};
    int dirty=0;
    menu_video(menu_anim_pal);
    for (;;) {
        u16 *pg=menu_page();
        draw_anim(pg);
        char quality[28]; int at=0;
        const char *prefix="QUALITY: ", *name=quality_names[profile_quality_current()];
        while (*prefix) quality[at++]=*prefix++;
        while (*name) quality[at++]=*name++;
        quality[at]=0;
        for (int i=0;i<5;i++) {
            const char *label=i ? items[i] : quality;
            int y=MENU_ITEM_Y+i*MENU_ITEM_DY, width=text_width(label)+6;
            if (width<MENU_HL_W) width=MENU_HL_W;
            if (i==*selection) fill_rect(pg,MENU_HL_X,y-2,width,MENU_HL_H-1,C_DARK);
            text_draw(pg,MENU_ITEM_X,y,label,i==*selection ? C_WHITE:C_CYAN);
        }
        text_draw_center(pg,146,*selection ? "A SELECT  B BACK" : "<> PRESET  A DETAILS  B BACK",C_GREY);
        dbg_settings_row=*selection; dbg_quality_preset=profile_quality_current();
        menu_show(); wait_tick();
        if (key_hit&KEY_UP) {*selection=(*selection+4)%5; sfx(SFX_MENU_MOVE,0);}
        if (key_hit&KEY_DOWN) {*selection=(*selection+1)%5; sfx(SFX_MENU_MOVE,0);}
        if (!*selection && (key_hit&(KEY_LEFT|KEY_RIGHT))) {
            quality_step(key_hit&KEY_LEFT ? -1:1); dirty=1; sfx(SFX_MENU_MOVE,0);
        }
        if (key_hit&KEY_B) {
            if (dirty) profile_save();
            sfx_event(EV_MENU_BACK,0,3); return -1;
        }
        if (key_hit&(KEY_A|KEY_START)) {
            if (dirty) profile_save();
            sfx(SFX_MENU_OK,0); return *selection;
        }
    }
}

__attribute__((noinline)) static void performance_page(void) {
    enum { PERF_ROWS=6, PERF_VISIBLE=5 };
    static const char *const labels[PERF_ROWS]={"QUALITY","VEHICLES","WORLD VIEW","SURFACE DETAIL","IMPACT FX","DECALS"};
    static const char *const tiers[VEH_DETAIL_LEVELS]={"CINEMATIC","HIGH","MEDIUM","LOW","SUPER LOW"};
    static const char *const sizes[3]={"120 X 80","108 X 72","96 X 64"};
    static const char *const present[PRESENT_LEVELS]={"OFF","NEAR","FULL"};
    static const char *const help[PERF_ROWS]={
        "PRESETS SET EVERY VISUAL OPTION", "SUPER LOW ALWAYS USES SPRITES", "HUD STAYS AT FULL RESOLUTION",
        "SOURCE GROUND TEXTURE DETAIL", "NEAR: COSMETIC IMPACTS IN 8WU", "NEAR: SURFACE MARKS IN 8WU"};
    int dirty=0,row=0,top=0,repeat=0;
    menu_video(menu_pal);
    for (;;) {
        if (row<top) top=row;
        if (row>=top+PERF_VISIBLE) top=row-PERF_VISIBLE+1;
        u16 *pg=menu_page();
        menu_background(pg);
        text_draw(pg,16,6,"PERFORMANCE",C_YELLOW);
        fill_rect(pg,16,20,208,1,C_CYAN);
        const char *values[PERF_ROWS]={quality_names[profile_quality_current()],tiers[profile.vehicle_detail],
            sizes[profile.view_scale],profile.ground_detail ? "ON":"OFF",
            present[profile.effects_quality],present[profile.decal_quality]};
        for (int i=0;i<PERF_VISIBLE && top+i<PERF_ROWS;i++) {
            int r=top+i,y=32+i*16;
            if (r==row) fill_rect(pg,6,y-2,222,13,C_DARK);
            text_draw(pg,8,y,r==row ? ">":" ",C_CYAN);
            text_draw(pg,18,y,labels[r],r==row ? C_WHITE:C_GREY);
            text_draw(pg,140,y,values[r],r==row ? C_YELLOW:C_CYAN);
        }
        // A small proportional thumb plus arrows shows content above/below.
        fill_rect(pg,233,30,2,78,C_DARK);
        fill_rect(pg,233,30+top*78/PERF_ROWS,2,78*PERF_VISIBLE/PERF_ROWS,C_CYAN);
        if (top) text_draw(pg,222,23,"^",C_CYAN);
        if (top+PERF_VISIBLE<PERF_ROWS) text_draw(pg,222,105,"v",C_CYAN);
        text_draw_center(pg,116,help[row],C_GREY);
        text_draw_center(pg,127,"UP/DOWN SCROLL  L/R PAGE",C_GREY);
        text_draw_center(pg,144,"<> CHANGE  B SAVE AND BACK",C_WHITE);
        dbg_performance_row=row; dbg_performance_top=top; dbg_quality_preset=profile_quality_current();
        menu_show(); wait_tick();
        int move=0;
        if (key_hit&(KEY_UP|KEY_DOWN)) {move=key_hit&KEY_DOWN ? 1:-1; repeat=0;}
        else if (key_held&(KEY_UP|KEY_DOWN)) {
            if (++repeat>=12 && (repeat-12)%3==0) move=key_held&KEY_DOWN ? 1:-1;
        } else repeat=0;
        if (move) {row=(row+PERF_ROWS+move)%PERF_ROWS; sfx(SFX_MENU_MOVE,0);}
        if (key_hit&(KEY_L|KEY_R)) {
            row+=key_hit&KEY_L ? -PERF_VISIBLE:PERF_VISIBLE;
            if (row<0) row=0;
            if (row>=PERF_ROWS) row=PERF_ROWS-1;
            sfx(SFX_MENU_MOVE,0);
        }
        if (key_hit&(KEY_LEFT|KEY_RIGHT|KEY_A)) {
            int d=key_hit&KEY_LEFT ? -1:1;
            if (row==0) quality_step(d);
            else if (row==1) profile.vehicle_detail=(profile.vehicle_detail+VEH_DETAIL_LEVELS+d)%VEH_DETAIL_LEVELS;
            else if (row==2) profile.view_scale=(profile.view_scale+3+d)%3;
            else if (row==3) profile.ground_detail^=1;
            else if (row==4) profile.effects_quality=(profile.effects_quality+PRESENT_LEVELS+d)%PRESENT_LEVELS;
            else profile.decal_quality=(profile.decal_quality+PRESENT_LEVELS+d)%PRESENT_LEVELS;
            dirty=1; sfx(SFX_MENU_MOVE,0);
        }
        if (key_hit&(KEY_B|KEY_START)) {if (dirty) profile_save(); return;}
    }
}

__attribute__((noinline)) static void sandbox_page(void) {
    int dirty = 0;
    menu_video(menu_pal);
    for (;;) {
        u16 *pg = menu_page();
        menu_background(pg);
        text_draw(pg, 16, 6, "SANDBOX", C_YELLOW);
        text_draw(pg, 16, 38, "RADIAL WEAPON CYCLE", C_WHITE);
        text_draw(pg, 188, 38, profile.sandbox_radial ? "ON" : "OFF", C_YELLOW);
        text_draw_center(pg, 62, "SOLO TESTING ONLY", C_CYAN);
        text_draw_center(pg, 78, "HOLD SELECT + UP-LEFT", C_WHITE);
        text_draw_center(pg, 88, "RELEASE: NEXT WEAPON", C_WHITE);
        text_draw_center(pg, 104, "FILLS MAG AND STARTING AMMO", C_GREY);
        text_draw_center(pg, 114, "REPLACES THE PAUSE WEDGE", C_GREY);
        text_draw_center(pg, 124, "START IN RADIAL: PAUSE", C_GREY);
        text_draw_center(pg, 144, "<> CHANGE  B SAVE AND BACK", C_WHITE);
        menu_show(); wait_tick();
        if (key_hit & (KEY_LEFT | KEY_RIGHT | KEY_A)) { profile.sandbox_radial ^= 1; dirty = 1; sfx(SFX_MENU_MOVE, 0); }
        if (key_hit & (KEY_B | KEY_START)) { if (dirty) profile_save(); return; }
    }
}

// Settings -> CONTROLS: live options (applied as they change, saved on B),
// sensor detection, CALIBRATE (hold START) and the button guide.
__attribute__((noinline)) static void controls_page(void) {
    enum { CR_VISIBLE = 10 };
    menu_video(menu_pal);
    int row = 0, top = 0, hold = 0, dirty = 0;
    const char *note = 0; u32 note_vb = 0;
    for (;;) {
        if (profile.motion_mode != MOTION_OFF) motion_sample();     // live readout
        if (row < top) top = row;
        if (row >= top + CR_VISIBLE) top = row - CR_VISIBLE + 1;
        u16 *pg = menu_page();
        menu_background(pg);
        text_draw(pg, 16, 6, "CONTROLS", C_YELLOW);
        fill_rect(pg, 16, 16, 208, 1, C_CYAN);
        for (int i = 0; i < CR_VISIBLE && top + i < CR_ROWS; i++) {
            int r = top + i, y = 20 + i * 9, sel = r == row;
            if (sel) fill_rect(pg, 4, y - 1, 228, 9, C_DARK);
            text_draw(pg, 8, y, controls_label(r), sel ? C_WHITE : C_GREY);
            char v[16], b[20]; controls_value(r, v);
            if (r == CR_GUIDE) { v[0] = 'A'; v[1] = 0; }
            int len = 0; while (v[len]) len++;
            int sel_edit = sel && r < CR_CALIBRATE;
            int pad = len <= 10;
            int n = 0;
            if (sel_edit) { b[n++] = '<'; if (pad) b[n++] = ' '; }
            for (const char *t = v; *t; t++) b[n++] = *t;
            if (sel_edit) { if (pad) b[n++] = ' '; b[n++] = '>'; }
            b[n] = 0;
            int vx = sel_edit ? (pad ? 116 : (len > 11 ? 120 : 124)) : 132;
            text_draw(pg, vx, y, b, sel ? C_YELLOW : C_CYAN);
        }
        fill_rect(pg, 235, 20, 2, 89, C_DARK);
        fill_rect(pg, 235, 20 + top * 89 / CR_ROWS, 2, 89 * CR_VISIBLE / CR_ROWS, C_CYAN);
        if (top > 0) text_draw(pg, 231, 10, "^", C_CYAN);
        if (top + CR_VISIBLE < CR_ROWS) text_draw(pg, 231, 109, "v", C_CYAN);
        char st[3][32]; controls_status(st);
        for (int i = 0; i < 3; i++) if (st[i][0]) text_draw_center(pg, 118 + i * 8, st[i], i ? C_GREY : C_WHITE);
        char rd[40]; controls_readout(rd);
        if (note && vblank_count - note_vb < 120) text_draw_center(pg, 143, note, C_YELLOW);
        else if (hold && profile.motion_mode) text_draw_center(pg, 143, "CALIBRATING...", C_YELLOW);
        else if (rd[0]) text_draw_center(pg, 143, rd, C_CYAN);
        text_draw_center(pg, 151, "<> CHANGE  A SELECT  B BACK", C_GREY);
        menu_show();
        wait_tick();
        if (key_held & KEY_START) {
            if (++hold == 30) {
                if (profile.motion_mode != MOTION_OFF) { motion_calibrate(); note = "CALIBRATED"; sfx(SFX_MENU_OK, 0); }
                else { note = "TURN MOTION AIM ON FIRST"; sfx_event(EV_MENU_ERROR, 0, 3); }
                note_vb = vblank_count;
            }
        } else hold = 0;
        if (key_hit & KEY_UP) { row = (row + CR_ROWS - 1) % CR_ROWS; sfx(SFX_MENU_MOVE, 0); }
        if (key_hit & KEY_DOWN) { row = (row + 1) % CR_ROWS; sfx(SFX_MENU_MOVE, 0); }
        if (key_hit & KEY_B) { if (dirty) profile_save(); sfx_event(EV_MENU_BACK, 0, 3); return; }
        if (row == CR_GUIDE && (key_hit & KEY_A)) {
            sfx(SFX_MENU_OK, 0);
            text_page("BUTTON GUIDE", controls_guide(), CONTROLS_GUIDE_LINES);
            menu_video(menu_pal);
            continue;
        }
        if (row == CR_CALIBRATE && (key_hit & KEY_A)) { note = "HOLD START TO CALIBRATE"; note_vb = vblank_count; continue; }
        int d = (key_hit & KEY_RIGHT) ? 1 : (key_hit & KEY_LEFT) ? -1 : (key_hit & KEY_A) ? 1 : 0;
        if (d && controls_change(row, d)) { dirty = 1; sfx(SFX_MENU_MOVE, 0); }
    }
}

EWRAM_BSS volatile u16 dbg_loading_hold, dbg_loading_map;
static void loading_screen(void) {
    music_stop();                     // the original stops the title cue at launch
    int m = link_match.active ? link_match.map : setup.map;
    if (m >= MAP_COUNT) m = 0;
    menu_video(&loading_map_palettes[m * 256]);
    u16 *pg = menu_page();
    register const void *source __asm__("r0") = loading_maps_lz + loading_map_offsets[m];
    register void *target __asm__("r1") = pg;
    __asm__ volatile("swi 0x12" : "+r"(source), "+r"(target) : : "r2", "r3", "memory");
    text_draw_center(pg, 6, map_table[m]->name, C_YELLOW);
    text_draw_center(pg, 146, "SLAYER  -  LOADING...", C_CYAN);
    menu_show();
    dbg_loading_map = m + 1;
    for (int i = 0; i < 40 || dbg_loading_hold; i++) { video_wait_vblank(); if (link_transport()) link_poll(); }
    dbg_loading_map = 0;
}

// ---------------------------------------------------------------- System Link lobby
// Cable: the master GBA (link id 0) hosts. Wireless: HOST GAME broadcasts a
// room, JOIN GAME lists rooms. Everyone readies with START; the host launches
// with A once every compatible player is ready. See docs/LINK-MULTIPLAYER.md.
static const u8 score_limits[5] = { 5, 10, 15, 25, 50 };
__attribute__((section(".ewram"))) static NetSettings lcfg = { 2, 1, 2, 0, 1 };   // EWRAM: IWRAM is the stack's
static void lobby_poll(void) { net_lobby_frame(0, &lcfg, 1); }
EWRAM_BSS static MatchSetup solo_setup;
static const char *lobby_note;
static u32 lobby_note_vb;
static u8 swatch[4], swatch_ok;
#define RGB15(r, g, b) ((((b) >> 3) << 10) | (((g) >> 3) << 5) | ((r) >> 3))
static const u16 team_rgb[4] = { RGB15(110, 170, 255), RGB15(255, 110, 100), RGB15(130, 240, 110), RGB15(255, 220, 90) };

static void note(const char *s) { lobby_note = s; lobby_note_vb = vblank_count; }

// Team swatches need four palette entries the animated background never uses.
__attribute__((noinline)) static void find_swatches(void) {
    const unsigned short *count = menu_anim_counts;
    int n = 0;
    for (int c = MENU_TEXT_BASE + 5; c < 256 && n < 4; c++) swatch[n++] = c;      // free entries after the text colours
    for (int c = 1; c < MENU_TEXT_BASE && n < 4; c++) if (!count[c]) swatch[n++] = c;
    while (n < 4) {                                  // repaint the rarest background colour (a few stray pixels)
        int best = 1;
        for (int c = 1; c < MENU_TEXT_BASE; c++) {
            int taken = 0;
            for (int j = 0; j < n; j++) taken |= swatch[j] == c;
            if (!taken && count[c] < count[best]) best = c;
        }
        swatch[n++] = best;
    }
    swatch_ok = 1;
}

static void lobby_video(void) {
    menu_video(menu_anim_pal);
    for (int i = 0; i < 4; i++) PAL_BG[swatch[i]] = team_rgb[i];
}

// Background in chunks: one long DMA would hold the CPU past a cable transfer.
static void copy_bg(u16 *pg, const u8 *src) {
    for (int k = 0; k < 8; k++) dma3_copy32(pg + k * 2400, src + k * 4800, 1200);
}

enum { LS_ROSTER, LS_WL_MENU, LS_WL_SCAN, LS_WL_ROOMS, LS_WL_JOIN };

// The animated background carries the logo in rows ~16-56: content goes below it.
static void lobby_header(u16 *pg, const char *mode) {
    text_draw(pg, 8, 4, "SYSTEM LINK", C_YELLOW);
    text_draw(pg, 232 - text_width(mode), 4, mode, C_CYAN);
}

int system_link(void) {
    if (!swatch_ok) find_swatches();
    if (!link_match.resume) { solo_setup = setup; link_open(); lcfg.suicide = setup.suicide_penalty; lcfg.ladders = setup.ladders; lcfg.pistol_auto = setup.pistol_auto; }
    link_match.resume = 0;
    if (link_match.end_msg) note(link_match.end_msg);
    link_match.end_msg = 0;
    lobby_video();
    net_lobby_begin();
    int ready = 0, sel = 0, wl_sel = 0, room_sel = 0, nrooms = 0;
    int state = (link_transport() == LT_WIRELESS && link_wl_state() == LW_IDLE) ? LS_WL_MENU : LS_ROSTER;
    LinkRoom rooms[LINK_MAX_ROOMS];
    u32 scan_vb = 0, probe_vb = vblank_count;
    int was_connected = 0, host_seen = 0;
    char room_name[9] = "ROOM0000";
    for (;;) {
        int T = link_transport(), self = link_self(), conn = link_connected();
        int is_host = self == 0;
        // roster: link ids present, in id order (the host is id 0)
        int ids[4], nids = 0;
        for (int id = 0; id < LINK_MAX_IDS && nids < 4; id++)
            if (id == self || (conn && net_peer[id].present)) ids[nids++] = id;
        int humans = 0, all_ready = ready, blocked = 0;
        u8 mask = 0;
        for (int i = 0; i < nids; i++) {
            int id = ids[i];
            if (id != self && (!net_peer_compatible(id) || !net_peer[id].in_lobby)) continue;
            humans++; mask |= 1 << id;
            if (id != self && !net_peer[id].ready) all_ready = 0;
        }
        if (!is_host && nids && ids[0] == 0 && !net_peer_compatible(0)) blocked = 1;   // our host runs another build
        int bots = lcfg.bots; if (humans + bots > 4) bots = 4 - humans;

        // ---- draw
        u16 *pg = menu_page();
        draw_anim(pg);
        const char *mode = T == LT_WIRELESS ? (link_wl_state() == LW_HOSTING ? "WIRELESS HOST" : "WIRELESS")
                         : conn ? "CABLE" : "NOT CONNECTED";
        lobby_header(pg, mode);
        if (state == LS_WL_MENU) {
            static const char *const it[2] = { "HOST GAME", "JOIN GAME" };
            for (int i = 0; i < 2; i++) {
                int y = MENU_ITEM_Y + i * MENU_ITEM_DY;
                if (i == wl_sel) fill_rect(pg, MENU_HL_X, y - 2, MENU_HL_W, MENU_HL_H - 1, C_DARK);
                text_draw(pg, MENU_ITEM_X, y, it[i], i == wl_sel ? C_WHITE : C_CYAN);
            }
            text_draw_center(pg, 64, "WIRELESS ADAPTER FOUND", C_WHITE);
            text_draw(pg, 8, 148, "A SELECT  B BACK", C_GREY);
        } else if (state == LS_WL_SCAN || state == LS_WL_JOIN) {
            text_draw_center(pg, 80, state == LS_WL_SCAN ? "SEARCHING FOR GAMES..." : "JOINING...", C_WHITE);
        } else if (state == LS_WL_ROOMS) {
            text_draw(pg, 12, 60, "GAMES NEARBY", C_WHITE);
            if (!nrooms) text_draw_center(pg, 90, "NO GAMES FOUND", C_GREY);
            for (int i = 0; i < nrooms; i++) {
                int y = 74 + i * 12;
                if (i == room_sel) fill_rect(pg, 10, y - 3, 220, 13, C_DARK);
                text_draw(pg, 16, y, rooms[i].name, i == room_sel ? C_WHITE : C_CYAN);
                char pc[8] = "FULL";
                if (rooms[i].players) { pc[0] = '0' + rooms[i].players; pc[1] = '/'; pc[2] = '4'; pc[3] = 0; }
                text_draw(pg, 176, y, pc, C_GREY);
            }
            text_draw(pg, 8, 148, "A JOIN  START SEARCH  B BACK", C_GREY);
        } else {
            // Swatches: each human's armour colour (from the profiles exchanged
            // here), the bots' the colours they will get.
            u8 hc[4], cols[4];
            for (int i = 0; i < nids; i++) {
                int id = ids[i];
                hc[i] = id == self ? profile.armor : (net_peer[id].prof_bits & (1 << 11)) ? net_peer[id].armor : (u8)((profile.armor + 3 * (i + 1)) % ARMOR_COLOURS);
            }
            armor_assign(cols, nids + bots > 4 ? 4 : nids + bots, hc, nids);
            for (int i = 0; i < 4; i++) {
                int y = 58 + i * 11;
                char nm[12] = "PLAYER 1"; nm[7] = '1' + i;
                if (i < nids + bots) { const u8 *c = armor_rgb[cols[i]]; PAL_BG[swatch[i]] = RGB15(c[0], c[1], c[2]); }
                else PAL_BG[swatch[i]] = team_rgb[i];
                fill_rect(pg, 10, y, 7, 7, swatch[i]);
                const char *st = "OPEN"; u8 col = C_GREY; const char *tag = "";
                if (i < nids) {
                    int id = ids[i];
                    const char *pn = id == self ? profile.name : net_peer_name(id);
                    text_draw(pg, 22, y, pn ? pn : nm, id == self ? C_YELLOW : C_WHITE);
                    if (id == self) st = blocked ? "INCOMPATIBLE" : ready ? "READY" : "NOT READY";
                    else if (!net_peer_compatible(id)) st = net_peer[id].has_build ? "INCOMPATIBLE" : "CONNECTING";
                    else if (!net_peer[id].in_lobby) st = "IN MATCH";
                    else st = net_peer[id].ready ? "READY" : "NOT READY";
                    col = st[0] == 'R' ? C_YELLOW : st[0] == 'I' && st[1] == 'N' && st[2] == 'C' ? C_GREY : C_CYAN;
                    if (id == 0) tag = "HOST";
                } else if (i < nids + bots) { text_draw(pg, 22, y, "BOT", C_GREY); st = "READY"; col = C_GREY; }
                text_draw(pg, 120, y, st, col);
                text_draw(pg, 232 - text_width(tag), y, tag, C_GREY);
            }
            fill_rect(pg, 8, 100, 224, 1, C_CYAN);
            static const char *const diffs[4] = { "EASY", "NORMAL", "HEROIC", "LEGENDARY" };
            char sb[12] = "SCORE ", bb[8] = "BOTS ", kb[20] = "SKILL ";
            fmt_int(sb + 6, score_limits[lcfg.score_idx]); fmt_int(bb + 5, lcfg.bots);
            for (int k = 0; diffs[lcfg.difficulty][k]; k++) { kb[6 + k] = diffs[lcfg.difficulty][k]; kb[7 + k] = 0; }
            if (lcfg.map >= MAP_COUNT) lcfg.map = 0;
            text_draw(pg, 232 - text_width("SLAYER"), 102, "SLAYER", C_GREY);
            char vb[20] = "VEH "; veh_summary(vb + 4, &lcfg.veh);
            const char *fld[8] = { map_table[lcfg.map]->name, sb, bb, kb, lcfg.suicide ? "SUICIDE -1" : "SUICIDE OFF",
                                   lcfg.ladders == LADDERS_CLASSIC ? "CLASSIC" : "LIFT", vb, lcfg.pistol_auto ? "PISTOL AUTO" : "PISTOL SEMI" };
            static const u8 fx[8] = { 12, 12, 120, 12, 144, 180, 12, 136 }, fy[8] = { 102, 112, 112, 122, 122, 112, 132, 132 };
            for (int i = 0; i < 8; i++) {
                if (is_host && i == sel) fill_rect(pg, fx[i] - 2, fy[i] - 2, text_width(fld[i]) + 4, 11, C_DARK);
                text_draw(pg, fx[i], fy[i], fld[i], !is_host ? C_GREY : i == sel ? C_WHITE : C_CYAN);
            }
            const char *hint = is_host ? (humans >= 2 && all_ready ? "A LAUNCH  START READY  B LEAVE" : "START READY  <> CHANGE  B LEAVE")
                                       : "START READY  B LEAVE";
            if (T == LT_CABLE && !conn) hint = "CONNECT A LINK CABLE  B BACK";
            text_draw(pg, 8, 148, hint, C_GREY);
            if (!lobby_note) {
                const char *st = T == LT_CABLE && !conn ? "WAITING FOR ANOTHER GBA" :
                                 humans < 2 ? "WAITING FOR PLAYERS" :
                                 !all_ready ? "WAITING FOR READY" : is_host ? "ALL READY" : "WAITING FOR HOST";
                text_draw_center(pg, 140, st, C_WHITE);
            }
        }
        if (lobby_note) {
            text_draw_center(pg, 140, lobby_note, C_YELLOW);
            if (vblank_count - lobby_note_vb > 240) lobby_note = 0;
        }
        menu_show();
        wait_tick();

        // ---- link
        int start = 0;
        if (state == LS_ROSTER) start = net_lobby_frame(ready && !blocked, &lcfg, is_host);
        else link_poll();
        if (start) {
            if (net_start_mask & (1 << self)) {
                link_match = (LinkMatch){ 1, net_start_mask, self, net_start_delay, 0, 0, lcfg.map, net_start_seed, 0 };
                int nh = 0; for (int i = 0; i < 5; i++) nh += (net_start_mask >> i) & 1;
                setup.bots = lcfg.bots + nh > 4 ? 4 - nh : lcfg.bots;
                setup.difficulty = lcfg.difficulty; setup.score_limit = score_limits[lcfg.score_idx];
                setup.suicide_penalty = lcfg.suicide; setup.ladders = lcfg.ladders; setup.pistol_auto = lcfg.pistol_auto; setup.veh = lcfg.veh;
                return 1;
            }
            note("MATCH STARTED WITHOUT YOU");
        }
        conn = link_connected();
        if (state == LS_ROSTER) {
            if (T == LT_CABLE) {
                if (was_connected && !conn) { note("CABLE DISCONNECTED"); ready = 0; }
                if (!conn && vblank_count - probe_vb > 180) {        // an adapter may have been plugged in
                    probe_vb = vblank_count;
                    if (link_probe() == LT_WIRELESS) { state = LS_WL_MENU; ready = 0; continue; }
                }
            }
            if (T == LT_WIRELESS && link_wl_state() != LW_HOSTING && link_wl_state() != LW_JOINED) {
                note(is_host ? "ADAPTER ERROR" : "HOST LEFT"); state = LS_WL_MENU; ready = 0; host_seen = 0;
                continue;
            }
            if (!is_host) {
                if (host_seen && !net_peer[0].present) { note("HOST LEFT"); ready = 0; }
                host_seen = net_peer[0].present;
            }
            was_connected = conn;
        }

        // ---- input
        if (state == LS_WL_MENU) {
            if (key_hit & (KEY_UP | KEY_DOWN)) { wl_sel ^= 1; sfx(SFX_MENU_MOVE, 0); }
            if (key_hit & KEY_B) { sfx_event(EV_MENU_BACK, 0, 3); break; }
            if (key_hit & (KEY_A | KEY_START)) {
                sfx(SFX_MENU_OK, 0);
                if (wl_sel == 0) {
                    u32 r = vblank_count * 2654435761u;
                    for (int i = 0; i < 4; i++) { room_name[4 + i] = '0' + (r >> 28) % 10; r <<= 4; }
                    if (link_wl_host(room_name)) { state = LS_ROSTER; ready = 0; net_lobby_begin(); }
                    else note("ADAPTER ERROR");
                } else if (link_wl_scan()) { state = LS_WL_SCAN; scan_vb = vblank_count; }
                else note("ADAPTER ERROR");
            }
        } else if (state == LS_WL_SCAN) {
            if (vblank_count - scan_vb > 70) {
                nrooms = link_wl_scan_end(rooms, LINK_MAX_ROOMS);
                if (nrooms < 0) { nrooms = 0; note("ADAPTER ERROR"); state = LS_WL_MENU; }
                else { state = LS_WL_ROOMS; room_sel = 0; }
            }
        } else if (state == LS_WL_ROOMS) {
            if (nrooms && (key_hit & KEY_UP)) { room_sel = (room_sel + nrooms - 1) % nrooms; sfx(SFX_MENU_MOVE, 0); }
            if (nrooms && (key_hit & KEY_DOWN)) { room_sel = (room_sel + 1) % nrooms; sfx(SFX_MENU_MOVE, 0); }
            if (key_hit & KEY_B) { sfx_event(EV_MENU_BACK, 0, 3); state = LS_WL_MENU; }
            else if (key_hit & KEY_START) { if (link_wl_scan()) { state = LS_WL_SCAN; scan_vb = vblank_count; } }
            else if ((key_hit & KEY_A) && nrooms) {
                if (!rooms[room_sel].players) { sfx_event(EV_MENU_ERROR, 0, 3); note("GAME IS FULL"); }
                else if (link_wl_join(rooms[room_sel].id)) { sfx(SFX_MENU_OK, 0); state = LS_WL_JOIN; }
                else note("COULD NOT JOIN");
            }
        } else if (state == LS_WL_JOIN) {
            int r = link_wl_tick();
            if (r > 0) { state = LS_ROSTER; ready = 0; host_seen = 0; net_lobby_begin(); }
            else if (r < 0) { note("COULD NOT JOIN"); state = LS_WL_ROOMS; }
        } else {
            if (key_hit & KEY_B) {
                sfx_event(EV_MENU_BACK, 0, 3);
                if (T == LT_WIRELESS) { link_wl_leave(); state = LS_WL_MENU; ready = 0; continue; }
                break;
            }
            if (key_hit & KEY_START) {
                if (blocked || (T == LT_CABLE && !conn)) sfx_event(EV_MENU_ERROR, 0, 3);
                else { ready ^= 1; sfx(SFX_MENU_OK, 0); }
            }
            if (is_host) {
                if (key_hit & KEY_UP) { sel = (sel + 7) % 8; sfx(SFX_MENU_MOVE, 0); }
                if (key_hit & KEY_DOWN) { sel = (sel + 1) % 8; sfx(SFX_MENU_MOVE, 0); }
                int d = (key_hit & KEY_RIGHT) ? 1 : (key_hit & KEY_LEFT) ? -1 : 0;
                if (d) {
                    if (sel == 0) lcfg.map = (lcfg.map + d + MAP_COUNT) % MAP_COUNT;
                    if (sel == 1) { int v = lcfg.score_idx + d; if (v >= 0 && v <= 4) lcfg.score_idx = v; }
                    if (sel == 2) { int v = lcfg.bots + d; if (v >= 0 && v <= 3) lcfg.bots = v; }
                    if (sel == 3) { int v = lcfg.difficulty + d; if (v >= 0 && v <= 3) lcfg.difficulty = v; }
                    if (sel == 4) lcfg.suicide ^= 1;
                    if (sel == 5) lcfg.ladders ^= 1;
                    if (sel == 7) lcfg.pistol_auto ^= 1;
                    if (sel == 6) { vehicle_options(&lcfg.veh, lcfg.map, lobby_poll); menu_video(menu_pal); }
                    sfx(SFX_MENU_MOVE, 0);
                }
                if (key_hit & KEY_A) {
                    if (humans >= 2 && all_ready && !blocked) {
                        sfx(SFX_MENU_OK, 0);
                        u32 seed = (vblank_count * 2654435761u) ^ (REG_TM2CNT_L << 7) ^ REG_TM1CNT_L;
                        u8 dl = T == LT_WIRELESS ? 4 : 2;
                        net_lobby_launch(&lcfg, mask, dl, seed);
                        link_match = (LinkMatch){ 1, mask, self, dl, 0, 0, lcfg.map, net_start_seed, 0 };
                        setup.bots = bots; setup.difficulty = lcfg.difficulty; setup.score_limit = score_limits[lcfg.score_idx];
                        setup.suicide_penalty = lcfg.suicide; setup.ladders = lcfg.ladders; setup.pistol_auto = lcfg.pistol_auto; setup.veh = lcfg.veh;
                        return 1;
                    }
                    sfx_event(EV_MENU_ERROR, 0, 3);
                    note(humans < 2 ? "NEED ANOTHER PLAYER" : "NOT EVERYONE IS READY");
                }
            }
        }
    }
    link_close();
    setup = solo_setup;
    return 0;
}

void menu_run(void) {
    oam_hide_all();
    static int title_done;
    if (!title_done) { title_screen(); title_done = 1; }
    if (link_match.resume && system_link()) { loading_screen(); return; }   // after a link match: back to its lobby
    // Xbox order; campaign, system link and the game demos are greyed until they exist.
    static const char *const items[6] = { "CAMPAIGN", "MULTIPLAYER", "SYSTEM LINK", "SETTINGS", "GAME DEMOS", "CREDITS" };
    static const u8 disabled[6] = { 1, 0, 0, 0, 1, 0 };
    static int sel = 1;
    for (;;) {
        int r = list_menu("MAIN MENU", items, 6, disabled, &sel);
        if (r == 5) credits_page();
        if (r == -1) { title_screen(); continue; }
        if (r == 1) { if (quick_battle()) { loading_screen(); return; } }
        if (r == 2) { if (system_link()) { loading_screen(); return; } }
        if (r == 3) {
            static int ss = 0;
            for (;;) {
                int k = settings_menu(&ss);
                if (k < 0) break;
                if (k == 0 || k == 3) performance_page();
                if (k == 1) profile_page();
                if (k == 2) controls_page();
                if (k == 4) sandbox_page();
            }
        }
    }
}
