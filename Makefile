# HCE+PC GBA - Quick Battle slice. Run from MSYS2 or Git Bash with devkitARM.
.DEFAULT_GOAL := all
# Maps: all 19 by default, or make MAPS="beavercreek hangemhigh ..." (each needs its package + world bake).
DEVKITPRO ?= C:/msys64/opt/devkitpro
DEVKITARM ?= $(DEVKITPRO)/devkitARM
PY        ?= python
# MSYS make drops APPDATA, which hides the user-site Pillow install; pass it on.
export APPDATA
export USERPROFILE
CC        := $(DEVKITARM)/bin/arm-none-eabi-gcc
CXX       := $(DEVKITARM)/bin/arm-none-eabi-g++
OBJCOPY   := $(DEVKITARM)/bin/arm-none-eabi-objcopy
GBAFIX    := $(DEVKITPRO)/tools/bin/gbafix

TARGET := build/hce-pc-gba
GEN    := build/gen
OBJ    := build/obj

# Maps in the ROM (see the world rules below): all 19 by default; MAP=<map> or
# MAPS="<map> ..." builds a smaller ROM (the first map is the default).
ALL_MAPS := beavercreek hangemhigh chillout prisoner wizard damnation bloodgulch sidewinder ratrace carousel             longest putput boardingaction dangercanyon icefields timberland gephyrophobia deathisland infinity
# A plain `make` builds every map the installer has extracted into
# assets-local/maps/<map>/, in ALL_MAPS order (Battle Creek first).
ifdef MAP
MAPS ?= $(MAP)
else
MAPS ?= $(foreach m,$(ALL_MAPS),$(if $(wildcard assets-local/maps/$(m)/map.json),$(m)))
endif
ifeq ($(strip $(MAPS)),)
ifneq ($(MAKECMDGOALS),clean)
$(error No extracted maps in assets-local/maps/. Run the installer first: python -m installer)
endif
endif
REF_MAP := $(firstword $(MAPS))
MAP_SRC := $(patsubst %,$(GEN)/map_%.c,$(MAPS))

ARCH    := -mthumb-interwork -mcpu=arm7tdmi -mtune=arm7tdmi
CFLAGS  := -O2 -Wall -Wno-unused-function -ffast-math -fno-strict-aliasing $(ARCH) -Isrc -I$(GEN) -std=gnu11
LINKLIB := third_party/gba-link-connection/lib
# System Link transport (vendored gba-link-connection, MIT): C++17, no exceptions/RTTI, Thumb.
# LINK_WL_IWRAM=1 puts the wireless serial/timer ISRs in IWRAM (library option; costs IWRAM).
CXXFLAGS := -O2 -Wall -fno-exceptions -fno-rtti -fno-threadsafe-statics -std=c++17 $(ARCH) -mthumb -Isrc -I$(LINKLIB)
ifeq ($(LINK_WL_IWRAM),1)
CXXFLAGS += -DLINK_WIRELESS_PUT_ISR_IN_IWRAM
LINK_IWRAM_OBJ := $(OBJ)/link_wl_iwram.o
endif
LDFLAGS := -specs=gba.specs $(ARCH) -Wl,-Map,$(TARGET).map -Wl,--gc-sections

THUMB_SRC := src/sys.c src/map.c src/game.c src/menu.c src/hud.c src/text_sound.c src/audio.c src/radial.c src/profile.c src/motion.c src/controls.c src/net.c src/vehicle.c src/ground.c
ARM_SRC   := src/render.arm.c src/collide.arm.c
DATA_SRC  := $(MAP_SRC) $(GEN)/map_table.c $(GEN)/art_data.c $(GEN)/radial_data.c $(GEN)/vehicle_data.c $(GEN)/vehicle_sprite_data.c $(GEN)/overhead_data.c $(GEN)/ground_data.c
OBJS := $(patsubst src/%.c,$(OBJ)/%.o,$(THUMB_SRC) $(ARM_SRC)) $(patsubst $(GEN)/%.c,$(OBJ)/%.o,$(DATA_SRC)) $(OBJ)/music.o $(OBJ)/sfx.o $(OBJ)/link.o $(LINK_IWRAM_OBJ)
$(OBJS): Makefile

all: $(TARGET).gba

