#include "engine.h"
#include "map.h"
#include "ground.h"
EWRAM_BSS u32 dbg_ground[3];           // calls, detailed pixels, mean-only triangles

static int mip_level(const s32 *g, u32 fu, u32 fv) {
    unsigned long long footprint = 0;
    for (int i=2; i<6; i++) {
        s32 d=g[i];
        unsigned long long n=(unsigned long long)(d<0 ? -(long long)d : d) * ((i&1) ? fv : fu);
        if (n>footprint) footprint=n;
    }
    int level=0;
    while (footprint >= (2u<<16) && level<4) { footprint>>=1; level++; }
    return level;
}

static inline u32 sample(const u8 *tex, u32 uv, int level) {
    u32 mask=63u>>level;
    u32 i=(((uv>>(10+level))&mask)<<(6-level))|((uv>>(26+level))&mask);
    return (tex[i>>1]>>((i&1)*4))&15;
}

// Same 6.10 packed coordinates as the main texture span loop.
static inline u32 pack_uv(u32 u,u32 v) { return ((u>>6)<<16)|((v>>6)&65535); }
static inline u32 pack_step(s32 u,s32 v) { return ((u32)(u>>6)<<16)+(u32)(v>>6); }

typedef struct {
    const u32 *start, *end;
    u16 *row0;
    const s32 *g;
    const u8 *base, *detail, *colors;
    const u16 *shade;
    u32 fu,fv;
    int level;
} DetailSpan;

typedef struct {
    const u32 *start,*end;
    u16 *row0;
    const s32 *g;
    const u8 *base,*colors;
    const u16 *shade;
    const GroundMaterial *material;
    int primary_level,secondary_level;
} DualSpan;

IWRAM_CODE static void detail_dual(const DualSpan *a) {
    static const u16 offsets[4]={0,2048,2560,2688};
    const GroundMaterial *m=a->material;const s32 *g=a->g;
    int pl=a->primary_level,sl=a->secondary_level;
    const u8 *primary=pl<4 ? m->primary+offsets[pl] : 0,*secondary=sl<4 ? m->secondary+offsets[sl] : 0;
    const u8 *base=a->base,*colors=a->colors,*ratio_table=m->ratio,*alpha=m->alpha;
    const u16 *shade=a->shade;
    u32 db=pack_step(g[2],g[3]);
    u32 dp=pack_step((u32)g[2]*m->pu,(u32)g[3]*m->pv),ds=pack_step((u32)g[2]*m->su,(u32)g[3]*m->sv);
    u32 pixels=0;
    for (const u32 *run=a->start; run<a->end; run++) {
        u32 r=*run,ri=r>>16,x=r&255,n=(r>>8)&255;
        u16 *dst=a->row0+ri*FB_STRIDE+x;
        u32 u=g[0]+g[4]*ri+g[2]*x,v=g[1]+g[5]*ri+g[3]*x;
        u32 B=pack_uv(u,v),P=pack_uv(u*m->pu,v*m->pv),S=pack_uv(u*m->su,v*m->sv);
        pixels+=n;
        for (; n; n--,dst++,B+=db,P+=dp,S+=ds) {
            u32 p=primary ? sample(primary,P,pl) : 16;
            u32 s=secondary ? sample(secondary,S,sl) : 16;
            u32 i=((B>>4)&0xFC0)|(B>>26),entry=p*17+s;
            if (alpha) {
                u32 weight=(alpha[i>>1]>>((i&1)*4))&15;
                entry+=weight*289;
            }
            u32 ratio=ratio_table[entry];u16 shaded=shade[base[i]];
            if (ratio==8) *dst=shaded;
            else { u32 color=colors[(ratio<<8)|(shaded&255)];*dst=color|(color<<8); }
        }
    }
    dbg_ground[1]+=pixels;
}

// Single-detail materials (most floors/walls): pre-normalized source texels
// remove the per-pixel ratio calculation. Only this tight loop uses IWRAM.
IWRAM_CODE static void detail_single(const DetailSpan *a) {
    static const u16 offsets[4]={0,2048,2560,2688};
    int rowshift=6-a->level;
    u32 mask=63u>>a->level;
    const u8 *detail=a->detail+offsets[a->level],*base=a->base,*colors=a->colors;
    const u16 *shade=a->shade;const s32 *g=a->g;
    u32 db=pack_step(g[2],g[3]),ds=pack_step((u32)g[2]*a->fu,(u32)g[3]*a->fv);
    int ushift=26+a->level,vshift=10+a->level;
    u32 pixels=0;
    for (const u32 *run=a->start; run<a->end; run++) {
        u32 r=*run,ri=r>>16,x=r&255,n=(r>>8)&255;
        u16 *dst=a->row0+ri*FB_STRIDE+x;
        u32 u=g[0]+g[4]*ri+g[2]*x,v=g[1]+g[5]*ri+g[3]*x;
        u32 B=pack_uv(u,v),S=pack_uv(u*a->fu,v*a->fv);pixels+=n;
        for (; n; n--,dst++,B+=db,S+=ds) {
            u32 index=(((S>>vshift)&mask)<<rowshift)|((S>>ushift)&mask);
            u32 level=(detail[index>>1]>>((index&1)*4))&15;
            u16 shaded=shade[base[((B>>4)&0xFC0)|(B>>26)]];
            if (level==8) *dst=shaded;
            else { u32 color=colors[(level<<8)|(shaded&255)];*dst=color|(color<<8); }
        }
    }
    dbg_ground[1]+=pixels;
}

int ground_fill(const u32 *start, const u32 *end, u16 *row0,
                const s32 *g, const u8 *base, const u16 *shade, int binding) {
    const GroundMap *map=&ground_maps[map_id];
    const GroundMaterial *m=&map->materials[binding-1];
    int pl=m->primary ? mip_level(g,m->pu,m->pv) : 4;
    int sl=m->secondary ? mip_level(g,m->su,m->sv) : 4;
    dbg_ground[0]++;
    if (pl==4 && sl==4) { dbg_ground[2]++; return 0; }
    if (!m->ratio) {
        DetailSpan a={start,end,row0,g,base,m->primary ? m->primary : m->secondary,map->colors,shade,
                      m->primary ? m->pu : m->su,m->primary ? m->pv : m->sv,m->primary ? pl : sl};
        detail_single(&a);return 1;
    }
    DualSpan a={start,end,row0,g,base,map->colors,shade,m,pl,sl};
    detail_dual(&a);
    return 1;
}
