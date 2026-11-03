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
// Exact opaque packed-row masks reuse mesh VRAM ONLY on frames with no mesh
// vertices or triangles. Bit stores are words, tags are halfwords (never bytes).
#define PACKED_MASK_SLOTS 12
#define PACKED_MASK_BASE 0x0600EB00
#define PACKED_MASK_TAG_ADDR (PACKED_MASK_BASE + PACKED_MASK_SLOTS*VIEW_MAX_H*4*4)
#define PACKED_MASK_END (PACKED_MASK_TAG_ADDR + PACKED_MASK_SLOTS*VIEW_MAX_H*2)
#define packed_mask_bits ((volatile u32 (*)[VIEW_MAX_H][4])PACKED_MASK_BASE)
#define packed_mask_tags ((volatile u16 (*)[VIEW_MAX_H])PACKED_MASK_TAG_ADDR)
_Static_assert(PACKED_MASK_END<=0x06013600, "Packed masks overlap triangle-run scratch");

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

static inline u32 recip(s32 z) {
    return z < 4096 ? recip_tab[z] : recip_tab[z >> 4] >> 4;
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
        water_su = (s32)(vblank_count * 3000); water_sv = (s32)(vblank_count * 1100);   // ~2.7 and 1 texels/s
    }
    if (++stamp == 0) { for (int i = 0; i < WORLD_VERTS; i++) tv[i].stamp = 0; stamp = 1; }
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
    } else if (cz < NEAR * 4 || cz > FAR) return;
    bbs[nbb] = *b; bb_cz[nbb] = cz; nbb++;
}

// ---------------------------------------------------------------- transform
IWRAM_CODE static void xform(TVert *t, int i) {
    t->stamp = stamp;
    const s16 *v = &world_verts[i * 3];
    s32 rx = v[0] - cam.x, ry = v[1] - cam.y, rz = v[2] - cam.z;
    s32 cx = (rx * cs - rz * sn) >> 14;
    s32 cz = (rx * sn + rz * cs) >> 14;
    t->cx = cx; t->cy = ry; t->cz = cz;
    u32 code = 0;
    // Height on screen relative to the view centre row: the pitch shear
    // folds in here, so the screen and guard tests keep constant bounds.
    s32 yf = ry * focal - cam_pitch * cz;
    if (cz < NEAR) {
        code = C_NEAR;
        // Outcodes for screen-side rejection still apply in camera space.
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
            u32 r = recip(cz);
            s32 sx = CENTER_X16 + (s32)(((long long)xf * 16 * r) >> 24);
            s32 sy = CENTER_Y16 - (s32)(((long long)yf * 16 * r) >> 24);
            t->sx = sx; t->sy = sy;
            if (sx < 0) code |= C_SL;
            if (sx > VIEW_W * 16) code |= C_SR;
            if (sy < 0) code |= C_ST;
            if (sy > VIEW_H * 16) code |= C_SB;
        } else {
            // Outside the guard band on an axis: off that side of the screen.
            if (code & C_GL) code |= C_SL; else if (code & C_GR) code |= C_SR;
            if (code & C_GT) code |= C_ST; else if (code & C_GB) code |= C_SB;
        }
    }
    t->code = code;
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

static inline void cov_claim(s32 y, s32 x, s32 n) {
    u32 *cw = cov[y];
    for (s32 e = x + n; x < e; x++) cw[x >> 5] |= 1u << (x & 31);
}

// Textured water (ROM: few pixels, and IWRAM is short): bank texels (0) are
// holes; body texels cover 3 pixels in 4 (staggered) so the bed shows
// through, crests (>= WORLD_WATER_SOLID) draw solid. Only drawn pixels are claimed.
// g: u, v at pixel (0, ystart), du/dx, dv/dx, du/dy, dv/dy (Q16 texels).
static void glow_fill(const u32 *sp, const u32 *se, s32 ystart, const s32 *g);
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

IWRAM_CODE static void draw_tri(SV *a, SV *b, SV *c, const u16 *cm, const Mat *m) {
    SV *tmp;
    if (a->y > b->y) { tmp = a; a = b; b = tmp; }
    if (b->y > c->y) { tmp = b; b = c; c = tmp; }
    if (a->y > b->y) { tmp = a; a = b; b = tmp; }
    s32 ystart = (a->y + 7) >> 4, yend = (c->y + 7) >> 4;
    if (ystart < 0) ystart = 0;
    if (yend > VIEW_H) yend = VIEW_H;
    if (ystart < mesh_row_lo) ystart=mesh_row_lo;
    if (yend > mesh_row_hi) yend=mesh_row_hi;
    if (ystart >= yend) return;
    s32 dx1 = b->x - a->x, dy1 = b->y - a->y, dx2 = c->x - a->x, dy2 = c->y - a->y;
    s32 area = dx1 * dy2 - dx2 * dy1;
    if (area == 0) return;
    {   // Bounding box already fully owned by nearer surfaces (a third of the
        // triangles reaching here): skip before any edge setup.
        s32 x0 = a->x, x1 = a->x;
        if (b->x < x0) x0 = b->x; else if (b->x > x1) x1 = b->x;
        if (c->x < x0) x0 = c->x; else if (c->x > x1) x1 = c->x;
        x0 = (x0 + 7) >> 4; x1 = (x1 + 7) >> 4;
        if (x0 < 0) x0 = 0;
        if (x1 > VIEW_W) x1 = VIEW_W;
        if (x0 >= x1) return;
        u32 mk[4]; s32 w0 = x0 >> 5, w1 = (x1 - 1) >> 5;
        for (s32 w = w0; w <= w1; w++) {
            s32 lo = w == w0 ? x0 & 31 : 0, hi = w == w1 ? ((x1 - 1) & 31) + 1 : 32;
            mk[w] = (hi - lo == 32 ? ~0u : (1u << (hi - lo)) - 1) << lo;
        }
        s32 y = ystart;
        for (; y < yend; y++) {
            const u32 *cw = cov[y];
            s32 w = w0;
            while (w <= w1 && (cw[w] & mk[w]) == mk[w]) w++;
            if (w <= w1) break;
        }
        if (y == yend) return;
    }
    // Edge slopes, Q16 pixels per row.
    s32 slope_ac = dy2 ? (s32)(((long long)dx2 * recip(dy2)) >> 8) : 0;
    s32 slope_ab = dy1 ? (s32)(((long long)dx1 * recip(dy1)) >> 8) : 0;
    s32 dx3 = c->x - b->x, dy3 = c->y - b->y;
    s32 slope_bc = dy3 ? (s32)(((long long)dx3 * recip(dy3)) >> 8) : 0;
    s32 yc0 = ystart * 16 + 8;
    s32 xa = (a->x << 12) + (s32)(((long long)(yc0 - a->y) * slope_ac) >> 4);
    s32 ymid = (b->y + 7) >> 4, xb, slope_s;
    if (ymid > ystart) { xb = (a->x << 12) + (s32)(((long long)(yc0 - a->y) * slope_ab) >> 4); slope_s = slope_ab; }
    else { xb = (b->x << 12) + (s32)(((long long)(yc0 - b->y) * slope_bc) >> 4); slope_s = slope_bc; }
    // xl/xr: left and right edges with their per-row steps.
    s32 xl = xa, xr = xb, dl = slope_ac, dr = slope_s;
    if (area < 0) { xl = xb; xr = xa; dl = slope_s; dr = slope_ac; }

    // Each span is clipped against the coverage bitmap (nearer surfaces drawn
    // earlier) into runs of still-empty pixels; opaque spans then claim their
    // pixels. Runs pack x | n << 8 | row << 16 into one word.
    u32 *sp = runs, *s = sp, *se = runs + MAXRUNS;
    s32 npix = 0;
    u32 last = ~0u;                       // packed end of the previous run, for merging
    u32 claim = m->mode < M_WATER && m->mode != M_ALPHA;   // alpha and water claim pixel by pixel
#define RUN(x0, x1) do { u32 k_ = ri | (x0); \
        if (k_ == last) s[-1] += ((x1) - (x0)) << 8; else { *s++ = k_ | (((x1) - (x0)) << 8); } \
        last = ri | (x1); npix += (x1) - (x0); } while (0)
    for (s32 y = ystart; y < yend; y++, xl += dl, xr += dr) {
        if (y == ymid) {
            s32 x = (b->x << 12) + (s32)(((long long)(y * 16 + 8 - b->y) * slope_bc) >> 4);
            if (area > 0) { xr = x; dr = slope_bc; } else { xl = x; dl = slope_bc; }
        }
        s32 xs = (xl + 0x7FFF) >> 16, xe = (xr + 0x7FFF) >> 16;
        if (xs < 0) xs = 0;
        if (xe > VIEW_W) xe = VIEW_W;
        if (xs >= xe || s >= se) continue;
        u32 *cw = cov[y];
        u32 ri = (u32)(y - ystart) << 16;
        s32 w = xs >> 5;
        if (w == (xe - 1) >> 5) {                            // one word: the common case
            u32 mk = (~0u << (xs & 31)) & (~0u >> (31 - ((xe - 1) & 31)));
            u32 cv = cw[w], un = mk & ~cv;
            if (claim) cw[w] = cv | mk;
            if (un == mk) { RUN(xs, xe); continue; }
            if (!un) continue;
            for (s32 i = xs; i < xe && s < se;) {
                if (!((un >> (i & 31)) & 1)) { i++; continue; }
                s32 j = i + 1;
                while (j < xe && ((un >> (j & 31)) & 1)) j++;
                RUN(i, j); i = j;
            }
            continue;
        }
        for (s32 x = xs; x < xe && s < se;) {
            s32 base = x & ~31, hi = xe < base + 32 ? xe : base + 32;
            u32 mk = (~0u << (x & 31)) & (~0u >> (31 - ((hi - 1) & 31)));
            u32 cv = cw[x >> 5], un = mk & ~cv;
            if (claim) cw[x >> 5] = cv | mk;
            if (un == mk) RUN(x, hi);                        // all empty: one run
            else if (un) {                                   // partly covered: split
                for (s32 i = x; i < hi && s < se;) {
                    if (!((un >> (i & 31)) & 1)) { i++; continue; }
                    s32 j = i + 1;
                    while (j < hi && ((un >> (j & 31)) & 1)) j++;
                    RUN(i, j); i = j;
                }
            }
            x = hi;
        }
    }
