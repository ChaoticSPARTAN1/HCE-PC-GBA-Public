// Vehicles: cooked meshes (tools/cook_vehicles.py), deterministic physics
// (vehicle.c) and the mesh renderer entry (render.arm.c).
#pragma once
#include "engine.h"

// VT_WARTHOG_MP: the PC maps' vehicles\warthog\mp_warthog (its own speeds; the Warthog's model).
// VT_WRAITH: the campaign Wraith (retail PC a50.map), available through custom sandbox settings.
// Its source driver is hidden; the sandbox allows that seat without inventing an MP rider pose.
enum { VT_WARTHOG, VT_GHOST, VT_SCORPION, VT_BANSHEE, VT_RWARTHOG, VT_TURRET, VT_WARTHOG_MP, VT_WRAITH, VEH_TYPES };
#define VT_IS_HOG(t) ((t) == VT_WARTHOG || (t) == VT_WARTHOG_MP)
#define VEH_MAX   32                 // spawned vehicles per match (the ROM placement tables hold every placement)
#define VEH_SEATS 5                  // the Scorpion's driver + 4 passengers (unit seats)
#define VEH_PAIR_WORDS ((VEH_MAX*(VEH_MAX-1)/2+31)/32)
enum { SEAT_DRIVER, SEAT_GUNNER, SEAT_PASSENGER };   // Warthog order; the Scorpion: driver, then LF, RF, LB, RB

// ---- cooked data (build/gen/vehicle_data.c)
// Vertices are Q8 vehicle-local: x right, y up, z forward at yaw 0.
// uv: Q4 texels of the triangle's 64x64 page (wrapping, as world textures); n Q7, d Q8.
typedef struct { u16 a, b, c; u8 light, page; s16 uv[6]; s8 nx, ny, nz, group; s16 d; } VehTri;
typedef struct { const s16 *verts; const VehTri *tris; u16 nverts, ntris, nhull, npages; s16 pivot[3]; s16 radius, height; } VehMesh;
#define VEH_MAX_PAGES 4                              // texture pages per vehicle (tools/bake/bake_vehicles.py MAX_PAGES)
// A scenario placement: team (multiplayer_team_index) and multiplayer_spawn_flags
// (bits 0-3 "<game type> default", 8-11 "<game type> allowed": slayer, ctf, king, oddball).
typedef struct { s16 x, y, z; u16 yaw; u8 type, team; u16 flags; } VehPlace;
#define VEH_PLACE_CUSTOM 0x8000      // cooker-derived sandbox pad; never a scenario default
typedef struct { s16 x, y, z, r; } VehSphere;                // Q8 vehicle-local (collision tag pathfinding spheres)
extern const VehMesh veh_mesh[VEH_TYPES];
extern const VehMesh veh_mesh_far[VEH_TYPES];      // distance LOD
extern const VehMesh veh_mesh_high[VEH_TYPES], veh_mesh_medium[VEH_TYPES];
#define veh_mesh_high_far veh_mesh_high
#define veh_mesh_medium_far veh_mesh_medium
extern const u8 *const veh_atlas_high[][VEH_TYPES], *const veh_atlas_medium[][VEH_TYPES];
extern const u8 veh_tier_actual[2][VEH_TYPES];
extern const u8 *const veh_atlas[][VEH_TYPES];      // [map][type]: npages x 4096 texels (map palette), 0 if the map places none
extern const VehPlace *const veh_places[];
extern const u8 veh_nplaces[];
extern const u8 veh_flagged[];                      // 1: the map's placements carry spawn flags (PC scenario)
extern const VehSphere *const veh_sph[VEH_TYPES];
extern const u8 veh_nsph[VEH_TYPES];

