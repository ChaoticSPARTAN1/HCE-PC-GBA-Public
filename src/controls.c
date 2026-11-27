// CONTROLS options: the rows shared by Settings -> Controls (menu font) and
// the pause menu's Controls page (small HUD font). Changes apply live to the
// profile; the pages call profile_save() when they close. Sensor probing is
// opt-in: the full probe (tilt aliases SRAM) only once motion aim is on; the
// GPIO-only probe (gyro + rumble motor) when rumble is on. See docs/MOTION-AND-AIM.md.
#include "engine.h"
#include "motion.h"
#include "controls.h"

static const char *const row_names[CR_ROWS] = {
    "BUTTON LAYOUT", "MOTION AIM", "SENSOR", "CONSOLE SLOT", "SENSITIVITY", "INVERT LOOK", "INVERT TURN", "AIM ASSIST", "AIM SLOWDOWN", "AUTO VERTICAL", "RUMBLE",
    "CALIBRATE", "BUTTON GUIDE" };
static const char *const motion_names[MOTION_MODES] = { "OFF", "GYRO TURN", "TILT LOOK", "TILT FULL" };
static const char *const console_names[CONSOLE_SLOTS] = { "GBA (TOP)", "GBA SP (BTM)" };
static const char *const assist_names[ASSIST_LEVELS] = { "OFF", "LOW", "NORMAL", "HIGH", "MAX" };
static const char *const layout_names[LAYOUTS] = { "HALO", "CLASSIC" };

// Simulated sensor modifier: L in CLASSIC; A + B together in HALO (L throws there).
int controls_sim_modifier(u16 k) {
    return profile.layout == LAYOUT_HALO ? (k & KEY_A) && (k & KEY_B) : (k & KEY_L) && !(k & KEY_R);
}

const char *controls_label(int row) { return row >= 0 && row < CR_ROWS ? row_names[row] : ""; }

static void copy(char *o, const char *s) { while ((*o++ = *s++)) ; }

void controls_value(int row, char *out) {
    const PlayerProfile *p = &profile;
    switch (row) {
    case CR_LAYOUT: copy(out, layout_names[p->layout]); break;
    case CR_MOTION: copy(out, motion_names[p->motion_mode]); break;
    case CR_SENSOR: copy(out, !p->motion_sim ? "REAL" : p->layout == LAYOUT_HALO ? "SIM A+B+PAD" : "SIM L+DPAD"); break;
    case CR_CONSOLE: copy(out, console_names[p->gyro_console < CONSOLE_SLOTS ? p->gyro_console : 0]); break;
    case CR_SENS: fmt_int(out, p->motion_sens); break;
    case CR_INVERT: copy(out, p->invert_y ? "ON" : "OFF"); break;
    case CR_INVERT_X: copy(out, p->invert_x ? "ON" : "OFF"); break;
    case CR_ASSIST: copy(out, assist_names[p->aim_assist]); break;
    case CR_SLOWDOWN: copy(out, p->aim_slowdown ? "ON" : "OFF"); break;
    case CR_AUTOPITCH: copy(out, p->auto_pitch ? "ON" : "OFF"); break;
    case CR_RUMBLE: copy(out, p->rumble ? "ON" : "OFF"); break;
    case CR_CALIBRATE: copy(out, p->motion_mode ? "HOLD START" : "-"); break;
    default: copy(out, ""); break;
    }
}

// Probe what the current settings need (never the tilt alias range unless
// motion aim is on).
void controls_sensors(void) {
    if (profile.motion_mode != MOTION_OFF && !motion.probed) motion_probe();
    else if (profile.rumble && !motion.gpio_probed) motion_probe_gpio();
    if (!profile.rumble) motion_rumble(0);
}

int controls_change(int row, int d) {
    PlayerProfile *p = &profile;
    switch (row) {
    case CR_LAYOUT: p->layout = (p->layout + LAYOUTS + d) % LAYOUTS; return 1;
    case CR_MOTION: p->motion_mode = (p->motion_mode + MOTION_MODES + d) % MOTION_MODES; break;
    case CR_SENSOR: p->motion_sim ^= 1; break;
    case CR_CONSOLE: p->gyro_console = (p->gyro_console + CONSOLE_SLOTS + d) % CONSOLE_SLOTS; return 1;
    case CR_SENS: { int v = p->motion_sens + d; if (v < 1 || v > 10) return 0; p->motion_sens = v; break; }
    case CR_INVERT: p->invert_y ^= 1; break;
    case CR_INVERT_X: p->invert_x ^= 1; return 1;
    case CR_ASSIST: { int v = p->aim_assist + d; if (v < 0 || v >= ASSIST_LEVELS) return 0; p->aim_assist = v; break; }
    case CR_SLOWDOWN: p->aim_slowdown ^= 1; break;
    case CR_AUTOPITCH: p->auto_pitch ^= 1; break;
    case CR_RUMBLE: p->rumble ^= 1; break;
    default: return 0;
    }
    controls_sensors();
    return 1;
}

