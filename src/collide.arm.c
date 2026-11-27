// Collision against the cooked Battle Creek collision BSP surfaces.
// Positions Q8, normals Q12, plane d Q8. ARM code in IWRAM.
#include <stddef.h>
#include "engine.h"
#include "map.h"
#include "art_data.h"

#define WALKABLE_NY 2867            // 0.70 in Q12
#define STEP 64                     // 0.25 units

// Per-query dedup, one bit per collision tri. Placed at 0x06012A00 in 2-cycle
// transient VRAM: strictly ABOVE hud.c VM_RELOAD_STAGE (0x0600EB00 + VM_MAX_TILES*32)
// and BELOW render runs (0x06013600). Overlaps only render_end's dtri, never live
// during sim_tick or veh_camera; cleared once per frame AFTER video_flip().
#define SEEN_MAX 96
#define TRI_SEEN_BASE  0x06012A00u
#define TRI_SEEN_WORDS ((MAP_MAX_COL_TRIS + 31) >> 5)
#define tri_seen   ((u32 *)TRI_SEEN_BASE)
#define seen_words ((u16 *)(TRI_SEEN_BASE + TRI_SEEN_WORDS * 4))
_Static_assert(0x0600EB00u + VM_MAX_TILES * 32u <= TRI_SEEN_BASE, "tri_seen disjoint from hud VM_RELOAD_STAGE");
_Static_assert(TRI_SEEN_BASE + TRI_SEEN_WORDS * 4 + SEEN_MAX * 2 <= 0x06013600u, "tri_seen fits below runs");
static u16 nseen;

static inline __attribute__((always_inline)) void seen_clear(void) {   // inlined: ray_cast runs from IWRAM
    if (!nseen) return;
    if (nseen > SEEN_MAX) {
        dma3_fill32(tri_seen, 0, (COL_TRIS + 31) >> 5);
    } else {
        for (int i = 0; i < nseen; i++) tri_seen[seen_words[i]] = 0;
    }
    nseen = 0;
}

void collide_scratch_reset(void) {
    u32 n = (COL_TRIS + 31) >> 5;
    if (n) dma3_fill32(tri_seen, 0, n);
    nseen = 0;
}

void collide_map_load(void) {
    dma3_fill32(tri_seen, 0, TRI_SEEN_WORDS);
    nseen = 0;
}

typedef struct { const s16 *a, *b, *c; s32 nx, ny, nz, d; u32 flags; } CTri;

static inline __attribute__((always_inline)) const u16 *cell_list(s32 x, s32 z, int *count) {
    s32 cx = (x - COL_GRID_X0) >> 8, cz = (z - COL_GRID_Z0) >> 8;
    if ((u32)cx >= (u32)COL_GRID_W || (u32)cz >= (u32)COL_GRID_H) { *count = 0; return 0; }
    int c = cz * COL_GRID_W + cx;
    const u16 *record = &col_cell_list[col_cell_start[c]];
    *count = *record;
    return record + 1;
}

static inline __attribute__((always_inline)) s32 plane_dist(const CTri *t, s32 x, s32 y, s32 z) {
    return ((t->nx * x + t->ny * y + t->nz * z) >> 12) - t->d;
}

