// Runtime map selection (src/map.h): the cooked tables stay in ROM.
#include "engine.h"
#include "map.h"

EWRAM_BSS MapDesc map_cur;
u8 map_id = 0xFF;

void map_select(int id) {
    if (id < 0 || id >= MAP_COUNT) id = 0;
    menu_background_invalidate();
    map_cur = *map_table[id];
    map_id = (u8)id;
    render_map_load();
    collide_map_load();
}
