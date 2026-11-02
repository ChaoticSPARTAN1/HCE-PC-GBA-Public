// Player profile (armour colour), kept in cartridge SRAM, and the armour
// colour ramps written into the world palette's player slots (16..31).
#include "engine.h"

#define SRAM ((volatile u8 *)0x0E000000)
// Emulators and flash carts detect the save type from this string.
__attribute__((used)) const char save_type_tag[] = "SRAM_V113";

// Multiplayer armour colours, in the original menu order.
const char *const armor_names[ARMOR_COLOURS] = {
    "WHITE", "BLACK", "RED", "BLUE", "GRAY", "YELLOW", "GREEN", "PINK", "PURPLE",
    "CYAN", "COBALT", "ORANGE", "TEAL", "SAGE", "BROWN", "TAN", "MAROON", "SALMON" };
const u8 armor_rgb[ARMOR_COLOURS][3] = {
    {230, 230, 230}, {40, 40, 44}, {200, 30, 30}, {40, 70, 210}, {120, 120, 124}, {230, 200, 40},
    {40, 150, 40}, {240, 120, 190}, {120, 40, 170}, {60, 200, 220}, {50, 90, 160}, {240, 120, 30},
    {20, 130, 120}, {120, 150, 100}, {110, 70, 40}, {200, 170, 120}, {120, 20, 40}, {240, 140, 120} };

PlayerProfile profile = { 2, "PLAYER", MOTION_OFF, 5, 0, ASSIST_HIGH, 1, 1, 1, 0, LAYOUT_HALO, 1, LADDERS_LIFT, 1, 0, 1, 1, 0 };

// SRAM layout v2 lives at 0x1000: the tilt sensor's registers alias SRAM
// offsets 0x0000..0x0500 on plain SRAM carts, so nothing is stored there.
#define P2 0x1000

static void read_name(int at) {
    for (int i = 0; i < 11; i++) {
        char ch = SRAM[at + i];
        profile.name[i] = (ch >= 32 && ch < 127) ? ch : 0;
        if (!ch) break;
    }
    profile.name[11] = 0;
    if (!profile.name[0]) { const char *d = "PLAYER"; for (int i = 0; i < 7; i++) profile.name[i] = d[i]; }
}

static u8 clampu(u8 v, u8 lo, u8 hi, u8 def) { return v < lo || v > hi ? def : v; }

void profile_load(void) {
    if (SRAM[P2] == 'H' && SRAM[P2 + 1] == 'C' && SRAM[P2 + 2] == 'E' && SRAM[P2 + 3] == '2') {
        u8 c = SRAM[P2 + 4];
        if (c < ARMOR_COLOURS) profile.armor = c;
        read_name(P2 + 5);
        profile.motion_mode = clampu(SRAM[P2 + 17], 0, MOTION_MODES - 1, MOTION_OFF);
        profile.motion_sens = clampu(SRAM[P2 + 18], 1, 10, 5);
        profile.invert_y = SRAM[P2 + 19] & 1;
        profile.aim_assist = clampu(SRAM[P2 + 20], 0, ASSIST_LEVELS - 1, ASSIST_HIGH);
        profile.aim_slowdown = SRAM[P2 + 21] & 1;
        profile.auto_pitch = SRAM[P2 + 22] & 1;
        profile.rumble = SRAM[P2 + 23] & 1;
        profile.motion_sim = SRAM[P2 + 24] & 1;
        profile.layout = SRAM[P2 + 25] == LAYOUT_CLASSIC ? LAYOUT_CLASSIC : LAYOUT_HALO;   // older saves: HALO (the default)
        profile.suicide_penalty = SRAM[P2 + 26] != 2;    // stored 1 on / 2 off; older saves (0, 0xFF): on, the CE default
        profile.ladders = SRAM[P2 + 27] == 2 ? LADDERS_CLASSIC : LADDERS_LIFT;   // stored 1 lift / 2 classic; older saves: lift
        profile.pistol_auto = SRAM[P2 + 28] != 1;     // 1 semi, 2 auto; older saves retain tag default AUTO
        profile.vehicle_detail = SRAM[P2 + 29] >= 1 && SRAM[P2 + 29] <= 4 ? SRAM[P2 + 29] - 1 : 0;
        profile.ground_detail = SRAM[P2 + 30] != 2;
        profile.view_scale = clampu(SRAM[P2 + 31], 1, 3, 2) - 1;
        profile.sandbox_radial = SRAM[P2 + 32] == 1;    // old blank saves stay OFF; no layout/version migration needed
        return;
    }
    // v1 (offset 0): migrate once, then clear its magic so the tilt alias range stays unused.
    if (SRAM[0] == 'H' && SRAM[1] == 'C' && SRAM[2] == 'E' && SRAM[3] == '1') {
        u8 c = SRAM[4];
        if (c < ARMOR_COLOURS) profile.armor = c;
        read_name(5);
        profile_save();
        SRAM[0] = 0;
    }
}

