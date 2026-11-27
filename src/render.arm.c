// World renderer: 120x80 logical view, one doubled byte per 16-bit write.
// Painter-ordered textured triangles in depth buckets, plus billboards.
// Hot paths are ARM code in IWRAM (this file is compiled with -marm).
#include "engine.h"
#include "map.h"
#include "vehicle.h"
#include "ground.h"
#include "art_data.h"

#ifndef SPR_PLAYER_ROW_REF_BYTES
#define SPR_PLAYER_ROW_REF_BYTES 4
#endif
_Static_assert(SPR_PLAYER_ROW_REF_BYTES==3 || SPR_PLAYER_ROW_REF_BYTES==4, "Unsupported player row reference width");

int render_width=VIEW_MAX_W, render_height=VIEW_MAX_H;
EWRAM_BSS volatile u16 dbg_view_guard; // harness: poison unused framebuffer space using real halfword stores
void render_resize(int mode) {
    static const u8 widths[3]={120,108,96}, heights[3]={80,72,64};
    if ((unsigned)mode>2) mode=1;
    render_width=widths[mode];render_height=heights[mode];
}

static void paint_view_guards(void) {
    static u16 *const buffers[3]={(u16*)0x06000000,(u16*)0x0600A000,(u16*)0x06004B00};
    for (int b=0;b<3;b++) for (int y=0;y<VIEW_MAX_H;y++) {
        int first=y>=render_height ? 0 : render_width;
        for (int x=first;x<FB_STRIDE;x++) buffers[b][y*FB_STRIDE+x]=0xEEEE;
    }
    dbg_view_guard=0;
}
#undef VIEW_W
#undef VIEW_H
#define VIEW_W render_width
#define VIEW_H render_height
#define CENTER_X16 (VIEW_W * 8)
#define CENTER_Y16 (VIEW_H * 8)

// Hot per-map tables: IWRAM copies of map_cur's pointers (render_map_load).
static const s16 *r_verts, *r_tris;
static const MapPlane *r_planes;
static const int *r_spheres;
#undef world_verts
#define world_verts r_verts
#undef world_tris
#define world_tris r_tris

#define NEAR      24                 // Q8, ~0.09 units
#define FAR       (56 * 256)
#define NBUCKETS  512
#define MAXITEMS  3000
#define MAXBB     64                 // actors, pickups, projectiles, effects, foliage impostors
#define FOCAL     86                 // default: pixels for a 70 degree horizontal FOV at 120 px
#define GX        240                // guard band half extents (px): only tris crossing these
#define GY        160                // or the near plane are clipped; the raster clamps the rest

// Camera-space Q8 fits 16 bits (the map spans < 128 units); 14 bytes per vertex.
typedef struct { s16 cx, cy, cz; s16 sx, sy; u16 stamp; u16 code; } TVert;
typedef struct { s32 x, y, u, v; } SV;          // x,y Q4 pixels; u,v Q4 texels
typedef struct { s32 cx, cy, cz, u, v; } CV;     // camera-space vertex for clipping

enum { C_NEAR = 1, C_GL = 2, C_GR = 4, C_GT = 8, C_GB = 16,
       C_SL = 32, C_SR = 64, C_ST = 128, C_SB = 256 };
#define C_GUARD (C_NEAR | C_GL | C_GR | C_GT | C_GB)

typedef struct { const u8 *tex; u8 mode, flat, full, pad; } Mat;
enum { M_TEX, M_ALPHA, M_FLAT, M_WATER, M_GLOW };

EWRAM_BSS static TVert tv[MAP_MAX_VERTS];
EWRAM_BSS static Mat mats[MAP_MAX_MATERIALS];
EWRAM_BSS static u8 tex64[MAP_MAX_TEX_EWRAM][64 * 64] ALIGN4;   // EWRAM reads beat ROM; scenery textures stay in ROM
const u32 recip_tab[4096] = {                   // 2^24 / n (ROM: a 32-bit ROM read costs what an EWRAM one does)
#include "recip_lut.inc"
};
EWRAM_BSS static s16 bucket_head[NBUCKETS];
EWRAM_BSS static u16 item_next[MAXITEMS];
EWRAM_BSS static u16 item_ref[MAXITEMS];
IWRAM_DATA static u16 cmap[WORLD_LIGHT_LEVELS * 256];
// World sprites are cooked in map 0's palette; spr_remap sends their indices to
// the current map's (identity on map 0). Impostor sheets are cooked per map.
EWRAM_BSS static u8 spr_remap[256], imp_remap[256];
EWRAM_BSS static Billboard bbs[MAXBB];       // EWRAM: IWRAM is full
EWRAM_BSS static s32 bb_cz[MAXBB];
// Tiny direct-mapped frame cache: pure decal/camera setup can be reused across
// supporting world triangles. Collisions only recompute, never change pixels.
typedef struct {
    s32 px,py,pz,ncx,ncy,ncz,distance;
    s32 ucx,uy,ucz,vcx,vy,vcz,x0,x1,y0,y1;
} DecalFrame;
EWRAM_BSS static DecalFrame decal_frames[4];
EWRAM_BSS static u8 decal_frame_key[4],decal_frame_ready,decal_frame_valid;
EWRAM_BSS volatile u16 dbg_decal_cache_off;
EWRAM_BSS volatile u32 dbg_decal_cache[2]; // computations, exact cache hits
// Only touched when emitted light overlaps mutable profile armour colours.
// The map change invalidates the cached native colour words.
EWRAM_BSS static u16 mortar_armor_rgb[16];
EWRAM_BSS static u8 mortar_armor_alias[16];
extern const unsigned char spr_vehicle_fx[8192], mortar_glow_frames[1024];
static int nbb, nitems;
// [submitted, forced near, rotated96, extreme-pitch24, capacity drop, culled].
// Render-only counters: they never enter simulation or lockstep state.
EWRAM_BSS u16 dbg_veh_sprite[6];
EWRAM_BSS static const u8 *packed_decode_source;
EWRAM_BSS u16 dbg_veh_decode[3]; // decoded cells, malformed cells, maximum raw bytes
typedef struct { s32 x0,x1,y0,y1,du,dv; } PackedProjection;
// Bounded exact cache: collisions only recompute, never select another pose.
//16entries also fit the larger fresh-installer navigation graph RAM budget.
EWRAM_BSS static PackedProjection packed_projection[16];
EWRAM_BSS static u8 packed_projection_tag[16];
// Surface marks reuse billboard storage but are composited only over the exact
// visible runs of their supporting world faces. No separate depth approximation.
static u16 decal_run_y, decal_run_n;
static u8 decal_first, decal_end;
static u16 stamp;
static Camera cam;
static s32 cs, sn, pitch_q4;
static s32 focal, cull_kx;                     // focal px; side cull plane norm
// Look pitch is a y-shear: the horizon sits pitch_px rows below the view
// centre. The screen's top and bottom edges are 40 + pitch and 40 - pitch px
// from the camera axis (in projected yf/cz terms), the guard band GY + pitch
// and GY - pitch, and the top/bottom cluster planes tilt to match.
static s32 cam_pitch, sc_t, sc_b, gy_t, gy_b, cull_kt, cull_kb;
static u16 *fb;
static u32 n_tris, n_pixels;          // published to prof when the frame is done
Profile prof, prof_acc;

// Oriented streaks (see engine.h): each is split into up to SPLIT_MAX pieces
// along its depth so a long one (a sniper trail) still sorts with the world;
// the pieces go into the depth buckets like billboards (item_ref | 0x4000).
#define MAXSTREAK 24
#define MAXSPIECE 64
#define SNEAR     96                  // streaks clip at 0.375 units: nearer, one smears across the view
#define SMAXW     4                   // widest streak, px
#define SPLIT_MAX 8
typedef struct { const u8 *sty; u16 wh, wt, fs, fk; u8 alpha, fixc; } SStyle;   // widths Q8 world; fade start Q12, fade slope
typedef struct { s32 ax, ay, az, bx, by, bz; u16 ta, tb; u8 st; } SPiece; // camera space; ta/tb: Q12 along the streak (0 = head)
EWRAM_BSS static SStyle sst[MAXSTREAK];
EWRAM_BSS static SPiece spc[MAXSPIECE];
EWRAM_BSS static int nst, nsp;
_Static_assert(MAP_MAX_TRIS < 0x4000, "item_ref: 0x8000 billboard, 0x4000 streak piece, else a world tri");
// Textured water (cooked water block, see cook_battle_creek.py): frame cycling
// or, with one frame, a UV scroll. Texels below WORLD_WATER_SOLID cover 3 of 4
// pixels over the creek bed; the brighter crest texels draw solid.
EWRAM_BSS static s32 water_su, water_sv;          // UV scroll, Q16 texels
// Vehicle meshes (render_mesh): vertices transformed per instance into dtv,
// visible triangles listed in dtri and binned with the world (item_ref 0xC000).
#define MAXDV  1000                 // transformed vehicle vertices per frame (the near meshes keep the source shape: round 3)
#define MAXDT  860                  // visible vehicle triangles per frame
#define MAXDI  VEH_MAX              // vehicle instances per frame
#define MAXDM  (VEH_TYPES * VEH_MAX_PAGES)   // their texture pages: one material per (atlas, page), shared by instances
// A visible vehicle triangle: mi = the instance, ti = the mesh triangle (its corners are
// dvb[mi] + VehTri.a/b/c in dtv; its page (material dmb[mi] + page), light and UVs come from
// the mesh in ROM). Halfword fields only: dtv and dtri sit in the VRAM that no match frame
// uses (page 1 rows 80-159, after the three 120x80 buffers; see sys.c buf_page/buf_row),
// where byte stores are not allowed.
typedef struct { u16 mi, ti; s16 bk; } DTri;
// Exact opaque packed-row masks dynamically bump-allocated in the unused VRAM gap
// after submitted dtv[0..ndv-1] (and before dtri when ndt>0, else up to runs).
// Stores only visible rows [y0, y1) per billboard (16 B/row): zero slot collisions
// and active even on frames with near 3D vehicle meshes.
#define PACKED_MASK_BASE 0x0600EB00u
EWRAM_BSS static u16 pmask_off[MAXBB] ALIGN4;
EWRAM_BSS static u8 pmask_y0[MAXBB], pmask_y1[MAXBB];
static u32 pmask_cur, pmask_lim;

#define dtv  ((TVert *)0x0600EB00)                   // MAXDV * 14 B = 14000
#define dtri ((DTri *)0x060121B0)                    // MAXDT * 6 B = 5160, ends 0x060135D8 (runs: 0x06013600)
_Static_assert(sizeof(TVert) == 14 && sizeof(DTri) == 6 && 0x0600EB00 + MAXDV * 14 <= 0x060121B0 && 0x060121B0 + MAXDT * 6 <= 0x06013600, "vehicle mesh buffers in the free VRAM");
EWRAM_BSS static Mat dmat[MAXDM];
EWRAM_BSS static const VehTri *dtris[MAXDI];        // per instance: its mesh triangles,
EWRAM_BSS static u16 dvb[MAXDI];                    // its first vertex in dtv
EWRAM_BSS static u8 dmb[MAXDI];                     // and its first material (pages follow)
EWRAM_BSS static int ndi;
EWRAM_BSS static int ndv, ndt, ndm;
EWRAM_BSS u32 dbg_veh_cyc[3];     // harness: mesh transform+bin cycles, mesh raster cycles, frames with meshes (summed)
// A large world face can sort before a nearer part of a vehicle. Restrict
// that face row by row where submitted vehicle geometry is actually nearer.
// The bitset names existing triangles; it is not a screen depth buffer.
typedef struct { s32 x,y,z; long long d; } MeshPlane;
EWRAM_BSS static u32 mesh_row_candidates[(MAXDT+31)/32];
EWRAM_BSS static u32 mesh_row_front[(MAXDT+31)/32];
EWRAM_BSS static MeshPlane mesh_row_plane;
EWRAM_BSS static u16 mesh_binned,mesh_row_lo,mesh_row_hi;
EWRAM_BSS static u8 mesh_rows_active;
EWRAM_BSS static u32 mesh_packed_binned[2],mesh_packed_candidates[2];
EWRAM_BSS static s16 mesh_frame_rect[4]; // conservative actual submitted screen footprint
EWRAM_BSS static s16 mesh_frame_bucket;
EWRAM_BSS static s32 mesh_frame_min_cz;
typedef struct { s16 x0, x1, y0, y1, bk; u16 bb; } PackedBox;
#define MAX_PBOX 24
EWRAM_BSS static PackedBox mesh_pbox[MAX_PBOX];
static int mesh_npbox;
static s32 max_tri_zspan;
static s32 uncov_y0, uncov_y1, uncov_x0, uncov_x1;
static u16 band_cnt[6];
typedef struct { s32 x, y, z, cs, sn, focal, pitch, vw, vh; u32 stamp; const s16 *verts; } CamFast;
IWRAM_DATA static CamFast cf;
// A conservative union of each contiguous submitted instance's triangle bounds.
// Ambiguous near/guard triangles contribute the whole viewport, just as before.
typedef struct { s16 x0,x1,y0,y1;u16 end; } MeshInstanceBounds;
_Static_assert(sizeof(MeshInstanceBounds)==10,"instance broadphase storage");
EWRAM_BSS static MeshInstanceBounds mesh_instance_bounds[MAXDI];
IWRAM_CODE static int rect_covered(s32 x0,s32 x1,s32 y0,s32 y1);

u32 timer_cycles(void) {
    u32 hi = REG_TM2CNT_L, lo = REG_TM1CNT_L;
    if (REG_TM2CNT_L != hi) { hi = REG_TM2CNT_L; lo = REG_TM1CNT_L; }
    return (hi << 16) | lo;
}

void render_init(void) {
    for (int i = 0; i < 256; i++) imp_remap[i] = i;
    // Cycle counter: TM1 at 1 cycle, TM2 cascades (TM0 audio, TM3 link).
    REG_TM1CNT_H = 0; REG_TM2CNT_H = 0;
    REG_TM1CNT_L = 0; REG_TM2CNT_L = 0;
    REG_TM2CNT_H = 0x0084; REG_TM1CNT_H = 0x0080;
    dma3_fill32((void *)0x06009B00, 0, VIEW_MAX_H * 4);   // camo refract bits (see refr)
}

__attribute__((target("thumb"), noinline)) u16 *render_menu_buffer(void) {
#if MAP_MAX_TEX_EWRAM * 4096 >= 240 * 160
    // No world frame is rendered while menus borrow this memory. map_select
    // unconditionally rebuilds the texture cache before the next match.
    return (u16 *)tex64;
#else
    return 0;                       // small developer ROM: foreground decode
#endif
}

// Per-map caches, rebuilt when a match starts on another map (map_select).
// Triangle planes and cluster spheres are cooked into ROM (tools/pack_maps.py).
void render_map_load(void) {
    for (int i=0;i<16;i++) mortar_armor_rgb[i]=0xFFFF;
    for (int i = 0; i < WORLD_LIGHT_LEVELS * 256; i++) cmap[i] = world_colormap[i];
    for (int i = 0; i < 256; i++) spr_remap[i] = map_cur.spr_remap[i];
    r_verts = map_cur.verts; r_tris = map_cur.tris; r_planes = map_cur.planes; r_spheres = map_cur.spheres;
    for (int i = 0; i < MAP_MAX_VERTS; i++) tv[i].stamp = 0;
    stamp = 0;
    // Textures tiled out to 64x64 so the span loops use constant masks.
    for (int t = 0; t < WORLD_TEX_EWRAM; t++) {
        const u16 *ti = &world_tex_info[t * 4];
        u32 ws = ti[1], wm = (1u << ti[1]) - 1, hm = (1u << ti[2]) - 1;
        for (int y = 0; y < 64; y++)
            for (int x = 0; x < 64; x++) tex64[t][y * 64 + x] = world_texels[ti[0] + ((y & hm) << ws) + (x & wm)];
    }
    for (int i = 0; i < WORLD_MATERIALS; i++) {
        const u8 *m = &world_materials[i * 4];
        Mat *o = &mats[i];
        o->full = (m[1] & 2) != 0; o->flat = m[2];
        o->pad = ground_maps[map_id].bindings[i];
        if (m[1] & 8) {                                         // water: cooked texture, else the flat tint
            o->mode = M_WATER;
            o->tex = m[0] == 255 ? 0 : m[0] < WORLD_TEX_EWRAM ? tex64[m[0]] : &world_tex_rom[(m[0] - WORLD_TEX_EWRAM) * 4096];
        }
        else if (m[0] == 255) { o->mode = M_FLAT; o->tex = 0; }
        else {
            o->mode = (m[1] & 4) ? M_ALPHA : M_TEX;
            o->tex = m[0] < WORLD_TEX_EWRAM ? tex64[m[0]] : &world_tex_rom[(m[0] - WORLD_TEX_EWRAM) * 4096];
        }
    }
}

static inline __attribute__((always_inline)) u32 recip(s32 z) {
    return z < 4096 ? recip_tab[z < 1 ? 1 : z] : (z < 65536 ? recip_tab[z >> 4] >> 4 : 1u);
}

void render_begin(const Camera *c, u16 *target) {
    if (dbg_view_guard) paint_view_guards();
    cam = *c;
    cam.pitch_px = c->pitch_px * VIEW_W / VIEW_MAX_W;
    cam.focal = (c->focal ? c->focal : FOCAL) * VIEW_W / VIEW_MAX_W;
    cs = fcos(cam.yaw); sn = fsin(cam.yaw);
    pitch_q4 = cam.pitch_px * 16;
    focal = cam.focal;
    // Side planes x*f = +-60 z have norm sqrt(f^2 + 60^2); zoom narrows them.
    cull_kx = (s32)isqrt((u32)(focal * focal + VIEW_W * VIEW_W / 4)) + 1;
    cam_pitch = cam.pitch_px;
    sc_t = VIEW_H / 2 + cam.pitch_px; sc_b = VIEW_H / 2 - cam.pitch_px;
    gy_t = GY + cam.pitch_px; gy_b = GY - cam.pitch_px;
    cull_kt = (s32)isqrt((u32)(focal * focal + sc_t * sc_t)) + 1;
    cull_kb = (s32)isqrt((u32)(focal * focal + sc_b * sc_b)) + 1;
    fb = target;
    mesh_row_lo=0;mesh_row_hi=VIEW_H;mesh_rows_active=0;
    nbb = 0; nitems = 0; nst = nsp = 0; ndv = ndt = ndm = ndi = 0;
    for (int i=0;i<6;i++) dbg_veh_sprite[i]=0;
    packed_decode_source=0;
    for(int i=0;i<3;i++)dbg_veh_decode[i]=0;
    for (int i=0;i<16;i++) packed_projection_tag[i]=0;
    decal_first = MAXBB; decal_end = 0;
    decal_frame_ready=decal_frame_valid=0;
    if (WORLD_WATER_FRAMES > 1) {   // render-side clock (VBlanks): never read by the sim
        u32 f = (vblank_count * WORLD_WATER_RATE / 60) % WORLD_WATER_FRAMES;
        mats[WORLD_WATER_MAT].tex = &world_water_frames[f * 4096];
        water_su = water_sv = 0;
    } else {
        // Calm creek flow: gentle downstream drift only (no sideways wave sweeping).
        water_su = 0; water_sv = (s32)(vblank_count * 650);
    }
    if (++stamp == 0) { for (int i = 0; i < WORLD_VERTS; i++) tv[i].stamp = 0; stamp = 1; }
    cf = (CamFast){ cam.x, cam.y, cam.z, cs, sn, focal, cam_pitch, VIEW_W, VIEW_H, stamp, r_verts };
}

int render_bb_room(void) { return MAXBB - nbb - WORLD_IMPOSTORS; }

void render_billboard(const Billboard *b) {
    if (nbb >= MAXBB) return;
    s32 rx = b->x - cam.x, rz = b->z - cam.z;
    s32 cz = (rx * sn + rz * cs) >> 14;
    if (b->bright & 16) {
        if (cz + b->w < NEAR || cz - b->w > FAR) return;
        if (decal_first > nbb) decal_first = nbb;
        decal_end = nbb + 1;
    } else {
        if (cz < NEAR * 4 || cz > FAR) return;
        s32 cx = (rx * cs - rz * sn) >> 14;
        s32 hw = (b->bright & 4) ? (b->w > b->h ? b->w : b->h) : b->w;
        s32 lim = (VIEW_W / 2 + 4) * cz + hw * focal;
        s32 xf = cx * focal;
        if (xf > lim || xf < -lim) return;
    }
    bbs[nbb] = *b; bb_cz[nbb] = cz; nbb++;
}

// ---------------------------------------------------------------- transform
IWRAM_CODE static void xform(TVert *t, int i) {
    const CamFast *C = &cf;
    t->stamp = (u16)C->stamp;
    const s16 *v = &C->verts[i * 3];
    s32 rx = v[0] - C->x, ry = v[1] - C->y, rz = v[2] - C->z;
    s32 c = C->cs, s = C->sn, f = C->focal;
    s32 cx = (rx * c - rz * s) >> 14;
    s32 cz = (rx * s + rz * c) >> 14;
    t->cx = (s16)cx; t->cy = (s16)ry; t->cz = (s16)cz;
    u32 code = 0;
    s32 xf = cx * f;
    s32 yf = ry * f - C->pitch * cz;
    s32 vw = C->vw, vh = C->vh;
    if (cz < NEAR) {
        code = C_NEAR;
        s32 hwx = (vw >> 1) * cz, hwy = (vh >> 1) * cz;
        if (xf < -hwx) code |= C_SL;
        if (xf > hwx) code |= C_SR;
        if (yf > hwy) code |= C_ST;
        if (yf < -hwy) code |= C_SB;
    } else {
        s32 gxz = GX * cz, gyz = GY * cz;
        if (xf < -gxz) code |= C_GL;
        if (xf > gxz) code |= C_GR;
        if (yf > gyz) code |= C_GT;
        if (yf < -gyz) code |= C_GB;
        if (!code) {
            s32 r = (s32)recip(cz);
            s32 sx = (vw << 3) + (s32)(((long long)xf * r) >> 20);
            s32 sy = (vh << 3) - (s32)(((long long)yf * r) >> 20);
            t->sx = (s16)sx; t->sy = (s16)sy;
            if (sx < 0) code |= C_SL;
            if (sx > (vw << 4)) code |= C_SR;
            if (sy < 0) code |= C_ST;
            if (sy > (vh << 4)) code |= C_SB;
        } else {
            if (code & C_GL) code |= C_SL; else if (code & C_GR) code |= C_SR;
            if (code & C_GT) code |= C_ST; else if (code & C_GB) code |= C_SB;
        }
    }
    t->code = (u16)code;
}

// ---------------------------------------------------------------- raster
// Triangles are walked into a span list first, then the spans are filled by a
// loop specialised per material mode, so neither loop spills registers.
// Textures are 64x64 copies in EWRAM (smaller ones tiled), so the texel
// address is two constant masks and no per-texture shift.
// Spans are walked first (edges only); triangles that cover no pixel centre
// return before any texture setup, and tiny ones (most distant tris at this
// resolution) are filled with one texel's colour instead of gradients.
#define TINY_PX 8
// Items are drawn front to back; cov holds one bit per pixel already owned by
// a nearer surface, so each pixel is textured at most once (interiors had 2x
// overdraw under the painter's order) and hidden triangles skip their setup.
// Both scratch buffers sit in unused VRAM between the Mode 4 pages (2-cycle
// 32-bit access, against 6 for EWRAM; IWRAM has no room): cov at 0x9600
// (1280 bytes), the run list at 0x13600 (2560 bytes, below the OBJ tiles).
#define cov  ((u32 (*)[4])0x06009600)
// Pixels an active-camo sprite owns: left unclaimed while drawing (the scene
// behind still has to be drawn there), then replaced at the end of the frame
// by the pixel 2 to the right. Second half of the same VRAM gap.
#define refr ((u32 (*)[4])0x06009B00)
static s32 refr_y0 = VIEW_MAX_H, refr_y1;   // rows holding refract bits this frame
#define runs ((u32 *)0x06013600)
#define MAXRUNS (2560 / 4)
#define RUN_X(r)  ((r) & 0xFF)
#define RUN_N(r)  (((r) >> 8) & 0xFF)
#define RUN_RI(r) ((r) >> 16)

static inline __attribute__((always_inline)) void cov_claim(s32 y, s32 x, s32 n) {
    u32 *cw = cov[y];
    for (s32 e = x + n; x < e; x++) cw[x >> 5] |= 1u << (x & 31);
}

