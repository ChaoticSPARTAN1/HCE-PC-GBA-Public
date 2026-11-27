// Shared engine types and entry points.
#pragma once
#include "gba.h"

// ---- fixed point
// World positions are Q8 (256 = one Halo unit). Simulation keeps Q12 and
// shifts down for collision and rendering. Angles are 16-bit binary angles.
#define Q8(x) ((s32)((x) * 256))
extern const s16 sin_lut[1024];      // Q14, quarter-wave expanded to full circle
static inline __attribute__((always_inline)) s32 fsin(u16 a) { return sin_lut[a >> 6]; }
static inline __attribute__((always_inline)) s32 fcos(u16 a) { return sin_lut[(u16)(a + 16384) >> 6]; }
u16 fatan2(s32 x, s32 z);            // yaw of direction (x,z): 0 = +z, 16384 = +x
u32 isqrt(u32 v);
// Reciprocal table 2^24/n (n < 4096, EWRAM) for divide-free ratios in hot code.
extern const u32 recip_tab[4096];
// n/d in Q(sh) for 0 <= n <= d (d > 0), ~11 significant bits. 32-bit only:
// n' <= d' keeps n' * 2^24/d' within 2^24.
static inline __attribute__((always_inline)) u32 frac_q(u32 n, u32 d, int sh) {
    if (d >= 1u << 19) { d >>= 8; n >>= 8; }
    if (d >= 1u << 15) { d >>= 4; n >>= 4; }
    while (d >= 4096) { d >>= 1; n >>= 1; }
    return (n * recip_tab[d]) >> (24 - sh);
}
u32 rng(void);
void rng_seed(u32 s);                // lockstep / replay: every console starts the match from one seed
u32 rng_peek(void);
static inline s32 rng_range(s32 n) { return (s32)((rng() >> 8) % (u32)n); }

// ---- input (sampled every VBlank; edges latched until consumed)
extern u16 key_held, key_hit, key_chords;
extern u16 key_start_age, key_select_age; // VBlanks since the latest physical press/release
void input_frame(void);              // call once per simulation tick
extern volatile u32 vblank_count;

// ---- video
#define VIEW_W 120
#define VIEW_H 80
#define FB_STRIDE 120
#define VIEW_MAX_W 120
#define VIEW_MAX_H 80
extern int render_width, render_height;
void render_resize(int mode);         // 120x80 / 108x72 / 96x64; local presentation only
void video_init_mode4(void);
void video_init_menu(const u16 *pal);   // 1:1 Mode 4 page for menus; drops any queued match frame
u16 *video_backbuffer(void);
void video_flip(void);               // queues the frame for the next VBlank (triple buffered)
void video_flush(void);              // waits until the queued frame is on screen
void video_wait_vblank(void);