// ---- renderer: one transformed mesh, depth-sorted with the world (render-only)
typedef struct { const VehMesh *mesh, *far; const u8 *tex; s32 x, y, z; u16 yaw; s16 pitch, roll, turret; } MeshInst;   // Q8 position
void render_mesh(const MeshInst *m);
// encoding0: raw4bpp. encoding1: u16 stream length + bounded VRAM-safe LZ77.
typedef struct { const u8 *pixels; u8 w, h; s16 width8, height8, dx8, dy8; u8 encoding; } VehSpriteCell;
// near_pitch_max uses former padding:0 means the original +15 degree set.
typedef struct { const VehSpriteCell *cells; const u8 *rolls; const u16 *body[2], *turret[2]; u8 pose_bits, near_pitch_max; } VehSprite;
_Static_assert(sizeof(VehSpriteCell)==16 && sizeof(VehSprite)==28, "Vehicle sprite padding ABI changed");
extern const VehSprite veh_sprite[VEH_TYPES];
extern const u8 veh_sprite_remap[][VEH_TYPES][16];
int render_vehicle_sprite(const MeshInst *m, int type, int map, int prefer, u8 *far_state);
typedef struct { s32 x, y, z; u16 c[4]; u8 n, valid; } VisCache;   // render-only: the clusters whose spheres hold a point
int  render_visible8(s32 x, s32 y, s32 z, VisCache *vc);   // 0: every such cluster is outside the camera cell's PVS

// ---- match settings: Halo PC game-variant vehicle options (ui.map strings)
enum { VSET_DEFAULT, VSET_NONE, VSET_WARTHOGS, VSET_GHOSTS, VSET_SCORPIONS, VSET_RWARTHOGS, VSET_BANSHEES, VSET_TURRETS, VSET_CUSTOM, VSET_COUNT };
#define VCUSTOM_TYPES 6                              // custom counts: warthog, ghost, scorpion, rocket warthog, banshee, gun turret
#define VCUSTOM_MAX   4                              // "Up to four ... will spawn"
#define VRESPAWN_OPTS 7                              // never, 30 s, 60 s, 90 s, 2 min, 3 min, 5 min
extern const u8 vset_type[VCUSTOM_TYPES];            // variant vehicle order -> VT_*
extern const u16 vrespawn_secs[VRESPAWN_OPTS];
enum { GT_SLAYER, GT_CTF, GT_KING, GT_ODDBALL, GT_RACE };   // spawn-flag game types (race has no flag)

// ---- simulation (30 Hz, deterministic: no rng, no render state)
typedef struct {
    s32 x, y, z, vx, vy, vz;         // Q12
    u16 yaw; s16 pitch, roll;        // body attitude, binary angles (pitch + = nose up, roll + = right side down)
    s16 turret;                      // turret / gun yaw relative to the hull
    s16 speed;                       // banshee: the throttle speed (vehicle 'speed'), Q12 per tick
    s16 idle, cooldown, cooldown2;   // idle: ticks empty and away from the placement; cooldown2: secondary trigger
    s16 in_fwd, in_str; u16 in_yaw; s16 in_pitch;   // the driver's input this tick
    u8 type, alive, on_ground, place, alt, loaded, spin;  // alt: barrel; loaded: rounds fired from the magazine; spin: trigger spin-up Q8
    s8 seat[VEH_SEATS];              // actor index per seat, -1 empty
    u8 ground_t;                     // ghost: ticks hovering on the ground (CE on_ground_ticks, capped)
    u8 upend, upend_t;               // CE vehicle upending: type 1-4 (0 none) and its ticks (flipping, game.c)
    s16 turn;                        // CE vehicle 'turn': jeep wheel angle (binary angle), tank tread turn speed (Q12),
                                     // ghost yaw rate (binary angle per tick)
} Vehicle;

