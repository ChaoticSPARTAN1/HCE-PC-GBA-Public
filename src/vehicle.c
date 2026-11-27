// Vehicles: spawning from the ROM placement tables per the match's vehicle
// options, idle return, and deterministic fixed-point physics per type
// (Warthog: four-wheel suspension on the collision floors; Ghost: hover;
// Banshee: the CE alien-fighter flight model; Scorpion: tank hull + turret;
// turret: fixed mount). Seats, weapons, damage and bots are game.c's (they
// need the actor code). 30 Hz, Q12 positions/velocities like actors;
// collision in Q8. CE multiplayer vehicles have no body vitality (placements'
// body_vitality 0): they are never destroyed. Sources: vehicles3d/RESULT2.md.
#include "vehicle.h"

// CE global gravity 9.78 m/s^2 / 3.048 m per unit / 30^2 = 0.003565 wu/tick^2 (matching decomp
// physics/physics.c global_gravity) times the vehicles' physics 'gravity scale' 1.0.
#define VGRAVITY 15                  // Q12 per tick^2

// Sources (vehicles.json from the owned caches; RESULT3.md): max_fwd/max_rev/accel/decel: vehicle
// 'maximum forward/reverse speed', 'speed acceleration/deceleration' (x4096); maxturn/turnrate:
// jeep 'maximum left turn' 30 deg and 'turn rate' 180 deg/s (6 deg per tick); base8 and the
// probes: the physics tag's mass points (Warthog tyres x +0.67 / -0.63, y +-0.38; Scorpion treads
// x +1.2 / -1.159, y +-0.78..0.87, mean 0.825); grip12: physics 'ground friction' (0.2; mp_warthog
// and rwarthog 0.23); seat8: the seat markers, enter8: the '<seat> enter' markers (model);
// rider_frac8: unit 'rider damage fraction' (0.18, 0.25 banshee, 0.08 turret); dmgflags:
// collision 'only damaged by explosives' / 'only damaged while occupied', vehicle 'causes
// collision damage'; needs_driver: seat flag 'not valid without driver'. radius8/height8: this
// engine's wall/floor proxy (round 1, not a CE value).
// Seat flags (unit seats): driver and gunner 'third person camera', passenger 'allows weapons' (first
// person at the 'camera rider' marker); Scorpion: driver third person, the passengers first person at
// their '<seat> camera' markers; the MP biped graph has seat poses for every seat but the Scorpion's
// RF / LB / RB ('scorpionLF' only), so CE never seats a player there. seat_yaw: the passenger markers
// of the Scorpion turn -90 / +90 deg about up (right / left in this engine's yaw).
#define HOG_SEATS { { -42, 100, -6 }, { 0, 193, -159 }, { 41, 148, -30 } }, { { -154, 0, -6 }, { 0, 0, -304 }, { 154, 0, -6 } },                   0x3, 0x4, 0x7, { SEATED_W_DRIVER, SEATED_W_GUNNER, -2 }, { 0 }, { { 0 }, { 0 }, { 41, 206, 18 } }
const VehInfo veh_info[VEH_TYPES] = {
    // max_fwd rev  acc  dec maxturn rate base  wx   wf    wb grip   rad  hgt seats hid gun       rider flags                        drv
    { 1044, 410, 11, 45, 5461, 1092, 333,  97, 172, -161,  819, 141, 230, 3, 0, SEAT_GUNNER, 46, VDF_EXPLOSIVES | VDF_COLLIDES, 0, HOG_SEATS },   // warthog
    {  922,   0, 20,  0,    0,    0,   0,   0,   0,    0,  819, 128, 128, 1, 0, SEAT_DRIVER, 46, VDF_EXPLOSIVES | VDF_COLLIDES, 0,
       { { 0, 29, -19 } }, { { 0, 29, -19 } }, 0x1, 0, 0x1, { SEATED_G_DRIVER }, { 0 }, { { 0 } } },                                          // ghost
    {  573, 492,  8, 25,    0,    0, 422, 211, 307, -297,  819, 282, 333, 5, 1, SEAT_DRIVER, 46, VDF_EXPLOSIVES | VDF_COLLIDES, 0x1E,
       { { -48, 132, -2 }, { -217, 143, 83 }, { 217, 143, 87 }, { -243, 143, -136 }, { 243, 143, -135 } },
       { { -300, 19, 8 }, { -324, 19, 69 }, { 313, 19, 94 }, { -343, 19, -144 }, { 346, 19, -124 } },
       0x1, 0, 0x3, { -1, SEATED_S_PASSENGER, SEATED_S_PASSENGER, SEATED_S_PASSENGER, SEATED_S_PASSENGER }, { 0, 16384, -16384, 16384, -16384 },
       { { 0 }, { -217, 201, 83 }, { 217, 201, 87 }, { -243, 201, -136 }, { 243, 201, -135 } } },                                              // scorpion
    {  901, 123, 33, 66,    0,    0,   0,   0,   0,    0,  819, 230, 205, 1, 1, SEAT_DRIVER, 64, VDF_OCCUPIED | VDF_COLLIDES,   0,
       { { 0, 205, -23 } }, { { 0, 97, -278 } }, 0x1, 0, 0x1, { -1 }, { 0 }, { { 0 } } },                                                     // banshee
    { 1126, 492, 11, 45, 5461, 1092, 333,  97, 172, -161,  942, 141, 230, 3, 0, SEAT_GUNNER, 46, VDF_EXPLOSIVES | VDF_COLLIDES, 0, HOG_SEATS },   // rocket warthog
    {    0,   0,  0,  0,    0,    0,   0,   0,   0,    0, 2048, 128, 215, 1, 0, SEAT_DRIVER, 20, VDF_EXPLOSIVES,                0,
       { { 0, 134, -15 } }, { { 0, 134, -15 } }, 0x1, 0, 0x1, { SEATED_GT_GUNNER }, { 0 }, { { 0 } } },                                       // turret
    { 1126, 492, 11, 45, 5461, 1092, 333,  97, 172, -161,  942, 141, 230, 3, 0, SEAT_GUNNER, 46, VDF_EXPLOSIVES | VDF_COLLIDES, 0, HOG_SEATS },   // mp_warthog (PC maps)
    // Wraith (a50.map vehicles\wraith\wraith; blender-vehicles wraith/wraith_tags.json): 'alien scout', maximum
    // forward speed 0.125, speed acceleration 0.002, ground friction 0.2, rider damage fraction 0, collision flags
    // none, 'causes collision damage'. One seat 'wraith-driver' (invisible, driver, gunner, third person camera) at
    // the 'driver' marker, entry stand-in 'driver enter'. The sandbox extension permits this hidden seat
    // without an MP rider pose: no replacement body animation is drawn. rad/hgt: engine proxy from the mesh
    // bounds (x +-1.51, top 1.18), not CE values.
    {  512,   0,  8,  0,    0,    0,   0,   0,   0,    0,  819, 387, 302, 1, 1, SEAT_DRIVER,  0, VDF_COLLIDES,                  0,
       { { 0, 138, -3 } }, { { 258, 60, -136 } }, 0x1, 0, 0x1, { -1 }, { 0 }, { { 0 } } },                                                   // wraith
};
// Banshee (vehicles\banshee\banshee_mp vehicle block): turn rate 0.13 (attitude gain
// turn_rate/pi per tick), maximum left turn pi/2 (bank at full side speed), fixed gun
// pitch 0.2618 rad; physics 'body antigrav' height 0.75, air friction 0.005.
#define BANSHEE_GAIN12   169         // 0.13 / pi, Q12
#define BANSHEE_BANK     16384       // pi/2
#define BANSHEE_GUNPITCH 2731        // 0.2618 rad
#define BANSHEE_HOVER8   192         // 0.75 units
#define HOME_AWAY8       512         // 2 units (OpenCE game_engine.c VEHICLE_HOME_AWAY_SQUARED 4.0)