// Textured water (ROM: few pixels, and IWRAM is short): bank texels (0) are
// holes; body texels cover 3 pixels in 4 (staggered) so the bed shows
// through, crests (>= WORLD_WATER_SOLID) draw solid. Only drawn pixels are claimed.
// g: u, v at pixel (0, ystart), du/dx, dv/dx, du/dy, dv/dy (Q16 texels).
static void glow_fill(const u32 *sp, const u32 *se, s32 ystart, const s32 *g);
__attribute__((noinline)) static void water_flat_fill(const u32 *sp, const u32 *se, s32 ystart, u16 *row0, u16 col) {
    for (const u32 *p = sp; p < se; p++) {
        u32 r = *p, y = ystart + RUN_RI(r);
        s32 x = RUN_X(r), e = x + RUN_N(r);
        u32 *cw = cov[y];
        u16 *d = row0 + RUN_RI(r) * FB_STRIDE;
        for (x += (x ^ y) & 1; x < e; x += 2) { d[x] = col; cw[x >> 5] |= 1u << (x & 31); }
    }
}
__attribute__((noinline)) static void alpha_fill(const u32 *sp, const u32 *se, s32 ystart, u16 *row0, const s32 *g, const u8 *tex, const u16 *cm) {
    for (const u32 *p = sp; p < se; p++) {
        u32 r = *p, ri = RUN_RI(r);
        s32 x = RUN_X(r), e = x + RUN_N(r);
        u16 *d = row0 + ri * FB_STRIDE + x;
        u32 *cw = cov[ystart + ri];
        u32 u = g[0] + g[4] * ri + g[2] * x, v = g[1] + g[5] * ri + g[3] * x;
        for (; x < e; x++, d++) {
            u32 tx = tex[(((u32)(v) >> 10) & 0xFC0) | (((u32)(u) >> 16) & 63)];
            if (tx) { *d = cm[tx]; cw[x >> 5] |= 1u << (x & 31); }
            u += g[2]; v += g[3];
        }
    }
}
__attribute__((noinline)) static void water_fill(const u32 *sp, const u32 *se, s32 ystart, const s32 *g, const u8 *tex, const u16 *cm) {
    if (tex == glow_static) {                    // a teleporter field (M_GLOW): plain gradients, no water scroll
        s32 gg[6] = { g[0] - water_su, g[1] - water_sv, g[2], g[3], g[4], g[5] };
        glow_fill(sp, se, ystart, gg);
        return;
    }
    u16 *row0 = fb + ystart * FB_STRIDE;
    for (const u32 *p = sp; p < se; p++) {
        u32 r = *p, ri = RUN_RI(r), y = ystart + ri;
        s32 x = RUN_X(r), e = x + RUN_N(r);
        u16 *d = row0 + ri * FB_STRIDE;
        u32 *cw = cov[y];
        u32 u = g[0] + g[4] * ri + g[2] * x, v = g[1] + g[5] * ri + g[3] * x;
        for (; x < e; x++, u += g[2], v += g[3]) {
            u32 tx = tex[((v >> 10) & 0xFC0) | ((u >> 16) & 63)];
            if (!tx || (tx < WORLD_WATER_SOLID && !((x + 2 * y) & 3))) continue;
            d[x] = cm[tx]; cw[x >> 5] |= 1u << (x & 31);
        }
    }
}

// Teleporter shield fields: real translucency through palette LUTs (no dither). A field
// triangle claims nothing; its still-empty runs (nothing nearer drawn there yet, the
// buckets go front to back) are kept with its texture gradients, the scene behind fills
// them, and glow_pass adds the shield colour on top: dest = lut[level][dest], the level
// from the shield's static map x its scrolling plasma map (tools/bake/bake_teleporter.py).
#define MAXGLOW_TRIS 24
#define MAXGLOW_RUNS 256
EWRAM_BSS static s32 glow_g[MAXGLOW_TRIS][6];
EWRAM_BSS static s16 glow_y0[MAXGLOW_TRIS];
EWRAM_BSS static u32 glow_runs[MAXGLOW_RUNS];
EWRAM_BSS static u8 glow_rt[MAXGLOW_RUNS];
EWRAM_BSS static int nglow_t, nglow_r;
EWRAM_BSS volatile u16 dbg_glow_off;          // harness A/B: bit0 shield fields, bit1 source mortar emitted light
__attribute__((noinline)) static void glow_fill(const u32 *sp, const u32 *se, s32 ystart, const s32 *g) {
    if (nglow_t >= MAXGLOW_TRIS) return;
    int t = nglow_t++;
    for (int k = 0; k < 6; k++) glow_g[t][k] = g[k];
    glow_y0[t] = ystart;
    for (const u32 *p = sp; p < se && nglow_r < MAXGLOW_RUNS; p++) { glow_runs[nglow_r] = *p; glow_rt[nglow_r++] = t; }
}

typedef struct { const SV *a, *b, *c; s32 dx1, dy1, dx2, dy2, area, ystart, yc0; } TriTex;
// Textured / ground / water / alpha span filler: separate register frame so
// neither draw_tri's edge walker nor the 4px unrolled M_TEX asm loop spills.
IWRAM_CODE __attribute__((noinline, optimize("O2")))
static void draw_tri_tex(const TriTex *tt, const u32 *sp, const u32 *s, u16 *row0, const u16 *cm, const Mat *m) {
    const SV *a = tt->a, *b = tt->b, *c = tt->c;
    s32 dx1 = tt->dx1, dy1 = tt->dy1, dx2 = tt->dx2, dy2 = tt->dy2, area = tt->area;
    s32 du1 = b->u - a->u, du2 = c->u - a->u, dv1 = b->v - a->v, dv2 = c->v - a->v;
    u32 ar = area < 0 ? (u32)(-area) : (u32)area;
    int sh = 8;
    if (ar >= 1u << 20) { ar >>= 8; sh += 8; }
    if (ar >= 1u << 16) { ar >>= 4; sh += 4; }
    if (ar >= 1u << 14) { ar >>= 2; sh += 2; }
    if (ar >= 4096)     { ar >>= 1; sh += 1; }
    if (ar >= 4096)     { ar >>= 1; sh += 1; }
    s32 ia = area < 0 ? -(s32)recip_tab[ar] : (s32)recip_tab[ar];
    s32 dudx = (s32)(((long long)(du1 * dy2 - du2 * dy1) * ia) >> sh);
    s32 dvdx = (s32)(((long long)(dv1 * dy2 - dv2 * dy1) * ia) >> sh);
    s32 dudy = (s32)(((long long)(du2 * dx1 - du1 * dx2) * ia) >> sh);
    s32 dvdy = (s32)(((long long)(dv2 * dx1 - dv1 * dx2) * ia) >> sh);
    s32 yoff = tt->yc0 - a->y, xoff = 8 - a->x;
    s32 ubase = (a->u << 12) + (s32)(((long long)dudy * yoff) >> 4) + (s32)(((long long)dudx * xoff) >> 4);
    s32 vbase = (a->v << 12) + (s32)(((long long)dvdy * yoff) >> 4) + (s32)(((long long)dvdx * xoff) >> 4);
    const u8 *tex = m->tex;
    if (m->mode >= M_WATER || (m->pad && profile.ground_detail)) {
        s32 g[6] = { ubase + water_su, vbase + water_sv, dudx, dvdx, dudy, dvdy };
        if (m->mode >= M_WATER) { water_fill(sp, s, tt->ystart, g, tex, cm); return; }
        g[0] = ubase; g[1] = vbase;
        if (ground_fill(sp, s, row0, g, tex, cm, m->pad)) return;
    }
    if (m->mode == M_TEX) {
        u32 dP = ((u32)(dudx >> 6) << 16) + (u32)(dvdx >> 6);
        const u32 mask = 0xFC0;
        for (const u32 *p = sp; p < s; p++) {
            u32 r = *p, ri = RUN_RI(r), xs = RUN_X(r);
            u16 *d = row0 + ri * FB_STRIDE + xs;
            s32 n = RUN_N(r);
            s32 u = ubase + dudy * ri + dudx * xs, v = vbase + dvdy * ri + dvdx * xs;
            u32 P = ((u32)(u >> 6) << 16) | ((u32)(v >> 6) & 0xFFFF);
#define PTEXEL(P) tex[(((P) >> 4) & 0xFC0) | ((P) >> 26)]
            if ((u32)d & 2) { *d++ = cm[PTEXEL(P)]; P += dP; n--; }
            s32 nq = n >> 2;
            if (nq > 0) {
                u32 t0, t1;
                __asm__ volatile(
                    "1:\n"
                    "  and  %[t0], %[mask], %[P], lsr #4\n"
                    "  orr  %[t0], %[t0], %[P], lsr #26\n"
                    "  ldrb %[t0], [%[tex], %[t0]]\n"
                    "  add  %[P], %[P], %[dP]\n"
                    "  and  %[t1], %[mask], %[P], lsr #4\n"
                    "  orr  %[t1], %[t1], %[P], lsr #26\n"
                    "  ldrb %[t1], [%[tex], %[t1]]\n"
                    "  add  %[P], %[P], %[dP]\n"
                    "  mov  %[t0], %[t0], lsl #1\n"
                    "  ldrh %[t0], [%[cm], %[t0]]\n"
                    "  mov  %[t1], %[t1], lsl #1\n"
                    "  ldrh %[t1], [%[cm], %[t1]]\n"
                    "  orr  %[t0], %[t0], %[t1], lsl #16\n"
                    "  str  %[t0], [%[d]], #4\n"
                    "  and  %[t0], %[mask], %[P], lsr #4\n"
                    "  orr  %[t0], %[t0], %[P], lsr #26\n"
                    "  ldrb %[t0], [%[tex], %[t0]]\n"
                    "  add  %[P], %[P], %[dP]\n"
                    "  and  %[t1], %[mask], %[P], lsr #4\n"
                    "  orr  %[t1], %[t1], %[P], lsr #26\n"
                    "  ldrb %[t1], [%[tex], %[t1]]\n"
                    "  add  %[P], %[P], %[dP]\n"
                    "  mov  %[t0], %[t0], lsl #1\n"
                    "  ldrh %[t0], [%[cm], %[t0]]\n"
                    "  mov  %[t1], %[t1], lsl #1\n"
                    "  ldrh %[t1], [%[cm], %[t1]]\n"
                    "  orr  %[t0], %[t0], %[t1], lsl #16\n"
                    "  str  %[t0], [%[d]], #4\n"
                    "  subs %[nq], %[nq], #1\n"
                    "  bgt  1b\n"
                    : [d] "+r" (d), [P] "+r" (P), [nq] "+r" (nq), [t0] "=&r" (t0), [t1] "=&r" (t1)
                    : [dP] "r" (dP), [tex] "r" (tex), [cm] "r" (cm), [mask] "r" (mask)
                    : "cc", "memory");
                n &= 3;
            }
            if (n >= 2) {
                u32 p0 = cm[PTEXEL(P)]; P += dP;
                u32 p1 = cm[PTEXEL(P)]; P += dP;
                *(u32 *)d = p0 | (p1 << 16);
                d += 2; n -= 2;
            }
            if (n) *d = cm[PTEXEL(P)];
#undef PTEXEL
        }
    } else {
        s32 g[6] = { ubase, vbase, dudx, dvdx, dudy, dvdy };
        alpha_fill(sp, s, tt->ystart, row0, g, tex, cm);
    }
}

typedef struct { s32 xl, xr, dl, dr; u32 *s; s32 npix; } SpanOut;

// Single-word coverage row walker (no y==ymid branch, no word loop, zero spills).
IWRAM_CODE __attribute__((noinline, optimize("O2")))
static void walk_span_1w(SpanOut *io, s32 y, s32 yend, s32 ystart, s32 vw, u32 w0_claim) {
    s32 xl = io->xl, xr = io->xr, dl = io->dl, dr = io->dr, npix = io->npix;
    u32 *s = io->s, *se = runs + MAXRUNS;
    s32 w0 = (s32)(w0_claim & 3u);
    s32 xlo = w0 << 5, xhi = xlo + 32;
    if (xhi > vw) xhi = vw;
    u32 claim = w0_claim >> 2;
    u32 *cw = &cov[y][w0];
    u32 ri = (u32)(y - ystart) << 16;
    for (; y < yend; y++, xl += dl, xr += dr, cw += 4, ri += 0x10000u) {
        s32 xs = (xl + 0x7FFF) >> 16, xe = (xr + 0x7FFF) >> 16;
        if (xs < xlo) xs = xlo;
        if (xe > xhi) xe = xhi;
        if (xs >= xe || s >= se) continue;
        u32 mk = (~0u << (xs & 31)) & (~0u >> (31 - ((xe - 1) & 31)));
        u32 cv = *cw, un = mk & ~cv;
        if (!un) continue;
        if (claim) *cw = cv | mk;
        if (un == mk) {
            s32 cnt = xe - xs;
            *s++ = ri | (u32)xs | ((u32)cnt << 8);
            npix += cnt;
        } else {
            s32 i = xs;
            u32 bm = un >> (xs & 31);
            while (bm && i < xe && s < se) {
                if (!(bm & 0xFF)) { bm >>= 8; i += 8; continue; }
                if (!(bm & 0xF))  { bm >>= 4; i += 4; continue; }
                if (!(bm & 1))    { bm >>= 1; i++;    continue; }
                s32 j = i;
                while (j + 4 <= xe && (bm & 0xF) == 0xF) { bm >>= 4; j += 4; }
                while (j < xe && (bm & 1)) { bm >>= 1; j++; }
                *s++ = ri | (u32)i | ((u32)(j - i) << 8);
                npix += j - i; i = j;
            }
        }
    }
    io->xl = xl; io->xr = xr; io->s = s; io->npix = npix;
}

// Multi-word coverage row walker (no y==ymid branch inside loop).
IWRAM_CODE __attribute__((noinline, optimize("Os")))
static void walk_span_mw(SpanOut *io, s32 y, s32 yend, s32 ystart, s32 vw, u32 claim) {
    s32 xl = io->xl, xr = io->xr, dl = io->dl, dr = io->dr, npix = io->npix;
    u32 *s = io->s, *se = runs + MAXRUNS;
    u32 last = ~0u;
    u32 ri = (u32)(y - ystart) << 16;
#define RUN(rx0, rx1) do { u32 k_ = ri | (rx0); \
        if (k_ == last) s[-1] += ((rx1) - (rx0)) << 8; else { *s++ = k_ | (((rx1) - (rx0)) << 8); } \
        last = ri | (rx1); npix += (rx1) - (rx0); } while (0)
    for (; y < yend; y++, xl += dl, xr += dr, ri += 0x10000u) {
        s32 xs = (xl + 0x7FFF) >> 16, xe = (xr + 0x7FFF) >> 16;
        if (xs < 0) xs = 0;
        if (xe > vw) xe = vw;
        if (xs >= xe || s >= se) continue;
        u32 *cw = cov[y];
        for (s32 x = xs; x < xe && s < se;) {
            s32 w = x >> 5, hi = (w + 1) << 5;
            if (hi > xe) hi = xe;
            u32 mk = (~0u << (x & 31)) & (~0u >> (31 - ((hi - 1) & 31)));
            u32 cv = cw[w], un = mk & ~cv;
            if (!un) { x = hi; continue; }
            if (claim) cw[w] = cv | mk;
            if (un == mk) RUN(x, hi);
            else {
                s32 i = x;
                u32 bm = un >> (x & 31);
                while (bm && i < hi && s < se) {
                    if (!(bm & 0xFF)) { bm >>= 8; i += 8; continue; }
                    if (!(bm & 0xF))  { bm >>= 4; i += 4; continue; }
                    if (!(bm & 1))    { bm >>= 1; i++;    continue; }
                    s32 j = i;
                    while (j + 4 <= hi && (bm & 0xF) == 0xF) { bm >>= 4; j += 4; }
                    while (j < hi && (bm & 1)) { bm >>= 1; j++; }
                    RUN(i, j); i = j;
                }
            }
            x = hi;
        }
    }
#undef RUN
    io->xl = xl; io->xr = xr; io->s = s; io->npix = npix;
}

IWRAM_CODE __attribute__((noinline, optimize("O2")))
static void draw_tri_flat(const u32 *sp, const u32 *s, s32 ystart, u16 *row0, u32 col, u32 claim) {
    col |= col << 16;
    for (const u32 *p = sp; p < s; p++) {
        u32 r = *p;
        u16 *d = row0 + RUN_RI(r) * FB_STRIDE + RUN_X(r), *e = d + RUN_N(r);
        if (!claim) cov_claim(ystart + RUN_RI(r), RUN_X(r), RUN_N(r));
        if ((u32)d & 2) *d++ = (u16)col;
        while (d + 2 <= e) { *(u32 *)d = col; d += 2; }
        if (d < e) *d = (u16)col;
    }
}

IWRAM_CODE __attribute__((noinline, optimize("Os")))
static void draw_tri_ex(SV *a, SV *b, SV *c, const u16 *cm, const Mat *m, int prechecked, s32 px0, s32 px1) {
    SV *tmp;
    if (a->y > b->y) { tmp = a; a = b; b = tmp; }
    if (b->y > c->y) { tmp = b; b = c; c = tmp; }
    if (a->y > b->y) { tmp = a; a = b; b = tmp; }
    s32 vw = VIEW_W, vh = VIEW_H;
    s32 ystart = (a->y + 7) >> 4, yend = (c->y + 7) >> 4;
    if (ystart < mesh_row_lo) ystart = mesh_row_lo;
    if (yend > mesh_row_hi) yend = mesh_row_hi;
    if (ystart < 0) ystart = 0;
    if (yend > vh) yend = vh;
    if (ystart >= yend) return;
    s32 dx1 = b->x - a->x, dy1 = b->y - a->y, dx2 = c->x - a->x, dy2 = c->y - a->y;
    s32 area = dx1 * dy2 - dx2 * dy1;
    if (area == 0) return;
    s32 x0 = px0, x1 = px1;
    if (!prechecked) {
        x0 = a->x; x1 = a->x;
        if (b->x < x0) x0 = b->x; else if (b->x > x1) x1 = b->x;
        if (c->x < x0) x0 = c->x; else if (c->x > x1) x1 = c->x;
        x0 = (x0 + 7) >> 4; x1 = (x1 + 7) >> 4;
        if (x0 < 0) x0 = 0;
        if (x1 > vw) x1 = vw;
        if (x0 >= x1 || rect_covered(x0, x1, ystart, yend)) return;
    }
    s32 slope_ac = dy2 ? (s32)(((long long)dx2 * recip(dy2)) >> 8) : 0;
    s32 ymid = (b->y + 7) >> 4;
    s32 slope_bc = 0;
    if (ymid < yend) {
        s32 dx3 = c->x - b->x, dy3 = c->y - b->y;
        slope_bc = dy3 ? (s32)(((long long)dx3 * recip(dy3)) >> 8) : 0;
    }
    s32 yc0 = ystart * 16 + 8;
    s32 xa = (a->x << 12) + (s32)(((long long)(yc0 - a->y) * slope_ac) >> 4);
    s32 xb, slope_s;
    if (ymid > ystart) {
        s32 slope_ab = dy1 ? (s32)(((long long)dx1 * recip(dy1)) >> 8) : 0;
        xb = (a->x << 12) + (s32)(((long long)(yc0 - a->y) * slope_ab) >> 4); slope_s = slope_ab;
    } else { xb = (b->x << 12) + (s32)(((long long)(yc0 - b->y) * slope_bc) >> 4); slope_s = slope_bc; }
    SpanOut io;
    if (area < 0) { io.xl = xb; io.xr = xa; io.dl = slope_s; io.dr = slope_ac; }
    else          { io.xl = xa; io.xr = xb; io.dl = slope_ac; io.dr = slope_s; }
    io.s = runs; io.npix = 0;
    u32 claim = m->mode < M_WATER && m->mode != M_ALPHA;
    s32 w0 = x0 >> 5, w1 = (x1 - 1) >> 5;
    int one_word = (w0 == w1) && (x0 == 0 || (x0 & 31) > 0) && (x1 == vw || (x1 & 31) > 0);
    s32 ysplit = ymid < ystart ? ystart : (ymid > yend ? yend : ymid);
    u32 w0c = (u32)w0 | (claim << 2);
    if (ystart < ysplit) {
        if (one_word) walk_span_1w(&io, ystart, ysplit, ystart, vw, w0c);
        else walk_span_mw(&io, ystart, ysplit, ystart, vw, claim);
    }
    if (ysplit < yend) {
        if (ymid > ystart) {
            s32 x = (b->x << 12) + (s32)(((long long)(ymid * 16 + 8 - b->y) * slope_bc) >> 4);
            if (area > 0) { io.xr = x; io.dr = slope_bc; } else { io.xl = x; io.dl = slope_bc; }
        }
        if (one_word) walk_span_1w(&io, ysplit, yend, ystart, vw, w0c);
        else walk_span_mw(&io, ysplit, yend, ystart, vw, claim);
    }
    if (!io.npix) return;
    u32 *sp = runs, *s = io.s;
    decal_run_y = ystart; decal_run_n = s - runs;
    u16 *row0 = fb + ystart * FB_STRIDE;
    n_pixels += io.npix;
    if (m->mode == M_WATER && !m->tex) {
        water_flat_fill(sp, s, ystart, row0, cm[m->flat]);
        return;
    }
    if (m->mode == M_FLAT || (io.npix <= TINY_PX && m->mode < M_WATER && !mesh_rows_active)) {
        u32 col;
        if (m->mode == M_FLAT) col = cm[m->flat];
        else {
            const u8 *tex = m->tex;
            u32 u = (u32)(a->u + b->u + c->u) * 21846u >> 4;
            u32 v = (u32)(a->v + b->v + c->v) * 21846u >> 4;
            u32 tx = tex[((v >> 10) & 0xFC0) | ((u >> 16) & 63)];
            if (!tx) return;
            col = cm[tx];
        }
        draw_tri_flat(sp, s, ystart, row0, col, claim);
        return;
    }
    TriTex tt = { a, b, c, dx1, dy1, dx2, dy2, area, ystart, yc0 };
    draw_tri_tex(&tt, sp, s, row0, cm, m);
}

static inline void draw_tri(SV *a, SV *b, SV *c, const u16 *cm, const Mat *m) {
    draw_tri_ex(a, b, c, cm, m, 0, 0, 0);
}

// ---------------------------------------------------------------- streaks
// Setup (camera space, depth split) runs once per streak in ROM; the pieces are
// clipped and drawn from the bucket pass (draw_streak). No per-pixel divides.
void render_streak(const Streak *s) {
    if (nst >= MAXSTREAK || nsp >= MAXSPIECE || !s->alpha) return;
    s32 rx = s->hx - cam.x, rz = s->hz - cam.z;
    s32 ax = (rx * cs - rz * sn) >> 14, az = (rx * sn + rz * cs) >> 14, ay = s->hy - cam.y;
    rx = s->tx - cam.x; rz = s->tz - cam.z;
    s32 bx = (rx * cs - rz * sn) >> 14, bz = (rx * sn + rz * cs) >> 14, by = s->ty - cam.y;
    if ((az < SNEAR && bz < SNEAR) || (az > FAR && bz > FAR)) return;
    if (az >= SNEAR && bz >= SNEAR) {          // both ends past the same screen edge (4 px margin)
        if (ax * focal > 64 * az && bx * focal > 64 * bz) return;
        if (-ax * focal > 64 * az && -bx * focal > 64 * bz) return;
        s32 ya = ay * focal - cam_pitch * az, yb = by * focal - cam_pitch * bz;
        if (ya > 44 * az && yb > 44 * bz) return;
        if (-ya > 44 * az && -yb > 44 * bz) return;
    }
    const u8 *y = s->style;
    SStyle *st = &sst[nst];
    st->sty = y; st->alpha = s->alpha > 16 ? 16 : s->alpha; st->fixc = s->fixc;
    st->wh = (y[10] * s->wmul) >> 4; st->wt = (y[11] * s->wmul) >> 4;
    st->fs = 4096 - y[9] * 16;                 // the last fade/256 of the streak dithers out
    st->fk = y[9] ? recip_tab[y[9]] >> 12 : 0; // 4096 / fade
    s32 dz = bz - az; if (dz < 0) dz = -dz;
    int n = 1 + ((dz * 21846) >> 24);          // a piece per ~3 units of depth
    if (n > SPLIT_MAX) n = SPLIT_MAX;
    if (n > MAXSPIECE - nsp) n = MAXSPIECE - nsp;
    u32 rn = recip_tab[n];
    s32 f0 = 0;
    for (int k = 0; k < n; k++) {
        s32 f1 = k + 1 == n ? 4096 : (s32)(((k + 1) * rn) >> 12);
        SPiece *p = &spc[nsp];
        p->ax = ax + (((bx - ax) * f0) >> 12); p->ay = ay + (((by - ay) * f0) >> 12); p->az = az + (((bz - az) * f0) >> 12);
        p->bx = ax + (((bx - ax) * f1) >> 12); p->by = ay + (((by - ay) * f1) >> 12); p->bz = az + (((bz - az) * f1) >> 12);
        p->ta = f0; p->tb = f1; p->st = nst;
        f0 = f1;
        if (p->az < SNEAR && p->bz < SNEAR) continue;
        nsp++;
    }
    nst++;
}

// Clip a piece end (x, y, z, t, w) toward the other end by fraction f (Q12).
static inline void slerp(s32 *a, const s32 *b, s32 f) {
    for (int i = 0; i < 5; i++) a[i] += ((b[i] - a[i]) * f) >> 12;
}

// Ordered 4x4 dither thresholds (0..15): a pixel shows when density > threshold.
static const u8 bayer4[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };

