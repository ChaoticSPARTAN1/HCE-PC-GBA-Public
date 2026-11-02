#pragma once
// Wedges clockwise from up (must match tools/cook_radial.py).
enum { W_RZOOM, W_RGRENADE, W_RFLASH, W_RCROUCH, W_RSCORE, W_RRELOAD, W_RMELEE, W_RPAUSE };
enum { RAD_NONE, RAD_ZOOM, RAD_GRENADE, RAD_FLASHLIGHT, RAD_CROUCH, RAD_SCORE, RAD_RELOAD, RAD_MELEE, RAD_PAUSE, RAD_SWAP, RAD_SANDBOX };

extern int radial_open, radial_pointed;
int radial_input(u16 held, u16 hit, u8 disabled_mask, int sandbox);   // returns RAD_*; START always pauses
void radial_reset(void);
void radial_cancel(void);                                  // a combo used SELECT: no swap / wedge until it is released
void hud_draw_radial(int pointed, u8 disabled_mask, const char *label, const char *hint);
