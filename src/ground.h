// Source detail maps, filtered independently of the coarse world texture.
#pragma once
#include "gba.h"
typedef struct {
    const u8 *primary, *secondary, *alpha;
    u32 pu, pv, su, sv;                   // detail texels / cooked base texel
    const u8 *ratio;                       // two 4-bit samples -> normalized luminance
} GroundMaterial;
typedef struct {
    const GroundMaterial *materials;
    const u8 *bindings, *colors;
} GroundMap;
extern const GroundMap ground_maps[];
// Returns zero when minification has reached the texture's mean.
int ground_fill(const u32 *start, const u32 *end, u16 *row0,
                const s32 *gradient, const u8 *base, const u16 *shade, int binding);