typedef struct { s32 x, y, t, w, sx, sy, st, sw, n; u32 alpha, fs, fk, rim; const u8 *sty; int xmaj; } SLoop;
// The per-pixel walk (IWRAM; everything before it runs from ROM). Each step
// takes the colour at its streak parameter, thins out by ordered dither in
// the fade zone, and writes a minor-axis span of the tapered width, skipping
// and claiming coverage bits like a billboard.
__attribute__((target("arm"), noinline, optimize("O2"))) static void streak_loop(const SLoop *L) {
    s32 x = L->x, y = L->y, t = L->t, w = L->w, sx = L->sx, sy = L->sy, st = L->st, sw = L->sw;
    u32 alpha = L->alpha, fs = L->fs, fk = L->fk, rim = L->rim;
    const u8 *sty = L->sty;
    int xmaj = L->xmaj;
    for (s32 i = L->n; i >= 0; i--, x += sx, y += sy, t += st, w += sw) {
        s32 px = x >> 16, py = y >> 16;
        s32 tq = t >> 4;
        if (tq < 0) tq = 0;
        if (tq > 4095) tq = 4095;
        u32 d = alpha;
        if ((u32)tq > fs) d = (d * (((4096 - tq) * fk) >> 12)) >> 4;
        if (bayer4[((py & 3) << 2) | (px & 3)] >= d) continue;
        u32 c = sty[tq >> 9];
        s32 wn = (w + 0x8000) >> 16;
        if (wn <= 1) {                                   // hairline: one pixel
            if ((u32)px >= VIEW_W || (u32)py >= VIEW_H) continue;
            u32 *cw = &cov[py][px >> 5], bit = 1u << (px & 31);
            if (*cw & bit) continue;                     // a nearer surface (or this streak) owns it
            *cw |= bit;
            fb[py * FB_STRIDE + px] = c | (c << 8);
            continue;
        }
        if (wn > SMAXW) wn = SMAXW;
        s32 o = -((wn - 1) >> 1);
        for (s32 k = 0; k < wn; k++, o++) {
            s32 qx = xmaj ? px : px + o, qy = xmaj ? py + o : py;
            if ((u32)qx >= VIEW_W || (u32)qy >= VIEW_H) continue;
            u32 *cw = &cov[qy][qx >> 5], bit = 1u << (qx & 31);
            if (*cw & bit) continue;
            *cw |= bit;
            u32 cc = o && rim ? rim : c;                 // glowing types: rim colour off the core line
            fb[qy * FB_STRIDE + qx] = cc | (cc << 8);
        }
    }
}

static void draw_streak_px(const SPiece *p);
__attribute__((noinline)) static void draw_streak(const SPiece *p) {   // timed for the profile
    u32 q = timer_cycles();
    draw_streak_px(p);
    prof_acc.avg_stk += timer_cycles() - q; prof_acc.avg_nstk += 100;
}
static void draw_streak_px(const SPiece *p) {
    const SStyle *st = &sst[p->st];
    const u8 *sty = st->sty;
    // Ends in camera space with their streak parameter and world width.
    s32 A[5] = { p->ax, p->ay, p->az, p->ta, st->wh + (((st->wt - st->wh) * p->ta) >> 12) };
    s32 B[5] = { p->bx, p->by, p->bz, p->tb, st->wh + (((st->wt - st->wh) * p->tb) >> 12) };
    // Near plane, then the four screen sides (camera space, 4 px margin), so
    // the projected ends stay within the screen and the DDA spans stay short.
    for (int e = 0; e < 5; e++) {
        s32 da, db;
        switch (e) {
        case 0: da = A[2] - SNEAR; db = B[2] - SNEAR; break;
        case 1: da = 64 * A[2] - A[0] * focal; db = 64 * B[2] - B[0] * focal; break;
        case 2: da = 64 * A[2] + A[0] * focal; db = 64 * B[2] + B[0] * focal; break;
        case 3: da = (44 + cam_pitch) * A[2] - A[1] * focal; db = (44 + cam_pitch) * B[2] - B[1] * focal; break;
        default: da = A[1] * focal + (44 - cam_pitch) * A[2]; db = B[1] * focal + (44 - cam_pitch) * B[2]; break;
        }
        if (da < 0 && db < 0) return;
        if (da < 0) slerp(A, B, frac_q(-da, db - da, 12));
        else if (db < 0) slerp(B, A, frac_q(-db, da - db, 12));
    }
    if (A[2] < SNEAR) A[2] = SNEAR;
    if (B[2] < SNEAR) B[2] = SNEAR;
    s32 fq = focal * 16;
    u32 ra = recip(A[2]), rb = recip(B[2]);
    s32 xa = CENTER_X16 + (s32)(((long long)A[0] * fq * ra) >> 24), ya = CENTER_Y16 + pitch_q4 - (s32)(((long long)A[1] * fq * ra) >> 24);
    s32 xb = CENTER_X16 + (s32)(((long long)B[0] * fq * rb) >> 24), yb = CENTER_Y16 + pitch_q4 - (s32)(((long long)B[1] * fq * rb) >> 24);
    s32 wa = (s32)(((long long)A[4] * fq * ra) >> 24), wb = (s32)(((long long)B[4] * fq * rb) >> 24);   // Q4 px
    // DDA along the major axis, one step per pixel; the width spans the minor axis.
    s32 dx = xb - xa, dy = yb - ya;
    s32 adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
    s32 n = ((adx > ady ? adx : ady) + 8) >> 4;
    if (n > 250) n = 250;
    u32 rn = n ? recip_tab[n] : 0;
    SLoop L;
    L.sx = (s32)(((long long)dx * rn) >> 12); L.sy = (s32)(((long long)dy * rn) >> 12);           // Q16 px per step
    L.t = A[3] << 4; L.st = (s32)(((long long)((B[3] - A[3]) << 4) * rn) >> 24);
    L.w = wa << 12; L.sw = (s32)(((long long)((wb - wa) << 12) * rn) >> 24);
    L.x = xa << 12; L.y = ya << 12; L.n = n;
    L.xmaj = adx >= ady;
    u8 one[8];                                         // fixed colour: the loop reads the same index everywhere
    if (st->fixc) { for (int i = 0; i < 8; i++) one[i] = st->fixc; sty = one; }
    L.rim = st->sty[8]; L.alpha = st->alpha; L.fs = st->fs; L.fk = st->fk; L.sty = sty;
    streak_loop(&L);
}

// ---------------------------------------------------------------- clipping
__attribute__((target("arm"), noinline, noclone)) static int clip_plane(CV *in, int n, CV *out, int plane) {
    int m = 0;
    for (int i = 0; i < n; i++) {
        CV *p = &in[i], *q = i + 1 < n ? p + 1 : in;      // no % (a ROM divide call)
        s32 dp, dq;
        switch (plane) {
        case 0: dp = p->cz - NEAR; dq = q->cz - NEAR; break;
        case 1: dp = p->cx * focal + GX * p->cz; dq = q->cx * focal + GX * q->cz; break;
        case 2: dp = GX * p->cz - p->cx * focal; dq = GX * q->cz - q->cx * focal; break;
        case 3: dp = gy_t * p->cz - p->cy * focal; dq = gy_t * q->cz - q->cy * focal; break;
        default: dp = p->cy * focal + gy_b * p->cz; dq = q->cy * focal + gy_b * q->cz; break;
        }
        if (dp >= 0) out[m++] = *p;
        if ((dp >= 0) != (dq >= 0)) {
            // t = dp / (dp - dq) in Q15 from the reciprocal table; one clipped
            // edge spans at most a source triangle, so 32-bit products suffice.
            s32 tq = dp >= 0 ? frac_q(dp, dp - dq, 15) : frac_q(-dp, dq - dp, 15);
            CV *o = &out[m++];
            o->cx = p->cx + (((q->cx - p->cx) * tq) >> 15);
            o->cy = p->cy + (((q->cy - p->cy) * tq) >> 15);
            o->cz = p->cz + (((q->cz - p->cz) * tq) >> 15);
            o->u  = p->u  + (((q->u  - p->u ) * tq) >> 15);
            o->v  = p->v  + (((q->v  - p->v ) * tq) >> 15);
            if (o->cz < NEAR) o->cz = NEAR;
        }
    }
    return m;
}

__attribute__((target("arm"), noinline)) static void project(const CV *c, SV *s) {
    s32 r = (s32)recip(c->cz);
    s32 xf = c->cx * focal, yf = c->cy * focal;
    s->x = CENTER_X16 + (s32)(((long long)xf * r) >> 20);
    s->y = CENTER_Y16 + pitch_q4 - (s32)(((long long)yf * r) >> 20);
    s->u = c->u; s->v = c->v;
}

// ---------------------------------------------------------------- triangles
__attribute__((target("thumb"), noinline)) static void decal_face_runs(int ti);
__attribute__((target("thumb"), noinline)) static int mesh_world_rows(SV *a,SV *b,SV *c,const u16 *cm,const Mat *m,int ti,int bk,int x0,int x1,int y0,int y1);
static inline __attribute__((always_inline)) void draw_surface_clipped(SV *a, SV *b, SV *c, const u16 *cm, const Mat *m, int ti, s32 max_cz, int bk) {
    if (bk <= mesh_frame_bucket && max_cz > mesh_frame_min_cz && m->mode < M_WATER) {
        int x0 = a->x, x1 = x0, y0 = a->y, y1 = y0;
        if (b->x < x0) x0 = b->x; else if (b->x > x1) x1 = b->x;
        if (c->x < x0) x0 = c->x; else if (c->x > x1) x1 = c->x;
        if (b->y < y0) y0 = b->y; else if (b->y > y1) y1 = b->y;
        if (c->y < y0) y0 = c->y; else if (c->y > y1) y1 = c->y;
        x0 = (x0 + 7) >> 4; x1 = (x1 + 7) >> 4; y0 = (y0 + 7) >> 4; y1 = (y1 + 7) >> 4;
        if (x0 < 0) x0 = 0;
        if (x1 > VIEW_W) x1 = VIEW_W;
        if (y0 < 0) y0 = 0;
        if (y1 > VIEW_H) y1 = VIEW_H;
        if (x0 >= x1 || y0 >= y1) return;
        if (x0 < mesh_frame_rect[1] && x1 > mesh_frame_rect[0] &&
            y0 < mesh_frame_rect[3] && y1 > mesh_frame_rect[2] &&
            mesh_world_rows(a, b, c, cm, m, ti, bk, x0, x1, y0, y1)) return;
    }
    decal_run_n = 0;
    packed_decode_source = 0;
    draw_tri(a, b, c, cm, m);
    if (decal_first < decal_end && (m->mode == M_TEX || m->mode == M_FLAT)) decal_face_runs(ti);
}
__attribute__((target("arm"), noinline)) static void draw_world_tri_clipped(int ti, int bk) {
    const s16 *w = &r_tris[ti * 10];
    TVert *A = &tv[w[0]], *B = &tv[w[1]], *C = &tv[w[2]];
    u32 matw = (u16)w[3];
    const Mat *m = &mats[matw & 0x3FF];
    s32 light = (s32)((matw >> 10) & 15);
    s32 az = A->cz, bz = B->cz, cz = C->cz;
    if (!m->full) {
        s32 zs = az + bz + cz;
        if (zs > 0) light -= (zs * 21846) >> 26;
        if (light < 1) light = 1;
    }
    if (m->mode == M_WATER && light < 10) light = 10;
    const u16 *cm = &cmap[light << 8];
    s32 max_cz = az;
    if (bz > max_cz) max_cz = bz;
    if (cz > max_cz) max_cz = cz;
    CV p0[9], p1[9];
    p0[0] = (CV){ A->cx, A->cy, az, w[4], w[5] };
    p0[1] = (CV){ B->cx, B->cy, bz, w[6], w[7] };
    p0[2] = (CV){ C->cx, C->cy, cz, w[8], w[9] };
    int n = 3;
    u32 any = A->code | B->code | C->code;
    CV *src = p0, *dst = p1, *sw;
    if (any & C_NEAR) {
        n = clip_plane(src, n, dst, 0); sw = src; src = dst; dst = sw; if (n < 3) return;
        // Recompute exact guard mask of the near-clipped polygon to skip clean planes.
        any = 0;
        s32 f = focal, gt = gy_t, gb = gy_b;
        for (int i = 0; i < n; i++) {
            s32 xf = src[i].cx * f, yf = src[i].cy * f, cz_i = src[i].cz;
            if (xf < -GX * cz_i) any |= C_GL;
            if (xf > GX * cz_i) any |= C_GR;
            if (yf > gt * cz_i) any |= C_GT;
            if (yf < -gb * cz_i) any |= C_GB;
        }
    }
    if (any & C_GL) { n = clip_plane(src, n, dst, 1); sw = src; src = dst; dst = sw; if (n < 3) return; }
    if (any & C_GR) { n = clip_plane(src, n, dst, 2); sw = src; src = dst; dst = sw; if (n < 3) return; }
    if (any & C_GT) { n = clip_plane(src, n, dst, 3); sw = src; src = dst; dst = sw; if (n < 3) return; }
    if (any & C_GB) { n = clip_plane(src, n, dst, 4); sw = src; src = dst; dst = sw; if (n < 3) return; }
    SV s[9];
    for (int i = 0; i < n; i++) project(&src[i], &s[i]);
    for (int i = 1; i + 1 < n; i++) { SV a = s[0], b = s[i], c = s[i + 1]; draw_surface_clipped(&a, &b, &c, cm, m, ti, max_cz, bk); }
}
IWRAM_CODE __attribute__((optimize("Os"))) static void draw_world_tri(int ti, int bk) {
    const s16 *w = &r_tris[ti * 10];
    TVert *A = &tv[w[0]], *B = &tv[w[1]], *C = &tv[w[2]];
    n_tris++;
    if ((A->code | B->code | C->code) & C_GUARD) {
        draw_world_tri_clipped(ti, bk);
        return;
    }
    // Fast unclipped path: reject off-screen and fully-covered bboxes BEFORE
    // loading material, lighting, ROM UVs, or calling mesh_world_rows.
    s32 ax = A->sx, ay = A->sy, bx = B->sx, by = B->sy, cx = C->sx, cy = C->sy;
    s32 x0 = ax, x1 = ax, y0 = ay, y1 = ay;
    if (bx < x0) x0 = bx; else if (bx > x1) x1 = bx;
    if (cx < x0) x0 = cx; else if (cx > x1) x1 = cx;
    if (by < y0) y0 = by; else if (by > y1) y1 = by;
    if (cy < y0) y0 = cy; else if (cy > y1) y1 = cy;
    s32 vw = VIEW_W, vh = VIEW_H;
    x0 = (x0 + 7) >> 4; x1 = (x1 + 7) >> 4;
    y0 = (y0 + 7) >> 4; y1 = (y1 + 7) >> 4;
    if (x0 < 0) x0 = 0;
    if (x1 > vw) x1 = vw;
    if (y0 < 0) y0 = 0;
    if (y1 > vh) y1 = vh;
    if (x0 >= x1 || y0 >= y1 || rect_covered(x0, x1, y0, y1)) return;
    u32 matw = (u16)w[3];
    const Mat *m = &mats[matw & 0x3FF];
    s32 light = (s32)((matw >> 10) & 15);
    s32 az = A->cz, bz = B->cz, cz = C->cz;
    if (!m->full) {
        s32 zs = az + bz + cz;
        if (zs > 0) light -= (zs * 21846) >> 26;
        if (light < 1) light = 1;
    }
    if (m->mode == M_WATER && light < 10) light = 10;
    const u16 *cm = &cmap[light << 8];
    SV a = { ax, ay, w[4], w[5] }, b = { bx, by, w[6], w[7] }, c = { cx, cy, w[8], w[9] };
    if (bk <= mesh_frame_bucket && m->mode < M_WATER &&
        x0 < mesh_frame_rect[1] && x1 > mesh_frame_rect[0] &&
        y0 < mesh_frame_rect[3] && y1 > mesh_frame_rect[2]) {
        s32 max_cz = az;
        if (bz > max_cz) max_cz = bz;
        if (cz > max_cz) max_cz = cz;
        if (max_cz > mesh_frame_min_cz && mesh_world_rows(&a, &b, &c, cm, m, ti, bk, x0, x1, y0, y1)) return;
    }
    decal_run_n = 0;
    packed_decode_source = 0;
    draw_tri_ex(&a, &b, &c, cm, m, 1, x0, x1);
    if (decal_first < decal_end && (m->mode == M_TEX || m->mode == M_FLAT)) decal_face_runs(ti);
}

// ---------------------------------------------------------------- vehicle meshes
// Camera-space vertex -> screen and outcodes (as xform; ROM copy for meshes).
// Thumb: these run from ROM, where 16-bit fetches beat ARM's two per instruction.
#define ROM_THUMB __attribute__((target("thumb"), noinline))
#define ROM_ARM __attribute__((target("arm"), noinline))

// The retained runs are the pixels this exact world triangle just owned, after
// clipping and nearer-surface coverage. Intersect each pixel ray with the mark's
// fixed plane and sample in a fixed tangent basis: neither the plane nor its
// texture orientation follows the camera. The supporting faces clip the mark at
// edges automatically, with no floating quad across a ledge or through a wall.
ROM_THUMB static const DecalFrame *decal_prepare(int index,const Billboard *d) {
    int slot=index&3,bit=1<<slot;
    DecalFrame *p=&decal_frames[slot];
    if (!dbg_decal_cache_off && (decal_frame_ready&bit) && decal_frame_key[slot]==index) {
        dbg_decal_cache[1]++;
        return decal_frame_valid&bit ? p : 0;
    }
    dbg_decal_cache[0]++;
    decal_frame_key[slot]=index;decal_frame_ready|=bit;decal_frame_valid&=~bit;
    s32 nx=(s8)d->frame_x,ny=(s8)d->frame_y,nz=(s8)d->team;
    s32 radius=d->w/2;
    s32 rx=d->x-cam.x,ry=d->y-cam.y,rz=d->z-cam.z;
    p->px=(rx*cs-rz*sn)>>14;p->py=ry;p->pz=(rx*sn+rz*cs)>>14;
    p->ncx=(nx*cs-nz*sn)>>14;p->ncy=ny;p->ncz=(nx*sn+nz*cs)>>14;
    p->distance=p->ncx*p->px+p->ncy*p->py+p->ncz*p->pz;
    s32 ux,uy,uz;
    if (ny>90 || ny<-90) { ux=ny;uy=-nx;uz=0; }
    else { ux=nz;uy=0;uz=-nx; }
    s32 len=isqrt(ux*ux+uy*uy+uz*uz);if (!len) return 0;
    ux=ux*4096/len;uy=uy*4096/len;uz=uz*4096/len;
    s32 vx=(ny*uz-nz*uy)>>7,vy=(nz*ux-nx*uz)>>7,vz=(nx*uy-ny*ux)>>7;
    len=isqrt(vx*vx+vy*vy+vz*vz);if (!len) return 0;
    vx=vx*4096/len;vy=vy*4096/len;vz=vz*4096/len;
    p->ucx=(ux*cs-uz*sn)>>14;p->uy=uy;p->ucz=(ux*sn+uz*cs)>>14;
    p->vcx=(vx*cs-vz*sn)>>14;p->vy=vy;p->vcz=(vx*sn+vz*cs)>>14;
    p->x0=0;p->x1=VIEW_W;p->y0=0;p->y1=VIEW_H;
    s32 bound=radius*3/2;
    if (p->pz-bound>NEAR) {
        s32 xl=p->px-bound,xh=p->px+bound,yl=p->py-bound,yh=p->py+bound;
        s32 zn=p->pz-bound,zf=p->pz+bound;
        p->x0=VIEW_W/2+xl*focal/(xl<0?zn:zf)-1;
        p->x1=VIEW_W/2+xh*focal/(xh>0?zn:zf)+2;
        p->y0=VIEW_H/2+cam.pitch_px-yh*focal/(yh>0?zn:zf)-1;
        p->y1=VIEW_H/2+cam.pitch_px-yl*focal/(yl<0?zn:zf)+2;
    }
    decal_frame_valid|=bit;
    return p;
}

ROM_THUMB static void decal_face_runs(int ti) {
    if (!decal_run_n || ti >= WORLD_PLANED_TRIS) return;
    const s16 *tr = &world_tris[ti * 10];
    const s16 *a = &world_verts[tr[0] * 3], *b = &world_verts[tr[1] * 3], *c = &world_verts[tr[2] * 3];
    const MapPlane *plane = &r_planes[ti];
    for (int i = decal_first; i < decal_end; i++) {
        const Billboard *d = &bbs[i];
        if (!(d->bright & 16)) continue;
        s32 nx = (s8)d->frame_x, ny = (s8)d->frame_y, nz = (s8)d->team;
        if (nx * plane->nx + ny * plane->ny + nz * plane->nz < 2000000) continue;
        s32 pd = plane->nx * d->x + plane->ny * d->y + plane->nz * d->z - plane->d;
        if (pd < -8 * 16384 || pd > 8 * 16384) continue;
        s32 radius = d->w / 2;
        if (radius < 1) continue;
        s32 lo[3], hi[3], point[3] = {d->x,d->y,d->z};
        for (int j = 0; j < 3; j++) {
            lo[j] = a[j] < b[j] ? a[j] : b[j]; if (c[j] < lo[j]) lo[j] = c[j];
            hi[j] = a[j] > b[j] ? a[j] : b[j]; if (c[j] > hi[j]) hi[j] = c[j];
        }
        if (point[0]+radius*2<lo[0] || point[0]-radius*2>hi[0] || point[1]+radius*2<lo[1] || point[1]-radius*2>hi[1] || point[2]+radius*2<lo[2] || point[2]-radius*2>hi[2]) continue;
        const DecalFrame *p=decal_prepare(i,d);if (!p) continue;
        const u16 *shade=&cmap[(d->bright & 1 ? 15 : 13)<<8];
        for (int r=0;r<decal_run_n;r++) {
            u32 run=runs[r];s32 y=decal_run_y+RUN_RI(run);
            if (y<p->y0 || y>=p->y1) continue;
            s32 start=RUN_X(run), end=start+RUN_N(run);
            if (start<p->x0) start=p->x0;
            if (end>p->x1) end=p->x1;
            s32 ray_y=VIEW_H+cam.pitch_px*2-y*2-1;
            for (s32 x=start;x<end;x++) {
                s32 ray_x=x*2+1-VIEW_W, ray_z=focal*2;
                s32 den=p->ncx*ray_x+p->ncy*ray_y+p->ncz*ray_z;
                if (!den || (den<0)!=(p->distance<0)) continue;
                // Culling bounds the surface point to16units, so Q8 scaling
                // fits signed32bit and requires one ordinary division/pixel.
                if (p->distance>0x7FFFFF || p->distance<-0x7FFFFF) continue;
                s32 scale=(p->distance*256)/den;
                if (scale<=0 || scale>(FAR+d->w)*256/ray_z) continue;
                s32 qx=((ray_x*scale)>>8)-p->px, qy=((ray_y*scale)>>8)-p->py, qz=((ray_z*scale)>>8)-p->pz;
                s32 u=((qx*p->ucx+qy*p->uy+qz*p->ucz)>>12)+radius;
                s32 v=((qx*p->vcx+qy*p->vy+qz*p->vcz)>>12)+radius;
                if ((u32)u>=(u32)(radius*2) || (u32)v>=(u32)(radius*2)) continue;
                u=u*d->fw/(radius*2);v=v*d->fh/(radius*2);
                u32 texel=d->sheet[v*d->sheet_w+u];
                if (texel) fb[y*FB_STRIDE+x]=shade[spr_remap[texel]];
            }
        }
    }
}
#define VEH_LOD_FAR  (8 * 256)           // beyond: the far mesh
#define VEH_DRAW_FAR (40 * 256)          // beyond: not drawn (a Warthog is ~5 px wide there)
ROM_THUMB static void dxform(TVert *t, s32 cx, s32 ry, s32 cz) {
    t->cx = cx; t->cy = ry; t->cz = cz;
    u32 code = 0;
    s32 yf = ry * focal - cam_pitch * cz;
    if (cz < NEAR) {
        code = C_NEAR;
        if (cx * focal < -(VIEW_W / 2) * cz) code |= C_SL;
        if (cx * focal > (VIEW_W / 2) * cz) code |= C_SR;
        if (yf > (VIEW_H / 2) * cz) code |= C_ST;
        if (yf < -(VIEW_H / 2) * cz) code |= C_SB;
    } else {
        s32 xf = cx * focal;
        if (xf < -GX * cz) code |= C_GL;
        if (xf > GX * cz) code |= C_GR;
        if (yf > GY * cz) code |= C_GT;
        if (yf < -GY * cz) code |= C_GB;
        if (!code) {
            // 32-bit: inside the guard band |xf| <= GX * cz and r = 2^24 / cz, so
            // xf * (r >> 2) <= 240 * 2^22 fits (no __aeabi_lmul in Thumb)
            s32 r = (s32)(recip(cz) >> 2);
            s32 sx = CENTER_X16 + ((xf * r) >> 18);
            s32 sy = CENTER_Y16 - ((yf * r) >> 18);
            t->sx = sx; t->sy = sy;
            if (sx < 0) code |= C_SL;
            if (sx > VIEW_W * 16) code |= C_SR;
            if (sy < 0) code |= C_ST;
            if (sy > VIEW_H * 16) code |= C_SB;
        } else {
            if (code & C_GL) code |= C_SL; else if (code & C_GR) code |= C_SR;
            if (code & C_GT) code |= C_ST; else if (code & C_GB) code |= C_SB;
        }
    }
    t->code = code;
}