enum { VDF_EXPLOSIVES = 1, VDF_OCCUPIED = 2, VDF_COLLIDES = 4 };   // collision tag flags; vehicle 'causes collision damage'
typedef struct {
    s16 max_fwd, max_rev, accel, decel;   // Q12 per tick, per tick^2 (vehicle tag)
    s16 maxturn, turnrate;           // jeep: 'maximum left/right turn' (wheel angle) and 'turn rate' per tick, binary angle
    s16 base8;                       // jeep: front-back tyre distance; tank: left-right tread distance (physics mass points), Q8
    s16 wx8, wf8, wb8;               // floor probes: tyre/tread contact points (physics mass points), Q8 lateral, front, back
    s16 grip12;                      // physics 'ground friction', Q12
    s16 radius8, height8;            // engine wall/floor proxy (not a CE value)
    u8 seats;                        // seat count
    u8 hidden;                       // seats whose riders are inside the hull (bit per seat: no sprite, hull takes direct hits)
    u8 gun_seat;                     // seat that fires the mounted weapon (255 none)
    u8 rider_frac8;                  // unit 'rider damage fraction', Q8
    u8 dmgflags;                     // VDF_*
    u8 needs_driver;                 // seats flagged 'not valid without driver' (bit per seat)
    s16 seat8[VEH_SEATS][3];         // seat marker (the rider is attached there), Q8 vehicle-local
    s16 enter8[VEH_SEATS][3];        // the seat's '<marker> enter' marker (entry point stand-in), Q8
    u8 tp_seats;                     // seats flagged 'third person camera' (else first person at cam8)
    u8 weapon_seats;                 // seats flagged 'allows weapons' (the rider's own weapon and viewmodel)
    u8 anim_seats;                   // seats the rider's animation graph has a pose for (CE: only those are entered)
    s8 seated_row[VEH_SEATS];        // soldier_seated.png row (-1 none / hidden, -2 by the rider's weapon class)
    s16 seat_yaw[VEH_SEATS];         // the seat marker's yaw against the hull (binary angle)
    s16 cam8[VEH_SEATS][3];          // first-person seats: the seat's camera marker, Q8
} VehInfo;
enum { SEATED_W_DRIVER, SEATED_W_GUNNER, SEATED_W_PASS_RIFLE, SEATED_W_PASS_PISTOL, SEATED_W_PASS_MISSILE,
       SEATED_G_DRIVER, SEATED_GT_GUNNER, SEATED_S_PASSENGER };   // tools/bake/bake_soldier_seated.py ROWS
extern const VehInfo veh_info[VEH_TYPES];
extern Vehicle veh[VEH_MAX];
extern int nveh;
extern u32 veh_pair_clear[VEH_PAIR_WORDS]; // exact proven-negative pair memo; no simulation state
void veh_pair_forget(int index);          // every hull-pose writer invalidates its pair entries
int  veh_pair_known_clear(int first,int second); // first < second
void veh_pair_remember_clear(int first,int second);

int  veh_spawn_allowed(int map, int place, const VehSettings *s, int gametype, u8 placed[2][VEH_TYPES]);
int  veh_custom_capacity(int map, int side, int type); // safe pads available for the current map
void veh_init(int map, s32 kill_y8, const VehSettings *s, int gametype);   // spawn the placements the settings allow
void veh_physics(Vehicle *v);                    // one tick from in_* (also unmanned: coasting, settling)
void veh_seat_pos(const Vehicle *v, int seat, s32 *x, s32 *y, s32 *z);   // Q12 world
void veh_local_pos(const Vehicle *v, const s16 *l8, s32 *x, s32 *y, s32 *z);   // vehicle-local Q8 -> world Q8
s32  veh_up_k(const Vehicle *v);                // the hull's up vector, vertical part (Q14)
void veh_flip_start(Vehicle *v, s32 px8, s32 pz8);   // CE player action 'flip vehicle' (from the player at px, pz)
int  veh_idle_tick(Vehicle *v, int empty, s32 respawn_ticks);   // 1 when it returned to its placement
void veh_reset(Vehicle *v);                      // back at its placement
void veh_sphere_world(const Vehicle *v, int k, s32 *x, s32 *y, s32 *z);   // Q8
void veh_draw(int map,int preferred_vehicle,const Camera *view); // SUPER LOW prioritizes this console's rider (render-only)
u32  veh_hash(u32 h);
extern u16 dbg_veh_cull[2];                      // render-only counters: [0] PVS-culled, [1] drawn (last frame)
