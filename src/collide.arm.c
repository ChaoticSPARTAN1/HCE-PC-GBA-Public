// Collision against the cooked Battle Creek collision BSP surfaces.
// Positions Q8, normals Q12, plane d Q8. ARM code in IWRAM.
#include "engine.h"
#include "map.h"

#define WALKABLE_NY 2867            // 0.70 in Q12
#define STEP 64                     // 0.25 units

// Per-query dedup, one bit per collision tri (EWRAM is the limit on the large
// maps: Infinity has 22.5K collision tris). A query lists the words it set and
// clears only those when it ends; past SEEN_MAX words it clears them all.
#define SEEN_MAX 96
EWRAM_BSS static u32 tri_seen[(MAP_MAX_COL_TRIS + 31) >> 5] ALIGN4;
EWRAM_BSS static u16 seen_words[SEEN_MAX];
static u16 nseen;

static inline __attribute__((always_inline)) void seen_clear(void) {   // inlined: ray_cast runs from IWRAM
    if (nseen > SEEN_MAX) {
        for (int i = 0, n = (COL_TRIS + 31) >> 5; i < n; i++) tri_seen[i] = 0;
    } else {
        for (int i = 0; i < nseen; i++) tri_seen[seen_words[i]] = 0;
    }
    nseen = 0;
}

void collide_map_load(void) {
    for (int i = 0; i < (int)(sizeof tri_seen >> 2); i++) tri_seen[i] = 0;
    nseen = 0;
}

typedef struct { const s16 *a, *b, *c; s32 nx, ny, nz, d; u32 flags; } CTri;

static inline void get_tri(int i, CTri *t) {
    const s16 *w = &col_tris[i * 10];
    t->a = &col_verts[w[0] * 3]; t->b = &col_verts[w[1] * 3]; t->c = &col_verts[w[2] * 3];
    t->nx = w[3]; t->ny = w[4]; t->nz = w[5];
    t->d = (s32)(((u32)(u16)w[6]) | ((u32)(u16)w[7] << 16));
    t->flags = w[8];
}

static inline const u16 *cell_list(s32 x, s32 z, int *count) {
    s32 cx = (x - COL_GRID_X0) >> 8, cz = (z - COL_GRID_Z0) >> 8;
    if (cx < 0 || cz < 0 || cx >= COL_GRID_W || cz >= COL_GRID_H) { *count = 0; return 0; }
    int c = cz * COL_GRID_W + cx;
    const u16 *record = &col_cell_list[col_cell_start[c]];
    *count = *record;
    return record + 1;
}

static inline s32 plane_dist(const CTri *t, s32 x, s32 y, s32 z) {
    return ((t->nx * x + t->ny * y + t->nz * z) >> 12) - t->d;
}

// Inside test for a point on the triangle's plane, using the dominant axis.
IWRAM_CODE static int inside(const CTri *t, s32 x, s32 y, s32 z) {
    s32 anx = t->nx < 0 ? -t->nx : t->nx, any = t->ny < 0 ? -t->ny : t->ny, anz = t->nz < 0 ? -t->nz : t->nz;
    s32 p0, p1, a0, a1, b0, b1, c0, c1, sgn;
    if (any >= anx && any >= anz) { p0 = x; p1 = z; a0 = t->a[0]; a1 = t->a[2]; b0 = t->b[0]; b1 = t->b[2]; c0 = t->c[0]; c1 = t->c[2]; sgn = t->ny > 0 ? -1 : 1; }
    else if (anx >= anz) { p0 = y; p1 = z; a0 = t->a[1]; a1 = t->a[2]; b0 = t->b[1]; b1 = t->b[2]; c0 = t->c[1]; c1 = t->c[2]; sgn = t->nx > 0 ? 1 : -1; }
    else { p0 = x; p1 = y; a0 = t->a[0]; a1 = t->a[1]; b0 = t->b[0]; b1 = t->b[1]; c0 = t->c[0]; c1 = t->c[1]; sgn = t->nz > 0 ? 1 : -1; }
    s32 e0 = (b0 - a0) * (p1 - a1) - (b1 - a1) * (p0 - a0);
    s32 e1 = (c0 - b0) * (p1 - b1) - (c1 - b1) * (p0 - b0);
    s32 e2 = (a0 - c0) * (p1 - c1) - (a1 - c1) * (p0 - c0);
    if (sgn < 0) { e0 = -e0; e1 = -e1; e2 = -e2; }
    return (e0 >= 0 && e1 >= 0 && e2 >= 0) || (e0 <= 0 && e1 <= 0 && e2 <= 0);
}