#undef RUN
    if (!npix) return;
    decal_run_y = ystart; decal_run_n = s - runs;
    u16 *row0 = fb + ystart * FB_STRIDE;
    n_pixels += npix;

    const u8 *tex = m->tex;
#define TEXEL(u, v) tex[(((u32)(v) >> 10) & 0xFC0) | (((u32)(u) >> 16) & 63)]
    if (m->mode == M_WATER && !m->tex) {
        // Flat translucent surface (teleporter field): an ordered 50% dither of the tint. Only
        // the drawn pixels are claimed, so the bed behind shows in the rest.
        u16 col = cm[m->flat];
        for (u32 *p = sp; p < s; p++) {
            u32 r = *p, y = ystart + RUN_RI(r);
            s32 x = RUN_X(r), e = x + RUN_N(r);
            u32 *cw = cov[y];
            u16 *d = row0 + RUN_RI(r) * FB_STRIDE;
            for (x += (x ^ y) & 1; x < e; x += 2) { d[x] = col; cw[x >> 5] |= 1u << (x & 31); }
        }
        return;
    }
    if (m->mode == M_FLAT || (npix <= TINY_PX && m->mode < M_WATER && !mesh_rows_active)) {
        u32 col;
        if (m->mode == M_FLAT) col = cm[m->flat];
        else {
            // One texel at the centroid stands in for a few-pixel triangle.
            u32 tx = TEXEL((u32)(a->u + b->u + c->u) * 21846u >> 4, (u32)(a->v + b->v + c->v) * 21846u >> 4);
            if (!tx) return;                               // alpha-tested hole
            col = cm[tx];
        }
        col |= col << 16;
        for (u32 *p = sp; p < s; p++) {
            u32 r = *p;
            u16 *d = row0 + RUN_RI(r) * FB_STRIDE + RUN_X(r), *e = d + RUN_N(r);
            if (!claim) cov_claim(ystart + RUN_RI(r), RUN_X(r), RUN_N(r));
            if ((u32)d & 2) *d++ = col;
            while (d + 2 <= e) { *(u32 *)d = col; d += 2; }
            if (d < e) *d = col;
        }
        return;
    }

    // 1/area from the reciprocal table (no divide call): |area| = ar << sh, ar < 4096.
    s32 du1 = b->u - a->u, du2 = c->u - a->u, dv1 = b->v - a->v, dv2 = c->v - a->v;
    u32 ar = area < 0 ? -area : area; int sh = 8;
    if (ar >= 1u << 20) { ar >>= 8; sh += 8; }
    if (ar >= 1u << 16) { ar >>= 4; sh += 4; }
    while (ar >= 4096) { ar >>= 1; sh++; }
    s32 ia = area < 0 ? -(s32)recip_tab[ar] : (s32)recip_tab[ar];
    // Q4 texel per Q4 pixel ratio scaled to Q16 per pixel.
    s32 dudx = (s32)(((long long)(du1 * dy2 - du2 * dy1) * ia) >> sh);
    s32 dvdx = (s32)(((long long)(dv1 * dy2 - dv2 * dy1) * ia) >> sh);
    s32 dudy = (s32)(((long long)(du2 * dx1 - du1 * dx2) * ia) >> sh);
    s32 dvdy = (s32)(((long long)(dv2 * dx1 - dv1 * dx2) * ia) >> sh);
    // Texture plane at pixel (0, ystart).
    s32 ubase = (a->u << 12) + (s32)(((long long)dudy * (yc0 - a->y)) >> 4) + (s32)(((long long)dudx * (8 - a->x)) >> 4);
    s32 vbase = (a->v << 12) + (s32)(((long long)dvdy * (yc0 - a->y)) >> 4) + (s32)(((long long)dvdx * (8 - a->x)) >> 4);
    if (m->mode >= M_WATER || (m->pad && profile.ground_detail)) {
        s32 g[6] = { ubase + water_su, vbase + water_sv, dudx, dvdx, dudy, dvdy };
        if (m->mode >= M_WATER) {
            water_fill(sp, s, ystart, g, tex, cm);
            return;
        }
        g[0] = ubase; g[1] = vbase;
        if (ground_fill(sp, s, row0, g, tex, cm, m->pad)) return;
    }
    if (m->mode == M_TEX) {
        // u and v packed in one register: u 6.10 in the top half, v 6.10 in the
        // bottom. A v wrap carries 1/1024 texel into u, which is invisible, and
        // the texel address is then two ALU ops. Pixels go out in aligned pairs.
        u32 dP = ((u32)(dudx >> 6) << 16) + (u32)(dvdx >> 6);
        for (u32 *p = sp; p < s; p++) {
            u32 r = *p, ri = RUN_RI(r), xs = RUN_X(r);
            u16 *d = row0 + ri * FB_STRIDE + xs; s32 n = RUN_N(r);
            s32 u = ubase + dudy * ri + dudx * xs, v = vbase + dvdy * ri + dvdx * xs;
            u32 P = ((u32)(u >> 6) << 16) | ((u32)(v >> 6) & 0xFFFF);
#define PTEXEL(P) tex[(((P) >> 4) & 0xFC0) | ((P) >> 26)]
            if ((u32)d & 2) { *d++ = cm[PTEXEL(P)]; P += dP; n--; }
            s32 np = n >> 1;
            if (np > 0) {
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
                    "  subs %[np], %[np], #1\n"
                    "  bgt  1b\n"
                    : [d] "+r" (d), [P] "+r" (P), [np] "+r" (np), [t0] "=&r" (t0), [t1] "=&r" (t1)
                    : [dP] "r" (dP), [tex] "r" (tex), [cm] "r" (cm), [mask] "r" (0xFC0)
                    : "cc", "memory");
            }
            if (n & 1) *d = cm[PTEXEL(P)];
#undef PTEXEL
        }
    } else {
        for (u32 *p = sp; p < s; p++) {
            u32 r = *p, ri = RUN_RI(r);
            s32 x = RUN_X(r), e = x + RUN_N(r);
            u16 *d = row0 + ri * FB_STRIDE + x;
            u32 *cw = cov[ystart + ri];
            u32 u = ubase + dudy * ri + dudx * x, v = vbase + dvdy * ri + dvdx * x;
            for (; x < e; x++, d++) {
                u32 tx = TEXEL(u, v);
                if (tx) { *d = cm[tx]; cw[x >> 5] |= 1u << (x & 31); }
                u += dudx; v += dvdx;
            }
        }
    }