// Inside test for a point on the triangle's plane, using the dominant axis.
IWRAM_CODE static int inside(const CTri *t, s32 x, s32 y, s32 z) {
    s32 anx = t->nx < 0 ? -t->nx : t->nx, any = t->ny < 0 ? -t->ny : t->ny, anz = t->nz < 0 ? -t->nz : t->nz;
    s32 p0, p1, a0, a1, b0, b1, c0, c1;
    if (any >= anx && any >= anz) {
        p0 = x; p1 = z;
        a0 = t->a[0]; a1 = t->a[2]; b0 = t->b[0]; b1 = t->b[2]; c0 = t->c[0]; c1 = t->c[2];
    } else if (anx >= anz) {
        p0 = y; p1 = z;
        a0 = t->a[1]; a1 = t->a[2]; b0 = t->b[1]; b1 = t->b[2]; c0 = t->c[1]; c1 = t->c[2];
    } else {
        p0 = x; p1 = y;
        a0 = t->a[0]; a1 = t->a[1]; b0 = t->b[0]; b1 = t->b[1]; c0 = t->c[0]; c1 = t->c[1];
    }
    if ((p0 < a0 && p0 < b0 && p0 < c0) || (p0 > a0 && p0 > b0 && p0 > c0)) return 0;
    if ((p1 < a1 && p1 < b1 && p1 < c1) || (p1 > a1 && p1 > b1 && p1 > c1)) return 0;
    s32 e0 = (b0 - a0) * (p1 - a1) - (b1 - a1) * (p0 - a0);
    s32 e1 = (c0 - b0) * (p1 - b1) - (c1 - b1) * (p0 - b0);
    s32 e2 = (a0 - c0) * (p1 - c1) - (a1 - c1) * (p0 - c0);
    return (e0 >= 0 && e1 >= 0 && e2 >= 0) || (e0 <= 0 && e1 <= 0 && e2 <= 0);
}

// Highest floor at (x, z) not above y. Walkable tris win; where none covers the
// point, a steep upward face (a creek bank dropping below the floor level) is
// the fallback, so a body that steps onto one stands on it instead of falling
// through: it is below the wall spheres, and was otherwise invisible.
#define STEEP_NY 512
// Exact truncating num / ny without a ROM divide call: reciprocal estimate,
// then fix up the last unit (ny is 512..4096, Q12). Out-of-line in IWRAM so
// col_floor's hot triangle rejection loop keeps x/y/z/tris/verts in registers.
IWRAM_CODE __attribute__((noinline, optimize("Os")))
static s32 col_floor_height(const s16 *w, s32 x, s32 z, s32 ny) {
    s32 nx = w[3], nz = w[5];
    s32 d = (s32)(((u32)(u16)w[6]) | ((u32)(u16)w[7] << 16));
    s32 num = (d << 12) - nx * x - nz * z;
    u32 an = num < 0 ? (u32)(-num) : (u32)num, q;
    if (ny >= 4096) q = an >> 12;
    else {
        q = (u32)(((unsigned long long)an * recip_tab[ny]) >> 24);
        while ((q + 1) * (u32)ny <= an) q++;
        while (q * (u32)ny > an) q--;
    }
    return num < 0 ? -(s32)q : (s32)q;
}

IWRAM_CODE __attribute__((optimize("O2"))) int col_floor(s32 x, s32 y, s32 z, s32 *out_y, s16 *out_ny) {
    int n; const u16 *l = cell_list(x, z, &n);
    if (!n) return 0;
    const s16 *const tris = col_tris;
    const s16 *const verts = col_verts;
    const u16 *const le = l + n;
    s32 best = -0x7FFFFFFF; int found = 0; s32 bny = 4096;
    s32 sbest = -0x7FFFFFFF; int sfound = 0; s32 sny = 0;
    for (; l < le; l++) {
        const s16 *w = &tris[*l * 10];
        s32 ny = w[4];
        int steep = ny < WALKABLE_NY;                  // read the normal before anything else
        if (steep && (ny < STEEP_NY || found)) continue;
        const s16 *va = &verts[w[0] * 3], *vb = &verts[w[1] * 3], *vc = &verts[w[2] * 3];
        s32 a0 = va[0], b0 = vb[0], c0 = vc[0];
        if ((x < a0 && x < b0 && x < c0) || (x > a0 && x > b0 && x > c0)) continue;
        s32 a1 = va[2], b1 = vb[2], c1 = vc[2];
        if ((z < a1 && z < b1 && z < c1) || (z > a1 && z > b1 && z > c1)) continue;
        s32 ay = va[1], by = vb[1], cy = vc[1];
        if (ay > y && by > y && cy > y) continue;
        if (!steep && found && ay <= best && by <= best && cy <= best) continue;
        s32 e0 = (b0 - a0) * (z - a1) - (b1 - a1) * (x - a0);
        s32 e1 = (c0 - b0) * (z - b1) - (c1 - b1) * (x - b0);
        s32 e2 = (a0 - c0) * (z - c1) - (a1 - c1) * (x - c0);
        if (!((e0 >= 0 && e1 >= 0 && e2 >= 0) || (e0 <= 0 && e1 <= 0 && e2 <= 0))) continue;
        s32 h = col_floor_height(w, x, z, ny);
        if (steep) { if (h <= y && h > sbest) { sbest = h; sfound = 1; sny = ny; } }
        else if (h <= y && h > best) { best = h; found = 1; bny = ny; }
    }
    if (!found && sfound) { best = sbest; bny = sny; found = 1; }
    if (found) { *out_y = best; if (out_ny) *out_ny = bny; }
    return found;
}

