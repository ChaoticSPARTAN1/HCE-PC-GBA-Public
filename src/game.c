// Battle Creek Slayer: actors, weapons, projectiles, pickups, bots, scoring.
// Simulation runs at 30 Hz. Actor positions are Q12; collision and rendering
// use Q8 (>> 4).
#include <stddef.h>
#include "engine.h"
#include "hud.h"
#include "map.h"
#include "art_data.h"
#include "radial.h"
#include "sfx_data.h"
#include "net.h"
#include "link.h"
#include "motion.h"
#include "controls.h"
#include "tuning_data.h"
#include "vehicle.h"
#include "vehicle_combat_data.h"

#define MAX_ACTORS  4
#define MAX_PROJ    48          // flame particles live briefly but come 15 a second per flamethrower
#define MAX_FX      32          // explosions, sparks, and the impact debris (impacts.json)
#define MAX_PICKUPS (MAP_MAX_PICKUPS + 16)
// Streak styles hold palette indices of map 0's palette: remapped per map (map_select).
EWRAM_BSS static u8 map_streak_style[STREAK_TYPES * STREAK_REC];
#define RADIUS8     51
#define HEIGHT8     179
#define EYE8        159
#define SHIELD_MAX  100
#define HEALTH_MAX  100
#define RESPAWN_TICKS 90
#define GRAVITY     20          // grenades: Q12 per tick^2 (projectile drop, unchanged)
// Biped movement from the owned tags and the reference physics:
#define BIPED_G_Q16 234         // physics.c global_gravity 0.0035651792 units/tick^2 (9.78 m/s^2 / 3.048 m/u / 30^2) = 233.65 Q16
#define JUMP_VY     287         // characters\cyborg_mp biped "jump velocity" 0.07 units/tick (bipeds.c biped_jump) = 286.7 Q12
#define AIR_ACC     5           // globals player information "airborne acceleration" 0.035 / 30 per tick (bipeds.c) = 4.78 Q12/tick
#define JUMP_RECOVERY 5         // bipeds.c biped_update_jumping: a jump needs jump_recovery_timer > 5 grounded ticks
#define TUCK8       (HEIGHT8 - 128)   // crouching in the air tucks the feet up (bipeds.c crouch_velocity): 0.7 - 0.5 units
#define TUCK_STEP   9           // biped "crouch transition time" 0.2 s = 6 ticks
#define MP_FRAGS    4           // globals grenades[frag] "maximum count" 4: game_engine_postspawn_player_update gives the
                                // maximum (2 with 5+ players, 1 with 9+; Quick Battle has at most 4), plasma 0
#define LIFT_VY     273         // ladder lift: SNES ladder_climb CLIMB_SPEED 2.0 units/s (user design: Halo 2 style lift)
#define LIFT_STEER  20          // ladder lift: mid-air steering while lifted, Q12/tick^2 (design)
#define CLIMB_VY    300         // ladders CLASSIC: CE climbs at the ground speed, mostly upward (bipeds.c move_direction.k *= 5)
#define EXIT_V      307         // ladder top: the step onto the landing at 2.25 units/s (SNES TRANSFER_SPEED)
#define TP_TRIGGER  128         // game_engine.c game_engine_update_teleporter: trigger_radius 0.5 units (sphere)
#define TP_RESET    256         // ... reset_radius 1.0 units
#define TELEFRAG_T  90          // players.c players_update_after_game: telefrag_timeout >= 90 kills the blocker
#define CAMO_TICKS  1350        // active camo: 45 s
#define CAMO_FADE   45          // the last 1.5 s of camo fade it out
#define OS_MAX      (2 * SHIELD_MAX)   // overshield: two more shield layers on top (CE shield vitality 3.0)
#define OS_CHARGE   90          // 3 s charge-up after the pickup
#define OS_DECAY    27          // afterwards two points drain every 27 ticks (CE damage.c: the 2x overcharge decays in 90 s)
#define PITCH_MAX   6396        // look pitch limit, binary angle (35.1 degrees; a multiple of the 12-unit pitch step)

enum { W_PISTOL, W_AR, W_SNIPER, W_ROCKET, W_NEEDLER, W_PLASMA, W_SHOTGUN, W_PPISTOL, W_FUELROD, W_FLAME, NUM_W, W_NONE = 255 };
enum { P_NONE, P_ROCKET, P_NEEDLE, P_PLASMA, P_FRAG, P_PNADE, P_PPBOLT, P_OVERCHARGE, P_FUELROD, P_FLAME,
       P_VBOLT, P_TBOLT, P_SHELL, P_VFUELROD, P_MORTAR };   // vehicle weapons
enum { FX_EXPLODE, FX_SPARK, FX_SHIELD, FX_SMOKE, FX_FREXPLODE, FX_PELLET, FX_FRAGEXP, FX_PNADEEXP, FX_COLUMN, FX_CLODS, FX_SUPER,
       FX_MORTAR_CHARGE,FX_MORTAR_SMOKE,FX_MORTAR_TRAIL,FX_MORTAR_BLAST,FX_MORTAR_RING,
       FX_IMP = 16, FX_VEHICLE_FLASH = 128, FX_FLAME_FP, FX_FLAME_WORLD }; // source attachment visuals
EWRAM_BSS static u8 stuck_flash;             // render-only: blue screen-edge flash after this console's player is stuck
// Pickup kinds: weapons are their W_ id (tools/cook_art.py PICKUP_KINDS), then these.
enum { K_FRAG = NUM_W, K_PLASMA_NADE, K_HEALTH, K_OVERSHIELD, K_CAMO };

// Energy weapons keep their battery in mag as tenths of a percent (0..1000).
// heat: per shot, 100 = overheat (vent: cooldown ovh ticks, heat then resets).
typedef struct {
    const char *name;
    u8 automatic, rate; s16 mag; u8 reload;
    s16 reserve_max, start_reserve;
    s16 damage; u8 shield_mul4, health_mul4, head;
    u16 spread, autoaim; s32 range8;
    u8 projectile, sfx, energy, pref_range;
    u8 cost, heat, ovh, engage;      // ammo/battery per shot; heat per shot; vent ticks; bot engage range (units, 0 = any)
    s8 fire_ev, reload_ev, fire_alt, reload_alt;   // baked events (-1: SFX table / none); alt = stand-in if not baked
} WeaponDef;

// Rate, magazine, reload, reserves, damage and multipliers, spread and heat come from the
// owned weapon tags (tools/cook_tuning.py -> tuning_data.h TW_*); rate is the fastest whole tick.
static const WeaponDef wdefs[NUM_W] = {
    { "PISTOL",          0, TW_RATE_0, TW_MAG_0, TW_RELOAD_0, TW_RESMAX_0, TW_RESSTART_0, TW_DAMAGE_0, TW_SMUL_0, TW_HMUL_0, 1, TW_SPREAD_0,  900, 40 * 256, P_NONE,   SFX_PISTOL,  0, 10,  1, TW_HEAT_0,  0,  0,
      -1, EV_RELOAD_PISTOL, -1, -1 },
    { "ASSAULT RIFLE",   1, TW_RATE_1, TW_MAG_1, TW_RELOAD_1, TW_RESMAX_1, TW_RESSTART_1, TW_DAMAGE_1, TW_SMUL_1, TW_HMUL_1, 0, TW_SPREAD_1, 1100, 30 * 256, P_NONE,   SFX_RIFLE,   0,  6,  1, TW_HEAT_1,  0,  0,
      -1, EV_RELOAD_ASSAULT_RIFLE, -1, -1 },
    { "SNIPER RIFLE",    0, TW_RATE_2, TW_MAG_2, TW_RELOAD_2, TW_RESMAX_2, TW_RESSTART_2, TW_DAMAGE_2, TW_SMUL_2, TW_HMUL_2, 2, TW_SPREAD_2,  500, 60 * 256, P_NONE,   SFX_SNIPER,  0, 18,  1, TW_HEAT_2,  0,  0,
      -1, EV_RELOAD_SNIPER_RIFLE, -1, -1 },
    { "ROCKET LAUNCHER", 0, TW_RATE_3, TW_MAG_3, TW_RELOAD_3, TW_RESMAX_3, TW_RESSTART_3, TW_DAMAGE_3, TW_SMUL_3, TW_HMUL_3, 0, TW_SPREAD_3,  700, 60 * 256, P_ROCKET, SFX_ROCKET,  0,  9,  1, TW_HEAT_3,  0,  0,
      -1, EV_RELOAD_ROCKET_LAUNCHER, -1, -1 },
    { "NEEDLER",         1, TW_RATE_4, TW_MAG_4, TW_RELOAD_4, TW_RESMAX_4, TW_RESSTART_4, TW_DAMAGE_4, TW_SMUL_4, TW_HMUL_4, 0, TW_SPREAD_4, 1600, 30 * 256, P_NEEDLE, SFX_NEEDLE,  0,  7,  1, TW_HEAT_4,  0,  0,
      -1, EV_RELOAD_NEEDLER, -1, -1 },
    { "PLASMA RIFLE",    1, TW_RATE_5, TW_MAG_5, TW_RELOAD_5, TW_RESMAX_5, TW_RESSTART_5, TW_DAMAGE_5, TW_SMUL_5, TW_HMUL_5, 0, TW_SPREAD_5, 1100, 30 * 256, P_PLASMA, SFX_PLASMA,  1,  6, 10, TW_HEAT_5, 45,  0,
      -1, EV_OVERHEAT, -1, -1 },
    // Shotgun: 15 pellets per shot (damage is per pellet), 12-shell tube loaded a shell at a time.
    { "SHOTGUN",         0, TW_RATE_6, TW_MAG_6, TW_RELOAD_6, TW_RESMAX_6, TW_RESSTART_6, TW_DAMAGE_6, TW_SMUL_6, TW_HMUL_6, 0, TW_SPREAD_6,  900,  3 * 256, P_NONE,   SFX_PISTOL,  0,  1,  1, TW_HEAT_6,  0,  3,
      EV_FIRE_SHOTGUN, EV_RELOAD_SHOTGUN, -1, -1 },
    // Plasma pistol: semi-auto bolts; hold to overcharge (see pp_charge).
    { "PLASMA PISTOL",   0, TW_RATE_7, TW_MAG_7, TW_RELOAD_7, TW_RESMAX_7, TW_RESSTART_7, TW_DAMAGE_7, TW_SMUL_7, TW_HMUL_7, 0, TW_SPREAD_7,  900, 30 * 256, P_PPBOLT, SFX_PLASMA,  1,  5,  6, TW_HEAT_7, 60, 25,
      EV_FIRE_PLASMA_PISTOL, EV_OVERHEAT_PLASMA_PISTOL, -1, -1 },
    // Fuel rod gun (CE PC): 5-round magazine, arcing explosive rod; 5 quick shots overheat it.
    // Owned PC tag: no magazine and 0 rounds per shot, so unlimited rounds limited by heat (energy-style, cost 0).
    { "FUEL ROD GUN",    0, TW_RATE_8, TW_MAG_8, TW_RELOAD_8, TW_RESMAX_8, TW_RESSTART_8, TW_DAMAGE_8, TW_SMUL_8, TW_HMUL_8, 0, TW_SPREAD_8,  700, 40 * 256, P_FUELROD, SFX_ROCKET, TW_RESMAX_8 < 0, 10, TW_RESMAX_8 < 0 ? 0 : 1, TW_HEAT_8, 45,  0,
      EV_FIRE_FUEL_ROD, EV_RELOAD_FUEL_ROD, EV_FIRE_ROCKET_LAUNCHER, EV_RELOAD_ROCKET_LAUNCHER },
    // Flamethrower: a particle every 2 ticks while held, 100 fuel per tank (one per particle).
    { "FLAMETHROWER",    1, TW_RATE_9, TW_MAG_9, TW_RELOAD_9, TW_RESMAX_9, TW_RESSTART_9, TW_DAMAGE_9, TW_SMUL_9, TW_HMUL_9, 0, TW_SPREAD_9,  700,  3 * 256, P_FLAME,  SFX_ROCKET,  0,  1,  1, TW_HEAT_9,  0,  2,
      EV_FLAME_START, EV_RELOAD_FLAMETHROWER, -1, -1 },
};
#define PP_CHARGE_T   18        // ticks of held fire until the plasma pistol is overcharged
#define PP_OVER_COST  50        // battery (tenths of a percent) per overcharged bolt
#define FR_GRAVITY    7         // fuel rod drop, Q12 per tick^2
#define FR_SPEED      TW_SPEED_8   // tag launch speed
#define FLAME_SPEED   700
#define FLAME_LIFE    14
#define BURN_TICKS    60        // set alight: 2 damage every 3 ticks for 2 s
// Needler (CE): slow homing needles embed in the target and each detonates
// after NEEDLE_FUSE; the 7th embedded sets off the supercombine: each embedded
// needle explodes with the tag's 60 CE points (full within 0.5 units, 40 at 1.0).
// bounces: 0 flying, 1 embedded in actor `target` (vx..vz = offset), 2 stuck in the world.
#define NEEDLE_SPEED  TW_SPEED_4         // tag: 0.133 units per tick
#define NEEDLE_FUSE   TUNE_NEEDLE_FUSE   // tag timer (starts at rest): 22 ticks
#define NEEDLE_DAMAGE TW_DAMAGE_4        // attached detonation: 10 CE points
#define NEEDLE_SUPER  TUNE_SUPER_COUNT   // engine: more than 6 attached

typedef struct {
    s32 x, y, z, vx, vy, vz;            // Q12
    u16 yaw; s16 pitch;                 // pitch: binary angle, + = up, |pitch| <= PITCH_MAX
    s16 shield, health, overshield;
    u8 alive, is_bot, on_ground, team;
    u8 assist, auto_pitch;              // humans: aim assist level (ASSIST_*), auto vertical aim (fixed per match)
    u8 weapon[2]; s16 mag[2], reserve[2]; u8 cur;
    u8 frags, plasmas;
    s16 cooldown, reload, shield_delay, respawn, fire_anim, camo, heat[2];
    s16 charge, burn; u8 burn_by, overheat, flaming;   // plasma pistol charge ticks; burning; venting; flame emitted this tick
    s16 kills, deaths;
    s16 walk_phase, select_hold, needles_stuck, needle_timer;
    u8 last_attacker;
    u8 crouch, nade_type, zoom, flashlight;     // radial toggles; zoom 0 = 1x
    u8 multi, spree; u32 last_kill;             // announcer medals
    s32 known_x, known_y, known_z; u32 known_tick; // bot: last place an enemy was seen or heard
    // bot brain
    s8 target; s16 react, think, strafe_t; s8 strafe_dir; s16 stuck_t; s32 stuck_x, stuck_z;
    u8 stuck_n; s8 backoff, back_strafe; u16 bad_u, bad_v; u32 bad_until;   // nav node ids: maps have > 255 nodes
    s32 safe_x, safe_y, safe_z;                 // last position standing on a floor (fall guard), Q12   // unstick: back-off ticks, edge avoided until bad_until
    u8 path_len, path_pos; s16 goal_t; s16 aim_err;   // path: bot_path[actor] (nav ids need 16 bits)
    s16 camo_reveal, os_charge;                 // camo revealed Q8 (256 = fully visible; regrows to 0); overshield charge-up ticks left
    u8 bloom, spin, rof_frac, spare;            // firing error 0..255 (min..max), rate spin-up 0..255 (slow..fast), refire ticks Q4 remainder
} Actor;

// Traversal state per actor (EWRAM: IWRAM is full). Sim state: in sim_hash.
typedef struct { s16 telefrag; u8 tp_src, blocking, lift, tuck, gfrac, ground_t, block_tp, exit_t; } ActorX;   // exit_t: bot step-hop ticks
typedef struct { s32 x, y, z, vx, vy, vz; u8 type, owner, target, bounces; s16 life; } Proj;
typedef struct { s16 x, y, z, vx, vy, vz; u8 type, frame, timer, active; } Fx; // presentation Q8 positions/Q12 velocities, unchanged 16-byte pool
_Static_assert(sizeof(Fx)==16,"FX pool budget");
typedef struct { s32 x, y, z; u8 kind, present, dynamic; s16 timer, respawn, mag, reserve; } Pickup;
typedef struct { s16 forward, strafe, turn, pitch_d; u8 fire, fire_hit, jump, swap, grenade, pickup, melee, reload, nosmart, vuse; } Cmd;   // vuse: 1 enter, 2 leave, 3 change seat, 4 flip a vehicle

static Actor act[MAX_ACTORS];
EWRAM_BSS static ActorX ax[MAX_ACTORS];
#define AX(a) (&ax[(a) - act])
EWRAM_BSS static u16 bot_path[MAX_ACTORS][24];   // planned nav nodes (EWRAM: IWRAM is full)
#define APATH(a) bot_path[(a) - act]
// Vehicles (vehicle.c, game.c "vehicles"): the vehicle and seat each actor rides (-1: on foot). Sim state.
EWRAM_BSS s8 actor_veh[MAX_ACTORS];
EWRAM_BSS u8 actor_seat[MAX_ACTORS];
EWRAM_BSS static s16 veh_wait[MAX_ACTORS];   // ticks before this actor may enter again (bots: before they look for one)
EWRAM_BSS static s8 bot_veh_want[MAX_ACTORS]; // cached target vehicle index for on-foot bot search
EWRAM_BSS static u32 bot_plan_tick;           // stagger full pathfinds to at most one bot per tick
typedef struct { s32 x, y, z, fceil, fy; u8 crouch, ceiling, valid; } ActorColRest;
EWRAM_BSS static ActorColRest act_col_rest[MAX_ACTORS];
static void veh_unseat(Actor *a);
static void veh_hit(Vehicle *v, int attacker, int amount, int smul, int hmul);
static void veh_proj_tick(Proj *p, const V3 *a, const V3 *b);
static void veh_proj_end(Proj *p, s32 x, s32 y, s32 z, int victim);
EWRAM_BSS static u8 veh_passing;                           // veh_hit is handing a hull hit to the riders
#define VFR_GRAVITY 12                           // Banshee fuel rod: air gravity scale 0.6 x the actors' gravity
static int veh_ray(const Actor *a, s32 ex, s32 ey, s32 ez, s32 dx, s32 dy, s32 dz, s32 *best_s);
static int veh_point(s32 x, s32 y, s32 z, int owner);
static int nact;
EWRAM_BSS static Proj proj[MAX_PROJ];         // EWRAM: IWRAM is full (renderer + mixer)
EWRAM_BSS static Fx fx[MAX_FX];          // EWRAM: IWRAM is down to ~2.8 KB of stack
EWRAM_BSS static Pickup pick[MAX_PICKUPS];
static int npick;
static u32 tick;
static int game_over, game_over_t, paused, pause_sel, quit_to_menu, restart;
EWRAM_BSS static char msg[2][32]; static s16 msg_t[2];   // msg in EWRAM: IWRAM is the stack's
static Camera camera;
LinkMatch link_match;
volatile u16 match_running;                  // harness: 1 while match_run is in its loop
static const char *wait_name;                // lockstep: "WAITING FOR <name>" overlay
static int nhumans = 1, local_player;        // humans are actors 0..nhumans-1, bots after them
static int det;                              // lockstep or replay: local-only code must not touch sim state
static int lockstep;                         // link match (or the loopback test)
// Bots get call signs (their slot); humans their profile name (exchanged in
// the System Link lobby; PLAYER n until it arrives).
static const char *const bot_names[MAX_ACTORS] = { "VIPER", "HAVOC", "RAZOR", "ONYX" };
EWRAM_BSS static char human_name[MAX_ACTORS][12];
static const char *display_name(int i) { return i < nhumans ? human_name[i] : bot_names[i]; }
static const char *actor_name(int i) { return i == local_player ? "YOU" : display_name(i); }
static u8 actor_col[MAX_ACTORS];             // armour colour index per actor (match_run), for the kill feed
static u8 human_id[MAX_ACTORS];              // link id per human slot (lockstep)
static int legacy_auto;                      // this tick: the solo benchmark drives the local player with the bot brain
#define LOCAL(a) ((a) == &act[local_player])   // sounds, messages and HUD of this console only
static u32 frames, fps_vb;

static inline s32 x8(const Actor *a) { return a->x >> 4; }
static inline s32 y8(const Actor *a) { return a->y >> 4; }
static inline s32 z8(const Actor *a) { return a->z >> 4; }
static s32 dist8(s32 dx, s32 dy, s32 dz) { return (s32)isqrt((u32)(dx * dx + dy * dy + dz * dz)); }
// tan(pitch) in Q12: the vertical aim slope of the look direction.
static s32 pitch_slope(const Actor *a) { return a->pitch ? (fsin((u16)a->pitch) << 12) / fcos((u16)a->pitch) : 0; }
// Humans aim with the assist model; bots (and the solo benchmark's bot-driven
// player) keep their difficulty model, unchanged.
static inline int human_aim(const Actor *a) { return !a->is_bot && !(legacy_auto && a == &act[local_player]); }

// Aim assist levels (humans). cone / mag: scale of the weapon's autoaim cone
// and bullet magnetism (Q8, NORMAL = the bots' values); slow: turn rate while
// the reticle is on an enemy (aim slowdown, Q8); track: share of a strafing
// target's angular speed added to the turn (rotational tracking, Q8).
typedef struct { u16 cone, mag, slow, track; } AssistLv;
static const AssistLv assist_lv[ASSIST_LEVELS] = {
    {   0,   0, 256,   0 },        // OFF: nothing (auto vertical aim is its own toggle)
    { 160, 170, 179,   0 },        // LOW
    { 256, 256, 154,   0 },        // NORMAL
    { 352, 290, 128, 110 },        // HIGH (default): generous
    { 448, 320, 102, 180 },        // MAX
};

// ---- rumble (local console only; written by the sim like sounds, never read by it)
static u8 rumble_t;                          // ticks left on the current pulse
static void rumble_pulse(int ticks) { if (ticks > rumble_t) rumble_t = ticks > 20 ? 20 : ticks; }

static void message(const char *a, const char *b) {
    char *m = msg[0];
    for (int i = 0; i < 31; i++) msg[1][i] = msg[0][i];
    msg_t[1] = msg_t[0];
    int n = 0;
    while (*a && n < 30) m[n++] = *a++;
    while (*b && n < 30) m[n++] = *b++;
    m[n] = 0;
    msg_t[0] = 75;
}

static s32 player_dist8(s32 x, s32 y, s32 z) {
    Actor *p = &act[local_player];
    return dist8(x - x8(p), y - y8(p), z - z8(p));
}

// Baked Halo sound events (tools/bake/audio); fall back to PSG inside sfx().
void sfx_event(int event, s32 dist_q8, int prio);
void sfx_event_owner(int event, s32 dist_q8, int prio, u8 owner);
void audio_stop_owner_event(u8 owner, int event);
static void actor_sound(const Actor *a, int ev, int prio) { if (ev >= 0) sfx_event(ev, player_dist8(x8(a), y8(a), z8(a)), prio); }
// A baked event, or its stand-in while that sample is not baked yet (length 0).
static int ev_or(int ev, int alt) { (void)alt; return ev >= 0 && ev < SFX_EVENTS && sfx_len[ev] ? ev : -1; }
static int weapon_reload_ev(int w) { return ev_or(wdefs[w].reload_ev, wdefs[w].reload_alt); }
static int weapon_action_ev(const Actor *a, int action) {
    int w = a->weapon[a->cur];
    return w < NUM_W ? weapon_action_sfx[w][action] : -1;
}
static void weapon_action_cancel(const Actor *a) {
    u8 owner = (u8)(a - act + 1);
    audio_stop_owner_event(owner, weapon_action_ev(a, 0));
    audio_stop_owner_event(owner, weapon_action_ev(a, 1));
}
static void weapon_ready_sound(const Actor *a) {
    if (!LOCAL(a)) return;
    int event = weapon_action_ev(a, 0);
    if (event < 0) return;   // an empty source animation slot stays silent
    u8 owner = (u8)(a - act + 1);
    audio_stop_owner_event(owner, event);
    sfx_event_owner(event, 0, 2, owner);
}
static void weapon_melee_sound(const Actor *a) {
    weapon_action_cancel(a);
    int event = weapon_action_ev(a, 1);
    if (event >= 0) sfx_event_owner(event, player_dist8(x8(a), y8(a), z8(a)), 2, (u8)(a - act + 1));
}
// Only reload one-shots carry an actor owner. Cancelling one must not cut off
// another player's reload, a weapon report or an engine loop.
static void actor_reload_sound(const Actor *a, int ev, int prio) {
    if (ev < 0) return;
    u8 owner = (u8)(a - act + 1);
    audio_stop_owner_event(owner, ev);   // one shell insertion at a time
    sfx_event_owner(ev, player_dist8(x8(a), y8(a), z8(a)), prio, owner);
}
static void reload_visual_cancel(const Actor *a);
static void cancel_reload(Actor *a) {
    int w = a->weapon[a->cur];
    if (w < NUM_W) audio_stop_owner_event((u8)(a - act + 1), weapon_reload_ev(w));
    a->reload = 0;
    reload_visual_cancel(a);
}
static int overheat_ev(int w) {
    return w == W_PPISTOL ? EV_OVERHEAT_PLASMA_PISTOL : w == W_FUELROD ? ev_or(EV_OVERHEAT_FUEL_ROD, EV_OVERHEAT) : EV_OVERHEAT;
}
static int next_splash_ev = EV_EXPLODE_ROCKET;   // set by the caller before splash()
static int next_splash_fx = FX_EXPLODE;
static s8 next_splash_icon = -1;             // kill-feed icon for the next splash (-1: the owner's weapon)

// ---------------------------------------------------------------- render-only visuals
// Fire frames, muzzle flashes and hitscan tracers. The sim writes these (and
// ages them per tick) but never reads them back; they are not hashed and use
// no rng(), so they cannot change a lockstep or replay result.
typedef struct { u8 flash, fire, melee, seq, seen, prev, hit, hit_os, shell, body_fire, body_melee;
    u8 reload_phase, reload_age, reload_empty; } ActorVis;
_Static_assert(sizeof(ActorVis) == 14, "Reload visuals must use only three bytes per actor");
EWRAM_BSS static ActorVis avis[MAX_ACTORS];
enum { RLV_NONE, RLV_ENTER, RLV_LOOP, RLV_EXIT_EMPTY, RLV_EXIT_FULL };
static const u8 reload_visual_ticks[] = { 0, SHOTGUN_RELOAD_ENTER_TICKS, SHOTGUN_RELOAD_LOOP_TICKS,
    SHOTGUN_RELOAD_EXIT_EMPTY_TICKS, SHOTGUN_RELOAD_EXIT_FULL_TICKS };
static void reload_visual_cancel(const Actor *a) {
    ActorVis *v = &avis[a - act];
    v->reload_phase = v->reload_age = v->reload_empty = 0;
}
static void reload_visual_enter(const Actor *a) {
    ActorVis *v = &avis[a - act];
    v->reload_phase = RLV_ENTER; v->reload_age = 0; v->reload_empty = a->mag[a->cur] == 0;
    v->fire = v->flash = v->melee = 0;
}
static void reload_visual_loop(const Actor *a) {
    ActorVis *v = &avis[a - act]; v->reload_phase = RLV_LOOP; v->reload_age = 0;
}
static void reload_visual_finish(Actor *a) {
    int empty = avis[a - act].reload_empty;
    cancel_reload(a);
    avis[a - act].reload_phase = empty ? RLV_EXIT_EMPTY : RLV_EXIT_FULL;
}
static int weapon_reload_ticks(int weapon) {
#if defined(VM_MAG_RELOAD_SAMPLES)
    // Source weapon_magazine_start_reload always times ordinary magazines
    // from the reload-while-empty animation (slot7). The full clip changes
    // presentation, not the inventory transfer clock. Shotgun keeps its
    // separately sourced enter/insert/exit state machine.
    return weapon==W_SHOTGUN ? wdefs[weapon].reload : vm_reload_timing[weapon*(VM_MAG_RELOAD_SAMPLES+1)*2];
#else
    return wdefs[weapon].reload; // explicit old-bake comparison path only
#endif
}
#if defined(VM_MAG_RELOAD_SAMPLES)
// Source clip samples follow the existing inventory reload clock. This only
// chooses a displayed frame; magazine/reserve transfers and interrupts stay
// in begin_reload/tick_reload, independent of rendering frame rate.
static int mag_reload_frame(int weapon,int empty,int remaining) {
    const u8 *row=&vm_reload_timing[weapon*(VM_MAG_RELOAD_SAMPLES+1)*2+
                                  (empty ? 0 : VM_MAG_RELOAD_SAMPLES+1)];
    int duration=weapon_reload_ticks(weapon);
    if (!row[0] || !duration) return 0;
    int elapsed=duration-remaining;
    if (elapsed<0) elapsed=0;
    if (elapsed>=duration) elapsed=duration-1;
    // Active reload values are duration..1. Include both source endpoints
    // across those ticks, even when a source clip is longer than the inventory
    // timer; otherwise the last baked pose could never be displayed.
    int source_age=duration>1 ? elapsed*(row[0]-1)/(duration-1) : row[0]-1,sample=0;
    while (sample<VM_MAG_RELOAD_SAMPLES-1 && source_age>=row[sample+2]) sample++;
    return VM_RELOAD_FIRST+(empty ? 0 : VM_MAG_RELOAD_SAMPLES)+sample;
}
#endif
// Ticks the viewmodel fire frame / muzzle flash shows per shot: shorter than
// the weapon's refire time, so semi-automatics return to idle between shots.
static const u8 fire_vis_ticks[NUM_W] = { 2, 1, 4, 5, 2, 2, 4, 3, 5, 1 };
static void shot_visual(const Actor *a, int ticks) {
    ActorVis *v = &avis[a - act];
    reload_visual_cancel(a);
    v->flash = ticks; v->fire = ticks < 3 ? 3 : ticks; v->seq++; v->melee = 0;
    int w = a->weapon[a->cur];
    v->body_fire = w < NUM_W ? player_anim[(w * 8 + PLAYER_FIRE) * 3 + 2] : 0;
    v->body_melee = 0;
}
static void melee_visual(const Actor *a) {
    ActorVis *v = &avis[a - act];
    reload_visual_cancel(a);
    int w = a->weapon[a->cur];
    v->melee = w < NUM_W ? vm_melee_timing[w * (VM_MELEE_FRAMES + 1)] : 0;
    v->body_melee = w < NUM_W ? player_anim[(w * 8 + PLAYER_MELEE) * 3 + 2] : 0;
    v->body_fire = 0;
    v->fire = v->flash = 0;
}

// Hitscan tracers: muzzle -> hit point. Bullets and pellets show their last
// tick of travel (TR_SPEED) as a motion-blurred streak. The sniper's smoke
// ribbon (its own pool of 3) spans the whole path and lingers RIBBON_LIFE
// ticks: warm white, then grey smoke, thinning, widening and drifting up.
// Each is kept until it has been drawn at least once.
#define MAX_TRACERS 16
#define MAX_RIBBONS 3
#define RIBBON_LIFE 40              // 1.33 s
#define TR_SPEED    (7 * 256)       // Q8 per tick
enum { TR_BULLET, TR_SNIPER };
typedef struct { s32 x0, y0, z0, x1, y1, z1; u16 len; u8 style, kind, age, life, drawn; } Tracer;
EWRAM_BSS static Tracer trc[MAX_TRACERS];
EWRAM_BSS static Tracer rib[MAX_RIBBONS];
static void spawn_tracer(const Actor *a, s32 x1, s32 y1, s32 z1, int style, int kind) {
    Tracer *pool = kind == TR_SNIPER ? rib : trc;
    int np = kind == TR_SNIPER ? MAX_RIBBONS : MAX_TRACERS;
    Tracer *t = &pool[0];
    for (int i = 0; i < np; i++) {
        if (!pool[i].life) { t = &pool[i]; break; }
        if (pool[i].age > t->age) t = &pool[i];          // all busy: replace the oldest
    }
    // Muzzle: this console's player fires from below-right of the eye (the
    // viewmodel's barrel); everyone else from the soldier sprite's gun.
    s32 fs = fsin(a->yaw), fc = fcos(a->yaw), f, r, y;
    if (LOCAL(a)) { f = 115; r = 41; y = (a->crouch ? 100 : EYE8) - 36; }
    else { f = 95; r = 30; y = 118; }
    t->x0 = x8(a) + ((fs * f + fc * r) >> 14); t->z0 = z8(a) + ((fc * f - fs * r) >> 14); t->y0 = y8(a) + y;
    t->x1 = x1; t->y1 = y1; t->z1 = z1;
    s32 dx = x1 - t->x0, dy = y1 - t->y0, dz = z1 - t->z0;
    u32 len = isqrt((u32)(dx * dx + dy * dy + dz * dz));
    t->len = len > 65535 ? 65535 : len ? len : 1;
    t->style = style; t->kind = kind; t->age = 0; t->drawn = 0;
    t->life = kind == TR_SNIPER ? RIBBON_LIFE : t->len <= TR_SPEED ? 2 : (t->len + TR_SPEED - 1) / TR_SPEED;
}

// ---------------------------------------------------------------- effects
static Fx *spawn_fx(s32 x, s32 y, s32 z, int type) {
    // Source world vertices/spawns are signed Q8. Reject off-map presentation
    // points outside that range instead of wrapping a moving particle on screen.
    if (x<-32768 || x>32767 || y<-32768 || y>32767 || z<-32768 || z>32767) return 0;
    for (int i = 0; i < MAX_FX; i++) if (!fx[i].active) {
        fx[i] = (Fx){ x, y, z, 0, 0, 0, type, 0, 0, 1 };
        return &fx[i];
    }
    if (type==FX_MORTAR_BLAST || type==FX_MORTAR_RING) {
        // Overlapping mortar flights can exhaust the bounded particle pool.
        // Keep both source impact components by retiring the oldest expendable
        // mortar puff; its live head and ribbon have independent render paths.
        int oldest=-1;
        for (int i=0;i<MAX_FX;i++) if (fx[i].type>=FX_MORTAR_CHARGE && fx[i].type<=FX_MORTAR_TRAIL &&
            (oldest<0 || fx[i].timer>fx[oldest].timer)) oldest=i;
        if (oldest>=0) {
            fx[oldest]=(Fx){x,y,z,0,0,0,type,0,0,1};
            return &fx[oldest];
        }
    }
    return 0;
}

// ---------------------------------------------------------------- impact decals and debris
// Render-only, like the tracers: impacts spawn them from the sim but nothing
// reads them back, they are not hashed and use no rng(). Decals sit on the hit
// surface (decals.json kinds, lifetimes, 3 fade steps, plasma hot -> cool);
// debris are impacts.json sequences chosen by hit class and surface. Battle
// Creek has no collision materials: steep faces count as stone, the rest as
// dirt, and anything in the creek below the water line as water (splash only).
#define MAX_DECALS 24               // bullet holes, burns, chars
#define MAX_SCORCH 6                // explosion scorches: a pool of their own, or AR fire would evict them at once
typedef struct { s16 x, y, z; s8 nx, ny, nz; u8 kind; u16 age; } Decal;   // Q8 surface point, normal Q7, kind 255 = free
EWRAM_BSS static Decal decals[MAX_DECALS + MAX_SCORCH];
EWRAM_BSS static u8 decal_next[2];
EWRAM_BSS static s16 water_box[5];  // creek water: top y, x0, x1, z0, z1 (Q8; from the water material at match start)
volatile u16 dbg_no_decals;         // harness A/B (decaltest): skip drawing decals
enum { HC_BULLET, HC_PLASMA, HC_PP, HC_OVERCHARGE, HC_NEEDLE, HC_FLAME };

static void water_scan(void) {
    s16 *w = water_box;
    w[0] = -32768; w[1] = w[3] = 32767; w[2] = w[4] = -32768;
    if (!WORLD_WATER_FRAMES) return;
    for (int t = 0; t < WORLD_TRIS; t++) {
        const s16 *tr = &world_tris[t * 10];
        if ((tr[3] & 0xFF) != WORLD_WATER_MAT) continue;
        for (int k = 0; k < 3; k++) {
            const s16 *v = &world_verts[tr[k] * 3];
            if (v[1] > w[0]) w[0] = v[1];
            if (v[0] < w[1]) w[1] = v[0];
            if (v[0] > w[2]) w[2] = v[0];
            if (v[2] < w[3]) w[3] = v[2];
            if (v[2] > w[4]) w[4] = v[2];
        }
    }
}
static int in_water(s32 x, s32 y, s32 z) {
    const s16 *w = water_box;
    return y <= w[0] + 8 && x >= w[1] && x <= w[2] && z >= w[3] && z <= w[4];
}

static void spawn_decal(s32 x, s32 y, s32 z, const V3 *n, int kind) {
    if ((unsigned)kind >= DC_KINDS) return;
    // Projectile and hitscan impacts are nudged1/16unit toward the camera for
    // their particles. Reattach the mark to the real surface before storing it;
    // a particle offset must not become a floating decal plane.
    V3 from={x+(n->x>>6),y+(n->y>>6),z+(n->z>>6)};
    V3 to={x-(n->x>>6),y-(n->y>>6),z-(n->z>>6)}, hit, normal;
    if (!col_ray(&from,&to,&hit,&normal)) return;
    x=hit.x;y=hit.y;z=hit.z;n=&normal;
    int scorch = kind == DC_EXPLOSION || kind == DC_FUELROD || kind == DC_PNADE;
    int i = scorch ? MAX_DECALS + decal_next[1] : decal_next[0];
    if (scorch) decal_next[1] = (decal_next[1] + 1) % MAX_SCORCH;
    else decal_next[0] = (decal_next[0] + 1) % MAX_DECALS;
    // +1.0 Q12 becomes128 atQ7: clamp before the signed byte conversion,
    // otherwise an axis-aligned floor normal wraps to-128 and faces backwards.
    s32 nx=n->x>>5,ny=n->y>>5,nz=n->z>>5;
    nx=nx>127?127:nx<-127?-127:nx;ny=ny>127?127:ny<-127?-127:ny;nz=nz>127?127:nz<-127?-127:nz;
    decals[i] = (Decal){ x, y, z, nx, ny, nz, kind, 0 };
}

static void tick_decals(void) {
    for (int i=0;i<MAX_DECALS+MAX_SCORCH;i++) {
        Decal *d=&decals[i];
        if (d->kind>=DC_KINDS) continue;
        u16 end=decal_time[d->kind*3];
        if (d->age>=end || ++d->age>=end) d->kind=255;
    }
}

static inline void spawn_imp(s32 x, s32 y, s32 z, int seq) { spawn_fx(x, y, z, FX_IMP + seq); }

// A shot meets the world at (x, y, z) with surface normal n (Q12): debris and a decal.
static void impact(s32 x, s32 y, s32 z, const V3 *n, int hc) {
    if (in_water(x, y, z)) {                        // creek: splash on the water line, no decal
        s32 wy = water_box[0];
        spawn_imp(x, wy, z, hc == HC_BULLET ? IM_WATER_SPLASH : IM_WATER_RIPPLE);
        if (hc == HC_BULLET) spawn_imp(x, wy, z, IM_WATER_RIPPLE);
        return;
    }
    int steep = n->y < 2048;                        // walls, cliffs, trunks: stone; floors: dirt
    static const u8 seq_dirt[6] = { IM_DIRT_PUFF, IM_PLASMA_SPLASH, IM_PP_IMPACT, IM_OVERCHARGE_IMPACT, IM_DIRT_PUFF, 255 };
    static const u8 seq_stone[6] = { IM_BULLET_SPARKS, IM_PLASMA_SPLASH, IM_PP_IMPACT, IM_OVERCHARGE_IMPACT, IM_BULLET_DUST, 255 };
    static const u8 dk[6] = { 0, DC_PLASMA, DC_PLASMA_GREEN, DC_OVERCHARGE, DC_NEEDLE, DC_FLAME };
    int sq = steep ? seq_stone[hc] : seq_dirt[hc];
    if (sq != 255) spawn_imp(x, y, z, sq);
    spawn_decal(x, y, z, n, hc == HC_BULLET ? (steep ? DC_BULLET_STONE : DC_BULLET_DIRT) : dk[hc]);
}

// Explosion on or near the ground: a scorch on the floor below (within 1 unit), dust and clods.
static void blast_marks(s32 x, s32 y, s32 z, int kind, int column) {
    s32 fy; s16 ny;
    if (in_water(x, y, z)) { spawn_imp(x, water_box[0], z, IM_WATER_SPLASH); return; }
    if (!col_floor(x, y + 32, z, &fy, &ny) || fy < y - 384) return;   // airbursts above 1.5 units leave no mark
    V3 up = { 0, 4096, 0 }, from={x,fy+8,z}, to={x,fy-8,z}, hit;
    // Explosion marks follow the actual sloped floor, not an assumed up plane.
    if (col_ray(&from,&to,&hit,&up)) spawn_decal(hit.x,hit.y,hit.z,&up,kind);
    else spawn_decal(x,fy,z,&up,kind);
    if (column) { spawn_fx(x, fy, z, FX_COLUMN); spawn_fx(x, fy, z, FX_CLODS); }
    else spawn_imp(x, fy, z, IM_GRENADE_DUST);
}

// ---------------------------------------------------------------- spawning
static u8 loadout[2] = { W_AR, W_PISTOL };    // latched per match (Quick Battle STARTING WEAPONS; link: default)
static void give_loadout(Actor *a) {
    for (int s = 0; s < 2; s++) {
        int w = loadout[s];
        a->weapon[s] = w < NUM_W ? w : W_NONE;
        a->mag[s] = w < NUM_W ? wdefs[w].mag : 0;
        a->reserve[s] = w < NUM_W && !wdefs[w].energy ? wdefs[w].start_reserve : 0;
        a->heat[s] = 0;
    }
    a->cur = 0; a->frags = MP_FRAGS; a->plasmas = 0;
}

static void spawn_actor(Actor *a) {
    weapon_action_cancel(a);
    cancel_reload(a);
    int best = 0; s32 bestd = -1;
    for (int k = 0; k < 12; k++) {
        int s = rng_range(WORLD_SPAWNS);
        const s16 *sp = &world_spawns[s * 4];
        s32 mind = 0x7FFFFFFF;
        for (int j = 0; j < nact; j++) {
            Actor *o = &act[j];
            if (o == a || !o->alive) continue;
            s32 d = dist8(sp[0] - x8(o), sp[1] - y8(o), sp[2] - z8(o));
            if (d < mind) mind = d;
        }
        if (mind > bestd) { bestd = mind; best = s; }
    }
    const s16 *sp = &world_spawns[best * 4];
    a->x = sp[0] << 4; a->y = sp[1] << 4; a->z = sp[2] << 4;
    a->vx = a->vy = a->vz = 0;
    a->yaw = sp[3]; a->pitch = 0;
    a->shield = SHIELD_MAX; a->health = HEALTH_MAX; a->overshield = 0;
    a->alive = 1; a->on_ground = 0; a->camo = 0; a->camo_reveal = 0; a->os_charge = 0;
    a->charge = 0; a->burn = 0; a->overheat = 0; a->flaming = 0;
    a->crouch = 0; a->zoom = 0; a->flashlight = 0;
    a->cooldown = 10; a->reload = 0; a->shield_delay = 0; a->fire_anim = 0;
    avis[a - act].flash = avis[a - act].fire = avis[a - act].melee = 0;
    avis[a - act].body_fire = avis[a - act].body_melee = 0;
    a->needles_stuck = 0;   // embedded needles die with the old body (update_projectiles)
    a->target = -1; a->path_len = 0; a->goal_t = 0; a->react = 0;
    *AX(a) = (ActorX){ 0, 255, 0, 0, 0, 0, 0, 255, 0 };
    give_loadout(a);
}

// ---------------------------------------------------------------- damage
static void drop_weapon(Actor *a) {
    int w = a->weapon[a->cur];
    if (w == W_NONE) return;
    int slot = -1;
    for (int i = WORLD_PICKUPS; i < npick; i++) if (!pick[i].present) { slot = i; break; }   // reuse a spent drop
    if (slot < 0) { if (npick >= MAX_PICKUPS) return; slot = npick++; }
    Pickup *p = &pick[slot];
    *p = (Pickup){ x8(a), y8(a), z8(a), w, 1, 1, 900, 0, a->mag[a->cur], a->reserve[a->cur] };
}

static void check_score(void);

// Where the current damage comes from (wall audit) and which kill-feed icon it
// earns: dmg_icon -1 = the attacker's weapon; set by the source before damage().
enum { DK_NONE, DK_HITSCAN, DK_PELLET, DK_MELEE, DK_SPLASH, DK_PROJ, DK_FLAME };
static V3 dmg_from, dmg_at; static u8 dmg_kind, dmg_at_ok; static s8 dmg_icon, dmg_head;   // dmg_at: a hitscan's exact hit point (wall audit)
static inline void dmg_src(s32 x, s32 y, s32 z, int kind) { dmg_from.x = x; dmg_from.y = y; dmg_from.z = z; dmg_kind = kind; dmg_icon = -1; dmg_at_ok = 0; }

// MCC-style kill feed (presentation only: written by the sim, never read by it).
typedef struct { u8 killer, victim, icon, head; u32 tick; } FeedLine;
EWRAM_BSS static FeedLine feed[4]; static u8 nfeed;
static const char *medal_txt; static u32 medal_tick;
static void feed_push(int killer, int victim, int icon, int head) {
    if (nfeed == 4) { for (int i = 0; i < 3; i++) feed[i] = feed[i + 1]; nfeed = 3; }
    feed[nfeed++] = (FeedLine){ killer, victim, icon, head, tick };
}

EWRAM_BSS static s8 death_icon;                   // kill-feed icon for an attacker-less death other than a fall (telefrag)
static void kill_actor(Actor *v, int attacker) {
    weapon_action_cancel(v);
    cancel_reload(v);
    if (!v->alive) return;
    veh_unseat(v);
    v->alive = 0; v->respawn = RESPAWN_TICKS; v->deaths++; v->spree = 0;
    drop_weapon(v);
    int vi = v - act;
    int death_ev = attacker < 0 ? EV_DEATH_FALLING : dmg_kind == DK_SPLASH ? EV_DEATH_VIOLENT : EV_DEATH;
    sfx_event(death_ev, player_dist8(x8(v), y8(v), z8(v)), 3);
    if (attacker == vi || attacker < 0) {
        if (setup.suicide_penalty) v->kills--;      // CE Slayer: a suicide or fall costs a kill (setting; agreed in link SETTINGS)
        feed_push(255, vi, attacker < 0 ? (death_icon ? death_icon - 1 : ICON_KILL_FALL) : dmg_icon == ICON_KILL_FRAG || dmg_icon == ICON_KILL_PLASMA_STICK ? dmg_icon : ICON_KILL_SUICIDE, 0);
    } else {
        Actor *ka = &act[attacker];
        int icon = dmg_kind == DK_MELEE ? ICON_KILL_MELEE : dmg_icon >= 0 ? dmg_icon : ka->weapon[ka->cur] < NUM_W ? ka->weapon[ka->cur] : ICON_KILL_EXPLOSION;
        feed_push(attacker, vi, icon, dmg_head);
        act[attacker].kills++;
        Actor *k = &act[attacker];
        k->multi = (tick - k->last_kill <= 120) ? k->multi + 1 : 1;     // 4 s chain, as in CE
        k->last_kill = tick; k->spree++;
        if (attacker == local_player) {
            int ev = k->multi == 2 ? EV_ANN_DOUBLE_KILL : k->multi == 3 ? EV_ANN_TRIPLE_KILL : k->multi >= 4 ? EV_ANN_KILLTACULAR :
                     k->spree == 5 ? EV_ANN_KILLING_SPREE : k->spree == 10 ? EV_ANN_RUNNING_RIOT : -1;
            if (ev >= 0) sfx_event(ev, 0, 4);
            const char *m = k->multi == 2 ? "DOUBLE KILL" : k->multi == 3 ? "TRIPLE KILL" : k->multi >= 4 ? "KILLTACULAR" :
                            k->spree == 5 ? "KILLING SPREE" : k->spree == 10 ? "RUNNING RIOT" : 0;
            if (m) { medal_txt = m; medal_tick = tick; }
        }
    }
    check_score();
}

// ---- wall-hit audit (harness: walltest). Every damage source sets where the
// hit comes from (an eye, a blast point, a projectile) before damage(). With
// dbg_walltest set, damage() recasts line of sight from there to the victim
// at three heights (above the step, chest, head); if all three are blocked
// the hit went through a wall and is logged. Debug only: no sim effect.
volatile u16 dbg_walltest;        // harness: 1 = audit every damaging hit
volatile u16 dbg_wallhits;        // hits whose source could not see the victim at all
typedef struct { u8 kind, attacker, victim, weapon; s16 fx, fy, fz, vx, vy, vz, amount; u16 tick; } WallHit;
EWRAM_BSS WallHit dbg_wallhit_log[16];
static void wall_audit(const Actor *v, int attacker, int amount) {
    if (!dbg_walltest || dmg_kind == DK_NONE || attacker < 0) return;
    static const s16 hts[3] = { 90, 130, 165 };    // Q8 above the feet: above STEP, chest, head
    s32 dx = x8(v) - dmg_from.x, dz = z8(v) - dmg_from.z;
    s32 len = (s32)isqrt((u32)(dx * dx + dz * dz));
    s32 sx = len ? -dz * RADIUS8 / len : 0, sz = len ? dx * RADIUS8 / len : 0;   // body edge, across the line of fire
    if (dmg_at_ok && col_los(&dmg_from, &dmg_at)) return;   // a hitscan's own line was clear (e.g. a shin hit under a ledge)
    for (int k = 0; k < 3; k++)
        for (int e = -1; e <= 1; e++) {
            V3 q = { x8(v) + sx * e, y8(v) + hts[k], z8(v) + sz * e };
            if (col_los(&dmg_from, &q)) return;
        }
    WallHit *w = &dbg_wallhit_log[dbg_wallhits & 15];
    const Actor *a = &act[attacker];
    *w = (WallHit){ dmg_kind, attacker, v - act, a->weapon[a->cur], dmg_from.x, dmg_from.y, dmg_from.z, x8(v), y8(v), z8(v), amount, tick };
    dbg_wallhits++;
}

// Active camo (CE weapon tags, tools/cook_tuning.py): each shot reveals the
// shooter by the weapon's "ding", a hit by the attacker weapon's "active camo
// damage", a melee or a throw fully; it regrows at the held weapon's rate per
// tick (about 1-2 s from fully revealed). Sim state: bots read it.
static inline void camo_break(Actor *a, int q8) { if (a->camo) { int r = a->camo_reveal + q8; a->camo_reveal = r > 256 ? 256 : r; } }
// Visibility 0 (fully refracted) .. 256 (fully visible); the last CAMO_FADE ticks fade the camo out.
static int camo_vis(const Actor *a) {
    if (!a->camo) return 256;
    int e = a->camo < CAMO_FADE ? (CAMO_FADE - a->camo) * 256 / CAMO_FADE : 0;
    return a->camo_reveal > e ? a->camo_reveal : e;
}

static void damage(Actor *v, int attacker, int amount, int smul, int hmul, int head) {
    if (!v->alive || amount <= 0) return;
    {   // riders drawn inside a hull (Scorpion, Banshee): a direct hit lands on the hull
        // (veh_hit hands their share back); area damage reaches them (children)
        int vi = actor_veh[v - act];
        if (vi >= 0 && (veh_info[veh[vi].type].hidden >> actor_seat[v - act] & 1) && dmg_kind != DK_SPLASH && !veh_passing) { veh_hit(&veh[vi], attacker, amount, smul, hmul); return; }
    }
    wall_audit(v, attacker, amount);
    if (LOCAL(v)) rumble_pulse(2 + amount / 25);
    dmg_head = head != 0;
    v->shield_delay = 150;
    v->last_attacker = attacker;
    v->zoom = 0;
    if (v->camo) {
        int aw = attacker >= 0 ? act[attacker].weapon[act[attacker].cur] : W_NONE;
        camo_break(v, (dmg_kind == DK_HITSCAN || dmg_kind == DK_PELLET || dmg_kind == DK_PROJ || dmg_kind == DK_FLAME) && aw < NUM_W ? tune_camo_hit[aw] : 256);
    }
    if (v->shield > 0 || v->overshield > 0) { ActorVis *hv = &avis[v - act]; hv->hit = 8; hv->hit_os = v->overshield > 0; hv->shell = 30; }
    if (head == 2) { kill_actor(v, attacker); return; }         // sniper headshot
    if (v->overshield > 0) {
        int sd = amount * smul / 4;
        if (sd <= v->overshield) { v->overshield -= sd; return; }
        amount = (sd - v->overshield) * 4 / smul; v->overshield = 0;
    }
    if (v->shield > 0) {
        int sd = amount * smul / 4;
        if (sd < v->shield) { v->shield -= sd; if (LOCAL(v)) sfx_event(EV_SHIELD_HIT, 0, 2); return; }
        amount = (sd - v->shield) * 4 / smul; v->shield = 0;
        if (LOCAL(v)) sfx(SFX_SHIELD, 0);
    }
    int hd = amount * hmul / 4;
    if (head == 1) hd *= 3;
    v->health -= hd;
    if (v->health <= 0) kill_actor(v, attacker);
}

// Overcharged plasma pistol bolt: drains shields (and overshield) entirely;
// an unshielded target takes a solid hit to health instead.
static void strip_shields(Actor *v, int attacker) {
    if (!v->alive) return;
    if (v->shield > 0 || v->overshield > 0) {
        v->shield = 0; v->overshield = 0; v->os_charge = 0; v->shield_delay = 150; v->last_attacker = attacker; v->zoom = 0;
        camo_break(v, 256);
        if (LOCAL(v)) sfx(SFX_SHIELD, 0);
    } else damage(v, attacker, 50, 4, 4, 0);
}

static void splash_ex(s32 x, s32 y, s32 z, int owner, int hi, int lo, s32 core8, s32 radius8);
static void splash(s32 x, s32 y, s32 z, int owner, int dmg, s32 radius8) { splash_ex(x, y, z, owner, dmg, 0, 0, radius8); }
// Area damage: hi within core8, falling linearly to lo at radius8 (CE damage
// upper bound at the AOE core radius to the lower bound at radius[1]).
static void splash_ex(s32 x, s32 y, s32 z, int owner, int hi, int lo, s32 core8, s32 radius8) {
    spawn_fx(x, y, z, next_splash_fx);
    s32 pd = player_dist8(x, y, z);
    sfx_event(next_splash_ev, pd, 3);
    if (pd < 5 * 256 && act[local_player].alive) rumble_pulse(8 - (pd >> 7) / 2);   // nearby blast: up to 8 ticks
    next_splash_ev = EV_EXPLODE_ROCKET; next_splash_fx = FX_EXPLODE;
    s8 icon = next_splash_icon; next_splash_icon = -1;
    for (int i = 0; i < nact; i++) {
        Actor *a = &act[i];
        if (!a->alive) continue;                         // riders too: collision 'passes area damage to children'
        s32 d = dist8(x8(a) - x, y8(a) + 90 - y, z8(a) - z);
        if (d >= radius8) continue;
        V3 p = { x, y, z }, q = { x8(a), y8(a) + 90, z8(a) };
        if (!col_los(&p, &q)) continue;
        dmg_src(x, y, z, DK_SPLASH); dmg_icon = icon;
        damage(a, owner, d <= core8 ? hi : hi - (hi - lo) * (d - core8) / (radius8 - core8), 4, 4, 0);
        // knockback
        s32 dx = x8(a) - x, dz = z8(a) - z;
        a->vx += dx * 3; a->vz += dz * 3; a->vy += 120;
        s32 sp = (a->vx < 0 ? -a->vx : a->vx) + (a->vz < 0 ? -a->vz : a->vz);   // L1 speed cap: 0.25 units/tick
        if (sp > 1024) { a->vx = a->vx * 1024 / sp; a->vz = a->vz * 1024 / sp; }
    }
}

// ---------------------------------------------------------------- weapons
// Eye-to-chest line of sight per (viewer, target), reused for LOS_TICKS ticks.
// Perception and autoaim both ask every few ticks; the hitscan ray itself is
// always cast fresh, so a stale entry can only bend autoaim, never pass walls.
#define LOS_TICKS 5             // perception (every 4 ticks) reuses aim checks and every other own check
static u32 los_tick[MAX_ACTORS][MAX_ACTORS];
static u8 los_ok[MAX_ACTORS][MAX_ACTORS];

// store = 0: read-only probe for local HUD code. In lockstep a cache entry
// filled at a frame-dependent moment would change later sim results.
static int actor_los(const Actor *a, const Actor *t, int store) {
    int i = a - act, j = t - act;
    if (los_tick[i][j] && tick - los_tick[i][j] < LOS_TICKS) return los_ok[i][j];
    V3 p = { x8(a), y8(a) + EYE8, z8(a) }, q = { x8(t), y8(t) + 130, z8(t) };
    int ok = col_los(&p, &q);
    if (!store) return ok;
    los_ok[i][j] = ok;
    los_tick[i][j] = tick ? tick : 1;
    return ok;
}

static int find_aim_target(Actor *a, u16 cone, s32 range8, s32 *out_slope, int store) {
    int best = -1; s32 bestang = cone;
    s32 ex = x8(a), ey = y8(a) + EYE8, ez = z8(a);
    for (int i = 0; i < nact; i++) {
        Actor *t = &act[i];
        if (t == a || !t->alive) continue;
        s32 dx = x8(t) - ex, dz = z8(t) - ez, dy = y8(t) + 100 - ey;
        s32 d = (s32)isqrt((u32)(dx * dx + dz * dz));
        if (d > range8 || d < 8) continue;
        s16 ang = (s16)(fatan2(dx, dz) - a->yaw);
        s32 aa = ang < 0 ? -ang : ang;
        // wider cone up close so strafing targets stay catchable
        s32 c = cone + (d < 768 ? (768 - d) * 2 : 0);
        if (aa >= c || aa >= bestang + (d < 768 ? 768 : 0)) continue;
        if (!actor_los(a, t, store)) continue;
        best = i; bestang = aa;
        *out_slope = (dy << 12) / (d ? d : 1);
    }
    return best;
}

// Humans: the cone and its close-range widening scale with the assist level.
// With auto vertical aim, a target in the yaw cone gives the shot its slope,
// and so does one whose body is on the aim line (even with assist off).
// Without it the player aims vertically: the cone is 3D around the pitch.
// in_cone: inside the (scaled) cone, so magnetism and homing apply.
static int find_aim_target_h(Actor *a, u16 cone, s32 range8, s32 *out_slope, int *in_cone, int store) {
    const AssistLv *L = &assist_lv[a->assist];
    int best = -1; s32 bestang = 0x7FFFFFFF;
    s32 ex = x8(a), ey = y8(a) + EYE8, ez = z8(a);
    s32 ps = pitch_slope(a);
    for (int i = 0; i < nact; i++) {
        Actor *t = &act[i];
        if (t == a || !t->alive) continue;
        s32 dx = x8(t) - ex, dz = z8(t) - ez, dy = y8(t) + 100 - ey;
        s32 d = (s32)isqrt((u32)(dx * dx + dz * dz));
        if (d > range8 || d < 8) continue;
        s16 ang = (s16)(fatan2(dx, dz) - a->yaw);
        s32 aa = ang < 0 ? -ang : ang;
        s32 c = ((cone + (d < 768 ? (768 - d) * 2 : 0)) * L->cone) >> 8;
        s32 body = RADIUS8 * 10430 / d;              // half the body width as a binary angle
        int in = aa < c;
        if (!in && !(a->auto_pitch && aa < body)) continue;
        if (aa >= bestang) continue;
        s32 sl = (dy << 12) / d;
        if (!a->auto_pitch) {
            if (!in) continue;
            s32 dv = sl - ps; if (dv < 0) dv = -dv;
            if (dv > ((c * 100) >> 8) + (90 << 12) / d) continue;   // cone (as a slope) + half the body height
        }
        if (!actor_los(a, t, store)) continue;
        best = i; bestang = aa; *out_slope = sl; *in_cone = in;
    }
    return best;
}

// Shot direction after aim assist: yaw (pulled by num/den of the angle to the
// target: the weapon's magnetism) and slope (Q12). Bots keep the original
// model exactly; humans scale it by their assist level, and their slope is the
// look pitch unless auto vertical aim (or magnetism, with it off) bends it.
static int aim_shot(Actor *a, u16 cone, s32 range8, int num, int den, u16 *yaw, s32 *slope) {
    *yaw = a->yaw; *slope = 0;
    if (!human_aim(a)) {
        int t = find_aim_target(a, cone, range8, slope, 1);
        if (t >= 0 && num) {
            s32 dx = x8(&act[t]) - x8(a), dz = z8(&act[t]) - z8(a);
            s16 ang = (s16)(fatan2(dx, dz) - *yaw);
            *yaw += ang * num / den;
        }
        return t;
    }
    const AssistLv *L = &assist_lv[a->assist];
    s32 ps = pitch_slope(a), ts = 0; int in = 0;
    *slope = ps;
    int t = find_aim_target_h(a, cone, range8, &ts, &in, 1);
    if (t < 0) return -1;
    s32 pull = in ? num * L->mag / den : 0;          // Q8
    if (pull) {
        s32 dx = x8(&act[t]) - x8(a), dz = z8(&act[t]) - z8(a);
        s16 ang = (s16)(fatan2(dx, dz) - *yaw);
        *yaw += (ang * pull) / 256;
    }
    *slope = a->auto_pitch ? ts : ps + ((ts - ps) * pull) / 256;
    return t;
}

// Rumble pulse per shot (ticks): heavy weapons kick longer.
static const u8 fire_rumble[NUM_W] = { 2, 1, 4, 6, 1, 1, 5, 1, 5, 1 };

// Firing error (tag error angle, half-cone): min..max by the actor's bloom.
static s16 fire_error(const Actor *a, int w) {
    const u16 *e = tune_err[w];
    s32 sp = e[0] + (((e[1] - e[0]) * a->bloom) >> 8);
    return sp ? (s16)(rng_range(sp * 2 + 1) - sp) : 0;
}

static void fire_hitscan(Actor *a, const WeaponDef *w) {
    s32 slope;
    u16 yaw;
    aim_shot(a, w->autoaim, w->range8, 3, 4, &yaw, &slope);   // bullet magnetism: 3/4 of the way to the target
    yaw += fire_error(a, w - wdefs);
    s32 ex = x8(a), ey = y8(a) + EYE8, ez = z8(a);
    s32 dx = (fsin(yaw) * w->range8) >> 14, dz = (fcos(yaw) * w->range8) >> 14;
    s32 dy = (s32)(((long long)slope * w->range8) >> 12);
    V3 eye = { ex, ey, ez }, end = { ex + dx, ey + dy, ez + dz }, hit;
    V3 wn = { 0, 4096, 0 };
    int wall = col_ray(&eye, &end, &hit, &wn);
    if (wall) { dx = hit.x - ex; dy = hit.y - ey; dz = hit.z - ez; end = hit; }
    // actors as vertical cylinders
    s32 dd = dx * dx + dz * dz;
    int victim = -1; s32 best_s = 1 << 12; s32 hy = 0;
    for (int i = 0; i < nact; i++) {
        Actor *v = &act[i];
        if (v == a || !v->alive || dd == 0) continue;
        s32 rx = x8(v) - ex, rz = z8(v) - ez;
        s32 s = (s32)(((long long)(rx * dx + rz * dz) << 12) / dd);
        if (s <= 0 || s > 4096) continue;
        s32 px = ex + ((dx * s) >> 12) - x8(v), pz = ez + ((dz * s) >> 12) - z8(v);
        if (px * px + pz * pz > (RADIUS8 + 12) * (RADIUS8 + 12)) continue;
        s32 py = ey + ((dy * s) >> 12) - y8(v);
        if (py < -10 || py > HEIGHT8 + 6) continue;
        if (s < best_s) { best_s = s; victim = i; hy = py; }
    }
    int vbest = best_s, vhit = veh_ray(a, ex, ey, ez, dx, dy, dz, &best_s);
    if (vhit >= 0 && victim >= 0 && actor_veh[victim] == vhit) { vhit = -1; best_s = vbest; }   // a rider in the open is hit first
    if (vhit >= 0) victim = -1;
    {   // tracer to the hit (render-only)
        s32 hx = end.x, hy2 = end.y, hz = end.z;
        if (victim >= 0 || vhit >= 0) { hx = ex + ((dx * best_s) >> 12); hy2 = ey + ((dy * best_s) >> 12); hz = ez + ((dz * best_s) >> 12); }
        int st = w == &wdefs[W_SNIPER] ? ST_SNIPER : w == &wdefs[W_PISTOL] ? ST_PISTOL : ST_AR;
        spawn_tracer(a, hx, hy2, hz, st, st == ST_SNIPER ? TR_SNIPER : TR_BULLET);
    }
    if (vhit >= 0) {
        veh_hit(&veh[vhit], a - act, w->damage, w->shield_mul4, w->health_mul4);
        spawn_fx(ex + ((dx * best_s) >> 12), ey + ((dy * best_s) >> 12), ez + ((dz * best_s) >> 12), FX_SPARK);
        if (LOCAL(a)) sfx(SFX_HIT, 0);
    } else if (victim >= 0) {
        Actor *v = &act[victim];
        int head = 0;
        if (hy > HEIGHT8 * 4 / 5 && w->head) head = (w->head == 2) ? 2 : (v->shield <= 0 ? 1 : 0);
        dmg_src(ex, ey, ez, DK_HITSCAN);
        dmg_at.x = ex + ((dx * best_s) >> 12); dmg_at.y = ey + ((dy * best_s) >> 12); dmg_at.z = ez + ((dz * best_s) >> 12); dmg_at_ok = 1;
        damage(v, a - act, w->damage, w->shield_mul4, w->health_mul4, head);
        spawn_fx(ex + ((dx * best_s) >> 12), ey + ((dy * best_s) >> 12), ez + ((dz * best_s) >> 12), v->shield > 0 ? FX_SHIELD : FX_SPARK);
        if (victim == local_player || LOCAL(a)) sfx(SFX_HIT, 0);
    } else {
        if (wall) impact(end.x + (wn.x >> 8), end.y + (wn.y >> 8), end.z + (wn.z >> 8), &wn, HC_BULLET);
        else spawn_fx(end.x, end.y, end.z, FX_SPARK);
        sfx_event(EV_IMPACT_GROUND, player_dist8(end.x, end.y, end.z), 0);
    }
}

static void fire_projectile_yaw(Actor *a, int type, s32 speed, s32 slope_q12, u16 yaw);
static void fire_projectile(Actor *a, int type, s32 speed, s32 slope_q12) { fire_projectile_yaw(a, type, speed, slope_q12, a->yaw); }
static void fire_projectile_yaw(Actor *a, int type, s32 speed, s32 slope_q12, u16 yaw) {
    for (int i = 0; i < MAX_PROJ; i++) if (proj[i].type == P_NONE) {
        Proj *p = &proj[i];
        s32 sx = fsin(yaw), cz = fcos(yaw);
        p->type = type; p->owner = a - act; p->bounces = 0; p->target = 255;
        p->x = a->x + ((sx * 40) >> 10); p->z = a->z + ((cz * 40) >> 10);
        p->y = a->y + ((EYE8 - 20) << 4);
        p->vx = (sx * speed) >> 14; p->vz = (cz * speed) >> 14;
        p->vy = (s32)(((long long)slope_q12 * speed) >> 12);
        p->life = type == P_FRAG ? 60 : type == P_PNADE ? 75 : type == P_FLAME ? FLAME_LIFE : 150;
        if (type == P_NEEDLE || type == P_PLASMA || type == P_PPBOLT || type == P_OVERCHARGE) {
            // homing targets; the overcharged bolt locks on from a much wider cone (humans: scaled by assist)
            u16 hc = type == P_OVERCHARGE ? 6000 : 2400;
            s32 sl;
            if (!human_aim(a)) {
                int t = find_aim_target(a, hc, 30 * 256, &sl, 1);
                if (t >= 0) { p->target = t; p->vy = (s32)(((long long)sl * speed) >> 12); }
            } else {
                int in = 0, t = find_aim_target_h(a, hc, 30 * 256, &sl, &in, 1);
                if (t >= 0 && in) { p->target = t; if (a->auto_pitch) p->vy = (s32)(((long long)sl * speed) >> 12); }
            }
        }
        return;
    }
}

// Shotgun: 15 pellets in a wide cone. One wall ray along the aim line places
// the impact; pellets are tested against the actors in clear line of sight
// (one fresh LOS cast per candidate, not per pellet), damage falls off with
// distance and each victim takes its pellets as one hit.
static void fire_shotgun(Actor *a, const WeaponDef *w) {
    s32 slope;
    u16 yaw;
    aim_shot(a, w->autoaim, w->range8, 1, 2, &yaw, &slope);
    s32 ex = x8(a), ey = y8(a) + EYE8, ez = z8(a);
    s32 cdx = (fsin(yaw) * w->range8) >> 14, cdz = (fcos(yaw) * w->range8) >> 14;
    s32 cdy = (s32)(((long long)slope * w->range8) >> 12);
    V3 eye = { ex, ey, ez }, end = { ex + cdx, ey + cdy, ez + cdz }, hit;
    s32 wall = w->range8;                                    // distance to the wall on the aim line
    V3 wn = { 0, 4096, 0 };
    if (col_ray(&eye, &end, &hit, &wn)) {
        wall = dist8(hit.x - ex, hit.y - ey, hit.z - ez);
        spawn_fx(hit.x, hit.y, hit.z, FX_PELLET);
        impact(hit.x + (wn.x >> 8), hit.y + (wn.y >> 8), hit.z + (wn.z >> 8), &wn, HC_BULLET);
        sfx_event(EV_IMPACT_GROUND, player_dist8(hit.x, hit.y, hit.z), 0);
    }
    u8 cand[MAX_ACTORS]; int nc = 0;
    for (int i = 0; i < nact; i++) {
        Actor *v = &act[i];
        if (v == a || !v->alive) continue;
        s32 d = dist8(x8(v) - ex, y8(v) + 100 - ey, z8(v) - ez);
        if (d > w->range8 + RADIUS8) continue;
        V3 q = { x8(v), y8(v) + 100, z8(v) };
        if (col_los(&eye, &q)) cand[nc++] = i;
    }
    s16 dmg[MAX_ACTORS] = { 0 };
    for (int k = 0; k < 15; k++) {
        u16 py = yaw + (s16)(rng_range(w->spread * 2) - w->spread);
        s32 ps = slope + rng_range(1200) - 600;                // vertical spread (Q12 slope)
        if ((k & 3) == 0) {                                     // pellet tracer to the wall distance (render-only)
            s32 reach = wall < w->range8 ? wall : w->range8;
            s32 tx = (fsin(py) * reach) >> 14, tz = (fcos(py) * reach) >> 14, ty = (s32)(((long long)ps * reach) >> 12);
            spawn_tracer(a, ex + tx, ey + ty, ez + tz, ST_PELLET, TR_BULLET);
        }
        if (!nc) continue;
        s32 dx = (fsin(py) * w->range8) >> 14, dz = (fcos(py) * w->range8) >> 14, dy = (s32)(((long long)ps * w->range8) >> 12);
        s32 dd = dx * dx + dz * dz;
        if (dd == 0) continue;
        int victim = -1; s32 best_s = 1 << 12;
        for (int c = 0; c < nc; c++) {
            Actor *v = &act[cand[c]];
            s32 rx = x8(v) - ex, rz = z8(v) - ez;
            s32 sp = (s32)(((long long)(rx * dx + rz * dz) << 12) / dd);
            if (sp <= 0 || sp > 4096) continue;
            s32 qx = ex + ((dx * sp) >> 12) - x8(v), qz = ez + ((dz * sp) >> 12) - z8(v);
            if (qx * qx + qz * qz > (RADIUS8 + 8) * (RADIUS8 + 8)) continue;
            s32 qy = ey + ((dy * sp) >> 12) - y8(v);
            if (qy < -10 || qy > HEIGHT8 + 6) continue;
            if (sp < best_s) { best_s = sp; victim = cand[c]; }
        }
        if (victim < 0) continue;
        s32 d = (w->range8 * best_s) >> 12;
        if (d > wall + RADIUS8) continue;                     // behind the wall the aim line hit
        // full damage to 0.8 units, then linear to nothing at the maximum range
        s32 f = d <= 205 ? 256 : 256 * (w->range8 - d) / (w->range8 - 205);
        dmg[victim] += (w->damage * f) >> 8;
    }
    for (int i = 0; i < nact; i++) if (dmg[i] > 0) {
        Actor *v = &act[i];
        dmg_src(ex, ey, ez, DK_PELLET);
        damage(v, a - act, dmg[i], w->shield_mul4, w->health_mul4, 0);
        spawn_fx(x8(v), y8(v) + 110, z8(v), v->shield > 0 ? FX_SHIELD : FX_PELLET);
        if (i == local_player || LOCAL(a)) sfx(SFX_HIT, 0);
    }
}

// Fuel rod: arcing rod. With an autoaim target the launch slope adds the drop.
static void fire_fuel_rod(Actor *a, const WeaponDef *d) {
    s32 slope; u16 yaw;
    int t = aim_shot(a, d->autoaim, d->range8, 0, 1, &yaw, &slope);
    if (t >= 0) {
        s32 dx = x8(&act[t]) - x8(a), dz = z8(&act[t]) - z8(a);
        s32 dist = (s32)isqrt((u32)(dx * dx + dz * dz));
        s32 tt = dist / (FR_SPEED >> 4);                       // flight ticks
        s32 drop8 = (FR_GRAVITY * tt * tt) >> 5;               // 0.5 g t^2, Q12 -> Q8
        if (dist > 0) slope += (drop8 << 12) / dist;
    }
    fire_projectile(a, P_FUELROD, FR_SPEED, slope);
}

// Flamethrower: one particle per emission, a little random spread, rising.
static void fire_flame(Actor *a) {
    u16 yaw = a->yaw + (s16)(rng_range(900) - 450), ay;
    s32 slope;
    aim_shot(a, 1200, 3 * 256, 0, 1, &ay, &slope);
    fire_projectile_yaw(a, P_FLAME, FLAME_SPEED, slope + rng_range(500) - 250, yaw);
}

// Plasma pistol overcharge, decided in the sim from how long fire has been
// held (command word bit 8), never from a local timer: charged at PP_CHARGE_T
// held ticks; while held it drains the battery and builds heat; releasing
// fires the homing bolt and vents (overheat).
static void pp_charge(Actor *a, const Cmd *c) {
    int cur = a->cur;
    if (a->overheat || a->reload > 0) { a->charge = 0; return; }
    if (c->fire && a->mag[cur] > 0) {
        if (a->charge < 1000) a->charge++;
        if (a->charge > PP_CHARGE_T && (a->charge & 1)) {
            a->mag[cur]--;
            if (a->heat[cur] < 90) a->heat[cur]++;
        }
        return;
    }
    if (a->charge >= PP_CHARGE_T) {
        a->mag[cur] -= a->mag[cur] < PP_OVER_COST ? a->mag[cur] : PP_OVER_COST;
        fire_projectile(a, P_OVERCHARGE, 1100, human_aim(a) ? pitch_slope(a) : 0);
        shot_visual(a, 4);
        if (LOCAL(a)) rumble_pulse(4);
        actor_sound(a, EV_FIRE_PLASMA_PISTOL_OVERCHARGE, 3);
        a->fire_anim = 4;
        a->heat[cur] = 100; a->overheat = 1; a->cooldown = wdefs[W_PPISTOL].ovh;
        actor_sound(a, EV_OVERHEAT_PLASMA_PISTOL, 2);
        camo_break(a, tune_camo_ding[W_PPISTOL]);
    }
    a->charge = 0;
}

// Reload is an inventory transfer, never a firing shortcut. All entry points
// use the same guard; only a completed magazine/shell stage moves reserve ammo.
static int begin_reload(Actor *a) {
    int w = a->weapon[a->cur];
    if (w >= NUM_W || a->reload > 0) return 0;
    const WeaponDef *d = &wdefs[w];
    int reload_ticks=weapon_reload_ticks(w);
    if (d->energy || reload_ticks == 0 || a->reserve[a->cur] <= 0 || a->mag[a->cur] >= d->mag) return 0;
    a->reload = w == W_SHOTGUN ? SHOTGUN_RELOAD_ENTER_TICKS : reload_ticks;
    weapon_action_cancel(a);
    if (w == W_SHOTGUN) reload_visual_enter(a);
    else avis[a-act].reload_empty=a->mag[a->cur]==0;
    a->zoom = 0; a->charge = 0; a->fire_anim = 0;
    actor_reload_sound(a, weapon_reload_ev(w), 2);
    return 1;
}

static void tick_reload(Actor *a, const Cmd *c) {
    if (a->reload <= 0) return;
    int w = a->weapon[a->cur];
    if (w >= NUM_W || wdefs[w].energy || a->reserve[a->cur] <= 0) { cancel_reload(a); return; }
    // Apply accepted action interruptions before an expiring stage can insert
    // ammo. An unavailable grenade or a blocked melee does not cancel a reload.
    if (actor_veh[a - act] < 0 && ((c->swap && a->weapon[a->cur ^ 1] < NUM_W) ||
        (a->cooldown == 0 && (c->melee || (c->grenade && (a->frags || a->plasmas)))))) {
        cancel_reload(a); return;
    }
    if (--a->reload > 0) return;
    const WeaponDef *d = &wdefs[w];
    int need = d->mag - a->mag[a->cur];
    if (need <= 0) { cancel_reload(a); return; }
    if (w == W_SHOTGUN) need = 1;
    if (need > a->reserve[a->cur]) need = a->reserve[a->cur];
    a->mag[a->cur] += need; a->reserve[a->cur] -= need;
    if (w == W_SHOTGUN) {
        if (a->reserve[a->cur] > 0 && a->mag[a->cur] < d->mag) {
            a->reload = SHOTGUN_RELOAD_LOOP_TICKS; reload_visual_loop(a); actor_reload_sound(a, EV_RELOAD_SHOTGUN, 1);
        } else { reload_visual_finish(a); actor_sound(a, EV_PUMP_SHOTGUN, 1); }
    } else cancel_reload(a);
}

static int do_melee(Actor *a, int force) {
    if (force) cancel_reload(a);
    for (int i = 0; i < nact; i++) {
        Actor *v = &act[i];
        if (v == a || !v->alive) continue;
        s32 dx = x8(v) - x8(a), dz = z8(v) - z8(a), dy = y8(v) - y8(a);
        s32 reach = force ? 230 : 150;     // the dedicated melee lunges further
        if (dx * dx + dz * dz < reach * reach && dy < 120 && dy > -120) {
            s16 ang = (s16)(fatan2(dx, dz) - a->yaw);
            if (ang > -5000 && ang < 5000) {
                V3 mp = { x8(a), y8(a) + 130, z8(a) }, mq = { x8(v), y8(v) + 130, z8(v) };
                if (!col_los(&mp, &mq)) continue;
                // from behind is an instant kill, as in Halo
                s16 back = (s16)(v->yaw - a->yaw);
                dmg_src(x8(a), y8(a) + 130, z8(a), DK_MELEE);
                if (LOCAL(a)) rumble_pulse(3);
                int mw = a->weapon[a->cur] < NUM_W ? a->weapon[a->cur] : W_AR;
                int hit_material = v->shield > 0 || v->overshield > 0;
                weapon_melee_sound(a);
                damage(v, a - act, (back > -6000 && back < 6000) ? 400 : tune_melee[mw], 4, 4, 0);
                a->cooldown = 18; a->fire_anim = 6; melee_visual(a); camo_break(a, 256);
                actor_sound(a, weapon_melee_hit_sfx[hit_material], 2);
                return 1;
            }
        }
    }
    if (force) { a->cooldown = 18; a->fire_anim = 6; melee_visual(a); camo_break(a, 256); weapon_melee_sound(a); }
    return 0;
}

static void try_fire(Actor *a, int hit, int held, int smart) {
    if (a->cooldown > 0) return;
    int w = a->weapon[a->cur];
    if (w >= NUM_W) return;
    const WeaponDef *d = &wdefs[w];
    // The shotgun loads shell by shell; pulling the trigger with a shell in the tube interrupts it.
    if (a->reload > 0) {
        if (w == W_SHOTGUN && hit && a->mag[a->cur] > 0) cancel_reload(a);
        else return;
    }
    if (!((w == W_PISTOL ? setup.pistol_auto : d->automatic) ? held : hit)) return;
    if (a->overheat) return;
    // smart melee when someone is in your face (CLASSIC layout and bots; HALO melees on B)
    if (hit && smart && do_melee(a, 0)) return;
    if (a->mag[a->cur] <= 0) {
        if (begin_reload(a)) return;
        else if (!d->energy && hit) { a->cooldown = 10; if (LOCAL(a)) sfx_event(EV_EMPTY, 0, 2); }
        return;
    }
    a->mag[a->cur] -= a->mag[a->cur] < d->cost ? a->mag[a->cur] : d->cost;
    weapon_action_cancel(a);
    {   // tag rate of fire: ticks per round in Q4 (pistol 8.57: the cap), spun up from slow to fast (needler, plasma rifle)
        const u16 *rq = tune_rate_q4[w];
        u32 q = rq[0] - (((rq[0] - rq[1]) * a->spin) >> 8) + a->rof_frac;
        a->cooldown = q >> 4; a->rof_frac = q & 15;
        if (a->cooldown < 1) a->cooldown = 1;
        int sp = a->spin + tune_spin_step[w][0] * a->cooldown; a->spin = sp > 255 ? 255 : sp;
    }
    a->fire_anim = d->rate >= 15 ? 5 : 3;      // sim (bot perception of camo'd shooters); visuals: shot_visual
    shot_visual(a, fire_vis_ticks[w]);
    if (d->heat) {
        s16 *ht = &a->heat[a->cur];
        *ht += d->heat;
        if (*ht >= 100) { *ht = 100; a->overheat = 1; a->cooldown = d->ovh; actor_sound(a, overheat_ev(w), 2); }
    }
    s32 pd = player_dist8(x8(a), y8(a), z8(a));
    if (LOCAL(a)) rumble_pulse(fire_rumble[w]);
    if (w == W_FLAME) {                       // start burst once per stream; the loop itself is local-only (flame_loops)
        a->flaming = 3;
        // fire_ft has no start track; light_ft is the separate pilot flame.
        a->charge = 1;                        // flamethrower: "stream running" marker, cleared on release
    } else if (d->fire_ev >= 0) sfx_event(ev_or(d->fire_ev, d->fire_alt), pd, pd < 256 ? 3 : 1);
    else sfx(d->sfx, pd);
    for (int i = 0; i < nact; i++) {                 // bots hear gunfire within ~20 units
        Actor *h = &act[i];
        if (h == a || !h->is_bot || !h->alive) continue;
        s32 hx = x8(a) - x8(h), hz = z8(a) - z8(h);
        if (hx * hx + hz * hz < (20 * 256) * (20 * 256)) {
            h->known_x = x8(a); h->known_y = y8(a); h->known_z = z8(a); h->known_tick = tick;
            if (h->target < 0 && h->goal_t > 30) h->goal_t = 30;   // re-plan toward the noise soon
        }
    }
    if (w == W_SHOTGUN) fire_shotgun(a, d);
    else if (w == W_FUELROD) fire_fuel_rod(a, d);
    else if (w == W_FLAME) fire_flame(a);
    else if (d->projectile == P_NONE) fire_hitscan(a, d);
    else {
        s32 slope; u16 yaw;
        aim_shot(a, d->autoaim, d->range8, 0, 1, &yaw, &slope);
        fire_projectile_yaw(a, d->projectile, tune_proj_speed[w], slope, a->yaw + fire_error(a, w));
    }
    camo_break(a, tune_camo_ding[w]);
    int bl = a->bloom + tune_err_step[w][0] * a->cooldown; a->bloom = bl > 255 ? 255 : bl;   // error grows while firing
}

static void throw_grenade(Actor *a) {
    if (a->cooldown > 0) return;
    if (a->nade_type && a->plasmas <= 0 && a->frags > 0) a->nade_type = 0;
    if (!a->nade_type && a->frags <= 0 && a->plasmas > 0) a->nade_type = 1;
    if (a->nade_type) { if (a->plasmas <= 0) return; a->plasmas--; }
    else { if (a->frags <= 0) return; a->frags--; }
    cancel_reload(a);
    a->cooldown = 15; camo_break(a, 256);
    fire_projectile(a, a->nade_type ? P_PNADE : P_FRAG, 1400, 1600 + (human_aim(a) ? pitch_slope(a) : 0));   // humans throw along their look
    sfx(SFX_THROW, player_dist8(x8(a), y8(a), z8(a)));
}

// ---------------------------------------------------------------- projectiles
static void update_projectiles(void) {
    for (int i = 0; i < MAX_PROJ; i++) {
        Proj *p = &proj[i];
        if (p->type == P_NONE) continue;
        if (p->type == P_NEEDLE && p->bounces == 1) {         // embedded: ride the victim until the fuse ends
            Actor *v = &act[p->target];
            if (!v->alive) { p->type = P_NONE; continue; }
            p->x = v->x + p->vx; p->y = v->y + p->vy; p->z = v->z + p->vz;
            if (--p->life > 0) continue;
            if (v->needles_stuck > 0) v->needles_stuck--;
            dmg_src(p->x >> 4, p->y >> 4, p->z >> 4, DK_PROJ);
            damage(v, p->owner, NEEDLE_DAMAGE, 4, 4, 0);
            spawn_fx(p->x >> 4, p->y >> 4, p->z >> 4, FX_SPARK);
            p->type = P_NONE; continue;
        }
        if (p->type >= P_VBOLT && p->life <= 1) {          // vehicle projectile at the end of its range
            if (p->type == P_SHELL || p->type == P_VFUELROD || p->type == P_MORTAR) veh_proj_end(p, p->x >> 4, p->y >> 4, p->z >> 4, -1);
            p->type = P_NONE; continue;
        }
        if (--p->life <= 0) {
            next_splash_ev = p->type == P_FRAG ? EV_EXPLODE_FRAG : p->type == P_PNADE ? EV_EXPLODE_PLASMA : EV_EXPLODE_ROCKET;
            if (p->type == P_FUELROD) { next_splash_ev = ev_or(EV_EXPLODE_FUEL_ROD, EV_EXPLODE_PLASMA); next_splash_fx = FX_FREXPLODE; }
            if (p->type == P_FRAG) {                               // impacts.png frag blast + dirt column + clods
                next_splash_fx = FX_FRAGEXP;
                spawn_fx(p->x >> 4, p->y >> 4, p->z >> 4, FX_COLUMN); spawn_fx(p->x >> 4, p->y >> 4, p->z >> 4, FX_CLODS);
                blast_marks(p->x >> 4, p->y >> 4, p->z >> 4, DC_EXPLOSION, 0);
            }
            if (p->type == P_PNADE) {
                next_splash_fx = FX_PNADEEXP;
                if (p->target == 255) blast_marks(p->x >> 4, p->y >> 4, p->z >> 4, DC_PNADE, 0);
                if (p->bounces && p->target != 255 && act[p->target].alive) {   // stuck to someone: the full blast is theirs (CE: always a kill)
                    Actor *v = &act[p->target];
                    dmg_src(p->x >> 4, p->y >> 4, p->z >> 4, DK_SPLASH); dmg_icon = ICON_KILL_PLASMA_STICK;
                    damage(v, p->owner, 500, 4, 4, 0);
                }
            }
            next_splash_icon = p->type == P_FRAG ? ICON_KILL_FRAG : p->type == P_PNADE ? (p->target != 255 ? ICON_KILL_PLASMA_STICK : ICON_KILL_EXPLOSION) :
                               p->type == P_ROCKET ? W_ROCKET : p->type == P_FUELROD ? W_FUELROD : -1;
            if (p->type == P_ROCKET) splash_ex(p->x >> 4, p->y >> 4, p->z >> 4, p->owner, TUNE_ROCKET_HI, TUNE_ROCKET_LO, TUNE_ROCKET_CORE8, TUNE_ROCKET_RADIUS8);
            else if (p->type == P_FRAG || p->type == P_PNADE || p->type == P_FUELROD)
                splash(p->x >> 4, p->y >> 4, p->z >> 4, p->owner, p->type == P_PNADE ? 200 : p->type == P_FUELROD ? 200 : 180,
                       p->type == P_PNADE ? 480 : p->type == P_FUELROD ? 420 : 560);
            next_splash_fx = FX_EXPLODE;
            p->type = P_NONE; continue;
        }
        if (p->type == P_NEEDLE && p->bounces == 2) continue;   // stuck in the world until it fades
        if (p->type == P_PNADE && p->bounces) {
            // stuck: ride the victim, or stay on the surface
            // Stuck: ride the victim at the hit offset (vx..vz, Q8), or stay on the
            // surface. If the victim dies, it drops at the corpse (falls, sticks
            // to the floor) and still goes off on its fuse.
            if (p->target != 255) {
                Actor *t = &act[p->target];
                if (t->alive) { p->x = t->x + (p->vx << 4); p->y = t->y + (p->vy << 4); p->z = t->z + (p->vz << 4); continue; }
                p->target = 255; p->bounces = 0; p->vx = p->vy = p->vz = 0;
            } else continue;
        }
        if (p->type == P_FRAG || p->type == P_PNADE) p->vy -= GRAVITY;
        if (p->type == P_FUELROD) p->vy -= FR_GRAVITY;
        if (p->type == P_VFUELROD) p->vy -= VFR_GRAVITY;
        if (p->type == P_MORTAR) p->vy -= in_water(p->x>>4,p->y>>4,p->z>>4) ? VMORTAR_WATER_GRAVITY12 : VMORTAR_GRAVITY12;
        if (p->type == P_FLAME) { p->vy += 6; p->vx -= p->vx >> 4; p->vz -= p->vz >> 4; }   // rises and slows
        if (p->type == P_NEEDLE && p->target != 255 && act[p->target].alive) {
            // turn-rate-limited homing: steer a quarter of the way to the target heading each tick
            Actor *t = &act[p->target];
            s32 tx = (t->x - p->x) >> 4, ty = (t->y + (100 << 4) - p->y) >> 4, tz = (t->z - p->z) >> 4;   // Q8
            s32 l = (s32)isqrt((u32)(tx * tx + ty * ty + tz * tz));
            if (l > 0) {
                // tag guided angular velocity: the heading turns at most TUNE_NEEDLE_TURN a tick
                // (the velocity change is capped at speed * 2 sin(turn / 2), then the speed is restored)
                s32 dx = tx * NEEDLE_SPEED / l - p->vx, dy = ty * NEEDLE_SPEED / l - p->vy, dz = tz * NEEDLE_SPEED / l - p->vz;
                s32 el = (s32)isqrt((u32)(dx * dx + dy * dy + dz * dz)), cap = (NEEDLE_SPEED * fsin(TUNE_NEEDLE_TURN)) >> 14;
                if (el > cap && el > 0) { dx = dx * cap / el; dy = dy * cap / el; dz = dz * cap / el; }
                p->vx += dx; p->vy += dy; p->vz += dz;
                s32 vl = (s32)isqrt((u32)(p->vx * p->vx + p->vy * p->vy + p->vz * p->vz));
                if (vl > 0) { p->vx = p->vx * NEEDLE_SPEED / vl; p->vy = p->vy * NEEDLE_SPEED / vl; p->vz = p->vz * NEEDLE_SPEED / vl; }
            }
        } else if ((p->type == P_PLASMA || p->type == P_PPBOLT || p->type == P_OVERCHARGE) &&
            p->target != 255 && act[p->target].alive) {
            Actor *t = &act[p->target];
            s32 tx = t->x - p->x, ty = t->y + (100 << 4) - p->y, tz = t->z - p->z;
            // homing strength (smaller = stronger); the overcharged bolt tracks hard
            s32 k = p->type == P_OVERCHARGE ? 5 : 10;
            p->vx += (tx >> k) / 8; p->vy += (ty >> k) / 8; p->vz += (tz >> k) / 8;
        }
        V3 a = { p->x >> 4, p->y >> 4, p->z >> 4 };
        p->x += p->vx; p->y += p->vy; p->z += p->vz;
        if (p->type==P_MORTAR) {
            // Source projectile movement uses mean velocity over the tick.
            // Alternate the half-unit remainder; no extra per-projectile RAM.
            s32 g=in_water(a.x,a.y,a.z) ? VMORTAR_WATER_GRAVITY12 : VMORTAR_GRAVITY12;
            p->y+=(g+((VMORTAR_LIFE-p->life)&1))>>1;
        }
        V3 b = { p->x >> 4, p->y >> 4, p->z >> 4 }, hit, n;
        if (col_ray(&a, &b, &hit, &n)) {
            hit.x += n.x >> 8; hit.y += n.y >> 8; hit.z += n.z >> 8;   // off the surface (normal Q12 -> 1/16 unit)
            if (p->type >= P_VBOLT) { veh_proj_end(p, hit.x, hit.y, hit.z, -1); continue; }
            if (p->type == P_NEEDLE) {     // a miss sticks in the world for a second, then vanishes
                p->bounces = 2; p->x = hit.x << 4; p->y = hit.y << 4; p->z = hit.z << 4; p->life = 30;
                impact(hit.x, hit.y, hit.z, &n, HC_NEEDLE);
                sfx_event(EV_IMPACT_NEEDLE, player_dist8(hit.x, hit.y, hit.z), 0);
                continue;
            }
            if (p->type == P_PNADE) {      // plasma grenades stick where they land
                p->bounces = 1; p->x = hit.x << 4; p->y = hit.y << 4; p->z = hit.z << 4;
                p->vx = p->vy = p->vz = 0; p->target = 255;
                sfx_event(EV_PLASMA_STICK, player_dist8(hit.x, hit.y, hit.z), 1);
                continue;
            }
            if (p->type == P_FRAG && p->bounces >= 4) {    // spent bounces: rest here until the fuse runs out
                p->x = hit.x << 4; p->y = hit.y << 4; p->z = hit.z << 4; p->vx = p->vy = p->vz = 0;
                continue;
            }
            if (p->type == P_FRAG && p->bounces < 4) {
                p->bounces++;
                sfx_event(EV_FRAG_BOUNCE, player_dist8(hit.x, hit.y, hit.z), 1);
                s32 vd = (p->vx * n.x + p->vy * n.y + p->vz * n.z) >> 12;
                p->vx = (p->vx - ((2 * vd * n.x) >> 12)) / 2;
                p->vy = (p->vy - ((2 * vd * n.y) >> 12)) / 2;
                p->vz = (p->vz - ((2 * vd * n.z) >> 12)) / 2;
                p->x = (hit.x << 4) + (n.x >> 4) * 4; p->y = (hit.y << 4) + (n.y >> 4) * 4; p->z = (hit.z << 4) + (n.z >> 4) * 4;
                continue;
            }
            if (p->type == P_ROCKET) {
                if (!in_water(hit.x, hit.y, hit.z)) {
                    spawn_decal(hit.x, hit.y, hit.z, &n, DC_EXPLOSION);
                    if (n.y >= 2048) { spawn_fx(hit.x, hit.y, hit.z, FX_COLUMN); spawn_fx(hit.x, hit.y, hit.z, FX_CLODS); }
                } else spawn_imp(hit.x, water_box[0], hit.z, IM_WATER_SPLASH);
                splash_ex(hit.x, hit.y, hit.z, p->owner, TUNE_ROCKET_HI, TUNE_ROCKET_LO, TUNE_ROCKET_CORE8, TUNE_ROCKET_RADIUS8);
            } else if (p->type == P_FUELROD) {
                if (!in_water(hit.x, hit.y, hit.z)) spawn_decal(hit.x, hit.y, hit.z, &n, DC_FUELROD);
                next_splash_ev = ev_or(EV_EXPLODE_FUEL_ROD, EV_EXPLODE_PLASMA); next_splash_fx = FX_FREXPLODE;
                splash(hit.x, hit.y, hit.z, p->owner, 200, 420);
            } else if (p->type == P_FLAME) {
                if ((p->life & 3) == 0) spawn_fx(hit.x, hit.y, hit.z, FX_SMOKE);
                if ((p->life & 7) == 0 && !in_water(hit.x, hit.y, hit.z)) spawn_decal(hit.x, hit.y, hit.z, &n, DC_FLAME);
            } else {
                impact(hit.x, hit.y, hit.z, &n, p->type == P_PLASMA ? HC_PLASMA : p->type == P_PPBOLT ? HC_PP : p->type == P_OVERCHARGE ? HC_OVERCHARGE : HC_NEEDLE);
                sfx_event(p->type == P_NEEDLE ? EV_IMPACT_NEEDLE : EV_IMPACT_PLASMA, player_dist8(hit.x, hit.y, hit.z), 1);
            }
            p->type = P_NONE; continue;
        }
        if (p->type == P_FRAG) continue;
        if (p->type >= P_VBOLT) { veh_proj_tick(p, &a, &b); continue; }
        if (p->type == P_PNADE) {
            s32 r2 = (RADIUS8 + 20) * (RADIUS8 + 20);
            s32 sx = b.x - a.x, sz = b.z - a.z, ss = sx * sx + sz * sz;
            for (int j = 0; j < nact; j++) {
                Actor *v = &act[j];
                if (j == p->owner || !v->alive) continue;
                s32 ax_ = x8(v) - a.x, az_ = z8(v) - a.z;
                s32 t = ss ? ((ax_ * sx + az_ * sz) << 8) / ss : 256;
                if (t < 0) t = 0; else if (t > 256) t = 256;
                s32 hx = a.x + ((sx * t) >> 8), hz = a.z + ((sz * t) >> 8);
                s32 hy = a.y + (((b.y - a.y) * t) >> 8);
                s32 dx = hx - x8(v), dz = hz - z8(v), dy = hy - y8(v);
                if (dx * dx + dz * dz < r2 && dy > -10 && dy < HEIGHT8 + 10) {
                    // stick at the hit point: offset from the victim's feet (Q8), on the body
                    s32 h = dy < 20 ? 20 : dy > HEIGHT8 - 10 ? HEIGHT8 - 10 : dy;
                    s32 l = dx * dx + dz * dz, ox = dx, oz = dz;
                    if (l > RADIUS8 * RADIUS8) { s32 r = (s32)isqrt((u32)l); ox = dx * RADIUS8 / r; oz = dz * RADIUS8 / r; }
                    p->bounces = 1; p->target = j; p->vx = ox; p->vy = h; p->vz = oz;
                    if (p->life > 45) p->life = 45;
                    else if (p->life < 20) p->life = 20;
                    sfx_event(EV_PLASMA_STICK, player_dist8(hx, hy, hz), 2);
                    if (j == local_player) { message("STUCK", "!"); stuck_flash = 20; }
                    break;
                }
            }
            continue;
        }
        for (int j = 0; j < nact; j++) {
            Actor *v = &act[j];
            if (j == p->owner || !v->alive) continue;
            s32 r2 = (RADIUS8 + 16) * (RADIUS8 + 16);
            s32 sx = b.x - a.x, sz = b.z - a.z, ax = x8(v) - a.x, az = z8(v) - a.z;
            s32 ss = sx * sx + sz * sz, t = ss ? ((ax * sx + az * sz) << 8) / ss : 256;   // Q8 along the segment
            if (t < 0) t = 0; else if (t > 256) t = 256;
            s32 cx = a.x + ((sx * t) >> 8) - x8(v), cz = a.z + ((sz * t) >> 8) - z8(v);
            if (cx * cx + cz * cz > r2) continue;
            s32 py = a.y + (((b.y - a.y) * t) >> 8) - y8(v);
            if (py < -10 || py > HEIGHT8 + 10) continue;
            dmg_src(b.x, b.y, b.z, p->type == P_FLAME ? DK_FLAME : DK_PROJ);
            if (p->type == P_ROCKET) splash_ex(b.x, b.y, b.z, p->owner, TUNE_ROCKET_HI, TUNE_ROCKET_LO, TUNE_ROCKET_CORE8, TUNE_ROCKET_RADIUS8);
            else if (p->type == P_FUELROD) {
                next_splash_ev = ev_or(EV_EXPLODE_FUEL_ROD, EV_EXPLODE_PLASMA); next_splash_fx = FX_FREXPLODE;
                splash(b.x, b.y, b.z, p->owner, 200, 420);
            } else if (p->type == P_OVERCHARGE) strip_shields(v, p->owner);
            else if (p->type == P_PPBOLT) damage(v, p->owner, wdefs[W_PPISTOL].damage, wdefs[W_PPISTOL].shield_mul4, wdefs[W_PPISTOL].health_mul4, 0);
            else if (p->type == P_FLAME) {
                damage(v, p->owner, wdefs[W_FLAME].damage, 4, 4, 0);
                v->burn = BURN_TICKS; v->burn_by = p->owner;
            } else if (p->type == P_NEEDLE) {         // embed; the fuse does the damage
                p->bounces = 1; p->target = j; p->life = NEEDLE_FUSE;
                p->vx = (b.x << 4) - v->x; p->vy = (b.y << 4) - v->y; p->vz = (b.z << 4) - v->z;
                sfx_event(EV_IMPACT_NEEDLE, player_dist8(b.x, b.y, b.z), 1);
                if (++v->needles_stuck >= NEEDLE_SUPER) {   // supercombine: every needle in the victim at once
                    v->needles_stuck = 0;
                    int emb = 0;
                    for (int k = 0; k < MAX_PROJ; k++)
                        if (proj[k].type == P_NEEDLE && proj[k].bounces == 1 && proj[k].target == j) { proj[k].type = P_NONE; emb++; }
                    p->type = P_NONE;
                    // every embedded needle super-detonates with the tag's explosion (as one blast; CE: a sure kill)
                    next_splash_ev = EV_SUPERCOMBINE; next_splash_icon = W_NEEDLER; next_splash_fx = FX_SUPER;
                    splash_ex(x8(v), y8(v) + 100, z8(v), p->owner, TUNE_SUPER_HI * emb, TUNE_SUPER_LO * emb, TUNE_SUPER_CORE8, TUNE_SUPER_RADIUS8);
                }
                break;
            } else damage(v, p->owner, wdefs[W_PLASMA].damage, wdefs[W_PLASMA].shield_mul4, wdefs[W_PLASMA].health_mul4, 0);
            if (p->type != P_ROCKET && p->type != P_FUELROD && p->type != P_FLAME) spawn_fx(b.x, b.y, b.z, FX_SHIELD);
            p->type = P_NONE;
            break;
        }
        if (p->type != P_NONE && !(p->type == P_NEEDLE && p->bounces)) {   // vehicle hulls
            int vi = veh_point(b.x, b.y, b.z, p->owner);
            if (vi >= 0) {
                if (p->type == P_ROCKET) splash(b.x, b.y, b.z, p->owner, 250, 560);
                else if (p->type == P_FUELROD) {
                    next_splash_ev = ev_or(EV_EXPLODE_FUEL_ROD, EV_EXPLODE_PLASMA); next_splash_fx = FX_FREXPLODE;
                    splash(b.x, b.y, b.z, p->owner, 200, 420);
                } else {                                 // bullets of the infantry weapons: the hull (veh_hit)
                    int dm = p->type == P_FLAME ? wdefs[W_FLAME].damage : p->type == P_PPBOLT ? wdefs[W_PPISTOL].damage :
                             p->type == P_NEEDLE ? NEEDLE_DAMAGE : 10;
                    veh_hit(&veh[vi], p->owner, dm, 4, 4); spawn_fx(b.x, b.y, b.z, FX_SPARK);
                }
                p->type = P_NONE;
            }
        }
    }
}

// ---------------------------------------------------------------- pickups
static void init_pickups(void) {
    npick = 0;
    for (int i = 0; i < WORLD_PICKUPS; i++) {
        const s16 *w = &world_pickups[i * 4];
        Pickup *p = &pick[npick++];
        p->x = w[0]; p->y = w[1]; p->z = w[2];
        p->kind = w[3] & 0xFF; p->respawn = ((w[3] >> 8) & 0xFF) * 30;
        if (p->respawn < 300) p->respawn = 300;
        p->present = 1; p->dynamic = 0; p->timer = 0; p->mag = -1; p->reserve = -1;
    }
}

static int near_weapon_pickup(Actor *a) {
    for (int i = 0; i < npick; i++) {
        Pickup *p = &pick[i];
        if (!p->present || p->kind >= NUM_W) continue;
        if (p->kind == a->weapon[0] || p->kind == a->weapon[1]) continue;
        s32 dx = p->x - x8(a), dz = p->z - z8(a), dy = p->y - y8(a);
        if (dx * dx + dz * dz < 110 * 110 && dy > -100 && dy < 100) return i;
    }
    return -1;
}

static void take_weapon(Actor *a, Pickup *p) {
    weapon_action_cancel(a);
    cancel_reload(a);
    int slot = a->weapon[1] == W_NONE ? 1 : a->cur;
    if (a->weapon[slot] != W_NONE && slot == a->cur) drop_weapon(a);
    const WeaponDef *d = &wdefs[p->kind];
    a->weapon[slot] = p->kind;
    a->mag[slot] = p->mag >= 0 ? p->mag : d->mag;
    a->reserve[slot] = p->reserve >= 0 ? p->reserve : d->start_reserve;
    a->cur = slot; a->reload = 0; a->cooldown = 12; a->heat[slot] = 0; a->overheat = 0; a->charge = 0; a->zoom = 0;
    p->present = 0; p->timer = p->dynamic ? -1 : p->respawn;
    if (LOCAL(a)) {
        message("PICKED UP ", d->name);
        int ev = p->kind == W_SHOTGUN ? EV_PICKUP_SHOTGUN : p->kind == W_FUELROD ? EV_PICKUP_FUEL_ROD : -1;
        if (ev >= 0 && sfx_len[ev]) sfx_event(ev, 0, 3); else sfx(SFX_PICKUP, 0);
        weapon_ready_sound(a);
    }
}

// Explicit local sandbox action: replace only the equipped slot, using the
// source spawn load. It does not drop a new pickup or replenish the other gun.
static void sandbox_cycle_weapon(Actor *a, int direction) {
    weapon_action_cancel(a);
    cancel_reload(a);
    int slot = a->cur, w = a->weapon[slot];
    if (w >= NUM_W) w = direction < 0 ? 0 : NUM_W - 1;
    w = (w + (direction < 0 ? NUM_W - 1 : 1)) % NUM_W;
    const WeaponDef *d = &wdefs[w];
    a->weapon[slot] = w; a->mag[slot] = d->mag;
    a->reserve[slot] = d->energy ? 0 : d->start_reserve;
    a->cooldown = 12; a->fire_anim = 0;
    a->heat[slot] = 0; a->overheat = 0; a->charge = 0; a->zoom = 0;
    a->bloom = a->spin = a->rof_frac = 0;
    if (LOCAL(a)) message("SANDBOX: ", d->name);
    weapon_ready_sound(a);
}

static void update_pickups(void) {
    for (int i = 0; i < npick; i++) {
        Pickup *p = &pick[i];
        if (!p->present) {
            if (p->timer > 0 && --p->timer == 0 && !p->dynamic) { p->present = 1; p->mag = p->reserve = -1; }
            continue;
        }
        if (p->dynamic && --p->timer <= 0) { p->present = 0; continue; }
        for (int j = 0; j < nact; j++) {
            Actor *a = &act[j];
            if (!a->alive) continue;
            s32 dx = p->x - x8(a), dz = p->z - z8(a), dy = p->y - y8(a);
            if (dx * dx + dz * dz > 90 * 90 || dy < -100 || dy > 120) continue;
            int took = 0;
            if (p->kind < NUM_W) {
                // Same weapon (weapons.c weapon_handle_potential_inventory_item): take the item's reserve,
                // never its loaded rounds, up to "rounds total maximum"; a remainder stays on the ground.
                for (int s = 0; s < 2; s++) if (a->weapon[s] == p->kind && !wdefs[p->kind].energy) {
                    const WeaponDef *d = &wdefs[p->kind];
                    s16 avail = p->reserve >= 0 ? p->reserve : d->start_reserve, need = d->reserve_max - a->reserve[s];
                    if (need > 0 && avail > 0) {
                        s16 take = avail < need ? avail : need;
                        a->reserve[s] += take; avail -= take;
                        took = 1;
                        if (avail > 0) { if (p->mag < 0) p->mag = d->mag; p->reserve = avail; took = 2; }
                    }
                }
                if (took == 2) { if (j == local_player) sfx_event(EV_PICKUP_AMMO, 0, 3); break; }   // partly emptied: it stays
                if (!took && a->weapon[1] == W_NONE && a->weapon[0] != p->kind) { take_weapon(a, p); break; }   // never a second copy   // gone: nobody else takes it this tick
            } else if (p->kind == K_FRAG) { if (a->frags < 4) { a->frags++; took = 1; } }
            else if (p->kind == K_PLASMA_NADE) { if (a->plasmas < 4) { a->plasmas++; took = 1; } }
            else if (p->kind == K_HEALTH) { if (a->health < HEALTH_MAX) { a->health = HEALTH_MAX; took = 1; } }
            else if (p->kind == K_OVERSHIELD) { a->os_charge = OS_CHARGE; took = 1; if (j == local_player) sfx_event(EV_SHIELD_RECHARGE, 0, 2); }
            else if (p->kind == K_CAMO) { a->camo = CAMO_TICKS; a->camo_reveal = 0; took = 1; }
            if (took) {
                p->present = 0; p->timer = p->dynamic ? -1 : p->respawn;
                if (j == local_player) sfx_event(p->kind < NUM_W ? EV_PICKUP_AMMO : p->kind <= K_PLASMA_NADE ? EV_PICKUP_GRENADE :
                                      p->kind == K_HEALTH ? EV_PICKUP_HEALTH : p->kind == K_OVERSHIELD ? EV_PICKUP_OVERSHIELD : EV_PICKUP_CAMO, 0, 3);
                break;
            }
        }
    }
}

// ---------------------------------------------------------------- movement
// ---- fall audit (harness: walltest): the last 32 ticks of every actor's
// movement; a death by falling copies the victim's history out.
// ---------------------------------------------------------------- vehicles
// Seats, enter/exit, mounted weapons, damage, splatter and respawn; the
// physics and meshes are vehicle.c's. START tap (ACT_USE) enters the nearest
// vehicle with a free seat or leaves the current one; the swap action changes
// seat. No new command bits: drivers steer with the move/turn/pitch bits.
static const char *const veh_names[VEH_TYPES] = { "WARTHOG", "GHOST", "SCORPION", "BANSHEE", "ROCKET WARTHOG", "GUN TURRET", "WARTHOG", "WRAITH" };
// Engine damage = CE damage * 4/3: the soldier has 100 shield + 100 health here,
// the CE MP cyborg 75 + 75 (characters\cyborg\cyborg_mp collision model).
#define ENG_DMG(x) ((x) * 4 / 3)
// Warthog chain gun (vehicles\warthog\warthog gun, bullet): hitscan like the AR;
// 16-24 damage (midpoint 20), error 1.003 deg, autoaim 6 deg, cyborg modifiers 1.0.
static const WeaponDef veh_chaingun = { "CHAIN GUN", 1, 2, 0, 0, 0, 0, ENG_DMG(20), 4, 4, 0, 183, 1092, 56 * 256, P_NONE, SFX_RIFLE,
                                        0, 0, 0, 0, 0, 0, -1, -1, -1, -1 };
// Scorpion secondary trigger (vehicles\scorpion\bullet): 10 damage, error 2 deg, range 40.
static const WeaponDef veh_tankmg = { "TANK MG", 1, 2, 0, 0, 0, 0, ENG_DMG(10), 4, 4, 0, 364, 1092, 40 * 256, P_NONE, SFX_RIFLE,
                                      0, 0, 0, 0, 0, 0, -1, -1, -1, -1 };
// Trigger markers (model 'primary/secondary trigger', Q8 vehicle-local x right, y up, z fwd).
static const s16 mk_ghost[2][3] = { { 48, 18, 241 }, { -48, 18, 241 } }, mk_banshee[2][3] = { { 41, 88, 135 }, { -41, 88, 135 } };
static const s16 mk_banshee2[3] = { 0, 83, 99 }, mk_tank[3] = { 0, 307, 390 };   // (the machine gun is hitscan from the eye)
static const s16 mk_rhog[3] = { 0, 238, 30 }, mk_turret[3][3] = { { -26, 221, 217 }, { 0, 138, 217 }, { 31, 221, 217 } };
static const s16 mk_wraith[3] = { VMORTAR_MUZZLE8 }, pivot_wraith[3]={ VMORTAR_PIVOT8 };
// Object bounding radius (vehicle tags), Q8: the vehicle-vs-vehicle prefilter.
static const s16 veh_bound8[VEH_TYPES] = { 282, 205, 563, 358, 282, 256, 282, 435 };   // wraith: bounding radius 1.7
// Unit 'aiming velocity maximum' (deg/s -> binary angle per tick); the ghost's 0: unlimited.
static const s16 veh_aimrate[VEH_TYPES] = { 1092, 0x7FFF, 546, 1092, 1092, 1092, 1092, 1092 };   // wraith: pi rad/s
EWRAM_BSS volatile u16 dbg_seat;                     // harness only (zero on hardware): seat an actor, see veh_tick's caller
EWRAM_BSS static s8 actor_lastveh[MAX_ACTORS];   // the vehicle each actor last left (splatter exemption, 90 ticks)
EWRAM_BSS static s32 veh_respawn_ticks;                    // variant vehicle respawn time (0: never)

// CE unit_find_nearby_seat (OpenCE units/units.c, restated): a free seat is in reach when the
// rider's bounding-sphere centre is within 1.0 wu of its seat marker or of its entry point;
// seats flagged 'not valid without driver' need a driver. A driver's seat beats the others,
// else the nearer seat wins (the others' distances count 1.5 times against a driver's seat).
// The entry point is the enter animation's first-frame root at the seat (not baked): the
// model's '<seat> enter' marker stands in for it. CE player_examine_nearby_vehicle: only an
// upright hull (up.k > cos(pi/2 - globals 'minimum angle for vehicle flipping' pi/4)) is
// entered, and only by a player slower than 0.1 wu/tick. Returns the vehicle (seat in *seat).
#define VEH_UPRIGHT_K 11585             // cos(pi/4), Q14
static int veh_near(const Actor *a, int *seat) {
    if ((a->vx >> 4) * (a->vx >> 4) + (a->vz >> 4) * (a->vz >> 4) + (a->vy >> 4) * (a->vy >> 4) >= 26 * 26) return -1;   // 0.1 wu/tick
    int best = -1, bs = 0, bdrv = 0; s32 bd = 0;
    s32 cx = x8(a), cy = y8(a) + HEIGHT8 / 2, cz = z8(a);
    for (int i = 0; i < nveh; i++) {
        const Vehicle *v = &veh[i];
        if (!v->alive || v->upend || veh_up_k(v) <= VEH_UPRIGHT_K) continue;
        s32 dx = cx - (v->x >> 4), dz = cz - (v->z >> 4), r = veh_bound8[v->type] + 512;
        if (dx > r || dx < -r || dz > r || dz < -r) continue;
        const VehInfo *I = &veh_info[v->type];
        for (int k = 0; k < I->seats; k++) {
            if (v->seat[k] >= 0 || !(I->anim_seats >> k & 1) || ((I->needs_driver >> k & 1) && v->seat[SEAT_DRIVER] < 0)) continue;
            s32 d = 0x7FFFFFFF;
            for (int m = 0; m < 2; m++) {
                s32 wx, wy, wz;
                veh_local_pos(v, m ? I->enter8[k] : I->seat8[k], &wx, &wy, &wz);
                s32 ex = cx - wx, ey = cy - wy, ez = cz - wz;
                if (ex > 256 || ex < -256 || ey > 256 || ey < -256 || ez > 256 || ez < -256) continue;
                s32 e = ex * ex + ey * ey + ez * ez;
                if (e < d) d = e;
            }
            if (d >= 256 * 256) continue;
            int drv = k == SEAT_DRIVER;
            if (!drv && bdrv) d = d * 9 / 4;
            if (best < 0 || (drv && !bdrv) || ((drv || !bdrv) && d < bd)) { best = i; bs = k; bd = d; bdrv = drv; }
        }
    }
    if (best >= 0 && seat) *seat = bs;
    return best;
}

// CE player_examine_nearby_vehicle: a hull that is not upright, without a driver and not
// already upending is flipped by the action button when the player's bounding sphere meets
// the vehicle's ('bounding radius'; the player's: half the soldier's height here).
static int veh_flippable(const Actor *a) {
    for (int i = 0; i < nveh; i++) {
        const Vehicle *v = &veh[i];
        if (!v->alive || v->upend || v->seat[SEAT_DRIVER] >= 0 || veh_up_k(v) > VEH_UPRIGHT_K) continue;
        s32 dx = x8(a) - (v->x >> 4), dy = y8(a) + HEIGHT8 / 2 - (v->y >> 4), dz = z8(a) - (v->z >> 4), r = veh_bound8[v->type] + HEIGHT8 / 2;
        if (dx > r || dx < -r || dy > r || dy < -r || dz > r || dz < -r) continue;
        if (dx * dx + dy * dy + dz * dz < r * r) return i;
    }
    return -1;
}

static void veh_snap(Actor *a) {
    Vehicle *v = &veh[actor_veh[a - act]];
    veh_seat_pos(v, actor_seat[a - act], &a->x, &a->y, &a->z);
    a->vx = v->vx; a->vy = v->vy; a->vz = v->vz; a->on_ground = 1; a->safe_y = 0; a->walk_phase = 0;
}

static void veh_enter(Actor *a, int vi, int s) {
    Vehicle *v = &veh[vi];
    if (s < 0 || v->seat[s] >= 0) return;
    int ai = a - act;
    v->seat[s] = ai; actor_veh[ai] = vi; actor_seat[ai] = s;
    a->path_len=a->path_pos=0;a->spare=0;
    a->zoom = 0; a->crouch = 0; cancel_reload(a); a->charge = 0;
    veh_snap(a);
    if (LOCAL(a)) { sfx(SFX_PICKUP, 0); message(veh_names[v->type], ""); }
}

static void veh_unseat(Actor *a) {
    int ai = a - act;
    if (actor_veh[ai] < 0) return;
    Vehicle *v = &veh[actor_veh[ai]];
    if (v->seat[actor_seat[ai]] == ai) v->seat[actor_seat[ai]] = -1;
    if (actor_seat[ai] == SEAT_DRIVER) { v->in_fwd = v->in_str = 0; }
    actor_lastveh[ai] = actor_veh[ai];
    actor_veh[ai] = -1;
    a->path_len=a->path_pos=0;a->spare=0;
}

// Step out to the left, else the right, else on top; never into a wall.
static void veh_leave(Actor *a) {
    int ai = a - act;
    if (actor_veh[ai] < 0) return;
    Vehicle *v = &veh[actor_veh[ai]];
    const VehInfo *I = &veh_info[v->type];
    veh_unseat(a);
    s32 sn = fsin(v->yaw), cs = fcos(v->yaw), r = I->radius8 + RADIUS8 + 40;
    V3 c = { v->x >> 4, (v->y >> 4) + 90, v->z >> 4 };
    s32 ox = c.x, oy = (v->y >> 4) + I->height8 + 8, oz = c.z;
    for (int side = -1; side <= 1; side += 2) {
        V3 e = { c.x + ((side * r * cs) >> 14), c.y, c.z - ((side * r * sn) >> 14) };
        s32 fy;
        if (col_los(&c, &e) && col_floor(e.x, c.y, e.z, &fy, 0) && c.y - fy < 300) { ox = e.x; oy = fy + 8; oz = e.z; break; }
    }
    a->x = ox << 4; a->y = oy << 4; a->z = oz << 4;
    a->vx = v->vx; a->vz = v->vz; a->vy = 0; a->on_ground = 0; a->safe_y = 0;
    a->cooldown = 8;
    veh_wait[ai] = 90;                                    // also the splatter exemption (OpenCE physics.c: 90 ticks after exit)
}

static void veh_switch(Actor *a) {
    int ai = a - act;
    Vehicle *v = &veh[actor_veh[ai]];
    int n = veh_info[v->type].seats, s = actor_seat[ai];
    for (int k = 1; k < n; k++) {
        int t = (s + k) % n;
        if (v->seat[t] < 0 && !(s == SEAT_DRIVER && (veh_info[v->type].needs_driver >> t & 1))) {
            v->seat[s] = -1; v->seat[t] = ai; actor_seat[ai] = t;
            if (s == SEAT_DRIVER) v->in_fwd = v->in_str = 0;
            veh_snap(a);
            if (LOCAL(a)) sfx(SFX_MENU_MOVE, 0);
            return;
        }
    }
}

// A direct (non-area) hit on a hull. CE MP vehicles have no body vitality; the
// unit's 'rider damage fraction' of the hit goes to the riders, when the
// collision model takes such damage: 'only damaged by explosives' (Warthog,
// Ghost, Scorpion, turret: bullets and bolts do nothing; explosions reach riders
// as area damage, collision 'passes area damage to children') or 'only damaged
// while occupied' (Banshee: any hit while piloted).
static void veh_hit(Vehicle *v, int attacker, int amount, int smul, int hmul) {
    const VehInfo *I = &veh_info[v->type];
    if (!v->alive || amount <= 0 || (I->dmgflags & VDF_EXPLOSIVES)) return;
    if ((I->dmgflags & VDF_OCCUPIED) && v->seat[SEAT_DRIVER] < 0) return;
    int d = (amount * I->rider_frac8 + 255) >> 8;
    veh_passing = 1;
    for (int s = 0; s < VEH_SEATS; s++) {
        if (v->seat[s] < 0) continue;
        dmg_src(v->x >> 4, (v->y >> 4) + I->height8 / 2, v->z >> 4, DK_PROJ);
        damage(&act[v->seat[s]], attacker, d, smul, hmul, 0);
    }
    veh_passing = 0;
}

// Nearest vehicle along a shot from e by d (Q8) closer than *best_s (Q12 of
// the segment), against the collision spheres; the shooter's own vehicle is skipped.
static int veh_ray(const Actor *a, s32 ex, s32 ey, s32 ez, s32 dx, s32 dy, s32 dz, s32 *best_s) {
    s32 len = dist8(dx, dy, dz);
    if (!len) return -1;
    int hit = -1;
    for (int i = 0; i < nveh; i++) {
        const Vehicle *v = &veh[i];
        if (!v->alive || i == actor_veh[a - act]) continue;
        s32 cx = (v->x >> 4) - ex, cy = (v->y >> 4) - ey, cz = (v->z >> 4) - ez;
        s32 t = (cx * (dx >> 4) + cy * (dy >> 4) + cz * (dz >> 4)) / (len >> 4 ? len >> 4 : 1);   // along the shot, Q8
        if (t < -veh_bound8[v->type] || t > len + veh_bound8[v->type]) continue;
        for (int k = 0; k < veh_nsph[v->type]; k++) {
            s32 sx, sy, sz;
            veh_sphere_world(v, k, &sx, &sy, &sz);
            sx -= ex; sy -= ey; sz -= ez;
            s32 r = veh_sph[v->type][k].r;
            s32 tc = (sx * (dx >> 4) + sy * (dy >> 4) + sz * (dz >> 4)) / (len >> 4 ? len >> 4 : 1);
            if (tc <= 0 || tc > len) continue;
            s32 px = sx - dx * tc / len, py = sy - dy * tc / len, pz = sz - dz * tc / len;
            if (px * px + py * py + pz * pz > r * r) continue;
            s32 s = (s32)(((tc - r > 0 ? tc - r : 0) << 12) / len);
            if (s < *best_s) { *best_s = s; hit = i; }
        }
    }
    return hit;
}

// Vehicle whose collision spheres hold the point (Q8), skipping the owner's own vehicle.
static int veh_point(s32 x, s32 y, s32 z, int owner) {
    for (int i = 0; i < nveh; i++) {
        const Vehicle *v = &veh[i];
        if (!v->alive || (owner < nact && i == actor_veh[owner])) continue;
        s32 bx = x - (v->x >> 4), bz = z - (v->z >> 4), b = veh_bound8[v->type];
        if (bx > b || bx < -b || bz > b || bz < -b) continue;
        for (int k = 0; k < veh_nsph[v->type]; k++) {
            s32 sx, sy, sz;
            veh_sphere_world(v, k, &sx, &sy, &sz);
            s32 r = veh_sph[v->type][k].r, dx = x - sx, dy = y - sy, dz = z - sz;
            if (dx * dx + dy * dy + dz * dz <= r * r) return i;
        }
    }
    return -1;
}

// ---- mounted weapons (vehicle weapon / projectile / damage tags; RESULT2.md)
// Vehicle projectiles: speed (initial velocity, Q12 per tick), flight ticks
// (maximum range / speed; 0 range: the engine's 150), damage, shield and health
// multipliers x4 (damage 'cyborg energy shield' / 'cyborg armor'), blast radius.
typedef struct { s32 speed; u16 life; s16 dmg; u8 smul, hmul; s16 radius8; } VProj;
static const VProj vproj[5] = {
    { 6827,  42, ENG_DMG(12), 8, 2, 0 },               // P_VBOLT: ghost/banshee bolt 1.6667 wu/tick, 50/70 range, 10-14, x2.0 / x0.5
    { 8192, 150, ENG_DMG(20), 6, 6, 0 },               // P_TBOLT: mp gun turret 2.0 wu/tick, 15-20, x1.5 / x1.5
    { 13653, 150, ENG_DMG(351), 4, 4, 832 },           // P_SHELL: tank shell 3.3333 wu/tick, 351 at the core, radius 3.25
    { 2731, 150, ENG_DMG(75), 4, 4, 512 },             // P_VFUELROD: mp_banshee fuel rod 0.6667 wu/tick, gravity 0.6, 75, radius 2.0
    { VMORTAR_SPEED12, VMORTAR_LIFE, VMORTAR_DAMAGE_HI, 4, 4, VMORTAR_RADIUS8 }, // owned a50 mortar contract
};

// Source attachment particles, emitted at its authored interval. The fixed FX
// pool limits smoke/trail counts to one sample of each source particle type per
// event (the source asks for 2..4 smoke and 5..6 trail particles). The visible
// blue head and ribbon are reconstructed from these source particle plates.
static void mortar_particles(const Proj *p) {
    s32 speed=(s32)isqrt((u32)(p->vx*p->vx+p->vy*p->vy+p->vz*p->vz));
    for (int kind=1;kind<=3;kind++) {
        Fx *f=spawn_fx(p->x>>4,p->y>>4,p->z>>4,FX_MORTAR_CHARGE+kind-1);
        if (f && speed) {
            s32 velocity=vehicle_fx_params[kind][4];
            // Source non-attached particles inherit the emitter velocity.
            f->vx=p->vx+p->vx*velocity*16/speed;
            f->vy=p->vy+p->vy*velocity*16/speed;
            f->vz=p->vz+p->vz*velocity*16/speed;
        }
    }
}

static void vehicle_flash(Vehicle *v,int barrel) {
    s32 x,y,z;
    veh_local_pos(v,v->type==VT_GHOST ? mk_ghost[barrel] : mk_banshee[barrel],&x,&y,&z);
    Fx *f=spawn_fx(x,y,z,FX_VEHICLE_FLASH);
    if (f) {f->vx=v-veh;f->vy=barrel;}
}

// Returns 1 for a source vehicle effect, including its final/dead tick. The
// generic effects retain their original cadence and stationary coordinates.
static int tick_vehicle_fx(Fx *f) {
    int kind=f->type==FX_VEHICLE_FLASH ? 0 : f->type-FX_MORTAR_CHARGE+1;
    if (f->type!=FX_VEHICLE_FLASH && (kind<1 || kind>5)) return 0;
    const short *params=vehicle_fx_params[kind];
    if (kind) {
        const int *motion=vehicle_fx_motion[kind];
        int medium=in_water(f->x,f->y,f->z) ? 2 : 0;
        // Source point physics: buoyancy, then drag toward still medium. Keep
        // fractional Q12 vertical acceleration in the otherwise unused frame
        // byte; animation frames are sampled from age at draw time.
        int gravity=f->frame+motion[medium];
        f->vy+=gravity>>4;f->frame=gravity&15;
        s32 drag=motion[medium+1];
        if (kind==3) drag=drag*params[2]/(params[2]+2*f->timer); // source radius animation 1 -> 3
        s32 keep=65536-drag;
        s32 vx=f->vx*keep,vy=f->vy*keep,vz=f->vz*keep;
        f->vx=(vx+(vx<0?-32768:32768))/65536;
        f->vy=(vy+(vy<0?-32768:32768))/65536;
        f->vz=(vz+(vz<0?-32768:32768))/65536;
    }
    s32 x=f->x+(f->vx+(f->vx<0?-8:8))/16;
    s32 y=f->y+(f->vy+(f->vy<0?-8:8))/16;
    s32 z=f->z+(f->vz+(f->vz<0?-8:8))/16;
    if (!kind) {
        int vi=f->vx,barrel=f->vy;
        if (vi<0 || vi>=nveh || !veh[vi].alive || barrel<0 || barrel>1) {f->active=0;return 1;}
        const Vehicle *v=&veh[vi];
        veh_local_pos(v,v->type==VT_GHOST ? mk_ghost[barrel] : mk_banshee[barrel],&x,&y,&z);
    }
    if (x<-32768 || x>32767 || y<-32768 || y>32767 || z<-32768 || z>32767) {f->active=0;return 1;}
    f->x=x;f->y=y;f->z=z;
    if (++f->timer>=params[2]) f->active=0;
    return 1;
}

static int flame_state(int system,int age) {
    const u16 *p=&flame_params[system*6*FLAME_STATE_FIELDS];int state=0;
    while (state<5 && age>=p[state*FLAME_STATE_FIELDS]) state++;
    return state;
}

// Visual-only source particles. Their full state lifetime is independent of
// damaging projectiles, ammo and lockstep RNG. Count LOD fits the existing pool:
// local primary 1/8 source emissions (max8), world primary 1/64 (max2/actor).
static void emit_flame_fx(void) {
    for (int owner=0;owner<nact;owner++) {
        const Actor *a=&act[owner];
        if (!a->alive || !a->flaming || !a->charge || a->weapon[a->cur]!=W_FLAME) continue;
        int system=owner==local_player ? 0 : 1,divisor=system ? FLAME_WORLD_EMIT_DIV : FLAME_FP_EMIT_DIV;
        u32 rate=flame_emit_rate[system],denominator=30*divisor;
        if (tick*rate/denominator==(tick-1)*rate/denominator) continue;
        int count=0;
        for (int i=0;i<MAX_FX;i++) if (fx[i].active &&
            (fx[i].type==FX_FLAME_FP || fx[i].type==FX_FLAME_WORLD) && fx[i].frame==owner) count++;
        if (count>=(system ? FLAME_WORLD_CAP : FLAME_FP_CAP)) continue;
        s32 sn=fsin(a->yaw),cs=fcos(a->yaw),sp=fsin(a->pitch),cp=fcos(a->pitch);
        s32 right=system ? 0 : flame_nozzle_offset[0];
        s32 up=system ? -20 : flame_nozzle_offset[1]-20;
        s32 forward=system ? 40 : flame_nozzle_offset[2]+40;
        s32 front=(forward*cp-up*sp)>>14,vertical=(forward*sp+up*cp)>>14;
        V3 eye={x8(a),y8(a)+EYE8,z8(a)};
        V3 nozzle={eye.x+((sn*front+cs*right)>>14),eye.y+vertical,
                   eye.z+((cs*front-sn*right)>>14)},hit,normal;
        if (col_ray(&eye,&nozzle,&hit,&normal)) continue;
        Fx *f=spawn_fx(nozzle.x,nozzle.y,nozzle.z,system ? FX_FLAME_WORLD : FX_FLAME_FP);
        if (!f) continue;
        s32 speed=system ? flame_visual_speed[1] : 560,horizontal=(speed*cp)>>14;
        s32 jyaw=a->yaw + (s32)((((tick*73 + owner*31) & 31) - 16) * 18);
        s32 jsn=fsin(jyaw),jcs=fcos(jyaw);
        f->vx=(horizontal*jsn)>>14;f->vy=((speed*sp)>>14) + (((tick*19) & 15) - 6);f->vz=(horizontal*jcs)>>14;
        f->frame=owner;
    }
}

static int tick_flame_fx(Fx *f) {
    if (f->type!=FX_FLAME_FP && f->type!=FX_FLAME_WORLD) return 0;
    int system=f->type==FX_FLAME_WORLD,state=flame_state(system,f->timer);
    int medium=in_water(f->x,f->y,f->z);
    // All selected source point-physics states explicitly disable gravity.
    s32 keep=65536-flame_visual_drag[(system*6+state)*2+(medium ? 1 : 0)];
    f->vx=(f->vx*keep)>>16;f->vy=(f->vy*keep)>>16;f->vz=(f->vz*keep)>>16;
    V3 from={f->x,f->y,f->z},to={f->x+f->vx/16,f->y+f->vy/16,f->z+f->vz/16},hit,normal;
    // Both primary source systems die on structure contact. This is visual
    // point collision; the independent damage projectile remains unchanged.
    if (col_ray(&from,&to,&hit,&normal) || to.x<-32768 || to.x>32767 ||
        to.y<-32768 || to.y>32767 || to.z<-32768 || to.z>32767) {f->active=0;return 1;}
    f->x=to.x;f->y=to.y;f->z=to.z;
    if (++f->timer>=flame_params[(system*6+5)*FLAME_STATE_FIELDS]) f->active=0;
    return 1;
}

// Integer square root for the ballistic discriminant (Q48). Used only when a
// mortar fires; the simulation keeps its ordinary 32-bit square root elsewhere.
static u32 mortar_sqrt64(unsigned long long value) {
    unsigned long long root=0,bit=1ULL<<62;
    while (bit>value) bit>>=2;
    while (bit) {
        if (value>=root+bit) {value-=root+bit;root=(root>>1)+bit;}
        else root>>=1;
        bit>>=2;
    }
    return (u32)root;
}

// Restatement of the source ballistic aiming contract. Coordinates and output
// velocity are Q12; flight time is Q8. Beyond the source speed's reachable
// range, choose the minimum-speed solution's direction, then retain the tag's
// actual initial speed: weapon_aim does not pass a forced projectile velocity.
static void mortar_ballistic(Proj *p, const V3 *target8, s32 gravity, int lob) {
    s32 dx=target8->x*16-p->x,dy=target8->y*16-p->y,dz=target8->z*16-p->z;
    unsigned long long c=(long long)dx*dx+(long long)dy*dy+(long long)dz*dz;
    if (!c || gravity<=0) return;
    long long b=(long long)VMORTAR_SPEED12*VMORTAR_SPEED12-(long long)gravity*dy;
    long long discriminant=b*b-(long long)gravity*gravity*(long long)c;
    unsigned long long time2;
    if (b>0 && discriminant>=0) {
        u32 root=mortar_sqrt64(discriminant);
        time2=lob ? (2ULL*(b+root)*65536)/(gravity*gravity) : (2ULL*c*65536)/(b+root);
    } else time2=(2ULL*mortar_sqrt64(c)*65536)/gravity;
    u32 time=mortar_sqrt64(time2);
    if (!time) return;
    s32 vx=(long long)dx*256/time,vz=(long long)dz*256/time;
    s32 vy=(long long)dy*256/time+(long long)gravity*time/512;
    u32 speed=mortar_sqrt64((long long)vx*vx+(long long)vy*vy+(long long)vz*vz);
    if (!speed) return;
    p->vx=(long long)vx*VMORTAR_SPEED12/speed;
    p->vy=(long long)vy*VMORTAR_SPEED12/speed;
    p->vz=(long long)vz*VMORTAR_SPEED12/speed;
}

#define VEH_CAMERA_FOCAL 86
#define VEH_CHASE_OFFSET -10
static s16 veh_chase_pitch(s32 slope) {
    return VEH_CHASE_OFFSET+((VEH_CAMERA_FOCAL*slope)>>12);
}

static void mortar_aim(Actor *a, Vehicle *v, Proj *p, u16 yaw, s32 slope, int target) {
    V3 origin={x8(a),y8(a)+EYE8,z8(a)},end,hit,normal;
    if (human_aim(a)) {
        // Match the mounted chase camera's reticle ray, including its existing
        // downward screen offset. This is a simulation calculation, independent
        // of render cadence and the last frame's global camera state.
        const VehInfo *info=&veh_info[v->type];
        s32 sn=fsin(yaw),cs=fcos(yaw),back=info->radius8*2+300;
        V3 anchor={v->x>>4,(v->y>>4)+info->height8/2+40,v->z>>4};
        origin=(V3){anchor.x-((sn*back)>>14),(v->y>>4)+info->height8+150,anchor.z-((cs*back)>>14)};
        if (col_ray(&anchor,&origin,&hit,&normal)) origin=(V3){hit.x+((normal.x*24)>>12),hit.y+((normal.y*24)>>12),hit.z+((normal.z*24)>>12)};
        slope=veh_chase_pitch(slope)*4096/VEH_CAMERA_FOCAL;
    }
    end=(V3){origin.x+((fsin(yaw)*VMORTAR_RANGE8)>>14),origin.y+(s32)(((long long)slope*VMORTAR_RANGE8)>>12),origin.z+((fcos(yaw)*VMORTAR_RANGE8)>>14)};
    if (target>=0 && (!human_aim(a) || a->auto_pitch)) end=(V3){x8(&act[target]),y8(&act[target])+100,z8(&act[target])};
    if (col_ray(&origin,&end,&hit,&normal)) end=hit;
    s32 dx=end.x-(p->x>>4),dz=end.z-(p->z>>4);
    int lob=(long long)dx*dx+(long long)dz*dz>(long long)VMORTAR_SUPER_RANGE8*VMORTAR_SUPER_RANGE8;
    mortar_ballistic(p,&end,in_water(p->x>>4,p->y>>4,p->z>>4) ? VMORTAR_WATER_GRAVITY12 : VMORTAR_GRAVITY12,lob);
}

static void veh_proj(Actor *a, Vehicle *v, int type, const s16 *mk, int on_turret, u16 yaw, s32 slope, int life, int aim_target) {
    for (int i = 0; i < MAX_PROJ; i++) if (proj[i].type == P_NONE) {
        Proj *p = &proj[i];
        const VProj *d = &vproj[type - P_VBOLT];
        s16 local[3] = { mk[0], mk[1], mk[2] };
        if (on_turret) {
            s32 sn=fsin(v->turret),cs=fcos(v->turret);
            s32 px=v->type==VT_WRAITH ? pivot_wraith[0] : 0,pz=v->type==VT_WRAITH ? pivot_wraith[2] : 0;
            local[0]=px+(((mk[0]-px)*cs+(mk[2]-pz)*sn)>>14);
            local[2]=pz+(((mk[2]-pz)*cs-(mk[0]-px)*sn)>>14);
        }
        s32 x,y,z;
        veh_local_pos(v,local,&x,&y,&z);
        p->x=x<<4;p->y=y<<4;p->z=z<<4;
        p->vx = (fsin(yaw) * d->speed) >> 14; p->vz = (fcos(yaw) * d->speed) >> 14;
        p->vy = (slope * (d->speed >> 4)) >> 8;
        p->type = type; p->owner = a - act; p->target = 255; p->bounces = 0;   // bounces: age (draw)
        p->life = life ? life : d->life;
        if (type==P_MORTAR) {
            if (VMORTAR_BALLISTIC) mortar_aim(a,v,p,yaw,slope,aim_target);
            mortar_particles(p);
        }
        return;
    }
}

// A vehicle projectile ends at x, y, z (victim: the actor it hit, or -1).
static void veh_proj_end(Proj *p, s32 x, s32 y, s32 z, int victim) {
    const VProj *d = &vproj[p->type - P_VBOLT];
    if (d->radius8) {
        if (p->type == P_MORTAR) {
            // a50 explosion damage: mean upper 100, lower 50, outer radius 2.5.
            // The separate source shock wave has zero damage; do not add a second blast.
            next_splash_fx = FX_MORTAR_BLAST; next_splash_ev = EV_VEHICLE_WRAITH_EXPLODE_0;
            next_splash_icon = ICON_KILL_EXPLOSION;
            splash_ex(x,y,z,p->owner,VMORTAR_DAMAGE_HI,VMORTAR_DAMAGE_LO,VMORTAR_CORE8,VMORTAR_RADIUS8);
            spawn_fx(x,y,z,FX_MORTAR_RING);
            p->type=P_NONE;
            return;
        }
        if (p->type == P_SHELL) { next_splash_fx = FX_FRAGEXP; next_splash_ev = EV_EXPLODE_FRAG; }   // shell explosion: frag grenade parts/sound
        else { next_splash_fx = FX_FREXPLODE; next_splash_ev = ev_or(EV_EXPLODE_FUEL_ROD, EV_EXPLODE_PLASMA); }
        next_splash_icon = ICON_KILL_EXPLOSION;
        splash(x, y, z, p->owner, d->dmg, d->radius8);
        next_splash_fx = FX_EXPLODE;
    } else if (victim >= 0) {
        Actor *t = &act[victim];
        dmg_src(x, y, z, DK_PROJ);
        damage(t, p->owner, d->dmg, d->smul, d->hmul, 0);
        spawn_fx(x, y, z, t->shield > 0 ? FX_SHIELD : FX_SPARK);
    } else {
        spawn_fx(x, y, z, FX_SPARK);
        sfx_event(EV_IMPACT_PLASMA, player_dist8(x, y, z), 1);
    }
    p->type = P_NONE;
}

// One tick of a vehicle projectile after its wall test: the swept segment a-b
// against the actors (vertical cylinders) and the vehicle hulls.
static void veh_proj_tick(Proj *p, const V3 *a, const V3 *b) {
    if (p->bounces < 255) p->bounces++;
    if (p->type==P_MORTAR) {
        int age=VMORTAR_LIFE-p->life;
        if ((age*VMORTAR_EMIT_Q16>>16)!=((age-1)*VMORTAR_EMIT_Q16>>16)) mortar_particles(p);
    }
    s32 dx = b->x - a->x, dz = b->z - a->z, dd = dx * dx + dz * dz;
    int ov = p->owner < nact ? actor_veh[p->owner] : -1;
    for (int j = 0; j < nact; j++) {
        Actor *v = &act[j];
        if (j == p->owner || !v->alive || (ov >= 0 && actor_veh[j] == ov)) continue;
        if (actor_veh[j] >= 0 && (veh_info[veh[actor_veh[j]].type].hidden >> actor_seat[j] & 1)) continue;   // inside a hull: the hull test
        s32 rx = x8(v) - a->x, rz = z8(v) - a->z;
        s32 t = dd ? ((rx * dx + rz * dz) << 4) / (dd >> 8 ? dd >> 8 : 1) : 0;   // Q12 along a-b
        t = t < 0 ? 0 : t > 4096 ? 4096 : t;
        s32 px = a->x + ((dx * t) >> 12) - x8(v), pz = a->z + ((dz * t) >> 12) - z8(v);
        s32 radius=RADIUS8+(p->type==P_MORTAR ? VMORTAR_COLLISION8 : 16);
        if (px * px + pz * pz > radius * radius) continue;
        s32 py = a->y + (((b->y - a->y) * t) >> 12) - y8(v);
        s32 pad=p->type==P_MORTAR ? VMORTAR_COLLISION8 : 10;
        if (py < -pad || py > HEIGHT8 + pad) continue;
        veh_proj_end(p, a->x + ((dx * t) >> 12), a->y + (((b->y - a->y) * t) >> 12), a->z + ((dz * t) >> 12), j);
        return;
    }
    s32 mx = (a->x + b->x) >> 1, my = (a->y + b->y) >> 1, mz = (a->z + b->z) >> 1;
    int vi = veh_point(mx, my, mz, p->owner);
    if (vi < 0) vi = veh_point(b->x, b->y, b->z, p->owner);
    if (vi >= 0) {
        const VProj *d = &vproj[p->type - P_VBOLT];
        if (!d->radius8) veh_hit(&veh[vi], p->owner, d->dmg, d->smul, d->hmul);
        veh_proj_end(p, b->x, b->y, b->z, -1);
    }
}

// Quarter ticks between rounds, rising from t0 to t1 over the trigger's
// acceleration ticks of held fire (spin, Q8 of the way).
static s32 veh_period4(Vehicle *v, int held, int t0, int t1, int acc, int dec) {
    s32 s = v->spin;
    s = held ? s + (acc ? 255 / acc + 1 : 255) : s - (dec ? 255 / dec + 1 : 255);
    v->spin = s < 0 ? 0 : s > 255 ? 255 : s;
    return v->spin==255 ? t1 : t0 - (((t0 - t1) * v->spin) >> 8);
}

// Mounted weapons. Primary trigger: fire; secondary trigger (Scorpion machine
// gun, Banshee fuel rod): the grenade button, CE's secondary-trigger input.
static void veh_fire(Actor *a, Vehicle *v, const Cmd *c) {
    s32 slope; u16 yaw;
    s32 pd = player_dist8(x8(a), y8(a), z8(a));
    int t = v->type, shot = 0;
    if (VT_IS_HOG(t)) {                                   // 8 -> 15 rounds/s over 1 s (decel 4 s)
        s32 per = veh_period4(v,c->fire,VWARTHOG_REFIRE_MIN4,VWARTHOG_REFIRE_MAX4,VWARTHOG_ACCEL_TICKS,VWARTHOG_DECEL_TICKS);
        if (c->fire && v->cooldown <= 0) { fire_hitscan(a, &veh_chaingun); v->cooldown += per; sfx_event(EV_VEHICLE_WARTHOG_FIRE_0, pd, 2); shot = 1; }
    } else if (t == VT_GHOST || t == VT_BANSHEE) {        // 5 -> 6 rounds/s over 1 s, alternating barrels
        s32 per = veh_period4(v,c->fire,VGHOST_REFIRE_MIN4,VGHOST_REFIRE_MAX4,VGHOST_ACCEL_TICKS,VGHOST_DECEL_TICKS);
        if (c->fire && v->cooldown <= 0) {
            aim_shot(a, 910, 35 * 256, 0, 1, &yaw, &slope);   // autoaim 5.0 deg
            veh_proj(a, v, P_VBOLT, t == VT_GHOST ? mk_ghost[v->alt] : mk_banshee[v->alt], 0, yaw, slope, t == VT_GHOST ? 30 : 42, -1);
            vehicle_flash(v,v->alt);
            v->alt ^= 1; v->cooldown += per; sfx_event(t == VT_GHOST ? EV_VEHICLE_GHOST_FIRE_0 : EV_VEHICLE_BANSHEE_FIRE_0, pd, 2); shot = 1;
        }
        if (t == VT_BANSHEE && c->grenade && v->cooldown2 <= 0) {   // fuel rod: every round chambered, 4 s
            aim_shot(a, 910, 35 * 256, 0, 1, &yaw, &slope);
            veh_proj(a, v, P_VFUELROD, mk_banshee2, 0, yaw, slope, 0, -1);
            v->cooldown2 = 120; sfx_event(EV_VEHICLE_BANSHEE_FIRE_1, pd, 2); shot = 1;
        }
    } else if (t == VT_SCORPION) {
        if (c->fire_hit && v->cooldown <= 0) {           // cannon: every round chambered, 4 s
            aim_shot(a, 1092, 35 * 256, 0, 1, &yaw, &slope);
            veh_proj(a, v, P_SHELL, mk_tank, 1, yaw, slope, 0, -1);
            v->cooldown = 120 * 4; sfx_event(EV_VEHICLE_SCORPION_FIRE_0, pd, 3); shot = 2;
        }
        if (c->grenade && v->cooldown2 <= 0) {           // machine gun, 15 rounds/s
            fire_hitscan(a, &veh_tankmg); v->cooldown2 = VTANKMG_REFIRE; sfx_event(EV_VEHICLE_SCORPION_FIRE_1, pd, 2); shot = 1;
        }
    } else if (t == VT_RWARTHOG) {                        // 1.2 rounds/s, 3 loaded, then 4 s chamber
        if (c->fire && v->cooldown <= 0) {
            aim_shot(a, 183, 25 * 256, 0, 1, &yaw, &slope);
            u16 sy = a->yaw; a->yaw = yaw;                // the infantry rocket (same projectile tag), from the launcher
            s32 ox = a->x, oy = a->y, oz = a->z, sn = fsin(v->yaw + v->turret), cs = fcos(v->yaw + v->turret);
            a->x = v->x + (((mk_rhog[2] * sn) >> 14) << 4); a->z = v->z + (((mk_rhog[2] * cs) >> 14) << 4); a->y = v->y + ((mk_rhog[1] - (EYE8 - 20)) << 4);
            fire_projectile_yaw(a, P_ROCKET, 2000, slope, yaw);
            a->x = ox; a->y = oy; a->z = oz; a->yaw = sy;
            if (++v->loaded >= 3) { v->loaded = 0; v->cooldown = 120 * 4; } else v->cooldown = 25 * 4;
            sfx_event(EV_VEHICLE_RWARTHOG_FIRE_0, pd, 3); shot = 2;
        }
    } else if (t == VT_TURRET) {                          // 4 rounds/s, three barrels
        if (c->fire && v->cooldown <= 0) {
            aim_shot(a, 183, 35 * 256, 0, 1, &yaw, &slope);
            veh_proj(a, v, P_TBOLT, mk_turret[v->alt], 1, yaw, slope, 0, -1);
            v->alt = v->alt == 2 ? 0 : v->alt + 1; v->cooldown += 30; sfx_event(EV_VEHICLE_TURRET_FIRE_0, pd, 2); shot = 1;
        }
    } else if (t == VT_WRAITH) {                          // a50 trigger: .5 rounds/s, no magazine
        if (c->fire && v->cooldown <= 0) {
            int target=aim_shot(a,VMORTAR_AUTOAIM,VMORTAR_RANGE8,0,1,&yaw,&slope);
            veh_proj(a,v,P_MORTAR,mk_wraith,1,yaw,slope,0,target);
            v->cooldown=VMORTAR_REFIRE4;
            sfx_event(EV_VEHICLE_WRAITH_FIRE_GROUP,pd,3);
            shot=2;
        }
    }
    if (!shot) return;
    a->fire_anim = 3;
    shot_visual(a, 2);
    if (LOCAL(a)) rumble_pulse(shot == 2 ? 8 : 1);
}

// A seated actor: aim, and the driver's input for the physics tick.
static void ride_actor(Actor *a, const Cmd *c) {
    int ai = a - act;
    Vehicle *v = &veh[actor_veh[ai]];
    a->yaw += c->turn;
    s32 pt = a->pitch + c->pitch_d;
    a->pitch = pt > PITCH_MAX ? PITCH_MAX : pt < -PITCH_MAX ? -PITCH_MAX : pt;
    if (actor_seat[ai] == SEAT_DRIVER) {
        v->in_fwd = c->forward; v->in_str = c->strafe; v->in_yaw = a->yaw; v->in_pitch = a->pitch;
    }
    if (actor_seat[ai] == veh_info[v->type].gun_seat) {
        s16 d = (s16)(a->yaw - v->yaw - v->turret), r = veh_aimrate[v->type];
        v->turret += d > r ? r : d < -r ? -r : d;
    }
    veh_snap(a);
}

// Conservative bounds of the source collision spheres. Their world transform
// rotates x/z only; |x|+|z| bounds either rotated component at every source yaw.
// The extra Q8 unit covers negative fixed-point rounding. Build once per match,
// then reject actors outside the whole hull before transforming every sphere.
EWRAM_BSS static s16 veh_actor_bound[VEH_TYPES][3]; // horizontal radius, lowest y, highest y
EWRAM_BSS volatile u16 dbg_veh_touch_off; // bit0: bounds off, bit1: squared rejection off (A/B only)
EWRAM_BSS volatile u32 dbg_veh_touch[3]; // queries, whole-hull rejections, sphere square roots
static void veh_actor_bounds_init(void) {
    for (int type=0;type<VEH_TYPES;type++) {
        s32 radius=0,lo=32767,hi=-32768;
        for (int k=0;k<veh_nsph[type];k++) {
            const VehSphere *s=&veh_sph[type][k];
            s32 x=s->x<0 ? -s->x : s->x,z=s->z<0 ? -s->z : s->z;
            s32 r=x+z+s->r+1;
            if (r>radius) radius=r;
            if (s->y-s->r<lo) lo=s->y-s->r;
            if (s->y+s->r>hi) hi=s->y+s->r;
        }
        // A future source with larger coordinates falls back to the unchanged
        // narrow phase instead of truncating a bound and dropping a contact.
        if (radius>32767 || lo<-32768 || hi>32767) radius=0;
        veh_actor_bound[type][0]=radius;
        veh_actor_bound[type][1]=lo;veh_actor_bound[type][2]=hi;
    }
}

// Hull contact with an on-foot actor: the deepest collision sphere overlap, or 0.
static s32 veh_touch(const Vehicle *v, const Actor *t, s32 *nx, s32 *nz) {
    dbg_veh_touch[0]++;
    if (!(dbg_veh_touch_off&1)) {
        const s16 *bounds=veh_actor_bound[v->type];
        s32 dx=x8(t)-(v->x>>4),dz=z8(t)-(v->z>>4),y=y8(t)-(v->y>>4),r=bounds[0]+RADIUS8;
        if (bounds[0] && (dx>r || dx<-r || dz>r || dz<-r || y>bounds[2]+48 || y+HEIGHT8<bounds[1])) {
            dbg_veh_touch[1]++;return 0;
        }
    }
    s32 best = 0;
    for (int k = 0; k < veh_nsph[v->type]; k++) {
        s32 sx, sy, sz;
        veh_sphere_world(v, k, &sx, &sy, &sz);
        s32 r = veh_sph[v->type][k].r;
        if (y8(t) > sy + r + 48 || y8(t) + HEIGHT8 < sy - r) continue;
        s32 dx = x8(t) - sx, dz = z8(t) - sz, rr = r + RADIUS8;
        if (dx > rr || dx < -rr || dz > rr || dz < -rr) continue;
        u32 squared=(u32)(dx*dx+dz*dz);
        s32 limit=rr-best;
        // floor(sqrt(d2)) cannot improve the deepest overlap when d2 >=
        // (R-best)^2. Equal contacts retain the original first-sphere tie.
        if (!(dbg_veh_touch_off&2) && (limit<=0 || squared>=(u32)limit*limit)) continue;
        dbg_veh_touch[2]++;
        s32 l = (s32)isqrt(squared);
        if (l >= rr || rr - l <= best) continue;
        best = rr - l;
        if (l) { *nx = (dx << 12) / l; *nz = (dz << 12) / l; } else { *nx = fsin(v->yaw) >> 2; *nz = fcos(v->yaw) >> 2; }
    }
    return best;
}

// After the actors: physics, vehicle-vehicle and actor-hull contacts, splatter
// (OpenCE physics.c, restated: a vehicle that runs into a biped faster than
// 0.0667 wu/tick, or 0.0333 wu/tick relative to it, deals the globals' 'vehicle
// collision' damage, 1000: a kill, credited to the driver; its last rider is
// exempt for 90 ticks after leaving), riders follow, idle return.
EWRAM_BSS volatile u16 dbg_veh_sphere_off; // bit 0: transforms uncached; any nonzero: negative memo/squared guard off
EWRAM_BSS volatile u32 dbg_veh_phases[3]; // physics, hull pairs, riders/bipeds
EWRAM_BSS volatile u32 dbg_veh_spheres[2]; // world transforms, cached lookups
EWRAM_BSS volatile u16 dbg_veh_pairbounds_off; // A/B: disable the exact source-sphere whole-hull bound
EWRAM_BSS volatile u32 dbg_veh_pairbounds[3]; // eligible queries, disjoint hull rejections, prepare cycles
extern volatile u32 dbg_veh_pairmemo[2];
extern u16 nav_open[];

// Pathfinding and vehicle-world collision have returned before this phase.
// Reuse at most3840 bytes of their6KB scratch for source-sphere relative AABBs
// and centers (384+3456), then
// stop reading it before riders/projectile collision/pathfinding can run.
// Sphere transforms use yaw only. Pair contacts translate a hull but never
// rotate/change its type, so relative bounds remain valid after every push.
#define VEH_PAIR_BOUNDS_U16 (VEH_MAX*6)
#define VEH_PAIR_SPHERE_CAP 18
#define VEH_PAIR_CACHE_U16 (VEH_PAIR_BOUNDS_U16+VEH_MAX*VEH_PAIR_SPHERE_CAP*3)
#define VEH_PAIR_SCRATCH_U16 ((MAP_MAX_NAV_NODES>MAP_MAX_CLUSTERS) ? MAP_MAX_NAV_NODES : MAP_MAX_CLUSTERS)
__attribute__((target("arm"),noinline)) static u32 veh_pair_bounds_prepare(int i,s16 *bounds,u32 *centers_valid);
static u32 veh_pair_bounds_prepare(int i,s16 *bounds,u32 *centers_valid) {
    // Single-map installers can have smaller maximum graphs than the all-map
    // ROM. Never enlarge their allocation or use more scratch than they own.
    if (VEH_PAIR_SCRATCH_U16<VEH_PAIR_BOUNDS_U16) return 0;
    u32 started=timer_cycles();
    const int center_room=VEH_PAIR_SCRATCH_U16>=VEH_PAIR_CACHE_U16;
    u32 valid=0;
    if (veh[i].alive && veh_nsph[veh[i].type]) {
        const Vehicle *v=&veh[i];
        s32 sn=fsin(v->yaw),cs=fcos(v->yaw),lx=0x7FFFFFFF,ly=0x7FFFFFFF,lz=0x7FFFFFFF,hx=-0x7FFFFFFF,hy=-0x7FFFFFFF,hz=-0x7FFFFFFF;
        int center_fit=center_room && veh_nsph[v->type]<=VEH_PAIR_SPHERE_CAP;
        for (int k=0;k<veh_nsph[v->type];k++) {
            const VehSphere *s=&veh_sph[v->type][k];
            s32 x=(s->x*cs+s->z*sn)>>14,y=s->y,z=(s->z*cs-s->x*sn)>>14,r=s->r;
            if (x-r<lx) lx=x-r;
            if (x+r>hx) hx=x+r;
            if (y-r<ly) ly=y-r;
            if (y+r>hy) hy=y+r;
            if (z-r<lz) lz=z-r;
            if (z+r>hz) hz=z+r;
            if (x<-32768 || x>32767 || y<-32768 || y>32767 || z<-32768 || z>32767) center_fit=0;
            if (center_fit) {
                s16 *out=&bounds[VEH_PAIR_BOUNDS_U16+(i*VEH_PAIR_SPHERE_CAP+k)*3];
                out[0]=x;out[1]=y;out[2]=z;
            }
        }
        if (lx>=-32768 && hx<=32767 && ly>=-32768 && hy<=32767 && lz>=-32768 && hz<=32767) {
            s16 *out=&bounds[i*6];
            out[0]=lx;out[1]=hx;out[2]=ly;out[3]=hy;out[4]=lz;out[5]=hz;
            valid|=1u<<i;
        }
        if (center_fit) {*centers_valid|=1u<<i;dbg_veh_spheres[0]+=veh_nsph[v->type];}
    }
    dbg_veh_pairbounds[2]+=timer_cycles()-started;
    return valid;
}
static int veh_pair_bounds_clear(int first,int second,const s16 *bounds) {
    const Vehicle *v=&veh[first],*w=&veh[second];
    const s16 *a=&bounds[first*6],*b=&bounds[second*6];
    s32 delta[3]={(w->x>>4)-(v->x>>4),(w->y>>4)-(v->y>>4),(w->z>>4)-(v->z>>4)};
    for (int axis=0;axis<3;axis++)
        if (a[axis*2+1]<delta[axis]+b[axis*2] || delta[axis]+b[axis*2+1]<a[axis*2]) return 1;
    return 0;
}
// Exact source-order narrow phase in ROM ARM, retaining the original
// deepest-contact tie, integer math, debug switches and counter updates.
__attribute__((target("arm"),noinline)) static s32 veh_pair_contact(const Vehicle *v,const Vehicle *w,int i,int j,const s16 *pair_bounds,u32 pair_bounds_valid,u32 pair_centers_valid,s32 *out_nx,s32 *out_nz);
static s32 veh_pair_contact(const Vehicle *v,const Vehicle *w,int i,int j,const s16 *pair_bounds,u32 pair_bounds_valid,u32 pair_centers_valid,s32 *out_nx,s32 *out_nz) {
    int first_type=v->type,second_type=w->type,first_count=veh_nsph[first_type];
    const VehSphere *first_spheres=veh_sph[first_type],*second_spheres=veh_sph[second_type];
    int bounds_ok=(pair_bounds_valid>>j)&1;
    s32 wx0=0,wx1=0,wy0=0,wy1=0,wz0=0,wz1=0;
    if (bounds_ok) {
        const s16 *b=&pair_bounds[j*6];
        s32 x=w->x>>4,y=w->y>>4,z=w->z>>4;
        wx0=x+b[0];wx1=x+b[1];wy0=y+b[2];wy1=y+b[3];wz0=z+b[4];wz1=z+b[5];
    }
    // Neither hull moves during the narrow phase. Transform each of
    // the second hull's sphere centers once, rather than once for
    // every sphere of the first hull. Oversized future source models
    // retain the original uncached path; no collision shape is dropped.
    V3 centers[18];
    int count=veh_nsph[second_type], cached=!(dbg_veh_sphere_off&1) && count<=18;
    if (cached) {
        if (pair_centers_valid&(1u<<j)) {
            const s16 *offset=&pair_bounds[VEH_PAIR_BOUNDS_U16+j*VEH_PAIR_SPHERE_CAP*3];
            for (int c=0;c<count;c++) centers[c]=(V3){(w->x>>4)+offset[c*3],(w->y>>4)+offset[c*3+1],(w->z>>4)+offset[c*3+2]};
            dbg_veh_spheres[1]+=count;
        } else {
            for (int c=0;c<count;c++) veh_sphere_world(w,c,&centers[c].x,&centers[c].y,&centers[c].z);
            dbg_veh_spheres[0]+=count;
        }
        dbg_veh_spheres[1]+=count*first_count;
    } else dbg_veh_spheres[0]+=count*first_count;
    s32 deep = 0, nx = 0, nz = 0;
    for (int a = 0; a < first_count; a++) {
        s32 ax, ay, az;
        if (!(dbg_veh_sphere_off&1) && (pair_centers_valid&(1u<<i))) {
            const s16 *offset=&pair_bounds[VEH_PAIR_BOUNDS_U16+(i*VEH_PAIR_SPHERE_CAP+a)*3];
            ax=(v->x>>4)+offset[0];ay=(v->y>>4)+offset[1];az=(v->z>>4)+offset[2];
            dbg_veh_spheres[1]++;
        } else veh_sphere_world(v, a, &ax, &ay, &az);
        s32 ar=first_spheres[a].r;
        // Every second-hull sphere lies inside this exact union AABB.
        // If the first center is separated by (ar-deep) on one axis,
        // floor(distance) >= ar+br-deep for every source sphere, so none
        // can beat the current deepest contact. Equality keeps first ties.
        s32 improve=ar-deep;
        if (bounds_ok && (ax+improve<=wx0 || ax-improve>=wx1 ||
                          ay+improve<=wy0 || ay-improve>=wy1 ||
                          az+improve<=wz0 || az-improve>=wz1)) continue;
        for (int c = 0; c < count; c++) {
            s32 cx, cy, cz;
            if (cached) { cx=centers[c].x;cy=centers[c].y;cz=centers[c].z; }
            else veh_sphere_world(w,c,&cx,&cy,&cz);
            s32 rr = ar + second_spheres[c].r, ex = cx - ax, ey = cy - ay, ez = cz - az;
            if (ex > rr || ex < -rr || ey > rr || ey < -rr || ez > rr || ez < -rr) continue;
            // floor(sqrt(d2)) >= R iff d2 >= R*R. A pair that
            // cannot improve the deepest contact needs no square root.
            s32 limit=rr-deep;
            u32 squared=(u32)(ex*ex+ey*ey+ez*ez);
            if (!dbg_veh_sphere_off && (limit<=0 || squared>=(u32)limit*limit)) continue;
            s32 l = (s32)isqrt(squared);
            if (l >= rr || rr - l <= deep) continue;
            s32 lh = (s32)isqrt((u32)(ex * ex + ez * ez));
            deep = rr - l;
            if (lh) { nx = (ex << 12) / lh; nz = (ez << 12) / lh; } else { nx = 4096; nz = 0; }
        }
    }
    *out_nx=nx;*out_nz=nz;return deep;
}

static void veh_tick(void) {
    if (!nveh) return;
    u32 phase=timer_cycles();
    for (int i = 0; i < nveh; i++) {
        Vehicle *v = &veh[i];
        int empty = 1;
        for (int s = 0; s < VEH_SEATS; s++) if (v->seat[s] >= 0) empty = 0;
        if (veh_idle_tick(v, empty, veh_respawn_ticks)) continue;
        if (!v->alive) continue;
        if (v->cooldown > 0) v->cooldown -= 4;
        if (v->cooldown2 > 0) v->cooldown2--;
        veh_physics(v);
        if (!v->alive) {                                  // fell out of the map: the riders fall with it
            for (int s = 0; s < VEH_SEATS; s++) if (v->seat[s] >= 0) veh_unseat(&act[v->seat[s]]);
            continue;
        }
    }
    dbg_veh_phases[0]+=timer_cycles()-phase;phase=timer_cycles();
    s16 *pair_bounds=(s16 *)nav_open;
    u32 pair_prepared=0,pair_centers_valid=0,pair_bounds_valid=0;
    for (int i = 0; i < nveh; i++) {                      // vehicle vs vehicle: collision spheres pushed apart
        Vehicle *v = &veh[i];
        if (!v->alive) continue;
        for (int j = i + 1; j < nveh; j++) {
            Vehicle *w = &veh[j];
            if (!w->alive) continue;
            s32 dx = (w->x - v->x) >> 4, dz = (w->z - v->z) >> 4, b = veh_bound8[v->type] + veh_bound8[w->type];
            if (dx > b || dx < -b || dz > b || dz < -b) continue;
            if (!dbg_veh_sphere_off && veh_pair_known_clear(i,j)) { dbg_veh_pairmemo[1]++;continue; }
            // No work for distant or already-proven empty pairs. The first
            // real query prepares each hull once; pair translations retain
            // the same relative geometry for the rest of this phase.
            if (!dbg_veh_pairbounds_off) {
                if (!(pair_prepared&(1u<<i))) {
                    pair_bounds_valid|=veh_pair_bounds_prepare(i,pair_bounds,&pair_centers_valid);
                    pair_prepared|=1u<<i;
                }
                if (!(pair_prepared&(1u<<j))) {
                    pair_bounds_valid|=veh_pair_bounds_prepare(j,pair_bounds,&pair_centers_valid);
                    pair_prepared|=1u<<j;
                }
            }
            if ((pair_bounds_valid&(1u<<i)) && (pair_bounds_valid&(1u<<j))) {
                dbg_veh_pairbounds[0]++;
                if (veh_pair_bounds_clear(i,j,pair_bounds)) {
                    dbg_veh_pairbounds[1]++;
                    if (!dbg_veh_sphere_off) veh_pair_remember_clear(i,j);
                    continue;
                }
            }
            dbg_veh_pairmemo[0]++;
            s32 nx=0,nz=0;
            s32 deep=veh_pair_contact(v,w,i,j,pair_bounds,pair_bounds_valid,pair_centers_valid,&nx,&nz);
            if (!deep) { if (!dbg_veh_sphere_off) veh_pair_remember_clear(i,j);continue; }
            int sv = v->type != VT_TURRET, sw = w->type != VT_TURRET, n = sv + sw;
            if (!n) continue;
            s32 push = ((deep + 2) << 4) / n;
            if (sv) { veh_pair_forget(i);v->x -= (nx * push) >> 12; v->z -= (nz * push) >> 12; }
            if (sw) { veh_pair_forget(j);w->x += (nx * push) >> 12; w->z += (nz * push) >> 12; }
            s32 rel = (((w->vx - v->vx) * nx) + ((w->vz - v->vz) * nz)) >> 12;   // closing speed along the normal
            if (rel < 0) {
                if (sv) { v->vx += (nx * rel / n) >> 12; v->vz += (nz * rel / n) >> 12; }
                if (sw) { w->vx -= (nx * rel / n) >> 12; w->vz -= (nz * rel / n) >> 12; }
            }
        }
    }
    dbg_veh_phases[1]+=timer_cycles()-phase;phase=timer_cycles();
    for (int i = 0; i < nveh; i++) {
        Vehicle *v = &veh[i];
        if (!v->alive) continue;
        const VehInfo *I = &veh_info[v->type];
        s32 sp2 = (v->vx * v->vx + v->vy * v->vy + v->vz * v->vz) >> 8;   // Q8 of Q12^2
        for (int j = 0; j < nact; j++) {
            Actor *t = &act[j];
            if (!t->alive || actor_veh[j] >= 0) continue;
            s32 nx, nz, deep = veh_touch(v, t, &nx, &nz);
            if (!deep) continue;
            s32 close = (v->vx * nx + v->vz * nz) >> 12;  // the hull's speed toward the actor (n: hull -> actor)
            s32 rx = v->vx - t->vx, ry = v->vy - t->vy, rz = v->vz - t->vz;
            s32 rel2 = (rx * rx + ry * ry + rz * rz) >> 8;
            int exempt = actor_lastveh[j] == i && veh_wait[j] > 0;
            if ((I->dmgflags & VDF_COLLIDES) && !exempt && close > 0 && (sp2 > 291 || rel2 > 72)) {
                // 0.0667 wu/tick = 273 Q12 (273^2 >> 8 = 291); 0.0333 wu/tick = 137 Q12 (137^2 >> 8 = 72)
                int drv = v->seat[SEAT_DRIVER];
                s32 sp = (s32)isqrt((u32)(v->vx * v->vx + v->vy * v->vy + v->vz * v->vz));
                if (sp < 410) sp = 410;                   // max(speed, 0.1 wu/tick)
                s32 ux = nx, uy = 3277, uz = nz;          // away from the hull + 0.8 up, normalised
                s32 ul = (s32)isqrt((u32)((ux * ux + uy * uy + uz * uz) >> 8)) << 4;
                t->vx += ((ux * sp / ul) + v->vx) >> 1; t->vy += ((uy * sp / ul) + v->vy) >> 1; t->vz += ((uz * sp / ul) + v->vz) >> 1;
                t->on_ground = 0;
                dmg_src(v->x >> 4, (v->y >> 4) + I->height8 / 2, v->z >> 4, DK_NONE); dmg_icon = ICON_KILL_MELEE;
                kill_actor(t, drv >= 0 ? drv : -1);
                if (j == local_player || drv == local_player) sfx(SFX_HIT, 0);
                continue;
            }
            // Clean multi-sphere separation: push out + cancel inward velocity + wall clamp.
            for (int pass = 0; pass < 2; pass++) {
                s32 step = deep + 4;
                t->x += (nx * step) >> 8; t->z += (nz * step) >> 8;
                s32 vn = (t->vx * nx + t->vz * nz) >> 12;
                if (vn < 0) { t->vx -= (vn * nx) >> 12; t->vz -= (vn * nz) >> 12; }
                if (pass == 0) { deep = veh_touch(v, t, &nx, &nz); if (!deep) break; }
            }
            {
                V3 cp = { t->x >> 4, t->y >> 4, t->z >> 4 }; int cg = 0;
                col_slide(&cp, RADIUS8, t->crouch ? 128 : HEIGHT8, &cg);
                t->x = (cp.x << 4) | (t->x & 15); t->z = (cp.z << 4) | (t->z & 15);
            }
        }
        for (int s = 0; s < VEH_SEATS; s++) if (v->seat[s] >= 0) veh_snap(&act[v->seat[s]]);
    }
    dbg_veh_phases[2]+=timer_cycles()-phase;
}

// A seat without the 'third person camera' flag: the rider looks from the seat's camera marker.
static int veh_fp_seat(int ai) {
    return actor_veh[ai] >= 0 && !(veh_info[veh[actor_veh[ai]].type].tp_seats >> actor_seat[ai] & 1);
}
// The world sheet row class of a weapon (bake_soldier_weapons BIPED_CLASS): 0 rifle, 1 pistol, 2 missile / cannon.
#define BIPED_CLASS_OF(w) ((w) == W_PISTOL || (w) == W_PPISTOL ? 1 : (w) == W_ROCKET || (w) == W_FUELROD ? 2 : 0)

// The local rider's view (render-only: reads sim state). Third-person seats: the chase
// camera behind the rider's aim; first-person seats: the seat's camera marker.
static void veh_camera(const Actor *p) {
    const Vehicle *v = &veh[actor_veh[local_player]];
    const VehInfo *I = &veh_info[v->type];
    if (veh_fp_seat(local_player)) {
        s32 cx, cy, cz;
        veh_local_pos(v, I->cam8[actor_seat[local_player]], &cx, &cy, &cz);
        camera.x = cx; camera.y = cy; camera.z = cz; camera.yaw = p->yaw; camera.focal = 0;
        camera.pitch_px = (s16)((86 * pitch_slope(p)) >> 12);
        return;
    }
    s32 back = I->radius8 * 2 + 300, up = I->height8 + 150;
    if (v->type == VT_TURRET) { back = 230; up = I->height8 + 80; }
    s32 sn = fsin(p->yaw), cs = fcos(p->yaw);
    V3 a = { v->x >> 4, (v->y >> 4) + I->height8 / 2 + 40, v->z >> 4 };
    V3 b = { a.x - ((sn * back) >> 14), (v->y >> 4) + up, a.z - ((cs * back) >> 14) }, h, n;
    if (col_ray(&a, &b, &h, &n)) { b.x = h.x + ((n.x * 24) >> 12); b.y = h.y + ((n.y * 24) >> 12); b.z = h.z + ((n.z * 24) >> 12); }
    camera.x = b.x; camera.y = b.y; camera.z = b.z; camera.yaw = p->yaw; camera.focal = 0;
    camera.pitch_px = veh_chase_pitch(pitch_slope(p));
}

typedef struct { s16 x, y, z, vy, fy; u8 on_ground, found; } FallRec;
EWRAM_BSS static FallRec fall_ring[MAX_ACTORS][32];
EWRAM_BSS FallRec dbg_fall_log[32];      // the last fall death, oldest first
volatile u16 dbg_falls, dbg_fall_saves;
volatile u16 dbg_save_why[2]; volatile s16 dbg_save_at[8];   // fall deaths; floor-guard rescues (debug counters)
static s32 kill_y = -5 * 256;             // below the lowest collision vertex (match_init)


// ---- ladders (cooked climbable collision faces, tools/cook_traversal.py)
// Index + 1 of the ladder whose climb box holds the body (in front of the face, within its
// width, feet between its foot and the climb top), else 0.
static int ladder_at(const Actor *a) {
    const s16 *L = map_cur.ladders;
    s32 x = x8(a), y = y8(a), z = z8(a);
    for (int i = 0; i < map_cur.n_ladders; i++, L += 12) {
        s32 rx = x - L[0], rz = z - L[1];
        s32 out = (rx * L[2] + rz * L[3]) >> 14, along = (rz * L[2] - rx * L[3]) >> 14;
        if (out < -16 || out > RADIUS8 + 64 || along < -L[4] - 13 || along > L[4] + 13) continue;
        if (y < L[5] - 51 || y >= L[6]) continue;
        return i + 1;
    }
    return 0;
}

// Airborne control: the velocity moves toward the wish velocity by at most acc per tick
// (bipeds.c airborne step: the 2D change is clamped to airborne_acceleration_maximum).
static void air_steer(Actor *a, s32 wx, s32 wz, s32 acc) {
    s32 dx = wx - a->vx, dz = wz - a->vz;
    u32 m2 = (u32)(dx * dx + dz * dz);
    if (m2 > (u32)(acc * acc)) { s32 m = (s32)isqrt(m2); dx = dx * acc / m; dz = dz * acc / m; }
    a->vx += dx; a->vz += dz;
}

// On a ladder. LIFT (default, the user's Halo 2 style design, as on the SNES port): the body
// rises smoothly at the lift speed with some steering. CLASSIC (CE): forward into the face
// climbs, back climbs down, otherwise it holds; facing away lets go (bipeds.c rejects a
// climbable support when the facing points away from it). At the climb top it steps off
// toward the cooked landing. Returns 0 when the body is not held (gravity applies).
static int ladder_move(Actor *a, const Cmd *c, int i) {
    const s16 *L = &map_cur.ladders[i * 12];
    ActorX *x = AX(a);
    if (setup.ladders == LADDERS_LIFT) a->vy += (LIFT_VY - a->vy) / 4;
    else {
        s32 face = -((fsin(a->yaw) * L[2] + fcos(a->yaw) * L[3]) >> 14);   // Q14: facing into the face
        if (face < -8192 || !c->forward) { if (face < -8192) { x->lift = 0; return 0; } a->vy = 0; }
        else a->vy = c->forward > 0 ? CLIMB_VY : -CLIMB_VY;
    }
    x->lift = i + 1;
    a->on_ground = 0;
    if (a->vy > 0 && y8(a) + (a->vy >> 4) >= L[6] - 4) {          // the top: step off onto the landing
        a->vx = (EXIT_V * L[10]) >> 14; a->vz = (EXIT_V * L[11]) >> 14;
        if (a->vy < 60) a->vy = 60;
    }
    return 1;
}

// ---- netgame teleporters (game_engine.c game_engine_update_teleporter; CE behaviour)
// Entering an entrance flag's 0.5-unit sphere moves the body to the first exit flag with
// the same team index (block order), facing turned by the flags' facing difference,
// velocity untouched. The source flag within 1.0 of the arrival is ignored until the body
// leaves that radius. An exit occupied by another body blocks the teleport (retried each
// tick) and raises the blocker's telefrag count; 90 kills the blocker (players_update_after_game).
static int nav_edge_kind(int u, int v);
EWRAM_BSS static u16 tp_msg_delay;                    // local message pacing only (CE: one static for all players)
EWRAM_BSS static u8 tp_flash;                         // render only: this console's teleport flash, frames left
EWRAM_BSS static u16 tf_level;                        // render only: this console's telefrag warning, Q8 (telefrag_timeout / 90)
static inline s32 tp_d2(const s16 *f, s32 x, s32 y, s32 z) { s32 dx = x - f[0], dy = y - f[1], dz = z - f[2]; return dx * dx + dy * dy + dz * dz; }
static void teleport_update(Actor *a) {
    const s16 *T = map_cur.tp;
    int n = map_cur.n_tp;
    ActorX *x = AX(a);
    if (!n || !a->alive) return;
    // A rider is attached to its seat: CE tests the unit's object position, which for an attached
    // object is parent-relative, so riders (and their vehicles) never use a teleporter.
    if (actor_veh[a - act] >= 0) return;
    s32 px = x8(a), py = y8(a), pz = z8(a);
    if (x->tp_src != 255 && tp_d2(&T[x->tp_src * 5], px, py, pz) > TP_RESET * TP_RESET) x->tp_src = 255;
    int src = -1, dst = -1;
    for (int i = 0; i < n; i++) if ((T[i * 5 + 4] & 0xFF) == 1 && tp_d2(&T[i * 5], px, py, pz) <= TP_TRIGGER * TP_TRIGGER) { src = i; break; }
    if (src < 0 || src == x->tp_src) return;
    for (int i = 0; i < n; i++) if ((T[i * 5 + 4] & 0xFF) == 2 && (T[i * 5 + 4] >> 8) == (T[src * 5 + 4] >> 8)) { dst = i; break; }
    if (dst < 0) return;
    const s16 *d = &T[dst * 5], *s = &T[src * 5];
    for (int j = 0; j < nact; j++) {
        Actor *o = &act[j];
        if (o == a || !o->alive) continue;
        s32 dx = x8(o) - d[0], dz = z8(o) - d[2], dy = y8(o) - d[1];
        if (dx * dx + dz * dz < (2 * RADIUS8) * (2 * RADIUS8) && dy < HEIGHT8 && dy > -HEIGHT8) {
            ActorX *ox = AX(o);
            // A rider blocks through its vehicle: CE's point test hits the vehicle, whose unit has no player,
            // so no telefrag count rises (game_engine_update_teleporter).
            if (actor_veh[j] < 0) {
                ox->blocking = 1; ox->block_tp = dst;
                if (ox->telefrag < 30000) ox->telefrag++;
            }
            if (tp_msg_delay) tp_msg_delay--;
            else { tp_msg_delay = 120; if (LOCAL(a)) message("TELEPORTER IS BLOCKED", ""); }
            return;
        }
    }
    a->x = d[0] << 4; a->y = d[1] << 4; a->z = d[2] << 4;
    a->yaw += (u16)(d[3] - s[3]);
    a->on_ground = 0; a->safe_y = 0;
    x->tp_src = 255;
    for (int i = 0; i < n; i++) if ((T[i * 5 + 4] & 0xFF) == 1 && tp_d2(&T[i * 5], d[0], d[1], d[2]) <= TP_RESET * TP_RESET) { x->tp_src = i; break; }
    if (LOCAL(a)) tp_flash = 30;
    if (a->is_bot && !(a->path_pos > 0 && a->path_pos < a->path_len &&
                       nav_edge_kind(APATH(a)[a->path_pos - 1], APATH(a)[a->path_pos]) == NAVK_TELE)) a->path_len = 0;   // not a planned trip: replan
}

static void telefrag_update(void) {
    for (int i = 0; i < nact; i++) {
        Actor *a = &act[i];
        ActorX *x = &ax[i];
        if (LOCAL(a) && x->blocking) tf_level = x->telefrag >= TELEFRAG_T ? 256 : x->telefrag * 256 / TELEFRAG_T;
        if (!x->blocking) { if (x->telefrag > 0) x->telefrag--; }
        else if (x->telefrag >= TELEFRAG_T && a->alive) {
            if (LOCAL(a)) { message("YOU WERE TELEFRAGGED", ""); tf_level = 0; }
            death_icon = ICON_KILL_SUICIDE + 1; dmg_icon = -1;
            kill_actor(a, -1);                 // unit_kill: an act of god, nobody's kill
            death_icon = 0;
            x->telefrag = 0;
        }
        x->blocking = 0;
    }
}

static void move_actor(Actor *a, const Cmd *c) {
    a->yaw += c->turn;
    s32 pt = a->pitch + c->pitch_d;
    a->pitch = pt > PITCH_MAX ? PITCH_MAX : pt < -PITCH_MAX ? -PITCH_MAX : pt;
    s32 sn = fsin(a->yaw), cs = fcos(a->yaw);
    s32 fwd = c->forward > 0 ? 307 : c->forward < 0 ? -273 : 0;      // Q12 per tick
    s32 str = c->strafe * 273;
    if (a->crouch) { fwd /= 2; str /= 2; }
    s32 wx = (sn * fwd + cs * str) >> 14, wz = (cs * fwd - sn * str) >> 14;
    if (fwd && str) { wx = wx * 3 / 4; wz = wz * 3 / 4; }
    ActorX *ax_ = AX(a);
    int lad = ladder_at(a);
    if (a->on_ground) { a->vx += (wx - a->vx) / 3; a->vz += (wz - a->vz) / 3; }
    else air_steer(a, wx, wz, lad && setup.ladders == LADDERS_LIFT ? LIFT_STEER : AIR_ACC);
    if (c->jump && a->crouch) a->crouch = 0;                 // jump stands you up
    else if (c->jump && a->on_ground && ax_->ground_t > JUMP_RECOVERY) { a->vy = JUMP_VY; a->on_ground = 0; ax_->ground_t = 0; }
    if (!lad || !ladder_move(a, c, lad - 1)) {
        ax_->lift = 0;
        ax_->gfrac += BIPED_G_Q16; a->vy -= ax_->gfrac >> 4; ax_->gfrac &= 15;
    }
    if (a->vy < -1200) a->vy = -1200;
    // Crouching in the air tucks the feet up while the head stays (CE crouch-jump); on the
    // ground the tuck is just the crouch state, so walking off a ledge crouched moves nothing.
    if (a->on_ground) ax_->tuck = a->crouch ? TUCK8 : 0;
    else if (a->crouch && ax_->tuck < TUCK8) {
        int d = TUCK8 - ax_->tuck; if (d > TUCK_STEP) d = TUCK_STEP;
        ax_->tuck += d; a->y += d << 4;
    }
    s32 oy = a->y;
    s32 ox = a->x, oz = a->z;
    a->x += a->vx; a->z += a->vz; a->y += a->vy;
    // Fast moves (knockback, long falls) could carry the body past a thin wall
    // in one tick, beyond what the one-sided sphere push-out can catch: sweep
    // the move with rays at two body heights and stop short of any wall.
    // Exact Euclidean speed check (avoid triggering 2 thin-wall ray sweeps on normal 45-deg walking).
    s32 v2 = ((a->vx * a->vx + a->vz * a->vz) >> 8);
    if (v2 > (RADIUS8 / 2) * (RADIUS8 / 2)) {
        static const s16 sweep_h[2] = { 90, 128 };          // mid-body; feet + step + radius
        for (int k = 0; k < 2; k++) {
            V3 s0 = { ox >> 4, (oy >> 4) + sweep_h[k], oz >> 4 }, s1 = { a->x >> 4, (a->y >> 4) + sweep_h[k], a->z >> 4 }, h, n;
            if (!col_ray(&s0, &s1, &h, &n)) continue;
            if (n.y > 2867 || n.y < -2867) continue;        // floors and ceilings are the floor code's job
            // stop the radius short of the wall, and drop the speed into it
            a->x = (h.x << 4) + ((n.x * RADIUS8) >> 8); a->z = (h.z << 4) + ((n.z * RADIUS8) >> 8);
            s32 vd = (a->vx * n.x + a->vz * n.z) >> 12;
            if (vd < 0) { a->vx -= (vd * n.x) >> 12; a->vz -= (vd * n.z) >> 12; }
        }
    }
    V3 p = { a->x >> 4, a->y >> 4, a->z >> 4 };
    int g = !a->on_ground && a->vy > 0;                  // only a rising body is pushed down by ceilings
    s32 fceil = ((oy > a->y ? oy : a->y) >> 4) + 64;
    ActorColRest *acr = &act_col_rest[a - act];
    s32 fy = 0; s16 ny = 4096;
    int was = a->on_ground;
    a->on_ground = 0;
    s32 fy_dbg = -32768; int found_dbg = 0;
    if (acr->valid && acr->x == p.x && acr->y == p.y && acr->z == p.z &&
        acr->fceil == fceil && acr->crouch == a->crouch && acr->ceiling == (u8)g) {
        found_dbg = 1; fy = acr->fy;
    } else {
        s32 sx0 = p.x, sy0 = p.y, sz0 = p.z;
        int g0 = g;
        col_slide(&p, RADIUS8, a->crouch ? 128 : HEIGHT8, &g);
        a->x = (p.x << 4) | (a->x & 15); a->z = (p.z << 4) | (a->z & 15);
        if ((p.y << 4) < (a->y & ~15)) { a->y = p.y << 4; if (a->vy > 0) a->vy = 0; }
        s32 fceil2 = ((oy > a->y ? oy : a->y) >> 4) + 64;
        found_dbg = col_floor(p.x, fceil2, p.z, &fy, &ny);
        if (found_dbg && p.x == sx0 && p.y == sy0 && p.z == sz0 && fceil2 == fceil) {
            *acr = (ActorColRest){ sx0, sy0, sz0, fceil, fy, a->crouch, (u8)g0, 1 };
        } else acr->valid = 0;
    }
    if (found_dbg) {
        fy_dbg = fy;
        s32 feet = a->y >> 4;
        if (a->vy <= 0 && (feet <= fy + 2 || (was && feet - fy < 40))) {
            if (!was && a->vy < -150 && LOCAL(a)) sfx_event(EV_LAND, 0, 1);
            a->y = fy << 4; a->vy = 0; a->on_ground = 1;
        }
    }
    // Fall guard. The sphere pushes are one-sided, so a body that ends up
    // behind a wall's front face (squeezed into a gap narrower than itself at
    // the base doorways) can walk on past the end of the floor into solid
    // rock, where there is no floor at all, and fall out of the map. When a
    // body that was standing leaves its floor level, check that it really
    // walked off an edge: no floor beneath at all, or a wall between here and
    // where it last stood, puts it back there.
    if (a->on_ground) { a->safe_x = a->x; a->safe_y = a->y; a->safe_z = a->z; if (ax_->ground_t < 255) ax_->ground_t++; }
    else if (was && a->vy <= 0 && a->safe_y) {
        s32 feet = a->y >> 4, fb;
        int below = col_floor(p.x, feet + 4, p.z, &fb, 0);
        int lost = !below;
        if (!lost && (a->safe_y >> 4) - fb > 77) {           // dropping more than a step: through a wall?
            V3 s0 = { a->safe_x >> 4, (a->safe_y >> 4) + 77 + RADIUS8, a->safe_z >> 4 };
            V3 s1 = { p.x, (a->safe_y >> 4) + 77 + RADIUS8, p.z }, h, n;
            lost = col_ray(&s0, &s1, &h, &n) || col_ray(&s1, &s0, &h, &n);   // either side of a wall face
        }
        if (lost) {
            dbg_save_why[below ? 1 : 0]++;
            dbg_save_at[0] = a->safe_x >> 4; dbg_save_at[1] = a->safe_y >> 4; dbg_save_at[2] = a->safe_z >> 4;
            dbg_save_at[3] = p.x; dbg_save_at[4] = feet; dbg_save_at[5] = p.z; dbg_save_at[6] = below ? fb : -32768; dbg_save_at[7] = a - act;
            a->x = a->safe_x; a->y = a->safe_y; a->z = a->safe_z;
            a->vx = a->vz = a->vy = 0; a->on_ground = 1;
            dbg_fall_saves++;
        }
    }
    s32 sp = (a->vx < 0 ? -a->vx : a->vx) + (a->vz < 0 ? -a->vz : a->vz);
    if (a->on_ground && sp > 60) a->walk_phase += sp >> 4; else a->walk_phase = 0;
    {
        FallRec *r = &fall_ring[a - act][tick & 31];
        *r = (FallRec){ x8(a), y8(a), z8(a), a->vy, fy_dbg, a->on_ground, found_dbg };
    }
    if ((a->y >> 4) < kill_y) {
        int i = a - act;
        for (int k = 0; k < 32; k++) dbg_fall_log[k] = fall_ring[i][(tick + 1 + k) & 31];
        a->safe_y = 0;
        dbg_falls++;
        kill_actor(a, -1);
    }
}

static void actor_tick(Actor *a, const Cmd *c) {
    if (!a->alive) {
        if (LOCAL(a) && a->respawn > 1 && a->respawn % 30 == 1) sfx_event(EV_RESPAWN_TICK, 0, 2);
        if (--a->respawn <= 0 && !game_over) { spawn_actor(a); if (LOCAL(a)) sfx_event(EV_RESPAWN_FINISH, 0, 3); }
        return;
    }
    {
        int ai = a - act;
        if (veh_wait[ai] > 0) veh_wait[ai]--;
        if (c->vuse == 1 && actor_veh[ai] < 0) { int st, vi = veh_near(a, &st); if (vi >= 0) veh_enter(a, vi, st); }
        else if (c->vuse == 4 && actor_veh[ai] < 0) { int vi = veh_flippable(a); if (vi >= 0) veh_flip_start(&veh[vi], x8(a), z8(a)); }
        else if (c->vuse == 2) veh_leave(a);
        else if (c->vuse == 3 && actor_veh[ai] >= 0) veh_switch(a);
        if (actor_veh[ai] >= 0) ride_actor(a, c); else move_actor(a, c);
    }
    if (!a->alive) return;
    if (a->cooldown > 0) a->cooldown--;
    else {                                                // not firing: bloom and spin-up settle (tag deceleration)
        int cw = a->weapon[a->cur] < NUM_W ? a->weapon[a->cur] : W_AR;
        int b = a->bloom - tune_err_step[cw][1], sp = a->spin - tune_spin_step[cw][1];
        a->bloom = b > 0 ? b : 0; a->spin = sp > 0 ? sp : 0; a->rof_frac = 0;
    }
    if (a->fire_anim > 0) a->fire_anim--;
    if (a->overheat && a->cooldown == 0) { a->overheat = 0; a->heat[0] = a->heat[1] = 0; }   // vented
    for (int s = 0; s < 2; s++)
        if (a->heat[s] > 0 && a->cooldown == 0 && !(s == a->cur && a->charge > PP_CHARGE_T)) { a->heat[s] -= 2; if (a->heat[s] < 0) a->heat[s] = 0; }
    if (a->flaming) a->flaming--;
    if (a->burn > 0) {                                    // set alight by a flamethrower
        a->burn--;
        if (a->burn % 3 == 0) { dmg_kind = DK_NONE; dmg_icon = W_FLAME; damage(a, a->burn_by, 2, 4, 4, 0); if (!a->alive) return; }
    }
    if (a->camo > 0) a->camo--;
    if (a->camo_reveal > 0) {
        int cw = a->weapon[a->cur], r = a->camo_reveal - (cw < NUM_W ? tune_camo_regrow[cw] : tune_camo_regrow[W_AR]);
        a->camo_reveal = r > 0 ? r : 0;
    }

    tick_reload(a, c);
    {   // shotgun pump between shots (sound only); flame stream released
        int w = a->weapon[a->cur];
        if (w == W_SHOTGUN && a->cooldown == 11 && a->reload == 0) actor_sound(a, EV_PUMP_SHOTGUN, 1);
        if (w == W_FLAME && !c->fire) a->charge = 0;
    }
    if (a->shield_delay > 0) { if (--a->shield_delay == 0 && LOCAL(a) && a->shield < SHIELD_MAX) sfx_event(EV_SHIELD_RECHARGE, 0, 2); }
    else if (a->shield < SHIELD_MAX) { a->shield += 2; if (a->shield > SHIELD_MAX) a->shield = SHIELD_MAX; }
    if (a->os_charge > 0) {                               // overshield charge-up: the shield refills, then two more layers
        a->os_charge--;
        if (a->shield < SHIELD_MAX) { a->shield += 5; if (a->shield > SHIELD_MAX) a->shield = SHIELD_MAX; }
        else if (a->overshield < OS_MAX) { a->overshield += 3; if (a->overshield > OS_MAX) a->overshield = OS_MAX; }
    } else if (a->overshield > 0 && (tick % OS_DECAY == 0 || tick % OS_DECAY == OS_DECAY / 2)) a->overshield--;
    Cmd pcmd;
    if (actor_veh[a - act] >= 0) {                        // seated: the mounted weapon, or steering only
        Vehicle *v = &veh[actor_veh[a - act]];
        int s = actor_seat[a - act];
        if (s == veh_info[v->type].gun_seat) { veh_fire(a, v, c); return; }
        if (s == SEAT_DRIVER) return;
        pcmd = (Cmd){ .fire = c->fire, .fire_hit = c->fire_hit, .reload = c->reload, .nosmart = 1 };   // passenger: own weapon only
        c = &pcmd;
    }
    if (c->swap && a->weapon[1] != W_NONE) {
        weapon_action_cancel(a);
        cancel_reload(a);
        a->cur ^= 1; a->cooldown = 12; a->zoom = 0; a->charge = 0; a->bloom = a->spin = 0;
        if (a->overheat) { a->overheat = 0; a->heat[a->cur ^ 1] = 99; }   // the vent finishes in the holster
        weapon_ready_sound(a);
    }
    if (c->melee && a->cooldown == 0) { do_melee(a, 1); a->zoom = 0; }
    if (c->reload) begin_reload(a);
    if (c->pickup) { int i = near_weapon_pickup(a); if (i >= 0) take_weapon(a, &pick[i]); }
    if (c->grenade) throw_grenade(a);
    // auto reload when empty
    int w = a->weapon[a->cur];
    if (w < NUM_W && a->mag[a->cur] <= 0 && a->cooldown == 0) begin_reload(a);
    if (w != W_NONE && wdefs[w].energy && a->mag[a->cur] <= 0 && a->weapon[a->cur ^ 1] != W_NONE) { a->cur ^= 1; a->cooldown = 12; a->charge = 0; }
    try_fire(a, c->fire_hit, c->fire, !c->nosmart);
    if (a->weapon[a->cur] == W_PPISTOL) pp_charge(a, c);
    else if (a->weapon[a->cur] != W_FLAME) a->charge = 0;
}

// ---------------------------------------------------------------- bots
__attribute__((target("arm"), noinline)) static int nearest_node(s32 x, s32 y, s32 z) {
    int best = 0; s32 bd = 0x7FFFFFFF;
    const s16 *nn = nav_nodes;
    for (int i = 0, n = NAV_NODES; i < n; i++, nn += 3) {
        s32 dx = nn[0] - x; if (dx < 0) dx = -dx;
        if (dx >= bd) continue;
        s32 dz = nn[2] - z; if (dz < 0) dz = -dz;
        s32 d = dx + dz;
        if (d >= bd) continue;
        s32 dy = nn[1] - y; if (dy < 0) dy = -dy;
        d += dy * 3;
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}

// Where a bot starts its route: the nearest node it can actually see (clear
// mid-body line), so it never heads into the wall between it and a closer
// node on the far side. Up to 4 candidates, nearest first; else the nearest.
__attribute__((target("arm"), noinline)) static int nearest_visible_node(const Actor *a) {
    u16 cand[4]; s32 cd[4]; int nc = 0;
    int vi=actor_veh[a-act],driving=vi>=0 && actor_seat[a-act]==SEAT_DRIVER;
    s32 ox=x8(a),oy=y8(a),oz=z8(a),height=90;
    if (driving) {
        ox=veh[vi].x>>4;oy=veh[vi].y>>4;oz=veh[vi].z>>4;
        height=veh_info[veh[vi].type].height8/2;
    }
    const s16 *nn = nav_nodes;
    int n_nodes = NAV_NODES;
    s32 cd3 = 0x7FFFFFFF;
    for (int i = 0; i < n_nodes; i++, nn += 3) {
        s32 dx = nn[0] - ox; if (dx < 0) dx = -dx;
        if (dx >= cd3) continue;
        s32 dz = nn[2] - oz; if (dz < 0) dz = -dz;
        s32 d = dx + dz;
        if (d >= cd3) continue;
        s32 dy = nn[1] - oy; if (dy < 0) dy = -dy;
        d += dy * 3;
        if (d >= cd3) continue;
        int k = nc < 4 ? nc++ : 3;
        while (k > 0 && cd[k - 1] > d) { cd[k] = cd[k - 1]; cand[k] = cand[k - 1]; k--; }
        cd[k] = d; cand[k] = i;
        if (nc == 4) cd3 = cd[3];
    }
    for (int k = 0; k < nc; k++) {
        int i = cand[k];
        V3 p = { ox, oy+height, oz }, q = { nav_nodes[i * 3], nav_nodes[i * 3 + 1]+height, nav_nodes[i * 3 + 2] };
        if (col_los(&p, &q)) return i;
    }
    return nc ? cand[0] : 0;
}
EWRAM_BSS volatile s16 dbg_goal[2];       // harness (reachtest): [0] 1 = actor 1 heads for pickup [1] and takes it
volatile u16 dbg_stuck;           // harness: stuck events seen (debug counter, not sim state)

#define NAV_NONE 0xFFFF
EWRAM_BSS static u16 nav_cost[MAP_MAX_NAV_NODES];
EWRAM_BSS static u16 nav_prev[MAP_MAX_NAV_NODES];
EWRAM_BSS static u32 nav_done[(MAP_MAX_NAV_NODES + 31) / 32];   // bitset (EWRAM budget: was a byte per node)
// Also col_slide's candidate list (collide.arm.c): plan_path never runs inside col_slide, nor col_slide inside
// plan_path's search loop, so the two scratch arrays share storage (EWRAM budget).
// Simulation/path search and rendering run sequentially. Keep the shared
// collision candidates/open list alive only until simulation returns; far
// clusters are rebuilt and consumed within render_end before the next tick.
#define NAV_RENDER_SCRATCH_RAW ((MAP_MAX_NAV_NODES > MAP_MAX_CLUSTERS) ? MAP_MAX_NAV_NODES : MAP_MAX_CLUSTERS)
#define NAV_RENDER_SCRATCH_COUNT (NAV_RENDER_SCRATCH_RAW > 576 ? NAV_RENDER_SCRATCH_RAW : 576)
EWRAM_BSS u16 nav_open[NAV_RENDER_SCRATCH_COUNT] __attribute__((aligned(4)));
extern u16 far_clus[NAV_RENDER_SCRATCH_COUNT] __attribute__((alias("nav_open")));
// Edge costs (length >> 4, + 1, at most 255) are cooked per map (tools/pack_maps.py).
#define nav_ecost (map_cur.nav_ecost)
static u8 map_style_for = 0xFF;                     // map whose streak colours are loaded

// Admissible 3D octile heuristic matching nav_ecost = (length >> 4) + 1.
static inline u32 nav_heur(const s16 *nn, int v, s32 gx, s32 gy, s32 gz) {
    s32 dx = nn[v * 3] - gx; if (dx < 0) dx = -dx;
    s32 dy = nn[v * 3 + 1] - gy; if (dy < 0) dy = -dy;
    s32 dz = nn[v * 3 + 2] - gz; if (dz < 0) dz = -dz;
    s32 hi = dx > dz ? dx : dz;
    if (dy > hi) hi = dy;
    return (u32)(hi + ((dx + dy + dz - hi) >> 2)) >> 4;
}

// Binary-heap shortest path in ROM ARM: admissible 3D octile A* on non-teleporter
// maps, pure Dijkstra (h=0) on teleporter maps where 3D distance is not admissible.
// On disconnected maps (boardingaction/putput/deathisland roofs), wandering bots
// walk to the reachable node closest to the goal instead of stalling and thrashing.
__attribute__((target("arm"), noinline)) static void plan_path(Actor *a, int goal) {
    bot_plan_tick = tick;
    int start = nearest_visible_node(a);
    if (start == goal) { a->path_len = 1; a->path_pos = 0; APATH(a)[0] = (u16)goal; return; }
    int avoid = tick < a->bad_until;
    int riding = actor_veh[a - act];
    int driving = riding >= 0 && actor_seat[a - act] == SEAT_DRIVER;
    int use_h = (map_cur.n_tp == 0);
    const s16 *nn = nav_nodes;
    s32 gx = nn[goal * 3], gy = nn[goal * 3 + 1], gz = nn[goal * 3 + 2];
    int n_nodes = NAV_NODES;
    dma3_fill32(nav_cost, 0xFFFFFFFFu, (n_nodes + 1) >> 1);
    dma3_fill32(nav_prev, 0xFFFFFFFFu, (n_nodes + 1) >> 1);
    dma3_fill32(nav_done, 0, (n_nodes + 31) >> 5);
    u16 *heap = nav_open; int nopen = 0;
    nav_cost[start] = 0;
    heap[nopen++] = (u16)start;
    const u16 *nstart = nav_start, *nlist = nav_list;
    const u8 *necost = nav_ecost, *nkind = map_cur.nav_kind;
    int best_u = start; u32 best_d = 0xFFFFFFFFu;
    while (nopen) {
        int u = heap[0];
        int last = heap[--nopen];
        if (nopen) {
            u32 lf = (u32)nav_cost[last] + (use_h ? nav_heur(nn, last, gx, gy, gz) : 0u);
            int i = 0;
            for (;;) {
                int l = (i << 1) + 1;
                if (l >= nopen) break;
                int best = l;
                u32 bf = (u32)nav_cost[heap[l]] + (use_h ? nav_heur(nn, heap[l], gx, gy, gz) : 0u);
                int r = l + 1;
                if (r < nopen) {
                    u32 rf = (u32)nav_cost[heap[r]] + (use_h ? nav_heur(nn, heap[r], gx, gy, gz) : 0u);
                    if (rf < bf) { best = r; bf = rf; }
                }
                if (lf <= bf) break;
                heap[i] = heap[best];
                i = best;
            }
            heap[i] = (u16)last;
        }
        if (nav_done[u >> 5] & (1u << (u & 31))) continue;
        if (u == goal) break;
        nav_done[u >> 5] |= 1u << (u & 31);
        if (u != start) {
            u32 h = nav_heur(nn, u, gx, gy, gz);
            if (h < best_d) { best_d = h; best_u = u; }
        }
        u32 bc = nav_cost[u];
        for (int k = nstart[u], ke = nstart[u + 1]; k < ke; k++) {
            int v = nlist[k];
            if (driving && nkind[k] != NAVK_WALK) continue;
            if (nav_done[v >> 5] & (1u << (v & 31))) continue;
            if (avoid && u == a->bad_u && v == a->bad_v) continue;
            u32 c = bc + necost[k];
            if (c < nav_cost[v]) {
                nav_cost[v] = (u16)c; nav_prev[v] = (u16)u;
                if (nopen < NAV_RENDER_SCRATCH_COUNT) {
                    u32 vf = c + (use_h ? nav_heur(nn, v, gx, gy, gz) : 0u);
                    int i = nopen++;
                    while (i > 0) {
                        int p = (i - 1) >> 1;
                        u32 pf = (u32)nav_cost[heap[p]] + (use_h ? nav_heur(nn, heap[p], gx, gy, gz) : 0u);
                        if (pf <= vf) break;
                        heap[i] = heap[p];
                        i = p;
                    }
                    heap[i] = (u16)v;
                }
            }
        }
    }
    a->path_len = 0; a->path_pos = 0;
    int target = goal;
    if (nav_cost[goal] == 0xFFFF) {
        if ((!det && dbg_goal[0]) || best_u == start) return;
        target = best_u;
    }
    static EWRAM_BSS u16 rev[64]; int n = 0;
    for (int v = target; v != NAV_NONE && n < 64; v = nav_prev[v]) rev[n++] = (u16)v;
    for (int i = n - 1; i >= 0 && a->path_len < 24; i--) APATH(a)[a->path_len++] = rev[i];
}


static int nav_edge_kind(int u, int v) {
    for (int k = nav_start[u]; k < nav_start[u + 1]; k++) if (nav_list[k] == v) return map_cur.nav_kind[k];
    return NAVK_WALK;
}

// Follow the planned route, executing each edge by its kind (tools/cook_traversal.py):
// walk and drop edges are walked; a jump edge is run straight from its run-up node and
// jumped J/16 units before its landing node; a teleport edge walks into the entrance until
// the teleporter moves the bot to the exit node; a ladder edge faces the ladder until the
// lift (or the CLASSIC climb) and the step-off put it on the landing node.
static void bot_follow(Actor *a, Cmd *c, s16 tr) {
    const u16 *P = APATH(a);
    int n = P[a->path_pos];
    int pk = a->path_pos > 0 ? nav_edge_kind(P[a->path_pos - 1], n) : NAVK_WALK;            // the edge being taken
    int nk = a->path_pos + 1 < a->path_len ? nav_edge_kind(n, P[a->path_pos + 1]) : NAVK_WALK; // the one after it
    s32 dx = nav_nodes[n * 3] - x8(a), dz = nav_nodes[n * 3 + 2] - z8(a), dy = nav_nodes[n * 3 + 1] - y8(a);
    s32 d2 = dx * dx + dz * dz;
    s32 r = (nk >= NAVK_JUMP0 && nk != NAVK_DROP) ? 40 : 100;            // a jump starts from its run-up spot exactly
    if (d2 < r * r && dy < 128 && dy > -128) {
        a->path_pos++;
        if (a->path_pos >= a->path_len) return;
        n = P[a->path_pos]; pk = nk;
        dx = nav_nodes[n * 3] - x8(a); dz = nav_nodes[n * 3 + 2] - z8(a); d2 = dx * dx + dz * dz;
        dy = nav_nodes[n * 3 + 1] - y8(a);
    }
    u16 want = fatan2(dx, dz);
    if (pk == NAVK_TELE) {                                               // into the entrance
        int e = P[a->path_pos - 1];
        want = fatan2(nav_nodes[e * 3] - x8(a), nav_nodes[e * 3 + 2] - z8(a));
    } else if (pk == NAVK_LADDER) {
        int l = ladder_at(a);
        if (!l && dy > 64) {                                             // below it and not on it yet: to its foot, then face it
            int e = P[a->path_pos - 1], best = 0; s32 bd = 0x7FFFFFFF;
            s32 ex = nav_nodes[e * 3] - x8(a), ez = nav_nodes[e * 3 + 2] - z8(a);
            for (int i = 0; i < map_cur.n_ladders; i++) {
                const s16 *L = &map_cur.ladders[i * 12];
                s32 qx = L[0] - nav_nodes[e * 3], qz = L[1] - nav_nodes[e * 3 + 2], q = qx * qx + qz * qz;
                if (q < bd) { bd = q; best = i + 1; }
            }
            if (ex * ex + ez * ez > 60 * 60 || !best) want = fatan2(ex, ez);
            else l = best;
        }
        if (l) { const s16 *L = &map_cur.ladders[(l - 1) * 12]; want = fatan2(-L[2], -L[3]); }   // face the ladder
    }
    s16 diffang = (s16)(want - a->yaw);
    c->turn = diffang > tr ? tr : diffang < -tr ? -tr : diffang;
    c->forward = (diffang > -9000 && diffang < 9000) ? 1 : 0;
    if ((nk >= NAVK_JUMP0 && nk != NAVK_DROP && d2 < 160 * 160) || (pk >= NAVK_JUMP0 && pk != NAVK_DROP))
        c->forward = diffang > -2500 && diffang < 2500;                  // near a run-up spot or on the run: turn in place first
    {   // A step the walk cook let through but the body cannot climb (Battle Creek's rocks): when blocked just
        // below a higher node, back up for 10 ticks, then run at it and jump once at speed.
        ActorX *x = AX(a);
        s32 mx = x8(a) - a->stuck_x, mz = z8(a) - a->stuck_z;
        if (pk == NAVK_WALK && a->on_ground && dy > 48 && d2 < 282 * 282 && !x->exit_t && a->stuck_t >= 12 &&
            mx * mx + mz * mz < 26 * 26 && c->forward) x->exit_t = 34;
        if (x->exit_t) {
            x->exit_t--;
            if (x->exit_t > 24) c->forward = -1;
            else if (a->on_ground && a->vx * a->vx + a->vz * a->vz > 230 * 230) { c->jump = 1; x->exit_t = 0; }
        }
    }
    if (pk >= NAVK_JUMP0 && pk != NAVK_DROP) {
        s32 j = (pk - NAVK_JUMP0) * 16;                                  // takeoff distance before the landing, Q8
        if (a->on_ground && c->forward && d2 <= (j + 12) * (j + 12)) c->jump = 1;
    }
}

// ROM-only weapon desirability rank for organic bot pickups (10 bytes ROM, 0 RAM).
static const u8 bot_wpn_rank[NUM_W] = {
    1, // W_PISTOL
    1, // W_AR
    5, // W_SNIPER
    6, // W_ROCKET
    3, // W_NEEDLER
    3, // W_PLASMA
    4, // W_SHOTGUN
    2, // W_PPISTOL
    5, // W_FUELROD
    2, // W_FLAME
};

// Perf-gated firing clearance check: ONLY called when a bot is actually about to
// pull the trigger (weapon/vehicle cooldown ready and target inside aim cone).
static int bot_fire_clear(const Actor *a, const Actor *t, int w, int vseat, s32 d) {
    int ai = a - act, ti = t - act;
    V3 eye = { x8(a), y8(a) + EYE8, z8(a) };
    V3 tgt = { x8(t), y8(t) + 130, z8(t) };
    if (!col_los(&eye, &tgt)) {
        los_ok[ai][ti] = 0;
        los_tick[ai][ti] = tick ? tick : 1;
        return 0;
    }
    los_ok[ai][ti] = 1;
    los_tick[ai][ti] = tick ? tick : 1;
    s32 clear_d;
    V3 muz;
    if (vseat >= 0) {
        const Vehicle *v = &veh[vseat];
        s32 my = (v->y >> 4) + (v->type == VT_GHOST ? 48 : veh_info[v->type].height8);
        muz = (V3){ v->x >> 4, my, v->z >> 4 };
        clear_d = d < 512 ? d : 512;
    } else {
        muz = (V3){ x8(a), y8(a) + EYE8 - 20, z8(a) };
        clear_d = (w == W_ROCKET || w == W_FUELROD) ? (d < 768 ? d : 768) : (d < 220 ? d : 220);
    }
    if (clear_d < 48) return 1;
    s32 sn = fsin(a->yaw), cs = fcos(a->yaw);
    s32 dy = (y8(t) + 110) - muz.y;
    V3 end = {
        muz.x + ((sn * clear_d) >> 14),
        muz.y + (d > 0 ? dy * clear_d / d : 0),
        muz.z + ((cs * clear_d) >> 14)
    };
    return col_los(&muz, &end);
}

// Pure integer squared-distance on-foot vehicle avoidance (zero raycasts, zero RAM).
static void bot_avoid_vehicles(const Actor *a, Cmd *c, int board_vi, s16 tr) {
    if (!nveh || actor_veh[a - act] >= 0) return;
    s32 ax_ = x8(a), ay_ = y8(a), az_ = z8(a);
    s32 sn = fsin(a->yaw), cs = fcos(a->yaw);
    s32 mvx = (sn * c->forward + cs * c->strafe) >> 14;
    s32 mvz = (cs * c->forward - sn * c->strafe) >> 14;
    for (int i = 0; i < nveh; i++) {
        const Vehicle *v = &veh[i];
        if (!v->alive) continue;
        s32 dy = (v->y >> 4) - ay_;
        if (dy < -256 || dy > 256) continue;
        s32 dx = (v->x >> 4) - ax_, dz = (v->z >> 4) - az_;
        s32 r = veh_bound8[v->type] + RADIUS8 + 80;
        if (dx > r || dx < -r || dz > r || dz < -r) continue;
        s32 d2 = dx * dx + dz * dz;
        if (d2 >= r * r) continue;
        if (a->target >= 0) c->jump = 0;
        if (i == board_vi) {
            s32 ex, ey, ez;
            veh_local_pos(v, veh_info[v->type].enter8[SEAT_DRIVER], &ex, &ey, &ez);
            s32 edx = ex - ax_, edz = ez - az_;
            if (edx * edx + edz * edz < d2) continue;
        }
        if (mvx * dx + mvz * dz <= 0) continue;
        s32 cross = mvx * dz - mvz * dx;
        s32 tx = cross >= 0 ? dz : -dz, tz = cross >= 0 ? -dx : dx;
        if (a->target >= 0) {
            s32 tf = (tx * sn + tz * cs) >> 14;
            s32 ts = (tx * cs - tz * sn) >> 14;
            c->forward = tf > 32 ? 1 : tf < -32 ? -1 : 0;
            c->strafe = ts > 32 ? 1 : ts < -32 ? -1 : 0;
        } else {
            u16 want = fatan2(tx, tz);
            s16 da = (s16)(want - a->yaw);
            c->turn = da > tr ? tr : da < -tr ? -tr : da;
            c->forward = 1;
            c->strafe = 0;
        }
        break;
    }
}

EWRAM_BSS volatile u16 dbg_passive;         // harness (reachtest, teleporttest): bots ignore enemies
static void bot_pick_goal(Actor *a) {
    int goal = -1;
    if (!det && dbg_goal[0] == 2 && a == &act[1] && dbg_goal[1] < NAV_NODES) {   // harness: a nav node (a jump-only ledge)
        plan_path(a, dbg_goal[1]);
        a->goal_t = 600;
        return;
    }
    if (!det && dbg_goal[0] == 1 && a == &act[1] && dbg_goal[1] < npick) {
        Pickup *g = &pick[dbg_goal[1]];
        plan_path(a, nearest_node(g->x, g->y, g->z));
        a->goal_t = 600;
        return;
    }
    // Prefer a power weapon or a weapon we lack, otherwise wander toward the action.
    int best = -1; s32 bd = 0x7FFFFFFF;
    for (int i = 0; i < npick; i++) {
        Pickup *p = &pick[i];
        if (!p->present) continue;
        if (p->dynamic && p->timer > 840) continue; // ignore just-dropped weapons
        int want = 0;
        if (p->kind < NUM_W && bot_wpn_rank[p->kind] >= 2) {
            if (a->weapon[0] != p->kind && a->weapon[1] != p->kind) {
                int r0 = a->weapon[0] < NUM_W ? bot_wpn_rank[a->weapon[0]] : 0;
                int r1 = a->weapon[1] < NUM_W ? bot_wpn_rank[a->weapon[1]] : 0;
                want = bot_wpn_rank[p->kind] > (r0 < r1 ? r0 : r1);
            }
        }
        else if (p->kind == K_PLASMA_NADE || p->kind == K_FRAG) want = (a->frags + a->plasmas) < 2;
        else if (p->kind == K_OVERSHIELD || p->kind == K_CAMO) want = 1;
        else if (p->kind == K_HEALTH) want = a->health < HEALTH_MAX;
        if (!want) continue;
        s32 d = dist8(p->x - x8(a), p->y - y8(a), p->z - z8(a)) + rng_range(1500);
        if (d < bd) { bd = d; best = i; }
    }
    if (best >= 0 && rng_range(3)) goal = nearest_node(pick[best].x, pick[best].y, pick[best].z);
    else {
        // Hunt only where an enemy was last seen or heard (no wallhack knowledge).
        if (a->known_tick && tick - a->known_tick < 300 && rng_range(4))
            goal = nearest_node(a->known_x, a->known_y, a->known_z);
        else goal = rng_range(NAV_NODES);
    }
    plan_path(a, goal);
    a->goal_t = 300 + rng_range(300);
}

// Test the hull corridor, rather than an infantry centre-line, before driving.
// Deterministic collision queries use the same source world as the vehicle; no
// teleport/position correction is used to get a driver through a blocked route.
static int bot_drive_clear(const Vehicle *v,u16 yaw) {
    s32 sn=fsin(yaw),cs=fcos(yaw),rad=veh_info[v->type].radius8;
    s32 speed=(v->vx<0?-v->vx:v->vx)+(v->vz<0?-v->vz:v->vz);
    s32 ahead=rad+128+(speed>>1),cy=v->y>>4;
    for (int side=-1;side<=1;side++) {
        s32 ox=(cs*rad*side)>>14,oz=(-sn*rad*side)>>14;
        V3 p={(v->x>>4)+ox,cy+veh_info[v->type].height8/2,(v->z>>4)+oz};
        V3 q={p.x+((sn*ahead)>>14),p.y,p.z+((cs*ahead)>>14)};
        s32 fy;
        // Follow the actual upcoming ground height. A horizontal eye ray
        // otherwise intersects ordinary uphill terrain and calls it a wall.
        // Prefer the current floor layer; only search higher for a rising road.
        int found=col_floor(q.x,cy+128,q.z,&fy,0);
        if ((!found || fy<cy-256) && !col_floor(q.x,cy+128+ahead/2,q.z,&fy,0)) return 0;
        if (fy<cy-256) return 0;
        q.y=fy+veh_info[v->type].height8/2;
        if (!col_los(&p,&q)) return 0;
    }
    for (int i=0;i<nveh;i++) {
        const Vehicle *other=&veh[i];
        if (other==v || !other->alive) continue;
        s32 dx=(other->x-v->x)>>4,dz=(other->z-v->z)>>4;
        s32 f=(dx*sn+dz*cs)>>14,r=(dx*cs-dz*sn)>>14;
        s32 width=rad+veh_info[other->type].radius8;
        if (f>0 && f<ahead+veh_info[other->type].radius8 && r>-width && r<width) return 0;
    }
    return 1;
}

static void bot_drive_route(Actor *a,Cmd *c,s16 turn_rate) {
    Vehicle *v=&veh[actor_veh[a-act]];
    s32 reach=vehicle_ai_destination8[v->type];
    if (!reach) reach=veh_info[v->type].radius8; // zero source AI radius: use the actual hull proxy
    if (reach<256) reach=256;
    s32 x=v->x>>4,z=v->z>>4,dx=0,dz=0;
    while (a->path_pos<a->path_len) {
        int node=APATH(a)[a->path_pos];
        dx=nav_nodes[node*3]-x;dz=nav_nodes[node*3+2]-z;
        if (dx*dx+dz*dz>=reach*reach) break;
        a->path_pos++;
    }
    if (a->path_pos>=a->path_len) {c->forward=0;return;}
    u16 want=fatan2(dx,dz);
    s16 aim=(s16)(want-a->yaw),hull=(s16)(want-v->yaw);
    c->turn=aim>turn_rate ? turn_rate : aim<-turn_rate ? -turn_rate : aim;
    // The driver can turn their view much faster than a jeep can turn its
    // hull. Throttle is based on hull heading, never the already-turned camera.
    c->forward=hull>-16384 && hull<16384 ? 1 : -1;
    c->strafe=0;
}

static void bot_blocked_route(Actor *a) {
    if (a->path_len>1) {
        int to=a->path_pos ? a->path_pos : 1;
        if (to<a->path_len) {
            a->bad_u=APATH(a)[to-1];a->bad_v=APATH(a)[to];a->bad_until=tick+300;
        }
    }
    a->path_len=0;a->think=10;
}

static void bot_drive_safely(Actor *a,Cmd *c) {
    int index=a-act,vi=actor_veh[index];
    if (vi<0 || actor_seat[index]!=SEAT_DRIVER || veh[vi].type==VT_TURRET) return;
    Vehicle *v=&veh[vi];
    if (v->type==VT_BANSHEE || !c->forward || (a->backoff>0 && c->forward>0)) return;
    if (c->forward<0) {
        if ((a->spare!=5 && a->spare!=6) || ((tick+index)&3)==0)
            a->spare=bot_drive_clear(v,(u16)(v->yaw+32768)) ? 5 : 6;
        if (a->spare==6) {c->forward=0;c->strafe=0;bot_blocked_route(a);a->backoff=0;}
        return;
    }
    // Stagger the corridor probes at 7.5 Hz. The look-ahead includes eight
    // ticks of travel, so this does not require three ray/floor sets every tick.
    if (a->spare<1 || a->spare>4 || ((tick+index)&3)==0) {
        if (bot_drive_clear(v,v->yaw)) a->spare=1;
        else {
            int left=bot_drive_clear(v,(u16)(v->yaw-8192));
            int right=bot_drive_clear(v,(u16)(v->yaw+8192));
            a->spare=left && !right ? 2 : !left && right ? 3 :
                left ? (c->turn<0 ? 2 : c->turn>0 ? 3 : (a->stuck_n&1)?2:3) : 4;
        }
    }
    if (a->spare==1) return;
    // Keep steering toward a clear corridor while braking. Both blocked: use
    // the ordinary backed-off/replan state, not the infantry strafe shortcut.
    c->forward=0;c->strafe=0;
    if (a->spare!=4) {
        c->turn=a->spare==2 ? -1300 : 1300;
        if (VT_IS_HOG(v->type) || v->type==VT_RWARTHOG) {
            if (bot_drive_clear(v,(u16)(v->yaw+32768))) c->forward=-1;
            else {bot_blocked_route(a);a->spare=0;}
        }
    } else {
        bot_blocked_route(a);
        a->backoff=12;a->back_strafe=0;
        a->spare=0;
    }
}

static void bot_think(Actor *a, Cmd *c) {
    static const u8 react_ticks[4] = { 22, 13, 8, 4 };
    static const u16 aim_error[4] = { 2600, 1500, 900, 450 };
    static const u16 turn_rate[4] = { 900, 1300, 1800, 2600 };
    int diff = setup.difficulty;
    int idx = a - act;
    *c = (Cmd){ 0 };
    if (!a->alive) return;
    int vseat = actor_veh[idx];
    // Perception, staggered across bots.
    if (dbg_passive && !det) a->target = -1;
    else if (((tick + idx) & 3) == 0) {
        int best = -1; s32 bd = 26 * 256;
        for (int i = 0; i < nact; i++) {
            Actor *t = &act[i];
            if (t == a || !t->alive) continue;
            s32 dx = x8(t) - x8(a), dz = z8(t) - z8(a);
            s32 d = (s32)isqrt((u32)(dx * dx + dz * dz));
            if (camo_vis(t) < 128 && d > 512) continue;   // camouflaged: seen only within 2 units or while revealed
            s16 ang = (s16)(fatan2(dx, dz) - a->yaw);
            int in_fov = (ang > -12000 && ang < 12000) || d < 600 || (a->last_attacker == i && a->shield_delay > 120);
            if (!in_fov || d >= bd) continue;
            if (!actor_los(a, t, 1)) continue;
            best = i; bd = d;
        }
        if (best >= 0) { Actor *t = &act[best]; a->known_x = x8(t); a->known_y = y8(t); a->known_z = z8(t); a->known_tick = tick; }
        if (best != a->target) { a->target = best; a->react = react_ticks[diff] + rng_range(6); }
    }
    if (a->react > 0) a->react--;
    // Swap off an empty weapon.
    int w = a->weapon[a->cur];
    int board_vi = -1;
    if (w != W_NONE && a->mag[a->cur] == 0 && a->reserve[a->cur] == 0 && a->weapon[a->cur ^ 1] != W_NONE) c->swap = 1;
    if (a->target >= 0 && act[a->target].alive) {
        Actor *t = &act[a->target];
        s32 dx = x8(t) - x8(a), dz = z8(t) - z8(a);
        s32 d = (s32)isqrt((u32)(dx * dx + dz * dz));
        if ((tick & 15) == idx) a->aim_err = rng_range(aim_error[diff] * 2) - aim_error[diff];
        u16 want = fatan2(dx, dz) + a->aim_err;
        s16 diffang = (s16)(want - a->yaw);
        s16 tr = turn_rate[diff];
        c->turn = diffang > tr ? tr : diffang < -tr ? -tr : diffang;
        {   // look at the target's chest (presentation and humans' views only: bots' shots keep autoaim)
            s32 pw = (s16)fatan2(y8(t) + 100 - y8(a) - EYE8, d);
            if (pw > PITCH_MAX) pw = PITCH_MAX; else if (pw < -PITCH_MAX) pw = -PITCH_MAX;
            s32 dp = pw - a->pitch;
            c->pitch_d = dp > 400 ? 400 : dp < -400 ? -400 : dp;
        }
        int pref = w != W_NONE ? wdefs[w].pref_range * 256 : 2048;
        c->forward = d > pref + 256 ? 1 : d < pref - 512 ? -1 : 0;
        // Close-quarters aggressiveness: press in for melee when enemy shields are down
        // or while reloading/overheated at short range (never backpedal out of melee).
        if (vseat < 0 && actor_veh[a->target] < 0 && d < 384 &&
            (t->shield <= 0 || a->reload > 0 || a->overheat || w == W_SHOTGUN || w == W_FLAME))
            c->forward = 1;
        if (--a->strafe_t <= 0) { a->strafe_dir = rng_range(3) - 1; a->strafe_t = 15 + rng_range(30); }
        c->strafe = a->strafe_dir;
        if (vseat >= 0) {                                // driving: no strafing; an unarmed Warthog rams
            c->strafe = 0;
            int vt = veh[vseat].type;
            if (actor_seat[idx] == SEAT_DRIVER && veh_info[vt].gun_seat != SEAT_DRIVER) c->forward = 1;
            else if (actor_seat[idx] == SEAT_DRIVER) c->forward=d>12*256 ? 1 : 0;
        }
        if (a->react == 0) {
            s16 err = (s16)(want - a->yaw - c->turn);
            // Close-quarters melee: on-foot bot vs on-foot target within lunge reach.
            s32 dy_m = y8(t) - y8(a);
            if (vseat < 0 && actor_veh[a->target] < 0 && d < 225 && dy_m > -110 && dy_m < 110 &&
                err > -4500 && err < 4500 && a->cooldown == 0 && actor_los(a, t, 1)) {
                c->melee = 1;
            } else {
                // Engagement ranges: short-range weapons hold fire until close;
                // explosive launchers (Rocket & Fuel Rod) do not self-blast point-blank;
                // plasma pistol is tapped.
                int ok = w == W_NONE || !wdefs[w].engage || d <= wdefs[w].engage * 256;
                if ((w == W_FUELROD || w == W_ROCKET) && d < 3 * 256) {
                    ok = 0;
                    int ow = a->weapon[a->cur ^ 1];
                    if (vseat < 0 && ow < NUM_W && ow != W_ROCKET && ow != W_FUELROD &&
                        (a->mag[a->cur ^ 1] > 0 || a->reserve[a->cur ^ 1] > 0)) c->swap = 1;
                }
                // Opportunistically swap to an off-hand power/close weapon suited to range.
                if (vseat < 0 && !c->swap && a->cooldown == 0) {
                    int ow = a->weapon[a->cur ^ 1];
                    if (ow < NUM_W && (a->mag[a->cur ^ 1] > 0 || a->reserve[a->cur ^ 1] > 0)) {
                        int want_swap = 0;
                        if ((ow == W_SHOTGUN || ow == W_FLAME) && d < 3 * 256 && w != W_SHOTGUN && w != W_FLAME) want_swap = 1;
                        else if (w < NUM_W && bot_wpn_rank[ow] > bot_wpn_rank[w] && !(ow == W_ROCKET && d < 3 * 256) && !(ow == W_FUELROD && d < 3 * 256)) want_swap = 1;
                        if (want_swap) c->swap = 1;
                    }
                }
                if (ok && err > -2500 && err < 2500) {
                    int ready = (vseat >= 0) ? (veh[vseat].cooldown <= 4) : (a->cooldown <= 1);
                    int clear = ready ? bot_fire_clear(a, t, w, vseat, d) : los_ok[idx][a->target];
                    if (clear) {
                        c->fire = 1; c->fire_hit = (tick & 3) == 0 || (w != W_NONE && wdefs[w].automatic);
                        if (w == W_PPISTOL) c->fire = c->fire_hit;
                        if (vseat>=0 && actor_seat[idx]==veh_info[veh[vseat].type].gun_seat) {
                            // Mounted triggers use the vehicle's cadence, independent of
                            // whichever infantry weapon the rider happens to carry.
                            c->fire=1;c->fire_hit=(tick&3)==0;
                            if (veh[vseat].type==VT_SCORPION) c->grenade=1;
                            else if (veh[vseat].type==VT_BANSHEE && d>4*256) c->grenade=1;
                        }
                    }
                }
                if (vseat < 0 && (a->frags || a->plasmas) && d > 768 && d < 3000 &&
                    los_ok[idx][a->target] && rng_range(180) == 0 && bot_fire_clear(a, t, W_NONE, -1, d)) {
                    if (a->plasmas && (!a->frags || d < 7 * 256)) a->nade_type = 1;
                    else a->nade_type = 0;
                    c->grenade = 1;
                }
            }
        }
        if (rng_range(90) == 0) c->jump = 1;
        a->path_len = 0;
    } else {
        c->pitch_d = a->pitch > 400 ? -400 : a->pitch < -400 ? 400 : -a->pitch;   // level the view
        // Unreachable or trivial goals used to replan every tick; back off instead.
        if (a->path_pos >= a->path_len || --a->goal_t <= 0) {
            if (a->think > 0) a->think--;
            else if (bot_plan_tick != tick || (!det && dbg_goal[0])) {
                bot_pick_goal(a); if (a->path_len <= 1) a->think = 10;
            }
        }
        if (a->path_pos < a->path_len) {
            if (vseat < 0) bot_follow(a, c, turn_rate[diff]);   // on foot: edge kinds (jump, ladder, teleport)
            else if (actor_seat[idx]==SEAT_DRIVER) bot_drive_route(a,c,turn_rate[diff]);
        }
        // On foot with nothing to fight: take a ground vehicle's free driver seat
        // within 14 units (walk straight at it; START when in reach).
        if (vseat < 0 && veh_wait[idx] == 0 && !(dbg_passive && !det)) {   // harness-held passive bots stay on foot
            int best = bot_veh_want[idx];
            int need_scan = ((tick + idx) & 7) == 0;
            if (best >= 0 && best < nveh) {
                const Vehicle *v = &veh[best];
                s32 dx = (v->x >> 4) - x8(a), dz = (v->z >> 4) - z8(a), dy = (v->y >> 4) - y8(a);
                if (!v->alive || v->seat[SEAT_DRIVER] >= 0 || dy <= -300 || dy >= 300 || dx * dx + dz * dz >= 14 * 256 * 14 * 256) {
                    best = -1; bot_veh_want[idx] = -1; need_scan = 1;
                }
            } else best = -1;
            if (need_scan && nveh) {
                int cidx[2] = { -1, -1 }; s32 cd[2] = { 14 * 256 * 14 * 256, 14 * 256 * 14 * 256 };
                s32 ax0 = x8(a), ay0 = y8(a), az0 = z8(a);
                for (int i = 0; i < nveh; i++) {
                    const Vehicle *v = &veh[i];
                    if (!v->alive || v->seat[SEAT_DRIVER] >= 0 || v->type == VT_BANSHEE || v->type == VT_TURRET || !(veh_info[v->type].anim_seats & 1)) continue;
                    s32 dy = (v->y >> 4) - ay0;
                    if (dy <= -300 || dy >= 300) continue;
                    s32 dx = (v->x >> 4) - ax0, dz = (v->z >> 4) - az0;
                    s32 d = dx * dx + dz * dz;
                    if (d < cd[0]) { cd[1] = cd[0]; cidx[1] = cidx[0]; cd[0] = d; cidx[0] = i; }
                    else if (d < cd[1]) { cd[1] = d; cidx[1] = i; }
                }
                best = -1;
                V3 from = { ax0, ay0 + EYE8, az0 };
                for (int k = 0; k < 2 && cidx[k] >= 0; k++) {
                    const Vehicle *v = &veh[cidx[k]];
                    V3 to = { v->x >> 4, (v->y >> 4) + 128, v->z >> 4 };
                    if (col_los(&from, &to)) { best = cidx[k]; break; }
                }
                bot_veh_want[idx] = (s8)best;
            }
            if (best >= 0) {                             // walk to the driver's entry point, stop there, enter
                board_vi = best;
                const Vehicle *v = &veh[best];
                s32 ex, ey, ez;
                veh_local_pos(v, veh_info[v->type].enter8[SEAT_DRIVER], &ex, &ey, &ez);
                s32 dx = ex - x8(a), dz = ez - z8(a);
                s16 diffang = (s16)(fatan2(dx, dz) - a->yaw);
                s16 tr = turn_rate[diff];
                c->turn = diffang > tr ? tr : diffang < -tr ? -tr : diffang;
                c->forward = (diffang > -9000 && diffang < 9000 && dx * dx + dz * dz > 128 * 128) ? 1 : 0;
                c->strafe = 0;
                int st;
                if (veh_near(a, &st) == best && st == SEAT_DRIVER) c->vuse = 1;
            }
        }
        // Grab a better weapon we're standing on (checked every other tick).
        int pi = (vseat < 0 && a->cooldown == 0 && ((tick + idx) & 1) == 0) ? near_weapon_pickup(a) : -1;
        if (pi >= 0) {
            int pk = pick[pi].kind;
            int forced = (!det && dbg_goal[0] == 1 && idx == 1 && pi == dbg_goal[1]);
            int fresh_drop = pick[pi].dynamic && pick[pi].timer > 840;
            if (forced) c->pickup = 1;
            else if (!fresh_drop && pk < NUM_W && bot_wpn_rank[pk] >= 2) {
                int cur_r = a->weapon[a->cur] < NUM_W ? bot_wpn_rank[a->weapon[a->cur]] : 0;
                int oth_r = a->weapon[a->cur ^ 1] < NUM_W ? bot_wpn_rank[a->weapon[a->cur ^ 1]] : 0;
                if (a->weapon[1] == W_NONE || bot_wpn_rank[pk] > cur_r) c->pickup = 1;
                else if (bot_wpn_rank[pk] > oth_r) c->swap = 1; // swap starter into cur slot first
            }
        }
    }
    if (vseat < 0) bot_avoid_vehicles(a, c, board_vi, turn_rate[diff]);
    bot_drive_safely(a,c);
    {   // Teleporter exits: a bot warned by a blocked teleport (its telefrag count rising) moves off
        // the pad at once; one standing on any exit keeps moving.
        ActorX *x = AX(a);
        const s16 *T = map_cur.tp;
        int on = -1;
        if (x->telefrag > 0 && x->block_tp != 255) on = x->block_tp;
        else for (int i = 0; i < map_cur.n_tp; i++)
            if ((T[i * 5 + 4] & 0xFF) == 2 && tp_d2(&T[i * 5], x8(a), y8(a), z8(a)) < (2 * RADIUS8 + 26) * (2 * RADIUS8 + 26)) { on = i; break; }
        if (on >= 0) {
            s32 dx = x8(a) - T[on * 5], dz = z8(a) - T[on * 5 + 2];
            u16 away = (dx | dz) ? fatan2(dx, dz) : (u16)(T[on * 5 + 3]);
            s16 da = (s16)(away - a->yaw);
            c->turn = da > 2600 ? 2600 : da < -2600 ? -2600 : da;
            c->forward = 1; c->strafe = 0;
        }
    }
    // Unsticking: no progress for 1 s while walking -> back off for 0.4 s,
    // strafing away from the wall in front, avoid the route edge for 10 s and
    // replan; three times in a row -> a fresh random goal.
    if (a->backoff > 0) {
        a->backoff--;
        c->forward = -1; c->strafe = a->back_strafe; c->fire = c->fire_hit = 0;
        if (vseat>=0 && actor_seat[idx]==SEAT_DRIVER) {c->strafe=0;bot_drive_safely(a,c);}
        return;
    }
    if (AX(a)->lift) { a->stuck_t = 0; a->stuck_x = x8(a); a->stuck_z = z8(a); }   // riding a ladder lift is progress
    if (++a->stuck_t >= 30) {
        s32 mx = x8(a) - a->stuck_x, mz = z8(a) - a->stuck_z;
        if ((c->forward > 0 || (vseat>=0 && c->forward<0)) && mx * mx + mz * mz < 20 * 20) {
            dbg_stuck++;
            s32 sn = fsin(a->yaw), cs = fcos(a->yaw);
            V3 p = { x8(a), y8(a) + 90, z8(a) }, q = { x8(a) + (sn >> 6), y8(a) + 90, z8(a) + (cs >> 6) }, h, n;
            s32 lat = 0;
            if (col_ray(&p, &q, &h, &n)) lat = (n.x * cs - n.z * sn) >> 14;   // wall normal along our right
            a->back_strafe = lat > 0 ? 1 : lat < 0 ? -1 : (rng_range(2) ? 1 : -1);
            a->backoff = 12;
            if (a->path_pos < a->path_len) {
                a->bad_v = APATH(a)[a->path_pos];
                a->bad_u = a->path_pos > 0 ? APATH(a)[a->path_pos - 1] : nearest_node(x8(a), y8(a), z8(a));
                a->bad_until = tick + 300;
            }
            if (++a->stuck_n >= 3) { a->stuck_n = 0; plan_path(a, rng_range(NAV_NODES)); a->goal_t = 300; }
            else a->path_len = 0;                       // replan around the bad edge
        } else if (c->forward) a->stuck_n = 0;
        a->stuck_t = 0; a->stuck_x = x8(a); a->stuck_z = z8(a);
    }
}

// ---------------------------------------------------------------- player
// Zoom levels per weapon, after the source tags: pistol, rocket and fuel rod 2x, sniper 2x then 8x.
static int zoom_levels(const Actor *a) {
    int w = a->weapon[a->cur];
    return w == W_SNIPER ? 3 : (w == W_PISTOL || w == W_ROCKET || w == W_FUELROD) ? 2 : 1;
}
static int zoom_mult(const Actor *a) {
    if (!a->zoom) return 1;
    return a->weapon[a->cur] == W_SNIPER && a->zoom == 2 ? 8 : 2;
}
static u8 radial_disabled(const Actor *a) {
    u8 m = 0;
    if (zoom_levels(a) == 1) m |= 1 << W_RZOOM;
    // Selection is independent of stock; throwing still checks the selected count.
    if (profile.sandbox_radial && !link_match.active && actor_veh[a - act] >= 0) m |= 1 << W_RPAUSE;
    return m;
}

// ---------------------------------------------------------------- command words
// Every human's input reaches the sim as two 16-bit words per tick (one u32:
// low | high << 16), built on its own console and decoded identically on every
// console. Both have bit 15 set and carry the stream sequence in bits 0-2 (net.c):
//   low:  3-4 forward (1 fwd, 2 back); 5-6 strafe (1 right, 2 left); 7 fire held;
//         8 fire pressed; 9 jump; 10-13 action (radial wedge, swap, grenade
//         throw, melee, use); 14 pitch change sign. "Pressed" without "held"
//         (which no layout sends otherwise) means pressed + held with no
//         point-blank smart melee: the HALO layout melees on its own button.
//   high: 3-10 turn (bit 10 sign, 3-9 magnitude 0..126); 11-14 pitch change magnitude 0..15
// Turn and pitch change are analog, piecewise linear: fine steps for slow aim,
// coarse ones for fast turns. Everything that shapes them (D-pad turn
// acceleration, motion aim, sensitivity, invert, aim slowdown, rotational
// tracking, auto-level) runs on the local console; the sim applies the values.
// Radial and pause state stay local too; only the chosen action travels.
enum { ACT_NONE, ACT_SWAP, ACT_ZOOM, ACT_NADE_TYPE, ACT_FLASH, ACT_CROUCH, ACT_USE, ACT_MELEE, ACT_THROW, ACT_SECONDARY, ACT_SANDBOX };
#define W_FWD(v)   ((v) << 3)
#define W_STR(v)   ((v) << 5)
#define W_FIRE     0x0080
#define W_FIRE_HIT 0x0100
#define W_JUMP     0x0200
#define W_ACT(v)   ((v) << 10)
#define W_PSIGN    0x4000
#define W_TURN(c)  ((u32)(c) << 19)             // high word bits 3-10
#define W_PMAG(m)  ((u32)(m) << 27)             // high word bits 11-14

// Turn per tick (binary angle): 4 per step up to 256, then 20 per step (max 1496).
static s32 turn_of(int c) { int m = c & 127; s32 v = m <= 64 ? m * 4 : 256 + (m - 64) * 20; return (c & 128) ? -v : v; }
static int turn_code(s32 want) {
    int neg = want < 0; s32 a = neg ? -want : want;
    int m = a <= 256 ? (a + 1) >> 2 : 64 + (a - 256 + 9) / 20;   // halves round down: a carried residual cannot flip-flop
    if (m > 126) m = 126;
    return m ? (neg ? 128 | m : m) : 0;
}
// Pitch change per tick: 12 per step up to 72, then 48 per step (max 504).
// Every step is a multiple of 12, and so is PITCH_MAX, so auto-level reaches 0.
static s32 pitch_of(int m, int neg) { s32 v = m <= 6 ? m * 12 : 72 + (m - 6) * 48; return neg ? -v : v; }
static u32 pitch_bits(s32 want) {
    int neg = want < 0; s32 a = neg ? -want : want;
    int m = a <= 72 ? (a + 5) / 12 : 6 + (a - 72 + 23) / 48;
    if (m > 15) m = 15;
    return m ? W_PMAG(m) | (neg ? W_PSIGN : 0) : 0;
}

static u8 ui_fire_latch, ui_pending;          // local console only
// HALO layout, local: START held ticks, START+SELECT combo latch (no tap
// action or swap until both are released), scoreboard peek while START is held.
#define START_TAP_TICKS  6                    // released sooner: reload / pick up
#define START_PEEK_TICKS 12                   // held this long: scoreboard
static u8 st_t, st_combo, score_peek;
static int pause_pressed(void) {
    if (profile.layout != LAYOUT_HALO) return (key_hit & KEY_START) != 0;
    u16 k = key_held, h = key_hit;
    if ((key_chords & INPUT_CHORD_ST) || ((k & KEY_START) && (k & KEY_SELECT) && (h & (KEY_START | KEY_SELECT)))) {
        st_combo = 1; radial_cancel(); score_peek = 0;
        return 1;
    }
    return 0;
}
static u32 cmd_words[MAX_ACTORS];             // this tick's command per human

// ---- local look shaping (this console only; reads sim state, never writes it)
static u8 lk_hold, lk_on, lk_probe, lk_fresh; // D-pad turn held (acceleration); reticle on target; probe phase
static s8 lk_tgt = -1;                        // aim assist target under the reticle
static u16 lk_bear;                           // its bearing last tick (rotational tracking)
static s16 lk_frac;                           // turn quantisation carried to the next tick
static s32 lk_pred;                           // the sim's pitch once every command sent so far has run
EWRAM_BSS static s16 lk_pred_at[64];          // lk_pred after the command for tick t
EWRAM_BSS volatile s16 dbg_aim[8];            // harness readout: pitch, yaw, pitch_px, turn sent, on target, pitch change sent, target

static void lk_reset(void) {
    lk_hold = lk_on = lk_probe = 0; lk_tgt = -1; lk_frac = 0; lk_pred = 0;
    for (int i = 0; i < 64; i++) lk_pred_at[i] = 0;
}

static s32 clamp_pitch(s32 p) { return p > PITCH_MAX ? PITCH_MAX : p < -PITCH_MAX ? -PITCH_MAX : p; }

// A command for tick t that build_word did not make (neutral while paused).
static void lk_neutral(u32 t) { lk_pred_at[t & 63] = lk_pred; }

// Motion aim: gyro -> turn rate; tilt -> pitch (position, neutral = level);
// TILT FULL also turns from left/right tilt past a dead zone. Gains are per
// sensitivity step (1..10, 5 = default); hardware scaling is untested.
static void motion_look(const Actor *a, s32 *turn, s32 *want, int *look) {
    int m = profile.motion_mode, sens = profile.motion_sens, zm = zoom_mult(a);
    if (m == MOTION_GYRO_TURN && motion_gyro_ok()) {
        s32 g = profile.invert_x ? -motion.gyro_z : motion.gyro_z;
        g = g > 6 ? g - 6 : g < -6 ? g + 6 : 0;            // dead zone
        *turn += g * sens * 7 / (5 * zm);                   // 200 counts at sensitivity 5: 1400 per tick
    }
    if (m >= MOTION_TILT_LOOK && motion_tilt_ok()) {
        s32 ty = profile.invert_y ? motion.tilt_y : -motion.tilt_y;   // window: top away from you looks down
        ty = ty > 8 ? ty - 8 : ty < -8 ? ty + 8 : 0;
        *want = clamp_pitch(ty * sens * PITCH_MAX / (5 * 256));       // 256 counts at sensitivity 5: full pitch
        *look = 1;
        if (m == MOTION_TILT_FULL) {
            s32 tx = profile.invert_x ? -motion.tilt_x : motion.tilt_x;
            tx = tx > 40 ? tx - 40 : tx < -40 ? tx + 40 : 0;          // turning starts past a dead zone
            *turn += tx * sens * 7 / (5 * zm);
        }
    }
}

// The nearest target (by angle) inside the slowdown cone with a clear line,
// for aim slowdown and rotational tracking. Read-only LOS (store = 0).
static int lk_probe_target(Actor *a, s32 cone, s32 range8) {
    u8 cand[MAX_ACTORS]; s32 ca[MAX_ACTORS]; int nc = 0;
    s32 ps = pitch_slope(a);
    for (int i = 0; i < nact; i++) {
        Actor *t = &act[i];
        if (t == a || !t->alive) continue;
        s32 dx = x8(t) - x8(a), dz = z8(t) - z8(a);
        s32 d = (s32)isqrt((u32)(dx * dx + dz * dz));
        if (d > range8 || d < 8) continue;
        s16 ang = (s16)(fatan2(dx, dz) - a->yaw);
        s32 aa = ang < 0 ? -ang : ang;
        s32 c = cone + (d < 768 ? (768 - d) * 2 : 0);
        if (aa >= c) continue;
        if (!a->auto_pitch) {
            s32 dv = ((y8(t) + 100 - y8(a) - EYE8) << 12) / d - ps; if (dv < 0) dv = -dv;
            if (dv > ((c * 100) >> 8) + (90 << 12) / d) continue;
        }
        int k = nc++;
        while (k > 0 && ca[k - 1] > aa) { ca[k] = ca[k - 1]; cand[k] = cand[k - 1]; k--; }
        ca[k] = aa; cand[k] = i;
    }
    for (int k = 0; k < nc; k++) if (actor_los(a, &act[cand[k]], 0)) return cand[k];
    return -1;
}

// Aim slowdown (turn x 0.4-0.7 while the reticle is on an enemy) and, at
// HIGH/MAX, rotational tracking (part of a strafing target's angular speed is
// added to the turn). Humans only, from this console's assist settings.
static void lk_aim(Actor *a, s32 *turn) {
    const AssistLv *L = &assist_lv[a->assist];
    lk_on = 0;
    if (a->assist == ASSIST_OFF) { lk_tgt = -1; return; }
    int w = a->weapon[a->cur];
    s32 range = w != W_NONE ? wdefs[w].range8 : 30 * 256;
    s32 cone = ((w != W_NONE ? wdefs[w].autoaim : 900) * L->cone >> 8) * 3 / 2;   // a little wider than the autoaim cone
    if (++lk_probe >= 4 || (lk_tgt >= 0 && !act[lk_tgt].alive)) {
        lk_probe = 0;
        int t = lk_probe_target(a, cone, range);
        if (t != lk_tgt) lk_fresh = 1;
        lk_tgt = t;
    }
    if (lk_tgt < 0) return;
    Actor *t = &act[lk_tgt];
    s32 dx = x8(t) - x8(a), dz = z8(t) - z8(a);
    s32 d = (s32)isqrt((u32)(dx * dx + dz * dz));
    u16 bear = fatan2(dx, dz);
    s16 db = (s16)(bear - lk_bear);
    lk_bear = bear;
    s16 ang = (s16)(bear - a->yaw);
    s32 aa = ang < 0 ? -ang : ang;
    if (aa >= cone + (d < 768 ? (768 - d) * 2 : 0)) { lk_fresh = 1; return; }
    lk_on = 1;
    if (profile.aim_slowdown) *turn = *turn * L->slow / 256;
    if (L->track && !lk_fresh && db > -1500 && db < 1500) *turn += db * L->track / 256;
    lk_fresh = 0;
}

// Local console: keys and sensors -> command for tick t. Reads sim state only.
static u32 build_word(Actor *a, u32 t) {
    // Pitch prediction: correct for whatever the sim did that we did not
    // predict (death, respawn, a clamp), for this and the in-flight commands.
    s32 e = a->pitch - lk_pred_at[tick & 63];
    if (e) { lk_pred += e; for (u32 k = tick + 1; k < t; k++) lk_pred_at[k & 63] += e; }
    if (!a->alive) { lk_hold = 0; lk_frac = 0; lk_tgt = -1; lk_neutral(t); return NET_NEUTRAL2; }
    u32 w = NET_NEUTRAL2;
    u16 k = key_held, h = key_hit;
    // Simulated sensor: while the layout's modifier is held the D-pad is the tilt, not movement.
    int simtilt = profile.motion_sim && profile.motion_mode != MOTION_OFF && controls_sim_modifier(k);
    int tdir, act = ACT_NONE, use = 0;
    if (simtilt) tdir = 0;
    else w |= W_FWD((k & KEY_UP) ? 1 : (k & KEY_DOWN) ? 2 : 0);
    if (profile.layout == LAYOUT_HALO) {
        // HALO: R fire, L grenade, B melee, A jump; with A held (after the
        // jump) or when the sensor turns, D-pad left/right strafes.
        int lr = simtilt ? 0 : (k & KEY_RIGHT) ? 1 : (k & KEY_LEFT) ? -1 : 0;
        int sensor_turns = profile.motion_mode == MOTION_GYRO_TURN || profile.motion_mode == MOTION_TILT_FULL;
        if (sensor_turns || (k & KEY_A)) { w |= W_STR(lr > 0 ? 1 : lr < 0 ? 2 : 0); tdir = 0; }
        else tdir = lr;
        if (ui_fire_latch) { if (!(k & KEY_R)) ui_fire_latch = 0; }
        else if (h & KEY_R) w |= W_FIRE_HIT;           // pressed: decoded as pressed + held, no smart melee
        else if (k & KEY_R) w |= W_FIRE;
        if ((h & KEY_A) && !simtilt) w |= W_JUMP;
        if (actor_veh[local_player] >= 0 && (k & KEY_L)) act = ACT_SECONDARY;
        else if (h & KEY_L) act = ACT_THROW;
        if ((h & KEY_B) && !simtilt && !(k & KEY_SELECT)) { if (act) ui_pending = ACT_MELEE; else act = ACT_MELEE; }
        // START: tap = reload / pick up (on release), hold = scoreboard; START + SELECT = pause (pause_pressed).
        if (k & KEY_START) { st_t=key_start_age>=510 ? 255 : key_start_age/2; if (!st_t) st_t=1; if (k & KEY_SELECT) st_combo=1; }
        else {                                         // released (or tapped between two ticks: edge only)
            if ((st_t || (h & KEY_START)) && key_start_age <= START_TAP_TICKS*2 && !st_combo) use = 1;
            st_t = 0; st_combo = 0;
        }
        score_peek = (k & KEY_START) && key_start_age >= START_PEEK_TICKS*2 && !st_combo;
    } else {
        // CLASSIC: A fire (smart melee point-blank), B jump, L/R strafe, L+R grenade.
        int both = (k & KEY_L) && (k & KEY_R);
        int chord = (key_chords & INPUT_CHORD_LR) || (both && (h & (KEY_L | KEY_R)));
        if (!both && !simtilt) w |= W_STR((k & KEY_R) ? 1 : (k & KEY_L) ? 2 : 0);
        tdir = simtilt ? 0 : (k & KEY_RIGHT) ? 1 : (k & KEY_LEFT) ? -1 : 0;
        if (ui_fire_latch) { if (!(k & KEY_A)) ui_fire_latch = 0; }
        else if (h & KEY_A) w |= W_FIRE | W_FIRE_HIT;  // a press always counts as held (a tap shorter than a tick)
        else if (k & KEY_A) w |= W_FIRE;
        if (h & KEY_B) w |= W_JUMP;
        if ((both || chord) && actor_veh[local_player] >= 0) act = ACT_SECONDARY;
        else if (chord) act = ACT_THROW;
        score_peek = 0;
    }
    int r = radial_input(k, h, radial_disabled(a), profile.sandbox_radial && !link_match.active);
    int still = radial_open;                            // pad is neutral while the ring is up; the match keeps running
    if (still) { w = NET_NEUTRAL2; act = ACT_NONE; tdir = 0; }
    static const u8 rad_act[RAD_SANDBOX + 1] = { [RAD_SWAP] = ACT_SWAP, [RAD_ZOOM] = ACT_ZOOM, [RAD_GRENADE] = ACT_NADE_TYPE,
        [RAD_FLASHLIGHT] = ACT_FLASH, [RAD_CROUCH] = ACT_CROUCH, [RAD_RELOAD] = ACT_USE, [RAD_MELEE] = ACT_MELEE,
        [RAD_SANDBOX] = ACT_SANDBOX };
    int ra = r >= 0 && r <= RAD_SANDBOX ? rad_act[r] : 0;
    if (r == RAD_PAUSE) { paused = 1; pause_sel = 0; }
    if (ra) { if (act) ui_pending = act; act = ra; }       // two actions in one tick: the throw waits a tick
    else if (!act && ui_pending) { act = ui_pending; ui_pending = 0; }
    if (use && !still) { if (act) ui_pending = ACT_USE; else act = ACT_USE; }
    // Turn: the D-pad accelerates as before (570 .. 1340 per tick), plus motion.
    s32 turn = 0, want = 0; int look = 0;
    if (tdir) { if (lk_hold < 12) lk_hold++; turn = tdir * (500 + lk_hold * 70); } else lk_hold = 0;
    if (profile.motion_mode != MOTION_OFF && !still) motion_look(a, &turn, &want, &look);
    if (!still) lk_aim(a, &turn); else lk_on = 0;
    turn += lk_frac;
    int tc = turn_code(turn);
    s32 tq = turn_of(tc), fr = turn - tq;
    lk_frac = fr > 32 ? 32 : fr < -32 ? -32 : fr;
    // Pitch: toward the tilt pose, else back to level (CE-style auto-level).
    s32 dp;
    if (look) dp = want - lk_pred;
    else { dp = -lk_pred / 16; if (lk_pred && dp > -12 && dp < 12) dp = lk_pred > 0 ? -12 : 12; }
    u32 pb = pitch_bits(dp);
    s32 dq = pitch_of((pb >> 27) & 15, pb & W_PSIGN);
    lk_pred = clamp_pitch(lk_pred + dq);
    lk_pred_at[t & 63] = lk_pred;
    dbg_aim[3] = tq; dbg_aim[4] = lk_on; dbg_aim[5] = dq; dbg_aim[6] = lk_tgt;
    return w | W_ACT(act) | W_TURN(tc) | pb;
}

// Every console: command -> Cmd for actor a (deterministic; may change a's sim state).
static void decode_cmd(Actor *a, u32 w, Cmd *c) {
    *c = (Cmd){ 0 };
    if (!a->alive) return;
    u16 lo = (u16)w, hi = (u16)(w >> 16);
    int f = (lo >> 3) & 3, st = (lo >> 5) & 3;
    c->forward = f == 1 ? 1 : f == 2 ? -1 : 0;
    c->strafe = st == 1 ? 1 : st == 2 ? -1 : 0;
    c->turn = turn_of((hi >> 3) & 0xFF);
    c->pitch_d = pitch_of((hi >> 11) & 15, lo & W_PSIGN);
    c->fire = (lo & W_FIRE) != 0; c->fire_hit = (lo & W_FIRE_HIT) != 0; c->jump = (lo & W_JUMP) != 0;
    if (c->fire_hit && !c->fire) { c->fire = 1; c->nosmart = 1; }
    u8 off = radial_disabled(a);
    switch ((lo >> 10) & 15) {
    case ACT_SWAP: if (actor_veh[a - act] >= 0) c->vuse = 3; else c->swap = 1; break;
    case ACT_ZOOM: if (!(off & (1 << W_RZOOM))) a->zoom = (a->zoom + 1) % zoom_levels(a); break;
    case ACT_NADE_TYPE: if (!(off & (1 << W_RGRENADE))) { a->nade_type ^= 1; if (LOCAL(a)) sfx(SFX_MENU_MOVE, 0); } break;
    case ACT_FLASH: a->flashlight ^= 1; if (LOCAL(a)) sfx(SFX_MENU_MOVE, 0); break;
    case ACT_CROUCH: a->crouch ^= 1; break;
    case ACT_USE:
        if (actor_veh[a - act] >= 0) c->vuse = 2;
        else if (veh_near(a, 0) >= 0) c->vuse = 1;       // (veh_wait only paces bots)
        else if (veh_flippable(a) >= 0) c->vuse = 4;
        else if (near_weapon_pickup(a) >= 0) c->pickup = 1; else c->reload = 1;
        break;
    case ACT_MELEE: c->melee = 1; break;
    case ACT_THROW: c->grenade = 1; break;
    case ACT_SECONDARY: if (actor_veh[a - act] >= 0) c->grenade = 1; break;
    case ACT_SANDBOX:
        // A local testing preference never permits a cheat in a network match.
        if (!link_match.active && !a->is_bot && actor_veh[a - act] < 0) sandbox_cycle_weapon(a, 1);
        break;
    }
}

// Input robot for debug autoplay in deterministic modes and for the loopback
// peer: reads sim state only, keeps its own random state, never calls rng()
// or the LOS cache. It turns and pitches with analog values like motion aim.
static u32 ap_seed[MAX_ACTORS] = { 0x1111u, 0x2222u, 0x3333u, 0x4444u };
u32 net_autopilot_word(int slot, u32 t) {
    (void)t;
    Actor *a = &act[slot];
    u32 w = NET_NEUTRAL2;
    if (!a->alive) return w;
    u32 *sd = &ap_seed[slot];
    *sd = *sd * 1664525u + 1013904223u;
    u32 r = *sd >> 12;
    int best = -1; s32 bd = 0x7FFFFFFF;
    for (int i = 0; i < nact; i++) {
        Actor *o = &act[i];
        if (o == a || !o->alive) continue;
        s32 dx = x8(o) - x8(a), dz = z8(o) - z8(a);
        s32 d = (dx >> 2) * (dx >> 2) + (dz >> 2) * (dz >> 2);
        if (d < bd) { bd = d; best = i; }
    }
    int act_ = ACT_NONE;
    s32 turn = 0, pd = -a->pitch / 4;
    if (best >= 0) {
        Actor *o = &act[best];
        s16 ang = (s16)(fatan2(x8(o) - x8(a), z8(o) - z8(a)) - a->yaw);
        if (ang > 1200 || ang < -1200) turn = ang > 3000 ? 1300 : ang < -3000 ? -1300 : ang * 2 / 5;
        else turn = ang / 4;
        s32 dx = x8(o) - x8(a), dz = z8(o) - z8(a);
        s32 hd = (s32)isqrt((u32)(dx * dx + dz * dz));
        s32 elev = (s16)fatan2(y8(o) + 100 - y8(a) - EYE8, hd);
        pd = (clamp_pitch(elev) - a->pitch) / 3;
        if (ang > -4000 && ang < 4000) { w |= W_FIRE; if ((r & 3) == 0) w |= W_FIRE_HIT; }
        w |= W_FWD(bd > 64 * 64 ? 1 : ((r >> 3) & 7) == 0 ? 2 : 0);
        if (bd < 40 * 40 && (r & 15) == 1) act_ = ACT_MELEE;
        if (bd > 160 * 160 && (r & 255) == 2 && (a->frags || a->plasmas)) act_ = ACT_THROW;
    } else {
        w |= W_FWD(1);
        if ((r & 31) < 4) turn = 900;
    }
    w |= W_STR(((r >> 6) & 7) < 3 ? ((r >> 9) & 1) + 1 : 0);
    if (((r >> 10) & 63) == 0) w |= W_JUMP;
    if (!act_) {
        u32 q = (r >> 16) & 511;
        act_ = q == 3 ? ACT_SWAP : q == 5 ? ACT_USE : q == 7 ? ACT_CROUCH : q == 9 ? ACT_NADE_TYPE : q == 11 ? ACT_ZOOM : ACT_NONE;
    }
    return w | W_ACT(act_) | W_TURN(turn_code(turn)) | pitch_bits(pd);
}

// ---------------------------------------------------------------- match flow
static void check_score(void) {
    if (game_over) return;
    for (int i = 0; i < nact; i++) if (act[i].kills >= setup.score_limit) {
        game_over = 1; game_over_t = 120;
        sfx_event(EV_ANN_GAME_OVER, 0, 4);
        message(actor_name(i), i == local_player ? " WIN!" : " WINS");
        motion_rumble(0);
    }
}

// ---- record / replay (determinism test; tools/mgba_harness.py determinism)
#define REP_TICKS 1024              // 2 humans x 4 bytes per tick: 8 KB of EWRAM
#define REP_HUMANS 2                // harness recordings: solo or the 2-human loopback (EWRAM is the large maps' limit)
volatile u16 dbg_replay;          // harness: 1 = record the next match, 2 = replay the recording
volatile u16 dbg_rec_ticks;       // ticks to record (0 = until the match ends or the buffer is full)
volatile u16 dbg_link_loop;       // harness: the next Quick Battle is a 2-human lockstep match over the loopback peer
volatile u16 dbg_desync;          // harness self-test: replay pass 2 nudges one actor at tick 450
void net_loop_reset(void);
EWRAM_BSS u32 rep_words[REP_TICKS][REP_HUMANS];
EWRAM_BSS u32 rep_hash[3][REP_TICKS / 30 + 2];       // [0] recording, [1] [2] replay passes
typedef struct { u32 seed, nhumans, bots, difficulty, score_limit, ticks, nhash[3], pass, sync_checks, resends, loadout, aim, map, suicide, ladders; VehSettings veh; u32 pistol_auto; } RepInfo;   // aim: 4 bits per human
EWRAM_BSS RepInfo rep_info;
static int rep_mode, rep_pass;    // latched at match start
static u32 rep_frame_rng = 1;

static u32 sim_hash(void) {
    u32 h = 2166136261u ^ tick;
#define MIX(v) h = (h ^ (u32)(v)) * 16777619u
    MIX(setup.pistol_auto);
    for (int i = 0; i < nact; i++) {
        const Actor *a = &act[i];
        MIX(a->x); MIX(a->y); MIX(a->z); MIX(a->yaw);
        MIX(a->health | (a->shield << 16)); MIX(a->overshield | (a->alive << 16) | (a->cur << 24));
        MIX(a->weapon[0] | (a->weapon[1] << 8) | (a->frags << 16) | (a->plasmas << 24));
        MIX(a->mag[0] | (a->mag[1] << 16)); MIX(a->reserve[0] | (a->reserve[1] << 16));
        MIX(a->kills | (a->deaths << 16));
        MIX(a->heat[0] | (a->heat[1] << 16)); MIX(a->charge | (a->burn << 16) | (a->overheat << 31));
        MIX((u16)a->pitch | (a->assist << 16) | (a->auto_pitch << 20));
        MIX(a->camo | (a->camo_reveal << 16)); MIX(a->os_charge);
        const ActorX *x = &ax[i];
        MIX((u16)x->telefrag | (x->tp_src << 16) | (x->lift << 24)); MIX(x->gfrac | (x->tuck << 8) | (x->ground_t << 16) | (x->exit_t << 24));
        MIX(a->vx); MIX(a->vy); MIX(a->vz); MIX(a->crouch);
        MIX(a->spare | ((u32)(u8)bot_veh_want[i] << 8)); // cached vehicle-driver obstacle & target decisions
    }
    int np = 0;
    for (int i = 0; i < MAX_PROJ; i++) if (proj[i].type != P_NONE) { np++; MIX(proj[i].x); MIX(proj[i].y); MIX(proj[i].z); }
    MIX(np);
    u32 pm = 0;
    for (int i = 0; i < npick && i < 32; i++) pm |= (u32)pick[i].present << i;
    MIX(pm); MIX(npick);
    h = veh_hash(h);
    MIX(rng_peek());
#undef MIX
    return h;
}

static void match_init(void) {
    radial_reset();
    REG_BLDCNT = 0;
    rep_mode = dbg_replay;
    lockstep = link_match.active;
    det = lockstep || rep_mode;
    nhumans = 1; local_player = 0;
    if (lockstep) {
        nhumans = 0;
        for (int i = 0; i < 5; i++) if (link_match.human_mask & (1 << i)) {
            if (i == link_match.self_id) local_player = nhumans;
            if (nhumans < MAX_ACTORS) human_id[nhumans] = i;
            nhumans++;
        }
    }
    u32 seed = lockstep ? link_match.seed * 2654435761u + 0x51ED27u : rng_peek();
    if (rep_mode == 2) {             // replay: everything from the recording
        seed = rep_info.seed; nhumans = rep_info.nhumans; local_player = 0;
        setup.bots = rep_info.bots; setup.difficulty = rep_info.difficulty; setup.score_limit = rep_info.score_limit;
        setup.loadout[0] = rep_info.loadout & 0xFF; setup.loadout[1] = rep_info.loadout >> 8;
        setup.suicide_penalty = rep_info.suicide; setup.ladders = rep_info.ladders; setup.pistol_auto = rep_info.pistol_auto;
        setup.veh = rep_info.veh;
        rep_pass = rep_info.pass < 2 ? ++rep_info.pass : 2;
        rep_info.nhash[rep_pass] = 0;
    }
    if (rep_mode == 2) setup.map = rep_info.map;   // replay: the recorded map
    if (lockstep) setup.map = link_match.map;
    if (setup.map >= MAP_COUNT) setup.map = 0;
    // Menus borrow the renderer's texture storage for their static background.
    // Rebuild it on every match entry, including a rematch on the same map.
    map_select(setup.map);
    if (map_style_for != setup.map) {
        map_style_for = setup.map;
        for (int i = 0; i < STREAK_TYPES * STREAK_REC; i++)   // colours 0-8 of each record (0 = none stays 0)
            map_streak_style[i] = (i % STREAK_REC) <= 8 ? map_cur.spr_remap[streak_style[i]] : streak_style[i];
    }
    {   // kill plane: a unit below the lowest collision vertex
        s32 lo = 0x7FFF;
        for (int i = 0; i < COL_VERTS; i++) if (col_verts[i * 3 + 1] < lo) lo = col_verts[i * 3 + 1];
        kill_y = lo - 256;
    }
    veh_actor_bounds_init();
    veh_init(map_id, kill_y, &setup.veh, GT_SLAYER);         // this slice's game type is slayer
    veh_respawn_ticks = vrespawn_secs[setup.veh.vresp < VRESPAWN_OPTS ? setup.veh.vresp : 0] * 30;
    for (int i = 0; i < MAX_ACTORS; i++) { actor_veh[i] = -1; actor_seat[i] = 0; veh_wait[i] = 0; actor_lastveh[i] = -1; bot_veh_want[i] = -1; act_col_rest[i].valid = 0; }
    bot_plan_tick = 0xFFFFFFFFu;
    nact = nhumans + setup.bots;
    if (nact > MAX_ACTORS) nact = MAX_ACTORS;
    if (det) rng_seed(seed);
    if (rep_mode == 1) {
        rep_info.seed = seed; rep_info.nhumans = nhumans; rep_info.bots = nact - nhumans;
        rep_info.difficulty = setup.difficulty; rep_info.score_limit = setup.score_limit;
        rep_info.ticks = 0; rep_info.nhash[0] = 0; rep_info.pass = 0;
        rep_info.loadout = setup.loadout[0] | (setup.loadout[1] << 8);
        rep_info.map = setup.map; rep_info.veh = setup.veh;
        rep_info.suicide = setup.suicide_penalty; rep_info.ladders = setup.ladders; rep_info.pistol_auto = setup.pistol_auto;
    }
    // Starting weapons: the Quick Battle choice; link matches use the default
    // (the setting is not part of the link SETTINGS message).
    loadout[0] = setup.loadout[0] < NUM_W ? setup.loadout[0] : W_AR;
    loadout[1] = setup.loadout[1] < NUM_W && setup.loadout[1] != loadout[0] ? setup.loadout[1] : W_NONE;
    if (lockstep) { loadout[0] = W_AR; loadout[1] = W_PISTOL; }
    for (int i = 0; i < MAX_ACTORS; i++) act[i] = (Actor){ 0 };
    for (int i = 0; i < MAX_ACTORS; i++) ax[i] = (ActorX){ 0, 255, 0, 0, 0, 0, 0, 255, 0 };
    tp_msg_delay = 0; tp_flash = 0;
    for (int i = 0; i < MAX_ACTORS; i++) for (int j = 0; j < MAX_ACTORS; j++) { los_tick[i][j] = 0; los_ok[i][j] = 0; }
    for (int i = 0; i < MAX_PROJ; i++) proj[i].type = P_NONE;
    for (int i = 0; i < MAX_FX; i++) fx[i].active = 0;
    stuck_flash = 0;
    for (int i = 0; i < MAX_TRACERS; i++) trc[i].life = 0;
    for (int i = 0; i < MAX_RIBBONS; i++) rib[i].life = 0;
    for (int i = 0; i < MAX_ACTORS; i++) avis[i] = (ActorVis){ 0 };
    for (int i = 0; i < MAX_DECALS + MAX_SCORCH; i++) decals[i].kind = 255;
    decal_next[0] = decal_next[1] = 0;
    water_scan();
    init_pickups();
    for (int i = 0; i < nact; i++) { act[i].team = i; act[i].is_bot = i >= nhumans; act[i].alive = 0; }
    // Humans' aim settings (they change the sim, so every console must agree):
    // our profile in solo and the loopback test, the host's START bundle in a
    // link match, the recording in a replay. Names are presentation only.
    u32 aimrec = 0;
    for (int i = 0; i < nhumans && i < MAX_ACTORS; i++) {
        u32 cfg = (profile.aim_assist & 7) | (profile.auto_pitch ? 8 : 0);
        if (rep_mode == 2) cfg = (rep_info.aim >> (i * 4)) & 15;
        else if (lockstep && !link_match.loopback) cfg = net_aim[human_id[i]];
        act[i].assist = (cfg & 7) < ASSIST_LEVELS ? cfg & 7 : ASSIST_HIGH;
        act[i].auto_pitch = (cfg >> 3) & 1;
        aimrec |= cfg << (i * 4);
        const char *n = i == local_player ? profile.name : lockstep && !link_match.loopback ? net_peer_name(human_id[i]) : 0;
        char *o = human_name[i]; int k = 0;
        if (n && n[0]) { while (n[k] && k < 11) { o[k] = n[k]; k++; } }
        else { const char *d = "PLAYER "; while (*d) o[k++] = *d++; o[k++] = '1' + i; }
        o[k] = 0;
    }
    if (rep_mode == 1) rep_info.aim = aimrec;
    lk_reset(); rumble_t = 0;
    for (int i = 0; i < nact; i++) spawn_actor(&act[i]);
    ui_fire_latch = 1; ui_pending = 0;
    for (int i = 0; i < MAX_ACTORS; i++) cmd_words[i] = NET_NEUTRAL2;
    tick = 0; game_over = 0; paused = 0; quit_to_menu = 0; restart = 0;
    msg_t[0] = msg_t[1] = 0;
    nfeed = 0; medal_txt = 0;
    message("SLAYER - ", map_cur.name);
    sfx_event(EV_ANN_SLAYER, 0, 4);
}

// Harness screenshot hooks (never set on hardware): hold actor 0 / 1 at a
// pose, and lay every pickup kind out in a row in front of the player.
volatile s16 dbg_place[2][5];     // x, y, z (Q8), yaw, on: 1 hold all, 3 = drop from y then hold x/z/yaw (2)
volatile u16 dbg_showcase;        // 1 = lay out at the next tick, 2 = done
volatile u16 dbg_bot_fire;        // harness: the held bot (actor 1) fires along its facing (screenshots of streaks from the side)
volatile u16 dbg_power;           // harness (powertest): low byte 1 = active camo, 2 = overshield; high byte the actor
EWRAM_BSS volatile u16 dbg_player_row;   // visual review: actor 1, row+1; never used in deterministic play
EWRAM_BSS volatile u8 dbg_player_rows[MAX_ACTORS]; // most recently submitted body row, render-only
// Harness: Actor field offsets and size (ROM only).
const u16 dbg_actor_off[] = { sizeof(Actor), offsetof(Actor, camo), offsetof(Actor, camo_reveal), offsetof(Actor, overshield),
                              offsetof(Actor, os_charge), offsetof(Actor, shield), offsetof(Actor, target), offsetof(Actor, alive),
                              offsetof(Actor, health), offsetof(Actor, bloom), offsetof(Actor, spin), offsetof(Actor, needles_stuck) };
static void dbg_hooks(void) {
    if (dbg_power) {
        Actor *a = &act[(dbg_power >> 8) < nact ? dbg_power >> 8 : 0];
        if ((dbg_power & 0xFF) == 1) { a->camo = CAMO_TICKS; a->camo_reveal = 0; }
        if ((dbg_power & 0xFF) == 2) a->os_charge = OS_CHARGE;
        dbg_power = 0;
    }
    for (int k = 0; k < 2 && k < nact; k++) if (dbg_place[k][4] && act[k].alive) {
        Actor *a = &act[k];
        a->x = dbg_place[k][0] << 4; a->z = dbg_place[k][2] << 4;
        a->yaw = dbg_place[k][3]; a->vx = a->vz = 0;
        if (dbg_place[k][4] == 1) { a->y = dbg_place[k][1] << 4; a->vy = 0; }
        else if (dbg_place[k][4] == 3) { a->y = dbg_place[k][1] << 4; a->vy = 0; dbg_place[k][4] = 2; }   // drop once, then the floor holds it
        if (k && !dbg_bot_fire) { a->cooldown = 30; a->walk_phase = 0; }  // a held bot does not shoot (unless told to)
        a->safe_y = 0; if (dbg_place[k][4] == 1) a->on_ground = 0;   // teleports are not falls (fall guard)
    }
    if (dbg_showcase == 1 && act[local_player].alive) {
        Actor *a = &act[local_player];
        s32 sn = fsin(a->yaw), cs = fcos(a->yaw);
        for (int k = 0; k <= K_PLASMA_NADE && npick < MAX_PICKUPS; k++) {
            s32 f = 300, sd = (k - 6) * 110;               // 1.2 units ahead, 0.43 apart
            Pickup *q = &pick[npick++];
            *q = (Pickup){ x8(a) + ((sn * f + cs * sd) >> 14), y8(a), z8(a) + ((cs * f - sn * sd) >> 14), k, 1, 1, 30000, 0, -1, -1 };
        }
        dbg_showcase = 2;
    }
}

// Harness (jumptest, laddertest, teleporttest): drive this console's player for a fixed
// number of ticks, never in lockstep or a replay. [0] ticks left, [1] forward, [2] strafe,
// [3] jump when [0] equals it, [4] toggle crouch when [0] equals it.
EWRAM_BSS volatile s16 dbg_drive[5];
EWRAM_BSS volatile u16 dbg_drive_who;     // actor driven (0 = this console's player; 1 = the first bot)
static void dbg_drive_apply(Cmd *cmds) {
    if (det || dbg_drive[0] <= 0) return;
    int who = dbg_drive_who < (u16)nact ? dbg_drive_who : local_player;
    if (dbg_drive[3] && dbg_drive[0] < dbg_drive[3] - 3 && act[who].on_ground) { dbg_drive[0] = 0; return; }   // landed: let go
    Cmd *c = &cmds[who];
    *c = (Cmd){ 0 };
    c->forward = dbg_drive[1]; c->strafe = dbg_drive[2];
    if (dbg_drive[3] && dbg_drive[0] == dbg_drive[3]) c->jump = 1;
    if (dbg_drive[4] && dbg_drive[0] == dbg_drive[4]) act[who].crouch ^= 1;
    dbg_drive[0]--;
}

static void sim_tick(void) {
    u32 t0 = timer_cycles();
    tick++;
    Cmd cmds[MAX_ACTORS];
    extern volatile u16 dbg_autoplay;
    legacy_auto = dbg_autoplay && !det;        // solo benchmark: the player drives like a bot (bot brain, sim rng)
    for (int i = 0; i < nact; i++) {
        // Harness driving supplies a complete command. Bot thinking also turns
        // the actor directly, so overriding only its command cannot hold a route.
        int driven = !det && dbg_drive[0] > 0 && i == (dbg_drive_who < (u16)nact ? dbg_drive_who : local_player);
        if (driven) cmds[i] = (Cmd){ 0 };
        else if (act[i].is_bot || (i == local_player && legacy_auto)) bot_think(&act[i], &cmds[i]);
        else decode_cmd(&act[i], cmd_words[i], &cmds[i]);
    }
    if (dbg_bot_fire && !det && nact > 1 && dbg_place[1][4]) {   // harness only: never in lockstep or replay
        Cmd *c = &cmds[1];
        c->forward = c->strafe = c->turn = c->pitch_d = 0; c->jump = c->swap = c->grenade = c->pickup = c->melee = c->reload = 0;
        int bw = act[1].weapon[act[1].cur];
        c->fire_hit = (tick & 1) == 0; c->fire = bw < NUM_W && wdefs[bw].automatic ? 1 : c->fire_hit;
        act[1].target = -1;
    }
    dbg_drive_apply(cmds);
    u32 t1 = timer_cycles();
    for (int i = 0; i < nact; i++) teleport_update(&act[i]);     // game_engine_update: teleporters before the player updates
    for (int i = 0; i < nact; i++) actor_tick(&act[i], &cmds[i]);
    telefrag_update();
    if (dbg_seat & 0x8000) {                             // harness: seat actor (bits 8-10) in vehicle (3-7), seat (0-2)
        int ai = (dbg_seat >> 8) & 7, vi = (dbg_seat >> 3) & 31, st = dbg_seat & 7;
        if (st == 7) { if (ai < nact) veh_leave(&act[ai]); }   // 7: leave
        else if (ai < nact && vi < nveh && act[ai].alive && actor_veh[ai] < 0 && st < veh_info[veh[vi].type].seats) veh_enter(&act[ai], vi, st);
        dbg_seat = 0;
    }
    veh_tick();
    u32 t2 = timer_cycles();
    update_projectiles();
    u32 t3 = timer_cycles();
    prof_acc.bots += t1 - t0; prof_acc.move += t2 - t1; prof_acc.proj += t3 - t2; prof_acc.ticks += 100;
    update_pickups();
    if (!det) dbg_hooks();
    tick_decals();
    emit_flame_fx();
    for (int i = 0; i < MAX_FX; i++) if (fx[i].active && !tick_flame_fx(&fx[i]) && !tick_vehicle_fx(&fx[i]) && ++fx[i].timer >= (fx[i].type >= FX_IMP ? impact_seq[(fx[i].type - FX_IMP) * 4 + 3] >> 8 : 2)) {
        fx[i].timer = 0;
        int ft = fx[i].type;
        if (ft >= FX_IMP) { if (++fx[i].frame >= (impact_seq[(ft - FX_IMP) * 4 + 3] & 0xFF)) fx[i].active = 0; continue; }
        int frames_n = ft == FX_EXPLODE || ft == FX_FREXPLODE || ft == FX_SUPER ? 8 : ft >= FX_FRAGEXP && ft <= FX_COLUMN ? 6 : ft == FX_CLODS ? 4 : 2;
        if (++fx[i].frame >= frames_n) fx[i].active = 0;
    }
    for (int i = 0; i < MAX_ACTORS; i++) {
        ActorVis *v = &avis[i];
        if (v->flash) v->flash--;
        if (v->fire) v->fire--;
        if (v->melee) v->melee--;
        if (v->body_fire) v->body_fire--;
        if (v->body_melee) v->body_melee--;
        if (v->reload_phase && ++v->reload_age >= reload_visual_ticks[v->reload_phase]) {
            // Enter/insert are replaced by the inventory stage transition;
            // completed source exit clips return to idle independently of FPS.
            if (v->reload_phase >= RLV_EXIT_EMPTY) reload_visual_cancel(&act[i]);
            else v->reload_age = reload_visual_ticks[v->reload_phase] - 1;
        }
        if (v->hit) v->hit--;
        if (v->shell) v->shell--;
    }
    for (int i = 0; i < MAX_TRACERS + MAX_RIBBONS; i++) {
        Tracer *t = i < MAX_TRACERS ? &trc[i] : &rib[i - MAX_TRACERS];
        if (!t->life) continue;
        if (t->age < 255) t->age++;
        if (t->age >= t->life && t->drawn) t->life = 0;
    }
    if (stuck_flash) stuck_flash--;
    if (tp_flash) tp_flash--;                                     // screen effects run 1 s of game time (render-only state)
    if (tf_level) tf_level = tf_level > 9 ? tf_level - 9 : 0;     // refreshed each tick while blocked; fades over ~1 s after
    for (int i = 0; i < 2; i++) if (msg_t[i] > 0) msg_t[i]--;
    if (game_over && --game_over_t <= 0) quit_to_menu = 2;
}

// After every deterministic tick: record / replay bookkeeping and the hash.
static void after_tick(void) {
    if (!det) return;
    if (dbg_desync && rep_mode == 2 && rep_pass == 2 && tick == 450) act[nact - 1].x += 16;
    if (rep_mode == 1 && tick <= REP_TICKS) {
        for (int h = 0; h < nhumans && h < REP_HUMANS; h++) rep_words[tick - 1][h] = cmd_words[h];
        rep_info.ticks = tick;
    }
    if (tick % 30 == 0) {
        u32 hh = sim_hash();
        if (lockstep) net_hash(tick, hh);
        int pass = rep_mode == 1 ? 0 : rep_mode == 2 ? rep_pass : -1;
        if (pass >= 0 && rep_info.nhash[pass] < REP_TICKS / 30 + 2) rep_hash[pass][rep_info.nhash[pass]++] = hh;
    }
    if (rep_mode == 1 && (tick >= REP_TICKS || (dbg_rec_ticks && tick >= dbg_rec_ticks))) {
        if (!quit_to_menu) quit_to_menu = 1;
        dbg_replay = 0;
    }
    if (rep_mode == 2 && tick >= rep_info.ticks && !quit_to_menu) quit_to_menu = 1;
}

// ---------------------------------------------------------------- drawing
// Fire frame / muzzle flash for actor i this frame (call once per drawn frame).
// Every shot shows for at least one drawn frame; fast automatics alternate
// frames while firing, so their flash flickers at a rate the frame rate can show.
static int fire_visual(int i, int w) {
    ActorVis *v = &avis[i];
    int nw = v->seq != v->seen, on;
    v->seen = v->seq;
    if (w < NUM_W && wdefs[w].automatic && wdefs[w].rate <= 3) on = nw && !v->prev;
    else on = nw || v->flash > 0;
    v->prev = on;
    return on;
}

// Samples retain the source clip's timing. Presentation never feeds simulation.
static int player_frame(int weapon, int state, int age, int loop) {
    const u8 *seq = &player_anim[(weapon * 8 + state) * 3];
    int duration = seq[2], frame = 0;
    if (duration > 1) {
        if (loop) frame = (age % duration) * seq[1] / duration;
        else { frame = age * (seq[1] - 1) / (duration - 1); if (frame >= seq[1]) frame = seq[1] - 1; }
    }
    return seq[0] + frame;
}

static inline const u8 *streak_sty(int st) { return &map_streak_style[st * STREAK_REC]; }
// Projectile streak per type: style, launch life (for the age) and speed (Q8 per tick).
// Vehicle projectiles map to the infantry streaks by their tags (RESULT2.md): ghost/banshee bolt =
// the plasma rifle's 'plasma' contrail; turret bolt and tank shell: nearest style (no bake of their own);
// banshee fuel rod: the fuel rod gun's.
static const u8 proj_streak[P_MORTAR + 1] = { 0, ST_ROCKET, ST_NEEDLE, ST_PLASMA_RIFLE, 0, 0, ST_PLASMA_PISTOL, ST_OVERCHARGE, ST_FUELROD, ST_FLAME,
                                                ST_PLASMA_RIFLE, ST_PLASMA_RIFLE, ST_ROCKET, ST_FUELROD, 0 };
static const u16 proj_speed8[P_MORTAR + 1] = { 1, TW_SPEED_3 >> 4, NEEDLE_SPEED >> 4, TW_SPEED_5 >> 4, 1, 1, TW_SPEED_7 >> 4, 1100 >> 4, FR_SPEED >> 4, FLAME_SPEED >> 4,
                                                 6827 >> 4, 8192 >> 4, 13653 >> 4, 2731 >> 4, VMORTAR_SPEED12 >> 4 };

static s32 mortar_previous8(s32 position,s32 velocity,s32 gravity,int ticks) {
    return (position-velocity*ticks-gravity*ticks*ticks/2)>>4;
}

static void draw_flame_fx(const Fx *f) {
    int system=f->type==FX_FLAME_WORLD,state=flame_state(system,f->timer);
    const u16 *p=&flame_params[(system*6+state)*FLAME_STATE_FIELDS];
    const u16 *next=state<5 ? p+FLAME_STATE_FIELDS : p;
    int start=state ? p[-FLAME_STATE_FIELDS] : 0,transition=p[0]-start-p[4];
    int blend=transition>0 ? ((int)f->timer-start-p[4])*16/transition : 0;
    if (blend<0 || state>=5) blend=0;
    if (blend>16) blend=16;
    int size=p[1]+((int)next[1]-p[1])*blend/16;
    int alpha=p[3]+((int)next[3]-p[3])*blend/16;
    int rate=p[2]+((int)next[2]-p[2])*blend/16;
    int frame=(((u32)tick*rate/(30*256)) + (u32)(f-fx)*7u)%FLAME_FRAME_COUNT;
    if (!alpha) return;
    Billboard flame={flame_frames+frame*FLAME_FRAME_BYTES,
                     FLAME_FRAME_SIZE,FLAME_FRAME_SIZE,FLAME_FRAME_SIZE,blend,0,
                     f->x,f->y-size/2,f->z,size,size,0,130,alpha,
                     &flame_palettes[(system*6+state)*16],0};
    render_billboard(&flame);
}

static void draw_projectile_streak(const Proj *q) {
    if (q->type==P_FLAME) return; // source visual emitter owns the flame, not its damage slot
    if (q->type==P_MORTAR) {
        // The source charge particle is the blue-white plasma core. Its
        // emitter inherits projectile motion; retain a peak plate at the head
        // between the authored particle emissions so the ball stays readable.
        s32 size=vehicle_fx_params[1][3]*2;
        Billboard core={spr_vehicle_fx,SPR_VEHICLE_FX_W,16,16,2,0,
                        q->x>>4,(q->y>>4)-size/2,q->z>>4,size,size,0,1};
        render_billboard(&core);
        // The source's dense, blue particle ribbon is sampled by four curved
        // pieces. Reconstruct earlier ballistic positions rather than drawing
        // a straight fuel-rod streak through the curved flight path.
        int age=VMORTAR_LIFE-q->life,life=vehicle_fx_params[3][2];
        if (age<life) life=age;
        s32 gravity=in_water(q->x>>4,q->y>>4,q->z>>4) ? VMORTAR_WATER_GRAVITY12 : VMORTAR_GRAVITY12;
        for (int part=0;part<4;part++) {
            int near=life*part/4,far=life*(part+1)/4;
            if (far<=near) continue;
            Streak ribbon={0};ribbon.style=streak_sty(ST_MORTAR);
            ribbon.hx=mortar_previous8(q->x,q->vx,0,near);ribbon.hz=mortar_previous8(q->z,q->vz,0,near);
            ribbon.hy=mortar_previous8(q->y,q->vy,gravity,near);
            ribbon.tx=mortar_previous8(q->x,q->vx,0,far);ribbon.tz=mortar_previous8(q->z,q->vz,0,far);
            ribbon.ty=mortar_previous8(q->y,q->vy,gravity,far);
            ribbon.wmul=16+32*near/vehicle_fx_params[3][2];
            ribbon.alpha=near<=8 ? 16 : 16-(near-8)*16/30;
            render_streak(&ribbon);
        }
        return;
    }
    Streak k;
    const u8 *y = streak_sty(proj_streak[q->type]);
    k.style = y; k.wmul = 16; k.alpha = 16; k.fixc = 0;
    s32 hx = q->x >> 4, hy = q->y >> 4, hz = q->z >> 4;
    s32 vx = q->vx >> 4, vy = q->vy >> 4, vz = q->vz >> 4;
    s32 age = q->type >= P_VBOLT ? q->bounces : (q->type == P_FLAME ? FLAME_LIFE : 150) - q->life;
    if (q->owner == local_player && age < 8 && !q->bounces && q->type < P_VBOLT) {
        // Our own shots leave the sim at the body's centre line; for the first
        // ticks draw them from the viewmodel's barrel (right and down), easing in.
        const Actor *o = &act[local_player];
        s32 k8 = (8 - age) * 32, rx = (fcos(o->yaw) * 41) >> 14, rz = (-fsin(o->yaw) * 41) >> 14;
        hx += (rx * k8) >> 8; hz += (rz * k8) >> 8; hy -= (16 * k8) >> 8;
    }
    k.hx = hx; k.hy = hy; k.hz = hz;
    if (q->type == P_NEEDLE && q->bounces == 1) {          // embedded: a shard sticking out of the body
        k.hx = hx + (vx >> 1); k.hz = hz + (vz >> 1);
        k.tx = hx - (vx >> 2); k.ty = hy; k.tz = hz - (vz >> 2);
        k.wmul = 12;
        render_streak(&k);
        return;
    }
    s32 kq;                                               // trail length in ticks of travel, Q8
    if (q->type == P_NEEDLE && q->bounces == 2) { kq = 2 << 8; if (q->life < 16) k.alpha = q->life; }   // stuck: fades out
    else {
        s32 len8 = y[12] | (y[13] << 8);
        kq = (len8 << 8) / proj_speed8[q->type];
        if (kq > (age + 1) << 8) kq = (age + 1) << 8;     // no trail behind the muzzle
        if (q->type == P_FLAME) { k.wmul = 8 + age; k.alpha = 16 - (age >> 1); }   // the jet spreads and thins as it slows
    }
    k.tx = hx - ((vx * kq) >> 8); k.ty = hy - ((vy * kq) >> 8); k.tz = hz - ((vz * kq) >> 8);
    render_streak(&k);
}

static void draw_tracers(void) {
    for (int i = 0; i < MAX_RIBBONS + MAX_TRACERS; i++) {        // ribbons first: they own the streak budget
        Tracer *t = i < MAX_RIBBONS ? &rib[i] : &trc[i - MAX_RIBBONS];
        if (!t->life) continue;
        t->drawn = 1;
        int a = t->age < t->life ? t->age : t->life - 1;
        Streak k;
        k.style = streak_sty(t->style); k.wmul = 16; k.alpha = 16; k.fixc = 0;
        s32 dx = t->x1 - t->x0, dy = t->y1 - t->y0, dz = t->z1 - t->z0;
        if (t->kind == TR_SNIPER) {                       // smoke ribbon over the whole path
            s32 drift = (a * 13) >> 5;                    // rises ~0.06 units over its life
            k.hx = t->x1; k.hy = t->y1 + drift; k.hz = t->z1; k.tx = t->x0; k.ty = t->y0 + drift; k.tz = t->z0;
            int ci = a / 5; if (ci > 7) ci = 7;           // colour by age: warm white -> grey smoke
            k.fixc = k.style[ci];
            k.alpha = a < 12 ? 16 : 16 - (((a - 12) * 15) >> 5);
            k.wmul = 16 + a * 2;                          // widens as it disperses
        } else {                                          // the last tick of travel, motion-blurred, toward the hit point
            s32 hd = (a + 1) * TR_SPEED, td;
            if (hd >= t->len) { hd = t->len; if (a == t->life - 1 && a) k.alpha = 11; }
            td = hd - TR_SPEED; if (td < 0) td = 0;
            s32 fh = frac_q(hd, t->len, 12), ft = frac_q(td, t->len, 12);
            k.hx = t->x0 + ((dx * fh) >> 12); k.hy = t->y0 + ((dy * fh) >> 12); k.hz = t->z0 + ((dz * fh) >> 12);
            k.tx = t->x0 + ((dx * ft) >> 12); k.ty = t->y0 + ((dy * ft) >> 12); k.tz = t->z0 + ((dz * ft) >> 12);
        }
        render_streak(&k);
    }
}

// Decals as billboards on the hit point, squashed by the view angle to the
// surface (floors in height, walls in width) and drawn a unit early in the
// front-to-back order so the surface under them does not claim their pixels
// first. Marks are submitted with a fixed surface normal, then sampled only in
// the visible runs of matching world faces. Their texture never faces the camera.
// Back faces and sub-pixel marks are skipped; foliage keeps its billboard slots.
// Cost cap: at most DECAL_DRAW marks and DECAL_PX
// projected pixels a frame (scorches first, then the newest holes), about 3 %
// of a frame at worst.
#define DECAL_DRAW 6
#define DECAL_PX   300
// Local presentation settings never change an FX slot, lifetime, projectile or
// simulation hash. NEAR is an optional-detail cutoff, not a gameplay range.
#define PRESENT_NEAR8 (8*256)
static int presentation_detail_at(int quality,s32 x,s32 y,s32 z) {
    if (quality==PRESENT_FULL) return 1;
    if (quality==PRESENT_OFF) return 0;
    s32 dx=x-camera.x,dy=y-camera.y,dz=z-camera.z;
    if (dx>PRESENT_NEAR8 || dx<-PRESENT_NEAR8 || dy>PRESENT_NEAR8 || dy<-PRESENT_NEAR8 || dz>PRESENT_NEAR8 || dz<-PRESENT_NEAR8) return 0;
    return dx*dx+dy*dy+dz*dz<=PRESENT_NEAR8*PRESENT_NEAR8;
}
static int optional_impact_fx(int type) {
    return type==FX_SPARK || type==FX_SMOKE || type==FX_PELLET ||
           type==FX_COLUMN || type==FX_CLODS || type==FX_MORTAR_SMOKE ||
           (type>=FX_IMP && type<FX_VEHICLE_FLASH);
}
static void draw_decals(void) {
    if (profile.decal_quality==PRESENT_OFF) return;
    int room = render_bb_room(), px_left = DECAL_PX;
    s32 cam_fx = fsin(camera.yaw) >> 7, cam_fz = fcos(camera.yaw) >> 7;    // view direction, Q7
    if (room > DECAL_DRAW) room = DECAL_DRAW;
    for (int k = 0; k < MAX_DECALS + MAX_SCORCH && room > 0 && px_left > 0; k++) {
        int i;                                                         // newest first (no divides: Thumb in ROM)
        if (k < MAX_SCORCH) { i = decal_next[1] - 1 - k; if (i < 0) i += MAX_SCORCH; i += MAX_DECALS; }
        else { i = decal_next[0] - 1 - (k - MAX_SCORCH); if (i < 0) i += MAX_DECALS; }
        const Decal *d = &decals[i];
        if (d->kind >= DC_KINDS) continue;
        if (!presentation_detail_at(profile.decal_quality,d->x,d->y,d->z)) continue;
        s32 vx = camera.x - d->x, vy = camera.y - d->y, vz = camera.z - d->z;
        s32 nv = d->nx * vx + d->ny * vy + d->nz * vz;             // normal (Q7) . view (Q8)
        if (nv <= 0) continue;
        if (vx > 16 * 256 || vx < -16 * 256 || vz > 16 * 256 || vz < -16 * 256) continue;
        if (vx * cam_fx + vz * cam_fz > 0) continue;                  // behind the camera
        s32 ax = vx < 0 ? -vx : vx, ay = vy < 0 ? -vy : vy, az = vz < 0 ? -vz : vz;
        s32 m = ax > ay ? (ax > az ? ax : az) : (ay > az ? ay : az);
        s32 dist = m + (((ax + ay + az - m) * 3) >> 3);                 // ~ length, within 10 %
        if (dist>16*256) continue;
        const u16 *di = &decal_info[d->kind * 14], *dt = &decal_time[d->kind * 3];
        if (d->age>=dt[0]) continue;
        s32 size = di[13] * 2;
        if (size * 86 * 2 < dist * 3 || dist < 4) continue;            // under 1.5 px across
        u32 inv = recip_tab[dist >> 2];                                // 2^24 / (dist / 4)
        s32 spx = (s32)(((u32)(size * 86) * (inv >> 10)) >> 16);       // projected size, px
        px_left -= spx * spx;
        int hot = dt[2] && d->age < dt[2];
        int fade = d->age + dt[1] >= dt[0] ? 1 + (d->age + dt[1] - dt[0]) * 2 / dt[1] : 0;
        if (fade > 2) fade = 2;
        const u16 *cell = di + (dt[2] && !hot ? 6 : 0) + fade * 2;
        Billboard b = { 0 };
        b.sheet = spr_decals + cell[1] * SPR_DECALS_W + cell[0]; b.sheet_w = SPR_DECALS_W; b.fw = b.fh = di[12];
        b.w = b.h = size;
        b.x=d->x;b.y=d->y;b.z=d->z;
        // Surface mode reuses these three bytes for the fixed world Q7 normal.
        b.frame_x=(u8)d->nx;b.frame_y=(u8)d->ny;b.team=(u8)d->nz;
        b.bright=16|hot;
        render_billboard(&b); room--;
    }
}

volatile u16 dbg_level_view;      // harness A/B: draw the local view level (the bench player pitches like a bot)
volatile s16 dbg_view_pitch;      // harness (skysweep): render the local view at this pitch (binary angle; 0 = off)
volatile u16 dbg_view_zoom;       // harness (skysweep): render the local view at this zoom (0 = off)
static void draw_world(void) {
    Actor *p = &act[local_player];
    camera.x = x8(p); camera.z = z8(p);
    camera.y = y8(p) + (p->alive ? (p->crouch ? 100 : EYE8) : 40);
    camera.yaw = p->yaw;
    if (tf_level && p->alive) {                // telefrag warning: camera shake, random translation of 0.01 units x the warning
        EWRAM_BSS static u32 shk;          // (player_effects.c player_telefrag_effect_start); render-only random state
        s32 m = (tf_level * 3 + 255) >> 8;     // 0.01 units = 2.56 Q8
        shk = shk * 1664525u + 1013904223u; camera.x += (s32)((shk >> 16) % (2 * m + 1)) - m;
        shk = shk * 1664525u + 1013904223u; camera.y += (s32)((shk >> 16) % (2 * m + 1)) - m;
        shk = shk * 1664525u + 1013904223u; camera.z += (s32)((shk >> 16) % (2 * m + 1)) - m;
    }
    camera.focal = p->alive ? 86 * zoom_mult(p) : 0;
    if (dbg_view_zoom) camera.focal = 86 * dbg_view_zoom;
    // Look pitch as the renderer's y-shear: the horizon moves focal * tan(pitch) rows.
    camera.pitch_px = p->alive && !dbg_level_view ? (s16)(((camera.focal ? camera.focal : 86) * pitch_slope(p)) >> 12) : 0;
    if (dbg_view_pitch) camera.pitch_px = (s16)(((camera.focal ? camera.focal : 86) * ((fsin((u16)dbg_view_pitch) << 12) / fcos((u16)dbg_view_pitch))) >> 12);
    dbg_aim[0] = p->pitch; dbg_aim[1] = p->yaw; dbg_aim[2] = camera.pitch_px;
    int riding = p->alive && actor_veh[local_player] >= 0;
    if (riding) veh_camera(p);
    render_begin(&camera, video_backbuffer());
    veh_draw(map_id,riding ? actor_veh[local_player] : -1,&camera);
    for (int i = 0; i < nact; i++) {
        Actor *a = &act[i];
        if (i == local_player && (!riding || veh_fp_seat(local_player))) continue;   // first-person seat: no own sprite
        int seated = a->alive && actor_veh[i] >= 0;
        if (seated && (veh_info[veh[actor_veh[i]].type].hidden >> actor_seat[i] & 1)) continue;    // inside the hull
        if (!a->alive && a->respawn < RESPAWN_TICKS - 75) continue;     // corpse lingers briefly
        // Active camo: refraction shimmer; firing briefly breaks it, as in CE.
        Billboard b = { 0 };
        // Per-weapon soldier sheet: rows idle, walk 1-4, fire, dead (32x48 cells).
        static const unsigned int *const sheets[NUM_W] = { spr_soldier_pistol, spr_soldier_assault_rifle, spr_soldier_sniper_rifle,
            spr_soldier_rocket_launcher, spr_soldier_needler, spr_soldier_plasma_rifle, spr_soldier_shotgun,
            spr_soldier_plasma_pistol, spr_soldier_fuel_rod, spr_soldier_flamethrower };
        int wpn = a->weapon[a->cur] < NUM_W ? a->weapon[a->cur] : W_AR;
        b.sheet = spr_player_pixels; b.rows = (const u8 *)sheets[wpn]; b.sheet_w = 96; b.fw = 96; b.fh = 96;
        u16 to_cam = fatan2(camera.x - x8(a), camera.z - z8(a));
        b.frame_x = (u16)(a->yaw - to_cam + 4096) >> 13;
        int flash = a->alive && fire_visual(i, wpn);
        if (!a->alive) b.frame_y = player_frame(wpn, PLAYER_DEAD, RESPAWN_TICKS - a->respawn, 0);
        else if (avis[i].body_melee) b.frame_y = player_frame(wpn, PLAYER_MELEE, player_anim[(wpn * 8 + PLAYER_MELEE) * 3 + 2] - avis[i].body_melee, 0);
        else if (avis[i].body_fire || flash) b.frame_y = player_frame(wpn, PLAYER_FIRE, player_anim[(wpn * 8 + PLAYER_FIRE) * 3 + 2] - avis[i].body_fire, 0);
        else if (a->reload) {
            const u8 *seq = &player_anim[(wpn * 8 + PLAYER_RELOAD) * 3];
            int duration = weapon_reload_ticks(wpn), remaining = a->reload;
            if (remaining > duration) remaining = duration;
            b.frame_y = seq[0] + (duration ? (duration - remaining) * seq[1] / duration : 0);
        } else if (!a->on_ground) b.frame_y = player_frame(wpn, PLAYER_AIR, a->vy > 0 ? 0 : 255, 0);
        else if (a->walk_phase) {
            s32 sn=fsin(a->yaw),cs=fcos(a->yaw);
            s32 forward=(a->vx*sn+a->vz*cs)>>14,right=(a->vx*cs-a->vz*sn)>>14;
            s32 af=forward<0?-forward:forward,ar=right<0?-right:right;
            int direction=ar>af?(right>0?3:2):(forward>=0?0:1); // front, back, left, right
            if (!a->crouch && !direction) b.frame_y=player_anim[(wpn*8+PLAYER_WALK)*3]+((a->walk_phase>>6)&7);
            else {
                int move=a->crouch?3+direction:direction-1;
                const u8 *seq=&player_move_anim[(wpn*PLAYER_MOVE_STATES+move)*3];
                b.frame_y=seq[0]+(((u32)a->walk_phase*seq[1]>>9)%seq[1]);
            }
        }
        else if (a->crouch) b.frame_y = player_frame(wpn, PLAYER_CROUCH, tick, 1);
        else b.frame_y = player_frame(wpn, PLAYER_IDLE, tick, 1);
        if (!det && i == 1 && dbg_player_row && dbg_player_row <= PLAYER_POSES) b.frame_y = dbg_player_row - 1;
        b.x = x8(a); b.y = y8(a) - 64; b.z = z8(a);
        if (!a->alive) b.y -= 64;  // corpse sheet's ground anchor includes extra fall padding
        b.w = 384; b.h = 384; b.team = a->team; b.bright = 32 | 64; // player rows + exact world occlusion
        if (seated) {                                     // the seat's pose (bake_soldier_seated.py), at the seat marker
            const Vehicle *v = &veh[actor_veh[i]];
            const VehInfo *I = &veh_info[v->type];
            int st = actor_seat[i], row = I->seated_row[st];
            if (row == -2) {                              // the passenger's pose follows the weapon class
                int cls = BIPED_CLASS_OF(wpn);
                row = cls == 1 ? SEATED_W_PASS_PISTOL : cls == 2 ? SEATED_W_PASS_MISSILE : SEATED_W_PASS_RIFLE;
            }
            if (row >= 0) {
                int turns = st == I->gun_seat && (VT_IS_HOG(v->type) || v->type == VT_RWARTHOG || v->type == VT_TURRET);
                u16 face = v->yaw + I->seat_yaw[st] + (turns ? v->turret : 0);
                b.rows = (const u8 *)spr_soldier_seated;
                b.frame_x = (u16)(face - to_cam + 4096) >> 13; b.frame_y = row;
                b.y = y8(a) - seated_lift8[row] - 64;
            }
        }
        int vis = a->alive ? camo_vis(a) : 256;
        dbg_player_rows[i]=b.frame_y;
        b.refract = vis < 256 ? 1 + (vis >> 6) : 0;       // 1 full camo .. 4 nearly revealed
        render_billboard(&b);
        // Overshield, render-only (sprites/powerfx.png): the orange shell (8 facings,
        // 2 pulse rows) as a checker overlay, sparkles while it charges, shield hit
        // flares. Each sits a little nearer the camera so it is drawn before the
        // soldier claims the pixels (the renderer fills front to back).
        s32 nx = ((camera.x - b.x) * 40) / 256, nz = ((camera.z - b.z) * 40) / 256;   // toward the camera
        s32 nl = (nx < 0 ? -nx : nx) + (nz < 0 ? -nz : nz);
        if (nl > 40) { nx = nx * 40 / nl; nz = nz * 40 / nl; }
        s32 dcam_x = camera.x - b.x, dcam_z = camera.z - b.z;
        s32 dcam2 = dcam_x * dcam_x + dcam_z * dcam_z;
        if (a->alive && (avis[i].shell || a->os_charge) && vis >= 128) {
            Billboard o = b;
            o.sheet = spr_powerfx; o.sheet_w = SPR_POWERFX_W; o.frame_y = (tick >> 3) & 1;
            o.fw = 32; o.fh = 48; o.w = 136; o.h = 204;
            o.y = y8(a);
            o.rows = 0;
            // Use the baked shield shimmer directly (refract=0 prevents double-dither moire)
            // and skip the coarse 32x48 shell at point-blank (<1.7 wu) so texels never blow up.
            o.x += nx; o.z += nz; o.team = 0; o.bright = 1 | 64; o.refract = 0;
            if (avis[i].shell && dcam2 >= 440 * 440) render_billboard(&o);
            if (a->os_charge) {
                Billboard c = { spr_powerfx + 112 * SPR_POWERFX_W, SPR_POWERFX_W, 16, 16, (frames >> 1) & 3, 0,
                                b.x + nx * 2, y8(a) + 40, b.z + nz * 2, 140, 140, 0, 1 | 64 };
                render_billboard(&c);
            }
        }
        if (a->alive && avis[i].hit && vis >= 128) {
            s32 fw_hit = dcam2 < 440 * 440 ? 44 : 62;
            Billboard f = { spr_powerfx + 96 * SPR_POWERFX_W, SPR_POWERFX_W, 16, 16, (avis[i].hit_os ? 4 : 0) + ((8 - avis[i].hit) >> 1), 0,
                            b.x + nx * 3, y8(a) + 70, b.z + nz * 3, fw_hit, fw_hit, 0, 1 | 64 };
            render_billboard(&f);
        }
        if (flash && wpn != W_FLAME && (!seated || (veh_info[veh[actor_veh[i]].type].weapon_seats>>actor_seat[i]&1))) { // infantry gun only; mounted flashes use vehicle markers
            s32 fs = fsin(a->yaw), fc = fcos(a->yaw);
            Billboard m = { spr_effects, SPR_EFFECTS_W, 16, 16, 6 + (frames & 1), 1, 0, 0, 0, 72, 72, 0, 1 | 64 };
            if (wpn == W_PLASMA) { m.frame_x = 2; m.w = m.h = 60; }
            else if (wpn == W_NEEDLER) { m.frame_x = 4 + (frames & 1); m.w = m.h = 56; }
            else if (wpn == W_PPISTOL || wpn == W_FUELROD) {
                m.sheet = spr_effects2; m.sheet_w = SPR_EFFECTS2_W; m.frame_y = 0;
                m.frame_x = (wpn == W_FUELROD ? 4 : 0) + (frames & 1); m.w = m.h = 64;
            } else if (wpn == W_ROCKET || wpn == W_SHOTGUN || wpn == W_SNIPER) m.w = m.h = 96;
            m.x = x8(a) + ((fs * 95 + fc * 30) >> 14); m.z = z8(a) + ((fc * 95 - fs * 30) >> 14);
            m.y = y8(a) + 118 - m.h / 2;
            render_billboard(&m);
        }
    }
    if (!dbg_no_decals) draw_decals();
    for (int i = 0; i < npick; i++) {
        Pickup *k = &pick[i];
        if (!k->present) continue;
        Billboard b = { 0 };
        // pickups.png cells: 6 original weapons, frag, plasma grenade, then the 4 new weapons
        static const u8 cell[K_PLASMA_NADE + 1] = { 0, 1, 2, 3, 4, 5, 8, 9, 10, 11, 6, 7 };
        int wk = k->kind <= K_PLASMA_NADE;
        if (wk) { b.sheet = spr_pickups; b.sheet_w = SPR_PICKUPS_W; b.frame_x = cell[k->kind]; }
        else { b.sheet = spr_powerups_glow; b.sheet_w = SPR_POWERUPS_GLOW_W; b.frame_x = (k->kind - K_HEALTH) * 2 + ((tick >> 3) & 1); }
        if (wk) { b.fw = 32; b.fh = 24; b.w = pickup_bounds8[cell[k->kind]*4]; b.h = pickup_bounds8[cell[k->kind]*4+1]; }
        else { b.fw = 24; b.fh = 24; b.w = 110; b.h = 110; }
        b.frame_y = 0;
        b.x = k->x; b.y = k->y + 8 + ((fsin((u16)(tick * 1200 + i * 9000)) * 10) >> 14); b.z = k->z;
        if (wk) {
            const s16 *bounds=&pickup_bounds8[cell[k->kind]*4];
            b.x+=fcos(camera.yaw)*bounds[2]>>14;b.z-=fsin(camera.yaw)*bounds[2]>>14;
            b.y=k->y+bounds[3];
        }
        b.team = 0; b.bright = k->kind >= K_HEALTH;   // powerups glow
        render_billboard(&b);
    }
    // Projectiles: grenades stay billboards; everything else is an oriented
    // streak (rockets, bolts and needles first, then tracers, flames last, so
    // the streak budget drops flame particles before anything else).
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < MAX_PROJ; i++) {
            Proj *q = &proj[i];
            if (q->type == P_NONE || q->type == P_FRAG || q->type == P_PNADE || (q->type == P_FLAME) != pass) continue;
            if (q->type == P_NEEDLE && q->bounces == 1 && q->target == local_player) continue;
            draw_projectile_streak(q);
        }
        if (!pass) draw_tracers();
    }
    for (int i = 0; i < MAX_PROJ; i++) {               // grenades: trails while flying, the plasma grenade's pulsing glow
        Proj *q = &proj[i];
        if (q->type != P_FRAG && q->type != P_PNADE) continue;
        s32 age = (q->type == P_FRAG ? 60 : 75) - q->life;
        if (!(q->type == P_PNADE && q->bounces) && (q->vx || q->vy || q->vz)) {
            Streak k = { q->x >> 4, q->y >> 4, q->z >> 4, 0, 0, 0, streak_sty(q->type == P_FRAG ? ST_FRAG : ST_PNADE), 16, 16, 0 };
            s32 kq = age + 1 < 4 ? (age + 1) << 8 : 4 << 8;          // up to 4 ticks of travel behind it
            k.tx = k.hx - (((q->vx >> 4) * kq) >> 8); k.ty = k.hy - (((q->vy >> 4) * kq) >> 8); k.tz = k.hz - (((q->vz >> 4) * kq) >> 8);
            render_streak(&k);
        }
        if (q->type == P_PNADE) {
            if (q->bounces && q->target == local_player) continue;   // stuck on us: the edge flash says so
            s32 pulse = (fsin((u16)(frames * 6000)) * 18) >> 14;
            Billboard g = { spr_effects, SPR_EFFECTS_W, 16, 16, 2 + (frames & 1), 1, q->x >> 4, (q->y >> 4) - 40, q->z >> 4, 80 + pulse, 80 + pulse, 0, 1 };
            render_billboard(&g);
            continue;
        }
        Billboard b = { spr_effects, SPR_EFFECTS_W, 16, 16, frames & 1, 2, q->x >> 4, (q->y >> 4) - 20, q->z >> 4, 60, 40, 0, 0 };   // frag
        render_billboard(&b);
    }
    for (int i = 0; i < MAX_FX; i++) {
        Fx *f = &fx[i];
        if (!f->active) continue;
        if (optional_impact_fx(f->type) && !presentation_detail_at(profile.effects_quality,f->x,f->y,f->z)) continue;
        if (f->type==FX_FLAME_FP || f->type==FX_FLAME_WORLD) {draw_flame_fx(f);continue;}
        if (f->type==FX_MORTAR_BLAST && f->timer<vehicle_flare_params[2]) {
            int cell=vehicle_flare_params[0]+f->timer*vehicle_flare_params[1]/vehicle_flare_params[2];
            s32 size=vehicle_flare_params[3]*2;
            Billboard flare={spr_vehicle_fx,SPR_VEHICLE_FX_W,16,16,cell&7,cell>>3,
                             f->x,f->y-size/2,f->z,size,size,0,1};
            render_billboard(&flare);
        }
        Billboard b = { spr_effects, SPR_EFFECTS_W, 16, 16, 0, 0, f->x, f->y - 40, f->z, 90, 90, 0, 1 };
        switch (f->type) {
        case FX_EXPLODE: b.frame_x = f->frame; b.frame_y = 0; b.w = 400; b.h = 400; b.y = f->y - 200; break;
        case FX_SPARK:   b.frame_x = 6 + (f->frame & 1); b.frame_y = 1; b.w = 50; b.h = 50; b.y = f->y - 25; break;
        case FX_SHIELD:  b.frame_x = 2 + f->frame; b.frame_y = 2; b.w = 70; b.h = 70; b.y = f->y - 35; break;
        case FX_FREXPLODE:   // effects2 fuelrod_expl_0..3: (6,0) (7,0) (0,1) (1,1)
            b.sheet = spr_effects2; b.sheet_w = SPR_EFFECTS2_W;
            b.frame_x = (6 + (f->frame >> 1)) & 7; b.frame_y = (6 + (f->frame >> 1)) >> 3; b.w = 380; b.h = 380; b.y = f->y - 190; break;
        // impacts.png (256 wide): 32x32 sequences at rows y = 112 (frag), 192 (column), 256 (plasma grenade); clods 16x16 at (192,160)
        case FX_FRAGEXP:  b.sheet = spr_impacts + 112 * SPR_IMPACTS_W; b.sheet_w = SPR_IMPACTS_W; b.fw = b.fh = 32;
                          b.frame_x = f->frame; b.frame_y = 0; b.w = b.h = 380; b.y = f->y - 150; break;
        case FX_PNADEEXP: b.sheet = spr_impacts + 256 * SPR_IMPACTS_W; b.sheet_w = SPR_IMPACTS_W; b.fw = b.fh = 32;
                          b.frame_x = f->frame; b.frame_y = 0; b.w = b.h = 400; b.y = f->y - 170; break;
        case FX_COLUMN:   b.sheet = spr_impacts + 192 * SPR_IMPACTS_W; b.sheet_w = SPR_IMPACTS_W; b.fw = b.fh = 32;
                          b.frame_x = f->frame; b.frame_y = 0; b.w = 260; b.h = 420; b.y = f->y - 20; b.bright = 0; break;
        case FX_CLODS:    b.sheet = spr_impacts + 160 * SPR_IMPACTS_W + 192; b.sheet_w = SPR_IMPACTS_W; b.fw = b.fh = 16;
                          b.frame_x = f->frame; b.frame_y = 0; b.w = b.h = 300; b.y = f->y + 20 + f->frame * 30; b.bright = 0; break;
        case FX_SUPER:   b.sheet = spr_supercombine; b.sheet_w = SPR_SUPERCOMBINE_W; b.fw = b.fh = 32;
                         b.frame_x = f->frame; b.frame_y = 0; b.w = b.h = 340; b.y = f->y - 170; break;
        case FX_PELLET:  b.sheet = spr_effects2; b.sheet_w = SPR_EFFECTS2_W; b.frame_x = f->frame & 1; b.frame_y = 2;
                         b.w = 40; b.h = 40; b.y = f->y - 20; break;
        case FX_MORTAR_CHARGE:case FX_MORTAR_SMOKE:case FX_MORTAR_TRAIL:case FX_MORTAR_BLAST:case FX_MORTAR_RING:case FX_VEHICLE_FLASH: {
            int kind=f->type==FX_VEHICLE_FLASH ? 0 : f->type-FX_MORTAR_CHARGE+1;
            const short *params=vehicle_fx_params[kind];
            int cell=params[0]+f->timer*params[1]/params[2];
            b.sheet=spr_vehicle_fx;b.sheet_w=SPR_VEHICLE_FX_W;b.fw=b.fh=16;
            b.frame_x=cell&7;b.frame_y=cell>>3;
            s32 size=params[3]*2;
            if (kind==3) size+=size*2*f->timer/params[2]; // source mortar trail radius animation 1 -> 3
            if (kind==5) size=size*(params[2]+79*f->timer)/(4*params[2]); // source expanding ring .25 -> 20
            b.w=b.h=size;b.y=f->y-size/2;
            if (kind && f->timer*2>params[2]) b.refract=f->timer*4>params[2]*3 ? 5 : 6;
            break;
        }
        default:
            if (f->type >= FX_IMP) {                      // impacts.png sequence: puffs centred on the hit, splashes and columns rise from it
                const u16 *q = &impact_seq[(f->type - FX_IMP) * 4];
                b.sheet = spr_impacts + q[1] * SPR_IMPACTS_W + q[0]; b.sheet_w = SPR_IMPACTS_W; b.fw = b.fh = q[2];
                b.frame_x = f->frame; b.frame_y = 0;
                b.w = b.h = q[2] == 32 ? 300 : 80;
                int seq = f->type - FX_IMP;
                b.y = seq == IM_WATER_SPLASH || seq == IM_GRENADE_DUST ? f->y : f->y - b.h / 2;
                b.bright = seq == IM_PLASMA_SPLASH || seq == IM_PP_IMPACT || seq == IM_OVERCHARGE_IMPACT || seq == IM_BULLET_SPARKS || seq == IM_METAL_SPARKS;
            } else { b.frame_x = 6 + (f->frame & 1); b.frame_y = 2; }
            break;
        }
        render_billboard(&b);
    }
    render_end();
}

// Kill-feed names: the profile name for this console's player, PLAYER n for
// other humans, call signs for bots.
static const char *feed_name(int i) { return display_name(i); }

// ---- pause -> CONTROLS (local overlay in the small font; the viewmodel's
// tiles lend the extra text strips). In a link match the sim keeps running.
enum { CTL_VISIBLE = 10 };
static u8 ctl_row, ctl_top, ctl_guide, ctl_dirty, ctl_hold, ctl_note_t;
static const char *ctl_note;

static void controls_open(void) { paused = 2; ctl_row = 0; ctl_top = 0; ctl_guide = 0; ctl_hold = 0; ctl_note_t = 0; hud_text_wide(1); }
static void controls_close(void) {
    paused = 1; hud_text_wide(0);
    if (ctl_dirty) { profile_save(); ctl_dirty = 0; }
    if (!det) { Actor *p = &act[local_player]; p->assist = profile.aim_assist; p->auto_pitch = profile.auto_pitch; }   // solo: at once
}

static void controls_input(void) {
    if (profile.motion_mode != MOTION_OFF) motion_sample();     // live readout
    if (ctl_note_t) ctl_note_t--;
    if (key_hit & KEY_B) { sfx_event(EV_MENU_BACK, 0, 3); if (ctl_guide) ctl_guide = 0; else controls_close(); return; }
    if (key_hit & KEY_R) { ctl_guide ^= 1; sfx(SFX_MENU_MOVE, 0); return; }
    if (ctl_guide) return;
    if (key_held & KEY_START) {
        if (++ctl_hold == 30) {
            if (profile.motion_mode != MOTION_OFF) { motion_calibrate(); ctl_note = "CALIBRATED: THIS POSE IS LEVEL"; sfx(SFX_MENU_OK, 0); }
            else { ctl_note = "TURN MOTION AIM ON FIRST"; sfx_event(EV_MENU_ERROR, 0, 3); }
            ctl_note_t = 60;
        }
    } else ctl_hold = 0;
    if (key_hit & KEY_UP) { ctl_row = (ctl_row + CR_ROWS - 1) % CR_ROWS; sfx(SFX_MENU_MOVE, 0); }
    if (key_hit & KEY_DOWN) { ctl_row = (ctl_row + 1) % CR_ROWS; sfx(SFX_MENU_MOVE, 0); }
    if (ctl_row < ctl_top) ctl_top = ctl_row;
    if (ctl_row >= ctl_top + CTL_VISIBLE) ctl_top = ctl_row - CTL_VISIBLE + 1;
    int d = (key_hit & KEY_RIGHT) ? 1 : (key_hit & (KEY_LEFT)) ? -1 : (key_hit & KEY_A) ? 1 : 0;
    if (ctl_row == CR_GUIDE && (key_hit & KEY_A)) { ctl_guide = 1; sfx(SFX_MENU_OK, 0); return; }
    if (ctl_row == CR_CALIBRATE && (key_hit & KEY_A)) { ctl_note = "HOLD START TO CALIBRATE"; ctl_note_t = 60; return; }
    if (d && controls_change(ctl_row, d)) {
        ctl_dirty = 1; sfx(SFX_MENU_MOVE, 0);
        if (det && (ctl_row == CR_ASSIST || ctl_row == CR_AUTOPITCH)) { ctl_note = "AIM ASSIST: FROM THE NEXT MATCH"; ctl_note_t = 75; }
    }
}

static void draw_controls_overlay(void) {
    REG_BLDCNT = 0x0004 | (3 << 6); REG_BLDY = 12;   // a full page: darken the world well below the text
    char b[48];
    if (ctl_guide) {
        b[0] = HUD_C_GOLD; b[1] = 0;
        { const char *t = "BUTTON GUIDE"; int n = 1; while (*t) b[n++] = *t++; b[n] = 0; }
        hud_text_center(10, b);
        const char *const *guide = controls_guide();
        for (int i = 0; i < CONTROLS_GUIDE_LINES; i++) {      // two columns: the guide pads them with spaces
            const char *t = guide[i];
            int n = 0; b[n++] = HUD_C_CYAN;
            while (*t && !(t[0] == ' ' && t[1] == ' ') && n < 46) b[n++] = *t++;
            b[n] = 0;
            hud_text(40, 22 + i * 10, b);
            while (*t == ' ') t++;
            n = 0; b[n++] = HUD_C_WHITE;
            while (*t && n < 46) b[n++] = *t++;
            b[n] = 0;
            hud_text(112, 22 + i * 10, b);
        }
        obj_text_center(148, "R OR B: BACK", PAL_GREY);
        return;
    }
    if (ctl_row < ctl_top) ctl_top = ctl_row;
    if (ctl_row >= ctl_top + CTL_VISIBLE) ctl_top = ctl_row - CTL_VISIBLE + 1;
    obj_text_center(4, "CONTROLS", PAL_YELLOW);
    for (int i = 0; i < CTL_VISIBLE && ctl_top + i < CR_ROWS; i++) {
        int r = ctl_top + i, y = 14 + i * 9, sel = r == ctl_row;
        obj_text(36, y, controls_label(r), sel ? PAL_WHITE : PAL_CYAN);
        char v[16]; controls_value(r, v);
        if (!v[0]) continue;
        int n = 0;
        b[n++] = sel ? HUD_C_GOLD : HUD_C_WHITE;
        if (sel && r < CR_CALIBRATE) { b[n++] = '['; b[n++] = ' '; }    // the small font has no < >
        for (const char *t = v; *t; t++) b[n++] = *t;
        if (sel && r < CR_CALIBRATE) { b[n++] = ' '; b[n++] = ']'; }
        b[n] = 0;
        hud_text(132, y, b);
    }
    if (ctl_top > 0 && ctl_top + CTL_VISIBLE < CR_ROWS) obj_text_center(105, "MORE ABOVE / BELOW", PAL_GREY);
    else if (ctl_top > 0) obj_text_center(105, "MORE ABOVE", PAL_GREY);
    else if (ctl_top + CTL_VISIBLE < CR_ROWS) obj_text_center(105, "MORE BELOW", PAL_GREY);
    char st[3][32]; controls_status(st);
    for (int i = 0; i < 3; i++) if (st[i][0]) obj_text_center(116 + i * 9, st[i], i ? PAL_GREY : PAL_WHITE);
    char rd[40]; controls_readout(rd);
    if (rd[0]) obj_text_center(141, rd, PAL_CYAN);
    if (ctl_note_t) obj_text_center(149, ctl_note, PAL_YELLOW);
    else obj_text_center(149, ctl_hold && profile.motion_mode ? "CALIBRATING... KEEP HOLDING START" : "LEFT/RIGHT CHANGE  R GUIDE  B BACK", PAL_GREY);
}
#define PAL_BLUE_TEXT PAL_CYAN

static void draw_score_rows(void) {
    for (int i = 0; i < nact; i++) {
        char row[24]; int k = 0; const char *n = display_name(i);
        while (*n && k < 11) row[k++] = *n++;
        while (k < 12) row[k++] = ' ';
        fmt_int(row + k, act[i].kills);
        obj_text(78, 50 + i * 10, row, i == local_player ? PAL_CYAN : PAL_WHITE);
    }
}

static void draw_hud(void) {
    Actor *p = &act[local_player];
    oam_begin();
    char b[24];
    if (paused == 2) { draw_controls_overlay(); oam_end(); return; }
    if (paused) {
        obj_text_center(44, "PAUSED", PAL_YELLOW);
        static const char *const items[4] = { "RESUME", "RESTART", "CONTROLS", "QUIT" }, *const link_items[3] = { "RESUME", "CONTROLS", "LEAVE GAME" };
        int ni = lockstep ? 3 : 4;
        for (int i = 0; i < ni; i++) obj_text_center(64 + i * 12, lockstep ? link_items[i] : items[i], i == pause_sel ? PAL_CYAN : PAL_WHITE);
        if (lockstep) obj_text_center(104, "THE MATCH KEEPS RUNNING", PAL_GREY);
    }
    if (wait_name) {
        char wb[28] = "WAITING FOR "; int k = 12; const char *n = wait_name;
        while (*n && k < 26) wb[k++] = *n++;
        wb[k] = 0;
        obj_text_center(30, wb, PAL_YELLOW);
    }
    if (msg_t[0] > 0) obj_text_center(26, msg[0], PAL_BLUE_TEXT);
    if (medal_txt && tick - medal_tick < 60) obj_text_center(36, medal_txt, PAL_WHITE);
    if (p->alive && !paused && actor_veh[local_player] < 0) {   // the enter hint beside a vehicle
        int vi = veh_near(p, 0);
        if (vi >= 0) {
            char vb[28]; int k = 0;
            for (const char *s = "START: "; *s; s++) vb[k++] = *s;
            for (const char *s = veh_names[veh[vi].type]; *s; s++) vb[k++] = *s;
            vb[k] = 0;
            obj_text_center(46, vb, PAL_WHITE);
        }
    }
    // Kill feed: bottom-left above the motion tracker, newest at the bottom, 4 s each.
    for (int k = 0, row = 0; k < nfeed; k++) {
        const FeedLine *f = &feed[nfeed - 1 - k];
        if (tick - f->tick > 120) continue;
        char line[48]; int n = 0;
        if (f->killer != 255) {
            line[n++] = hud_colour(armor_rgb[actor_col[f->killer]]);
            for (const char *s = feed_name(f->killer); *s && n < 18; s++) line[n++] = *s;
            line[n++] = ' ';
        }
        line[n++] = TXT_ICON + f->icon;
        if (f->head) line[n++] = TXT_ICON + ICON_KILL_HEADSHOT;
        line[n++] = ' ';
        line[n++] = hud_colour(armor_rgb[actor_col[f->victim]]);
        for (const char *s = feed_name(f->victim); *s && n < 46; s++) line[n++] = *s;
        line[n] = 0;
        hud_text(4, 114 - row * 8, line);
        row++;
    }
    // score: you vs leader
    int lead = -1, ls = -999;
    for (int i = 0; i < nact; i++) if (i != local_player && act[i].kills > ls) { ls = act[i].kills; lead = i; }
    fmt_int(b, p->kills); obj_text(240 - 40, 24, b, PAL_CYAN);
    if (lead >= 0) { fmt_int(b, act[lead].kills); obj_text(240 - 40, 34, b, PAL_RED); }
    // fps (debug readout)
    fmt_int(b, prof.fps_x10 / 10); obj_text(240 - 24, 150, b, PAL_GREY);
    if (!p->alive) {
        hud_world_blend(0, 0, 0, 0);
        if (!game_over) {
            char r[24] = "RESPAWN IN "; fmt_int(r + 11, (p->respawn + 29) / 30);
            obj_text_center(60, r, PAL_YELLOW);
        }
        oam_end();
        return;
    }
    int pi = near_weapon_pickup(p);
    if (radial_open) {
        static const char *const names_r[8] = { "ZOOM", "GRENADE", "FLASHLIGHT", "CROUCH", "SCORE", "RELOAD", "MELEE", "PAUSE" };
        char lab[28]; const char *v = "";
        int pt = radial_pointed;
        switch (pt) {
        case W_RZOOM: v = zoom_levels(p) == 1 ? " -" : p->zoom ? " OFF" : " 2X"; if (p->weapon[p->cur] == W_SNIPER && p->zoom == 1) v = " 8X"; break;
        case W_RGRENADE: v = p->nade_type ? ": FRAG" : ": PLASMA"; break;   // type this action selects
        case W_RFLASH: v = p->flashlight ? " OFF" : " ON"; break;
        case W_RCROUCH: v = p->crouch ? ": STAND" : ""; break;
        case W_RRELOAD: if (pi >= 0) v = ""; break;
        case W_RPAUSE:
            if (profile.sandbox_radial && !link_match.active) {
                int next = p->weapon[p->cur] < NUM_W ? (p->weapon[p->cur] + 1) % NUM_W : W_PISTOL;
                v = wdefs[next].name;
            }
            break;
        }
        lab[0] = 0;
        if (pt >= 0) {
            const char *n = (pt == W_RPAUSE && profile.sandbox_radial && !link_match.active) ? "NEXT: " :
                (pt == W_RRELOAD && pi >= 0) ? "PICK UP " : names_r[pt];
            int k = 0; while (*n) lab[k++] = *n++;
            if (pt == W_RRELOAD && pi >= 0) { n = wdefs[pick[pi].kind].name; while (*n && k < 26) lab[k++] = *n++; }
            while (*v && k < 27) lab[k++] = *v++;
            lab[k] = 0;
        }
        hud_draw_radial(pt, radial_disabled(p), pt >= 0 ? lab : "QUICK MENU", pt >= 0 ? "RELEASE SELECT" : "POINT WITH D-PAD");
        if (pt == W_RSCORE) draw_score_rows();
    } else if (score_peek) {
        obj_text_center(38, "SCOREBOARD", PAL_YELLOW);
        draw_score_rows();
    } else if (pi >= 0) {
        char pl[40]; int n = 0;
        pl[n++] = HUD_C_GOLD;
        for (const char *s = wdefs[pick[pi].kind].name; *s; s++) pl[n++] = *s;
        pl[n++] = HUD_C_BLUE;
        for (const char *s = profile.layout == LAYOUT_HALO ? "  PRESS START" : "  SELECT+DOWN-LEFT"; *s; s++) pl[n++] = *s;
        pl[n] = 0;
        hud_text_center(104, pl);
    }
    // Telefrag warning: a white lighten flash at the warning's strength (CE screen flash, 1 s, max intensity
    // telefrag/90), fading over a second once the teleport is no longer blocked; rumble as in CE.
    int flash = (tf_level * 16) >> 8;
    if (tf_level && p->alive && (tick & 3) == 0) rumble_pulse(1 + (tf_level >> 6));
    hud_world_blend(radial_open, p->flashlight, p->alive && p->camo ? 4 + camo_vis(p) * 12 / 256 : 0, flash);
    // After a teleport: CE's tint flash (0.35, 1, 0.35) at full strength fading over a second, as a
    // palette multiply of the world colours (red and blue scaled down), restored when it ends.
    EWRAM_BSS static u8 tinted;
    if (tp_flash || tinted) {
        tinted = tp_flash != 0;
        s32 k = tp_flash * 256 / 30, mm = 256 - ((k * 166) >> 8);
        for (int i = 32; i < 256; i++) {
            u16 c = world_palette[i];
            PAL_BG[i] = (((((c >> 10) & 31) * mm) >> 8) << 10) | (c & 0x03E0) | ((((c & 31) * mm) >> 8));
        }
    }
    if (stuck_flash && (stuck_flash & 2)) {           // stuck by a plasma grenade: blue screen-edge flash
        for (int x = 0; x < 240; x += 16) { obj_add(x, 0, 0, 0, HUD_T_BAR_FULL, PAL_CYAN, 0); obj_add(x + 8, 152, 0, 0, HUD_T_BAR_FULL, PAL_CYAN, 0); }
        for (int y = 16; y < 152; y += 16) { obj_add(0, y, 0, 0, HUD_T_BAR_FULL, PAL_CYAN, 0); obj_add(232, y + 8, 0, 0, HUD_T_BAR_FULL, PAL_CYAN, 0); }
    }
    if (game_over) obj_text_center(60, "GAME OVER", PAL_YELLOW);
    HudState h;
    int w = p->weapon[p->cur];
    h.weapon = w == W_NONE ? -1 : w;
    // Riding: the first-person viewmodel and hands (and their muzzle flash) only in a first-person
    // seat that 'allows weapons' (the Warthog passenger); restored on exit.
    h.vm_hidden = actor_veh[local_player] >= 0 && (!veh_fp_seat(local_player) ||
                  !(veh_info[veh[actor_veh[local_player]].type].weapon_seats >> actor_seat[local_player] & 1));
    h.vm_overlay = radial_open;
    h.mounted_reticle = -1;
    if (actor_veh[local_player] >= 0) {
        int type = veh[actor_veh[local_player]].type;
        if (actor_seat[local_player] == veh_info[type].gun_seat) h.mounted_reticle = type;
    }
    if (w != W_NONE) {
        h.mag = p->mag[p->cur];
        h.reserve = wdefs[w].energy ? -1 : p->reserve[p->cur];
        if (wdefs[w].energy) h.mag = (p->mag[p->cur] + 9) / 10;     // battery percent
        if (wdefs[w].energy && !wdefs[w].cost) h.mag = -1;           // unlimited (fuel rod): heat bar only
        hud_set_weapon(w);
    } else { h.mag = 0; h.reserve = 0; }
    h.shield = p->shield; h.overshield = p->overshield;
    h.shield_flash = p->alive && p->shield == 0 && p->overshield == 0 && tick % 40 < 7;   // depleted: the empty bar flashes (shield_colors.json)
    h.vm_alpha = p->alive && p->camo ? 4 + camo_vis(p) * 12 / 256 : 0;               // camo: translucent viewmodel (OBJ blending)
    if (h.vm_alpha >= 16) h.vm_alpha = 0;
    h.shield_max = SHIELD_MAX; h.health = p->health; h.health_max = HEALTH_MAX;
    h.frags = p->frags; h.plasmas = p->plasmas;
    h.nade_type = p->nade_type; h.zoom = zoom_mult(p);
    h.heat = w != W_NONE && wdefs[w].heat ? p->heat[p->cur] : -1;
    h.overheat = p->overheat;
    h.yaw = p->yaw;
    h.meter_heat = w != W_NONE ? p->heat[p->cur] : 0;
    h.meter_battery = w != W_NONE && wdefs[w].energy ? (p->mag[p->cur] + 9) / 10 : 0;
    h.meter_charge = w == W_PPISTOL ? (p->charge >= PP_CHARGE_T ? 100 : p->charge * 100 / PP_CHARGE_T) : 0;
    static int on_target;
    if ((frames & 3) == 0 && w != W_NONE) { s32 sl; on_target = find_aim_target(p, 600, wdefs[w].range8, &sl, !det) >= 0; }
    h.on_target = on_target;
    int fired = fire_visual(local_player, w);
    h.fire_frame = w == W_PPISTOL && p->charge >= PP_CHARGE_T ? 2 : (fired || (w == W_FLAME && p->flaming)) ? 1 : 0;
    if (w == W_AR && fired && avis[local_player].seq % 5) h.fire_frame = VM_AR_FLASH_FIRST + avis[local_player].seq % 4;
    if (w < NUM_W && avis[local_player].melee) {
        const u8 *mt = &vm_melee_timing[w * (VM_MELEE_FRAMES + 1)];
        int age = mt[0] - avis[local_player].melee, f = 0;
        while (f < VM_MELEE_FRAMES - 1 && age >= mt[f + 2]) f++;
        h.fire_frame = VM_MELEE_FIRST + f;
    }
    if (w == W_SHOTGUN && avis[local_player].reload_phase && !fired && !avis[local_player].melee) {
        const ActorVis *v = &avis[local_player];
        const u8 *samples = &vm_shotgun_reload_frames[(v->reload_phase - 1) * 4];
        int sample = 0;
        while (sample < 3 && v->reload_age >= samples[sample + 1]) sample++;
        h.fire_frame = VM_RELOAD_FIRST + (v->reload_phase - 1) * 4 + sample;
    }
#if defined(VM_MAG_RELOAD_SAMPLES)
    else if (w<NUM_W && w!=W_SHOTGUN && p->reload>0 && !fired && !avis[local_player].melee)
        h.fire_frame=mag_reload_frame(w,avis[local_player].reload_empty,p->reload);
#endif
    int anim_active = avis[local_player].melee ||
        (w == W_SHOTGUN && avis[local_player].reload_phase) ||
        (w < NUM_W && w != W_SHOTGUN && p->reload > 0);
    s32 bob = (!anim_active && p->walk_phase) ? fsin((u16)(p->walk_phase * 24)) : 0;
    h.bob_x = (bob * 3) >> 14;
    h.bob_y = (bob < 0 ? -bob : bob) * 3 >> 14;
#if !defined(VM_MAG_RELOAD_SAMPLES)
    h.bob_y += p->reload && w!=W_SHOTGUN ? 10 : 0; // preserved old-bake comparison path
#endif
    h.ndots = 0;
    s32 sn = fsin(p->yaw), cs = fcos(p->yaw);
    for (int i = 0; i < nact && h.ndots < 4; i++) {
        Actor *a = &act[i];
        if (i == local_player || !a->alive) continue;
        s32 rx = x8(a) - x8(p), rz = z8(a) - z8(p);
        s32 cx = (rx * cs - rz * sn) >> 14, cz = (rx * sn + rz * cs) >> 14;
        s32 range = 9 * 256;
        if (cx * cx + cz * cz > range * range) continue;
        s32 moving = (a->vx < -40 || a->vx > 40 || a->vz < -40 || a->vz > 40 || a->fire_anim);
        if (!moving) continue;
        h.dot_x[h.ndots] = cx * 13 / range; h.dot_y[h.ndots] = -cz * 13 / range;
        h.dot_pal[h.ndots] = PAL_DOT_RED; h.ndots++;
    }
    hud_draw(&h);
    oam_end();
}

// Looping sounds, local console only (they read sim state, never write it):
// the local player's plasma pistol charge hum, and the flame jet of the
// nearest flamethrower that is firing (the local one first).
int audio_loop(int event, s32 vol);
void audio_loop_volume(int h, s32 vol);
void audio_stop(int h);
void audio_engine(int slot, int start, int loop, int end, s32 vol, const short *mod, int scale);
EWRAM_BSS static s8 engine_vehicle;
EWRAM_BSS static u8 engine_air[VEH_MAX]; // presentation-only source airborne ticks, capped at the blend's saturation
EWRAM_BSS static u32 engine_tick;
static int engine_abs(int x) { return x < 0 ? -x : x; }
static int engine_scale(const Vehicle *v, int input) {
    const VehInfo *info = &veh_info[v->type];
    int maximum = engine_abs(info->max_fwd), reverse = engine_abs(info->max_rev);
    if (reverse > maximum) maximum = reverse;
    if (!maximum || !info->max_fwd) return 0;
    int desired = engine_abs(v->speed), limit = engine_abs(info->max_fwd);
    if (desired > limit * 2) desired = limit * 2;
    desired = (desired << 12) / limit;
    if (input == 1) return desired > 4096 ? 4096 : desired;
    if (input != 35) return 0; // source hover/boost state is not exported by this simulation
    const s16 forward[3] = {0, 0, 256}; s32 x, y, z;
    veh_local_pos(v, forward, &x, &y, &z);
    int actual = engine_abs((v->vx * (x - (v->x >> 4)) + v->vy * (y - (v->y >> 4)) + v->vz * (z - (v->z >> 4))) >> 8);
    if (actual > maximum * 2) actual = maximum * 2;
    actual = (actual << 12) / maximum;
    int air = engine_air[v - veh];
    // Source blend = clamp((airborne_ticks * .2 + 1) * .5, 0, 1).
    int scale = (actual * (5 - air) + desired * (5 + air)) / 10;
    return scale > 4096 ? 4096 : scale;
}
static void engine_sounds(int live) {
    if (!live || tick < engine_tick) for (int i = 0; i < VEH_MAX; i++) engine_air[i] = 0;
    if (live && tick != engine_tick) for (int i = 0; i < nveh; i++) {
        int delta = tick - engine_tick; if (delta < 0 || delta > 5) delta = 5;
        int air = veh[i].on_ground ? 0 : engine_air[i] + delta;
        engine_air[i] = air > 5 ? 5 : air;
    }
    engine_tick = tick;
    int nearest = -1; s32 distance = 0x7FFFFFFF;
    if (live) for (int i = 0; i < nveh; i++) {
        const Vehicle *v = &veh[i];
        if (!v->alive || v->seat[SEAT_DRIVER] < 0) continue;
        s32 d = player_dist8(v->x >> 4, v->y >> 4, v->z >> 4);
        if (d < distance) { distance = d; nearest = i; }
    }
    for (int slot = 0; slot < 2; slot++) {
        int vi = nearest >= 0 ? nearest : engine_vehicle;
        const short *track = vehicle_engine[vi >= 0 && vi < nveh ? veh[vi].type : 0][slot];
        const short *mod = vehicle_engine_scale[vi >= 0 && vi < nveh ? veh[vi].type : 0][slot];
        int vol = nearest >= 0 ? (64 - (distance >> 7)) : 0;
        if (vol < 0) vol = 0;
        int scale = nearest >= 0 ? engine_scale(&veh[nearest], mod[0]) : 0;
        audio_engine(slot, track[0], track[1], track[2], vol * track[3] >> 6, mod, scale);
    }
    engine_vehicle = nearest;
}
static int loop_h[3];
static void loop_set(int k, int ev, s32 vol) {
    if (vol <= 4) { if (loop_h[k]) { audio_stop(loop_h[k]); loop_h[k] = 0; } return; }
    if (!loop_h[k]) loop_h[k] = audio_loop(ev, vol);
    else audio_loop_volume(loop_h[k], vol);
}
static void ambient_sounds(int live);
static void loop_sounds(void) {
    Actor *p = &act[local_player];
    int live = !paused && !quit_to_menu;
    loop_set(0, EV_PLASMA_PISTOL_CHARGE, live && p->alive && p->weapon[p->cur] == W_PPISTOL && p->charge >= 6 ? 48 : 0);
    s32 best = 0x7FFFFFFF;
    for (int i = 0; i < nact; i++) {
        Actor *a = &act[i];
        if (!a->alive || !a->flaming || a->weapon[a->cur] != W_FLAME) continue;
        s32 d = i == local_player ? 0 : player_dist8(x8(a), y8(a), z8(a));
        if (d < best) best = d;
    }
    loop_set(1, EV_FLAME_LOOP, live && best != 0x7FFFFFFF ? 56 - (best >> 7) : 0);
    best=0x7FFFFFFF;
    for (int i=0;i<MAX_PROJ;i++) if (proj[i].type==P_MORTAR) {
        s32 d=player_dist8(proj[i].x>>4,proj[i].y>>4,proj[i].z>>4);
        if (d<best) best=d;
    }
    loop_set(2,EV_VEHICLE_WRAITH_PROJECTILE_LOOP,live && best!=0x7FFFFFFF ? 56-(best>>7) : 0);
    ambient_sounds(live);
    engine_sounds(live);
}
// Ambience (audio/ambient.json): the forest background at its gain, and the
// creek stream at the loudest emitter's gain x distance attenuation (full
// inside min, silent beyond max; volume only, DirectSound A is mono). Both
// fade in over 2 s, duck a little when 3+ effects play, and stop on pause.
void audio_ambient(int slot, int event, s32 vol);
int audio_busy(void);
static void ambient_sounds(int live) {
    Actor *p = &act[local_player];
    s32 fade = tick >= 60 ? 64 : (s32)tick * 64 / 60;
    if (audio_busy() >= 3) fade = fade * 3 / 4;
    s32 bg = live ? AMBIENT_BG_VOL * fade >> 6 : 0, st = 0;
    if (live) {
        s32 px = x8(p), py = y8(p) + EYE8, pz = z8(p);
        for (int i = 0; i < AMBIENT_EMITTERS; i++) {
            const int *e = &ambient_emitter[i * 6];
            s32 dx = px - e[0], dy = py - e[1], dz = pz - e[2];
            if (dx > e[5] || dx < -e[5] || dz > e[5] || dz < -e[5]) continue;
            s32 d = (s32)isqrt((u32)(dx * dx + dy * dy + dz * dz));
            s32 v = d <= e[4] ? e[3] : d >= e[5] ? 0 : e[3] * (e[5] - d) / (e[5] - e[4]);
            if (v > st) st = v;
        }
        st = st * fade >> 6;
    }
    audio_ambient(0, 0, bg);                              // slot 0: the forest background's permutations
    audio_ambient(1, 0, st);                              // slot 1: the stream's
}
static void loops_off(void) { loop_set(0, 0, 0); loop_set(1, 0, 0); loop_set(2,0,0); audio_ambient(0, 0, 0); audio_ambient(1, 0, 0); engine_sounds(0); }

static void results_screen(void);

static void pause_input(void) {
    motion_rumble(0);
    if (paused == 2) { controls_input(); return; }
    int nitems = lockstep ? 3 : 4;       // link: RESUME / CONTROLS / LEAVE GAME (the match never pauses)
    int ctl = lockstep ? 1 : 2;
    if (key_hit & KEY_START) paused = 0;
    if (key_hit & KEY_UP) { pause_sel = (pause_sel + nitems - 1) % nitems; sfx(SFX_MENU_MOVE, 0); }
    if (key_hit & KEY_DOWN) { pause_sel = (pause_sel + 1) % nitems; sfx(SFX_MENU_MOVE, 0); }
    if (key_hit & KEY_A) {
        sfx(SFX_MENU_OK, 0);
        if (pause_sel == 0) paused = 0;
        else if (pause_sel == ctl) controls_open();
        else if (!lockstep && pause_sel == 1) { match_init(); }
        else quit_to_menu = 1;
        ui_fire_latch = 1;
    }
}

// Rumble: pulses from this tick's events, then off; never left on.
static void rumble_tick(void) {
    int on = rumble_t > 0 && profile.rumble && !paused && !quit_to_menu;
    if (rumble_t) rumble_t--;
    motion_rumble(on);
}

// Solo (and replay): ticks follow the VBlank clock, inputs apply at once.
#define TICK_CATCHUP 16              // retain 30 Hz simulation through a slow rendered frame
static int solo_ticks(u32 now, u32 *last) {
    extern volatile u16 dbg_autoplay;
    int n = 0;
    while (now - *last >= 2 && n < TICK_CATCHUP && !quit_to_menu) {
        input_frame();
        if (paused) { pause_input(); st_combo = 1; }       // the key that closes the pause is not a tap
        else if (pause_pressed() && !game_over) { paused = 1; pause_sel = 0; }
        else {
            if (rep_mode == 2) { for (int h = 0; h < nhumans; h++) cmd_words[h] = tick < REP_TICKS && h < REP_HUMANS ? rep_words[tick][h] : NET_NEUTRAL2; }
            else if (det && dbg_autoplay) cmd_words[local_player] = net_autopilot_word(local_player, tick + 1);
            else if (!dbg_autoplay) {
                if (profile.motion_mode != MOTION_OFF) motion_sample();
                cmd_words[local_player] = build_word(&act[local_player], tick + 1);
            }
            sim_tick();
            after_tick();
            rumble_tick();
        }
        *last += 2; n++;
    }
    if (now - *last >= 2) *last = now;
    return n;
}

// Lockstep: tick T runs only when every human's word for T is in; the local
// word generated now is for T + D.
static int lockstep_ticks(u32 now, u32 *last) {
    extern volatile u16 dbg_autoplay;
    int n = 0, d = link_match.delay;
    while (now - *last >= 2 && n < TICK_CATCHUP && !quit_to_menu) {
        u32 t = tick + 1;
        if (!net_ready(t)) break;
        input_frame();
        if (paused) { pause_input(); st_combo = 1; }
        else if (pause_pressed() && !game_over) { paused = 1; pause_sel = 0; }
        u32 w = NET_NEUTRAL2;
        if (!paused && !quit_to_menu) {
            if (dbg_autoplay) w = net_autopilot_word(local_player, t + d);
            else {
                if (profile.motion_mode != MOTION_OFF) motion_sample();
                w = build_word(&act[local_player], t + d);
            }
        } else lk_neutral(t + d);
        net_gen(t + d, w);
        for (int h = 0; h < nhumans; h++) {
            cmd_words[h] = net_word(h, t);
            u32 la = net_left_at(h);
            if (la && t >= la && !act[h].is_bot) { act[h].is_bot = 1; message(actor_name(h), " LEFT - BOT PLAYS"); }
        }
        sim_tick();
        after_tick();
        rumble_tick();
        *last += 2; n++;
    }
    if (n) { wait_name = 0; if (now - *last >= 2) *last = now; return n; }
    // Stalled on a missing word: keep at most 3 ticks of catch-up, keep the
    // pause menu usable, and give up after 10 s of silence.
    if (now - *last > 6) *last = now - 6;
    u32 silent = 0;
    int s = net_stalled_slot(tick + 1, &silent);
    wait_name = s >= 0 && silent > 180 ? actor_name(s) : 0;
    if (s >= 0 && silent > 60) {
        input_frame();
        if (paused) { pause_input(); st_combo = 1; } else if (pause_pressed()) { paused = 1; pause_sel = 0; }
    }
    if (s >= 0 && silent > 600 && !quit_to_menu) { link_match.end_msg = "CONNECTION LOST"; quit_to_menu = 2; }
    motion_rumble(0);                    // stalled: no ticks, no pulses
    return 0;
}

// ---- fixed-pose render benchmark (tools/mgba_harness.py poses): render-only
// cost from every spawn and every 4th nav node (4 yaws each), cheapest of 3
// frames per pose, so A/B decisions are free of the autoplay route noise.
volatile u16 dbg_pose_bench;      // harness: 1 = run it at the next match start; 2 = done
EWRAM_BSS volatile u16 dbg_pose_veh;        // harness: 1 = draw the match's vehicles in every pose (timed with the frame)
EWRAM_BSS u32 pose_result[8];     // total cycles, poses, tris drawn, worst pose cycles, worst pose index, pixels, billboard cycles, xform cycles
static void pose_bench(void) {
    u32 total = 0, tris = 0, worst = 0, wi = 0, n = 0, pix = 0, bbc = 0, xf = 0;
    int np = WORLD_SPAWNS + (NAV_NODES + 3) / 4 * 4;
    for (int i = 0; i < np; i++) {
        Camera c = { 0 };
        if (i < WORLD_SPAWNS) {
            const s16 *sp = &world_spawns[i * 4];
            c.x = sp[0]; c.y = sp[1] + EYE8; c.z = sp[2]; c.yaw = sp[3];
        } else {
            int k = i - WORLD_SPAWNS, nn = (k >> 2) * 4;
            if (nn >= NAV_NODES) break;
            c.x = nav_nodes[nn * 3]; c.y = nav_nodes[nn * 3 + 1] + EYE8; c.z = nav_nodes[nn * 3 + 2]; c.yaw = (u16)((k & 3) * 16384 + 3000);
        }
        u32 best = 0xFFFFFFFF, bt = 0, bp = 0, bb = 0, bx = 0;
        for (int r = 0; r < 3; r++) {
            render_begin(&c, video_backbuffer());
            prof_acc.avg_bb = 0;
            u32 t0 = timer_cycles();
            if (dbg_pose_veh) veh_draw(map_id,-1,&camera);
            render_end();
            u32 dt = timer_cycles() - t0;
            if (dt < best) { best = dt; bt = prof.tris_drawn; bp = prof.pixels; bb = prof_acc.avg_bb; bx = prof.transform; }
        }
        prof_acc.avg_bb = 0;
        total += best; tris += bt; pix += bp; bbc += bb; xf += bx; n++;
        video_flip();                 // show each pose (not timed): the screen must not look frozen
        collide_scratch_reset();
        if (best > worst) { worst = best; wi = i; }
    }
    pose_result[0] = total; pose_result[1] = n; pose_result[2] = tris; pose_result[3] = worst; pose_result[4] = wi; pose_result[5] = pix; pose_result[6] = bbc; pose_result[7] = xf;
    dbg_pose_bench = 2;
}

void match_run(void) {
    extern volatile u16 dbg_link_loop;
    if (dbg_link_loop && !link_match.active) {   // harness: lockstep against the loopback peer
        link_match.active = 1; link_match.loopback = 1; link_match.human_mask = 3; link_match.self_id = 0;
        link_match.delay = 3; link_match.seed = rng_peek() & 0x3FFFFF; link_match.map = setup.map;
        if (setup.bots > 2) setup.bots = 2;
    }
    link_match.end_msg = 0;
    match_init();
    if (lockstep) { net_loop_reset(); net_match_begin(link_match.human_mask, link_match.self_id, link_match.delay, link_match.loopback); }
    video_init_mode4();
    for (int i = 0; i < 256; i++) PAL_BG[i] = world_palette[i];
    {   // Armour colours into the player slots of the world palette (16 + slot*4).
        u8 humans[MAX_ACTORS], cols[MAX_ACTORS];
        for (int i = 0; i < MAX_ACTORS; i++) humans[i] = profile.armor;
        // Humans wear their own profile colour (exchanged in the lobby); without it, an offset of ours.
        for (int i = 0; i < nhumans && i < MAX_ACTORS; i++) {
            humans[i] = (u8)((profile.armor + 3 * (i != local_player) * (i + 1)) % ARMOR_COLOURS);
            if (lockstep && !link_match.loopback && i != local_player && (net_peer[human_id[i]].prof_bits & (1 << 11)))
                humans[i] = net_peer[human_id[i]].armor;
        }
        armor_assign(cols, nact, humans, nhumans);
        for (int i = 0; i < nact; i++) { armor_ramp(cols[i], &PAL_BG[16 + act[i].team * 4]); actor_col[i] = cols[i]; }
    }
    oam_hide_all();
    hud_init();
    if (dbg_pose_bench == 1) pose_bench();
    u32 last = vblank_count, fps_t = vblank_count, worst = 0, net_cyc = 0;
    frames = 0; fps_vb = 0; wait_name = 0;
    link_isr_cycles = 0;
    match_running = 1;
    while (!quit_to_menu) {
        u32 t0 = timer_cycles();
        u32 now = vblank_count; int n;
        if (lockstep) {
            net_match_poll();
            u32 tn = timer_cycles();
            net_cyc += tn - t0;
            n = lockstep_ticks(now, &last);
            u32 tm = timer_cycles();
            net_match_poll();                      // send this frame's words without waiting for the next
            net_cyc += timer_cycles() - tm;
            if (net_sync_lost && !quit_to_menu) { link_match.end_msg = net_sync_lost == 1 ? "SYNC LOST" : "LINK ERROR"; quit_to_menu = 2; }
        } else n = solo_ticks(now, &last);
        u32 t1 = timer_cycles();
        loop_sounds();
        draw_world();
        collide_scratch_reset();
        draw_hud();
        u32 t2 = timer_cycles();
        prof.sim = t1 - t0;
        prof.frame = t2 - t0;
        if (prof.frame > worst) {
            worst = prof.frame;
            prof_acc.wf_sim = prof.sim; prof_acc.wf_xform = prof.transform; prof_acc.wf_raster = prof.raster; prof_acc.wf_ticks = n;
        }
        frames++;
        Profile *ac = &prof_acc;
        ac->avg_frame += prof.frame; ac->avg_sim += prof.sim; ac->avg_xform += prof.transform;
        ac->avg_raster += prof.raster; ac->avg_tris += prof.tris_drawn; ac->pixels += prof.pixels; ac->binned += prof.binned;
        if (vblank_count - fps_t >= 60) {
            prof.fps_x10 = frames * 600 / (vblank_count - fps_t);
            prof.worst_frame = worst; worst = 0;
            prof.wf_sim = prof_acc.wf_sim; prof.wf_xform = prof_acc.wf_xform; prof.wf_raster = prof_acc.wf_raster; prof.wf_ticks = prof_acc.wf_ticks;
            u32 *src = &ac->ticks, *dst = &prof.ticks;     // window sums -> per-frame averages
            for (int i = 0; i < 16; i++) { dst[i] = src[i] / frames; src[i] = 0; }   // ticks .. avg_nstk
            prof.link_isr = link_isr_cycles / frames; link_isr_cycles = 0;
            prof.net = net_cyc / frames; net_cyc = 0;
            dbg_printf("fps %d.%d frame %u clear %u xform %u raster %u sim %u tris %u",
                       (int)(prof.fps_x10 / 10), (int)(prof.fps_x10 % 10), prof.frame, prof.clear, prof.transform, prof.raster, prof.sim, prof.tris_drawn);
            frames = 0; fps_t = vblank_count;
        }
        if (rep_mode == 2 && rep_pass == 2) {      // replay pass 2: uneven frame times (catch-up ticks shift)
            rep_frame_rng = rep_frame_rng * 1664525u + 1013904223u;
            for (volatile u32 i = (rep_frame_rng >> 18) * 6; i; i--) ;
        }
        video_flip();
        collide_scratch_reset();
    }
    REG_BLDCNT = 0;
    loops_off();
    motion_rumble(0);
    if (paused == 2) controls_close();
    hud_text_wide(0);
    video_flush();                    // no queued world frame may flip over the menus
    if (lockstep) {
        rep_info.sync_checks = net_hash_checks; rep_info.resends = net_resends;
        if (quit_to_menu == 1) net_leave();                 // others continue with a bot in our slot
        else for (int f = 0; f < 30; f++) { video_wait_vblank(); net_match_poll(); }   // answer last resends
        net_match_end();
        link_match.resume = !link_match.loopback;           // back to the System Link lobby
        if (link_match.loopback) { link_match.active = 0; link_match.loopback = 0; }
    }
    match_running = 0;
    if (quit_to_menu == 2) results_screen();
    link_match.active = 0;
}

// ---------------------------------------------------------------- results
static void results_screen(void) {
    video_init_menu(menu_pal);         // also resets BG2Y: the match may have left it on row 80
    u16 *pg = (u16 *)VRAM;
    menu_background(pg);   // foreground decode: link/audio IRQs stay timely
    REG_DISPCNT &= ~DCNT_PAGE;
    int order[4] = { 0, 1, 2, 3 };
    for (int i = 0; i < nact; i++) for (int j = i + 1; j < nact; j++)
        if (act[order[j]].kills > act[order[i]].kills) { int t = order[i]; order[i] = order[j]; order[j] = t; }
    text_draw_center(pg, 20, link_match.end_msg ? link_match.end_msg : "GAME OVER", MENU_TEXT_BASE + 4);
    text_draw_center(pg, 36, act[order[0]].kills >= setup.score_limit && order[0] == local_player ? "YOU WIN" : "YOU LOSE", MENU_TEXT_BASE + 0);
    text_draw(pg, 40, 60, "PLAYER", MENU_TEXT_BASE + 1);
    text_draw(pg, 128, 60, "KILLS", MENU_TEXT_BASE + 1);
    text_draw(pg, 176, 60, "DEATHS", MENU_TEXT_BASE + 1);
    for (int i = 0; i < nact; i++) {
        Actor *a = &act[order[i]];
        char b[8];
        u8 c = order[i] == local_player ? MENU_TEXT_BASE + 4 : MENU_TEXT_BASE + 0;
        text_draw(pg, 40, 76 + i * 14, display_name(order[i]), c);
        if (lockstep && a->is_bot && order[i] >= nhumans) text_draw(pg, 112, 76 + i * 14, "BOT", MENU_TEXT_BASE + 2);
        fmt_int(b, a->kills); text_draw(pg, 144, 76 + i * 14, b, c);
        fmt_int(b, a->deaths); text_draw(pg, 192, 76 + i * 14, b, c);
    }
    text_draw_center(pg, 140, "PRESS A", MENU_TEXT_BASE + 2);
    for (;;) {
        video_wait_vblank(); video_wait_vblank();
        if (lockstep) link_poll();
        input_frame();
        if (key_hit & (KEY_A | KEY_START)) { sfx(SFX_MENU_OK, 0); break; }
    }
}