// One vehicle: body rotation (yaw, pitch, roll) and the turret group's yaw
// about the cooked pivot, folded with the camera into one 3x3 matrix. Faces
// are culled against the camera position in vehicle space (cooked planes).
ROM_ARM static const u8 *packed_pixels(const Billboard *b) {
    if(!(b->bright&8))return b->sheet;
    if((b->bright&138)!=136)goto bad;
    const u8 *source=b->sheet,*header=source+2;
    u32 stored=source[0]|((u32)source[1]<<8),expected=((u32)b->fw*b->fh+1)>>1;
    expected=(expected+1)&~1u;
    if(stored<4 || stored>MAXRUNS*4+MAXRUNS/2+16)goto bad;
    u32 size=header[1]|((u32)header[2]<<8)|((u32)header[3]<<16);
    if(header[0]!=0x10 || !size || size!=expected || size>MAXRUNS*4 || (size&1))goto bad;
    if(packed_decode_source==source)return(const u8 *)runs;
    packed_decode_source=0;
    const u8 *at=header+4,*end=header+stored;
    const u8 *rd=(const u8 *)runs;
    u16 *out=(u16 *)runs;
    u32 pos=0,pair=0;
    while(pos<size) {
        if(at>=end)goto bad;
        u32 flags=*at++;
        if(!flags && !(pos&1) && pos+8<=size && at+8<=end) {
            out[pos>>1]=at[0]|((u32)at[1]<<8);
            out[(pos>>1)+1]=at[2]|((u32)at[3]<<8);
            out[(pos>>1)+2]=at[4]|((u32)at[5]<<8);
            out[(pos>>1)+3]=at[6]|((u32)at[7]<<8);
            at+=8;pos+=8;continue;
        }
        for(u32 mask=0x80;mask && pos<size;mask>>=1) {
            if(!(flags&mask)) {
                if(at>=end)goto bad;
                u32 v=*at++;
                if(pos&1)out[pos>>1]=(u16)(pair|(v<<8)); else pair=v;
                pos++;
            } else {
                if(end-at<2)goto bad;
                u32 ref=((u32)at[0]<<8)|at[1];at+=2;
                u32 length=(ref>>12)+3,distance=(ref&4095)+1;
                if(distance<2 || distance>pos || pos+length>size)goto bad;
                const u8 *src=rd+(pos-distance);
                if(pos&1) { out[pos>>1]=(u16)(pair|((u32)(*src++)<<8)); pos++; length--; }
                while(length>=2) {
                    u32 b0=*src++,b1=*src++;
                    out[pos>>1]=(u16)(b0|(b1<<8));
                    pos+=2;length-=2;
                }
                if(length) { pair=*src++; pos++; }
            }
        }
    }
    packed_decode_source=source;dbg_veh_decode[0]++;
    if(size>dbg_veh_decode[2])dbg_veh_decode[2]=size;
    return(const u8 *)runs;
bad:
    packed_decode_source=0;dbg_veh_decode[1]++;return 0;
}

static int packed_cell(const VehSpriteCell *c, int flip, const u8 *remap, s32 x, s32 y, s32 z, int bias, s16 roll) {
    if (!c->pixels || !c->w || !c->h) return 0;
    if(c->encoding>1){dbg_veh_decode[1]++;return 0;}
    s32 dx = flip ? -c->dx8 : c->dx8;
    s32 dy=c->dy8;
    if (roll) {
        // Rotate the crop centre about the source model origin, not its feet.
        // The pixel raster uses the same roll around this registered centre.
        s32 s=fsin((u16)roll), co=fcos((u16)roll), center=dy+c->height8/2;
        s32 rotated_x=(dx*co+center*s)>>14;
        dy=((-dx*s+center*co)>>14)-c->height8/2;
        dx=rotated_x;
    }
    Billboard b = { .sheet = c->pixels, .sheet_w = c->w, .fw = c->w, .fh = c->h,
        .x = x + ((dx * cs) >> 14), .y = y + dy, .z = z - ((dx * sn) >> 14),
        .w = c->width8, .h = c->height8, .bright = 128 | (flip ? 64 : 0) | (roll ? 4 : 0) | (c->encoding ? 8 : 0),
        .frame_x=(u8)roll, .frame_y=(u16)roll>>8, .rows = remap, .zbias = bias };
    int before=nbb;
    render_billboard(&b);
    return nbb!=before;
}

ROM_THUMB int render_vehicle_sprite(const MeshInst *mi, int type, int map, int prefer, u8 *far_state) {
    int force=prefer==4; // SUPER LOW: never return to a vehicle mesh.
    s32 rx = cam.x - mi->x, ry = cam.y - mi->y, rz = cam.z - mi->z;
    s32 depth = (-rx * sn - rz * cs) >> 14;
    if (depth < NEAR * 4 || depth > VEH_DRAW_FAR) { if(force)dbg_veh_sprite[5]++;return force; }
    s32 ccx = (-rx * cs + rz * sn) >> 14;
    s32 rad = mi->mesh->radius > mi->mesh->height ? mi->mesh->radius : mi->mesh->height;
    s32 rad_pad = rad + (rad >> 1);
    if (ccx * focal - depth * (VIEW_W / 2) > rad_pad * cull_kx || -ccx * focal - depth * (VIEW_W / 2) > rad_pad * cull_kx) {
        if (force) dbg_veh_sprite[5]++;
        return force;
    }
    s32 threshold = mi->mesh->radius * 2 * focal / 24;
    int far = (*far_state & 1) ? depth > threshold - 256 : depth > threshold + 256;
    if (prefer == 3 || force) far = 1;
    *far_state = (*far_state & 2) | far;
    if (!far) return 0;
    const VehSprite *v = &veh_sprite[type];
    int need=(v->turret[0] || v->turret[1])?2:1;
    if (render_bb_room() < (force ? need+8 : 2)) { if(force)dbg_veh_sprite[4]++;return force; }
    s32 sy = fsin(mi->yaw), cy = fcos(mi->yaw);
    s32 lx, ly, lz;
    s16 pitch, roll;
    u16 yaw;
    if (!mi->pitch && !mi->roll) {
        lx = (rx * cy - rz * sy) >> 14; ly = ry; lz = (rx * sy + rz * cy) >> 14;
        yaw = fatan2(lx, lz);
        pitch = (s16)fatan2(ly, isqrt((u32)(lx * lx + lz * lz)));
        roll = 0;
    } else {
        s32 sp = fsin((u16)mi->pitch), cp = fcos((u16)mi->pitch);
        s32 sr = fsin((u16)mi->roll), cr = fcos((u16)mi->roll);
        s32 X0 = (cy * cr) >> 14, X1 = -sr, X2 = (-sy * cr) >> 14;
        s32 Yr0 = (cy * sr) >> 14, Yr1 = cr, Yr2 = (-sy * sr) >> 14;
        s32 Z0 = (sy * cp + Yr0 * sp) >> 14, Z1 = (Yr1 * sp) >> 14, Z2 = (cy * cp + Yr2 * sp) >> 14;
        s32 Y0 = (Yr0 * cp - sy * sp) >> 14, Y1 = (Yr1 * cp) >> 14, Y2 = (Yr2 * cp - cy * sp) >> 14;
        lx = (rx * X0 + ry * X1 + rz * X2) >> 14;
        ly = (rx * Y0 + ry * Y1 + rz * Y2) >> 14;
        lz = (rx * Z0 + ry * Z1 + rz * Z2) >> 14;
        yaw = fatan2(lx, lz);
        pitch = (s16)fatan2(ly, isqrt((u32)(lx * lx + lz * lz)));
        s32 ys = fsin(yaw), yc = fcos(yaw), ps = fsin((u16)pitch), pc = fcos((u16)pitch);
        s32 right_dot = (yc * X1 - ys * Z1) >> 14;
        s32 up_dot = (-((ps * ys) >> 14) * X1 + pc * Y1 - ((ps * yc) >> 14) * Z1) >> 14;
        roll = (s16)fatan2(-right_dot, up_dot);
    }
    int yi = (u16)(yaw + 1024) >> 11;
    int pi = (pitch + 16384 + 1365) / 2731;
    if (pi < 0) pi = 0;
    if (pi > 12) pi = 12;
    int ri = (roll + 32768 + 1365) / 2731;  // -180 is stored as +180 (last entry)
    ri = (ri + 23) % 24;
    // A 24-pixel source cell is used only when the vehicle projects to that
    // size or smaller. Close views use the original highest-model 96px cells.
    int small = (*far_state & 2) ? depth * 24 > mi->mesh->radius * 2 * focal - 256 * 24 : depth * 24 > mi->mesh->radius * 2 * focal + 256 * 24;
    *far_state = far | (small << 1);
    // The detailed cells are upright captures. Keep the actual mesh for steep
    // close views/banks rather than substituting a flattened unrelated pose.
    if (!small && (roll < -1365 || roll > 1365 || pitch < -4096 || pitch > 4096) && !force) return 0;
    // The source composite bake currently samples turret pitch -12/0/+12
    // without roll. Keep the real mesh for other attitudes, never flatten it.
    if (v->turret[small] && (roll < -1365 || roll > 1365 || pitch < -3550 || pitch > 3550) && !force) return 0;
    // Highest-source96px captures advertise their per-model pitch coverage.
    // bank is an exact in-plane rotation of their orthographic source view.
    // Beyond that pitch coverage use the actual all-angle24px source pose,
    // explicitly accepting its lower resolution rather than flattening it.
    int near_max=v->near_pitch_max?v->near_pitch_max:15;
    int near_limit=(near_max*65536+180)/360+1365;
    int rotated=force && !small && pitch>=-4096 && pitch<=near_limit;
    if(force && !small && !rotated){small=1;dbg_veh_sprite[3]++;}
    *far_state=far|(small<<1);
    if(rotated)ri=11; // zero-roll source; rotate the detailed pixels at draw time
    int at = (v->body[small][yi * 13 + pi] * 24 + ri) * v->pose_bits;
    const u8 *packed = v->rolls + (at >> 3);
    int body = ((packed[0] | (packed[1] << 8) | (packed[2] << 16)) >> (at & 7)) & ((1 << v->pose_bits) - 1);
    int submitted=packed_cell(&v->cells[body >> 1], body & 1, veh_sprite_remap[map][type], mi->x, mi->y, mi->z, 0, rotated?roll:0);
    if (v->turret[small]) {
        int ty = (u16)(yaw - mi->turret + 2048) >> 12;
        int tp = pitch < -1092 ? 0 : pitch > 1092 ? 2 : 1;
        if(!small && v->near_pitch_max>15) {
            tp=(pitch+2731+1365)/2731;
            if(tp<0)tp=0;
            int last=v->near_pitch_max/15+1;
            if(tp>last)tp=last;
        }
        int turret = v->turret[small][tp * 16 + ty];
        submitted+=packed_cell(&v->cells[turret >> 1], turret & 1, veh_sprite_remap[map][type], mi->x, mi->y, mi->z, 1, rotated?roll:0);
    }
    if(submitted){dbg_veh_sprite[0]++;if(force&&!small)dbg_veh_sprite[1]++;if(rotated&&roll)dbg_veh_sprite[2]++;}
    else if(force)dbg_veh_sprite[5]++;
    return 1;
}

ROM_THUMB void render_mesh(const MeshInst *mi) {
    const VehMesh *m = mi->mesh;
    if (!mi->tex) return;
    u32 q0 = timer_cycles();
    s32 rx = mi->x - cam.x, ry = mi->y - cam.y, rz = mi->z - cam.z;
    s32 ccz = (rx * sn + rz * cs) >> 14, ccx = (rx * cs - rz * sn) >> 14;
    s32 rad = m->radius > m->height ? m->radius : m->height;
    if (ccz + rad < NEAR || ccz - rad > VEH_DRAW_FAR) return;
    if (ccx * focal - ccz * (VIEW_W / 2) > rad * cull_kx || -ccx * focal - ccz * (VIEW_W / 2) > rad * cull_kx) return;
    if (ccz > VEH_LOD_FAR * (focal > FOCAL ? focal / FOCAL : 1) && mi->far) m = mi->far;   // zoomed: keep detail further out
    if (ndi >= MAXDI) return;
    int mb = 0;                                          // the atlas's materials (one per page), shared
    while (mb < ndm && dmat[mb].tex != mi->tex) mb++;
    if (mb == ndm && ndm + m->npages > MAXDM) return;
    if (ndv + m->nverts > MAXDV && mi->far) m = mi->far; // vertex buffer full: the far mesh
    if (ndv + m->nverts > MAXDV) return;
    s32 sy = fsin(mi->yaw), cy = fcos(mi->yaw), sp = fsin((u16)mi->pitch), cp = fcos((u16)mi->pitch);
    s32 sr = fsin((u16)mi->roll), cr = fcos((u16)mi->roll);
    // World axes of the local frame (Q14): X right, Y up, Z forward.
    s32 X0 = cy, X2 = -sy, Z0 = sy, Z2 = cy;                              // yaw
    s32 Xr0 = (X0 * cr) >> 14, Xr1 = -sr, Xr2 = (X2 * cr) >> 14;        // roll about forward
    s32 Yr0 = (X0 * sr) >> 14, Yr1 = cr, Yr2 = (X2 * sr) >> 14;
    s32 Zp0 = (Z0 * cp + Yr0 * sp) >> 14, Zp1 = (Yr1 * sp) >> 14, Zp2 = (Z2 * cp + Yr2 * sp) >> 14;   // pitch about right
    s32 Yp0 = (Yr0 * cp - Z0 * sp) >> 14, Yp1 = (Yr1 * cp) >> 14, Yp2 = (Yr2 * cp - Z2 * sp) >> 14;
    // Camera rows: right (cs, 0, -sn), up, forward (sn, 0, cs).
    s32 M00 = (Xr0 * cs - Xr2 * sn) >> 14, M01 = (Yp0 * cs - Yp2 * sn) >> 14, M02 = (Zp0 * cs - Zp2 * sn) >> 14;
    s32 M10 = Xr1, M11 = Yp1, M12 = Zp1;
    s32 M20 = (Xr0 * sn + Xr2 * cs) >> 14, M21 = (Yp0 * sn + Yp2 * cs) >> 14, M22 = (Zp0 * sn + Zp2 * cs) >> 14;
    // Camera position in vehicle space (Q8), and in the turret group's space.
    s32 lx = (-rx * Xr0 - ry * Xr1 - rz * Xr2) >> 14, ly = (-rx * Yp0 - ry * Yp1 - rz * Yp2) >> 14, lz = (-rx * Zp0 - ry * Zp1 - rz * Zp2) >> 14;
    s32 ts = fsin((u16)mi->turret), tc = fcos((u16)mi->turret);
    s32 px = m->pivot[0], pz = m->pivot[2];
    s32 tdx = lx - px, tdz = lz - pz;
    s32 tlx = px + ((tdx * tc - tdz * ts) >> 14), tlz = pz + ((tdx * ts + tdz * tc) >> 14);
    TVert *base = &dtv[ndv];
    const s16 *v = m->verts;
    for (int i = 0; i < m->nverts; i++, v += 3) {
        s32 x = v[0], y = v[1], z = v[2];
        if (i >= m->nhull) {
            s32 dx = x - px, dz = z - pz;
            x = px + ((dx * tc + dz * ts) >> 14); z = pz + ((dz * tc - dx * ts) >> 14);
        }
        dxform(&base[i], ((M00 * x + M01 * y + M02 * z) >> 14) + ccx, ((M10 * x + M11 * y + M12 * z) >> 14) + ry,
               ((M20 * x + M21 * y + M22 * z) >> 14) + ccz);
    }
    if (mb == ndm) {                                     // first instance of this atlas this frame
        for (int k = 0; k < m->npages; k++) {
            Mat *mt = &dmat[ndm + k];
            mt->tex = mi->tex + k * 4096; mt->mode = M_TEX; mt->full = 0; mt->flat = 0; mt->pad = 0;
        }
        ndm += m->npages;
    }
    dtris[ndi] = m->tris; dvb[ndi] = ndv; dmb[ndi] = mb;
    const VehTri *t = m->tris;
    for (int i = 0; i < m->ntris && ndt < MAXDT; i++, t++) {
        s32 ex = t->group ? tlx : lx, ez = t->group ? tlz : lz;
        if (t->nx * ex + t->ny * ly + t->nz * ez <= (s32)t->d * 127) continue;
        TVert *A = &base[t->a], *B = &base[t->b], *C = &base[t->c];
        if (A->code & B->code & C->code & (C_SL | C_SR | C_ST | C_SB | C_NEAR)) continue;
        if (!((A->code | B->code | C->code) & C_GUARD)) {
            s32 y0 = A->sy, y1 = A->sy;
            if (B->sy < y0) y0 = B->sy; else if (B->sy > y1) y1 = B->sy;
            if (C->sy < y0) y0 = C->sy; else if (C->sy > y1) y1 = C->sy;
            if (((y0 + 7) >> 4) == ((y1 + 7) >> 4)) continue;
        }
        s32 bk = ((A->cz + B->cz + C->cz) * 21846) >> 21;
        if (bk < 0) bk = 0;
        if (bk >= NBUCKETS) bk = NBUCKETS - 1;
        DTri *d = &dtri[ndt++];
        d->mi = ndi; d->ti = i; d->bk = bk;
    }
    ndv += m->nverts; ndi++;
    dbg_veh_cyc[0] += timer_cycles() - q0;
}

ROM_THUMB static void draw_dyn_tri_(const DTri *d);
ROM_THUMB static void draw_dyn_tri(int i) {        // timed here: keeps draw_buckets (IWRAM) small
    u32 q = timer_cycles();
    draw_dyn_tri_(&dtri[i]);
    dbg_veh_cyc[1] += timer_cycles() - q;
}

ROM_THUMB static void draw_dyn_tri_(const DTri *d) {
    packed_decode_source=0;
    const VehTri *t = &dtris[d->mi][d->ti];
    u32 vb = dvb[d->mi];
    TVert *A = &dtv[vb + t->a], *B = &dtv[vb + t->b], *C = &dtv[vb + t->c];
    const Mat *m = &dmat[dmb[d->mi] + t->page];
    const s16 *w = t->uv;
    s32 light = t->light;
    s32 zs = A->cz + B->cz + C->cz;
    if (zs > 0) light -= (zs * 21846) >> 26;
    if (light < 1) light = 1;
    const u16 *cm = &cmap[light << 8];
    n_tris++;
    if (!((A->code | B->code | C->code) & C_GUARD)) {
        SV a = { A->sx, A->sy, w[0], w[1] }, b = { B->sx, B->sy, w[2], w[3] }, c = { C->sx, C->sy, w[4], w[5] };
        draw_tri(&a, &b, &c, cm, m);
        return;
    }
    CV p0[9], p1[9];
    p0[0] = (CV){ A->cx, A->cy, A->cz, w[0], w[1] };
    p0[1] = (CV){ B->cx, B->cy, B->cz, w[2], w[3] };
    p0[2] = (CV){ C->cx, C->cy, C->cz, w[4], w[5] };
    int n = 3;
    CV *src = p0, *dst = p1, *sw;
    if ((A->code | B->code | C->code) & C_NEAR) { n = clip_plane(src, n, dst, 0); sw = src; src = dst; dst = sw; if (n < 3) return; }
    for (int pl = 1; pl <= 4; pl++) { n = clip_plane(src, n, dst, pl); sw = src; src = dst; dst = sw; if (n < 3) return; }
    SV s[9];
    for (int i = 0; i < n; i++) project(&src[i], &s[i]);
    for (int i = 1; i + 1 < n; i++) { SV a = s[0], b = s[i], c = s[i + 1]; draw_tri(&a, &b, &c, cm, m); }
}

// Intersect an integer pixel interval with a linear half-space. All callers
// first evaluate at its endpoints, avoiding division for full/empty spans.
ROM_ARM static int mesh_span_linear(long long value,long long step,int *lo,int *hi) {
    if (*lo>=*hi) return 0;
    long long last=value+step*(*hi-*lo-1);
    if (value>=0 && last>=0) return 1;
    if (value<0 && last<0) return 0;
    // Opposite endpoint signs bound the crossing to this <=120-pixel span.
    // Seven quotient bits replace a general software signed64 division.
    unsigned long long rem=step>0?(unsigned long long)(-value-1):(unsigned long long)value;
    unsigned long long den=step>0?(unsigned long long)step:(unsigned long long)(-step);
    unsigned long long shifted=den<<6;int cut=0;
    for (int bit=64;bit;bit>>=1,shifted>>=1) if (rem>=shifted) {rem-=shifted;cut|=bit;}
    if (step>0) *lo+=cut+1;
    else *hi=*lo+cut+1;
    return *lo<*hi;
}

// Planes are normalized only enough to keep later cross-products in signed64.
// Input positions are the same camera-space Q8 vertices used for rasterizing.
ROM_ARM static int mesh_plane(const TVert *a,const TVert *b,const TVert *c,MeshPlane *p) {
    s32 ax=b->cx-a->cx,ay=b->cy-a->cy,az=b->cz-a->cz;
    s32 bx=c->cx-a->cx,by=c->cy-a->cy,bz=c->cz-a->cz;
    long long nx=(long long)ay*bz-(long long)az*by;
    long long ny=(long long)az*bx-(long long)ax*bz;
    long long nz=(long long)ax*by-(long long)ay*bx;
    // Bound both plane products, including steep zoomed camera rays:
    // 2 * (3*32768*limit) * (ray_L1*limit) must fit signed64.
    int limit=131072,ray_bound=VIEW_W+VIEW_H+2*(focal+(cam_pitch<0?-cam_pitch:cam_pitch))+2;
    while (ray_bound>2048) {ray_bound=(ray_bound+3)>>2;limit>>=1;}
    while (nx>limit || nx< -limit || ny>limit || ny< -limit || nz>limit || nz< -limit) {nx/=2;ny/=2;nz/=2;}
    p->x=nx;p->y=ny;p->z=nz;p->d=(long long)p->x*a->cx+(long long)p->y*a->cy+(long long)p->z*a->cz;
    if (!p->d) return 0;
    if (p->d<0) {p->x=-p->x;p->y=-p->y;p->z=-p->z;p->d=-p->d;}
    return 1;
}

ROM_ARM static long long mesh_ray(const MeshPlane *p,int x,int y) {
    return (long long)p->x*(2*x+1-VIEW_W)+(long long)p->y*(VIEW_H+2*cam_pitch-2*y-1)+(long long)p->z*2*focal;
}

ROM_ARM static int mesh_edge_span(const TVert *a,const TVert *b,const TVert *opposite,int y,int *lo,int *hi) {
    long long nx=(long long)a->cy*b->cz-(long long)a->cz*b->cy;
    long long ny=(long long)a->cz*b->cx-(long long)a->cx*b->cz;
    long long nz=(long long)a->cx*b->cy-(long long)a->cy*b->cx;
    if (nx*opposite->cx+ny*opposite->cy+nz*opposite->cz<0) {nx=-nx;ny=-ny;nz=-nz;}
    // Stay inside the source face by an eighth pixel. Projection quantizes
    // Q4 screen coordinates; this conservative edge cannot open a floor hole
    // outside the face that the existing vehicle rasterizer will actually draw.
    long long inset=((nx<0?-nx:nx)+(ny<0?-ny:ny)+3)/4;
    long long v=nx*(2*(*lo)+1-VIEW_W)+ny*(VIEW_H+2*cam_pitch-2*y-1)+nz*2*focal-inset;
    return mesh_span_linear(v,2*nx,lo,hi);
}

ROM_ARM static int mesh_front_span(const TVert *a,const TVert *b,const TVert *c,const MeshPlane *world,int y,int *lo,int *hi) {
    if (!mesh_edge_span(a,b,c,y,lo,hi) || !mesh_edge_span(b,c,a,y,lo,hi) || !mesh_edge_span(c,a,b,y,lo,hi)) return 0;
    MeshPlane p;if (!mesh_plane(a,b,c,&p)) return 0;
    long long v=mesh_ray(&p,*lo,y);
    if (!mesh_span_linear(v-1,2*p.x,lo,hi)) return 0;
    v=(long long)p.d*2*focal-NEAR*mesh_ray(&p,*lo,y);
    if (!mesh_span_linear(v,-2*(long long)NEAR*p.x,lo,hi)) return 0;
    // Inverse depth is affine in screen coordinates. Compare the two actual
    // triangle planes, rather than either triangle's average bucket depth.
    v=(long long)world->d*mesh_ray(&p,*lo,y)-(long long)p.d*mesh_ray(world,*lo,y);
    long long step=2*((long long)world->d*p.x-(long long)p.d*world->x);
    return mesh_span_linear(v-1,step,lo,hi);
}