// Push one sphere out of the candidate non-floor surfaces.
IWRAM_CODE __attribute__((optimize("Os"))) static int push_sphere(s32 *px, s32 *py, s32 *pz, s32 r, const CTri *l, int n) {
    int moved = 0;
    s32 r2 = r * r;
    for (int k = 0; k < n; k++) {
        const CTri *tp = &l[k];
        s32 x = *px, y = *py, z = *pz;
        s32 dist = plane_dist(tp, x, y, z);
        if (dist >= r || dist <= -r) continue;
        if (dist < 0 && !(tp->flags & 1)) continue;   // only two-sided surfaces push from behind
        s32 qx = x - ((tp->nx * dist) >> 12), qy = y - ((tp->ny * dist) >> 12), qz = z - ((tp->nz * dist) >> 12);
        if (inside(tp, qx, qy, qz)) {
            s32 push = (dist >= 0 ? r - dist : -r - dist);
            *px += (tp->nx * push) >> 12; *py += (tp->ny * push) >> 12; *pz += (tp->nz * push) >> 12;
            moved = 1;
            continue;
        }
        // Closest point on the edges.
        const s16 *v[4] = { tp->a, tp->b, tp->c, tp->a };
        s32 bestd = r2, bx = 0, by = 0, bz = 0; int hit = 0;
        for (int e = 0; e < 3; e++) {
            s32 ax = v[e][0], ay = v[e][1], az = v[e][2];
            s32 ex = v[e + 1][0] - ax, ey = v[e + 1][1] - ay, ez = v[e + 1][2] - az;
            s32 len2 = ex * ex + ey * ey + ez * ez;
            if (len2 <= 0) continue;
            s32 dp = (x - ax) * ex + (y - ay) * ey + (z - az) * ez;
            s32 cx, cy, cz;
            if (dp <= 0) { cx = ax; cy = ay; cz = az; }
            else if (dp >= len2) { cx = ax + ex; cy = ay + ey; cz = az + ez; }
            else {
                s32 tq = frac_q(dp, len2, 12);
                cx = ax + ((ex * tq) >> 12); cy = ay + ((ey * tq) >> 12); cz = az + ((ez * tq) >> 12);
            }
            s32 dx = x - cx, dy = y - cy, dz = z - cz;
            s32 d2 = dx * dx + dy * dy + dz * dz;
            if (d2 < bestd) { bestd = d2; bx = dx; by = dy; bz = dz; hit = 1; }
        }
        if (hit) {
            u32 d = 0;                                  // isqrt(bestd < r*r < 2^16) in 8 ARM steps
            for (u32 bit = 128; bit; bit >>= 1) if ((d + bit) * (d + bit) <= (u32)bestd) d += bit;
            if (d == 0) continue;
            // push / d in Q12 from the reciprocal table (d < r < 4096).
            s32 kk = (s32)(((u32)(r - d) * recip_tab[d]) >> 12);
            *px += (bx * kk) >> 12; *py += (by * kk) >> 12; *pz += (bz * kk) >> 12;
            moved = 1;
        }
    }
    return moved;
}