# Worlds: the generic map cooker (tools/cook_map.py) on each map's extracted
# package, then tools/pack_maps.py links them into one runtime map table
# (src/map.h). The first map of MAPS is the default and the reference palette
# the world sprites are cooked into (tools/cook_art.py).
# Sprite sheets that are not world palette inputs (cook_art.py world_sprite_images): a new one
# must not re-cook every world.
NOT_PALETTE := assets-local/baked/sprites/soldier_seated.png assets-local/baked/sprites/mortar_core.png
COOK_DEPS := tools/cook_map.py tools/cook_battle_creek.py tools/collision_geometry.py tools/cook_art.py tools/pvs_battle_creek.py tools/fx_palette.py tools/palette_basis.py tools/bake_palette_basis.py $(wildcard assets-local/baked/palette_basis/*)
world_dir = $(if $(filter beavercreek,$(1)),assets-local/baked/world,assets-local/baked/maps/$(1)/world)

.SECONDEXPANSION:
$(GEN)/maps/%/world_data.c $(GEN)/maps/%/world_data.h $(GEN)/maps/%/world_palette.json: $(COOK_DEPS) assets-local/maps/%/map.json $$(filter-out $(NOT_PALETTE),$$(wildcard $$(call world_dir,$$*)/* assets-local/baked/sky/$$*_sky.png assets-local/baked/sprites/*.png))
	$(PY) -B -W ignore tools/cook_map.py $*

$(GEN)/world_palette.json: $(GEN)/maps/$(REF_MAP)/world_palette.json
	cp $(GEN)/maps/$(REF_MAP)/world_palette.json $(GEN)/maps/$(REF_MAP)/world_palette_meta.json $(GEN)/

# pack_maps also cooks each map's traversal data (tools/cook_traversal.py: teleporters, ladders,
# jump/drop/teleport/ladder nav links, teleporter shield fields, reach report).
$(GEN)/map_table.c $(GEN)/map_table.h $(MAP_SRC) &: tools/pack_maps.py tools/fx_palette.py tools/mortar_glow.py tools/pvs_words.py tools/sky_rows.py tools/cook_traversal.py $(wildcard assets-local/traversal/*) $(foreach m,$(MAPS),$(GEN)/maps/$(m)/world_data.c) $(GEN)/art_data.h $(wildcard assets-local/baked/sprites/mortar_core.*)
	$(PY) -B tools/pack_maps.py $(MAPS)

$(GEN)/art_data.c $(GEN)/art_data.h &: tools/cook_art.py tools/melee_contract.py tools/melee_obj.py tools/bake/bake_melee.py tools/reload_contract.py tools/reload_obj.py tools/bake_reload.py tools/bake/needler_source.py tools/needler_color_contract.py tools/bake_needler_world.py tools/needler_world_contract.py tools/flame_source.py tools/viewmodel_color_contract.py tools/plasma_rifle_flash_contract.py tools/world_pistol_flash_contract.py tools/bake/world_pistol_flash.py tools/bake/player_palette.py tools/finalize_player_palette.py tools/bake/bake_soldier_weapons.py tools/bake/plasma_rifle_flash.py tools/bake/ar_flash.py tools/bake/viewmodel_palette.py tools/fx_palette.py tools/mortar_glow.py tools/cook_vehicle_combat.py tools/gba_lz.py tools/sprite_rows.py $(GEN)/world_palette.json $(wildcard art/*/*.png art/hud/*.json assets-local/baked/*/*.png assets-local/baked/*/*.json assets-local/baked/sprites/flame_source.4bpp assets-local/baked/vehicles/hud/*)
	$(PY) -B -W ignore tools/cook_art.py

$(GEN)/overhead_data.c $(GEN)/overhead_data.h &: tools/cook_overheads.py tools/bake/bake_overheads_gba.py tools/gba_lz.py $(foreach m,$(MAPS),$(GEN)/maps/$(m)/world_data.c) $(wildcard assets-local/baked/overheads/*.png assets-local/baked/overheads/*.json)
	$(PY) -B -W ignore tools/cook_overheads.py $(MAPS)

$(OBJ)/menu.o: $(GEN)/overhead_data.h

$(GEN)/ground_data.c: tools/cook_ground.py $(foreach m,$(MAPS),$(GEN)/maps/$(m)/world_data.c) $(foreach m,$(MAPS),$(call world_dir,$(m))/materials.json)
	$(PY) -B -W ignore tools/cook_ground.py $(MAPS)

# Vehicle meshes (tools/bake/bake_vehicles.py) and placements, atlases in each map's palette.
$(GEN)/vehicle_data.c: tools/cook_vehicles.py tools/vehicle_spawn_layout.py src/vehicle.c src/collide.arm.c $(GEN)/map_table.h $(wildcard assets-local/baked/vehicles/* assets-local/baked/vehicles/placements/*.json assets-local/baked/vehicles/sprites/*_near.json assets-local/baked/vehicles/tiers/*.json assets-local/baked/vehicles/tiers/*/*) $(foreach m,$(MAPS),$(GEN)/maps/$(m)/world_palette.json $(GEN)/maps/$(m)/world_data.c) src/game.c $(GEN)/sin_lut.inc
	$(PY) -B tools/cook_vehicles.py $(MAPS)

