#include "engine.h"
#include "map.h"
#include "ground.h"
EWRAM_BSS u32 dbg_ground[3];           // calls, detailed pixels, mean-only triangles

#define G_ROM_THUMB __attribute__((target("thumb"), noinline))

static int mip_level(const s32 *g, u32 fu, u32 fv) {
    u32 footprint = 0;
    for (int i = 2; i < 6; i++) {
        u32 scale = (i & 1) ? fv : fu;
        if (!scale) continue;
        s32 d = g[i];
        u32 ad = d < 0 ? (u32)(-d) : (u32)d;
        if (ad >= (16u << 16)) return 4;
        u32 n = ad * scale;
        if (n > footprint) footprint = n;
    }
    if (footprint < (2u << 16)) return 0;
    if (footprint < (4u << 16)) return 1;
    if (footprint < (8u << 16)) return 2;
    if (footprint < (16u << 16)) return 3;
    return 4;
}

// Same 6.10 packed coordinates as the main texture span loop.
static inline u32 pack_uv(u32 u, u32 v) { return ((u >> 6) << 16) | ((v >> 6) & 65535); }
static inline u32 pack_step(s32 u, s32 v) { return ((u32)(u >> 6) << 16) + (u32)(v >> 6); }

static inline __attribute__((always_inline)) u32 nibble_at(const u8 *p, u32 idx) {
    u32 b = p[idx >> 1];
    if (idx & 1) b >>= 4;
    return b & 15;
}

typedef struct {
    const u8 *base, *detail, *colors;
    const u16 *shade;
    const s32 *g;
    u32 fu, fv, db, ds, dvsh, dush, dvmask;
} SingleCtx;

// Compact single-copy run-list loop in IWRAM ARM with 32-bit VRAM pair writes.
IWRAM_CODE __attribute__((target("arm"), optimize("Os"), noinline))
static u32 detail_single_runs(const u32 *start, const u32 *end, u16 *row0, const SingleCtx *c) {
    const u8 *base = c->base, *detail = c->detail, *colors = c->colors;
    const u16 *shade = c->shade;
    const s32 *g = c->g;
    u32 fu = c->fu, fv = c->fv, db = c->db, ds = c->ds;
    u32 dvsh = c->dvsh, dush = c->dush, dvmask = c->dvmask;
    u32 pixels = 0;
    for (const u32 *run = start; run < end; run++) {
        u32 r = *run, ri = r >> 16, x = r & 255, n = (r >> 8) & 255;
        pixels += n;
        u32 u = (u32)(g[0] + g[4] * (s32)ri + g[2] * (s32)x);
        u32 v = (u32)(g[1] + g[5] * (s32)ri + g[3] * (s32)x);
        u16 *dst = row0 + ri * FB_STRIDE + x;
        u32 B = pack_uv(u, v), S = pack_uv(u * fu, v * fv);
        u32 prev = 0;
        for (u32 k = 0; k < n; k++, dst++, B += db, S += ds) {
            u32 idx = ((S >> dvsh) & dvmask) | (S >> dush);
            u32 lv = nibble_at(detail, idx);
            u32 sh = shade[base[((B >> 4) & 0xFC0) | (B >> 26)]];
            if (lv != 8) { u32 col = colors[(lv << 8) | (sh & 255)]; sh = col | (col << 8); }
            if ((u32)dst & 2) {
                if (k) *(u32 *)(dst - 1) = prev | (sh << 16);
                else *dst = (u16)sh;
            } else if (k + 1 == n) *dst = (u16)sh;
            else prev = sh;
        }
    }
    return pixels;
}

typedef struct {
    const u8 *base, *primary, *secondary, *alpha, *ratio_table, *colors;
    const u16 *shade;
    const s32 *g;
    u32 pu, pv, su, sv;
    u32 db, dp, ds;
    u32 pvsh, push, pvmask;
    u32 svsh, sush, svmask;
} DualCtx;

// Compact single-copy dual-detail run-list loop in IWRAM ARM with 32-bit VRAM pair writes.
IWRAM_CODE __attribute__((target("arm"), optimize("O2"), noinline))
static u32 detail_dual_both_alpha_runs(const u32 *start, const u32 *end, u16 *row0, const DualCtx *c) {
    const u8 *base = c->base, *primary = c->primary, *secondary = c->secondary;
    const u8 *alpha = c->alpha, *ratio_table = c->ratio_table, *colors = c->colors;
    const u16 *shade = c->shade;
    const s32 *g = c->g;
    u32 db = c->db, dp = c->dp, ds = c->ds;
    u32 pixels = 0;
    for (const u32 *run = start; run < end; run++) {
        u32 r = *run, ri = r >> 16, x = r & 255, n = (r >> 8) & 255;
        pixels += n;
        u32 u = (u32)(g[0] + g[4] * (s32)ri + g[2] * (s32)x);
        u32 v = (u32)(g[1] + g[5] * (s32)ri + g[3] * (s32)x);
        u16 *dst = row0 + ri * FB_STRIDE + x;
        u32 B = pack_uv(u, v), P = pack_uv(u * c->pu, v * c->pv), S = pack_uv(u * c->su, v * c->sv);
        u32 prev = 0;
        for (u32 k = 0; k < n; k++, dst++, B += db, P += dp, S += ds) {
            u32 pi = ((P >> c->pvsh) & c->pvmask) | (P >> c->push);
            u32 p = nibble_at(primary, pi);
            u32 si = ((S >> c->svsh) & c->svmask) | (S >> c->sush);
            u32 s = nibble_at(secondary, si);
            u32 bi = ((B >> 4) & 0xFC0) | (B >> 26);
            u32 w = nibble_at(alpha, bi);
            u32 entry = (p << 4) + p + s + w + (w << 5) + (w << 8);
            u32 ratio = ratio_table[entry];
            u32 sh = shade[base[bi]];
            if (ratio != 8) { u32 col = colors[(ratio << 8) | (sh & 255)]; sh = col | (col << 8); }
            if ((u32)dst & 2) {
                if (k) *(u32 *)(dst - 1) = prev | (sh << 16);
                else *dst = (u16)sh;
            } else if (k + 1 == n) *dst = (u16)sh;
            else prev = sh;
        }
    }
    return pixels;
}