// *on_ground in: 1 = the body may be pushed down by a ceiling (airborne and
// moving up). On the ground the upper sphere touching an overhanging bank must
// not lower the feet below the floor.
IWRAM_CODE __attribute__((optimize("Os"))) void col_slide(V3 *p, s32 radius, s32 height, int *on_ground) {
    int ceiling = *on_ground;
    // Gather the walls near the capsule once, decoded: the four sphere pushes
    // below then walk a handful of tris instead of the whole cell (the cell
    // pad 0.3 > radius keeps the start cell valid while the pushes move us).
    int n; const u16 *l = cell_list(p->x, p->z, &n);
    if (!n) return;
    // EWRAM: 1152 B off the stack (col_slide is never re-entered). It shares game.c's plan_path open list
    // (never live at the same time): EWRAM budget.
    extern u16 nav_open[]; CTri *const cand = (CTri *)nav_open; int nc = 0;
    _Static_assert(sizeof(CTri) * 32 <= (((MAP_MAX_NAV_NODES > MAP_MAX_CLUSTERS ? MAP_MAX_NAV_NODES : MAP_MAX_CLUSTERS) > 576 ? (MAP_MAX_NAV_NODES > MAP_MAX_CLUSTERS ? MAP_MAX_NAV_NODES : MAP_MAX_CLUSTERS) : 576) * 2), "col_slide cand: shared scratch too small");
    const s16 *const tris = col_tris;
    const s16 *const verts = col_verts;
    s32 px = p->x, pz = p->z;
    s32 lim = radius * 3, yb = p->y + STEP + radius, yt = p->y + height - radius;
    for (int k = 0; k < n && nc < 32; k++) {
        const s16 *w = &tris[l[k] * 10];
        s32 ny = w[4];
        if (ny >= WALKABLE_NY) continue;
        s32 nx = w[3], nz = w[5];
        s32 d = (s32)(((u32)(u16)w[6]) | ((u32)(u16)w[7] << 16));
        s32 h = nx * px + nz * pz;
        s32 d1 = ((h + ny * yb) >> 12) - d, d2 = ((h + ny * yt) >> 12) - d;
        if ((d1 >= lim && d2 >= lim) || (d1 <= -lim && d2 <= -lim)) continue;
        const s16 *va = &verts[w[0] * 3], *vb = &verts[w[1] * 3], *vc = &verts[w[2] * 3];
        // Bounding box against the capsule (with slack for the pushes' motion).
        s32 x0 = va[0], x1 = x0;
        if (vb[0] < x0) x0 = vb[0]; else if (vb[0] > x1) x1 = vb[0];
        if (vc[0] < x0) x0 = vc[0]; else if (vc[0] > x1) x1 = vc[0];
        if (px < x0 - lim || px > x1 + lim) continue;
        s32 z0 = va[2], z1 = z0;
        if (vb[2] < z0) z0 = vb[2]; else if (vb[2] > z1) z1 = vb[2];
        if (vc[2] < z0) z0 = vc[2]; else if (vc[2] > z1) z1 = vc[2];
        if (pz < z0 - lim || pz > z1 + lim) continue;
        s32 y0 = va[1], y1 = y0;
        if (vb[1] < y0) y0 = vb[1]; else if (vb[1] > y1) y1 = vb[1];
        if (vc[1] < y0) y0 = vc[1]; else if (vc[1] > y1) y1 = vc[1];
        if (yb - lim > y1 || yt + lim < y0) continue;
        CTri *t = &cand[nc++];
        t->a = va; t->b = vb; t->c = vc;
        t->nx = nx; t->ny = ny; t->nz = nz; t->d = d; t->flags = w[8];
    }
    if (!nc) return;
    for (int it = 0; it < 2; it++) {
        s32 x = p->x, y = p->y + STEP + radius, z = p->z;
        int moved = push_sphere(&x, &y, &z, radius, cand, nc);
        p->x = x; p->z = z;
        s32 y2 = p->y + height - radius;
        x = p->x; z = p->z;
        moved |= push_sphere(&x, &y2, &z, radius, cand, nc);
        p->x = x; p->z = z;
        if (ceiling && y2 < p->y + height - radius) p->y += y2 - (p->y + height - radius);   // ceiling pushes down
        if (!moved) break;                          // no contact: a second pass would change nothing
    }
}

