// Runtime map table: several cooked maps in one ROM (tools/pack_maps.py).
// Every table stays in ROM; map_select() copies the chosen descriptor into
// map_cur and rebuilds the few per-map EWRAM/IWRAM caches (textures, colour
// map, materials, nav costs). The engine reads the current map through the
// world_* / WORLD_* names below, so the renderer, collision, bots and net code
// keep their cooked-table idiom.
#pragma once
#include "gba.h"
#include "map_table.h"

typedef struct { s16 nx, ny, nz, pad; s32 d; } MapPlane;   // unit normal Q14, d = n.v0 (render.arm.c Plane)

typedef struct {
    const char *name, *key;               // display name (menu font), cook name
    const u16 *palette, *colormap;        // 256 BG colours; WORLD_LIGHT_LEVELS x 256 doubled-pixel indices
    const u16 *sky; u16 sky_w, sky_h, sky_horizon;   // sky 0: gradient clear
    const u8 *texels, *tex_rom; const u16 *tex_info; u16 n_tex_ewram;
    const u8 *water_frames; u16 n_water_frames, water_mat, water_rate, water_solid;
    const u8 *materials; u16 n_materials;
    const s16 *verts; u16 n_verts;
    const s16 *tris; u16 n_tris, n_planed_tris;
    const MapPlane *planes;               // n_planed_tris, cooked (was built in EWRAM at boot)
    const int *spheres;                    // n_clusters x (centre xyz, radius) Q8, cooked
    const s16 *clusters; const u8 *cluster_imp; u16 n_clusters;
    const s16 *impostors; const u8 *imp_sheet, *imp_rows; u16 n_impostors, imp_w, imp_h, imp_sheet_w;
    const s16 *cverts; u16 n_col_verts;
    const s16 *ctris; u16 n_col_tris;
    const unsigned int *pvs; const u16 *pvs_index; s16 pvs_x0, pvs_z0; u16 pvs_w, pvs_h, pvs_words; u8 pvs_shift;   // view cell = 1 << pvs_shift (Q8)
    const u16 *pvs_codes;                // optional word dictionary IDs; pvs then holds the dictionary
    s16 col_x0, col_z0; u16 col_w, col_h;
    const unsigned int *cell_start; const s16 *cell_top;   // offset of a shared [u16 count, triangle IDs...] record
    const u16 *cell_list; u32 n_col_cell_list;
    const s16 *spawns; u16 n_spawns;
    const s16 *pickups; u16 n_pickups;
    const s16 *nav_xyz; const u16 *nav_first, *nav_edges; u16 n_nav_nodes, n_nav_edges;
    const u8 *nav_ecost;                  // per edge: length >> 4, + 1 (cooked)
    const u8 *spr_remap;                  // world sprites are cooked in map 0's palette: index -> this palette
    const u8 *preview;                    // 96x64 menu-palette card, or 0
    // Traversal (tools/cook_traversal.py via pack_maps.py)
    const u8 *nav_kind;                   // per edge: 0 walk, 1 teleport, 2 ladder, 3+J jump (J: takeoff 1/16 units before the landing node), 255 drop
    const s16 *tp; u16 n_tp;              // netgame teleporter flags, block order: x, y, z (Q8 feet), yaw, kind (1 entrance, 2 exit) | id << 8
    const s16 *ladders; u16 n_ladders;    // cx, cz, nx, nz (Q14, out of the face), half width, y0, climb top, landing x, y, z, exit dir x, z (Q14)
    const s16 *glow; u16 n_glow;          // teleporter shield field tris: 3 x (x, y, z) Q8, 3 x (u, v) Q4 texels of the 64x64 maps
    const u8 *glow_lut;                   // 3 x 256: palette index -> index with the shield colour added (levels 1..3)
    const u16 *sky_rows;                  // optional full-row dictionary IDs; sky rows stay contiguous for DMA
    const u8 *mortar_glow_lut;            // 32 x 256: owned source emitted RGB added to the finished background
} MapDesc;