// Halo PC variant order (ui.map: WARTHOG, GHOST, SCORPION, ROCKET WARTHOG, BANSHEE, GUN TURRET).
const u8 vset_type[VCUSTOM_TYPES] = { VT_WARTHOG, VT_GHOST, VT_SCORPION, VT_RWARTHOG, VT_BANSHEE, VT_TURRET };
// The variant vehicle type of a VT_* (OpenCE game_engine_variant_vehicle_type: by the tag's
// name, so mp_warthog counts as a Warthog), counted per type and team under CUSTOM.
static int vclass(int t) { return t == VT_WARTHOG_MP ? VT_WARTHOG : t; }
const u16 vrespawn_secs[VRESPAWN_OPTS] = { 0, 30, 60, 90, 120, 180, 300 };

EWRAM_BSS Vehicle veh[VEH_MAX];         // EWRAM: IWRAM is full
EWRAM_BSS int nveh;
EWRAM_BSS static const VehPlace *places;
EWRAM_BSS static s32 kill_y8;

// Collision geometry is static. Once an empty, motionless hull's complete
// physics step leaves its inputs unchanged, the same step has the same result.
// Cache only that exact fixed point; no velocity threshold or timer freezes a
// moving vehicle. Idle occupied hulls also qualify only with neutral inputs.
// Pair collisions, input/seating changes, impulses and flips wake it through
// the normal state checks. Cooldowns and idle return still run in game.c.
// A high-tag entry instead memoizes one exact Q8 world-slide query; this reuses
// the same storage while fractional Q12 motion continues normally.
typedef struct { s32 x,y,z; s16 yaw,pitch,roll; u16 status; } VehicleRest;
EWRAM_BSS static VehicleRest rest_pose[VEH_MAX];
EWRAM_BSS static u32 rest_mask;
EWRAM_BSS volatile u16 dbg_veh_sleep_off; // bit 0: all off; bit 1: legacy empty-only rest, no slide memo
EWRAM_BSS volatile u32 dbg_veh_sleep[2]; // full-step calls, reused fixed points
EWRAM_BSS volatile u32 dbg_veh_slide[2]; // world-slide calls, exact reused results
_Static_assert(VEH_MAX<=32,"rest mask capacity");
_Static_assert(sizeof(VehicleRest)==20 && VEH_TYPES<=8,"vehicle cache storage and status tag budget");

// A bit records only a completed, non-overlapping source-sphere pair test.
// Pose writers invalidate the affected row before it can be used again. Pair
// pushes do so immediately, including before later pairs in the same tick.
EWRAM_BSS u32 veh_pair_clear[VEH_PAIR_WORDS];
_Static_assert(VEH_MAX==32 && VEH_PAIR_WORDS==16,"debugger pair-cache invalidation ABI");
EWRAM_BSS volatile u32 dbg_veh_pairmemo[2]; // full narrow-phase queries, proven-negative reuses
static unsigned pair_bit(unsigned first,unsigned second) {
    return first*(2*VEH_MAX-1-first)/2+second-first-1;
}
void veh_pair_forget(int index) {
    for (int other=0;other<VEH_MAX;other++) if (other!=index) {
        unsigned first=index<other ? index : other, second=index<other ? other : index;
        unsigned bit=pair_bit(first,second);
        veh_pair_clear[bit>>5]&=~(1u<<(bit&31));
    }
}
int veh_pair_known_clear(int first,int second) {
    unsigned bit=pair_bit(first,second);
    return (veh_pair_clear[bit>>5]>>(bit&31))&1;
}
void veh_pair_remember_clear(int first,int second) {
    unsigned bit=pair_bit(first,second);
    veh_pair_clear[bit>>5]|=1u<<(bit&31);
}

