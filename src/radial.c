// Hold-SELECT radial quick menu, after the SNES project's v25 design:
// hold SELECT to open, point with the D-pad (8 directions), release to run
// the pointed wedge; B runs it at once; START pauses. A quick tap with no
// pointing switches weapons (the GBA has no spare face button for it).
#include "engine.h"
#include "radial.h"

#define OPEN_TICKS 4      // ~0.13 s before the ring shows
#define TAP_TICKS  7      // released within 6 ticks (0.2 s) without pointing = tap

int radial_open, radial_pointed = -1;
static int held_t, moved, armed, swallow;

static int direction(u16 k) {
    int up = k & KEY_UP, dn = k & KEY_DOWN, lf = k & KEY_LEFT, rt = k & KEY_RIGHT;
    if (up && rt) return 1;
    if (dn && rt) return 3;
    if (dn && lf) return 5;
    if (up && lf) return 7;
    if (up) return 0;
    if (rt) return 2;
    if (dn) return 4;
    if (lf) return 6;
    return -1;
}

static int run(int wedge, u8 disabled, int sandbox) {
    if (wedge < 0 || (disabled & (1 << wedge))) return RAD_NONE;
    if (sandbox && wedge == W_RPAUSE) return RAD_SANDBOX;
    return RAD_ZOOM + wedge;
}

int radial_input(u16 held, u16 hit, u8 disabled, int sandbox) {
    if (swallow) {                       // B or START already acted: wait for SELECT release
        if (!(held & KEY_SELECT)) { swallow = 0; radial_open = 0; radial_pointed = -1; }
        return RAD_NONE;
    }
    if (held & KEY_SELECT) {
        if (!armed) { armed = 1; held_t = 0; moved = 0; radial_pointed = -1; }
        held_t=key_select_age/2;
        if (held_t<1) held_t=1;
        if (held_t >= OPEN_TICKS) radial_open = 1;
        int d = direction(held);
        if (d >= 0) { radial_pointed = d; moved = 1; radial_open = 1; }
        if (radial_open && (hit & KEY_START)) { swallow = 1; return RAD_PAUSE; }
        if (radial_open && (hit & KEY_B) && radial_pointed >= 0) { swallow = 1; return run(radial_pointed, disabled, sandbox); }
        return RAD_NONE;
    }
    if (!armed) {
        // Pressed and released between two ticks (a tap shorter than 1/30 s):
        // the edge is latched but SELECT is no longer held. Still a tap.
        return (hit & KEY_SELECT) && key_select_age<TAP_TICKS*2 ? RAD_SWAP : RAD_NONE;
    }
    armed = 0;
    if (held_t<key_select_age/2) held_t=key_select_age/2;
    int r = RAD_NONE;
    if (!moved && held_t < TAP_TICKS) r = RAD_SWAP;
    else if (radial_pointed != W_RSCORE) r = run(radial_pointed, disabled, sandbox);   // SCORE is a peek
    radial_open = 0; radial_pointed = -1;
    return r;
}

void radial_cancel(void) { armed = 0; radial_open = 0; radial_pointed = -1; swallow = 1; }
void radial_reset(void) { radial_open = 0; radial_pointed = -1; armed = 0; swallow = 0; }