// Highest floor at (x, z) not above y. Walkable tris win; where none covers the
// point, a steep upward face (a creek bank dropping below the floor level) is
// the fallback, so a body that steps onto one stands on it instead of falling
// through: it is below the wall spheres, and was otherwise invisible.
#define STEEP_NY 512
IWRAM_CODE int col_floor(s32 x, s32 y, s32 z, s32 *out_y, s16 *out_ny) {
    int n; const u16 *l = cell_list(x, z, &n);
    s32 best = -0x7FFFFFFF; int found = 0; s32 bny = 4096;
    s32 sbest = -0x7FFFFFFF; int sfound = 0; s32 sny = 0;
    for (int k = 0; k < n; k++) {
        const s16 *w = &col_tris[l[k] * 10];
        int steep = w[4] < WALKABLE_NY;                // read the normal before anything else
        if (steep && (w[4] < STEEP_NY || found)) continue;
        CTri t; get_tri(l[k], &t);
        s32 a0 = t.a[0], a1 = t.a[2], b0 = t.b[0], b1 = t.b[2], c0 = t.c[0], c1 = t.c[2];
        s32 e0 = (b0 - a0) * (z - a1) - (b1 - a1) * (x - a0);
        s32 e1 = (c0 - b0) * (z - b1) - (c1 - b1) * (x - b0);
        s32 e2 = (a0 - c0) * (z - c1) - (a1 - c1) * (x - c0);
        if (!((e0 >= 0 && e1 >= 0 && e2 >= 0) || (e0 <= 0 && e1 <= 0 && e2 <= 0))) continue;
        // Exact truncating num / ny without a ROM divide call: reciprocal
        // estimate, then fix up the last unit (ny is 2867..4096, Q12).
        s32 num = (t.d << 12) - t.nx * x - t.nz * z;
        u32 an = num < 0 ? -num : num, q;
        if (t.ny >= 4096) q = an >> 12;
        else {
            q = (u32)(((unsigned long long)an * recip_tab[t.ny]) >> 24);
            while ((q + 1) * (u32)t.ny <= an) q++;
            while (q * (u32)t.ny > an) q--;
        }
        s32 h = num < 0 ? -(s32)q : (s32)q;
        if (steep) { if (h <= y && h > sbest) { sbest = h; sfound = 1; sny = t.ny; } }
        else if (h <= y && h > best) { best = h; found = 1; bny = t.ny; }
    }
    if (!found && sfound) { best = sbest; bny = sny; found = 1; }
    if (found) { *out_y = best; if (out_ny) *out_ny = bny; }
    return found;
}

// Push one sphere out of the candidate non-floor surfaces.
IWRAM_CODE static int push_sphere(s32 *px, s32 *py, s32 *pz, s32 r, const CTri *l, int n) {
    int moved = 0;
    for (int k = 0; k < n; k++) {
        CTri t = l[k];
        s32 x = *px, y = *py, z = *pz;
        s32 dist = plane_dist(&t, x, y, z);
        if (dist >= r || dist <= -r) continue;
        if (dist < 0 && !(t.flags & 1)) continue;   // only two-sided surfaces push from behind
        s32 qx = x - ((t.nx * dist) >> 12), qy = y - ((t.ny * dist) >> 12), qz = z - ((t.nz * dist) >> 12);
        if (inside(&t, qx, qy, qz)) {
            s32 push = (dist >= 0 ? r - dist : -r - dist);
            *px += (t.nx * push) >> 12; *py += (t.ny * push) >> 12; *pz += (t.nz * push) >> 12;
            moved = 1;
            continue;
        }
        // Closest point on the edges.
        const s16 *v[4] = { t.a, t.b, t.c, t.a };
        s32 bestd = r * r, bx = 0, by = 0, bz = 0; int hit = 0;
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
            s32 k = (s32)(((u32)(r - d) * recip_tab[d]) >> 12);
            *px += (bx * k) >> 12; *py += (by * k) >> 12; *pz += (bz * k) >> 12;
            moved = 1;
        }
    }
    return moved;
}