static u16 rest_status(const Vehicle *v) {
    return (v->on_ground!=0)|((u16)v->ground_t<<1)|((u16)v->type<<9)|((v->seat[SEAT_DRIVER]>=0)<<12);
}
static void rest_store(VehicleRest *p,const Vehicle *v) {
    *p=(VehicleRest){v->x,v->y,v->z,(s16)v->yaw,v->pitch,v->roll,rest_status(v)};
}
static int rest_matches(const VehicleRest *p,const Vehicle *v) {
    return p->x==v->x && p->y==v->y && p->z==v->z && (u16)p->yaw==v->yaw &&
           p->pitch==v->pitch && p->roll==v->roll && p->status==rest_status(v);
}
static int rest_candidate(const Vehicle *v) {
    if ((dbg_veh_sleep_off&1) || !v->alive || v->vx || v->vy || v->vz || v->speed || v->turn || v->upend) return 0;
    if (dbg_veh_sleep_off&2) {
        for (int s=0;s<VEH_SEATS;s++) if (v->seat[s]>=0) return 0;
    } else if (v->seat[SEAT_DRIVER]>=0 && (v->in_fwd || v->in_str || v->in_yaw!=v->yaw || v->in_pitch)) return 0;
    return 1;
}

void veh_reset(Vehicle *v) {
    rest_mask &= ~(1u<<(v-veh));
    rest_pose[v-veh].status=0;
    veh_pair_forget(v-veh);
    const VehPlace *p = &places[v->place];
    v->x = p->x << 4; v->y = (p->y + 16) << 4; v->z = p->z << 4;
    v->vx = v->vy = v->vz = 0;
    v->yaw = p->yaw; v->pitch = v->roll = 0; v->turret = 0; v->speed = 0;
    v->alive = 1; v->on_ground = 0;
    v->idle = 0; v->cooldown = 0; v->cooldown2 = 0; v->loaded = 0;
    v->in_fwd = v->in_str = 0; v->in_yaw = p->yaw; v->in_pitch = 0; v->alt = 0;
    v->turn = 0; v->ground_t = 0; v->upend = v->upend_t = 0; v->spin = 0;
}

// Placement filter (Halo PC variant vehicle options): the placement's team
// (multiplayer_team_index) picks the red or blue set. DEFAULT: placements flagged
// "<game type> default"; a single type: that type's "<game type> allowed" ones;
// CUSTOM uses explicit collision-supported sandbox pads generated by the cooker,
// including types/maps with no scenario vehicle slot. Original defaults are kept
// separately; custom-only pads never leak into a normal game.
int veh_spawn_allowed(int map, int i, const VehSettings *s, int gt, u8 placed[2][VEH_TYPES]) {
    const VehPlace *p = &veh_places[map][i];
    int side = p->team == 1, set = s->vset[side];
    if (p->flags & VEH_PLACE_CUSTOM) {
        if (set != VSET_CUSTOM) return 0;
        int c = vclass(p->type), count = s->wraith[side];
        if (c != VT_WRAITH) {
            int k = 0;
            while (k < VCUSTOM_TYPES && vset_type[k] != c) k++;
            if (k == VCUSTOM_TYPES) return 0;
            count = s->vcount[side][k];
        }
        if (placed[side][c] >= count) return 0;
        placed[side][c]++;
        return 1;
    }
    if (set == VSET_CUSTOM) return 0;
    int def = 1, allow = 1;
    if (veh_flagged[map]) {
        if (gt > GT_ODDBALL) return 0;               // race: no spawn flag in CE (RESULT2 gaps)
        def = (p->flags >> gt) & 1; allow = (p->flags >> (8 + gt)) & 1;
    }
    if (set == VSET_DEFAULT) return def;
    if (set == VSET_NONE || !allow) return 0;
    return set < VSET_CUSTOM && vset_type[set - VSET_WARTHOGS] == vclass(p->type);
}

int veh_custom_capacity(int map, int side, int type) {
    int count = 0;
    for (int i = 0; i < veh_nplaces[map]; i++) {
        const VehPlace *p = &veh_places[map][i];
        if ((p->flags & VEH_PLACE_CUSTOM) && (p->team == 1) == side && vclass(p->type) == type) count++;
    }
    return count;
}

void veh_init(int map, s32 kill_y, const VehSettings *s, int gt) {
    for (int i=0;i<VEH_PAIR_WORDS;i++) veh_pair_clear[i]=0;
    places = veh_places[map];
    kill_y8 = kill_y;
    nveh = 0;
    if (!places) return;
    u8 placed[2][VEH_TYPES] = { { 0 } };
    for (int i = 0; i < veh_nplaces[map] && nveh < VEH_MAX; i++) {
        const VehPlace *p = &places[i];
        if (!veh_spawn_allowed(map, i, s, gt, placed)) continue;
        Vehicle *v = &veh[nveh++];
        v->place = i; v->type = p->type; veh_reset(v);
        for (int k = 0; k < VEH_SEATS; k++) v->seat[k] = -1;
    }
}

// Variant vehicle respawn ("Vehicles will respawn every N seconds if idle"): a
// vehicle that is empty and away from its placement for that long goes back.
// A vehicle that fell out of the map (alive 0) counts as idle and away.
int veh_idle_tick(Vehicle *v, int empty, s32 respawn_ticks) {
    if (respawn_ticks <= 0) return 0;
    const VehPlace *p = &places[v->place];
    s32 dx = (v->x >> 4) - p->x, dy = (v->y >> 4) - p->y, dz = (v->z >> 4) - p->z;
    int away = !v->alive || dx * dx + dy * dy + dz * dz > HOME_AWAY8 * HOME_AWAY8;
    if (!(empty && away)) { v->idle = 0; return 0; }
    if (++v->idle < respawn_ticks) return 0;
    veh_reset(v);
    return 1;
}

static s16 approach(s32 cur, s32 want, s32 step) {
    return (s16)(cur < want ? (cur + step < want ? cur + step : want) : (cur - step > want ? cur - step : want));
}