void profile_save(void) {
    SRAM[P2] = 'H'; SRAM[P2 + 1] = 'C'; SRAM[P2 + 2] = 'E'; SRAM[P2 + 3] = '2';
    SRAM[P2 + 4] = profile.armor;
    for (int i = 0; i < 12; i++) SRAM[P2 + 5 + i] = profile.name[i];
    SRAM[P2 + 17] = profile.motion_mode; SRAM[P2 + 18] = profile.motion_sens;
    SRAM[P2 + 19] = profile.invert_y;    SRAM[P2 + 20] = profile.aim_assist;
    SRAM[P2 + 21] = profile.aim_slowdown; SRAM[P2 + 22] = profile.auto_pitch;
    SRAM[P2 + 23] = profile.rumble;
    SRAM[P2 + 24] = profile.motion_sim;
    SRAM[P2 + 25] = profile.layout;
    SRAM[P2 + 26] = profile.suicide_penalty ? 1 : 2;
    SRAM[P2 + 27] = profile.ladders == LADDERS_CLASSIC ? 2 : 1;
    SRAM[P2 + 28] = profile.pistol_auto ? 2 : 1;
    SRAM[P2 + 29] = profile.vehicle_detail + 1;
    SRAM[P2 + 30] = profile.ground_detail ? 1 : 2;
    SRAM[P2 + 31] = profile.view_scale + 1;
    SRAM[P2 + 32] = profile.sandbox_radial ? 1 : 2;
}

static u16 bgr(s32 r, s32 g, s32 b) {
    r = r > 255 ? 255 : r; g = g > 255 ? 255 : g; b = b > 255 ? 255 : b;
    return ((b >> 3) << 10) | ((g >> 3) << 5) | (r >> 3);
}

// Four shades light -> dark for the sprite's three armour keys plus shadow.
void armor_ramp(int colour, vu16 *dst) {
    const u8 *c = armor_rgb[colour];
    static const u8 k[4] = { 160, 128, 80, 44 };    // x/128
    for (int i = 0; i < 4; i++) dst[i] = bgr(c[0] * k[i] >> 7, c[1] * k[i] >> 7, c[2] * k[i] >> 7);
}

// Colours for every actor slot: humans keep their choices, bots take the
// first colours nobody uses.
void armor_assign(u8 *out, int nslots, const u8 *human_colours, int nhumans) {
    u8 used[ARMOR_COLOURS] = { 0 };
    for (int i = 0; i < nhumans && i < nslots; i++) { out[i] = human_colours[i]; used[out[i]] = 1; }
    static const u8 bot_pref[] = { 3, 2, 6, 5, 11, 8, 9, 7, 0, 4 };
    int p = 0;
    for (int i = nhumans; i < nslots; i++) {
        while (p < (int)sizeof(bot_pref) && used[bot_pref[p]]) p++;
        out[i] = p < (int)sizeof(bot_pref) ? bot_pref[p] : (u8)(i % ARMOR_COLOURS);
        used[out[i]] = 1;
    }
}