// Rare crossing path (~2% of triangles where da >= 0 && db < 0): out-of-line in
// IWRAM so ray_cast_q's hot plane-rejection loop stays completely register-clean.
typedef struct {
    s32 ax, ay, az, dx, dy, dz;
    s32 best_t;
    V3 *hit, bn;
    int found, any;
    const s16 *verts;
} RayHitCtx;

__attribute__((target("arm"), noinline, optimize("Os")))
static int ray_hit_tri(RayHitCtx *rc, const s16 *w, s32 tnx, s32 tny, s32 tnz, s32 da, s32 db) {
    s32 tq = frac_q(da, da - db, 15);
    if (tq >= rc->best_t) return 0;
    s32 hx = rc->ax + (s32)(((long long)rc->dx * tq) >> 15);
    s32 hy = rc->ay + (s32)(((long long)rc->dy * tq) >> 15);
    s32 hz = rc->az + (s32)(((long long)rc->dz * tq) >> 15);
    const s16 *verts = rc->verts;
    CTri t = { &verts[w[0] * 3], &verts[w[1] * 3], &verts[w[2] * 3], tnx, tny, tnz, 0, 0 };
    if (!inside(&t, hx, hy, hz)) return 0;
    if (rc->any) return 1;
    rc->best_t = tq; rc->found = 1;
    rc->hit->x = hx; rc->hit->y = hy; rc->hit->z = hz;
    rc->bn.x = tnx; rc->bn.y = tny; rc->bn.z = tnz;
    return 0;
}

typedef struct {
    s32 ax, ay, az;        // 0, 4, 8
    s32 bx, by, bz;        // 12, 16, 20
    const s16 *tris;       // 24
    u32 seen_base;         // 28 (0 on single-cell rays, TRI_SEEN_BASE on multi-cell)
    const s16 *w;          // 32
    s32 tnx, tny, tnz;     // 36, 40, 44
    s32 da, db;            // 48, 52
    u16 *seen_w;           // 56
    u16 *nseen_p;          // 60
} RayScan;
_Static_assert(offsetof(RayScan, tris) == 24 && offsetof(RayScan, seen_base) == 28 &&
               offsetof(RayScan, w) == 32 && offsetof(RayScan, tnx) == 36 &&
               offsetof(RayScan, da) == 48 && offsetof(RayScan, db) == 52 &&
               offsetof(RayScan, seen_w) == 56 && offsetof(RayScan, nseen_p) == 60, "RayScan asm layout");