// col_slide reads only static world geometry, position, radius/height and its
// ceiling-mode input (always zero for vehicles). Its scratch nav_open writes
// carry no state between collision/path queries. Cache its exact output delta
// at an identical position/type, without changing motion or floor support.
static void cached_col_slide(Vehicle *v,V3 *p,const VehInfo *info) {
    VehicleRest *entry=&rest_pose[v-veh];
    s32 x=p->x,y=p->y,z=p->z;u16 tag=0x8000|v->type;
    if (!dbg_veh_sleep_off && entry->status==tag && entry->x==x && entry->y==y && entry->z==z) {
        p->x+=entry->yaw;p->y+=entry->pitch;p->z+=entry->roll;dbg_veh_slide[1]++;return;
    }
    int ground=0;col_slide(p,info->radius8,info->height8,&ground);dbg_veh_slide[0]++;
    if (!dbg_veh_sleep_off) {
        s32 dx=p->x-x,dy=p->y-y,dz=p->z-z;
        if (dx>=-32768 && dx<=32767 && dy>=-32768 && dy<=32767 && dz>=-32768 && dz<=32767)
            *entry=(VehicleRest){x,y,z,(s16)dx,(s16)dy,(s16)dz,tag};
        else entry->status=0;
    }
}

// Highest floor at or below y (Q8); none: far below.
static s32 floor8(s32 x, s32 y, s32 z) {
    s32 fy; s16 ny;
    return col_floor(x, y, z, &fy, &ny) ? fy : y - 4096;
}

// The rider rides on the seat marker (CE unit_enter_seat: object_attach_to_marker); the
// rider's origin (its feet here) goes there. The sitting animation's offset is not baked.
void veh_seat_pos(const Vehicle *v, int seat, s32 *x, s32 *y, s32 *z) {
    s32 wx, wy, wz;
    veh_local_pos(v, veh_info[v->type].seat8[seat], &wx, &wy, &wz);
    *x = (wx << 4) | (v->x & 15); *y = (wy << 4) | (v->y & 15); *z = (wz << 4) | (v->z & 15);
}

void veh_sphere_world(const Vehicle *v, int k, s32 *x, s32 *y, s32 *z) {
    const VehSphere *s = &veh_sph[v->type][k];
    s32 sn = fsin(v->yaw), cs = fcos(v->yaw);
    *x = (v->x >> 4) + ((s->x * cs + s->z * sn) >> 14);
    *z = (v->z >> 4) + ((s->z * cs - s->x * sn) >> 14);
    *y = (v->y >> 4) + s->y;
}

// Banshee: CE 'alien fighter' (OpenCE units/vehicles.c update_alien_fighter_physics_new,
// restated): the throttle speed ramps by the tag's acceleration / deceleration; the
// velocity goes toward nose * speed, limited by throttle * acceleration; the attitude
// turns toward the pilot's aim pitched by the fixed gun pitch, banked by the side
// speed over the maximum speed times the maximum turn; powered antigrav holds it up.
static void banshee_physics(Vehicle *v, const VehInfo *I, int driven) {
    s32 want = !driven ? 0 : v->in_fwd > 0 ? I->max_fwd : v->in_fwd < 0 ? -I->max_rev : 0;
    int up = (want > v->speed) == (v->speed >= 0) && want != v->speed && (want >= 0) == (v->speed >= 0);
    v->speed = approach(v->speed, want, up ? I->accel : I->decel);
    if (driven) {
        s32 sn = fsin(v->in_yaw), cs = fcos(v->in_yaw);
        s32 side = (v->vx * cs - v->vz * sn) >> 14;        // velocity to the right of the aim
        s32 bank = side * BANSHEE_BANK / I->max_fwd;
        bank = bank > BANSHEE_BANK ? BANSHEE_BANK : bank < -BANSHEE_BANK ? -BANSHEE_BANK : bank;
        s32 wp = v->in_pitch + BANSHEE_GUNPITCH;
        s16 dy = (s16)(v->in_yaw - v->yaw);
        v->yaw += (dy * BANSHEE_GAIN12) >> 12;
        v->pitch += ((wp - v->pitch) * BANSHEE_GAIN12) >> 12;
        v->roll += ((bank - v->roll) * BANSHEE_GAIN12) >> 12;
    } else {
        v->pitch -= (v->pitch * BANSHEE_GAIN12) >> 12;
        v->roll -= (v->roll * BANSHEE_GAIN12) >> 12;
    }
    s32 sn = fsin(v->yaw), cs = fcos(v->yaw), cp = fcos((u16)v->pitch), sp = fsin((u16)v->pitch);
    s32 hs = (v->speed * cp) >> 14;
    s32 dx = ((hs * sn) >> 14) - v->vx, dy = ((v->speed * sp) >> 14) - v->vy, dz = ((hs * cs) >> 14) - v->vz;
    s32 thr = v->speed >= 0 ? (v->speed << 12) / I->max_fwd : (-v->speed << 12) / I->max_rev;
    s32 lim = (thr * (up ? I->accel : I->decel)) >> 12;
    s32 l = (s32)isqrt((u32)(dx * dx + dy * dy + dz * dz));
    if (driven && l > 0) {
        if (l > lim) { dx = dx * lim / l; dy = dy * lim / l; dz = dz * lim / l; }
        v->vx += dx; v->vy += dy; v->vz += dz;
    }
    v->vx -= v->vx / 200; v->vy -= v->vy / 200; v->vz -= v->vz / 200;   // air friction 0.005
    if (!driven) v->vy -= VGRAVITY;                      // unpowered: no antigrav
}