// General dual-detail path (one mip faded out or no alpha mask): ROM Thumb to save IWRAM & ROM.
G_ROM_THUMB
static void detail_dual_gen_span(u16 *dst, int n, u32 B, u32 P, u32 S, const DualCtx *c) {
    const u8 *base = c->base, *primary = c->primary, *secondary = c->secondary;
    const u8 *alpha = c->alpha, *ratio_table = c->ratio_table, *colors = c->colors;
    const u16 *shade = c->shade;
    u32 db = c->db, dp = c->dp, ds = c->ds;
    for (; n; n--, dst++, B += db, P += dp, S += ds) {
        u32 p = 16, s = 16;
        if (primary) {
            u32 pi = ((P >> c->pvsh) & c->pvmask) | (P >> c->push);
            p = nibble_at(primary, pi);
        }
        if (secondary) {
            u32 si = ((S >> c->svsh) & c->svmask) | (S >> c->sush);
            s = nibble_at(secondary, si);
        }
        u32 i = ((B >> 4) & 0xFC0) | (B >> 26);
        u32 entry = (p << 4) + p + s;
        if (alpha) {
            u32 weight = nibble_at(alpha, i);
            entry += weight + (weight << 5) + (weight << 8);
        }
        u32 ratio = ratio_table[entry];
        u32 shaded = shade[base[i]];
        if (ratio != 8) {
            u32 color = colors[(ratio << 8) | (shaded & 255)];
            shaded = color | (color << 8);
        }
        *dst = (u16)shaded;
    }
}

__attribute__((target("arm"), noinline))
int ground_fill(const u32 *start, const u32 *end, u16 *row0,
                const s32 *g, const u8 *base, const u16 *shade, int binding) {
    static const u16 offsets[4] = { 0, 2048, 2560, 2688 };
    const GroundMap *map = &ground_maps[map_id];
    const GroundMaterial *m = &map->materials[binding - 1];
    int pl = m->primary ? mip_level(g, m->pu, m->pv) : 4;
    int sl = m->secondary ? mip_level(g, m->su, m->sv) : 4;
    dbg_ground[0]++;
    if (pl == 4 && sl == 4) { dbg_ground[2]++; return 0; }
    if (!m->ratio) {
        int L = m->primary ? pl : sl;
        u32 fu = m->primary ? m->pu : m->su, fv = m->primary ? m->pv : m->sv;
        SingleCtx c = {
            base, (m->primary ? m->primary : m->secondary) + offsets[L], map->colors, shade, g,
            fu, fv, pack_step(g[2], g[3]), pack_step((u32)g[2] * fu, (u32)g[3] * fv),
            4u + ((u32)L << 1), 26u + (u32)L, (63u >> L) << (6 - L)
        };
        dbg_ground[1] += detail_single_runs(start, end, row0, &c);
        return 1;
    }
    DualCtx c = {
        base,
        pl < 4 ? m->primary + offsets[pl] : 0,
        sl < 4 ? m->secondary + offsets[sl] : 0,
        m->alpha, m->ratio, map->colors, shade, g,
        m->pu, m->pv, m->su, m->sv,
        pack_step(g[2], g[3]),
        pack_step((u32)g[2] * m->pu, (u32)g[3] * m->pv),
        pack_step((u32)g[2] * m->su, (u32)g[3] * m->sv),
        4u + ((u32)pl << 1), 26u + (u32)pl, (63u >> pl) << (6 - pl),
        4u + ((u32)sl << 1), 26u + (u32)sl, (63u >> sl) << (6 - sl)
    };
    if (c.primary && c.secondary && c.alpha) {
        dbg_ground[1] += detail_dual_both_alpha_runs(start, end, row0, &c);
        return 1;
    }
    u32 pixels = 0;
    for (const u32 *run = start; run < end; run++) {
        u32 r = *run, ri = r >> 16, x = r & 255, n = (r >> 8) & 255;
        u32 u = (u32)(g[0] + g[4] * (s32)ri + g[2] * (s32)x);
        u32 v = (u32)(g[1] + g[5] * (s32)ri + g[3] * (s32)x);
        u16 *dst = row0 + ri * FB_STRIDE + x;
        u32 B = pack_uv(u, v), P = pack_uv(u * m->pu, v * m->pv), S = pack_uv(u * m->su, v * m->sv);
        pixels += n;
        detail_dual_gen_span(dst, (int)n, B, P, S, &c);
    }
    dbg_ground[1] += pixels;
    return 1;
}