// Zero-spill ARM assembly triangle plane scanner (~160 B IWRAM).
// Scans [l, le) for the next unseen triangle with da >= 0 && db < 0; returns
// updated l (pointing after that entry) with rs->{w,tnx,tny,tnz,da,db} populated,
// or 0 when the cell finishes. 100% bit-identical to the C loop.
IWRAM_CODE __attribute__((noinline, naked))
static const u16 *ray_scan_cell(const u16 *l, const u16 *le, RayScan *rs) {
    (void)l; (void)le; (void)rs;
    __asm__ volatile(
        "  push  {r4-r11, lr}\n"
        "  ldmia r2, {r4, r5, r6}\n"           // r4=ax, r5=ay, r6=az
        "  ldr   r7, [r2, #24]\n"              // r7=tris
        "  ldr   r8, [r2, #28]\n"              // r8=seen_base (or 0)
        "1:\n"
        "  cmp   r0, r1\n"
        "  bcs   9f\n"
        "  ldrh  r3, [r0], #2\n"               // r3 = ti = *l++
        "  cmp   r8, #0\n"
        "  beq   3f\n"                         // single-cell: skip tri_seen
        "  mov   r9, r3, lsr #5\n"             // widx = ti >> 5
        "  ldr   r10, [r8, r9, lsl #2]\n"      // sv = seen[widx] (2-cycle VRAM)
        "  and   r11, r3, #31\n"
        "  mov   r12, #1\n"
        "  mov   r12, r12, lsl r11\n"          // bit = 1u << (ti & 31)
        "  tst   r10, r12\n"
        "  bne   1b\n"                         // already seen -> reject!
        "  cmp   r10, #0\n"
        "  orrne r10, r10, r12\n"
        "  strne r10, [r8, r9, lsl #2]\n"
        "  bne   3f\n"
        "  ldr   r11, [r2, #60]\n"             // &nseen
        "  ldrh  lr, [r11]\n"
        "  cmp   lr, #96\n"                    // SEEN_MAX
        "  ldrcc r10, [r2, #56]\n"             // seen_words
        "  movcc lr, lr, lsl #1\n"
        "  strcch r9, [r10, lr]\n"
        "  movcc lr, lr, lsr #1\n"
        "  add   lr, lr, #1\n"
        "  strh  lr, [r11]\n"
        "  str   r12, [r8, r9, lsl #2]\n"      // sv was 0 -> store bit
        "3:\n"
        "  add   r3, r3, r3, lsl #2\n"         // ti * 5
        "  add   r3, r7, r3, lsl #2\n"         // r3 = w = &tris[ti * 10]
        "  ldrsh r9,  [r3, #6]\n"              // tnx
        "  ldrsh r10, [r3, #8]\n"              // tny
        "  ldrsh r11, [r3, #10]\n"             // tnz
        "  mul   r12, r9, r4\n"                // tnx * ax
        "  mla   r12, r10, r5, r12\n"          // + tny * ay
        "  mla   r12, r11, r6, r12\n"          // + tnz * az
        "  mov   r12, r12, asr #12\n"
        "  ldrh  lr, [r3, #12]\n"              // pd low 16
        "  sub   r12, r12, lr\n"
        "  ldrh  lr, [r3, #14]\n"              // pd high 16
        "  subs  r12, r12, lr, lsl #16\n"      // da = (dot_a >> 12) - pd
        "  bmi   1b\n"                         // da < 0 -> reject!
        "  str   r12, [r2, #48]\n"             // save da
        "  ldr   lr, [r2, #12]\n"              // bx
        "  mul   r12, r9, lr\n"                // tnx * bx
        "  ldr   lr, [r2, #16]\n"              // by
        "  mla   r12, r10, lr, r12\n"          // + tny * by
        "  ldr   lr, [r2, #20]\n"              // bz
        "  mla   r12, r11, lr, r12\n"          // + tnz * bz
        "  mov   r12, r12, asr #12\n"
        "  ldrh  lr, [r3, #12]\n"
        "  sub   r12, r12, lr\n"
        "  ldrh  lr, [r3, #14]\n"
        "  subs  r12, r12, lr, lsl #16\n"      // db = (dot_b >> 12) - pd
        "  bpl   1b\n"                         // db >= 0 -> reject!
        "  str   r3,  [r2, #32]\n"             // w
        "  str   r9,  [r2, #36]\n"             // tnx
        "  str   r10, [r2, #40]\n"             // tny
        "  str   r11, [r2, #44]\n"             // tnz
        "  str   r12, [r2, #52]\n"             // db
        "  pop   {r4-r11, pc}\n"               // return updated l (non-zero)
        "9:\n"
        "  mov   r0, #0\n"
        "  pop   {r4-r11, pc}\n"
        ::: "memory");
}