// CE physics_variable_speed_update / _update_seek (physics/physics_variables.c, restated in Q12):
// one step of mag x the tag's acceleration, or of its deceleration while the speed is against the
// step (blended across zero), capped at mag x the maximum forward / reverse speed; the seek stops
// at the target.
static s32 spd_step(s32 s, int dir, int mag, const VehInfo *I) {
    s32 acc = mag * I->accel, dec = mag * I->decel;
    if (dir > 0) {
        if (s <= -dec) s += dec;
        else if (s >= 0) s += acc;
        else s = s * acc / dec + acc;                    // -dec < s < 0: dec > 0 here
        if (s > mag * I->max_fwd) s = mag * I->max_fwd;
    } else {
        if (s >= dec) s -= dec;
        else if (s <= 0) s -= acc;
        else s = s * acc / dec - acc;
        if (s < -mag * I->max_rev) s = -mag * I->max_rev;
    }
    return s;
}
static s32 spd_seek(s32 s, s32 target, int mag, const VehInfo *I) {
    if (s > target) { s = spd_step(s, -1, mag, I); if (s <= target) s = target; }
    else if (s < target) { s = spd_step(s, 1, mag, I); if (s >= target) s = target; }
    return s;
}

s32 veh_up_k(const Vehicle *v) { return (fcos((u16)v->pitch) * fcos((u16)v->roll)) >> 14; }

// Vehicle-local Q8 (x right, y up, z forward) to world Q8, with the hull's yaw, pitch and roll
// (the renderer's frame, render.arm.c render_mesh).
void veh_local_pos(const Vehicle *v, const s16 *l, s32 *x, s32 *y, s32 *z) {
    s32 sy = fsin(v->yaw), cy = fcos(v->yaw), sp = fsin((u16)v->pitch), cp = fcos((u16)v->pitch);
    s32 sr = fsin((u16)v->roll), cr = fcos((u16)v->roll);
    s32 Xr0 = (cy * cr) >> 14, Xr1 = -sr, Xr2 = (-sy * cr) >> 14;
    s32 Yr0 = (cy * sr) >> 14, Yr1 = cr, Yr2 = (-sy * sr) >> 14;
    s32 Zp0 = (sy * cp + Yr0 * sp) >> 14, Zp1 = (Yr1 * sp) >> 14, Zp2 = (cy * cp + Yr2 * sp) >> 14;
    s32 Yp0 = (Yr0 * cp - sy * sp) >> 14, Yp1 = (Yr1 * cp) >> 14, Yp2 = (Yr2 * cp - cy * sp) >> 14;
    *x = (v->x >> 4) + ((l[0] * Xr0 + l[1] * Yp0 + l[2] * Zp0) >> 14);
    *y = (v->y >> 4) + ((l[0] * Xr1 + l[1] * Yp1 + l[2] * Zp1) >> 14);
    *z = (v->z >> 4) + ((l[0] * Xr2 + l[1] * Yp2 + l[2] * Zp2) >> 14);
}

// CE player_handle_action 'flip vehicle' (OpenCE game/players.c, restated): a nose-up or
// nose-down hull (|forward.k| > 0.7071) pitches over (type 3 / 4), else it rolls (1 / 2) by
// the side of the hull the player stands at, dot(cross(up, vehicle - player), forward) in
// Halo's right-handed frame (Halo x, y, z = this engine's x, z, y).
void veh_flip_start(Vehicle *v, s32 px8, s32 pz8) {
    s32 sy = fsin(v->yaw), cy = fcos(v->yaw), sp = fsin((u16)v->pitch), cp = fcos((u16)v->pitch);
    s32 sr = fsin((u16)v->roll), cr = fcos((u16)v->roll);
    s32 Yr0 = (cy * sr) >> 14, Yr2 = (-sy * sr) >> 14;
    s32 fx = (sy * cp + Yr0 * sp) >> 14, fk = (cr * sp) >> 14, fy = (cy * cp + Yr2 * sp) >> 14;    // forward (Halo i, k, j)
    s32 ux = (Yr0 * cp - sy * sp) >> 14, uk = (cr * cp) >> 14, uy = (Yr2 * cp - cy * sp) >> 14;   // up
    int type;
    if (fk > 11585 || fk < -11585) type = 3 + (fk < 0);
    else {
        s32 dx = (v->x >> 4) - px8, dy = (v->z >> 4) - pz8;   // Halo i, j; k 0
        s32 c0 = -((uk * dy) >> 14), c1 = (uk * dx) >> 14, c2 = (ux * dy - uy * dx) >> 14;
        type = 1 + ((c0 * fx + c1 * fy + c2 * fk) > 0);
    }
    v->upend = type; v->upend_t = 0;
}

// CE vehicle_update upending (OpenCE units/vehicles.c, restated): for up to 30 ticks while
// up.k <= 0.9 the hull turns at 0.3 x PIN(-2 up.k, 'minimum / maximum flipping angular
// velocity' 0.2 / 0.75) rad per tick (every vehicle tag), types 2 and 4 positive; roll about
// the forward axis (1, 2) or pitch about cross(forward, up) (3, 4).
static int upend_tick(Vehicle *v) {
    if (!v->upend) return 0;
    s32 uk = veh_up_k(v);
    if (v->upend_t >= 30 || uk > 14746) { v->upend = 0; v->upend_t = 0; return 0; }   // 0.9
    s32 m = -2 * uk;                                     // Q14
    m = m < 3277 ? 3277 : m > 12288 ? 12288 : m;         // PIN(-2 up.k, 0.2, 0.75)
    s32 w = (3 * m * 10430) / (10 * 16384);              // 0.3 x m rad -> binary angle per tick
    if (v->upend == 1 || v->upend == 3) w = -w;
    if (v->upend <= 2) v->roll += w; else v->pitch += w;
    v->upend_t++;
    return 1;
}