// ---- renderer
typedef struct { s32 x, y, z; u16 yaw; s16 pitch_px; u16 focal; } Camera;  // Q8; focal px, 0 = default 86
void render_init(void);
u16 *render_menu_buffer(void);       // texture-cache storage while outside a match
void render_begin(const Camera *cam, u16 *target);
void render_world(void);
// Billboard: world feet position Q8, size Q8, sprite sheet frame.
typedef struct {
    const u8 *sheet; u16 sheet_w; u8 fw, fh; u8 frame_x, frame_y;
    s32 x, y, z; s16 w, h; u8 team; u8 bright; // bright bit4: surface centre; frame_x/frame_y/team carry signed Q7 normal XYZ
    u8 refract;                      // 1..4 active camo: the sprite keeps refract-1 of every 4 opaque texels (2x2 ordered
                                     // dither), the rest show the scene refracted and tinted (1 = full camo);
                                     // 5..7 overlay: one to three pixels in four, the rest remain available to the scene
    const u8 *rows;                  // impostor spans; bright bit 5: u32 trimmed player row offsets
    u8 zbias;                        // draw-order bias toward the camera, 1/8 units (surface decals beat their own surface)
} Billboard;
void render_billboard(const Billboard *b);
int render_bb_room(void);            // billboard slots left this frame, keeping the foliage impostors' share
// Oriented streak (projectiles, tracers, flames): a world-space segment from
// head to tail, drawn as a tapered line coloured head -> tail from a cooked
// style record (art_data.h streak_style, STREAK_REC bytes: 8 palette indices
// head..tail, rim, fade, head width, tail width, length). Depth-ordered with
// the world through the bucket list; long segments are split by depth.
// Render-only: never touches sim state or rng().
typedef struct {
    s32 hx, hy, hz, tx, ty, tz;      // world Q8: head, tail
    const u8 *style;                 // cooked record
    u8 wmul;                         // width multiplier, Q4 (16 = the style's widths)
    u8 alpha;                        // overall density 0..16 (16 = solid; ordered dither below)
    u8 fixc;                         // nonzero: one palette index for the whole streak (colour by age, e.g. a smoke ribbon)
} Streak;
void render_streak(const Streak *s);
void render_end(void);
// Profiling: cycles spent in the last frame's phases.
typedef struct { u32 frame, clear, transform, raster, sim, fps_x10, tris_drawn, worst_frame;
                 // Per-frame averages over the last fps window (ticks x100):
                 u32 ticks, rays, ray_cyc, bots, move, proj, pixels, binned;
                 u32 avg_frame, avg_sim, avg_xform, avg_raster, avg_tris, avg_bb;
                 u32 avg_stk, avg_nstk;      // streaks: draw cycles and pieces drawn (x100) per frame
                 u32 wf_sim, wf_xform, wf_raster, wf_ticks;   // breakdown of the window's worst frame
                 u32 link_isr, net; } Profile;   // System Link: library ISRs and protocol, cycles per frame
extern Profile prof_acc;             // window accumulators behind the averages
extern Profile prof;
u32 timer_cycles(void);

// ---- collision (Q8 positions)
typedef struct { s32 x, y, z; } V3;
int col_floor(s32 x, s32 y, s32 z, s32 *out_y, s16 *out_ny);
void col_slide(V3 *p, s32 radius, s32 height, int *on_ground);
int col_ray(const V3 *a, const V3 *b, V3 *hit, V3 *normal);   // returns 1 if wall hit, hit = point
int col_los(const V3 *a, const V3 *b);                         // 1 if clear
void collide_scratch_reset(void);                              // re-zero VRAM tri_seen after render/HUD pass

// ---- sound
void sound_init(void);
enum { SFX_PISTOL, SFX_RIFLE, SFX_SNIPER, SFX_ROCKET, SFX_EXPLODE, SFX_PLASMA, SFX_NEEDLE,
       SFX_HIT, SFX_SHIELD, SFX_MENU_MOVE, SFX_MENU_OK, SFX_PICKUP, SFX_DIE, SFX_RELOAD, SFX_MELEE, SFX_THROW };
void sfx(int id, s32 dist_q8);

// ---- text (bitmap font into Mode 4 page)
void text_draw(u16 *page, int x, int y, const char *s, u8 colour);
void text_draw_center(u16 *page, int y, const char *s, u8 colour);
int text_width(const char *s);
void fmt_int(char *out, int v);

// ---- states
void menu_run(void);                 // returns when a match should start
void menu_background(u16 *destination); // foreground decode keeps link/audio IRQs live
void menu_background_invalidate(void); // called before rebuilding world textures
void match_run(void);                // returns when match ends
// Halo PC game-variant vehicle options (vehicle.h VSET_*): red's and blue's vehicle set, the
// custom counts per team (warthog, ghost, scorpion, rocket warthog, banshee, gun turret), respawn time.
typedef struct { u8 vset[2]; u8 vcount[2][6]; u8 vresp; u8 wraith[2]; } VehSettings;
typedef struct { u8 bots; u8 difficulty; u8 score_limit; u8 time_limit_min; u8 loadout[2]; u8 map; u8 suicide_penalty; u8 ladders; VehSettings veh; u8 pistol_auto; } MatchSetup;