$(OBJ)/vehicle_data.o: src/vehicle.h
$(OBJ)/vehicle_sprite_data.o: src/vehicle.h
$(GEN)/vehicle_sprite_data.c: tools/cook_vehicle_sprites.py tools/cook_vehicles.py $(GEN)/map_table.h $(wildcard assets-local/baked/vehicles/sprites/*) $(foreach m,$(MAPS),$(GEN)/maps/$(m)/world_palette.json)
	$(PY) -B -W ignore tools/cook_vehicle_sprites.py $(MAPS)

# Weapon tuning from the owned tags (assets-local/baked/weapons/tuning.json): integer constants for the sim.
$(GEN)/tuning_data.h: tools/cook_tuning.py $(wildcard assets-local/baked/weapons/tuning.json)
	$(PY) -B tools/cook_tuning.py

$(GEN)/vehicle_combat_data.h: tools/cook_vehicle_combat.py assets-local/baked/vehicles/combat.json
	$(PY) -B tools/cook_vehicle_combat.py

$(GEN)/radial_data.c $(GEN)/radial_data.h: tools/cook_radial.py
	$(PY) -B tools/cook_radial.py

# Menu music decoded from the owned ui.map (retail-derived, build/ only).
$(GEN)/music.bin $(GEN)/music.s $(GEN)/music.h: tools/cook_music.py
	$(PY) -B tools/cook_music.py

$(OBJ)/music.o: $(GEN)/music.s $(GEN)/music.bin | $(OBJ)
	$(CC) $(ARCH) -c $< -o $@

$(OBJ)/audio.o: $(GEN)/music.h $(GEN)/sfx_data.h
$(OBJ)/text_sound.o $(OBJ)/menu.o $(OBJ)/game.o: $(GEN)/sfx_data.h

# Game sound effects baked from the owned disc (tools/bake/audio), mixed at runtime.
$(GEN)/sfx.bin $(GEN)/sfx.s $(GEN)/sfx_data.h &: tools/cook_sfx.py tools/bake/audio/weapon_actions.py tools/bake/audio/engine_contract.py tools/bake/audio/xbox_sound.py $(wildcard assets-local/baked/audio/*.wav assets-local/baked/audio/*.json)
	$(PY) -B tools/cook_sfx.py

$(OBJ)/sfx.o: $(GEN)/sfx.s $(GEN)/sfx.bin | $(OBJ)
	$(CC) $(ARCH) -c $< -o $@

$(GEN)/sin_lut.inc $(GEN)/atan_lut.inc $(GEN)/recip_lut.inc: tools/gen_tables.py
	$(PY) -B tools/gen_tables.py

HEADERS := src/gba.h src/engine.h src/map.h src/vehicle.h src/ground.h src/hud.h src/radial.h src/link.h src/net.h src/motion.h src/controls.h $(GEN)/tuning_data.h $(GEN)/vehicle_combat_data.h $(GEN)/radial_data.h $(GEN)/map_table.h $(GEN)/art_data.h $(GEN)/sin_lut.inc $(GEN)/atan_lut.inc $(GEN)/recip_lut.inc

$(OBJ)/%.arm.o: src/%.arm.c $(HEADERS) | $(OBJ)
	$(CC) $(CFLAGS) -marm -O3 -c $< -o $@

$(OBJ)/link.o: src/link.cpp src/link.h src/gba.h $(wildcard $(LINKLIB)/*.hpp) | $(OBJ)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(OBJ)/link_wl_iwram.o: $(LINKLIB)/iwram_code/LinkWireless.cpp $(wildcard $(LINKLIB)/*.hpp) | $(OBJ)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(OBJ)/%.o: src/%.c $(HEADERS) | $(OBJ)
	$(CC) $(CFLAGS) -mthumb -c $< -o $@

$(OBJ)/%.o: $(GEN)/%.c $(GEN)/map_table.h $(GEN)/art_data.h src/map.h | $(OBJ)
	$(CC) $(CFLAGS) -mthumb -O0 -fdata-sections -c $< -o $@

$(OBJ):
	mkdir -p $(OBJ)

$(TARGET).elf: $(OBJS)
	$(CC) $(LDFLAGS) $(OBJS) -o $@

$(TARGET).gba: $(TARGET).elf
	$(OBJCOPY) -O binary $< $@
	$(GBAFIX) $@ -tHCEPCGBA -cHCQB -mCC -r0
	$(PY) -B tools/map_budget.py $< $(MAPS)

clean:
	rm -rf build/obj build/*.elf build/*.gba build/*.map

.PHONY: all clean