// Match draw_tri's quantized edge stepping, including the initial row and
// the lower edge restart. Geometry alone can cover an extra edge pixel that
// the source rasterizer omits; reserving it would leave a hole in the floor.
typedef struct {s32 start,end,mid,area,major,upper,lower,ac,step,bc;} MeshSpan;

ROM_ARM static int mesh_prepare_span(const SV *a,const SV *b,const SV *c,MeshSpan *s) {
    const SV *tmp;
    if(a->y>b->y){tmp=a;a=b;b=tmp;}
    if(b->y>c->y){tmp=b;b=c;c=tmp;}
    if(a->y>b->y){tmp=a;a=b;b=tmp;}
    s->start=(a->y+7)>>4;s->end=(c->y+7)>>4;s->mid=(b->y+7)>>4;
    if(s->start<0)s->start=0;
    if(s->end>VIEW_H)s->end=VIEW_H;
    if(s->start>=s->end)return 0;
    s32 dx1=b->x-a->x,dy1=b->y-a->y,dx2=c->x-a->x,dy2=c->y-a->y;
    s->area=dx1*dy2-dx2*dy1;if(!s->area)return 0;
    s->ac=dy2?(s32)(((long long)dx2*recip(dy2))>>8):0;
    s32 ab=dy1?(s32)(((long long)dx1*recip(dy1))>>8):0;
    s32 dx3=c->x-b->x,dy3=c->y-b->y;
    s->bc=dy3?(s32)(((long long)dx3*recip(dy3))>>8):0;
    s->major=(a->x<<12)+(s32)(((long long)(s->start*16+8-a->y)*s->ac)>>4);
    s->lower=(b->x<<12)+(s32)(((long long)(s->mid*16+8-b->y)*s->bc)>>4);
    if(s->mid>s->start){s->upper=(a->x<<12)+(s32)(((long long)(s->start*16+8-a->y)*ab)>>4);s->step=ab;}
    else{s->upper=(b->x<<12)+(s32)(((long long)(s->start*16+8-b->y)*s->bc)>>4);s->step=s->bc;}
    return 1;
}

ROM_ARM static int mesh_prepared_span(const MeshSpan *s,int y,int *lo,int *hi) {
    if(y<s->start || y>=s->end)return 0;
    s32 xa=s->major+s->ac*(y-s->start),xb;
    if(s->mid>s->start && y>=s->mid)xb=s->lower+s->bc*(y-s->mid);
    else xb=s->upper+s->step*(y-s->start);
    int left=((s->area<0?xb:xa)+0x7FFF)>>16,right=((s->area<0?xa:xb)+0x7FFF)>>16;
    if(left>*lo)*lo=left;
    if(right<*hi)*hi=right;
    return *lo<*hi;
}

ROM_ARM static int mesh_screen_span(const SV *a,const SV *b,const SV *c,int y,int *lo,int *hi) {
    MeshSpan s;return mesh_prepare_span(a,b,c,&s) && mesh_prepared_span(&s,y,lo,hi);
}

// Every interval is already clipped to the native viewport. Reserve opaque
// geometry with aligned word masks rather than a VRAM read/write per pixel.
ROM_ARM static void mesh_or_span(u32 *bits,int lo,int hi) {
    if(lo>=hi)return;
    int first=lo>>5,last=(hi-1)>>5;
    for(int w=first;w<=last;w++) {
        int l=w==first?(lo&31):0,r=w==last?((hi-1)&31):31;
        bits[w]|=(~0u<<l)&(~0u>>(31-r));
    }
}

ROM_ARM static void mesh_span_bits(const SV *a,const SV *b,const SV *c,int y,u32 *bits) {
    int lo=0,hi=VIEW_W;
    if (mesh_screen_span(a,b,c,y,&lo,&hi)) mesh_or_span(bits,lo,hi);
}

ROM_ARM static int mesh_clip_face(const TVert *A,const TVert *B,const TVert *C,SV *s) {
    CV p0[9],p1[9];
    p0[0]=(CV){A->cx,A->cy,A->cz,0,0};p0[1]=(CV){B->cx,B->cy,B->cz,0,0};p0[2]=(CV){C->cx,C->cy,C->cz,0,0};
    int n=3;CV *src=p0,*dst=p1,*sw;
    if((A->code|B->code|C->code)&C_NEAR){n=clip_plane(src,n,dst,0);sw=src;src=dst;dst=sw;if(n<3)return 0;}
    for(int pl=1;pl<=4;pl++){n=clip_plane(src,n,dst,pl);sw=src;src=dst;dst=sw;if(n<3)return 0;}
    for(int i=0;i<n;i++)project(&src[i],&s[i]);
    return n;
}

ROM_ARM static void mesh_guard_bits(const TVert *A,const TVert *B,const TVert *C,int y,u32 *bits) {
    SV s[9];int n=mesh_clip_face(A,B,C,s);
    for(int i=1;i+1<n;i++)mesh_span_bits(&s[0],&s[i],&s[i+1],y,bits);
}

ROM_ARM static void mesh_raster_bits(const TVert *A,const TVert *B,const TVert *C,int y,u32 *bits) {
    if ((A->code|B->code|C->code)&C_GUARD) {mesh_guard_bits(A,B,C,y,bits);return;}
    SV a={A->sx,A->sy,0,0},b={B->sx,B->sy,0,0},c={C->sx,C->sy,0,0};
    mesh_span_bits(&a,&b,&c,y,bits);
}

// Packed vehicle LODs intentionally have a single billboard depth. Use the
// same registration, nearest texel and keyed transparency as their draw path.
// Flame states use a separate flag and never reserve vehicle geometry here.
ROM_THUMB static void packed_project(const Billboard *b,s32 cz,PackedProjection *p) {
    s32 rx=b->x-cam.x,ry=b->y-cam.y,rz=b->z-cam.z,cx=(rx*cs-rz*sn)>>14;
    u32 r=recip(cz);
    s32 sx=CENTER_X16+(s32)(((long long)cx*focal*16*r)>>24);
    s32 feet=CENTER_Y16+pitch_q4-(s32)(((long long)ry*focal*16*r)>>24);
    s32 hw=(s32)(((long long)b->w*focal*8*r)>>24),hh=(s32)(((long long)b->h*focal*16*r)>>24);
    p->x0=(sx-hw+8)>>4;p->x1=(sx+hw+8)>>4;p->y0=(feet-hh+8)>>4;p->y1=(feet+8)>>4;
    p->du=p->x1>p->x0?(b->fw<<16)/(p->x1-p->x0):0;
    p->dv=p->y1>p->y0?(b->fh<<16)/(p->y1-p->y0):0;
}

ROM_THUMB static const PackedProjection *packed_project_get(const Billboard *b,s32 cz,PackedProjection *temporary) {
    if((b->bright&130)!=128){packed_project(b,cz,temporary);return temporary;}
    int index=b-bbs,slot=index&15;
    if(packed_projection_tag[slot]!=index+1){packed_project(b,cz,&packed_projection[slot]);packed_projection_tag[slot]=index+1;}
    return &packed_projection[slot];
}

ROM_THUMB static void packed_rot_bounds(const PackedProjection *p,s16 roll,int *out) {
    s32 s=fsin((u16)roll),c=fcos((u16)roll),w=p->x1-p->x0,h=p->y1-p->y0;
    if(s<0)s=-s;
    if(c<0)c=-c;
    s32 width=(w*c+h*s+16383)>>14,height=(w*s+h*c+16383)>>14;
    out[0]=(p->x0+p->x1-width)/2-1;out[1]=(p->x0+p->x1+width+1)/2+1;
    out[2]=(p->y0+p->y1-height)/2-1;out[3]=(p->y0+p->y1+height+1)/2+1;
}

ROM_THUMB static void packed_rot_uv(const Billboard *b,const PackedProjection *p,int x,int y,s32 *u,s32 *v,s32 *du,s32 *dv) {
    s16 roll=(s16)(b->frame_x|((u16)b->frame_y<<8));
    s32 s=fsin((u16)roll),c=fcos((u16)roll),dx=-p->x0-p->x1,dy=y*2-p->y0-p->y1;
    *du=(s32)(((long long)c*p->du)>>14);*dv=(s32)((-(long long)s*p->dv)>>14);
    // A fixed x=0 row origin keeps clipped drawing and world-mask runs exact
    // even when fixed-point derivatives discard a fractional low bit.
    *u=(s32)(((long long)(c*dx+s*dy+(p->x1-p->x0)*16384)*p->du)>>15)+x*(*du);
    *v=(s32)(((long long)(-s*dx+c*dy+(p->y1-p->y0)*16384)*p->dv)>>15)+x*(*dv);
}

ROM_THUMB static int packed_rot_texel(const Billboard *b,const u8 *pixels,s32 u,s32 v) {
    if((u32)u>=(u32)b->fw<<16 || (u32)v>=(u32)b->fh<<16)return 0;
    int x=u>>16;if(b->bright&64)x=b->fw-1-x;
    int at=(v>>16)*b->fw+x;
    return(pixels[at>>1]>>((at&1)*4))&15;
}

ROM_THUMB static void mesh_packed_bounds(const Billboard *b,s32 cz,int *out) {
    PackedProjection temporary;const PackedProjection *p=packed_project_get(b,cz,&temporary);
    if(b->bright&4){packed_rot_bounds(p,(s16)(b->frame_x|((u16)b->frame_y<<8)),out);return;}
    out[0]=p->x0;out[1]=p->x1;out[2]=p->y0;out[3]=p->y1;
}

ROM_THUMB static const volatile u32 *packed_opaque_row(const Billboard *b,const PackedProjection *p,int y,int x0,int x1) {
    int index=b-bbs;
    if(pmask_off[index]==0xFFFFu) {
        int first=p->y0,end=p->y1;
        if(b->bright&4){int bounds[4];packed_rot_bounds(p,(s16)(b->frame_x|((u16)b->frame_y<<8)),bounds);first=bounds[2];end=bounds[3];}
        if(first<0)first=0;
        if(end>VIEW_H)end=VIEW_H;
        if(first>=end) return 0;
        u32 bytes=(u32)(end-first)*16u;
        if(pmask_cur+bytes>pmask_lim) return 0;
        volatile u32 (*rows)[4]=(volatile u32 (*)[4])pmask_cur;
        pmask_off[index]=(u16)((pmask_cur-PACKED_MASK_BASE)>>4);
        pmask_y0[index]=(u8)first; pmask_y1[index]=(u8)end;
        pmask_cur+=bytes;
        int lo=x0>0?x0:0,hi=x1<VIEW_W?x1:VIEW_W;
        const u8 *pixels=packed_pixels(b);
        if(!pixels) hi=lo;
        int fw=b->fw, flip=b->bright&64;
        for(int row=first;row<end;row++) {
            u32 opaque[4]={0,0,0,0};
            if(b->bright&4) {
                s32 u,v,du,dv;packed_rot_uv(b,p,lo,row,&u,&v,&du,&dv);
                for(int x=lo;x<hi;x++,u+=du,v+=dv)if(packed_rot_texel(b,pixels,u,v))opaque[x>>5]|=1u<<(x&31);
            } else {
                s32 du=p->du,u=(lo-x0)*du,v=(row-p->y0)*p->dv;
                int row_off=(v>>16)*fw;
                for(int x=lo;x<hi;x++,u+=du) {
                    int xx=u>>16;if(flip)xx=fw-1-xx;
                    int at=row_off+xx;
                    if((pixels[at>>1]>>((at&1)<<2))&15)opaque[x>>5]|=1u<<(x&31);
                }
            }
            volatile u32 *dst=rows[row-first];
            dst[0]=opaque[0];dst[1]=opaque[1];dst[2]=opaque[2];dst[3]=opaque[3];
        }
    }
    if(y<pmask_y0[index] || y>=pmask_y1[index]) return 0;
    return (const volatile u32 *)(PACKED_MASK_BASE+((u32)pmask_off[index]<<4)+(u32)(y-pmask_y0[index])*16u);
}

ROM_THUMB static void mesh_packed_row(const Billboard *b,s32 cz,int y,int left,int right,u32 *bits) {
    int bounds[4];mesh_packed_bounds(b,cz,bounds);
    int x0=bounds[0],x1=bounds[1],y0=bounds[2],y1=bounds[3];
    if (x0>=x1 || y0>=y1 || y<y0 || y>=y1 || x1<=left || x0>=right) return;
    int lo=x0>left?x0:left,hi=x1<right?x1:right;
    long long value=(long long)mesh_row_plane.d*2*focal-cz*mesh_ray(&mesh_row_plane,lo,y);
    if (!mesh_span_linear(value-1,-2*(long long)cz*mesh_row_plane.x,&lo,&hi)) return;
    PackedProjection temporary;const PackedProjection *p=packed_project_get(b,cz,&temporary);
    const volatile u32 *opaque=packed_opaque_row(b,p,y,x0,x1);
    if(opaque) {
        for(int word=lo>>5;word<=((hi-1)>>5);word++) {
            int l=lo>word*32?lo:word*32,h=hi<(word+1)*32?hi:(word+1)*32;
            u32 clip=(~0u<<(l&31))&(~0u>>(31-((h-1)&31)));
            bits[word]|=opaque[word]&clip;
        }
        return;
    }
    const u8 *pixels=packed_pixels(b);if(!pixels)return;
    if(b->bright&4){
        s32 u,v,du,dv;packed_rot_uv(b,p,lo,y,&u,&v,&du,&dv);
        for(int x=lo;x<hi;x++,u+=du,v+=dv)if(packed_rot_texel(b,pixels,u,v))bits[x>>5]|=1u<<(x&31);
        return;
    }
    s32 du=p->du,dv=p->dv,v=(y-y0)*dv,u=(lo-x0)*du;
    for (int x=lo;x<hi;x++,u+=du) {
        int xx=u>>16;if (b->bright&64) xx=b->fw-1-xx;
        int at=(v>>16)*b->fw+xx;
        if ((pixels[at>>1]>>((at&1)*4))&15) bits[x>>5]|=1u<<(x&31);
    }
}

ROM_THUMB static void mesh_tri_bounds(int i,int *out) {
    const DTri *d=&dtri[i];const VehTri *t=&dtris[d->mi][d->ti];int vb=dvb[d->mi];
    const TVert *v[3]={&dtv[vb+t->a],&dtv[vb+t->b],&dtv[vb+t->c]};
    if ((v[0]->code|v[1]->code|v[2]->code)&C_GUARD) {out[0]=out[2]=0;out[1]=VIEW_W;out[3]=VIEW_H;return;}
    int lx=v[0]->sx,hx=lx,ly=v[0]->sy,hy=ly;
    for (int k=1;k<3;k++) {if(v[k]->sx<lx)lx=v[k]->sx;if(v[k]->sx>hx)hx=v[k]->sx;if(v[k]->sy<ly)ly=v[k]->sy;if(v[k]->sy>hy)hy=v[k]->sy;}
    out[0]=(lx+7)>>4;out[1]=(hx+7)>>4;out[2]=(ly+7)>>4;out[3]=(hy+7)>>4;
}

ROM_THUMB static void mesh_frame_bounds(void) {
    mesh_frame_rect[0]=VIEW_W;mesh_frame_rect[1]=0;mesh_frame_rect[2]=VIEW_H;mesh_frame_rect[3]=0;
    mesh_frame_bucket=-1;
    mesh_frame_min_cz=0x7FFFFFFF;
    mesh_npbox=0;
    for (int i=0;i<ndi;i++) {
        MeshInstanceBounds *b=&mesh_instance_bounds[i];
        b->x0=b->y0=32767;b->x1=b->y1=-32768;b->end=0;
    }
    for (int i=0;i<mesh_binned;i++) {
        int b[4];mesh_tri_bounds(i,b);int bucket=dtri[i].bk;
        const DTri *d=&dtri[i];const VehTri *t=&dtris[d->mi][d->ti];int vb=dvb[d->mi];
        s32 z0=dtv[vb+t->a].cz,z1=dtv[vb+t->b].cz,z2=dtv[vb+t->c].cz;
        if (z0<mesh_frame_min_cz) mesh_frame_min_cz=z0;
        if (z1<mesh_frame_min_cz) mesh_frame_min_cz=z1;
        if (z2<mesh_frame_min_cz) mesh_frame_min_cz=z2;
        MeshInstanceBounds *v=&mesh_instance_bounds[d->mi];
        v->end=i+1;
        if (b[0]<v->x0)v->x0=b[0];
        if (b[1]>v->x1)v->x1=b[1];
        if (b[2]<v->y0)v->y0=b[2];
        if (b[3]>v->y1)v->y1=b[3];
        if (bucket>mesh_frame_bucket)mesh_frame_bucket=bucket;
        if (b[0]<0)b[0]=0;
        if (b[1]>VIEW_W)b[1]=VIEW_W;
        if (b[2]<0)b[2]=0;
        if (b[3]>VIEW_H)b[3]=VIEW_H;
        if (b[0]>=b[1] || b[2]>=b[3]) continue;
        if (b[0]<mesh_frame_rect[0])mesh_frame_rect[0]=b[0];
        if (b[1]>mesh_frame_rect[1])mesh_frame_rect[1]=b[1];
        if (b[2]<mesh_frame_rect[2])mesh_frame_rect[2]=b[2];
        if (b[3]>mesh_frame_rect[3])mesh_frame_rect[3]=b[3];
    }
    for (int word=0;word<2;word++) {
        u32 bits=mesh_packed_binned[word];
        while (bits) {
            int bit=__builtin_ctz(bits),j=word*32+bit;bits&=bits-1;
            int b[4];mesh_packed_bounds(&bbs[j],bb_cz[j],b);
            int bucket=(bb_cz[j]>>5)-bbs[j].zbias;
            int cx0=b[0]<0?0:b[0],cx1=b[1]>VIEW_W?VIEW_W:b[1],cy0=b[2]<0?0:b[2],cy1=b[3]>VIEW_H?VIEW_H:b[3];
            if (cx0>=cx1 || cy0>=cy1) { mesh_packed_binned[word]&=~(1u<<bit); continue; }
            if (bb_cz[j]<mesh_frame_min_cz) mesh_frame_min_cz=bb_cz[j];
            if (bucket>mesh_frame_bucket)mesh_frame_bucket=bucket;
            if (cx0<mesh_frame_rect[0])mesh_frame_rect[0]=cx0;
            if (cx1>mesh_frame_rect[1])mesh_frame_rect[1]=cx1;
            if (cy0<mesh_frame_rect[2])mesh_frame_rect[2]=cy0;
            if (cy1>mesh_frame_rect[3])mesh_frame_rect[3]=cy1;
            if (mesh_npbox<MAX_PBOX) mesh_pbox[mesh_npbox++]=(PackedBox){(s16)b[0],(s16)b[1],(s16)b[2],(s16)b[3],(s16)bucket,(u16)j};
            else mesh_npbox=MAX_PBOX+1;
        }
    }
}

// A complete source face on the camera side of this world plane needs no
// repeated per-row depth intersection. Keep a quarter-pixel-plus-Q8 margin
// for quantized screen edges, and retain the exact raster footprint below.
ROM_ARM static int mesh_all_front(const TVert *a,const TVert *b,const TVert *c,const MeshPlane *p) {
    if (((a->code|b->code|c->code)&C_GUARD) || focal<32) return 0;
    s32 dx1=b->sx-a->sx,dy1=b->sy-a->sy,dx2=c->sx-a->sx,dy2=c->sy-a->sy;
    s32 area=dx1*dy2-dx2*dy1;if(area<0)area=-area;
    int edge=__builtin_abs(dx1)+__builtin_abs(dy1),other=__builtin_abs(dx2)+__builtin_abs(dy2);
    if(other>edge)edge=other;
    other=__builtin_abs(c->sx-b->sx)+__builtin_abs(c->sy-b->sy);if(other>edge)edge=other;
    if(area<edge*8) return 0; // sub-half-pixel slivers retain full ray/depth clipping
    int depth=a->cz;if(b->cz>depth)depth=b->cz;if(c->cz>depth)depth=c->cz;
    int margin=5+(depth>>7); // >= ceil(depth/(4*focal))+4 for focal>=32
    s32 n=(p->x<0?-p->x:p->x)+(p->y<0?-p->y:p->y)+(p->z<0?-p->z:p->z);
    long long limit=p->d-(long long)n*margin;
    const TVert *v[3]={a,b,c};
    for (int i=0;i<3;i++) if ((long long)p->x*v[i]->cx+(long long)p->y*v[i]->cy+(long long)p->z*v[i]->cz>=limit) return 0;
    return 1;
}

ROM_THUMB static void mesh_draw_rows(SV *a,SV *b,SV *c,const u16 *cm,const Mat *m,int ti,int first,int end) {
    mesh_row_lo=first;mesh_row_hi=end;decal_run_n=0;
    packed_decode_source=0;
    draw_tri(a,b,c,cm,m);
    if (decal_first<decal_end && (m->mode==M_TEX || m->mode==M_FLAT)) decal_face_runs(ti);
}

ROM_THUMB static int mesh_add_face(int i,int y,int left,int right,u32 *added) {
    const DTri *d=&dtri[i];const VehTri *t=&dtris[d->mi][d->ti];int vb=dvb[d->mi],lo=left,hi=right;
    const TVert *A=&dtv[vb+t->a],*B=&dtv[vb+t->b],*C=&dtv[vb+t->c];
    if (!((A->code|B->code|C->code)&C_GUARD)) {
        if (((A->sy+7)>>4)<=y && ((B->sy+7)>>4)<=y && ((C->sy+7)>>4)<=y) return -1;
        if (((A->sy+7)>>4)>y && ((B->sy+7)>>4)>y && ((C->sy+7)>>4)>y) return 0;
    }
    u32 face[4]={0,0,0,0};mesh_raster_bits(A,B,C,y,face);
    if (!(face[0]|face[1]|face[2]|face[3])) return 0;
    if (!(mesh_row_front[i>>5]&(1u<<(i&31))) && !mesh_front_span(A,B,C,&mesh_row_plane,y,&lo,&hi)) return 0;
    for (int x=lo;x<hi;x++) added[x>>5]|=face[x>>5]&(1u<<(x&31));
    return 1;
}

// Refraction owns this bitmap only after a camouflaged billboard submits it.
// Until then prepare each actual source face once, draw the world face once,
// and restore only our temporary coverage bits before clearing the bitmap.
ROM_THUMB static void mesh_stencil_span(const SV *a,const SV *b,const SV *c,int i,int left,int right,int y0,int y1,int *dirty,int cy0,int cy1) {
    MeshSpan s;if(!mesh_prepare_span(a,b,c,&s))return;
    const DTri *d=&dtri[i];const VehTri *t=&dtris[d->mi][d->ti];int vb=dvb[d->mi];
    const TVert *A=&dtv[vb+t->a],*B=&dtv[vb+t->b],*C=&dtv[vb+t->c];
    if(y0<s.start)y0=s.start;
    if(y1>s.end)y1=s.end;
    for(int y=y0;y<y1;y++){
        int lo=left,hi=right;
        if(!mesh_prepared_span(&s,y,&lo,&hi))continue;
        if(!(mesh_row_front[i>>5]&(1u<<(i&31))) && !mesh_front_span(A,B,C,&mesh_row_plane,y,&lo,&hi))continue;
        if(!*dirty){dma3_fill32(&refr[cy0],0,(u32)(cy1-cy0)*4);__asm__ volatile("" ::: "memory");*dirty=1;}
        mesh_or_span(refr[y],lo,hi);
    }
}

ROM_THUMB static void mesh_stencil_face(int i,int left,int right,int y0,int y1,int *dirty,int cy0,int cy1) {
    const DTri *d=&dtri[i];const VehTri *t=&dtris[d->mi][d->ti];int vb=dvb[d->mi];
    const TVert *A=&dtv[vb+t->a],*B=&dtv[vb+t->b],*C=&dtv[vb+t->c];
    if(!((A->code|B->code|C->code)&C_GUARD)){
        SV a={A->sx,A->sy,0,0},b={B->sx,B->sy,0,0},c={C->sx,C->sy,0,0};
        mesh_stencil_span(&a,&b,&c,i,left,right,y0,y1,dirty,cy0,cy1);
    }else{
        SV s[9];int n=mesh_clip_face(A,B,C,s);
        for(int k=1;k+1<n;k++)mesh_stencil_span(&s[0],&s[k],&s[k+1],i,left,right,y0,y1,dirty,cy0,cy1);
    }
}

ROM_ARM static int mesh_packed_front_test(s32 cz,int lo,int hi,int ry0,int ry1) {
    long long f00=(long long)mesh_row_plane.d*2*focal-cz*mesh_ray(&mesh_row_plane,lo,ry0)-1;
    long long sx=-2*(long long)cz*mesh_row_plane.x;
    long long sy=2*(long long)cz*mesh_row_plane.y;
    long long f10=f00+sx*(hi-1-lo);
    long long dy_off=sy*(ry1-1-ry0);
    long long f01=f00+dy_off,f11=f10+dy_off;
    if (f00<0 && f10<0 && f01<0 && f11<0) return -1;
    if (f00>=0 && f10>=0 && f01>=0 && f11>=0) return 1;
    return 0;
}