void veh_physics(Vehicle *v) {
    if (!v->alive) return;
    const VehInfo *I = &veh_info[v->type];
    if (v->type == VT_TURRET) { v->vx = v->vz = 0; return; }
    int vi=v-veh, candidate=rest_candidate(v);
    VehicleRest collision_before={v->x>>4,v->y>>4,v->z>>4,(s16)v->yaw,v->pitch,v->roll,(u16)(v->type|(v->alive<<8))};
    u32 bit=1u<<vi;
    if (candidate && (rest_mask&bit) && rest_matches(&rest_pose[vi],v)) { dbg_veh_sleep[1]++; return; }
    rest_mask &= ~bit;
    VehicleRest before;
    if (candidate) rest_store(&before,v);
    dbg_veh_sleep[0]++;
    int driven = v->seat[SEAT_DRIVER] >= 0;
    s32 fwd = driven ? v->in_fwd : 0, str = driven ? v->in_str : 0;
    s32 sn = fsin(v->yaw), cs = fcos(v->yaw);
    s32 fs = (v->vx * sn + v->vz * cs) >> 14;            // forward speed, Q12 per tick
    s32 ls = (v->vx * cs - v->vz * sn) >> 14;            // to the right
    // CE steering angle: from the hull's nose to the driver's facing (none without a driver)
    s32 steer = driven ? (s16)(v->in_yaw - v->yaw) : 0;
    s32 x8 = v->x >> 4, y8 = v->y >> 4, z8 = v->z >> 4;
    int upending = upend_tick(v);

    if (v->type == VT_BANSHEE) banshee_physics(v, I, driven);
    else if (v->type == VT_GHOST || v->type == VT_WRAITH) {
        // CE update_alien_scout_physics (OpenCE units/vehicles.c, restated). The driver's seat
        // powers the antigrav (an empty Ghost sits down). While hovering: the local velocity
        // goes toward 'maximum forward speed' x the throttle (forward and strafe, |throttle|
        // <= 1), changing by at most the tag's acceleration per tick (less the longer the hull
        // has been on the ground while steering past 45 deg); the yaw rate goes toward
        // sqrt(|steering| x 0.0069813) (steering / 2 when small), by at most 0.0034907 rad
        // per tick. The tag's turn fields are not used.
        if (driven && v->on_ground) {
            s32 as = steer < 0 ? -steer : steer;
            s32 des = as < 291 ? as / 2 : (s32)isqrt((u32)(as * 7285)) / 10;   // binary angle per tick
            if (steer < 0) des = -des;
            s32 err = des - v->turn;
            v->turn += err > 36 ? 36 : err < -36 ? -36 : err;
            s32 m = I->max_fwd;
            if (fwd && str) m = (m * 11585) >> 14;           // throttle normalised to length 1
            s32 dfx = m * fwd - fs, dlx = m * str - ls, acc = I->accel;
            if (v->ground_t && as > 8192) { s32 r = v->ground_t * 205; acc -= (acc * (r > 4014 ? 4014 : r)) >> 12; }   // 0.05 per tick, max 0.98
            s32 l = (s32)isqrt((u32)(dfx * dfx + dlx * dlx));
            if (l > acc) { dfx = dfx * acc / l; dlx = dlx * acc / l; }
            fs += dfx; ls += dlx;
        }
        v->yaw += v->turn;
        if (v->type == VT_WRAITH) {       // source physics air friction 0.0075, Q12
            fs -= (fs * 31) >> 12; ls -= (ls * 31) >> 12;
        } else {                          // retain the established Ghost friction exactly
            fs -= fs / 400; ls -= ls / 400;
        }
        sn = fsin(v->yaw); cs = fcos(v->yaw);
        v->vx = (fs * sn + ls * cs) >> 14; v->vz = (fs * cs - ls * sn) >> 14;
    } else {
        // CE vehicle_update: 'speed' seeks the throttle (+-1, capped at the maximum speeds) with
        // the tag's acceleration / deceleration; 'control opposite speed sets brake' seeks 0.
        s32 thr = fwd * 4096;
        if (thr && v->speed && (thr > 0) != (v->speed > 0)) thr = 0;
        v->speed = spd_seek(v->speed, thr, 1, I);
        s32 w;                                           // hull yaw rate, binary angle per tick
        if (v->type == VT_SCORPION) {
            // Tank: 'turn' seeks PIN(steering x 2/pi, -1, 1) x maximum forward speed at twice the
            // rates, or 0 while the speed is 0; the treads run at speed -+ turn
            // (update_human_tank_physics). Yaw rate of treads without slip: 2 turn / track width.
            if (v->speed == 0) v->turn = spd_seek(v->turn, 0, 1, I);
            else {
                s32 t = steer * I->max_fwd / 16384;
                t = t > I->max_fwd ? I->max_fwd : t < -I->max_fwd ? -I->max_fwd : t;
                v->turn = spd_seek(v->turn, t, 2, I);
            }
            w = v->turn * 1304 / I->base8;
        } else {
            // Jeep: 'turn' (the wheel angle) seeks the steering angle (mirrored in reverse),
            // limited to the maximum turns, at 'turn rate'; the front tyres steer +turn and the
            // back ones -turn (update_human_jeep_physics). Yaw rate of tyres without slip:
            // 2 v tan(turn) / wheelbase.
            s32 want = v->speed < 0 ? -steer : steer;
            want = want > I->maxturn ? I->maxturn : want < -I->maxturn ? -I->maxturn : want;
            v->turn = approach(v->turn, want, I->turnrate);
            s32 tn = (fsin((u16)v->turn) << 14) / fcos((u16)v->turn);
            w = (((fs * tn) >> 7) * 10430) / (I->base8 * 1024);
        }
        if (v->on_ground) {
            // Ground friction of the powered points ('ground friction' per tick, scaled by
            // pin_fraction(normal k, 0.5, 0.7071)^2 of the floor): the forward velocity goes
            // toward 'speed', the sideways velocity toward 0.
            s32 uk = veh_up_k(v), f = uk <= 8192 ? 0 : uk >= 11585 ? 4096 : ((uk - 8192) << 12) / (11585 - 8192);
            s32 g = (I->grip12 * ((f * f) >> 12)) >> 12;
            v->yaw += w;
            fs += ((v->speed - fs) * g) >> 12;
            ls -= (ls * g) >> 12;
            fs -= (VGRAVITY * fsin((u16)v->pitch)) >> 14;   // gravity along the slope
            sn = fsin(v->yaw); cs = fcos(v->yaw);
            v->vx = (fs * sn + ls * cs) >> 14; v->vz = (fs * cs - ls * sn) >> 14;
        }
    }
    if (v->type != VT_BANSHEE) v->vy -= VGRAVITY;
    if (v->vy < -1200) v->vy = -1200;

    // Move; sweep fast moves against walls at mid-hull height.
    s32 ox = v->x, oz = v->z, oy = v->y;
    v->x += v->vx; v->y += v->vy; v->z += v->vz;
    {
        s32 hy = y8 + I->height8 / 2;
        s32 dx = (v->x - ox) >> 4, dz = (v->z - oz) >> 4;
        s32 l = (s32)isqrt((u32)(dx * dx + dz * dz));
        if (l > 0) {
            V3 a = { x8, hy, z8 }, b = { (v->x >> 4) + dx * I->radius8 / l, hy, (v->z >> 4) + dz * I->radius8 / l }, h, n;
            if (col_ray(&a, &b, &h, &n) && n.y < 2867 && n.y > -2867) {
                v->x = ((h.x << 4) - ((dx * I->radius8 / l) << 4)) + ((n.x * 8) >> 8);
                v->z = ((h.z << 4) - ((dz * I->radius8 / l) << 4)) + ((n.z * 8) >> 8);
                s32 vd = (v->vx * n.x + v->vz * n.z) >> 12;   // drop the speed into the wall (and scrub a little)
                if (vd < 0) { v->vx -= (vd * n.x) >> 12; v->vz -= (vd * n.z) >> 12; }
                v->vx -= v->vx / 4; v->vz -= v->vz / 4;
            }
        }
        if (v->type == VT_BANSHEE && v->vy > 0) {        // flight: ceilings
            V3 a = { v->x >> 4, (oy >> 4) + I->height8, v->z >> 4 }, b = { a.x, (v->y >> 4) + I->height8, a.z }, h, n;
            if (col_ray(&a, &b, &h, &n)) { v->y = (h.y - I->height8 - 4) << 4; v->vy = 0; }
        }
    }
    V3 p = { v->x >> 4, v->y >> 4, v->z >> 4 };
    cached_col_slide(v,&p,I);
    v->x = (p.x << 4) | (v->x & 15); v->z = (p.z << 4) | (v->z & 15);
    x8 = p.x; y8 = v->y >> 4; z8 = p.z;
    sn = fsin(v->yaw); cs = fcos(v->yaw);

    // Floors.
    if (v->type == VT_GHOST || v->type == VT_BANSHEE || v->type == VT_WRAITH) {
        s32 f = floor8(x8, y8 + 96, z8);
        if (v->type == VT_GHOST) {
            // Floor under the front and back antigrav mass points (physics: x +0.62 / -0.25).
            s32 ff = floor8(x8 + ((sn * 159) >> 14), y8 + 96, z8 + ((cs * 159) >> 14));
            s32 fb = floor8(x8 - ((sn * 64) >> 14), y8 + 96, z8 - ((cs * 64) >> 14));
            s32 hover = f + 72;                              // hover height: engine value (gap)
            int touch = 0;
            if (driven && y8 < hover + 64) {                 // the driver's seat powers the antigrav
                v->vy += (((hover - y8) << 4) - v->vy) / 4;
                v->on_ground = 1;
            } else v->on_ground = 0;
            if (y8 < f + 24) { v->y = (f + 24) << 4; if (v->vy < 0) v->vy = 0; touch = 1; }   // the hull rests on the floor
            v->ground_t = (driven && touch) ? (v->ground_t < 255 ? v->ground_t + 1 : 255) : 0;
            if (!upending) v->pitch = approach(v->pitch, (s16)fatan2((ff > fb - 512 ? ff : fb) - fb, 223), 300);
        } else {
            s32 rest = driven ? (v->type == VT_WRAITH ? 128 : BANSHEE_HOVER8) : 0; // Wraith powered mass points: 0.5 wu
            v->on_ground = 0;
            if (y8 < f + rest) { v->y = (f + rest) << 4; if (v->vy < 0) v->vy = 0; v->on_ground = 1; }
        }
    } else {
        // Four contact points; the hull rides their mean, pitch and roll follow
        // their differences (a stiff suspension: no bounce state to desync).
        // Probes: the tyre / tread contact points of the physics tag's mass points.
        s32 wx = I->wx8, wz = (I->wf8 - I->wb8) / 2, oz8 = (I->wf8 + I->wb8) / 2;
        // Probe from the contact's height on the tilted hull, not a common
        // horizontal ceiling. On an ordinary uphill slope the front wheel can
        // already be above y+0.5; missing it turned a supported wheel into the
        // "hanging" fallback and pulled the whole hull through the terrain.
        s32 contact_x = -fsin((u16)v->roll);
        s32 contact_z = (fcos((u16)v->roll) * fsin((u16)v->pitch)) >> 14;
        s32 h[4];
        for (int k = 0; k < 4; k++) {
            s32 lx = (k & 1) ? wx : -wx, lz = oz8 + ((k & 2) ? wz : -wz);
            s32 contact_y = y8 + ((lx * contact_x + lz * contact_z) >> 14);
            h[k] = floor8(x8 + ((lx * cs + lz * sn) >> 14), contact_y + 128, z8 + ((lz * cs - lx * sn) >> 14));
            if (h[k] < y8 - 256) h[k] = y8 - 256;             // off an edge: that wheel hangs
        }
        s32 hf = (h[2] + h[3]) >> 1, hb = (h[0] + h[1]) >> 1, hl = (h[0] + h[2]) >> 1, hr = (h[1] + h[3]) >> 1;
        s32 ground = (hf + hb) >> 1;
        // A crest can support the hull between its four contacts. col_slide
        // handles walls, deliberately skipping walkable faces, so wheel-only
        // averaging otherwise lets the underbody intersect those faces. Query
        // the actual local collision floor; no artificial world-height plane.
        // Include the start of this movement and the provisional suspension
        // pose in the search ceiling: gravity must not lower the query below
        // a face crossed this tick, nor may a wheel lift expose an unchecked
        // underbody contact at the new pose.
        s32 support_y = y8 > (oy >> 4) ? y8 : (oy >> 4);
        if (support_y < ground) support_y = ground;
        s32 hull_floor = floor8(x8, support_y + 128, z8);
        if (ground < hull_floor) ground = hull_floor;
        int was = v->on_ground;
        v->on_ground = 0;
        if (v->vy <= 0 && (y8 <= ground + 4 || (was && y8 - ground < 40))) {
            v->y = ground << 4; v->vy = 0; v->on_ground = 1;
            if (!upending) {
                v->pitch = approach(v->pitch, (s16)fatan2(hf - hb, wz * 2), 500);
                v->roll = approach(v->roll, (s16)fatan2(hl - hr, wx * 2), 500);
            }
        } else if (!upending) { v->pitch = approach(v->pitch, 0, 60); v->roll = approach(v->roll, 0, 60); }
    }
    if ((v->y >> 4) < kill_y8) v->alive = 0;             // fell out of the map: gone (back by the idle return, if any)
    // Pair collision spheres use Q8 origins and the yaw lookup index only.
    // Suspension pitch/roll and yaw's low six bits cannot change any sphere
    // center, so they must not discard an otherwise exact negative result.
    if (collision_before.x!=(v->x>>4) || collision_before.y!=(v->y>>4) || collision_before.z!=(v->z>>4) ||
        ((u16)collision_before.yaw>>6)!=(v->yaw>>6) ||
        collision_before.status!=(u16)(v->type|(v->alive<<8))) veh_pair_forget(vi);
    if (candidate && rest_candidate(v) && rest_matches(&before,v)) {
        rest_pose[vi]=before;rest_mask|=bit;
    }
}

