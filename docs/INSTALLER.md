# Owned-media installer

Updated November 2, 2026. The installer builds locally from owned, read-only
game files. Game-derived assets, meshes, audio, Blender checkpoints, generated
code and ROMs belong in ignored output folders. Nothing is published by this tool.

## Run

Open `installer/Start Installer.cmd`, or run `python -B -m installer`.
The Sources page has **Game files**, **Build tools and optional files**, and
**PC conversion tools** tabs. Then choose maps, stages and optional SD delivery.
New settings select all 19 maps. Saved settings keep their previous selection.

SUPER LOW vehicle rendering uses verified original96px near captures, including
the source +30/+45degree chase-camera views, and all-angle24px distant sprites.
Lossless bounded cell compression preserves those pixels. Keep original geometry,
pose-binding, alpha, source checkpoint/palette hashes and extended-coverage checks enabled.
See [the runtime coverage and limits](SUPER-LOW-VEHICLES.md).

CLI examples, from the project root:

```powershell
python -B -m installer --maps all --validate
python -B -m installer --maps all --plan
python -B -m installer --maps all --build
```

Use `--xbox-maps`, `--pc-v5-maps`, `--pc-maps`, `--pc-campaign-maps`,
`--definitions`, `--blender`, `--make`, `--invader-tools` and `--ffmpeg` to change paths. `--rom-map` chooses the
starting map; `--maps` accepts `all` or a comma-separated list. `all` reports
missing selected maps instead of silently building a subset. `--skip` accepts
`extract,bake,audio,cook,make`; skip a stage only when its prepared outputs are
already current. `--plan` and `--validate` do not run bakes or write a card.
`--build` saves settings in ignored `assets-local/installer.json`.

## Inputs

| Field | Required files and purpose |
|---|---|
| Xbox maps | Valid v5 `ui.map`, `beavercreek.map` and the selected Xbox multiplayer caches; shared game art, player, effects, audio and map data |
| Prepared PC v5, optional | Advanced fallback containing previously normalized caches. Leave empty for automatic conversion from retail PC maps. Full art needs `dangercanyon.map` and `deathisland.map` regardless of the selected Xbox maps |
| Retail PC maps | Original v7 `dangercanyon.map` and `sounds.map` for source PC-exclusive weapon audio, including the retail flamethrower. Required even for an Xbox-only map selection when audio is rebuilt. `ui.map` plus `bitmaps.map` provide PC map menu cards |
| PC campaign maps | Original v7 `a50.map` and shared `bitmaps.map`; also `sounds.map` for campaign vehicle audio. May be the same folder as retail PC maps |
| Invader definitions | `src/tag/hek/definition` inside an Invader checkout, including the associated `include/invader/hek/fourcc.hpp`; read in place |
| Invader tools and FFmpeg | Required for automatic PC conversion. External `invader-extract`, `convert`, `refactor`, `bludgeon`, `edit`, `sound`, `build` executables and `ffmpeg.exe`; not bundled into this project |
| Blender | Executable used for headless vehicle mesh, atlas, far-sprite and tyre bakes; installed Blender versions are detected |
| MSYS make and devkitARM | MSYS `make.exe` and devkitARM compiler/binutils; defaults use `<MSYS>` |
| PC HEK tags, optional | Fallback `ui/shell/bitmaps/mp_map_grafix.bitmap` for PC menu cards when the retail UI bitmap cannot be read |

Python needs Pillow and NumPy. Current local development uses Python 3.14 and
Blender 5.2. Source folder validation checks cache headers and required resources
before a long bake. Source inputs must be outside project output directories.
The installer snapshots source sizes and modification times, and stops delivery
if those change during the run. Sources are opened for reading only.

The installer starts from extracted Xbox v5 and retail PC v7 folders, with prepared
PC v5 copies as an optional fallback. Disc/XISO extraction remains a separate
preparation step. MCC input is unsupported. A successful local incremental build
does not prove the entire clean-install path works; see verification below.

## Pipeline

Global quality presets and individual visual options are runtime settings shared by normal builds and installer builds; see [QUALITY-PRESETS.md](QUALITY-PRESETS.md). Presets do not select substitute art/audio banks at install time. Keep source asset bakes present so the player can switch quality without reinstalling, and preserve the appended SRAM settings migration in the runtime sources.