ROM_THUMB static void mesh_packed_stencil(const Billboard *b,s32 cz,int x0,int x1,int y0,int y1,int bx0,int bx1,int by0,int by1,int *dirty,int cy0,int cy1) {
    int lo=bx0>x0?bx0:x0,hi=bx1<x1?bx1:x1,ry0=by0>y0?by0:y0,ry1=by1<y1?by1:y1;
    if (lo>=hi || ry0>=ry1) return;
    int side=mesh_packed_front_test(cz,lo,hi,ry0,ry1);
    if (side<0) return;
    if (!*dirty) { dma3_fill32(&refr[cy0],0,(u32)(cy1-cy0)*4); __asm__ volatile("" ::: "memory"); *dirty=1; }
    if (side>0) {
        PackedProjection temporary;const PackedProjection *p=packed_project_get(b,cz,&temporary);
        const volatile u32 *first_row=packed_opaque_row(b,p,ry0,bx0,bx1);
        if (first_row) {
            int w0=lo>>5,w1=(hi-1)>>5;
            u32 clip[4];
            for(int w=w0;w<=w1;w++) {
                int l=lo>w*32?lo:w*32,h=hi<(w+1)*32?hi:(w+1)*32;
                clip[w]=(~0u<<(l&31))&(~0u>>(31-((h-1)&31)));
            }
            for(int y=ry0;y<ry1;y++,first_row+=4) {
                for(int w=w0;w<=w1;w++) refr[y][w]|=first_row[w]&clip[w];
            }
            return;
        }
    }
    for(int y=ry0;y<ry1;y++) mesh_packed_row(b,cz,y,x0,x1,refr[y]);
}

ROM_THUMB static void mesh_world_stencil(SV *a,SV *b,SV *c,const u16 *cm,const Mat *m,int ti,int x0,int x1,int y0,int y1,u32 pbox_mask) {
    int dirty=0;
    if (pbox_mask) {
        while (pbox_mask) {
            int k=__builtin_ctz(pbox_mask); pbox_mask&=pbox_mask-1;
            const PackedBox *pb=&mesh_pbox[k];
            int i=pb->bb;
            mesh_packed_stencil(&bbs[i],bb_cz[i],x0,x1,y0,y1,pb->x0,pb->x1,pb->y0,pb->y1,&dirty,y0,y1);
        }
    } else {
        for(int word=0;word<2;word++){
            u32 bits=mesh_packed_candidates[word];
            while(bits){int bit=__builtin_ctz(bits),i=word*32+bit;bits&=bits-1;int bounds[4];mesh_packed_bounds(&bbs[i],bb_cz[i],bounds);
                mesh_packed_stencil(&bbs[i],bb_cz[i],x0,x1,y0,y1,bounds[0],bounds[1],bounds[2],bounds[3],&dirty,y0,y1);}
        }
    }
    int nwords=(mesh_binned+31)>>5;
    for(int word=0;word<nwords;word++){
        u32 bits=mesh_row_candidates[word];
        while(bits){int bit=__builtin_ctz(bits);bits&=bits-1;mesh_stencil_face(word*32+bit,x0,x1,y0,y1,&dirty,y0,y1);}
    }
    if (!dirty) {
        mesh_rows_active=1;mesh_draw_rows(a,b,c,cm,m,ti,0,VIEW_H);mesh_rows_active=0;
        mesh_row_lo=0;mesh_row_hi=VIEW_H;
        return;
    }
    u32 nrows=(u32)(y1-y0), any_bit=0;
    for(int y=y0;y<y1;y++)for(int k=0;k<4;k++){u32 d=refr[y][k]&~cov[y][k];refr[y][k]=d;cov[y][k]|=d;any_bit|=d;}
    mesh_rows_active=1;mesh_draw_rows(a,b,c,cm,m,ti,0,VIEW_H);mesh_rows_active=0;
    if (any_bit) for(int y=y0;y<y1;y++)for(int k=0;k<4;k++)cov[y][k]&=~refr[y][k];
    __asm__ volatile("" ::: "memory");dma3_fill32(&refr[y0],0,nrows*4);__asm__ volatile("" ::: "memory");
    mesh_row_lo=0;mesh_row_hi=VIEW_H;
}

ROM_THUMB static int mesh_world_rows(SV *a,SV *b,SV *c,const u16 *cm,const Mat *m,int ti,int bk,int x0,int x1,int y0,int y1) {
    const s16 *w=&r_tris[ti*10];const TVert *wa=&tv[w[0]],*wb=&tv[w[1]],*wc=&tv[w[2]];
    s32 max_cz=wa->cz;if (wb->cz>max_cz) max_cz=wb->cz;if (wc->cz>max_cz) max_cz=wc->cz;
    if (max_cz<=mesh_frame_min_cz) return 0;
    int any=0,plane_ok=0,cand_cleared=0,mask_y0=y1,mask_y1=y0;
    u32 pbox_mask=0;
    mesh_packed_candidates[0]=mesh_packed_candidates[1]=0;
    if (mesh_npbox<=MAX_PBOX) {
        for (int k=0;k<mesh_npbox;k++) {
            const PackedBox *pb=&mesh_pbox[k];
            if (pb->bk<bk || pb->x0>=x1 || pb->x1<=x0 || pb->y0>=y1 || pb->y1<=y0) continue;
            int i=pb->bb;
            if (max_cz<=bb_cz[i]) continue;
            mesh_packed_candidates[i>>5]|=1u<<(i&31);
            pbox_mask|=1u<<k; any=1;
            if (pb->y0<mask_y0) mask_y0=pb->y0;
            if (pb->y1>mask_y1) mask_y1=pb->y1;
        }
    } else {
        for (int word=0;word<2;word++) {
            u32 bits=mesh_packed_binned[word];
            while (bits) {
                int bit=__builtin_ctz(bits),i=word*32+bit;bits&=bits-1;
                if (max_cz<=bb_cz[i]) continue;
                int packed_bucket=(bb_cz[i]>>5)-bbs[i].zbias;
                if (packed_bucket<bk) continue;
                int bounds[4];mesh_packed_bounds(&bbs[i],bb_cz[i],bounds);
                if (bounds[0]>=x1 || bounds[1]<=x0 || bounds[2]>=y1 || bounds[3]<=y0) continue;
                mesh_packed_candidates[word]|=1u<<bit;any=1;
                if (bounds[2]<mask_y0) mask_y0=bounds[2];
                if (bounds[3]>mask_y1) mask_y1=bounds[3];
            }
        }
    }
    for (int first=0;first<mesh_binned;) {
        const MeshInstanceBounds *instance=&mesh_instance_bounds[dtri[first].mi];
        int end=instance->end;
        if (instance->x1<=x0 || instance->x0>=x1 || instance->y1<=y0 || instance->y0>=y1) {
            first=end;continue;
        }
        for (int i=first;i<end;i++) {
            const DTri *d=&dtri[i];if (d->bk<bk) continue;
            const VehTri *t=&dtris[d->mi][d->ti];int vb=dvb[d->mi];
            const TVert *v[3]={&dtv[vb+t->a],&dtv[vb+t->b],&dtv[vb+t->c]};
            if (max_cz<=v[0]->cz && max_cz<=v[1]->cz && max_cz<=v[2]->cz) continue;
            int bounds[4];mesh_tri_bounds(i,bounds);
            if (bounds[1]<=x0 || bounds[0]>=x1 || bounds[3]<=y0 || bounds[2]>=y1) continue;
            if (!plane_ok) {
                if (rect_covered(x0,x1,y0,y1)) {decal_run_n=0;return 1;}
                if (!mesh_plane(wa,wb,wc,&mesh_row_plane)) return 0;
                plane_ok=1;
            }
            if (!cand_cleared) {
                for (int w_i=0;w_i<(mesh_binned+31)>>5;w_i++) mesh_row_candidates[w_i]=mesh_row_front[w_i]=0;
                cand_cleared=1;
            }
            if (bounds[2]<mask_y0)mask_y0=bounds[2];
            if (bounds[3]>mask_y1)mask_y1=bounds[3];
            mesh_row_candidates[i>>5]|=1u<<(i&31);any=1;
            if (mesh_all_front(v[0],v[1],v[2],&mesh_row_plane)) mesh_row_front[i>>5]|=1u<<(i&31);
        }
        first=end;
    }
    if (!any) return 0;
    if (!plane_ok) {
        if (rect_covered(x0,x1,y0,y1)) {decal_run_n=0;return 1;}
        if (!mesh_plane(wa,wb,wc,&mesh_row_plane)) return 0;
    }
    if (!cand_cleared && mesh_binned) {
        for (int w_i=0;w_i<(mesh_binned+31)>>5;w_i++) mesh_row_candidates[w_i]=mesh_row_front[w_i]=0;
    }
    if (mask_y0<y0) mask_y0=y0;
    if (mask_y1>y1) mask_y1=y1;
    if(refr_y1<=refr_y0){mesh_world_stencil(a,b,c,cm,m,ti,x0,x1,mask_y0,mask_y1,pbox_mask);return 1;}
    mesh_rows_active=1;
    if (y0<mask_y0) mesh_draw_rows(a,b,c,cm,m,ti,y0,mask_y0);
    for (int y=mask_y0;y<mask_y1;y++) {
        u32 added[4]={0,0,0,0};
        for (int word=0;word<2;word++) {
            u32 bits=mesh_packed_candidates[word];
            while (bits) {int bit=__builtin_ctz(bits),i=word*32+bit;bits&=bits-1;mesh_packed_row(&bbs[i],bb_cz[i],y,x0,x1,added);}
        }
        for (int word=0;word<(mesh_binned+31)/32;word++) {
            u32 bits=mesh_row_candidates[word];
            while (bits) {
                int bit=__builtin_ctz(bits);bits&=bits-1;
                if(mesh_add_face(word*32+bit,y,x0,x1,added)<0) mesh_row_candidates[word]&=~(1u<<bit);
            }
        }
        for (int k=0;k<4;k++) {added[k]&=~cov[y][k];cov[y][k]|=added[k];}
        mesh_draw_rows(a,b,c,cm,m,ti,y,y+1);
        for (int k=0;k<4;k++) cov[y][k]&=~added[k];
    }
    if (mask_y1<y1) mesh_draw_rows(a,b,c,cm,m,ti,mask_y1,y1);
    mesh_row_lo=0;mesh_row_hi=VIEW_H;mesh_rows_active=0;
    return 1;
}

// One billboard row of a camouflaged actor or an overlay (ROM: rare, and IWRAM
// is kept for the stack). 1..4: active camo, the sprite keeps mode-1 of every
// 4 pixels (2x2 ordered dither) and marks the rest for refract_pass (1 = full
// camo, 4 = nearly revealed); 5: one sprite pixel in 4 only, the others left
// to whatever is behind (a subtle overlay).
__attribute__((noinline)) static void refract_row(u32 mode, s32 y, s32 x0, s32 x1, s32 u, s32 du, const u8 *src, const u16 *cm, const u8 *rm, u32 team, u16 *d) {
    static const u8 order[4] = { 0, 2, 3, 1 };
    u32 *cw = cov[y], *rw = refr[y];
    u32 overlay = mode >= 5;
    u32 keep = overlay ? mode - 4 : mode - 1;
    for (s32 x = x0; x < x1; x++, u += du, d++) {
        u32 bit = 1u << (x & 31);
        if (cw[x >> 5] & bit) continue;
        u32 tx = src[u >> 16];
        if (!tx) continue;
        if (order[(x & 1) | ((y & 1) << 1)] < keep) { tx = tx < 4 ? tx + team : rm[tx]; *d = cm[tx]; cw[x >> 5] |= bit; }
        else if (!overlay) rw[x >> 5] |= bit;
    }
    if (!overlay) {
        if (y < refr_y0) refr_y0 = y;
        if (y >= refr_y1) refr_y1 = y + 1;
    }
}

// The compact far sprites bypass the team-key and impostor formats. This
// small path stays in ROM: far sprites cover few pixels, preserving IWRAM
// for the normal billboard loop and the guarded stack.
ROM_THUMB static void draw_rotated_packed(const Billboard *b,const PackedProjection *p) {
    int bounds[4];packed_rot_bounds(p,(s16)(b->frame_x|((u16)b->frame_y<<8)),bounds);
    int x0=bounds[0],x1=bounds[1],y0=bounds[2],y1=bounds[3];
    if(x0<0)x0=0;
    if(x1>VIEW_W)x1=VIEW_W;
    if(y0<0)y0=0;
    if(y1>VIEW_H)y1=VIEW_H;
    if(x0>=x1 || y0>=y1 || rect_covered(x0,x1,y0,y1))return;
    const u8 *pixels=packed_pixels(b);if(!pixels)return;
    for(int y=y0;y<y1;y++) {
        s32 u,v,du,dv;packed_rot_uv(b,p,x0,y,&u,&v,&du,&dv);
        for(int x=x0;x<x1;x++,u+=du,v+=dv) {
            u32 bit=1u<<(x&31);if(cov[y][x>>5]&bit)continue;
            int colour=packed_rot_texel(b,pixels,u,v);if(!colour)continue;
            u32 index=b->rows[colour];fb[y*FB_STRIDE+x]=index|(index<<8);cov[y][x>>5]|=bit;
        }
    }
}

typedef struct { s32 x0, x1, u0, du; int fw, flip, row_off; const u8 *pixels, *remap; u32 *cw; u16 *dst; } PackedRow;
IWRAM_CODE __attribute__((optimize("O2"), noinline)) static void packed_row_draw(const PackedRow *r) {
    s32 x = r->x0, x1 = r->x1, u = r->u0, du = r->du;
    int fw = r->fw, flip = r->flip, row_off = r->row_off;
    const u8 *pixels = r->pixels, *remap = r->remap;
    u32 *cw = r->cw; u16 *dst = r->dst;
    while (x < x1) {
        int w = x >> 5;
        u32 cv = cw[w];
        int lim = (w + 1) << 5;
        if (lim > x1) lim = x1;
        if (cv == ~0u) { u += du * (lim - x); x = lim; continue; }
        u32 claimed = 0;
        for (; x < lim; x++, u += du) {
            u32 bit = 1u << (x & 31);
            if (cv & bit) continue;
            int xx = u >> 16; if (flip) xx = fw - 1 - xx;
            int at = row_off + xx;
            int colour = (pixels[at >> 1] >> ((at & 1) << 2)) & 15;
            if (!colour) continue;
            u32 index = remap[colour];
            dst[x] = (u16)(index | (index << 8));
            claimed |= bit;
        }
        if (claimed) cw[w] = cv | claimed;
    }
}

ROM_THUMB static void draw_packed_billboard(const Billboard *b, s32 cz) {
    PackedProjection temporary;const PackedProjection *p=packed_project_get(b,cz,&temporary);
    if(b->bright&4){draw_rotated_packed(b,p);return;}
    s32 x0=p->x0,x1=p->x1,y0=p->y0,y1=p->y1;
    if (x1 <= 0 || x0 >= VIEW_W || y1 <= 0 || y0 >= VIEW_H || x0 >= x1 || y0 >= y1) return;
    s32 du=p->du,dv=p->dv;
    s32 u0 = 0, v0 = 0;
    if (x0 < 0) { u0 = -x0 * du; x0 = 0; }
    if (y0 < 0) { v0 = -y0 * dv; y0 = 0; }
    if (x1 > VIEW_W) x1 = VIEW_W;
    if (y1 > VIEW_H) y1 = VIEW_H;
    if (rect_covered(x0, x1, y0, y1)) return;
    const u8 *pixels=packed_pixels(b);if(!pixels)return;
    const u8 *remap = b->rows;
    int fw = b->fw, flip = b->bright & 64;
    s32 v = v0;
    if (!(b->bright & 2)) {
        PackedRow pr = { x0, x1, u0, du, fw, flip, 0, pixels, remap, 0, 0 };
        for (int y = y0; y < y1; y++, v += dv) {
            pr.row_off = (v >> 16) * fw;
            pr.cw = cov[y];
            pr.dst = fb + y * FB_STRIDE;
            packed_row_draw(&pr);
        }
        return;
    }
    for (int y = y0; y < y1; y++, v += dv) {
        u32 *cw = cov[y];
        u16 *dst = fb + y * FB_STRIDE;
        int row_off = (v >> 16) * fw;
        s32 u = u0;
        for (int x = x0; x < x1; x++, u += du) {
            u32 bit = 1u << (x & 31);
            if (cw[x >> 5] & bit) continue;
            int coverage = (((x ^ y) & 1) << 3) | ((y & 1) << 2) | ((x ^ y) & 2) | ((y & 2) >> 1);
            if (coverage >= b->refract) continue;
            int xx = u >> 16; if (flip) xx = fw - 1 - xx;
            int at = row_off + xx;
            int colour = (pixels[at >> 1] >> ((at & 1) * 4)) & 15;
            if (!colour) continue;
            u32 index = remap[(((coverage+7)&15)<b->frame_x) ? colour+16 : colour];
            index = spr_remap[index];
            dst[x] = index | (index << 8);
            cw[x >> 5] |= bit;
        }
    }
}

typedef struct {
    s32 x0,x1,u,du;
    const u8 *src,*remap;
    const u16 *shade;
    u32 *coverage;
    u16 *dst;
    u32 team;
} BillboardRow;

IWRAM_CODE static void billboard_row(const BillboardRow *r) {
    s32 u=r->u;u16 *d=r->dst;u32 *cw=r->coverage;
    const u8 *src=r->src,*rm=r->remap;const u16 *cm=r->shade;
    for (s32 x=r->x0; x<r->x1; x++,u+=r->du,d++) {
        u32 bit=1u<<(x&31);
        if (cw[x>>5]&bit) continue;
        u32 tx=src[u>>16];if (!tx) continue;
        tx=tx<4 ? tx+r->team : rm[tx];
        *d=cm[tx];cw[x>>5]|=bit;
    }
}

// Reuse the field glow queue. Save only runs not owned by a nearer opaque
// surface; do not claim them, so the actual scene behind supplies the light's
// destination. Preflight the entire sprite before storing anything: a full
// queue falls back to the ordinary bright source core, never half an effect.
ROM_THUMB static int queue_mortar_core(const Billboard *b,int x0,int x1,int y0,int y1,int u0,int v0,int du,int dv) {
    if (!map_cur.mortar_glow_lut || nglow_t>=MAXGLOW_TRIS) return 0;
    int need=0;
    for (int y=y0;y<y1;y++) {
        const u32 *cw=cov[y];
        for (int x=x0;x<x1;) {
            while (x<x1 && (cw[x>>5]&(1u<<(x&31)))) x++;
            if (x>=x1) break;
            if (++need>MAXGLOW_RUNS-nglow_r) return 0;
            while (x<x1 && !(cw[x>>5]&(1u<<(x&31)))) x++;
        }
    }
    if (!need) return 1;
    int t=nglow_t++;s32 *g=glow_g[t];
    g[0]=u0-x0*du;g[1]=v0;g[2]=du;g[3]=dv;
    g[4]=b->frame_y*8+b->frame_x-2;g[5]=0;glow_y0[t]=y0;
    for (int y=y0;y<y1;y++) {
        const u32 *cw=cov[y];
        for (int x=x0;x<x1;) {
            while (x<x1 && (cw[x>>5]&(1u<<(x&31)))) x++;
            if (x>=x1) break;
            int first=x;
            while (x<x1 && !(cw[x>>5]&(1u<<(x&31)))) x++;
            glow_runs[nglow_r]=first|((x-first)<<8)|((y-y0)<<16);
            glow_rt[nglow_r++]=t|128;
        }
    }
    return 1;
}

ROM_THUMB static void draw_billboard_pixels(const Billboard *b, s32 cz) {
    if (b->bright & 128) { draw_packed_billboard(b, cz); return; }
    s32 rx = b->x - cam.x, ry = b->y - cam.y, rz = b->z - cam.z;
    s32 cx = (rx * cs - rz * sn) >> 14;
    u32 r = recip(cz);
    s32 sx = CENTER_X16 + (s32)(((long long)cx * focal * 16 * r) >> 24);
    s32 sy_feet = CENTER_Y16 + pitch_q4 - (s32)(((long long)ry * focal * 16 * r) >> 24);
    s32 hw = (s32)(((long long)b->w * focal * 8 * r) >> 24);       // half width Q4
    s32 hh = (s32)(((long long)b->h * focal * 16 * r) >> 24);      // height Q4
    if (hw < 4 || hh < 4) return;
    s32 x0 = (sx - hw + 8) >> 4, x1 = (sx + hw + 8) >> 4;
    s32 y0 = (sy_feet - hh + 8) >> 4, y1 = (sy_feet + 8) >> 4;
    if (x1 <= 0 || x0 >= VIEW_W || y1 <= 0 || y0 >= VIEW_H || x0 >= x1 || y0 >= y1) return;
    s32 du = (s32)(((long long)(b->fw << 16) * recip(x1 - x0)) >> 24), dv = (s32)(((long long)(b->fh << 16) * recip(y1 - y0)) >> 24);
    if (!du) return;
    s32 u0 = 0, v0 = 0;
    if (x0 < 0) { u0 = -x0 * du; x0 = 0; }
    if (y0 < 0) { v0 = -y0 * dv; y0 = 0; }
    if (x1 > VIEW_W) x1 = VIEW_W;
    if (y1 > VIEW_H) y1 = VIEW_H;
    if (rect_covered(x0, x1, y0, y1)) return;
    int source_cell=b->frame_y*8+b->frame_x;
    if (b->sheet==spr_vehicle_fx && source_cell>=2 && source_cell<6 &&
        queue_mortar_core(b,x0,x1,y0,y1,u0,v0,du,dv)) return;
    int player_rows = b->bright & 32;
    s32 light = (b->bright & ~(32 | 64)) ? 15 : 13 - (cz >> 10);
    if (light < 2) light = 2;
    const u16 *cm = &cmap[light << 8];
    const u8 *rm = b->rows && !player_rows ? imp_remap : spr_remap;
    const u8 *base = player_rows ? b->sheet : b->sheet + b->frame_y * b->fh * b->sheet_w + b->frame_x * b->fw;
    const u8 *player_ref = 0;
    u32 player_span = 0;
    if (player_rows) {
#if SPR_PLAYER_ROW_REF_BYTES == 3
        extern const unsigned char spr_player_row_refs[];
#else
        extern const unsigned int spr_player_row_refs[];
#endif
        const u32 *frame = (const u32 *)b->rows + (b->frame_y * 8 + b->frame_x) * 2;
        player_ref = (const u8 *)spr_player_row_refs + frame[0]*SPR_PLAYER_ROW_REF_BYTES;
        player_span = frame[1];
    }
    u32 team = 16 + b->team * 4 - 1;
    s32 v = v0;
    // Cooked per-row opaque column spans (impostors): pixels per texel in Q16.
    u32 ppt = b->rows ? (u32)(0xFFFFFFFFu / (u32)du) : 0;
    s32 xl = x0, xr = x1;
    for (s32 y = y0; y < y1; y++, v += dv) {
        const u8 *src = base + (v >> 16) * b->sheet_w;
        const u8 *rr = b->rows ? &b->rows[(v >> 16) * 2] : 0;
        if (player_rows) {
            int row = v >> 16, top = player_span & 255;
            if (row < top || row >= (player_span >> 8)) continue;
            const u8 *reference=player_ref+(row-top)*SPR_PLAYER_ROW_REF_BYTES;
#if SPR_PLAYER_ROW_REF_BYTES == 3
            u32 offset=reference[0]|((u32)reference[1]<<8)|((u32)reference[2]<<16);
#else
            u32 offset=*(const u32 *)reference;
#endif
            rr = b->sheet + offset;
            src = rr + 2 - rr[0];
        }
        s32 u = u0;
        if (ppt) {                                     // skip the transparent margins of this row
            if (rr[0] >= rr[1]) continue;
            s32 a = (s32)(((long long)(((s32)rr[0] << 16) - u0) * ppt) >> 32), e = (s32)(((long long)(((s32)rr[1] << 16) - u0) * ppt) >> 32) + 2;
            x0 = xl + (a > 0 ? a : 0); x1 = xl + e;
            if (x1 > xr) x1 = xr;
            u = u0 + (x0 - xl) * du;
            // Exact bounds for trimmed dictionary rows; the conservative span
            // estimate above intentionally covers up to two extra screen pixels.
            if (player_rows) {
                while (x0 < x1 && (u >> 16) < rr[0]) { x0++; u += du; }
                while (x1 > x0 && ((u0 + (x1 - 1 - xl) * du) >> 16) >= rr[1]) x1--;
            }
        }
        u16 *d = fb + y * FB_STRIDE + x0;
        u32 *cw = cov[y];
        if (b->refract) { refract_row(b->refract, y, x0, x1, u, du, src, cm, rm, team, d); continue; }
        BillboardRow row={x0,x1,u,du,src,rm,cm,cw,d,team};
        billboard_row(&row);
    }
}