// Up to three status lines of at most 30 characters (the menu font fits 30
// across): what was found, or how to enable it. Also notes the active
// cartridge slot orientation stub (GBA top vs GBA SP bottom, rotated 180 deg)
// staged ahead of physical EverDrive hardware tuning.
static const char *slot_status(void) {
    return profile.gyro_console == CONSOLE_GBA_SP ? "GBA SP (BTM): 180D AXES STUB" : "GBA (TOP): STD AXES (STUB)";
}

void controls_status(char l[3][32]) {
    l[0][0] = l[1][0] = l[2][0] = 0;
    if (profile.motion_sim) {
        copy(l[0], "SIMULATED SENSOR:");
        copy(l[1], profile.layout == LAYOUT_HALO ? "HOLD A+B + D-PAD TO TILT" : "HOLD L + D-PAD TO TILT");
        return;
    }
    if (motion.injected) { copy(l[0], "SENSORS: TEST INPUT"); return; }
    if (!motion.probed) {
        if (motion.gpio_probed && motion.has_rumble) copy(l[0], "RUMBLE FOUND");
        copy(l[motion.has_rumble ? 1 : 0], "MOTION AIM OFF: NOT CHECKED");
        copy(l[2], slot_status());
        return;
    }
    if (!motion.has_tilt && !motion.has_gyro && !motion.has_rumble) {
        copy(l[0], "NO TILT/GYRO FOUND");
        copy(l[1], "ENABLE TILT/GYRO FOR THIS");
        copy(l[2], "GAME IN THE EVERDRIVE MENU");
        return;
    }
    char *o = l[0];
    const char *parts[3] = { motion.has_tilt ? "TILT" : 0, motion.has_gyro ? "GYRO" : 0, motion.has_rumble ? "RUMBLE" : 0 };
    for (int i = 0; i < 3; i++) if (parts[i]) { if (o != l[0]) *o++ = ' '; const char *s = parts[i]; while (*s) *o++ = *s++; }
    copy(o, " FOUND");
    int m = profile.motion_mode;
    if ((m == MOTION_GYRO_TURN && !motion.has_gyro) || (m >= MOTION_TILT_LOOK && !motion.has_tilt))
        copy(l[1], m == MOTION_GYRO_TURN ? "NO GYRO: PICK A TILT MODE" : "NO TILT: PICK GYRO TURN");
    copy(l[l[1][0] ? 2 : 1], slot_status());
}

// Live readout for the sensors in use, e.g. "TILT +12 -3  GYRO +0".
void controls_readout(char *o) {
    char b[8];
    o[0] = 0;
    if (!motion_tilt_ok() && !motion_gyro_ok()) return;
    char *p = o;
    if (motion_tilt_ok()) {
        copy(p, "TILT "); p += 5;
        for (int k = 0; k < 2; k++) {
            int v = k ? motion.tilt_y : motion.tilt_x;
            if (v >= 0) *p++ = '+';
            fmt_int(b, v); copy(p, b); while (*p) p++;
            *p++ = ' ';
        }
        *p++ = ' ';
    }
    if (motion_gyro_ok()) {
        copy(p, "GYRO "); p += 5;
        if (motion.gyro_z >= 0) *p++ = '+';
        fmt_int(b, motion.gyro_z); copy(p, b); while (*p) p++;
    }
    *p = 0;
}

// Button guide (both pages): "KEYS  ACTION" (two spaces split the columns),
// at most 27 characters so the menu font fits.
static const char *const guide_halo[CONTROLS_GUIDE_LINES] = {
    "D-PAD UP/DN  MOVE", "D-PAD L/R    TURN", "HOLD A + L/R  STRAFE", "R            FIRE",
    "L            GRENADE", "B            MELEE", "A            JUMP", "SELECT       SWAP/HOLD MENU",
    "START        RELOAD/PICK UP", "HOLD START   SCOREBOARD", "START+SELECT  PAUSE", "GYRO AIM     L/R STRAFES" };
static const char *const guide_classic[CONTROLS_GUIDE_LINES] = {
    "D-PAD UP/DN  MOVE", "D-PAD L/R    TURN", "L / R        STRAFE", "A            FIRE / MELEE",
    "B            JUMP", "L + R        GRENADE", "TAP SELECT   SWAP WEAPON", "HOLD SELECT  QUICK MENU",
    "START        PAUSE", "TILT/GYRO    AIM", "SIM SENSOR   HOLD L+D-PAD", "" };
const char *const *controls_guide(void) { return profile.layout == LAYOUT_HALO ? guide_halo : guide_classic; }