1. When prepared PC copies are omitted, derive private converter caches using
   `tools/prepare_pc_maps.py`. It checks source hashes, converts model/shader tag
   formats, normalizes HUD scales and audio codecs, validates each resulting v5
   map, and verifies copies into `assets-local/pc-normalized/maps`. Work and logs
   stay under that ignored output folder. These are converter inputs and are not
   intended to boot on an Xbox. Ogg pages are checked against the
   [Xiph framing specification](https://xiph.org/ogg/doc/framing.html).
   Extract selected map geometry, collision, spawns, items and scenario metadata
   with `tools/extract/extract_map.py`.
2. Run the shared art bake: owned multiplayer player geometry, weapon-specific
   cycles, armor color keys, pickups, source first-person weapons/hands, source AR muzzle
   variants, mounted-weapon HUDs, menu art and effects. Finalize the shared player
   palette using only non-armor colors for non-armor pixels, then audit the exact
   source mask. Profile colors cannot recolor weapon or faceplate pixels. Bake the
   shotgun's four reload phases and six magazine weapons' source empty/full
   reload cycles with `tools/bake_reload.py`; per-frame hashes and
   exact armor masks bind those images to their source clips and timings. Bake the
   seven additional backward/strafe/crouch-walk source cycles and derive pickup
   world sizes and pivots from each model's bake camera. Bake selected world
   materials, source surface-detail metadata, skies and map cards.
3. Run `bake_vehicle_pipeline.py --phase prepare`. Re-extract source vehicles,
   collision spheres and scenario placements; build full meshes, high/medium
   alternatives, source atlases and far sprites. Headless Blender uses a separate
   scene and saves `_002.blend` checkpoints. It does not edit an open GUI file.
   Extract the Wraith/Scorpion source combat contracts with
   `tools/bake_vehicle_combat.py`; its cooker writes runtime timing, muzzle and
   projectile constants without fallback tuning.
   Independent vehicle renders run two at a time by default. The vehicle tool's
   `--jobs 1` through `--jobs 4` option controls that limit; each Blender process
   uses two threads.
   A separate packing step writes portable `vehicles/library/*_002.blend` files
   with textures embedded and an output manifest. Original work checkpoints are
   preserved, so the library files can be reused in other local projects.
4. Bake audio from Xbox and PC source tags, run `check_audio.py`, and cook source
   menu music. Actual multiplayer player voice is used; empty source dialogue
   slots remain empty. The audio audit lists documented source N/A events.
5. Cook each selected map, including 10-bit material indices and the Death Island
   water bound. The distant ocean is trimmed; map water remains. Audit vehicle
   tiers against the selected cooked palette. The runtime cooker accepts a tier
   only with a matching mesh hash and the existing whole-vehicle fidelity gate.
6. Check prepared outputs, run MSYS make, then verify ROM/header, selected map
   order, native GBA loading overviews and hardware memory budgets. Make generates
   source surface-detail tables and compressed loading images from cooked maps.
   Visibility tables choose raw rows or a lossless 16-bit word dictionary per
   map, with exact round-trip checks. The renderer caches one decoded camera row.
   Pickup bounds must match the current source sheet's pixels, cell order and
   models; directional player sheets must match the current armor palette.
7. If requested, copy the resulting ROM to a new SD filename and verify it.

Vehicle work is cached under `assets-local/baked/vehicle_work/<input hash>/`.
The hash covers recipes, source files, definitions, selected maps/vehicles and the
Blender binary identity. Only completed stages receive cache stamps. A failed
Blender script returns a failing process status. Cancellation stops the build's
own process tree, including its headless Blender children.

Environment overrides match settings: `HCE_GBA_XBOX_MAPS`, `HCE_GBA_PC_V5_MAPS`,
`HCE_GBA_PC_MAPS`, `HCE_GBA_PC_CAMPAIGN_MAPS`, `HCE_GBA_PC_HEK_TAGS` and
`HCE_GBA_INVADER_DEFS`. `HCE_GBA_INSTALLER_CONFIG` selects another settings file
for bake tools. `HCE_GBA_MUSIC_SOURCE=cache` selects owned-source music.
Developer-only `HCE_GBA_BAKED_OUT` isolates bake experiments inside this project;
it is not a separate complete installer workspace.

## SD delivery

Delivery is opt-in through the wizard or `--sd-folder`. The installer preserves
existing files in place and chooses a new name:
`HCE-PC-GBA-YYYYMMDD-HHMMSS-<hash8>.gba`. A filename collision gets a
numeric suffix. A uniquely named temporary file is flushed, read back and SHA-256
checked before rename, then checked again. Existing games, saves and firmware are
not moved or replaced. Cancellation before copying writes nothing.

For automated delivery, verify the intended live volume identity and device
markers first, and use the exact ROM that passed gameplay validation. Installer
output checks cover source contracts and size/memory limits; they do not replace
emulator gameplay tests or a physical GBA/link-cable test.

## Verification and remaining work

November 2 hardware repairs add full source first-person hands with exact armor
masks, source shotgun and magazine reload phases, source vehicle particles/reticles and
combat tuning, and source-supported CUSTOM placements on the eight large outdoor
maps. Indoor/small maps disable vehicle options while retaining outdoor settings.
Per-map limits and the 32-vehicle total limit are visible in the menu. The solo
sandbox radial option is saved separately and is disabled during link play.

The audio decoder now includes the predictor, ignores the padding nibble and
uses independently verified integer rounding. Authored mono/stereo block checks
run in the installer; the full source audit covers Xbox, normalized PC and retail
PC/campaign sounds. Independent FFmpeg checks matched 170 source permutations,
including 11 directly read from retail PC sources and 47 stereo permutations.
The set has 193 baked events and five documented source N/A events. The Wraith's
two simultaneous source launch layers are mixed into one sample so effect-voice
contention cannot discard half of the cue. Source phase-specific engine pitch
modifiers drive the engine mixer; its fractional cursor has an independent
native C/sample comparison. Source engine fades and inputs absent from the GBA
simulation (secondary boost/hover modulation) remain explicit limitations. Its budget
is 3 MiB + 192 KiB so full source loops can be retained; the final 32 MiB ROM
limit remains enforced. Menu music uses the same corrected decoder.

All selected maps bake a sky. Missing source sky models get a source-fog-colored
flat backdrop with the owned ring plate; source shader stages supply the other
panoramas. Collision cooking clips source faces at the coordinate limit instead
of discarding their valid portions. Existing-cook refresh tools preserve every
unrelated render array and are developer integration tools, not replacements for
the normal clean installer pipeline.

The prepared-input plan now has 94 commands (95 with automatic PC conversion),
including the separate source-derived world-palette basis bake. A tested-build
comparison adds one command when enabled.
Source validation, plan coverage and local delivery
tests cover filename collision, preservation of an older build, SHA readback and
cancellation. Output checks reject old procedural hands, changed armor masks,
missing reload phases, stale decoder/music revisions, missing source particle or
Wraith reticle data, old collision range handling and inconsistent vehicle limits.
The November 2 candidate 025 builds at 33,311,396 bytes with a 3,168-byte
IWRAM stack region and 356 bytes of free EWRAM. Its SHA-256 is
`4d1759eeece2a78270964c49d1f7f8e35159afaf669dfb3615421916d03668a4`.
These are build limits, not full gameplay acceptance. The user requested this
exact candidate on both cards for hardware audio testing before final acceptance;
the private delivery receipt records completed copies and readback hashes.

Near vehicle sprites use the complete original highest-detail geometry at a
96-pixel capture size, with smaller true distant captures retained. Sparse
source frame IDs are explicitly bound to dense ROM indices; every body, roll
and turret lookup round-trips to its source pose. The cooker uses actual
source-pixel palette representatives and excludes transparent and player armor
slots when mapping to hardware colors. Installer guards reject missing near
renders, changed sheet hashes and stale pose mappings. Packed Blender scenes
are retained as `_002.blend` checkpoints and versioned before replacement.

The pistol flash uses source sprite registration and additive layers before
pixel reduction. The Wraith uses its source blue core, trailing ribbon and
explosion/flare data. Both bakes have source and output checks in the installer.
Mounted flashes have protected actual source colors in each map's existing
unlit effect palette. The Wraith charge core now uses source additive emission, reduced into 32
classes with an 8,192-byte background-composition table per map. Deferred
composition adds its hot-blue light to the finished scene without claiming
opaque coverage. Guards verify the source image, class plane and every map table.
Live player armor colors have a separate non-darkening fallback. A native
framebuffer test passes; final visual and wall-occlusion review remains pending. Narrow
refresh tools prove unchanged world arrays and palette colors; source-hash-only
refresh rejects any change to the protected color contract.

The preceding candidate 016 builds at 32,761,184
bytes, with a 3,100-byte IWRAM stack region and 576 bytes of free EWRAM. Its
movement, art-row, held machine-gun/audio, viewport, save recovery, jump, ladder,
deterministic self-test and loopback checks pass. Runtime visibility comparisons
passed on all 19 maps in candidate 014. These figures are
specific to that build, not promises for future generated assets.

A separate clean-output Ghost vehicle regeneration trial completed: source
meshes, high/medium alternatives, atlases, far sprites and a `_002.blend`. Its
high mesh passes the whole-vehicle gate (0.953 minimum silhouette IoU); its medium
mesh misses the gate (0.916) and uses the fuller fallback. Far sprite comparison
against the cinematic mesh has a 0.993 minimum. Source placements regenerated for
all 19 maps with matching counts, positions, orientations, teams and spawn flags.
A full seven-type vehicle regeneration/audit/portable-Blender trial completed in
a separate output folder. The
complete fresh-install all-map vehicle/art/audio/world rebuild is not yet verified.
All six retail PC conversion trials completed and their derived maps pass the GBA
extractor. Fresh art regeneration passes 83 checks; fresh audio passes its source
audit and all 183 WAV files match the current source-derived audio byte for byte.
The output guard also rejects changed pickup pixels, reordered cells, invalid
physical sizes and mismatched source models; those failure cases were exercised
with temporary copies. Candidate 016 passed its then-current output guard and
was copied to both verified cards with matching SHA readback. Its files are preserved while candidate 025 is supplied separately for
user-requested hardware audio testing. Physical gameplay and
link-cable tests remain outstanding.
Full-pose shield-hit rendering, further performance work, the audio limitations
above and the complete clean all-map rebuild remain; the installer does not
imply these are complete.

`tools/check_no_ip.py` must pass before packaging authored tools. It rejects
unignored retail caches, disc/ROM files, audio, mesh blobs and large generated
source tables. Required third-party notices and source-layout license boundaries
remain in force. Generated media and private test receipts stay ignored.

Candidate 025 also uses exact vehicle rest/slide and negative-contact caches.
A matched 300-tick native comparison preserved all vehicle-state bytes and
periodic hashes while reducing the measured vehicle phase by 50.7 percent.
This does not establish an overall frame-rate gain or resolved audible stutter.
The audio driver is unchanged; timing observers expose missed deadlines without
hiding long mixer calls. Actual emitted-audio verification remains open.
Earlier 19-map source/plan, preservation, cancellation and copy tests passed
with the preceding 93-command plan. The current plan adds the palette-basis bake
for 94 commands (95 with PC conversion), plus one optional reference comparison.
Final same-candidate regressions,
all-map sky coverage and a complete clean all-map installation remain open.

## Compare an installation with a tested build

The Options page accepts an optional tested-build folder containing exactly one `.gba` and one `.elf` file. The CLI equivalent is `--reference-build <folder>`. The folder must be separate from the candidate build folder. The comparison independently reads both ROMs and compiled resource objects, including full sound and music PCM. Every ROM byte must match; the explicitly documented exception is the cartridge title and its header checksum, which do not replace in-game title artwork. A mismatch, stale comparison report or changed reference stops completion and SD copying. The Done page only reports a tested-build match after the gate succeeds. The local reference and generated reports stay outside source packages.

The reference gate has six flow/failure checks and the underlying comparator has twelve mutation checks. Actual GUI navigation verified the new field, its saved025 reference, all-map selection and the visible mismatch warning. Complete fresh-install parity remains in progress. The first clean GUI diagnostic uses all nineteen maps and all stages with SD copying disabled. It has exposed real historical presentation and palette differences, so compilation or a successful plan is not described as build025 parity.