// *on_ground in: 1 = the body may be pushed down by a ceiling (airborne and
// moving up). On the ground the upper sphere touching an overhanging bank must
// not lower the feet below the floor.
IWRAM_CODE void col_slide(V3 *p, s32 radius, s32 height, int *on_ground) {
    int ceiling = *on_ground;
    // Gather the walls near the capsule once, decoded: the four sphere pushes
    // below then walk a handful of tris instead of the whole cell (the cell
    // pad 0.3 > radius keeps the start cell valid while the pushes move us).
    int n; const u16 *l = cell_list(p->x, p->z, &n);
    // EWRAM: 1152 B off the stack (col_slide is never re-entered). It shares game.c's plan_path open list
    // (never live at the same time): EWRAM budget.
    extern u16 nav_open[]; CTri *const cand = (CTri *)nav_open; int nc = 0;
    _Static_assert(sizeof(CTri) * 32 <= MAP_MAX_NAV_NODES * 2, "col_slide cand: plan_path's open list too small");
    s32 lim = radius * 3, yb = p->y + STEP + radius, yt = p->y + height - radius;
    for (int k = 0; k < n && nc < 32; k++) {
        const s16 *w = &col_tris[l[k] * 10];
        s32 ny = w[4];
        if (ny >= WALKABLE_NY) continue;
        s32 d = (s32)(((u32)(u16)w[6]) | ((u32)(u16)w[7] << 16));
        s32 h = w[3] * p->x + w[5] * p->z;
        s32 d1 = ((h + ny * yb) >> 12) - d, d2 = ((h + ny * yt) >> 12) - d;
        if ((d1 >= lim && d2 >= lim) || (d1 <= -lim && d2 <= -lim)) continue;
        CTri *t = &cand[nc]; get_tri(l[k], t);
        // Bounding box against the capsule (with slack for the pushes' motion).
        s32 x0 = t->a[0], x1 = x0, y0 = t->a[1], y1 = y0, z0 = t->a[2], z1 = z0;
        const s16 *v = t->b;
        for (int j = 0; j < 2; j++, v = t->c) {
            if (v[0] < x0) x0 = v[0]; else if (v[0] > x1) x1 = v[0];
            if (v[1] < y0) y0 = v[1]; else if (v[1] > y1) y1 = v[1];
            if (v[2] < z0) z0 = v[2]; else if (v[2] > z1) z1 = v[2];
        }
        if (p->x < x0 - lim || p->x > x1 + lim || p->z < z0 - lim || p->z > z1 + lim) continue;
        if (yb - lim > y1 || yt + lim < y0) continue;
        nc++;
    }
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

// First front-facing surface hit along a->b (any = stop at the first hit, for
// LOS). Walks the XZ grid cell by cell (exact supercover order, no divides):
// each step crosses whichever cell boundary the segment reaches first. Tris
// are deduplicated with per-query stamps. Once a hit is known, stop when the
// next cell starts beyond it.
IWRAM_CODE static int ray_cast_q(const V3 *a, const V3 *b, V3 *hit, V3 *normal, int any) {
    s32 dx = b->x - a->x, dy = b->y - a->y, dz = b->z - a->z;
    s32 gx = a->x - COL_GRID_X0, gz = a->z - COL_GRID_Z0;
    s32 cx = gx >> 8, cz = gz >> 8;
    s32 n = (((b->x - COL_GRID_X0) >> 8) - cx), m = (((b->z - COL_GRID_Z0) >> 8) - cz);
    int cells = (n < 0 ? -n : n) + (m < 0 ? -m : m) + 1;
    s32 sx = dx > 0 ? 1 : -1, sz = dz > 0 ? 1 : -1;
    u32 adx = dx < 0 ? -dx : dx, adz = dz < 0 ? -dz : dz;
    // Distance along each axis from a to the next boundary in the step direction.
    u32 nx = sx > 0 ? ((cx + 1) << 8) - gx : gx - (cx << 8);
    u32 nz = sz > 0 ? ((cz + 1) << 8) - gz : gz - (cz << 8);
    s32 best_t = 1 << 15; int found = 0; V3 bn = {0, 0, 0};
    s32 ylo = a->y < b->y ? a->y : b->y;              // cells whose geometry tops out below this are skipped
    for (;;) {
        if (cx >= 0 && cz >= 0 && cx < COL_GRID_W && cz < COL_GRID_H && ylo <= col_cell_top[cz * COL_GRID_W + cx]) {
            int c = cz * COL_GRID_W + cx;
            const u16 *record = &col_cell_list[col_cell_start[c]];
            const u16 *l = record + 1, *le = l + *record;
            for (; l < le; l++) {
                int ti = *l;
                u32 *sw = &tri_seen[ti >> 5], bit = 1u << (ti & 31), sv = *sw;
                if (sv & bit) continue;
                if (!sv) { if (nseen < SEEN_MAX) seen_words[nseen] = ti >> 5; nseen++; }
                *sw = sv | bit;
                const s16 *w = &col_tris[ti * 10];
                s32 nx = w[3], ny = w[4], nz = w[5], pd = (s32)(((u32)(u16)w[6]) | ((u32)(u16)w[7] << 16));
                s32 da = ((nx * a->x + ny * a->y + nz * a->z) >> 12) - pd;
                if (da < 0) continue;                      // must cross from front to back
                s32 db = ((nx * b->x + ny * b->y + nz * b->z) >> 12) - pd;
                if (db >= 0) continue;
                CTri t; get_tri(ti, &t);
                s32 tq = frac_q(da, da - db, 15);
                if (tq >= best_t) continue;
                s32 hx = a->x + (s32)(((long long)dx * tq) >> 15);
                s32 hy = a->y + (s32)(((long long)dy * tq) >> 15);
                s32 hz = a->z + (s32)(((long long)dz * tq) >> 15);
                if (!inside(&t, hx, hy, hz)) continue;
                best_t = tq; found = 1;
                hit->x = hx; hit->y = hy; hit->z = hz;
                bn.x = t.nx; bn.y = t.ny; bn.z = t.nz;
                if (any) return 1;
            }
        }
        if (--cells <= 0) break;
        // Step across the nearer boundary: compare nx/adx with nz/adz.
        u32 enter;                                     // that boundary's distance on its axis
        if (adz == 0 || (adx != 0 && nx * adz < nz * adx)) {
            enter = nx; cx += sx; nx += 256;
            if (found && (enter << 15) > (u32)best_t * adx) break;
        } else {
            enter = nz; cz += sz; nz += 256;
            if (found && (enter << 15) > (u32)best_t * adz) break;
        }
    }
    if (found && normal) *normal = bn;
    return found;
}

IWRAM_CODE static int ray_cast(const V3 *a, const V3 *b, V3 *hit, V3 *normal, int any) {
    int r = ray_cast_q(a, b, hit, normal, any);
    seen_clear();
    return r;
}

IWRAM_CODE int col_ray(const V3 *a, const V3 *b, V3 *hit, V3 *normal) {
    u32 t0 = timer_cycles();
    int r = ray_cast(a, b, hit, normal, 0);
    prof_acc.rays++; prof_acc.ray_cyc += timer_cycles() - t0;
    return r;
}

IWRAM_CODE int col_los(const V3 *a, const V3 *b) {
    V3 h;
    u32 t0 = timer_cycles();
    int r = !ray_cast(a, b, &h, 0, 1);
    prof_acc.rays++; prof_acc.ray_cyc += timer_cycles() - t0;
    return r;
}
