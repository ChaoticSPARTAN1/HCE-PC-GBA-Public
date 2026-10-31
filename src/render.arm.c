// World renderer: 120x80 logical view, one doubled byte per 16-bit write.
// Painter-ordered textured triangles in depth buckets, plus billboards.
// Hot paths are ARM code in IWRAM (this file is compiled with -marm).
#include "engine.h"
#include "map.h"
#include "vehicle.h"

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
static int nbb, nitems;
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
    dma3_fill32((void *)0x06009B00, 0, VIEW_H * 4);   // camo refract bits (see refr)
}

// Per-map caches, rebuilt when a match starts on another map (map_select).
// Triangle planes and cluster spheres are cooked into ROM (tools/pack_maps.py).
void render_map_load(void) {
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
    cam = *c;
    cs = fcos(cam.yaw); sn = fsin(cam.yaw);
    pitch_q4 = cam.pitch_px * 16;
    focal = cam.focal ? cam.focal : FOCAL;
    // Side planes x*f = +-60 z have norm sqrt(f^2 + 60^2); zoom narrows them.
    cull_kx = (s32)isqrt((u32)(focal * focal + 3600)) + 1;
    cam_pitch = cam.pitch_px;
    sc_t = 40 + cam.pitch_px; sc_b = 40 - cam.pitch_px;
    gy_t = GY + cam.pitch_px; gy_b = GY - cam.pitch_px;
    cull_kt = (s32)isqrt((u32)(focal * focal + sc_t * sc_t)) + 1;
    cull_kb = (s32)isqrt((u32)(focal * focal + sc_b * sc_b)) + 1;
    fb = target;
    nbb = 0; nitems = 0; nst = nsp = 0; ndv = ndt = ndm = ndi = 0;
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
    if (cz < NEAR * 4 || cz > FAR) return;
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
        if (cx * focal < -60 * cz) code |= C_SL;
        if (cx * focal > 60 * cz) code |= C_SR;
        if (yf > 40 * cz) code |= C_ST;
        if (yf < -40 * cz) code |= C_SB;
    } else {
        s32 xf = cx * focal;
        if (xf < -GX * cz) code |= C_GL;
        if (xf > GX * cz) code |= C_GR;
        if (yf > GY * cz) code |= C_GT;
        if (yf < -GY * cz) code |= C_GB;
        if (!code) {
            u32 r = recip(cz);
            s32 sx = 960 + (s32)(((long long)xf * 16 * r) >> 24);
            s32 sy = 640 - (s32)(((long long)yf * 16 * r) >> 24);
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
static s32 refr_y0 = VIEW_H, refr_y1;   // rows holding refract bits this frame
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
    u16 *row0 = fb + ystart * VIEW_W;
    for (const u32 *p = sp; p < se; p++) {
        u32 r = *p, ri = RUN_RI(r), y = ystart + ri;
        s32 x = RUN_X(r), e = x + RUN_N(r);
        u16 *d = row0 + ri * VIEW_W;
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
EWRAM_BSS volatile u16 dbg_glow_off;          // harness A/B (teleporttest shots): skip the glow pass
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
    u16 *row0 = fb + ystart * VIEW_W;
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
            u16 *d = row0 + RUN_RI(r) * VIEW_W;
            for (x += (x ^ y) & 1; x < e; x += 2) { d[x] = col; cw[x >> 5] |= 1u << (x & 31); }
        }
        return;
    }
    if (m->mode == M_FLAT || (npix <= TINY_PX && m->mode < M_WATER)) {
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
            u16 *d = row0 + RUN_RI(r) * VIEW_W + RUN_X(r), *e = d + RUN_N(r);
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
    if (m->mode >= M_WATER) {
        s32 g[6] = { ubase + water_su, vbase + water_sv, dudx, dvdx, dudy, dvdy };
        water_fill(sp, s, ystart, g, tex, cm);           // (glow fields branch off in there: IWRAM is short)
    } else if (m->mode == M_TEX) {
        // u and v packed in one register: u 6.10 in the top half, v 6.10 in the
        // bottom. A v wrap carries 1/1024 texel into u, which is invisible, and
        // the texel address is then two ALU ops. Pixels go out in aligned pairs.
        u32 dP = ((u32)(dudx >> 6) << 16) + (u32)(dvdx >> 6);
        for (u32 *p = sp; p < s; p++) {
            u32 r = *p, ri = RUN_RI(r), xs = RUN_X(r);
            u16 *d = row0 + ri * VIEW_W + xs; s32 n = RUN_N(r);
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
            u16 *d = row0 + ri * VIEW_W + x;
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
            fb[py * VIEW_W + px] = c | (c << 8);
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
            fb[qy * VIEW_W + qx] = cc | (cc << 8);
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
    s32 xa = 960 + (s32)(((long long)A[0] * fq * ra) >> 24), ya = 640 + pitch_q4 - (s32)(((long long)A[1] * fq * ra) >> 24);
    s32 xb = 960 + (s32)(((long long)B[0] * fq * rb) >> 24), yb = 640 + pitch_q4 - (s32)(((long long)B[1] * fq * rb) >> 24);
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
IWRAM_CODE __attribute__((noclone)) static int clip_plane(CV *in, int n, CV *out, int plane) {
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

IWRAM_CODE static void project(const CV *c, SV *s) {
    u32 r = recip(c->cz);
    s->x = 960 + (s32)(((long long)c->cx * focal * 16 * r) >> 24);
    s->y = 640 + pitch_q4 - (s32)(((long long)c->cy * focal * 16 * r) >> 24);
    s->u = c->u; s->v = c->v;
}

// ---------------------------------------------------------------- triangles
IWRAM_CODE static void draw_world_tri(int ti) {
    const s16 *w = &world_tris[ti * 10];
    TVert *A = &tv[w[0]], *B = &tv[w[1]], *C = &tv[w[2]];
    const Mat *m = &mats[w[3] & 0xFF];
    s32 light = (w[3] >> 8) & 0xFF;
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
        draw_tri(&a, &b, &c, cm, m);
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
    for (int i = 1; i + 1 < n; i++) { SV a = s[0], b = s[i], c = s[i + 1]; draw_tri(&a, &b, &c, cm, m); }
}

// ---------------------------------------------------------------- vehicle meshes
// Camera-space vertex -> screen and outcodes (as xform; ROM copy for meshes).
// Thumb: these run from ROM, where 16-bit fetches beat ARM's two per instruction.
#define ROM_THUMB __attribute__((target("thumb"), noinline))
#define VEH_LOD_FAR  (8 * 256)           // beyond: the far mesh
#define VEH_DRAW_FAR (40 * 256)          // beyond: not drawn (a Warthog is ~5 px wide there)
ROM_THUMB static void dxform(TVert *t, s32 cx, s32 ry, s32 cz) {
    t->cx = cx; t->cy = ry; t->cz = cz;
    u32 code = 0;
    s32 yf = ry * focal - cam_pitch * cz;
    if (cz < NEAR) {
        code = C_NEAR;
        if (cx * focal < -60 * cz) code |= C_SL;
        if (cx * focal > 60 * cz) code |= C_SR;
        if (yf > 40 * cz) code |= C_ST;
        if (yf < -40 * cz) code |= C_SB;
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
            s32 sx = 960 + ((xf * r) >> 18);
            s32 sy = 640 - ((yf * r) >> 18);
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
ROM_THUMB void render_mesh(const MeshInst *mi) {
    const VehMesh *m = mi->mesh;
    if (!mi->tex) return;
    u32 q0 = timer_cycles();
    s32 rx = mi->x - cam.x, ry = mi->y - cam.y, rz = mi->z - cam.z;
    s32 ccz = (rx * sn + rz * cs) >> 14, ccx = (rx * cs - rz * sn) >> 14;
    s32 rad = m->radius > m->height ? m->radius : m->height;
    if (ccz + rad < NEAR || ccz - rad > VEH_DRAW_FAR) return;
    if (ccx * focal - ccz * 60 > rad * cull_kx || -ccx * focal - ccz * 60 > rad * cull_kx) return;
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
            mt->tex = mi->tex + k * 4096; mt->mode = M_TEX; mt->full = 0; mt->flat = 0;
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

// One billboard row of a camouflaged actor or an overlay (ROM: rare, and IWRAM
// is kept for the stack). 1..4: active camo, the sprite keeps mode-1 of every
// 4 pixels (2x2 ordered dither) and marks the rest for refract_pass (1 = full
// camo, 4 = nearly revealed); 5: one sprite pixel in 4 only, the others left
// to whatever is behind (a subtle overlay).
__attribute__((noinline)) static void refract_row(u32 mode, s32 y, s32 x0, s32 x1, s32 u, s32 du, const u8 *src, const u16 *cm, const u8 *rm, u32 team, u16 *d) {
    static const u8 order[4] = { 0, 2, 3, 1 };
    u32 *cw = cov[y], *rw = refr[y];
    u32 keep = mode == 5 ? 1 : mode - 1;
    for (s32 x = x0; x < x1; x++, u += du, d++) {
        u32 bit = 1u << (x & 31);
        if (cw[x >> 5] & bit) continue;
        u32 tx = src[u >> 16];
        if (!tx) continue;
        if (order[(x & 1) | ((y & 1) << 1)] < keep) { tx = tx < 4 ? tx + team : rm[tx]; *d = cm[tx]; cw[x >> 5] |= bit; }
        else if (mode != 5) rw[x >> 5] |= bit;
    }
    if (mode != 5) {
        if (y < refr_y0) refr_y0 = y;
        if (y >= refr_y1) refr_y1 = y + 1;
    }
}

IWRAM_CODE static void draw_billboard(const Billboard *b, s32 cz) {
    s32 rx = b->x - cam.x, ry = b->y - cam.y, rz = b->z - cam.z;
    s32 cx = (rx * cs - rz * sn) >> 14;
    u32 r = recip(cz);
    s32 sx = 60 * 16 + (s32)(((long long)cx * focal * 16 * r) >> 24);
    s32 sy_feet = 640 + pitch_q4 - (s32)(((long long)ry * focal * 16 * r) >> 24);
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
    s32 light = b->bright ? 15 : 13 - (cz >> 10);
    if (light < 2) light = 2;
    const u16 *cm = &cmap[light << 8];
    const u8 *rm = b->rows ? imp_remap : spr_remap;
    const u8 *base = b->sheet + b->frame_y * b->fh * b->sheet_w + b->frame_x * b->fw;
    u32 team = 16 + b->team * 4 - 1;
    s32 v = v0;
    // Cooked per-row opaque column spans (impostors): pixels per texel in Q16.
    u32 ppt = b->rows ? (u32)(0xFFFFFFFFu / (u32)du) : 0;
    s32 xl = x0, xr = x1;
    for (s32 y = y0; y < y1; y++, v += dv) {
        const u8 *src = base + (v >> 16) * b->sheet_w;
        s32 u = u0;
        if (ppt) {                                     // skip the transparent margins of this row
            const u8 *rr = &b->rows[(v >> 16) * 2];
            if (rr[0] >= rr[1]) continue;
            s32 a = (s32)(((long long)(((s32)rr[0] << 16) - u0) * ppt) >> 32), e = (s32)(((long long)(((s32)rr[1] << 16) - u0) * ppt) >> 32) + 2;
            x0 = xl + (a > 0 ? a : 0); x1 = xl + e;
            if (x1 > xr) x1 = xr;
            u = u0 + (x0 - xl) * du;
        }
        u16 *d = fb + y * VIEW_W + x0;
        u32 *cw = cov[y];
        if (b->refract) { refract_row(b->refract, y, x0, x1, u, du, src, cm, rm, team, d); continue; }
        for (s32 x = x0; x < x1; x++, u += du, d++) {
            u32 bit = 1u << (x & 31);
            if (cw[x >> 5] & bit) continue;              // a nearer surface owns it
            u32 tx = src[u >> 16];
            if (!tx) continue;
            tx = tx < 4 ? tx + team : rm[tx];
            *d = cm[tx];
            cw[x >> 5] |= bit;
        }
    }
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
        u16 *d = fb + y * VIEW_W;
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

static void clear_sky_pano(void) {
    s32 c0 = (s32)(((u32)cam.yaw * WORLD_SKY_W) >> 16);           // column at the view centre
    s32 r0 = WORLD_SKY_HORIZON - VIEW_H / 2 - cam.pitch_px;        // panorama row of view row 0
    if (focal == FOCAL) {
        s32 col = c0 - VIEW_W / 2;
        if (col < 0) col += WORLD_SKY_W;
        s32 n1 = WORLD_SKY_W - col < VIEW_W ? WORLD_SKY_W - col : VIEW_W;
        for (int y = 0; y < VIEW_H; y++) {
            s32 r = sky_row(r0 + y);
            const u16 *src = &world_sky[r * WORLD_SKY_W];
            u16 *d = fb + y * VIEW_W;
            REG_DMA3SAD = (u32)(src + col); REG_DMA3DAD = (u32)d; REG_DMA3CNT = DMA_ENABLE | n1;
            if (n1 < VIEW_W) { REG_DMA3SAD = (u32)src; REG_DMA3DAD = (u32)(d + n1); REG_DMA3CNT = DMA_ENABLE | (VIEW_W - n1); }
        }
        return;
    }
    u32 step = (FOCAL * recip_tab[focal]) >> 8;                      // 86/focal in Q16
    u32 u0 = ((u32)c0 << 16) - VIEW_W / 2 * step + ((u32)WORLD_SKY_W << 16);
    s32 prev_r = -1; const u16 *prev_d = 0;
    for (int y = 0; y < VIEW_H; y++) {
        s32 r = sky_row(WORLD_SKY_HORIZON + (s32)(((y - VIEW_H / 2 - cam.pitch_px) * (s32)step) >> 16));
        u16 *d = fb + y * VIEW_W;
        if (r == prev_r) {           // zoomed: view rows sharing a panorama row copy the one already built
            REG_DMA3SAD = (u32)prev_d; REG_DMA3DAD = (u32)d; REG_DMA3CNT = DMA_ENABLE | DMA_32 | (VIEW_W / 2);
            continue;
        }
        prev_r = r; prev_d = d;
        const u16 *src = &world_sky[r * WORLD_SKY_W];
        u32 u = u0;
        for (int x = 0; x < VIEW_W; x++, u += step) {
            u32 c = u >> 16;
            while (c >= WORLD_SKY_W) c -= WORLD_SKY_W;
            d[x] = src[c];
        }
    }
}
// No panorama: the gradient in the sky palette range (ROM code: IWRAM is full).
static void clear_sky_grad(void) {
    u32 *d = (u32 *)fb;
    for (int y = 0; y < VIEW_H; y++) {
        s32 r = y - pitch_q4 / 16;
        s32 i = 1 + (r < 0 ? 0 : (r * 14 * 1261) >> 16);    // r * 14 / 52
        if (i > 15) i = 15;
        u32 c = i | (i << 8); c |= c << 16;
        for (int x = 0; x < VIEW_W / 2; x += 4) { d[0] = c; d[1] = c; d[2] = c; d[3] = c; d += 4; }
        // VIEW_W/2 = 60 words, 60 % 4 == 0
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
EWRAM_BSS static u16 far_clus[MAP_MAX_CLUSTERS];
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
static void set_cam_pvs(void) {
    static const unsigned int all_vis[MAP_MAX_PVS_WORDS] = { [0 ... MAP_MAX_PVS_WORDS - 1] = 0xFFFFFFFF };
    cam_pvs = all_vis;
    s32 pcx = (cam.x - PVS_X0) >> map_cur.pvs_shift, pcz = (cam.z - PVS_Z0) >> map_cur.pvs_shift;   // view cells (1-4 units)
    if (pcx >= 0 && pcz >= 0 && pcx < PVS_W && pcz < PVS_H) cam_pvs = &world_pvs[world_pvs_index[pcz * PVS_W + pcx] * PVS_WORDS];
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
    const unsigned int *pvs = &world_pvs[world_pvs_index[pcz * PVS_W + pcx] * PVS_WORDS];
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
        if (ccx * focal - ccz * 60 > rad * cull_kx) continue;
        if (-ccx * focal - ccz * 60 > rad * cull_kx) continue;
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
    s32 x0 = 60 + (s32)(((long long)xl * focal * (xl < 0 ? rn : rf)) >> 24) - 1;
    s32 x1 = 60 + (s32)(((long long)xr * focal * (xr > 0 ? rn : rf)) >> 24) + 2;
    s32 y0 = 40 + cam.pitch_px - (s32)(((long long)yt * focal * (yt > 0 ? rn : rf)) >> 24) - 1;
    s32 y1 = 40 + cam.pitch_px - (s32)(((long long)yb * focal * (yb < 0 ? rn : rf)) >> 24) + 2;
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
static void glow_pass(void) {
    if (!nglow_r || !map_cur.glow_lut || dbg_glow_off) return;
    s32 su = -(s32)(vblank_count * 6990u), sv = (s32)(vblank_count * 11651u);   // 64 texels in 600 / 360 VBlanks (Q16)
    for (int r = 0; r < nglow_r; r++) {
        u32 run = glow_runs[r], ri = RUN_RI(run);
        const s32 *g = glow_g[glow_rt[r]];
        s32 x = RUN_X(run), e = x + RUN_N(run);
        u16 *d = fb + (glow_y0[glow_rt[r]] + ri) * VIEW_W;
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
    for (int i = 0; i < nbb && nitems < MAXITEMS; i++) {
        s32 bk = (bb_cz[i] >> 5) - bbs[i].zbias;
        if (bk < 0) bk = 0;
        if (bk >= NBUCKETS) bk = NBUCKETS - 1;
        item_ref[nitems] = 0x8000 | i;
        item_next[nitems] = bucket_head[bk];
        bucket_head[bk] = nitems++;
    }
    bin_glow();
    for (int i = 0; i < ndt && nitems < MAXITEMS; i++) {   // vehicle triangles
        item_ref[nitems] = 0xC000 | i;
        item_next[nitems] = bucket_head[dtri[i].bk];
        bucket_head[dtri[i].bk] = nitems++;
    }
    if (ndt) dbg_veh_cyc[2]++;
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