// First front-facing surface hit along a->b (any = stop at the first hit, for
// LOS). Walks the XZ grid cell by cell (exact supercover order, no divides):
// each step crosses whichever cell boundary the segment reaches first. Tris
// are deduplicated with per-query stamps in 2-cycle VRAM (skipped entirely on
// single-cell rays since each cell's triangle list has unique indices).
IWRAM_CODE __attribute__((optimize("Os")))
static int ray_cast_q(const V3 *a, const V3 *b, V3 *hit, V3 *normal, int any) {
    s32 ax = a->x, ay = a->y, az = a->z;
    s32 bx = b->x, by = b->y, bz = b->z;
    s32 dx = bx - ax, dy = by - ay, dz = bz - az;
    s32 gx = ax - COL_GRID_X0, gz = az - COL_GRID_Z0;
    s32 cx = gx >> 8, cz = gz >> 8;
    s32 n = (((bx - COL_GRID_X0) >> 8) - cx), m = (((bz - COL_GRID_Z0) >> 8) - cz);
    int cells = (n < 0 ? -n : n) + (m < 0 ? -m : m) + 1;
    s32 sx = dx > 0 ? 1 : -1, sz = dz > 0 ? 1 : -1;
    u32 adx = dx < 0 ? (u32)(-dx) : (u32)dx, adz = dz < 0 ? (u32)(-dz) : (u32)dz;
    u32 nx = sx > 0 ? (u32)(((cx + 1) << 8) - gx) : (u32)(gx - (cx << 8));
    u32 nz = sz > 0 ? (u32)(((cz + 1) << 8) - gz) : (u32)(gz - (cz << 8));
    s32 ylo = ay < by ? ay : by;
    const s16 *const ctop = col_cell_top;
    const unsigned int *const cstart = col_cell_start;
    const u16 *const clist = col_cell_list;
    s32 gw = COL_GRID_W, gh = COL_GRID_H;
    RayScan rs = { ax, ay, az, bx, by, bz, col_tris, cells > 1 ? TRI_SEEN_BASE : 0u, 0, 0, 0, 0, 0, 0, seen_words, &nseen };
    RayHitCtx rc = { ax, ay, az, dx, dy, dz, 1 << 15, hit, {0, 0, 0}, 0, any, col_verts };
    for (;;) {
        if ((u32)cx < (u32)gw && (u32)cz < (u32)gh) {
            int c = cz * gw + cx;
            if (ylo <= ctop[c]) {
                const u16 *record = &clist[cstart[c]];
                const u16 *l = record + 1, *le = l + *record;
                while ((l = ray_scan_cell(l, le, &rs)) != 0) {
                    if (ray_hit_tri(&rc, rs.w, rs.tnx, rs.tny, rs.tnz, rs.da, rs.db)) return 1;
                }
            }
        }
        if (--cells <= 0) break;
        // Step across the nearer boundary: compare nx/adx with nz/adz.
        u32 enter;                                     // that boundary's distance on its axis
        if (adz == 0 || (adx != 0 && nx * adz < nz * adx)) {
            enter = nx; cx += sx; nx += 256;
            if (rc.found && (enter << 15) > (u32)rc.best_t * adx) break;
        } else {
            enter = nz; cz += sz; nz += 256;
            if (rc.found && (enter << 15) > (u32)rc.best_t * adz) break;
        }
    }
    if (rc.found && normal) *normal = rc.bn;
    return rc.found;
}

__attribute__((target("arm"), noinline)) static int ray_cast(const V3 *a, const V3 *b, V3 *hit, V3 *normal, int any) {
    int r = ray_cast_q(a, b, hit, normal, any);
    seen_clear();
    return r;
}

__attribute__((target("arm"))) int col_ray(const V3 *a, const V3 *b, V3 *hit, V3 *normal) {
    u32 t0 = timer_cycles();
    int r = ray_cast(a, b, hit, normal, 0);
    prof_acc.rays++; prof_acc.ray_cyc += timer_cycles() - t0;
    return r;
}

__attribute__((target("arm"))) int col_los(const V3 *a, const V3 *b) {
    V3 h;
    u32 t0 = timer_cycles();
    int r = !ray_cast(a, b, &h, 0, 1);
    prof_acc.rays++; prof_acc.ray_cyc += timer_cycles() - t0;
    return r;
}
