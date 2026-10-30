# Building HCE+PC GBA

The repository holds no game data. You build the ROM on your own computer from
your own legally obtained game copies; the installer reads them in place and
writes everything it derives into the ignored `assets-local/` and `build/`
folders. Nothing derived from a game copy may be committed or uploaded.

## Requirements

| Item | Notes |
|---|---|
| Your Xbox multiplayer map files | Required. The folder holding `ui.map`, `beavercreek.map` and the other multiplayer caches (version 5). |
| Your PC map files | Optional, for the six extra maps: Invader-normalized version 5 copies, plus optionally the retail version 7 folder (used for one weapon's sounds). |
| Invader tag definitions | The `invader/src/tag/hek/definition` folder from an Invader source checkout (GPL-3.0). Read in place, never copied. |
| Python 3 with Tk, Pillow and numpy | For the installer and tools. |
| devkitPro devkitARM and MSYS2 `make` | Default locations `C:\msys64\opt\devkitpro` and `C:\msys64\usr\bin\make.exe`; set `DEVKITPRO` / `DEVKITARM` otherwise. |
| mGBA 0.10 or newer | Optional, for testing. The developer harness expects it in `tools-local/mgba/`. |

The installer only opens your source folders for reading. It refuses a source
folder inside `assets-local/`, `build/`, `private/` or `tools-local/`, and it
records each source file's size and time before and after a run.

## Installer

Graphical wizard:

```
python -m installer
```

(or double-click `installer\Start Installer.cmd`). The steps are:

1. **Sources**: choose the Xbox maps folder, optionally the PC folders, the
   Invader definitions and `make`. **Next** validates each cache by its header
   only (signature, version, internal name, multiplayer type, size bound).
2. **Maps**: the status of every map; tick the maps to convert and pick the
   default map. Every ticked map goes into the one ROM (all 19 fit).
3. **Options**: choose which stages run. Copying the ROM to an SD card is
   opt-in and off by default.
4. **Build**: live progress and the full tool log, with **Cancel**.
5. **Done**: the ROM path, size and SHA-256.

Command line, with the same settings file (`assets-local/installer.json`):

```
python -m installer --xbox-maps <folder> [--pc-v5-maps <folder>] [--pc-maps <folder>]
                    [--definitions <invader definition folder>] [--make <make.exe>]
                    [--maps <name,name> | all] [--rom-map <name>]
                    [--skip extract,bake,audio,cook,make] [--sd-folder <folder>]
                    --validate | --plan | --build
```

`--plan` prints every command without running anything.

The six PC-only maps' menu cards come from your PC install's HEK UI bitmap
tag (`ui/shell/bitmaps/mp_map_grafix.bitmap`). The wizard has no field for it
yet: add `"pc_hek_tags": "<folder holding ui/>"` to
`assets-local/installer.json`, or set `HCE_GBA_PC_HEK_TAGS`. Without it those
six maps get no card picture.

## Plain `make`

After the installer has run once, a plain `make` from the repository root
rebuilds `build/hce-pc-gba.gba` from the converted files. It packs every map
extracted into `assets-local/maps/<map>/` (Battle Creek first), or the maps
you name:

```
make                                   # every extracted map
make MAPS="beavercreek bloodgulch"     # a smaller ROM; the first map is the default
make MAP=beavercreek                   # one map
```

On MSYS2, pass `APPDATA` and `USERPROFILE` to `make` if Pillow is installed in
your user site folder. A map whose package is missing stops the build with a
message; run the installer again for it.

## Pipeline

Each stage is a separate tool run from the repository root:

| Stage | Tool | Writes (ignored) |
|---|---|---|
| extract | `tools/extract/extract_map.py <map> --cache <file>` | `assets-local/maps/<map>/` |
| bake | `tools/bake/bake_all.py`, `tools/extract/bake_map_world.py <map>` | `assets-local/baked/` |
| audio | `tools/bake/audio/bake_audio.py`, `tools/cook_music.py --source cache` | `assets-local/baked/audio/`, `build/gen/` |
| cook | `tools/cook_map.py <map>` (the first cook of a map runs its PVS, minutes for the large maps) | `build/gen/maps/<map>/` |
| make | `make MAPS="<default map> <others...>"` (MSYS2, devkitARM; `tools/pack_maps.py` packs the maps, `tools/map_budget.py` checks each map's ROM size) | `build/hce-pc-gba.gba` |

The installer passes the source folders to the tools as `HCE_GBA_XBOX_MAPS`,
`HCE_GBA_PC_V5_MAPS`, `HCE_GBA_PC_MAPS` and `HCE_GBA_INVADER_DEFS`
(`tools/bake/sources.py` also reads them from `assets-local/installer.json`).

## Original art

The authored art in `art/` is drawn by the generator scripts in `art/src/`.
Images are not committed; regenerate them when you need them:

```
python -B art/src/font8.py
python -B art/src/hud.py
python -B art/src/check_art.py
```

(and the other generators in `art/src/`). Files baked by the installer take
precedence, and the cooker uses simple placeholders for anything missing. The
soldier sheet comes from the installer's bake of the project's own original
soldier model (`tools/bake/soldier.py`); the title screen is the text
"HCE+PC GBA" over the menu background.

## Developer checks

```
python -B tools/check_no_ip.py                    # no game-derived files outside ignored folders
python -I tools/release/security_scan.py --root . # personal data, secrets, binaries, generated data
python -I tools/release/legal_check.py --root .   # licence files and required notices
python -B tools/mgba_harness.py smoke             # emulator smoke test (needs mGBA in tools-local/)
```

Emulator results are not hardware acceptance; say which you used when you
report a result.
