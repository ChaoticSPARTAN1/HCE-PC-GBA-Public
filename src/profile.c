// Player profile (armour colour), kept in cartridge SRAM, and the armour
// colour ramps written into the world palette's player slots (16..31).
#include "engine.h"

#ifndef SRAM
#define SRAM ((volatile u8 *)0x0E000000)
#endif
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

// New profiles start at the balanced presentation preset. Existing saves retain
// every earlier setting; absent appended options retain the former full FX.
PlayerProfile profile = {
    .armor=2, .name="PLAYER", .motion_mode=MOTION_OFF, .motion_sens=5,
    .aim_assist=ASSIST_HIGH, .aim_slowdown=1, .auto_pitch=1, .rumble=1,
    .layout=LAYOUT_HALO, .suicide_penalty=1, .ladders=LADDERS_LIFT, .pistol_auto=1,
    .vehicle_detail=VEH_DETAIL_SUPER_LOW, .ground_detail=1, .view_scale=2,
    .effects_quality=PRESENT_NEAR, .decal_quality=PRESENT_NEAR,
    .gyro_console=CONSOLE_GBA, .invert_x=0
};

const char *const quality_names[QUALITY_PRESETS + 1] = {
    "SUPER LOW", "LOW", "MEDIUM", "HIGH", "EPIC", "CINEMATIC", "CUSTOM"
};

// Vehicle detail, render resolution, source surface detail, cosmetic effects,
// decals. These bytes only influence presentation; none changes AI, damage,
// projectile/weapon cadence, audio, input or link simulation.
static const u8 quality_values[QUALITY_PRESETS][5] = {
    { VEH_DETAIL_SUPER_LOW, 2, 0, PRESENT_OFF,  PRESENT_OFF  },
    { VEH_DETAIL_SUPER_LOW, 2, 0, PRESENT_NEAR, PRESENT_OFF  },
    { VEH_DETAIL_SUPER_LOW, 2, 1, PRESENT_NEAR, PRESENT_NEAR },
    { VEH_DETAIL_MEDIUM,    1, 1, PRESENT_FULL, PRESENT_NEAR },
    { VEH_DETAIL_HIGH,      1, 1, PRESENT_FULL, PRESENT_FULL },
    { VEH_DETAIL_CINEMATIC, 0, 1, PRESENT_FULL, PRESENT_FULL }
};

int profile_quality_current(void) {
    for (int i=0; i<QUALITY_PRESETS; i++) {
        const u8 *q=quality_values[i];
        if (profile.vehicle_detail==q[0] && profile.view_scale==q[1] &&
            profile.ground_detail==q[2] && profile.effects_quality==q[3] &&
            profile.decal_quality==q[4]) return i;
    }
    return QUALITY_CUSTOM;
}

int profile_quality_apply(int quality) {
    if ((unsigned)quality >= QUALITY_PRESETS) return 0;
    const u8 *q=quality_values[quality];
    profile.vehicle_detail=q[0]; profile.view_scale=q[1]; profile.ground_detail=q[2];
    profile.effects_quality=q[3]; profile.decal_quality=q[4];
    return 1;
}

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
        profile.vehicle_detail = SRAM[P2 + 29] >= 1 && SRAM[P2 + 29] <= VEH_DETAIL_LEVELS ? SRAM[P2 + 29] - 1 : 0;
        profile.ground_detail = SRAM[P2 + 30] != 2;
        profile.view_scale = clampu(SRAM[P2 + 31], 1, 3, 2) - 1;
        profile.sandbox_radial = SRAM[P2 + 32] == 1;    // old blank saves stay OFF; no layout/version migration needed
        // Extension marker distinguishes OFF (0) from older blank SRAM. The
        // existing offsets, magic, name, controls and gameplay defaults stay put.
        int quality_saved = SRAM[P2 + 33] == 'Q' && SRAM[P2 + 34] == 1;
        profile.effects_quality = quality_saved ? clampu(SRAM[P2 + 35], 0, PRESENT_LEVELS-1, PRESENT_FULL) : PRESENT_FULL;
        profile.decal_quality = quality_saved ? clampu(SRAM[P2 + 36], 0, PRESENT_LEVELS-1, PRESENT_FULL) : PRESENT_FULL;
        profile.gyro_console = SRAM[P2 + 37] == 2 ? CONSOLE_GBA_SP : CONSOLE_GBA;   // 1 GBA top / 2 GBA SP bottom; older saves default to GBA
        profile.invert_x = SRAM[P2 + 38] == 2 ? 1 : 0;   // 1 normal / 2 inverted horizontal motion turn; older saves default OFF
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
    SRAM[P2 + 35] = profile.effects_quality;
    SRAM[P2 + 36] = profile.decal_quality;
    SRAM[P2 + 34] = 1; SRAM[P2 + 33] = 'Q';
    SRAM[P2 + 37] = profile.gyro_console == CONSOLE_GBA_SP ? 2 : 1;
    SRAM[P2 + 38] = profile.invert_x ? 2 : 1;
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