#undef TEXEL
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
IWRAM_CODE __attribute__((noinline, optimize("O2"))) static void streak_loop(const SLoop *L) {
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
__attribute__((target("thumb"), noinline, noclone)) static int clip_plane(CV *in, int n, CV *out, int plane) {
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

__attribute__((target("thumb"), noinline)) static void project(const CV *c, SV *s) {
    u32 r = recip(c->cz);
    s->x = CENTER_X16 + (s32)(((long long)c->cx * focal * 16 * r) >> 24);
    s->y = CENTER_Y16 + pitch_q4 - (s32)(((long long)c->cy * focal * 16 * r) >> 24);
    s->u = c->u; s->v = c->v;
}

// ---------------------------------------------------------------- triangles
__attribute__((target("thumb"), noinline)) static void decal_face_runs(int ti);
__attribute__((target("arm"), noinline)) static int mesh_world_rows(SV *a,SV *b,SV *c,const u16 *cm,const Mat *m,int ti);
__attribute__((target("thumb"), noinline)) static void draw_surface_tri(SV *a, SV *b, SV *c, const u16 *cm, const Mat *m,int ti) {
    if ((mesh_binned || mesh_packed_binned[0] || mesh_packed_binned[1]) && m->mode<M_WATER && mesh_world_rows(a,b,c,cm,m,ti)) return;
    decal_run_n=0;
    packed_decode_source=0; // draw_tri will replace the shared RUNS storage
    draw_tri(a,b,c,cm,m);
    if (decal_first<decal_end && (m->mode==M_TEX || m->mode==M_FLAT)) decal_face_runs(ti);
}
IWRAM_CODE __attribute__((optimize("Os"))) static void draw_world_tri(int ti) {
    const s16 *w = &world_tris[ti * 10];
    TVert *A = &tv[w[0]], *B = &tv[w[1]], *C = &tv[w[2]];
    const Mat *m = &mats[w[3] & 0x3FF];
    s32 light = (w[3] >> 10) & 15;
    if (!m->full) {
        // Darker with distance: avg z >> 10 without a divide call. A tri
        // reaching behind the camera (the floor underfoot, which a pitched
        // view shows) has a negative sum and must not brighten past the
        // last colormap row (that read beyond cmap: garbage colours).
        s32 zs = A->cz + B->cz + C->cz;
        if (zs > 0) light -= (zs * 21846) >> 26;
        if (light < 1) light = 1;
    }
    if (m->mode == M_WATER && light < 10) light = 10;     // lightly lit: keep the surface readable
    const u16 *cm = &cmap[light << 8];
    n_tris++;
    if (!((A->code | B->code | C->code) & C_GUARD)) {
        SV a = { A->sx, A->sy, w[4], w[5] }, b = { B->sx, B->sy, w[6], w[7] }, c = { C->sx, C->sy, w[8], w[9] };
        draw_surface_tri(&a, &b, &c, cm, m, ti);
        return;
    }
    CV p0[9], p1[9];
    p0[0] = (CV){ A->cx, A->cy, A->cz, w[4], w[5] };
    p0[1] = (CV){ B->cx, B->cy, B->cz, w[6], w[7] };
    p0[2] = (CV){ C->cx, C->cy, C->cz, w[8], w[9] };
    int n = 3;
    u32 any = A->code | B->code | C->code;
    CV *src = p0, *dst = p1, *sw;
    if (any & C_NEAR) { n = clip_plane(src, n, dst, 0); sw = src; src = dst; dst = sw; if (n < 3) return; }
    // After the near clip every vertex may need side clipping; test them all.
    n = clip_plane(src, n, dst, 1); sw = src; src = dst; dst = sw; if (n < 3) return;
    n = clip_plane(src, n, dst, 2); sw = src; src = dst; dst = sw; if (n < 3) return;
    n = clip_plane(src, n, dst, 3); sw = src; src = dst; dst = sw; if (n < 3) return;
    n = clip_plane(src, n, dst, 4); sw = src; src = dst; dst = sw; if (n < 3) return;
    SV s[9];
    for (int i = 0; i < n; i++) project(&src[i], &s[i]);
    for (int i = 1; i + 1 < n; i++) { SV a = s[0], b = s[i], c = s[i + 1]; draw_surface_tri(&a, &b, &c, cm, m, ti); }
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
ROM_THUMB static const u8 *packed_pixels(const Billboard *b) {
    if(!(b->bright&8))return b->sheet;
    // Only packed vehicle cells use this encoding, never active-camo actors or
    // source flames. RUNS is dead during sprite sampling and regenerated by
    // the next triangle; every other RUNS writer invalidates this source tag.
    if((b->bright&138)!=136)goto bad;
    const u8 *source=b->sheet,*header=source+2;
    u32 stored=source[0]|((u32)source[1]<<8),expected=((u32)b->fw*b->fh+1)/2;
    expected=(expected+1)&~1u;
    if(stored<4 || stored>MAXRUNS*4+MAXRUNS/2+16)goto bad;
    u32 size=header[1]|((u32)header[2]<<8)|((u32)header[3]<<16);
    if(header[0]!=0x10 || !size || size!=expected || size>MAXRUNS*4 || (size&1))goto bad;
    if(packed_decode_source==source)return(const u8 *)runs;
    packed_decode_source=0;
    const u8 *at=header+4,*end=header+stored;
    volatile u16 *out=(volatile u16 *)runs;
    u32 pos=0;u16 pair=0;
    while(pos<size) {
        if(at>=end)goto bad;
        u8 flags=*at++;
        for(int bit=7;bit>=0 && pos<size;bit--) {
            u32 length=1,distance=0;
            if(flags&(1<<bit)) {
                if(end-at<2)goto bad;
                u32 ref=(u32)at[0]*256+at[1];at+=2;
                length=(ref>>12)+3;distance=(ref&4095)+1;
                if(distance<2 || distance>pos || pos+length>size)goto bad;
            }
            while(length--) {
                u8 value;
                if(distance){u32 previous=pos-distance;value=(u8)(out[previous>>1]>>((previous&1)*8));}
                else {if(at>=end)goto bad;value=*at++;}
                if(pos&1)out[pos>>1]=pair|((u16)value<<8);else pair=value;
                pos++;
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
    s32 threshold = mi->mesh->radius * 2 * focal / 24;
    int far = (*far_state & 1) ? depth > threshold - 256 : depth > threshold + 256;
    if (prefer == 3 || force) far = 1;
    *far_state = (*far_state & 2) | far;
    if (!far) return 0;
    // Keep room for actors/projectiles after vehicle submission, in addition
    // to the foliage share already reserved by render_bb_room.
    const VehSprite *v = &veh_sprite[type];
    int need=(v->turret[0] || v->turret[1])?2:1;
    if (render_bb_room() < (force ? need+8 : 2)) { if(force)dbg_veh_sprite[4]++;return force; }
    s32 sy = fsin(mi->yaw), cy = fcos(mi->yaw), sp = fsin((u16)mi->pitch), cp = fcos((u16)mi->pitch);
    s32 sr = fsin((u16)mi->roll), cr = fcos((u16)mi->roll);
    s32 X0 = (cy * cr) >> 14, X1 = -sr, X2 = (-sy * cr) >> 14;
    s32 Yr0 = (cy * sr) >> 14, Yr1 = cr, Yr2 = (-sy * sr) >> 14;
    s32 Z0 = (sy * cp + Yr0 * sp) >> 14, Z1 = (Yr1 * sp) >> 14, Z2 = (cy * cp + Yr2 * sp) >> 14;
    s32 Y0 = (Yr0 * cp - sy * sp) >> 14, Y1 = (Yr1 * cp) >> 14, Y2 = (Yr2 * cp - cy * sp) >> 14;
    s32 lx = (rx * X0 + ry * X1 + rz * X2) >> 14;
    s32 ly = (rx * Y0 + ry * Y1 + rz * Y2) >> 14;
    s32 lz = (rx * Z0 + ry * Z1 + rz * Z2) >> 14;
    u16 yaw = fatan2(lx, lz);
    s16 pitch = (s16)fatan2(ly, isqrt((u32)(lx * lx + lz * lz)));
    s32 ys = fsin(yaw), yc = fcos(yaw), ps = fsin((u16)pitch), pc = fcos((u16)pitch);
    s32 right_dot = (yc * X1 - ys * Z1) >> 14;
    s32 up_dot = (-((ps * ys) >> 14) * X1 + pc * Y1 - ((ps * yc) >> 14) * Z1) >> 14;
    s16 roll = (s16)fatan2(-right_dot, up_dot);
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

ROM_ARM static void mesh_packed_bounds(const Billboard *b,s32 cz,int *out) {
    PackedProjection temporary;const PackedProjection *p=packed_project_get(b,cz,&temporary);
    if(b->bright&4){packed_rot_bounds(p,(s16)(b->frame_x|((u16)b->frame_y<<8)),out);return;}
    out[0]=p->x0;out[1]=p->x1;out[2]=p->y0;out[3]=p->y1;
}

ROM_THUMB static const volatile u32 *packed_opaque_row(const Billboard *b,const PackedProjection *p,int y,int x0,int x1) {
    int index=b-bbs,slot=index%PACKED_MASK_SLOTS;
    if(packed_mask_tags[slot][y]!=index+1) {
        int first=p->y0,end=p->y1;
        if(b->bright&4){int bounds[4];packed_rot_bounds(p,(s16)(b->frame_x|((u16)b->frame_y<<8)),bounds);first=bounds[2];end=bounds[3];}
        if(first<0)first=0;
        if(end>VIEW_H)end=VIEW_H;
        int lo=x0>0?x0:0,hi=x1<VIEW_W?x1:VIEW_W;
        // Decode once while RUNS is dead, then cache every visible alpha row.
        // Later world faces can reuse masks after triangle raster invalidates
        // the decoded-cell tag; no source pixel or clipping rule changes.
        const u8 *pixels=packed_pixels(b);
        if(!pixels)hi=lo;
        for(int row=first;row<end;row++) {
            u32 opaque[4]={0,0,0,0};
            if(b->bright&4) {
                s32 u,v,du,dv;packed_rot_uv(b,p,lo,row,&u,&v,&du,&dv);
                for(int x=lo;x<hi;x++,u+=du,v+=dv)if(packed_rot_texel(b,pixels,u,v))opaque[x>>5]|=1u<<(x&31);
            } else {
                s32 u=(lo-x0)*p->du,v=(row-p->y0)*p->dv;
                for(int x=lo;x<hi;x++,u+=p->du) {
                    int xx=u>>16;if(b->bright&64)xx=b->fw-1-xx;
                    int at=(v>>16)*b->fw+xx;
                    if((pixels[at>>1]>>((at&1)*4))&15)opaque[x>>5]|=1u<<(x&31);
                }
            }
            // Volatile words/halfwords preserve permitted VRAM write widths.
            for(int word=0;word<4;word++)packed_mask_bits[slot][row][word]=opaque[word];
            packed_mask_tags[slot][row]=index+1;
        }
    }
    return packed_mask_bits[slot][y];
}

ROM_ARM static void mesh_packed_row(const Billboard *b,s32 cz,int y,int left,int right,u32 *bits) {
    int bounds[4];mesh_packed_bounds(b,cz,bounds);
    int x0=bounds[0],x1=bounds[1],y0=bounds[2],y1=bounds[3];
    if (x0>=x1 || y0>=y1 || y<y0 || y>=y1 || x1<=left || x0>=right) return;
    int lo=x0>left?x0:left,hi=x1<right?x1:right;
    long long value=(long long)mesh_row_plane.d*2*focal-cz*mesh_ray(&mesh_row_plane,lo,y);
    if (!mesh_span_linear(value-1,-2*(long long)cz*mesh_row_plane.x,&lo,&hi)) return;
    PackedProjection temporary;const PackedProjection *p=packed_project_get(b,cz,&temporary);
    if(!ndv && !ndt) {
        const volatile u32 *opaque=packed_opaque_row(b,p,y,x0,x1);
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

ROM_ARM static void mesh_tri_bounds(int i,int *out) {
    const DTri *d=&dtri[i];const VehTri *t=&dtris[d->mi][d->ti];int vb=dvb[d->mi];
    const TVert *v[3]={&dtv[vb+t->a],&dtv[vb+t->b],&dtv[vb+t->c]};
    if ((v[0]->code|v[1]->code|v[2]->code)&C_GUARD) {out[0]=out[2]=0;out[1]=VIEW_W;out[3]=VIEW_H;return;}
    int lx=v[0]->sx,hx=lx,ly=v[0]->sy,hy=ly;
    for (int k=1;k<3;k++) {if(v[k]->sx<lx)lx=v[k]->sx;if(v[k]->sx>hx)hx=v[k]->sx;if(v[k]->sy<ly)ly=v[k]->sy;if(v[k]->sy>hy)hy=v[k]->sy;}
    out[0]=(lx+7)>>4;out[1]=(hx+7)>>4;out[2]=(ly+7)>>4;out[3]=(hy+7)>>4;
}

ROM_ARM static void mesh_frame_bounds(void) {
    mesh_frame_rect[0]=VIEW_W;mesh_frame_rect[1]=0;mesh_frame_rect[2]=VIEW_H;mesh_frame_rect[3]=0;
    mesh_frame_bucket=-1;
    for (int i=0;i<ndi;i++) {
        MeshInstanceBounds *b=&mesh_instance_bounds[i];
        b->x0=b->y0=32767;b->x1=b->y1=-32768;b->end=0;
    }
    for (int i=0;i<mesh_binned+MAXBB;i++) {
        int b[4],bucket;
        if (i<mesh_binned) {mesh_tri_bounds(i,b);bucket=dtri[i].bk;}
        else {int j=i-mesh_binned;if(!(mesh_packed_binned[j>>5]&(1u<<(j&31))))continue;mesh_packed_bounds(&bbs[j],bb_cz[j],b);bucket=(bb_cz[j]>>5)-bbs[j].zbias;}

        if (i<mesh_binned) {
            MeshInstanceBounds *v=&mesh_instance_bounds[dtri[i].mi];
            v->end=i+1;
            if (b[0]<v->x0)v->x0=b[0];
            if (b[1]>v->x1)v->x1=b[1];
            if (b[2]<v->y0)v->y0=b[2];
            if (b[3]>v->y1)v->y1=b[3];
        }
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

ROM_ARM static void mesh_draw_rows(SV *a,SV *b,SV *c,const u16 *cm,const Mat *m,int ti,int first,int end) {
    mesh_row_lo=first;mesh_row_hi=end;decal_run_n=0;
    packed_decode_source=0;
    draw_tri(a,b,c,cm,m);
    if (decal_first<decal_end && (m->mode==M_TEX || m->mode==M_FLAT)) decal_face_runs(ti);
}

ROM_ARM static int mesh_add_face(int i,int y,int left,int right,u32 *added) {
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
ROM_ARM static void mesh_stencil_span(const SV *a,const SV *b,const SV *c,int i,int left,int right,int y0,int y1) {
    MeshSpan s;if(!mesh_prepare_span(a,b,c,&s))return;
    const DTri *d=&dtri[i];const VehTri *t=&dtris[d->mi][d->ti];int vb=dvb[d->mi];
    const TVert *A=&dtv[vb+t->a],*B=&dtv[vb+t->b],*C=&dtv[vb+t->c];
    if(y0<s.start)y0=s.start;
    if(y1>s.end)y1=s.end;
    for(int y=y0;y<y1;y++){
        int lo=left,hi=right;
        if(!mesh_prepared_span(&s,y,&lo,&hi))continue;
        if(!(mesh_row_front[i>>5]&(1u<<(i&31))) && !mesh_front_span(A,B,C,&mesh_row_plane,y,&lo,&hi))continue;
        mesh_or_span(refr[y],lo,hi);
    }
}

ROM_ARM static void mesh_stencil_face(int i,int left,int right,int y0,int y1) {
    const DTri *d=&dtri[i];const VehTri *t=&dtris[d->mi][d->ti];int vb=dvb[d->mi];
    const TVert *A=&dtv[vb+t->a],*B=&dtv[vb+t->b],*C=&dtv[vb+t->c];
    if(!((A->code|B->code|C->code)&C_GUARD)){
        SV a={A->sx,A->sy,0,0},b={B->sx,B->sy,0,0},c={C->sx,C->sy,0,0};
        mesh_stencil_span(&a,&b,&c,i,left,right,y0,y1);
    }else{
        SV s[9];int n=mesh_clip_face(A,B,C,s);
        for(int k=1;k+1<n;k++)mesh_stencil_span(&s[0],&s[k],&s[k+1],i,left,right,y0,y1);
    }
}

ROM_ARM static void mesh_world_stencil(SV *a,SV *b,SV *c,const u16 *cm,const Mat *m,int ti,int x0,int x1,int y0,int y1) {
    dma3_fill32(refr,0,VIEW_MAX_H*4);__asm__ volatile("" ::: "memory");
    for(int word=0;word<2;word++){
        u32 bits=mesh_packed_candidates[word];
        while(bits){int bit=__builtin_ctz(bits),i=word*32+bit;bits&=bits-1;int bounds[4];mesh_packed_bounds(&bbs[i],bb_cz[i],bounds);
            int lo=bounds[2]>y0?bounds[2]:y0,hi=bounds[3]<y1?bounds[3]:y1;
            for(int y=lo;y<hi;y++)mesh_packed_row(&bbs[i],bb_cz[i],y,x0,x1,refr[y]);}
    }
    for(int word=0;word<(mesh_binned+31)/32;word++){
        u32 bits=mesh_row_candidates[word];
        while(bits){int bit=__builtin_ctz(bits);bits&=bits-1;mesh_stencil_face(word*32+bit,x0,x1,y0,y1);}
    }
    for(int y=y0;y<y1;y++)for(int k=0;k<4;k++){refr[y][k]&=~cov[y][k];cov[y][k]|=refr[y][k];}
    mesh_rows_active=1;mesh_draw_rows(a,b,c,cm,m,ti,0,VIEW_H);mesh_rows_active=0;
    for(int y=y0;y<y1;y++)for(int k=0;k<4;k++)cov[y][k]&=~refr[y][k];
    __asm__ volatile("" ::: "memory");dma3_fill32(refr,0,VIEW_MAX_H*4);__asm__ volatile("" ::: "memory");
    mesh_row_lo=0;mesh_row_hi=VIEW_H;
}

ROM_ARM static int mesh_world_rows(SV *a,SV *b,SV *c,const u16 *cm,const Mat *m,int ti) {
    const s16 *w=&world_tris[ti*10];const TVert *wa=&tv[w[0]],*wb=&tv[w[1]],*wc=&tv[w[2]];
    int x0=a->x,x1=a->x,y0=a->y,y1=a->y;
    if (b->x<x0) x0=b->x;
    if (b->x>x1) x1=b->x;
    if (c->x<x0) x0=c->x;
    if (c->x>x1) x1=c->x;
    if (b->y<y0) y0=b->y;
    if (b->y>y1) y1=b->y;
    if (c->y<y0) y0=c->y;
    if (c->y>y1) y1=c->y;
    x0=(x0+7)>>4;x1=(x1+7)>>4;y0=(y0+7)>>4;y1=(y1+7)>>4;
    if (x0<0) x0=0;
    if (x1>VIEW_W) x1=VIEW_W;
    if (y0<0) y0=0;
    if (y1>VIEW_H) y1=VIEW_H;
    if (x0>=x1 || y0>=y1) return 0;
    if (x0>=mesh_frame_rect[1] || x1<=mesh_frame_rect[0] || y0>=mesh_frame_rect[3] || y1<=mesh_frame_rect[2]) return 0;
    int bucket=((wa->cz+wb->cz+wc->cz)*21846)>>21,any=0;
    if (bucket<0) bucket=0;
    if (bucket>=NBUCKETS) bucket=NBUCKETS-1;
    if (bucket>mesh_frame_bucket) return 0;
    if (rect_covered(x0,x1,y0,y1)) {decal_run_n=0;return 1;}
    if (!mesh_plane(wa,wb,wc,&mesh_row_plane)) return 0;
    for (int i=0;i<(MAXDT+31)/32;i++) mesh_row_candidates[i]=mesh_row_front[i]=0;
    int mask_y0=y1,mask_y1=y0;
    mesh_packed_candidates[0]=mesh_packed_candidates[1]=0;
    for (int word=0;word<2;word++) {
        u32 bits=mesh_packed_binned[word];
        while (bits) {
            int bit=__builtin_ctz(bits),i=word*32+bit;bits&=bits-1;
            int packed_bucket=(bb_cz[i]>>5)-bbs[i].zbias;
            if (packed_bucket<bucket) continue;
            int bounds[4];mesh_packed_bounds(&bbs[i],bb_cz[i],bounds);
            if (bounds[0]>=x1 || bounds[1]<=x0 || bounds[2]>=y1 || bounds[3]<=y0) continue;
            mesh_packed_candidates[word]|=1u<<bit;any=1;
            if (bounds[2]<mask_y0) mask_y0=bounds[2];
            if (bounds[3]>mask_y1) mask_y1=bounds[3];
        }
    }
    for (int first=0;first<mesh_binned;) {
        const MeshInstanceBounds *instance=&mesh_instance_bounds[dtri[first].mi];
        int end=instance->end;
        if (instance->x1<=x0 || instance->x0>=x1 || instance->y1<=y0 || instance->y0>=y1) {
            first=end;continue;
        }
        for (int i=first;i<end;i++) {
        const DTri *d=&dtri[i];if (d->bk<bucket) continue;
        const VehTri *t=&dtris[d->mi][d->ti];int vb=dvb[d->mi];
        const TVert *v[3]={&dtv[vb+t->a],&dtv[vb+t->b],&dtv[vb+t->c]};
        int bounds[4];mesh_tri_bounds(i,bounds);
        if (bounds[1]<=x0 || bounds[0]>=x1 || bounds[3]<=y0 || bounds[2]>=y1) continue;
        if (bounds[2]<mask_y0)mask_y0=bounds[2];
        if (bounds[3]>mask_y1)mask_y1=bounds[3];
        mesh_row_candidates[i>>5]|=1u<<(i&31);any=1;
        if (mesh_all_front(v[0],v[1],v[2],&mesh_row_plane)) mesh_row_front[i>>5]|=1u<<(i&31);
        }
        first=end;
    }
    if (!any) return 0;
    if (mask_y0<y0) mask_y0=y0;
    if (mask_y1>y1) mask_y1=y1;
    if(refr_y1<=refr_y0){mesh_world_stencil(a,b,c,cm,m,ti,x0,x1,mask_y0,mask_y1);return 1;}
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

ROM_THUMB static void draw_packed_billboard(const Billboard *b, s32 cz) {
    PackedProjection temporary;const PackedProjection *p=packed_project_get(b,cz,&temporary);
    if(b->bright&4){draw_rotated_packed(b,p);return;}
    s32 x0=p->x0,x1=p->x1,y0=p->y0,y1=p->y1;
    if (x1 <= 0 || x0 >= VIEW_W || y1 <= 0 || y0 >= VIEW_H || x0 >= x1 || y0 >= y1) return;
    const u8 *pixels=packed_pixels(b);if(!pixels)return;
    s32 du=p->du,dv=p->dv;
    s32 u0 = 0, v0 = 0;
    if (x0 < 0) { u0 = -x0 * du; x0 = 0; }
    if (y0 < 0) { v0 = -y0 * dv; y0 = 0; }
    if (x1 > VIEW_W) x1 = VIEW_W;
    if (y1 > VIEW_H) y1 = VIEW_H;
    s32 v = v0;
    for (int y = y0; y < y1; y++, v += dv) {
        s32 u = u0;
        for (int x = x0; x < x1; x++, u += du) {
            u32 bit = 1u << (x & 31);
            if (cov[y][x >> 5] & bit) continue;
            // Flame states retain source alpha as ordered coverage. Additive
            // destination blending is an explicit remaining GBA approximation.
            int coverage = (((x ^ y) & 1) << 3) | ((y & 1) << 2) | ((x ^ y) & 2) | ((y & 2) >> 1);
            if ((b->bright & 2) && coverage >= b->refract) continue;
            int xx = u >> 16; if (b->bright & 64) xx = b->fw - 1 - xx;
            int at = (v >> 16) * b->fw + xx;
            int colour = (pixels[at >> 1] >> ((at & 1) * 4)) & 15;
            if (!colour) continue;
            // These cells already contain the source mesh's per-face lighting.
            // Lighting them again at distance crushed olive/purple to black.
            u32 index = b->rows[colour];
            if ((b->bright & 2) && (((coverage+7)&15)<b->frame_x)) index=b->rows[colour+16];
            if (b->bright & 2) index = spr_remap[index]; // source flame palette, cooked against map 0
            fb[y * FB_STRIDE + x] = index | (index << 8);
            cov[y][x >> 5] |= bit;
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
    s32 u0 = 0, v0 = 0;
    if (x0 < 0) { u0 = -x0 * du; x0 = 0; }
    if (y0 < 0) { v0 = -y0 * dv; y0 = 0; }
    if (x1 > VIEW_W) x1 = VIEW_W;
    if (y1 > VIEW_H) y1 = VIEW_H;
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

ROM_THUMB static int actor_clip_depth(const CV *in, int n, CV *out, s32 z, int front) {
    int count=0;
    for (int i=0;i<n;i++) {
        const CV *a=&in[i],*b=&in[i+1<n?i+1:0];
        s32 da=front?a->cz-z:z-a->cz,db=front?b->cz-z:z-b->cz;
        if (da>=0) out[count++]=*a;
        if ((da>=0)!=(db>=0)) {
            CV *p=&out[count++];
            // Divide the complete intersection coordinate so opposite walks
            // of a shared edge produce the same Q8 clipping vertex. Inputs
            // come from s16 TVert; each product fits signed32 (32768*65535),
            // while their difference needs signed64. Keep the bounded
            // multiplies native instead of calling a 64-bit multiply helper.
            p->cx=(s32)(((long long)(b->cx*da)-(long long)(a->cx*db))/(da-db));
            p->cy=(s32)(((long long)(b->cy*da)-(long long)(a->cy*db))/(da-db));
            p->cz=z;p->u=p->v=0;
        }
    }
    return count;
}

ROM_THUMB static void actor_mask_polygon(const SV *p,int n,int x0,int x1,int y0,int y1) {
    s32 low=p[0].y,high=low;
    for (int i=1;i<n;i++) { if (p[i].y<low) low=p[i].y;if (p[i].y>high) high=p[i].y; }
    int top=(low+7)>>4,bottom=(high+7)>>4;
    if (top<y0) top=y0;
    if (bottom>y1) bottom=y1;
    for (int y=top;y<bottom;y++) {
        s32 yc=y*16+8,left=0x7FFFFFFF,right=-0x7FFFFFFF;
        for (int i=0;i<n;i++) {
            const SV *a=&p[i],*b=&p[i+1<n?i+1:0];
            if ((yc>=a->y && yc<b->y)||(yc>=b->y && yc<a->y)) {
                // Convert the exact edge intersection straight to its pixel
                // boundary. Rounding it to Q4 first can put opposite walks of
                // a shared edge on either side of a pixel centre, opening a
                // one-pixel crack for actors behind that wall.
                s32 dy=b->y-a->y,den=dy*16;
                long long num=(long long)(a->x-8)*dy+(long long)(b->x-a->x)*(yc-a->y);
                if (den<0) { den=-den;num=-num; }
                s32 x=(s32)(num>=0?(num+den-1)/den:num/den);
                if (x<left) left=x;
                if (x>right) right=x;
            }
        }
        if (left>right) continue;
        int start=left,end=right;
        if (start<x0) start=x0;
        if (end>x1) end=x1;
        while (start<end) {
            int hi=(start|31)+1;if (hi>end) hi=end;
            int width=hi-start;
            u32 bits=width==32?0xFFFFFFFFu:((1u<<width)-1)<<(start&31);
            actor_mask[y][start>>5]|=bits;start=hi;
        }
    }
}

ROM_THUMB static int actor_world_mask(const Billboard *b,s32 cz) {
    packed_decode_source=0;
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
    if (x0>=x1 || y0>=y1) return 0;
    dma3_fill32(actor_mask,0,VIEW_H*4);
    CV a[6],q[6];SV screen[6];
    for (int i=0;i<nitems;i++) {
        u16 ref=item_ref[i];
        if (ref&0xC000 || ref>=WORLD_TRIS) continue;
        const s16 *w=&world_tris[ref*10];const Mat *m=&mats[w[3]&0x3FF];
        if (m->mode!=M_TEX && m->mode!=M_FLAT) continue;
        const TVert *v[3]={&tv[w[0]],&tv[w[1]],&tv[w[2]]};
        if ((v[0]->cz>=cz && v[1]->cz>=cz && v[2]->cz>=cz) ||
            (v[0]->cz<NEAR && v[1]->cz<NEAR && v[2]->cz<NEAR)) continue;
        if (v[0]->cz>=NEAR && v[1]->cz>=NEAR && v[2]->cz>=NEAR) {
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
        // Strictly nearer geometry: the equal-depth boundary does not make a
        // solid face hide a character standing immediately against its edge.
        n=actor_clip_depth(q,n,a,cz-1,0);if (n<3) continue;
        for (int k=0;k<n;k++) project(&a[k],&screen[k]);
        actor_mask_polygon(screen,n,x0,x1,y0,y1);
    }
    int changed=0;
    for (int y=y0;y<y1;y++) for (int k=x0>>5;k<=(x1-1)>>5;k++) {
        // Remember only the temporary bits; already-claimed nearer pixels must
        // remain claimed when this mask is removed after the sprite draw.
        u32 bits=actor_mask[y][k]&~cov[y][k];actor_mask[y][k]=bits;
        cov[y][k]|=bits;changed|=bits!=0;
    }
    return changed;
}

ROM_THUMB static void draw_billboard(const Billboard *b,s32 cz) {
    // Packed vehicle cells already use bit 6 to mirror their texels.
    int source_cell=b->frame_y*8+b->frame_x;
    int mortar=b->sheet==spr_vehicle_fx && source_cell>=2 && source_cell<6;
    int flame=(b->bright&130)==130;
    int masked=((!(b->bright&128) && ((b->bright&(32|64)) || mortar)) || flame) && actor_world_mask(b,cz);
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
static inline s32 sky_row(s32 r) {
    if (r < 0) r = -1 - r;
    return r >= WORLD_SKY_H ? WORLD_SKY_H - 1 : r;
}

IWRAM_CODE static void sky_span(u16 *dst,const u16 *src,u32 u,u32 step,int n,u32 limit) {
    for (; n; n--) {
        *dst++=src[u>>16];
        u+=step;if (u>=limit) u-=limit;
    }
}

static void clear_sky_pano(void) {
    s32 c0 = (s32)(((u32)cam.yaw * WORLD_SKY_W) >> 16);           // column at the view centre
    s32 r0 = WORLD_SKY_HORIZON - VIEW_H / 2 - cam.pitch_px;        // panorama row of view row 0
    if (focal == FOCAL && WORLD_SKY_W == 616) {
        s32 col = c0 - VIEW_W / 2;
        if (col < 0) col += WORLD_SKY_W;
        s32 n1 = WORLD_SKY_W - col < VIEW_W ? WORLD_SKY_W - col : VIEW_W;
        for (int y = 0; y < VIEW_H; y++) {
            s32 r = sky_row(r0 + y);
            const u16 *src = &world_sky[(world_sky_rows ? world_sky_rows[r] : r) * WORLD_SKY_W];
            u16 *d = fb + y * FB_STRIDE;
            REG_DMA3SAD = (u32)(src + col); REG_DMA3DAD = (u32)d; REG_DMA3CNT = DMA_ENABLE | n1;
            if (n1 < VIEW_W) { REG_DMA3SAD = (u32)src; REG_DMA3DAD = (u32)(d + n1); REG_DMA3CNT = DMA_ENABLE | (VIEW_W - n1); }
        }
        return;
    }
    u32 step = (u32)(((long long)FOCAL * WORLD_SKY_W * recip_tab[focal]) / (616 * 256));
    u32 u0 = ((u32)c0 << 16) - VIEW_W / 2 * step + ((u32)WORLD_SKY_W << 16);
    u32 limit=(u32)WORLD_SKY_W<<16;
    while (u0>=limit) u0-=limit;
    s32 prev_r = -1; const u16 *prev_d = 0;
    for (int y = 0; y < VIEW_H; y++) {
        s32 r = sky_row(WORLD_SKY_HORIZON + (s32)(((y - VIEW_H / 2 - cam.pitch_px) * (s32)step) >> 16));
        u16 *d = fb + y * FB_STRIDE;
        if (r == prev_r) {           // zoomed: view rows sharing a panorama row copy the one already built
            REG_DMA3SAD = (u32)prev_d; REG_DMA3DAD = (u32)d; REG_DMA3CNT = DMA_ENABLE | DMA_32 | (VIEW_W / 2);
            continue;
        }
        prev_r = r; prev_d = d;
        const u16 *src = &world_sky[(world_sky_rows ? world_sky_rows[r] : r) * WORLD_SKY_W];
        sky_span(d,src,u0,step,VIEW_W,limit);
    }
}
// No panorama: the gradient in the sky palette range (ROM code: IWRAM is full).
static void clear_sky_grad(void) {
    for (int y = 0; y < VIEW_H; y++) {
        u32 *d = (u32 *)(fb + y * FB_STRIDE);
        s32 r = (y - pitch_q4 / 16) * VIEW_MAX_H / VIEW_H;
        s32 i = 1 + (r < 0 ? 0 : (r * 14 * 1261) >> 16);    // r * 14 / 52
        if (i > 15) i = 15;
        u32 c = i | (i << 8); c |= c << 16;
        int x=0,words=VIEW_W/2;
        for (; x+4<=words; x+=4) { d[0]=c; d[1]=c; d[2]=c; d[3]=c; d+=4; }
        for (; x<words; x++) *d++=c;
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
#define OCC_NEAR (8 * 256)
// Shared with simulation-only path/collision scratch; render_end rebuilds this list.
extern u16 far_clus[];
static s32 cam_ex, cam_ey, cam_ez;

IWRAM_CODE static int rect_covered(s32 x0, s32 x1, s32 y0, s32 y1);
IWRAM_CODE static void bin_cluster(int c, int occ) {
    s32 ex = cam_ex, ey = cam_ey, ez = cam_ez;
    const s16 *k = &world_clusters[c * 8];
    int first = k[6], count = k[7];
    int planed = first < WORLD_PLANED_TRIS;            // two-sided scenery clusters have no planes
    const MapPlane *pl = &r_planes[planed ? first : 0];
    for (int i = first; i < first + count; i++, pl++) {
        // Backface (and edge-on) rejection from the cooked plane: the camera
        // must be in front. Cheaper than transforming three vertices.
        if (planed && pl->nx * ex + pl->ny * ey + pl->nz * ez - pl->d <= 0) continue;
        const s16 *w = &world_tris[i * 10];
        TVert *A = &tv[w[0]], *B = &tv[w[1]], *C = &tv[w[2]];
        if (A->stamp != stamp) xform(A, w[0]);
        if (B->stamp != stamp) xform(B, w[1]);
        if (C->stamp != stamp) xform(C, w[2]);
        if (A->code & B->code & C->code & (C_SL | C_SR | C_ST | C_SB | C_NEAR)) continue;
        if (!((A->code | B->code | C->code) & C_GUARD)) {
            // No pixel centre between the extreme rows or columns: the
            // triangle cannot cover a pixel (about a third of distant tris).
            s32 y0 = A->sy, y1 = A->sy, x0 = A->sx, x1 = A->sx;
            if (B->sy < y0) y0 = B->sy; else if (B->sy > y1) y1 = B->sy;
            if (C->sy < y0) y0 = C->sy; else if (C->sy > y1) y1 = C->sy;
            if (((y0 + 7) >> 4) == ((y1 + 7) >> 4)) continue;
            if (B->sx < x0) x0 = B->sx; else if (B->sx > x1) x1 = B->sx;
            if (C->sx < x0) x0 = C->sx; else if (C->sx > x1) x1 = C->sx;
            if (((x0 + 7) >> 4) == ((x1 + 7) >> 4)) continue;
            // Far clusters bin after the near surfaces are drawn: drop tris
            // whose pixel box those already own.
            if (occ && rect_covered((x0 + 7) >> 4, (x1 + 7) >> 4, (y0 + 7) >> 4, (y1 + 7) >> 4)) continue;
        }
        if (nitems >= MAXITEMS) return;
        s32 bk = ((A->cz + B->cz + C->cz) * 21846) >> 21;   // avg z >> 5
        if (bk < 0) bk = 0;
        if (bk >= NBUCKETS) bk = NBUCKETS - 1;
        item_ref[nitems] = i;
        item_next[nitems] = bucket_head[bk];
        bucket_head[bk] = nitems++;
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

// Frustum + PVS cull; near clusters are binned now, far ones listed.
IWRAM_CODE static int bin_near(void) {
    s32 ex = cam_ex = cam.x, ey = cam_ey = cam.y, ez = cam_ez = cam.z;
    const unsigned int *pvs = cam_pvs;
    const int *sph = r_spheres;
    int nfar = 0;
    for (int c = 0; c < WORLD_CLUSTERS; c++) {
        if (!(pvs[c >> 5] & (1u << (c & 31)))) continue;
        u32 im = world_cluster_imp[c];
        if (im != 255 && imp_far[im]) continue;            // foliage drawn as its impostor
        const int *k = &sph[c * 4];
        s32 rx = k[0] - ex, rz = k[2] - ez, rad = k[3];
        s32 ccz = (rx * sn + rz * cs) >> 14;
        if (ccz + rad < NEAR || ccz - rad > FAR) continue;
        s32 ccx = (rx * cs - rz * sn) >> 14;
        if (ccx * focal - ccz * (VIEW_W / 2) > rad * cull_kx) continue;
        if (-ccx * focal - ccz * (VIEW_W / 2) > rad * cull_kx) continue;
        s32 ccy = k[1] - ey;
        if (ccy * focal - ccz * sc_t > rad * cull_kt) continue;
        if (-ccy * focal - ccz * sc_b > rad * cull_kb) continue;
        if (ccz - rad < OCC_NEAR) bin_cluster(c, 0);
        else far_clus[nfar++] = c;
    }
    return nfar;
}

// Is the screen rectangle of the cluster's bounding sphere fully covered?
IWRAM_CODE static int cluster_hidden(int c) {
    const int *k = &r_spheres[c * 4];
    s32 rx = k[0] - cam_ex, rz = k[2] - cam_ez, rad = k[3];
    s32 ccz = (rx * sn + rz * cs) >> 14, ccx = (rx * cs - rz * sn) >> 14, ccy = k[1] - cam_ey;
    s32 rn = recip(ccz - rad), rf = recip(ccz + rad);     // nearest and farthest depth
    s32 xl = ccx - rad, xr = ccx + rad, yt = ccy + rad, yb = ccy - rad;
    // x/z is smallest at the near depth for negative x, at the far depth otherwise.
    s32 x0 = VIEW_W / 2 + (s32)(((long long)xl * focal * (xl < 0 ? rn : rf)) >> 24) - 1;
    s32 x1 = VIEW_W / 2 + (s32)(((long long)xr * focal * (xr > 0 ? rn : rf)) >> 24) + 2;
    s32 y0 = VIEW_H / 2 + cam.pitch_px - (s32)(((long long)yt * focal * (yt > 0 ? rn : rf)) >> 24) - 1;
    s32 y1 = VIEW_H / 2 + cam.pitch_px - (s32)(((long long)yb * focal * (yb < 0 ? rn : rf)) >> 24) + 2;
    return rect_covered(x0, x1, y0, y1);
}

// Pixel rectangle [x0, x1) x [y0, y1) entirely owned already (or off screen)?
IWRAM_CODE static int rect_covered(s32 x0, s32 x1, s32 y0, s32 y1) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > VIEW_W) x1 = VIEW_W;
    if (y1 > VIEW_H) y1 = VIEW_H;
    if (x0 >= x1 || y0 >= y1) return 1;
    u32 mk[4]; s32 w0 = x0 >> 5, w1 = (x1 - 1) >> 5;
    for (s32 w = w0; w <= w1; w++)
        mk[w] = (w == w0 ? ~0u << (x0 & 31) : ~0u) & (w == w1 ? ~0u >> (31 - ((x1 - 1) & 31)) : ~0u);
    for (s32 y = y0; y < y1; y++) {
        const u32 *cw = cov[y];
        for (s32 w = w0; w <= w1; w++) if ((cw[w] & mk[w]) != mk[w]) return 0;
    }
    return 1;
}

static const Mat glow_mat = { glow_static, M_GLOW, 0, 1, 0 };
// One field triangle: camera transform, clip to the near plane and guard band, project.
__attribute__((noinline)) static void draw_glow(int i) {
    packed_decode_source=0;
    const s16 *g = &map_cur.glow[i * 15];
    CV p0[9], p1[9];
    for (int k = 0; k < 3; k++) {
        s32 rx = g[k * 3] - cam.x, ry = g[k * 3 + 1] - cam.y, rz = g[k * 3 + 2] - cam.z;
        p0[k] = (CV){ (rx * cs - rz * sn) >> 14, ry, (rx * sn + rz * cs) >> 14, g[9 + k * 2], g[10 + k * 2] };
    }
    CV *src = p0, *dst = p1, *sw;
    int n = 3;
    for (int pl = 0; pl < 5; pl++) { n = clip_plane(src, n, dst, pl); sw = src; src = dst; dst = sw; if (n < 3) return; }
    SV s[9];
    for (int k = 0; k < n; k++) project(&src[k], &s[k]);
    for (int k = 1; k + 1 < n; k++) { SV a = s[0], b = s[k], c = s[k + 1]; draw_tri(&a, &b, &c, cmap, &glow_mat); }
}

// Bin the map's field triangles near enough to matter (24 units) by their mid depth.
static void bin_glow(void) {
    nglow_t = nglow_r = 0;
    for (int i = 0; i < map_cur.n_glow && nitems < MAXITEMS; i++) {
        const s16 *g = &map_cur.glow[i * 15];
        s32 rx = (g[0] + g[3] + g[6]) / 3 - cam.x, rz = (g[2] + g[5] + g[8]) / 3 - cam.z;
        s32 cz = (rx * sn + rz * cs) >> 14;
        if (cz < -512 || cz > 24 * 256) continue;
        s32 bk = cz >> 5;
        if (bk < 0) bk = 0;
        if (bk >= NBUCKETS) bk = NBUCKETS - 1;
        item_ref[nitems] = 0x6000 | i;
        item_next[nitems] = bucket_head[bk];
        bucket_head[bk] = nitems++;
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
        for (s16 it = bucket_head[bk]; it >= 0; it = item_next[it]) {
            u16 ref = item_ref[it];
            if ((ref & 0xC000) == 0xC000) draw_dyn_tri(ref & 0x3FFF);
            else if (ref & 0x8000) {
                u32 q = timer_cycles();
                draw_billboard(&bbs[ref & 0x7FFF], bb_cz[ref & 0x7FFF]);
                prof_acc.avg_bb += timer_cycles() - q;
            } else if (ref & 0x4000) { if (ref & 0x2000) draw_glow(ref & 0x1FFF); else draw_streak(&spc[ref & 0x3FFF]); }
            else draw_world_tri(ref);
        }
    }
}

void render_end(void) {
    u32 t0 = timer_cycles();
    n_tris = n_pixels = 0;
    for (int i = 0; i < NBUCKETS; i++) bucket_head[i] = -1;
    clear_sky();
    dma3_fill32(cov, 0, VIEW_H * 4);
    u32 t1 = timer_cycles();
    set_cam_pvs();
    add_impostors();
    int nfar = bin_near();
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
    // No mesh consumer follows on these frames. Discard prior-frame tags only
    // after all mesh submissions are known; any mesh frame retains the old path.
    if(!ndv && !ndt)dma3_fill32((void *)PACKED_MASK_TAG_ADDR,0,PACKED_MASK_SLOTS*VIEW_MAX_H/2);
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
    draw_buckets(0, OCC_NEAR >> 5);
    u32 t3 = timer_cycles();
    for (int i = 0; i < nfar; i++) if (!cluster_hidden(far_clus[i])) bin_cluster(far_clus[i], 1);
    prof.binned = nitems;
    u32 t4 = timer_cycles();
    draw_buckets(OCC_NEAR >> 5, NBUCKETS);
    if (refr_y1 > refr_y0) refract_pass();
    glow_pass();
    u32 t5 = timer_cycles();
    prof.clear = t1 - t0; prof.transform = (t2 - t1) + (t4 - t3); prof.raster = (t3 - t2) + (t5 - t4);
    prof.tris_drawn = n_tris; prof.pixels = n_pixels;
}
