# Installer guide

The installer builds the HCE+PC GBA ROM on your own computer from your own
legally obtained game copies. This repository contains no game assets: the
installer reads your copies in place (it never writes to them), and everything
it extracts, converts or builds stays in the ignored `assets-local/` and
`build/` folders on your machine. Never upload those folders or the ROM.

## What you need

| Item | Where it comes from | Required? |
|---|---|---|
| Xbox multiplayer map files | Your own backup of the original Xbox game disc: the `maps` folder with `ui.map`, `beavercreek.map` and the other multiplayer maps (cache version 5) | Yes |
| PC map files, version 5 copies | The six PC-only multiplayer maps (Danger Canyon, Death Island, Gephyrophobia, Ice Fields, Infinity, Timberland) from your own PC copy, converted to version 5 caches with Invader | Optional: without them those six maps, and the fuel rod gun and flamethrower art, are unavailable |
| PC retail maps, version 7 | The `maps` folder of your own PC install, including `ui.map` and `bitmaps.map` | Optional: the fuel rod gun's sounds, and the menu pictures of the six PC maps (read from `ui.map` plus `bitmaps.map`) |
| PC HEK tags folder (advanced, optional) | A folder holding `ui/shell/bitmaps/mp_map_grafix.bitmap` extracted from your own PC install | Only a fallback for the six PC map pictures when the PC retail maps folder isn't set |
| Invader tag definitions | The `invader/src/tag/hek/definition` folder of an Invader source checkout (GPL-3.0, from its own project) | Yes |
| Python 3 with Tk, Pillow and numpy | python.org, then `python -m pip install pillow numpy` | Yes |
| devkitPro devkitARM and MSYS2 `make` | devkitpro.org; default locations `C:\msys64\opt\devkitpro` and `C:\msys64\usr\bin\make.exe` | Yes |
| mGBA, an SD-card flash cartridge or another way to run a ROM | Your choice | To play |

Keep your own backups of your game copies; the installer does not make or
manage them.

## Run the graphical installer

```
python -m installer
```

or double-click `installer\Start Installer.cmd`. The wizard has five steps:

1. **Sources.** Choose your Xbox maps folder, and optionally the PC (v5) and
   PC retail (v7) maps folders (the PC retail folder also supplies the six PC
   maps' menu pictures; an Advanced field takes a HEK tags folder as a
   fallback). Choose the Invader definition folder and
   MSYS `make` (`make` is usually found automatically). **Next** checks each map
   file by its header only: signature, version, internal name, multiplayer
   type and size. A folder inside `assets-local/`, `build/`, `private/` or
   `tools-local/` is refused, so the outputs can never be mistaken for sources.
2. **Maps.** Every one of the 19 maps is listed with its status. Tick the maps
   to build (all 19 fit in one ROM) and pick the **default map** (first in
   Quick Battle and the lobby).
3. **Options.** Choose which stages run (normally all). Copying the ROM to an
   SD card is opt-in and off by default.
4. **Build.** Live progress and the full tool log, with **Cancel**. The first
   build of the large maps takes a while (their visibility data is computed
   once and then cached).
5. **Done.** The ROM path, size and SHA-256, and a button that opens the ROM
   folder.

The ROM is `build/hce-pc-gba.gba`.

## Command line

The same installer without the window. Settings persist in
`assets-local/installer.json` (ignored); options given here override them and
are saved on `--build`.

```
python -m installer --xbox-maps <folder> [--pc-v5-maps <folder>] [--pc-maps <folder>] [--pc-hek-tags <folder>]
                    [--definitions <invader definition folder>] [--make <make.exe>]
                    [--maps beavercreek,bloodgulch | all] [--rom-map beavercreek]
                    [--skip extract,bake,audio,cook,make] [--sd-folder <folder>]
                    --validate | --plan | --build
```

- `--validate` checks the sources and lists every map's status.
- `--plan` prints every command the build would run, without running any.
- `--build` runs the whole pipeline.

**PC map pictures.** The six PC-only maps' menu pictures come from your PC
retail `maps` folder: `ui.map` holds the picture list and `bitmaps.map` holds
the pixels. `--validate` and the wizard's Maps step show `preview: ok` or
`preview: missing` for every map. If you have no PC retail folder but do have
extracted HEK tags, set the Advanced field (`--pc-hek-tags`, or
`HCE_GBA_PC_HEK_TAGS`) to the folder that holds `ui/`. With neither, those six
maps have no picture on the map-select screen.

## Rebuild after the first run

Once the installer has run, a plain `make` from the repository root rebuilds
the ROM from the converted files (see [BUILDING.md](BUILDING.md)):

```
make                                 # every map the installer extracted
make MAPS="beavercreek bloodgulch"   # a smaller ROM; the first map is the default
```

## Copy the ROM to an SD card

Tick **Copy the finished ROM to an SD card folder** on the Options page (or
pass `--sd-folder <folder>`), and choose the folder on the card where your
cartridge looks for games. The installer:

1. moves any older `HCE-PC-GBA-*.gba` builds in that folder into
   `HCE-PC-GBA Backups\` (a name clash gets a `-moved-<time>` suffix);
2. copies the new ROM as `HCE-PC-GBA-<date>-<time>.gba` through a temporary
   file, reads it back and compares its SHA-256 with the build, then renames
   it and checks it again.

Nothing else on the card is touched. You can also copy `build/hce-pc-gba.gba`
yourself.

## If something goes wrong

- **A map shows an error on the Maps page.** The file is not a version 5
  multiplayer cache with the expected name (for example a PC retail file in
  the Xbox folder, or a renamed file). Point at the right folder.
- **"devkitARM not found" or "MSYS make not found".** Install devkitPro, or
  set `DEVKITARM` / choose `make.exe` on the Sources page.
- **Pillow or numpy missing.** `python -m pip install pillow numpy` for the
  same Python that runs the installer.
- **A build step fails.** The log names the tool and its message. Re-run with
  the same settings; stages that finished are fast the second time.

Please report problems without attaching game files or anything extracted
from them (see [SECURITY.md](../SECURITY.md) and
[CONTRIBUTING.md](../CONTRIBUTING.md)).
