# Player sprite contract

The installer bakes the owned multiplayer character model, textures and animation
graph with each of the ten world weapon models. Source-dependent data and renders
stay in ignored `assets-local/baked/`; nothing here grants publication permission.

Each `sprites/soldier_<weapon>.png` is 768x3072: eight facings, 32 rows, padded
96x96 cells, binary alpha and a shared 96-color palette. Its adjacent JSON
records model/graph dependencies, source clips, sampled frames and durations.

| State | First row | Frames |
|---|---:|---:|
| Idle | 0 | 2 |
| Walk | 2 | 8 |
| Fire | 10 | 4 |
| Melee | 14 | 4 |
| Reload | 18 | 4 |
| Airborne | 22 | 2 |
| Death | 24 | 6 |
| Crouch idle | 30 | 2 |

`players/directional_<weapon>.png` adds 28 rows in a separate 768x2688 sheet.
`tools/bake_player_directions.py` uses the same owned body, attachments and
camera, sampling four frames from each complete source movement cycle. The
cooker appends these rows to the standard sheet: 60 runtime poses per weapon.

| Movement state | Runtime first row | Frames |
|---|---:|---:|
| Backward | 32 | 4 |
| Strafe left | 36 | 4 |
| Strafe right | 40 | 4 |
| Crouch forward | 44 | 4 |
| Crouch backward | 48 | 4 |
| Crouch left | 52 | 4 |
| Crouch right | 56 | 4 |

Actual velocity relative to the actor's aim chooses the movement direction;
standing forward motion retains its eight-frame cycle. Firing, melee, reload,
airborne and death states take priority. Direction and stance are visual only.

Missing dedicated body clips retain the source idle pose and are explicitly
recorded; no recoil or reload pose is invented. Firing-effect plates remain
weapon-specific. The source animation graph's weapon class selects the hand and
grip binding. These ten classes attach the weapon to the source right-hand marker
with an empty grip label; a weapon's IK marker is not an attachment offset.

Armor uses the source shader's color-change mask. Its shaded pixels reserve
`#FF00FF`, `#C000C0`, `#800080`; runtime profile ramps replace only these keys.
The faceplate, undersuit, weapons and effects retain their own colors. Majority mask
coverage at downsampling prevents armor from bleeding into neighboring pixels.
The profile preview uses the same assault-rifle idle sprite as gameplay.
`tools/finalize_player_palette.py` excludes all three armor keys from the
non-armor quantization palette and checks the original mask pixel by pixel.
The installer verifies each resulting sheet's SHA receipt before building.

`tools/sprite_rows.py` trims transparent vertical margins per cell and horizontal
margins per row, then shares identical rows across all ten sheets and the eight
seated poses. Each original row is checked during cooking. Runtime reads frame
headers, row references and trimmed pixels from ROM without a decompression
buffer, preserving lighting, profile tint and active-camouflage rendering. Death
sprites omit the weapon after the simulation has dropped it into the world.

Map pickups are twelve 32x24 cells (ten weapons and both grenades), rendered
from their world models. Each cell has its own 24-color quantization budget;
the world cooker then maps those colors into each map's palette.
`tools/bake_pickup_bounds.py` recovers each cell's physical width, height and
projected object pivot from its actual bake camera. Runtime uses those source
dimensions in world units; weapons and grenades no longer share one enlarged
rectangle or an added bob animation. Very small distant pickups remain limited
by the world view's pixel resolution; filtered object LODs are still pending.

The local reusable `HCE_PlayerLibrary_002.blend` also includes all 77 complete
source action clips at 30 FPS with root motion preserved, ten held weapons and
ten standalone pickup models. GBA frame sampling does not shorten those Blender
clips. The original `_001.blend` is retained; saved iterations use `_002.blend`.

November 2 vehicle repairs use the complete original highest-detail geometry
for 96-pixel near captures. True distant captures remain smaller; independent
turrets retain their source pivots. The sprite cooker binds sparse source frame
IDs to dense ROM cells and verifies every lookup against the intended pose.
This repairs the wrong underside views previously shown for upright vehicles.
Source-pixel palette representatives preserve the baked face lighting and map
to stable hardware colors, excluding transparency and profile armor slots.

Seven packed `*_details_002.blend` scenes preserve the near render setup and
original textures. Dated backups in the local asset library retain the previous
scenes and SHA receipts; the open master is preserved. First-person hands,
reloads, muzzle effects and sky panoramas use the project's Python rasterizer,
so those particular bakes do not create Blender scenes.