EWRAM_BSS u16 dbg_veh_cull[2];
EWRAM_BSS u32 dbg_veh_drawn;                   // render-only: vehicles drawn, summed over frames (harness)
EWRAM_BSS static VisCache veh_vis[VEH_MAX];          // render-only
EWRAM_BSS static u8 veh_far[VEH_MAX];
void veh_draw(int map,int preferred_vehicle,const Camera *view) {
    u16 culled = 0, drawn = 0;
    u32 order[VEH_MAX];int norder=0;
    for (int i=0;i<nveh;i++) if (veh[i].alive) {
        u32 key=(u32)i;
        if (profile.vehicle_detail==4) {
            const Vehicle *v=&veh[i];
            int priority=i==preferred_vehicle ? 0 : 2;
            if (priority) for (int s=0;s<VEH_SEATS;s++) if (v->seat[s]>=0) {priority=1;break;}
            s32 dx=(v->x>>4)-view->x,dy=(v->y>>4)-view->y,dz=(v->z>>4)-view->z;
            u32 distance=(dx<0?-dx:dx)+(dy<0?-dy:dy)+(dz<0?-dz:dz);
            if (distance>0x3FFFF) distance=0x3FFFF;
            // Source world coordinates are signed Q8: three axis deltas fit
            // below2^18. Lower five bits preserve the original index at ties.
            key=(((u32)priority<<18)+distance)*32+(u32)i;
        }
        int at=norder++;
        while (at && order[at-1]>key) {order[at]=order[at-1];at--;}
        order[at]=key;
    }
    for (int item = 0; item < norder; item++) {
        int i=order[item]&31;
        const Vehicle *v = &veh[i];
        if (!render_visible8(v->x >> 4, (v->y >> 4) + 64, v->z >> 4, &veh_vis[i])) { culled++; continue; }
        drawn++;
        MeshInst m = { &veh_mesh[v->type], &veh_mesh_far[v->type], veh_atlas[map][v->type], v->x >> 4, v->y >> 4, v->z >> 4, v->yaw, v->pitch, v->roll, v->turret };
        if (profile.vehicle_detail == 1) {
            m.mesh = &veh_mesh_high[v->type]; m.far = &veh_mesh_high_far[v->type]; m.tex = veh_atlas_high[map][v->type];
        } else if (profile.vehicle_detail >= 2) {
            m.mesh = &veh_mesh_medium[v->type]; m.far = &veh_mesh_medium_far[v->type]; m.tex = veh_atlas_medium[map][v->type];
        }
        if (profile.vehicle_detail && veh_tier_actual[profile.vehicle_detail == 1 ? 0 : 1][v->type] == 0) m.far = &veh_mesh_far[v->type];
        if (!render_vehicle_sprite(&m, v->type, map, profile.vehicle_detail, &veh_far[i])) render_mesh(&m);
    }
    dbg_veh_cull[0] = culled; dbg_veh_cull[1] = drawn;
    dbg_veh_drawn += drawn;
}

u32 veh_hash(u32 h) {
#define MIX(x) h = (h ^ (u32)(x)) * 16777619u
    MIX(nveh);
    for (int i = 0; i < nveh; i++) {
        const Vehicle *v = &veh[i];
        MIX(v->x); MIX(v->y); MIX(v->z); MIX(v->yaw | ((u32)(u16)v->turret << 16));
        MIX(v->idle | (v->alive << 16) | (v->place << 17));
        MIX((u8)v->seat[0] | ((u8)v->seat[1] << 8) | ((u8)v->seat[2] << 16) | ((u32)(u8)v->seat[3] << 24));
        MIX((u8)v->seat[4] | ((u32)v->upend << 8) | ((u32)v->upend_t << 16) | ((u32)v->ground_t << 24));
        MIX((u16)v->turn | ((u32)(u16)v->speed << 16));
        MIX((u16)v->pitch | ((u32)(u16)v->roll << 16));
        MIX(v->vx); MIX(v->vy); MIX(v->vz);
        MIX((u16)v->cooldown | ((u32)(u16)v->cooldown2 << 16));
        MIX(v->loaded | ((u32)v->spin << 8) | ((u32)v->alt << 16));
    }
#undef MIX
    return h;
}