extern const MapDesc *const map_table[MAP_COUNT];
extern const unsigned char glow_static[4096], glow_plasma[4096];   // teleporter shield maps (pack_maps.py)
extern MapDesc map_cur;
extern u8 map_id;                         // index of map_cur in map_table
void map_select(int id);                  // outside any frame (match start)
void render_map_load(void);               // render.arm.c: per-map caches
void collide_map_load(void);              // collide.arm.c

#define WORLD_LIGHT_LEVELS 16
#define world_palette      (map_cur.palette)
#define world_colormap     (map_cur.colormap)
#define world_sky          (map_cur.sky)
#define world_sky_rows     (map_cur.sky_rows)
#define WORLD_SKY_W        (map_cur.sky_w)
#define WORLD_SKY_H        (map_cur.sky_h)
#define WORLD_SKY_HORIZON  (map_cur.sky_horizon)
#define world_texels       (map_cur.texels)
#define world_tex_rom      (map_cur.tex_rom)
#define world_tex_info     (map_cur.tex_info)
#define WORLD_TEX_EWRAM    (map_cur.n_tex_ewram)
#define world_water_frames (map_cur.water_frames)
#define WORLD_WATER_FRAMES (map_cur.n_water_frames)
#define WORLD_WATER_MAT    (map_cur.water_mat)
#define WORLD_WATER_RATE   (map_cur.water_rate)
#define WORLD_WATER_SOLID  (map_cur.water_solid)
#define world_materials    (map_cur.materials)
#define WORLD_MATERIALS    (map_cur.n_materials)
#define world_verts        (map_cur.verts)
#define WORLD_VERTS        (map_cur.n_verts)
#define world_tris         (map_cur.tris)
#define WORLD_TRIS         (map_cur.n_tris)
#define WORLD_PLANED_TRIS  (map_cur.n_planed_tris)
#define world_clusters     (map_cur.clusters)
#define world_cluster_imp  (map_cur.cluster_imp)
#define WORLD_CLUSTERS     (map_cur.n_clusters)
#define world_impostors    (map_cur.impostors)
#define world_imp_sheet    (map_cur.imp_sheet)
#define world_imp_rows     (map_cur.imp_rows)
#define WORLD_IMPOSTORS    (map_cur.n_impostors)
#define WORLD_IMP_W        (map_cur.imp_w)
#define WORLD_IMP_H        (map_cur.imp_h)
#define WORLD_IMP_SHEET_W  (map_cur.imp_sheet_w)
#define col_verts          (map_cur.cverts)
#define COL_VERTS          (map_cur.n_col_verts)
#define col_tris           (map_cur.ctris)
#define COL_TRIS           (map_cur.n_col_tris)
#define world_pvs          (map_cur.pvs)          // raw unique rows or the word dictionary
#define world_pvs_index    (map_cur.pvs_index)    // row per view cell
#define PVS_X0             (map_cur.pvs_x0)
#define PVS_Z0             (map_cur.pvs_z0)
#define PVS_W              (map_cur.pvs_w)
#define PVS_H              (map_cur.pvs_h)
#define PVS_WORDS          (map_cur.pvs_words)
#define COL_GRID_X0        (map_cur.col_x0)
#define COL_GRID_Z0        (map_cur.col_z0)
#define COL_GRID_W         (map_cur.col_w)
#define COL_GRID_H         (map_cur.col_h)
#define col_cell_start     (map_cur.cell_start)
#define col_cell_top       (map_cur.cell_top)
#define col_cell_list      (map_cur.cell_list)
#define world_spawns       (map_cur.spawns)
#define WORLD_SPAWNS       (map_cur.n_spawns)
#define world_pickups      (map_cur.pickups)
#define WORLD_PICKUPS      (map_cur.n_pickups)
#define nav_nodes          (map_cur.nav_xyz)
#define nav_start          (map_cur.nav_first)
#define nav_list           (map_cur.nav_edges)
#define NAV_NODES          (map_cur.n_nav_nodes)
#define NAV_EDGES          (map_cur.n_nav_edges)
enum { NAVK_WALK, NAVK_TELE, NAVK_LADDER, NAVK_JUMP0, NAVK_DROP = 255 };
