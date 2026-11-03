# Quality presets and local visual options

Updated November 3, 2026. Quality is the first row in Settings. Left/right applies one of six presets immediately; A opens the individual performance options. The performance page also starts with Quality, scrolls to keep the focused row visible, supports held up/down and L/R page navigation, and saves on B/Start.

The preset name is derived from the actual visual options. If any option differs from every named row below, the menu displays **CUSTOM**. Returning every option to a standard combination restores that preset name. Merely displaying CUSTOM never changes an option. From CUSTOM, right selects SUPER LOW and left selects CINEMATIC.

| Preset | Vehicle render tier | World view | Source surface detail | Cosmetic impact FX | Decals |
|---|---|---|---|---|---|
| SUPER LOW | SUPER LOW sprites | 96 × 64 | Off | Off | Off |
| LOW | SUPER LOW sprites | 96 × 64 | Off | Near | Off |
| MEDIUM | SUPER LOW sprites | 96 × 64 | On | Near | Near |
| HIGH | MEDIUM meshes/LOD | 108 × 72 | On | Full | Near |
| EPIC | HIGH meshes/LOD | 108 × 72 | On | Full | Full |
| CINEMATIC | CINEMATIC meshes/LOD | 120 × 80 | On | Full | Full |

**MEDIUM is the new-profile balance default**, pending final integrated frame-rate/route qualification. It retains source surface texture detail while using the true sprite-only vehicle tier. Global quality names describe combinations, not a one-to-one mapping to the separate vehicle geometry setting. Individual vehicle choices retain CINEMATIC/HIGH/MEDIUM/LOW and add SUPER LOW. Existing LOW can fall back to meshes; SUPER LOW is the explicit sprite-only option.

Near limits cosmetic impact effects and surface marks to an **8-world-unit camera radius**. Core projectile/weapon flashes, flame/explosion and Wraith mortar combat feedback remain visible; quality does not remove their simulation. The runtime only filters decorative render submissions. It does not change damage, projectiles, fire rate, ammo, collision, bot count/logic, physics, source audio, network commands or match rules. Source sky/fog/ring behavior remains in effect at every preset. HUD resolution stays full size independently of world resolution.

Every individual performance option remains selectable. New profile fields are appended after all existing control/gameplay fields. HCE2 SRAM offsets through +32 are unchanged, including the original vehicle values0..3. Vehicle value4 adds SUPER LOW. A tagged extension at +33..36 records decorative effects/decals; older saves without that extension preserve their prior view/vehicle/surface settings and default the new options to FULL, matching their old appearance. HCE1 migration preserves its name/armor and receives fresh presentation defaults. No existing save is silently forced onto a new preset.

`tools/test_quality_presets.py` compiles the actual `src/profile.c` and engine types against fake SRAM and checks all270 visual combinations, all six roundtrips, blank0/255 legacy settings, corrupt extension ranges, SRAM bounds and preservation of every non-presentation profile field. Native menu input, source visual quality, exact simulation equivalence and matched performance measurements are separate integration gates; this document does not claim they passed merely because host tests did.

Installer builds use the same runtime `profile.c`, `menu.c` and engine header, not separate baked copies of the quality matrix. Every preset retains all source asset banks in the ROM: switching quality changes render submission/LOD selection rather than replacing installer content with placeholders or removing source assets.