// Average-depth triangle buckets are only a draw-order approximation. An
// oblique wall can average behind an actor although part of that wall is in
// front. Clip its actual visible geometry to the actor's constant-depth sprite
// plane and mask those pixels before the ordinary billboard loop. This uses
// the run scratch only between triangle draws, with no persistent depth buffer.
#define actor_mask ((u32 (*)[4])runs)
_Static_assert(VIEW_MAX_H * 4 * sizeof(u32) <= MAXRUNS * sizeof(u32), "actor mask fits transient run scratch");

ROM_ARM static int actor_clip_depth(const CV *in, int n, CV *out, s32 z, int front) {
    int count = 0;
    for (int i = 0; i < n; i++) {
        const CV *a = &in[i], *b = &in[i + 1 < n ? i + 1 : 0];
        s32 da = front ? a->cz - z : z - a->cz, db = front ? b->cz - z : z - b->cz;
        if (da >= 0) out[count++] = *a;
        if ((da >= 0) != (db >= 0)) {
            // Canonical (pos -> neg) ordering keeps opposite walks of any shared
            // edge bit-identical without 64-bit software division.
            const CV *pos = da >= 0 ? a : b, *neg = da >= 0 ? b : a;
            s32 dp = da >= 0 ? da : db, dn = da >= 0 ? db : da;
            s32 tq = (s32)frac_q((u32)dp, (u32)(dp - dn), 15);
            CV *p = &out[count++];
            p->cx = pos->cx + (s32)(((long long)(neg->cx - pos->cx) * tq) >> 15);
            p->cy = pos->cy + (s32)(((long long)(neg->cy - pos->cy) * tq) >> 15);
            p->cz = z; p->u = p->v = 0;
        }
    }
    return count;
}

ROM_ARM static void actor_mask_polygon(const SV *p, int n, int x0, int x1, int y0, int y1) {
    s32 low = p[0].y, high = low;
    for (int i = 1; i < n; i++) { if (p[i].y < low) low = p[i].y; if (p[i].y > high) high = p[i].y; }
    int top = (low + 7) >> 4, bottom = (high + 7) >> 4;
    if (top < y0) top = y0;
    if (bottom > y1) bottom = y1;
    if (top >= bottom) return;
    for (int y = top; y < bottom; y++) {
        s32 yc = y * 16 + 8, left = 0x7FFFFFFF, right = -0x7FFFFFFF;
        for (int i = 0; i < n; i++) {
            const SV *a = &p[i], *b = &p[i + 1 < n ? i + 1 : 0];
            if ((yc >= a->y && yc < b->y) || (yc >= b->y && yc < a->y)) {
                // Order top -> bottom so shared edges produce identical crossings in 32-bit.
                if (a->y > b->y) { const SV *t = a; a = b; b = t; }
                s32 dy = b->y - a->y;
                s32 tq = (s32)frac_q((u32)(yc - a->y), (u32)dy, 15);
                s32 xq4 = a->x + (s32)(((long long)(b->x - a->x) * tq) >> 15);
                s32 x = (xq4 + 7) >> 4;
                if (x < left) left = x;
                if (x > right) right = x;
            }
        }
        if (left >= right) continue;
        int start = left, end = right;
        if (start < x0) start = x0;
        if (end > x1) end = x1;
        while (start < end) {
            int hi = (start | 31) + 1; if (hi > end) hi = end;
            int width = hi - start;
            u32 bits = width == 32 ? 0xFFFFFFFFu : ((1u << width) - 1) << (start & 31);
            actor_mask[y][start >> 5] |= bits; start = hi;
        }
    }
}

ROM_THUMB static int actor_world_mask(const Billboard *b, s32 cz, int bk) {
    s32 rx=b->x-cam.x,ry=b->y-cam.y,rz=b->z-cam.z;
    s32 cx=(rx*cs-rz*sn)>>14;u32 r=recip(cz);
    s32 sx=CENTER_X16+(s32)(((long long)cx*focal*16*r)>>24);
    s32 sy=CENTER_Y16+pitch_q4-(s32)(((long long)ry*focal*16*r)>>24);
    s32 hw=(s32)(((long long)b->w*focal*8*r)>>24),hh=(s32)(((long long)b->h*focal*16*r)>>24);
    int x0=(sx-hw+8)>>4,x1=(sx+hw+8)>>4,y0=(sy-hh+8)>>4,y1=(sy+8)>>4;
    if (x0<0) x0=0;
    if (x1>VIEW_W) x1=VIEW_W;
    if (y0<0) y0=0;
    if (y1>VIEW_H) y1=VIEW_H;
    if (x0>=x1 || y0>=y1 || rect_covered(x0,x1,y0,y1)) return -1;
    int end_bk = ((cz + max_tri_zspan) >> 5) + 2;
    if (end_bk >= NBUCKETS) end_bk = NBUCKETS - 1;
    int any_poly = 0;
    CV a[6],q[6];SV screen[6];
    for (int b_idx = bk; b_idx <= end_bk; b_idx++) {
        for (s16 it = bucket_head[b_idx]; it >= 0; it = item_next[it]) {
            u16 ref = item_ref[it];
            if ((ref & 0xC000) || ref >= WORLD_TRIS) continue;
            const s16 *w=&world_tris[ref*10];const Mat *m=&mats[w[3]&0x3FF];
            if (m->mode!=M_TEX && m->mode!=M_FLAT) continue;
            const TVert *v[3]={&tv[w[0]],&tv[w[1]],&tv[w[2]]};
            if ((v[0]->cz>=cz && v[1]->cz>=cz && v[2]->cz>=cz) ||
                (v[0]->cz<NEAR && v[1]->cz<NEAR && v[2]->cz<NEAR)) continue;
            if (!((v[0]->code|v[1]->code|v[2]->code)&C_GUARD)) {
                int lo=v[0]->sx,hi=lo,ly=v[0]->sy,hy=ly;
                for (int k=1;k<3;k++) {
                    if (v[k]->sx<lo) lo=v[k]->sx;
                    if (v[k]->sx>hi) hi=v[k]->sx;
                    if (v[k]->sy<ly) ly=v[k]->sy;
                    if (v[k]->sy>hy) hy=v[k]->sy;
                }
                if (((hi+7)>>4)<=x0 || ((lo+7)>>4)>=x1 || ((hy+7)>>4)<=y0 || ((ly+7)>>4)>=y1) continue;
            }
            for (int k=0;k<3;k++) a[k]=(CV){v[k]->cx,v[k]->cy,v[k]->cz,0,0};
            int n=actor_clip_depth(a,3,q,NEAR,1);
            if (n<3) continue;
            n=actor_clip_depth(q,n,a,cz-1,0);if (n<3) continue;
            if (!any_poly) {
                packed_decode_source=0;
                dma3_fill32(actor_mask,0,VIEW_H*4);
                any_poly=1;
            }
            for (int k=0;k<n;k++) project(&a[k],&screen[k]);
            actor_mask_polygon(screen,n,x0,x1,y0,y1);
        }
    }
    if (!any_poly) return 0;
    int changed=0;
    for (int y=y0;y<y1;y++) for (int k=x0>>5;k<=(x1-1)>>5;k++) {
        u32 bits=actor_mask[y][k]&~cov[y][k];actor_mask[y][k]=bits;
        cov[y][k]|=bits;changed|=bits!=0;
    }
    return changed;
}

ROM_THUMB static void draw_billboard(const Billboard *b, s32 cz, int bk) {
    int source_cell=b->frame_y*8+b->frame_x;
    int mortar=b->sheet==spr_vehicle_fx && source_cell>=2 && source_cell<6;
    int flame=(b->bright&130)==130;
    int masked=0;
    if ((!(b->bright&128) && ((b->bright&(32|64)) || mortar)) || flame) {
        masked = actor_world_mask(b, cz, bk);
        if (masked < 0) return;
    }
    draw_billboard_pixels(b,cz);
    if (masked) for (int y=0;y<VIEW_H;y++) for (int k=0;k<4;k++) cov[y][k]&=~actor_mask[y][k];
}

// Active camo: each marked pixel takes the finished scene 1-3 px to its right
// (a slow ripple down the rows), times the globals tint (215, 214, 233) via the
// cooked camo_tint index map. Left to right, so the source has not been replaced yet.
extern const unsigned char camo_tint[256];   // art_data.c (tools/cook_art.py)
static void refract_pass(void) {
    static u8 phase;
    phase++;
    for (s32 y = refr_y0; y < refr_y1; y++) {
        u32 *rw = refr[y];
        u16 *d = fb + y * FB_STRIDE;
        s32 r = (y + (phase >> 2)) & 7, s = r < 2 ? 1 : r < 4 ? 2 : r < 6 ? 3 : 2;
        for (s32 x = 0; x < VIEW_W; x++)
            if (rw[x >> 5] & (1u << (x & 31))) {
                u32 p = d[x + s < VIEW_W ? x + s : VIEW_W - 1];
                d[x] = camo_tint[p & 0xFF] | (camo_tint[p >> 8] << 8);
            }
        rw[0] = rw[1] = rw[2] = rw[3] = 0;
    }
    refr_y0 = VIEW_H; refr_y1 = 0;
}

// ---------------------------------------------------------------- frame
// Sky panorama (maps with a baked sky): 616 columns = 360 degrees, which at the default
// focal is exactly one column per view pixel, so each row is one or two
// 16-bit DMA copies (the wrap) straight from ROM. Horizon row 80 sits on the
// view's horizon (row 40 + pitch). Zoomed views step through the panorama
// nearest-neighbour at 86/focal per pixel. Runs from ROM: it is DMA bound.
// Panorama row for a view row. Looking up past the panorama's top (35 deg of
// pitch shows ~20 rows above it), rows reflect back down instead of repeating
// row 0, which has clouds and smeared into vertical streaks; below the bottom
// (uniform haze) they clamp.
static inline __attribute__((always_inline)) s32 sky_row(s32 r) {
    if (r < 0) r = -1 - r;
    return r >= WORLD_SKY_H ? WORLD_SKY_H - 1 : r;
}

ROM_ARM static void sky_span_lut(u16 *dst, const u16 *src, const u16 *cols, int n) {
    u32 *d32 = (u32 *)dst;
    int pairs = n >> 1;
    for (; pairs; pairs--, cols += 2) {
        u32 p0 = src[cols[0]], p1 = src[cols[1]];
        *d32++ = p0 | (p1 << 16);
    }
    if (n & 1) *(u16 *)d32 = src[cols[0]];
}

IWRAM_CODE __attribute__((optimize("Os"))) static void sky_span_lut_masked(u16 *dst, const u16 *src, const u16 *cols, int n, const u32 *cw) {
    for (int x = 0; x < n; ) {
        u32 un = ~cw[x >> 5];
        int lim = ((x >> 5) + 1) << 5;
        if (lim > n) lim = n;
        if (!un) { x = lim; continue; }
        if (un == ~0u && !(x & 1) && !(lim & 1)) {
            u32 *d32 = (u32 *)(dst + x);
            const u16 *cp = cols + x;
            for (int pairs = (lim - x) >> 1; pairs; pairs--, cp += 2)
                *d32++ = (u32)src[cp[0]] | ((u32)src[cp[1]] << 16);
            x = lim; continue;
        }
        int i = x;
        while (un && i < lim) {
            if (!(un & 0xFF)) { un >>= 8; i += 8; continue; }
            if (!(un & 0xF))  { un >>= 4; i += 4; continue; }
            if (!(i & 1) && (un & 3) == 3 && i + 1 < lim) {
                *(u32 *)(dst + i) = (u32)src[cols[i]] | ((u32)src[cols[i + 1]] << 16);
                un >>= 2; i += 2; continue;
            }
            if (un & 1) dst[i] = src[cols[i]];
            un >>= 1; i++;
        }
        x = lim;
    }
}

ROM_ARM static void clear_sky_pano(void) {
    int vw = VIEW_W, vh = VIEW_H;
    int y0 = uncov_y0, y1 = uncov_y1;
    if (y0 >= y1) return;
    int nwords = (vw + 31) >> 5;
    u32 last_mask = (vw & 31) ? ((1u << (vw & 31)) - 1u) : ~0u;
    s32 c0 = (s32)(((u32)cam.yaw * WORLD_SKY_W) >> 16);
    s32 r0 = WORLD_SKY_HORIZON - vh / 2 - cam.pitch_px;
    if (focal == FOCAL && WORLD_SKY_W == 616) {
        s32 col = c0 - vw / 2;
        if (col < 0) col += WORLD_SKY_W;
        s32 n1 = WORLD_SKY_W - col < vw ? WORLD_SKY_W - col : vw;
        u16 sky_col[VIEW_MAX_W];
        for (int x = 0, sc = col; x < vw; x++) { sky_col[x] = (u16)sc; if (++sc >= WORLD_SKY_W) sc = 0; }
        for (int y = y0; y < y1; y++) {
            const u32 *cw = cov[y];
            if ((cw[0] & cw[1] & cw[2]) == ~0u && (nwords == 3 || (cw[3] & last_mask) == last_mask)) continue;
            s32 r = sky_row(r0 + y);
            const u16 *src = &world_sky[(world_sky_rows ? world_sky_rows[r] : r) * WORLD_SKY_W];
            u16 *d = fb + y * FB_STRIDE;
            if ((cw[0] | cw[1] | cw[2] | (nwords == 4 ? (cw[3] & last_mask) : 0)) == 0) {
                if (n1 > 0) {
                    REG_DMA3SAD = (u32)(src + col); REG_DMA3DAD = (u32)d; REG_DMA3CNT = DMA_ENABLE | (u32)n1;
                    __asm__ volatile("nop\n\tnop\n\tnop" ::: "memory");
                }
                if (n1 < vw) {
                    REG_DMA3SAD = (u32)src; REG_DMA3DAD = (u32)(d + n1); REG_DMA3CNT = DMA_ENABLE | (u32)(vw - n1);
                    __asm__ volatile("nop\n\tnop\n\tnop" ::: "memory");
                }
            } else sky_span_lut_masked(d, src, sky_col, vw, cw);
        }
        return;
    }
    u32 step = (u32)(((long long)FOCAL * WORLD_SKY_W * recip_tab[focal]) / (616 * 256));
    u32 u0 = ((u32)c0 << 16) - vw / 2 * step + ((u32)WORLD_SKY_W << 16);
    u32 limit = (u32)WORLD_SKY_W << 16;
    while (u0 >= limit) u0 -= limit;
    u16 sky_col[VIEW_MAX_W];
    for (int x = 0; x < vw; x++) { sky_col[x] = (u16)(u0 >> 16); u0 += step; if (u0 >= limit) u0 -= limit; }
    s32 prev_r = -1; const u16 *prev_d = 0;
    for (int y = y0; y < y1; y++) {
        const u32 *cw = cov[y];
        if ((cw[0] & cw[1] & cw[2]) == ~0u && (nwords == 3 || (cw[3] & last_mask) == last_mask)) continue;
        s32 r = sky_row(WORLD_SKY_HORIZON + (s32)(((y - vh / 2 - cam.pitch_px) * (s32)step) >> 16));
        u16 *d = fb + y * FB_STRIDE;
        int empty = (cw[0] | cw[1] | cw[2] | (nwords == 4 ? (cw[3] & last_mask) : 0)) == 0;
        if (empty) {
            if (r == prev_r && prev_d) {
                REG_DMA3SAD = (u32)prev_d; REG_DMA3DAD = (u32)d; REG_DMA3CNT = DMA_ENABLE | DMA_32 | (u32)(vw / 2);
                __asm__ volatile("nop\n\tnop\n\tnop" ::: "memory");
                continue;
            }
            prev_r = r; prev_d = d;
            const u16 *src = &world_sky[(world_sky_rows ? world_sky_rows[r] : r) * WORLD_SKY_W];
            sky_span_lut(d, src, sky_col, vw);
        } else {
            const u16 *src = &world_sky[(world_sky_rows ? world_sky_rows[r] : r) * WORLD_SKY_W];
            sky_span_lut_masked(d, src, sky_col, vw, cw);
        }
    }
}
// No panorama: the gradient in the sky palette range (ROM code: IWRAM is full).
static void clear_sky_grad(void) {
    int vw = VIEW_W, vh = VIEW_H;
    int nwords = (vw + 31) >> 5;
    u32 last_mask = (vw & 31) ? ((1u << (vw & 31)) - 1u) : ~0u;
    for (int y = 0; y < vh; y++) {
        const u32 *cw = cov[y];
        if ((cw[0] & cw[1] & cw[2]) == ~0u && (nwords == 3 || (cw[3] & last_mask) == last_mask)) continue;
        s32 r = (y - pitch_q4 / 16) * VIEW_MAX_H / vh;
        s32 i = 1 + (r < 0 ? 0 : (r * 14 * 1261) >> 16);
        if (i > 15) i = 15;
        u32 c16 = i | (i << 8);
        if ((cw[0] | cw[1] | cw[2] | (nwords == 4 ? (cw[3] & last_mask) : 0)) == 0) {
            u32 *d = (u32 *)(fb + y * FB_STRIDE);
            u32 c = c16 | (c16 << 16);
            int x = 0, words = vw / 2;
            for (; x + 4 <= words; x += 4) { d[0] = c; d[1] = c; d[2] = c; d[3] = c; d += 4; }
            for (; x < words; x++) *d++ = c;
        } else {
            u16 *d = fb + y * FB_STRIDE;
            for (int x = 0; x < vw; ) {
                u32 cv = cw[x >> 5];
                int lim = ((x >> 5) + 1) << 5;
                if (lim > vw) lim = vw;
                if (cv == ~0u) { x = lim; continue; }
                for (; x < lim; x++) if (!(cv & (1u << (x & 31)))) d[x] = (u16)c16;
            }
        }
    }
}

static inline void clear_sky(void) {
    if (world_sky) clear_sky_pano(); else clear_sky_grad();
}

// Clusters starting nearer than OCC_NEAR are binned and drawn first; each
// farther cluster is then skipped outright when its screen rectangle is
// already owned by nearer surfaces (canyon views hide much of the map behind
// the nearest rocks), before any of its vertices are transformed. Tris of a
// far cluster all lie beyond OCC_NEAR, so the draw order is unchanged.
#define OCC_B0 (4 * 256)
#define OCC_B1 (8 * 256)
#define OCC_B2 (14 * 256)
#define OCC_B3 (22 * 256)
#define OCC_B4 (34 * 256)
_Static_assert(MAP_MAX_CLUSTERS < 0x2000, "far_clus 3-bit band tag fits top bits");
// Shared with simulation-only path/collision scratch; render_end rebuilds this list.
extern u16 far_clus[];
static s32 cam_ex, cam_ey, cam_ez;

IWRAM_CODE __attribute__((noinline, optimize("O2"))) static int rect_covered(s32 x0, s32 x1, s32 y0, s32 y1);
IWRAM_CODE __attribute__((optimize("O2"))) static void bin_cluster(int c, int occ, int min_bk) {
    s32 ex = cam_ex, ey = cam_ey, ez = cam_ez;
    const s16 *k = &world_clusters[c * 8];
    int first = k[6], end = first + k[7];
    int planed = first < WORLD_PLANED_TRIS;
    const MapPlane *pl = planed ? &r_planes[first] : 0;
    const s16 *w = &r_tris[first * 10];
    u32 st = stamp;
    s32 uy0 = uncov_y0, uy1 = uncov_y1, ux0 = uncov_x0, ux1 = uncov_x1;
    for (int i = first; i < end; i++, w += 10) {
        if (planed) {
            s32 d = pl->nx * ex + pl->ny * ey + pl->nz * ez - pl->d;
            pl++;
            if (d <= 0) continue;
        }
        s32 v0 = w[0]; TVert *A = &tv[v0]; if (A->stamp != st) xform(A, v0);
        s32 v1 = w[1]; TVert *B = &tv[v1]; if (B->stamp != st) xform(B, v1);
        s32 v2 = w[2]; TVert *C = &tv[v2]; if (C->stamp != st) xform(C, v2);
        u32 ca = A->code, cb = B->code, cc = C->code;
        if (ca & cb & cc & (C_SL | C_SR | C_ST | C_SB | C_NEAR)) continue;
        if (!((ca | cb | cc) & C_GUARD)) {
            s32 y0 = A->sy, y1 = y0, by = B->sy, cy = C->sy;
            if (by < y0) y0 = by; else if (by > y1) y1 = by;
            if (cy < y0) y0 = cy; else if (cy > y1) y1 = cy;
            s32 py0 = (y0 + 7) >> 4, py1 = (y1 + 7) >> 4;
            if (py0 == py1) continue;
            if (occ && (py0 >= uy1 || py1 <= uy0)) continue;
            s32 x0 = A->sx, x1 = x0, bx = B->sx, cx = C->sx;
            if (bx < x0) x0 = bx; else if (bx > x1) x1 = bx;
            if (cx < x0) x0 = cx; else if (cx > x1) x1 = cx;
            s32 px0 = (x0 + 7) >> 4, px1 = (x1 + 7) >> 4;
            if (px0 == px1) continue;
            if (occ && (px0 >= ux1 || px1 <= ux0 || rect_covered(px0, px1, py0, py1))) continue;
        }
        if (nitems >= MAXITEMS) return;
        s32 az = A->cz, bz = B->cz, cz = C->cz;
        s32 bk = ((az + bz + cz) * 21846) >> 21;
        if (bk < min_bk) bk = min_bk;
        if (bk >= NBUCKETS) bk = NBUCKETS - 1;
        s32 min_cz = az;
        if (bz < min_cz) min_cz = bz;
        if (cz < min_cz) min_cz = cz;
        s32 zspan = (bk << 5) + 32 - min_cz;
        if (zspan > max_tri_zspan) max_tri_zspan = zspan;
        item_ref[nitems] = (u16)i;
        item_next[nitems] = bucket_head[bk];
        bucket_head[bk] = (s16)nitems++;
    }
}

// Cooked PVS: clusters hidden from every eye point sampled in the camera's cell.
static const unsigned int *cam_pvs;
EWRAM_BSS static unsigned int pvs_decoded[MAP_MAX_PVS_WORDS];
EWRAM_BSS static const u16 *pvs_cached_codes;
EWRAM_BSS static u16 pvs_cached_row;
ROM_THUMB static const unsigned int *pvs_row(u16 row) {
    if (!map_cur.pvs_codes) return &world_pvs[row * PVS_WORDS];
    if (pvs_cached_codes != map_cur.pvs_codes || pvs_cached_row != row) {
        const u16 *codes=&map_cur.pvs_codes[row * PVS_WORDS];
        for (int i=0;i<PVS_WORDS;i++) pvs_decoded[i]=world_pvs[codes[i]];
        pvs_cached_codes=map_cur.pvs_codes;pvs_cached_row=row;
    }
    return pvs_decoded;
}
static void set_cam_pvs(void) {
    static const unsigned int all_vis[MAP_MAX_PVS_WORDS] = { [0 ... MAP_MAX_PVS_WORDS - 1] = 0xFFFFFFFF };
    cam_pvs = all_vis;
    s32 pcx = (cam.x - PVS_X0) >> map_cur.pvs_shift, pcz = (cam.z - PVS_Z0) >> map_cur.pvs_shift;   // view cells (1-4 units)
    if (pcx >= 0 && pcz >= 0 && pcx < PVS_W && pcz < PVS_H) cam_pvs = pvs_row(world_pvs_index[pcz * PVS_W + pcx]);
}

// Vehicles: hidden when every render cluster whose bounding sphere holds the
// point is outside the camera cell's PVS (no holding cluster: drawn). The
// holding clusters are searched again only after the point moved a unit.
ROM_THUMB int render_visible8(s32 x, s32 y, s32 z, VisCache *vc) {
    s32 dx = x - vc->x, dy = y - vc->y, dz = z - vc->z;
    if (!vc->valid || dx * dx + dy * dy + dz * dz > 256 * 256) {
        vc->x = x; vc->y = y; vc->z = z; vc->valid = 1; vc->n = 0;
        const int *k = r_spheres;
        for (int c = 0; c < WORLD_CLUSTERS && vc->n < 4; c++, k += 4) {
            s32 rx = x - k[0], ry = y - k[1], rz = z - k[2], rad = k[3];
            if (rx > rad || rx < -rad || rz > rad || rz < -rad || ry > rad || ry < -rad) continue;
            if (rx * rx + ry * ry + rz * rz <= rad * rad) vc->c[vc->n++] = c;
        }
    }
    if (!vc->n) return 1;
    s32 pcx = (cam.x - PVS_X0) >> map_cur.pvs_shift, pcz = (cam.z - PVS_Z0) >> map_cur.pvs_shift;
    if (pcx < 0 || pcz < 0 || pcx >= PVS_W || pcz >= PVS_H) return 1;
    const unsigned int *pvs = pvs_row(world_pvs_index[pcz * PVS_W + pcx]);
    for (int i = 0; i < vc->n; i++) if (pvs[vc->c[i] >> 5] & (1u << (vc->c[i] & 31))) return 1;
    return 0;
}