// ---- player profile (profile.c): armour colour, saved in SRAM
#define ARMOR_COLOURS 18
// Player profile + control settings (profile.c, SRAM).
enum { MOTION_OFF, MOTION_GYRO_TURN, MOTION_TILT_LOOK, MOTION_TILT_FULL, MOTION_MODES };
enum { CONSOLE_GBA, CONSOLE_GBA_SP, CONSOLE_SLOTS };
enum { ASSIST_OFF, ASSIST_LOW, ASSIST_NORMAL, ASSIST_HIGH, ASSIST_MAX, ASSIST_LEVELS };

// Local presentation only: never included in match rules or lockstep commands.
enum { VEH_DETAIL_CINEMATIC, VEH_DETAIL_HIGH, VEH_DETAIL_MEDIUM, VEH_DETAIL_LOW,
       VEH_DETAIL_SUPER_LOW, VEH_DETAIL_LEVELS };
enum { PRESENT_OFF, PRESENT_NEAR, PRESENT_FULL, PRESENT_LEVELS };
enum { QUALITY_SUPER_LOW, QUALITY_LOW, QUALITY_MEDIUM, QUALITY_HIGH,
       QUALITY_EPIC, QUALITY_CINEMATIC, QUALITY_PRESETS, QUALITY_CUSTOM = QUALITY_PRESETS };
typedef struct {
    u8 armor; char name[12];            // name: 11 chars + NUL
    u8 motion_mode, motion_sens;        // sens 1..10
    u8 invert_y, aim_assist;            // aim_assist ASSIST_*
    u8 aim_slowdown, auto_pitch, rumble;
    u8 motion_sim;                      // 1: a key modifier + D-pad stands in for the tilt/gyro sensor (testing without one)
    u8 layout;                          // LAYOUT_*: button layout (local mapping only; the command word is the same)
    u8 suicide_penalty;                 // Quick Battle default: 1 = suicide -1 kill (CE), 0 = off
    u8 ladders;                         // Quick Battle LADDERS: LADDERS_LIFT (default, user design) / LADDERS_CLASSIC (CE)
    u8 pistol_auto;                     // tag default: held trigger repeats; optional SEMI variant
    u8 vehicle_detail;                  // VEH_DETAIL_*; existing SRAM values 0..3 retain their meaning
    u8 ground_detail;                   // local source texture detail; mip-filtered nearby
    u8 view_scale;                      // quality / balanced / performance world resolution
    u8 sandbox_radial;                  // solo-only testing: radial pause wedge cycles weapon with source starting ammo
    u8 effects_quality, decal_quality;  // PRESENT_*; decorative render submission only, not simulation
    u8 gyro_console;                    // CONSOLE_GBA (top slot) / CONSOLE_GBA_SP (bottom slot, 180 deg)
    u8 invert_x;                        // invert horizontal motion turn (GYRO TURN / TILT FULL)
} PlayerProfile;
enum { LADDERS_LIFT, LADDERS_CLASSIC };
enum { LAYOUT_HALO, LAYOUT_CLASSIC, LAYOUTS };
extern PlayerProfile profile;
extern const char *const armor_names[ARMOR_COLOURS];
extern const u8 armor_rgb[ARMOR_COLOURS][3];
void profile_load(void);
void profile_save(void);
extern const char *const quality_names[QUALITY_PRESETS + 1];
int profile_quality_current(void);       // exact match, otherwise CUSTOM; never modifies profile
int profile_quality_apply(int quality);  // apply a named presentation preset; CUSTOM/invalid returns 0
void armor_ramp(int colour, vu16 *dst);
void armor_assign(u8 *out, int nslots, const u8 *human_colours, int nhumans);
extern MatchSetup setup;
// System Link match handed from the lobby to match_run (active = 0: solo).
typedef struct { u8 active, human_mask, self_id, delay, loopback, resume, map; u32 seed; const char *end_msg; } LinkMatch;   // map: map_table index
extern LinkMatch link_match;
int system_link(void);              // menu.c lobby: 1 = a link match is configured
