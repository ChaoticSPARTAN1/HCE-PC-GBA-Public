#pragma once
typedef struct {
    int weapon;               // 0..9 viewmodel index, -1 none
    int mag, reserve;         // reserve -1: energy weapon, mag is the battery percent
    int shield, shield_max, health, health_max;
    int frags, plasmas;
    int fire_frame, bob_x, bob_y;   // 0 idle, 1 fire, 2 charge; source melee/flash/reload indices follow
    int ndots; int dot_x[4], dot_y[4], dot_pal[4];
    int on_target, zoom, nade_type;
    int heat, overheat;       // heat 0..100 (-1 = no heat bar), overheat flag
    int meter_heat, meter_battery, meter_charge;   // 0..100 values for the baked viewmodel meters
    int yaw;                  // player yaw (binary angle): assault rifle compass
    int overshield, shield_flash;   // overshield 0..2*shield_max (CE layers: red, then green); depleted-bar flash on
    int vm_alpha;             // active camo: viewmodel blend weight 1..15 of 16 (0 = opaque)
    int vm_hidden;            // riding a third-person or weaponless seat: no viewmodel / hands / FP flash
    int vm_overlay;           // radial overlay borrows the otherwise unused viewmodel tiles
    int mounted_reticle;      // vehicle type 0..7, -1 on foot / passenger
} HudState;
extern unsigned short dbg_vm_drawn;   // harness: 1 when the last HUD frame drew the viewmodel

void hud_init(void);
void hud_set_weapon(int w);
void oam_begin(void);
void obj_add(int x, int y, int shape, int size, int tile, int pal, int prio);
void obj_text(int x, int y, const char *s, int pal);
void hud_text(int x, int y, const char *s);          // small font; markup: bytes 1..15 colour, TXT_ICON + n icon
void hud_text_center(int y, const char *s);
int hud_text_width(const char *s);
void hud_text_wide(int on);                          // full-page overlays: viewmodel tiles become text strips
int hud_colour(const u8 *rgb);
#define TXT_ICON 0x80                      // icon codes sit above ASCII
void obj_text_center(int y, const char *s, int pal);
void hud_draw(const HudState *h);
void oam_end(void);
void oam_commit(void);
void oam_hide_all(void);
void hud_world_blend(int dim, int flashlight, int vm_alpha, int flash);   // flash 0..16: white lighten (telefrag warning)   // vm_alpha: semi-transparent viewmodel weight (0 = none)
extern const int HUD_T_BAR_FULL;                     // a solid 8x8 tile in colour 1 (the heat bar segment)
enum { PAL_WHITE = 1, PAL_YELLOW = 3, PAL_RED = 4, PAL_CYAN = 5, PAL_GREY = 6, PAL_DOT_RED = 7, PAL_DOT_YELLOW = 8 };