// Foliage LOD: beyond its cooked distance an instance is one billboard (its
// impostor cell) instead of its mesh clusters. Decided once per frame here,
// from the instance centre's depth, so mesh and impostor never both draw.
EWRAM_BSS static u8 imp_far[MAP_MAX_IMPOSTORS + 1];
static void add_impostors(void) {
    for (int i = 0; i < WORLD_IMPOSTORS; i++) {
        const s16 *im = &world_impostors[i * 8];
        s32 rx = im[0] - cam.x, rz = im[2] - cam.z;
        s32 cz = (rx * sn + rz * cs) >> 14;
        imp_far[i] = cz > (s32)im[6] << 8;
        if (!imp_far[i] || !(cam_pvs[im[7] >> 5] & (1u << (im[7] & 31)))) continue;
        Billboard b = { world_imp_sheet, WORLD_IMP_SHEET_W, WORLD_IMP_W, WORLD_IMP_H, im[5], 0,
                        im[0], im[1], im[2], im[3], im[4], 0, 0, 0 };
        b.rows = &world_imp_rows[im[5] * WORLD_IMP_H * 2];
        render_billboard(&b);
    }
}

// Leaf word-by-word PVS + frustum cull: collects all visible clusters into 6 bands (0..5)
// with per-band counts so render_end skips empty bands and stops early.
IWRAM_CODE __attribute__((optimize("Os"))) static int bin_near(void) {
    s32 ex = cam_ex = cam.x, ey = cam_ey = cam.y, ez = cam_ez = cam.z;
    const unsigned int *pvs = cam_pvs;
    const int *sph = r_spheres;
    const u8 *cimp = world_cluster_imp;
    s32 f = focal, hw = VIEW_W >> 1, ckx = cull_kx, ckt = cull_kt, ckb = cull_kb;
    s32 st = sc_t, sb = sc_b, c_cs = cs, c_sn = sn;
    band_cnt[0] = band_cnt[1] = band_cnt[2] = band_cnt[3] = band_cnt[4] = band_cnt[5] = 0;
    int nclus = WORLD_CLUSTERS, nw = (nclus + 31) >> 5, nvis = 0;
    for (int w = 0; w < nw; w++) {
        u32 bits = pvs[w];
        if (!bits) continue;
        int base = w << 5;
        while (bits) {
            if (!(bits & 0xFFFF)) { bits >>= 16; base += 16; continue; }
            if (!(bits & 0xFF))   { bits >>= 8;  base += 8;  continue; }
            if (!(bits & 0xF))    { bits >>= 4;  base += 4;  continue; }
            if (!(bits & 1))      { bits >>= 1;  base++;     continue; }
            int c = base; bits >>= 1; base++;
            if (c >= nclus) break;
            u32 im = cimp[c];
            if (im != 255 && imp_far[im]) continue;
            const int *k = &sph[c * 4];
            s32 rx = k[0] - ex, rz = k[2] - ez, rad = k[3];
            s32 ccz = (rx * c_sn + rz * c_cs) >> 14;
            if (ccz + rad < NEAR || ccz - rad > FAR) continue;
            s32 ccx = (rx * c_cs - rz * c_sn) >> 14;
            s32 xw = ccz * hw, rkx = rad * ckx, xf = ccx * f;
            if (xf - xw > rkx || -xf - xw > rkx) continue;
            s32 ccy = k[1] - ey, yf = ccy * f;
            if (yf - ccz * st > rad * ckt || -yf - ccz * sb > rad * ckb) continue;
            s32 near_z = ccz - rad;
            u32 band = near_z < OCC_B0 ? 0u : near_z < OCC_B1 ? 1u : near_z < OCC_B2 ? 2u : near_z < OCC_B3 ? 3u : near_z < OCC_B4 ? 4u : 5u;
            band_cnt[band]++;
            far_clus[nvis++] = (u16)(c | (band << 13));
        }
    }
    return nvis;
}

// Shrink the active uncovered screen window [uncov_y0, uncov_y1) x [uncov_x0, uncov_x1).
ROM_THUMB static void cov_update_window(void) {
    int vw = VIEW_W;
    int nwords = (vw + 31) >> 5;
    u32 last_mask = (vw & 31) ? ((1u << (vw & 31)) - 1u) : ~0u;
    s32 y0 = uncov_y0, y1 = uncov_y1;
    while (y0 < y1) {
        const u32 *cw = cov[y0];
        if ((cw[0] & cw[1] & cw[2]) == ~0u && (nwords == 3 || (cw[3] & last_mask) == last_mask)) y0++;
        else break;
    }
    while (y1 > y0) {
        const u32 *cw = cov[y1 - 1];
        if ((cw[0] & cw[1] & cw[2]) == ~0u && (nwords == 3 || (cw[3] & last_mask) == last_mask)) y1--;
        else break;
    }
    uncov_y0 = y0; uncov_y1 = y1;
    if (y0 >= y1) { uncov_x0 = vw; uncov_x1 = 0; return; }
    u32 u0 = 0, u1 = 0, u2 = 0, u3 = 0;
    for (s32 y = y0; y < y1; y++) {
        const u32 *cw = cov[y];
        u0 |= ~cw[0]; u1 |= ~cw[1]; u2 |= ~cw[2];
        if (nwords == 4) u3 |= ~cw[3] & last_mask;
    }
    u32 uarr[4] = { u0, u1, u2, u3 };
    s32 x0 = vw, x1 = 0;
    for (int w = 0; w < nwords; w++) if (uarr[w]) {
        u32 v = uarr[w]; int bit = 0;
        if (!(v & 0xFFFF)) { v >>= 16; bit += 16; }
        if (!(v & 0xFF))   { v >>= 8;  bit += 8;  }
        if (!(v & 0xF))    { v >>= 4;  bit += 4;  }
        while (!(v & 1))   { v >>= 1;  bit++;     }
        x0 = (w << 5) + bit; break;
    }
    for (int w = nwords - 1; w >= 0; w--) if (uarr[w]) {
        u32 v = uarr[w]; int bit = 31;
        if (!(v & 0xFFFF0000u)) { v <<= 16; bit -= 16; }
        if (!(v & 0xFF000000u)) { v <<= 8;  bit -= 8;  }
        if (!(v & 0xF0000000u)) { v <<= 4;  bit -= 4;  }
        while (!(v & 0x80000000u)) { v <<= 1; bit--;   }
        x1 = (w << 5) + bit + 1; break;
    }
    if (x1 > vw) x1 = vw;
    uncov_x0 = x0; uncov_x1 = x1;
}

// Is the screen rectangle of the cluster's bounding sphere fully covered?
IWRAM_CODE __attribute__((optimize("Os"))) static int cluster_hidden(int c) {
    const int *k = &r_spheres[c * 4];
    s32 rx = k[0] - cam_ex, rz = k[2] - cam_ez, rad = k[3];
    s32 ccz = (rx * sn + rz * cs) >> 14, ccx = (rx * cs - rz * sn) >> 14, ccy = k[1] - cam_ey;
    s32 rn = (s32)recip(ccz - rad), rf = (s32)recip(ccz + rad);
    s32 f = focal;
    s32 yt = ccy + rad, yb = ccy - rad;
    s32 cy0 = (VIEW_H >> 1) + cam_pitch;
    s32 y0 = cy0 - (s32)(((long long)(yt * f) * (yt > 0 ? rn : rf)) >> 24) - 1;
    s32 y1 = cy0 - (s32)(((long long)(yb * f) * (yb < 0 ? rn : rf)) >> 24) + 2;
    if (y0 >= uncov_y1 || y1 <= uncov_y0) return 1;
    s32 xl = ccx - rad, xr = ccx + rad;
    s32 cx0 = VIEW_W >> 1;
    s32 x0 = cx0 + (s32)(((long long)(xl * f) * (xl < 0 ? rn : rf)) >> 24) - 1;
    s32 x1 = cx0 + (s32)(((long long)(xr * f) * (xr > 0 ? rn : rf)) >> 24) + 2;
    if (x0 >= uncov_x1 || x1 <= uncov_x0) return 1;
    if (y0 < uncov_y0) y0 = uncov_y0;
    if (y1 > uncov_y1) y1 = uncov_y1;
    if (x0 < uncov_x0) x0 = uncov_x0;
    if (x1 > uncov_x1) x1 = uncov_x1;
    return rect_covered(x0, x1, y0, y1);
}

// Pixel rectangle [x0, x1) x [y0, y1) entirely owned already (or off screen)?
// Zero-stack register-only fast paths for 1..4 coverage words (~180 B IWRAM).
IWRAM_CODE __attribute__((noinline, optimize("O2"))) static int rect_covered(s32 x0, s32 x1, s32 y0, s32 y1) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > VIEW_W) x1 = VIEW_W;
    if (y1 > VIEW_H) y1 = VIEW_H;
    if (x0 >= x1 || y0 >= y1) return 1;
    s32 w0 = x0 >> 5, w1 = (x1 - 1) >> 5;
    u32 m0 = ~0u << (x0 & 31);
    u32 m1 = ~0u >> (31 - ((x1 - 1) & 31));
    const u32 *cw = &cov[y0][w0];
    s32 cnt = y1 - y0;
    if (w0 == w1) {
        u32 mk = m0 & m1;
        do { if (mk & ~(*cw)) return 0; cw += 4; } while (--cnt);
        return 1;
    }
    s32 span = w1 - w0;
    if (span == 1) {
        do { if ((m0 & ~cw[0]) | (m1 & ~cw[1])) return 0; cw += 4; } while (--cnt);
        return 1;
    }
    if (span == 2) {
        do { if ((m0 & ~cw[0]) | (~cw[1]) | (m1 & ~cw[2])) return 0; cw += 4; } while (--cnt);
        return 1;
    }
    do { if ((m0 & ~cw[0]) | (~cw[1]) | (~cw[2]) | (m1 & ~cw[3])) return 0; cw += 4; } while (--cnt);
    return 1;
}

static const Mat glow_mat = { glow_static, M_GLOW, 0, 1, 0 };
// One field triangle: outcode/cov early reject, clip only violated planes.
ROM_ARM static void draw_glow(int i) {
    const s16 *g = &map_cur.glow[i * 15];
    CV p0[9], p1[9];
    u32 all_c = ~0u, any_c = 0;
    s32 f = focal, hw = VIEW_W >> 1, hh = VIEW_H >> 1, cp = cam_pitch;
    for (int k = 0; k < 3; k++) {
        s32 rx = g[k * 3] - cam.x, ry = g[k * 3 + 1] - cam.y, rz = g[k * 3 + 2] - cam.z;
        s32 cx = (rx * cs - rz * sn) >> 14, cz = (rx * sn + rz * cs) >> 14;
        p0[k] = (CV){ cx, ry, cz, g[9 + k * 2], g[10 + k * 2] };
        u32 c = 0;
        s32 xf = cx * f, yf = ry * f - cp * cz;
        if (cz < NEAR) {
            c = C_NEAR;
            if (xf < -hw * cz) c |= C_SL;
            if (xf > hw * cz) c |= C_SR;
            if (yf > hh * cz) c |= C_ST;
            if (yf < -hh * cz) c |= C_SB;
        } else {
            if (xf < -GX * cz) c |= C_GL | C_SL; else if (xf < -hw * cz) c |= C_SL;
            if (xf > GX * cz) c |= C_GR | C_SR; else if (xf > hw * cz) c |= C_SR;
            if (yf > GY * cz) c |= C_GT | C_ST; else if (yf > hh * cz) c |= C_ST;
            if (yf < -GY * cz) c |= C_GB | C_SB; else if (yf < -hh * cz) c |= C_SB;
        }
        all_c &= c; any_c |= c;
    }
    if (all_c & (C_NEAR | C_SL | C_SR | C_ST | C_SB)) return;
    if (!(any_c & C_GUARD)) {
        SV s[3];
        for (int k = 0; k < 3; k++) project(&p0[k], &s[k]);
        s32 x0 = s[0].x, x1 = x0, y0 = s[0].y, y1 = y0;
        if (s[1].x < x0) x0 = s[1].x; else if (s[1].x > x1) x1 = s[1].x;
        if (s[2].x < x0) x0 = s[2].x; else if (s[2].x > x1) x1 = s[2].x;
        if (s[1].y < y0) y0 = s[1].y; else if (s[1].y > y1) y1 = s[1].y;
        if (s[2].y < y0) y0 = s[2].y; else if (s[2].y > y1) y1 = s[2].y;
        if (rect_covered((x0 + 7) >> 4, (x1 + 7) >> 4, (y0 + 7) >> 4, (y1 + 7) >> 4)) return;
        packed_decode_source = 0;
        draw_tri(&s[0], &s[1], &s[2], cmap, &glow_mat);
        return;
    }
    CV *src = p0, *dst = p1, *sw;
    int n = 3;
    if (any_c & C_NEAR) { n = clip_plane(src, n, dst, 0); sw = src; src = dst; dst = sw; if (n < 3) return; any_c |= C_GL | C_GR | C_GT | C_GB; }
    if (any_c & C_GL)   { n = clip_plane(src, n, dst, 1); sw = src; src = dst; dst = sw; if (n < 3) return; }
    if (any_c & C_GR)   { n = clip_plane(src, n, dst, 2); sw = src; src = dst; dst = sw; if (n < 3) return; }
    if (any_c & C_GT)   { n = clip_plane(src, n, dst, 3); sw = src; src = dst; dst = sw; if (n < 3) return; }
    if (any_c & C_GB)   { n = clip_plane(src, n, dst, 4); sw = src; src = dst; dst = sw; if (n < 3) return; }
    SV s[9];
    for (int k = 0; k < n; k++) project(&src[k], &s[k]);
    packed_decode_source = 0;
    for (int k = 1; k + 1 < n; k++) { SV a = s[0], b = s[k], c = s[k + 1]; draw_tri(&a, &b, &c, cmap, &glow_mat); }
}

// Bin visible field triangles within 24 units; frustum-cull off-screen teleporters early.
ROM_ARM static void bin_glow(void) {
    nglow_t = nglow_r = 0;
    int ng = map_cur.n_glow;
    if (!ng) return;
    const s16 *g = map_cur.glow;
    s32 ex = cam.x, ey = cam.y, ez = cam.z, c_cs = cs, c_sn = sn, f = focal, hw = VIEW_W >> 1, hh = VIEW_H >> 1, cp = cam_pitch;
    for (int i = 0; i < ng && nitems < MAXITEMS; i++, g += 15) {
        s32 cz0 = ((g[0] - ex) * c_sn + (g[2] - ez) * c_cs) >> 14;
        if (cz0 < -768 || cz0 > 26 * 256) continue;
        s32 zsum = 0;
        int all_near = 1, all_far = 1, all_l = 1, all_r = 1, all_t = 1, all_b = 1;
        for (int k = 0; k < 3; k++) {
            s32 rx = g[k * 3] - ex, ry = g[k * 3 + 1] - ey, rz = g[k * 3 + 2] - ez;
            s32 cz = (rx * c_sn + rz * c_cs) >> 14;
            zsum += cz;
            if (cz >= NEAR) all_near = 0;
            if (cz <= 24 * 256) all_far = 0;
            s32 cx = (rx * c_cs - rz * c_sn) >> 14;
            s32 xf = cx * f, hxz = hw * cz;
            if (xf >= -hxz) all_l = 0;
            if (xf <= hxz)  all_r = 0;
            s32 yf = ry * f - cp * cz, hyz = hh * cz;
            if (yf <= hyz)  all_t = 0;
            if (yf >= -hyz) all_b = 0;
        }
        if (all_near || all_far || all_l || all_r || all_t || all_b) continue;
        s32 cz = (zsum * 21846) >> 16;
        if (cz < -512 || cz > 24 * 256) continue;
        s32 bk = cz >> 5;
        if (bk < 0) bk = 0;
        if (bk >= NBUCKETS) bk = NBUCKETS - 1;
        item_ref[nitems] = (u16)(0x6000 | i);
        item_next[nitems] = bucket_head[bk];
        bucket_head[bk] = (s16)nitems++;
    }
}

// The plasma map slides one texture width per 10 s in u (scale -1) and 6 s in v
// (shader map 0's u/v animation: slide, periods 10 and 6 s); render-side clock.
ROM_THUMB static u32 mortar_armor_background(u32 index) {
    int slot=index-16;u16 rgb=PAL_BG[index];
    if (mortar_armor_rgb[slot]!=rgb) {
        int rr=rgb&31,gg=(rgb>>5)&31,bb=(rgb>>10)&31;
        u32 best=0x7FFFFFFF,alias=0;
        for (u32 i=0;i<256;i++) {
            if (i>=16 && i<32) continue;
            u16 p=world_palette[i];int r=(p&31)-rr,g=((p>>5)&31)-gg,b=((p>>10)&31)-bb;
            u32 d=2*r*r+4*g*g+3*b*b;
            if (d<best) { best=d;alias=i; }
        }
        mortar_armor_rgb[slot]=rgb;mortar_armor_alias[slot]=alias;
    }
    return mortar_armor_alias[slot];
}

ROM_THUMB static u32 mortar_armor_light(const u8 *lut,u32 index) {
    u32 out=lut[mortar_armor_background(index)];
    u16 before=PAL_BG[index],after=world_palette[out];
    // A map-palette proxy is approximate. Never trade a live profile channel
    // for a darker channel; keep the original armour pixel in that case.
    if ((after&31)<(before&31) || ((after>>5)&31)<((before>>5)&31) || (after>>10)<(before>>10)) return index;
    return out;
}

ROM_THUMB static void mortar_glow_run(u32 run,int t) {
    u32 ri=RUN_RI(run);const s32 *g=glow_g[t];
    int x=RUN_X(run),end=x+RUN_N(run);
    u16 *d=fb+(glow_y0[t]+ri)*FB_STRIDE;
    u32 u=g[0]+g[2]*x;
    const u8 *row=mortar_glow_frames+g[4]*16+((g[1]+g[3]*ri)>>16)*64;
    for (;x<end;x++,u+=g[2]) {
        u32 emitted=row[u>>16];if (!emitted) continue;
        const u8 *lut=map_cur.mortar_glow_lut+(emitted<<8);
        u32 px=d[x],a=px&255,out=lut[a];
        if (a>=16 && a<32) out=mortar_armor_light(lut,a);
        u32 hi=px>>8;
        if (hi==a) d[x]=out*257;
        else {
            u32 other=lut[hi];if (hi>=16 && hi<32) other=mortar_armor_light(lut,hi);
            d[x]=out|(other<<8);
        }
    }
}

__attribute__((noinline,noclone)) static void glow_pass(void) {
    if (!nglow_r) return;
    s32 su = -(s32)(vblank_count * 6990u), sv = (s32)(vblank_count * 11651u);   // 64 texels in 600 / 360 VBlanks (Q16)
    for (int r = 0; r < nglow_r; r++) {
        u32 run = glow_runs[r], ri = RUN_RI(run);
        if (glow_rt[r]&128) {
            if (!(dbg_glow_off&2)) mortar_glow_run(run,glow_rt[r]&127);
            continue;
        }
        if (!map_cur.glow_lut || (dbg_glow_off&1)) continue;
        const s32 *g = glow_g[glow_rt[r]];
        s32 x = RUN_X(run), e = x + RUN_N(run);
        u16 *d = fb + (glow_y0[glow_rt[r]] + ri) * FB_STRIDE;
        u32 u = g[0] + g[4] * ri + g[2] * x, v = g[1] + g[5] * ri + g[3] * x;
        for (; x < e; x++, u += g[2], v += g[3]) {
            u32 st = glow_static[((v >> 10) & 0xFC0) | ((u >> 16) & 63)];
            if (!st) continue;
            u32 pl = glow_plasma[(((v + sv) >> 10) & 0xFC0) | (((u + su) >> 16) & 63)];
            u32 lv = (st * pl) >> 12;
            if (!lv) continue;
            const u8 *lut = &map_cur.glow_lut[(lv > 3 ? 2 : lv - 1) * 256];
            u32 px = d[x];
            d[x] = lut[px & 0xFF] | (lut[px >> 8] << 8);
        }
    }
}

static void draw_dyn_tri(int i);
IWRAM_CODE __attribute__((noclone, noinline)) static void draw_buckets(int b0, int b1) {
    for (int bk = b0; bk < b1; bk++) {                 // front to back (see cov)
        int guard = MAXITEMS;
        for (s16 it = bucket_head[bk]; it >= 0 && guard-- > 0; it = item_next[it]) {
            u16 ref = item_ref[it];
            if ((ref & 0xC000) == 0xC000) draw_dyn_tri(ref & 0x3FFF);
            else if (ref & 0x8000) {
                u32 q = timer_cycles();
                draw_billboard(&bbs[ref & 0x7FFF], bb_cz[ref & 0x7FFF], bk);
                prof_acc.avg_bb += timer_cycles() - q;
            } else if (ref & 0x4000) { if (ref & 0x2000) draw_glow(ref & 0x1FFF); else draw_streak(&spc[ref & 0x3FFF]); }
            else draw_world_tri(ref, bk);
        }
    }
}

void render_end(void) {
    u32 t0 = timer_cycles();
    n_tris = n_pixels = 0;
    max_tri_zspan = 64;
    uncov_y0 = 0; uncov_y1 = VIEW_H; uncov_x0 = 0; uncov_x1 = VIEW_W;
    dma3_fill32(bucket_head, 0xFFFFFFFFu, NBUCKETS / 2);
    dma3_fill32(cov, 0, VIEW_H * 4);
    u32 t1 = timer_cycles();
    set_cam_pvs();
    add_impostors();
    int nvis = bin_near();
    if (band_cnt[0]) {
        u16 rem = band_cnt[0];
        for (int i = 0; i < nvis; i++) if ((far_clus[i] >> 13) == 0) {
            bin_cluster(far_clus[i] & 0x1FFF, 0, 0);
            if (--rem == 0) break;
        }
    }
    mesh_packed_binned[0]=mesh_packed_binned[1]=0;
    for (int i = 0; i < nbb && nitems < MAXITEMS; i++) {
        if (bbs[i].bright & 16) continue; // surface marks belong to world faces
        s32 bk = (bb_cz[i] >> 5) - bbs[i].zbias;
        if (bk < 0) bk = 0;
        if (bk >= NBUCKETS) bk = NBUCKETS - 1;
        item_ref[nitems] = 0x8000 | i;
        item_next[nitems] = bucket_head[bk];
        bucket_head[bk] = nitems++;
        if ((bbs[i].bright&130)==128) mesh_packed_binned[i>>5]|=1u<<(i&31);
    }
    bin_glow();
    mesh_binned=0;
    for (int i = 0; i < ndt && nitems < MAXITEMS; i++) {   // vehicle triangles
        item_ref[nitems] = 0xC000 | i;
        item_next[nitems] = bucket_head[dtri[i].bk];
        bucket_head[dtri[i].bk] = nitems++;
        mesh_binned++;
    }
    if (ndt) dbg_veh_cyc[2]++;
    // Dynamic VRAM bump pool starts right after submitted mesh vertices.
    pmask_cur = (PACKED_MASK_BASE + (u32)ndv * 14u + 15u) & ~15u;
    pmask_lim = ndt ? 0x060121B0u : 0x06013600u;
    dma3_fill32(pmask_off, 0xFFFFFFFFu, MAXBB / 2);
    mesh_frame_bounds();
    for (int i = 0; i < nsp && nitems < MAXITEMS; i++) {   // streak pieces at their mid depth
        s32 bk = (spc[i].az + spc[i].bz) >> 6;
        if (bk < 0) bk = 0;
        if (bk >= NBUCKETS) bk = NBUCKETS - 1;
        item_ref[nitems] = 0x4000 | i;
        item_next[nitems] = bucket_head[bk];
        bucket_head[bk] = nitems++;
    }
    u32 t2 = timer_cycles();
    u32 xform_cyc = t2 - t1, raster_cyc = 0;
    static const u16 band_bk[7] = { 0, OCC_B0 >> 5, OCC_B1 >> 5, OCC_B2 >> 5, OCC_B3 >> 5, OCC_B4 >> 5, NBUCKETS };
    draw_buckets(band_bk[0], band_bk[1]);
    cov_update_window();
    u32 ta = timer_cycles(); raster_cyc += ta - t2;
    for (u32 b = 1; b <= 5 && uncov_y0 < uncov_y1; b++) {
        int min_bk = band_bk[b];
        u16 rem = band_cnt[b];
        if (rem) {
            for (int i = 0; i < nvis; i++) if ((u32)(far_clus[i] >> 13) == b) {
                int c = far_clus[i] & 0x1FFF;
                if (!cluster_hidden(c)) bin_cluster(c, 1, min_bk);
                if (--rem == 0) break;
            }
        }
        u32 tb = timer_cycles(); xform_cyc += tb - ta;
        draw_buckets(min_bk, band_bk[b + 1]);
        cov_update_window();
        ta = timer_cycles(); raster_cyc += ta - tb;
    }
    prof.binned = nitems;
    if (uncov_y0 < uncov_y1) clear_sky();
    u32 tb = timer_cycles();
    if (refr_y1 > refr_y0) refract_pass();
    glow_pass();
    u32 t5 = timer_cycles(); raster_cyc += t5 - tb;
    prof.clear = (t1 - t0) + (tb - ta); prof.transform = xform_cyc; prof.raster = raster_cyc;
    prof.tris_drawn = n_tris; prof.pixels = n_pixels;
}
