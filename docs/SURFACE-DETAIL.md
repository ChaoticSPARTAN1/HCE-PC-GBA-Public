# GBA surfaces and map loading images

The loading images use the cooked GBA world's geometry, material UVs, indexed
textures, shade tables and palette. The full land outline fits a 216x116 pixel
view inside the 240x160 screen, with an eight-pixel interior margin. Each map uses
at most 64 world colors. Rendering happens at native resolution with no smooth
resize or photographic lightmap filtering. Title and status labels have their own
reserved palette entries. `tools/cook_overheads.py` checks the lossless BIOS LZ10
round trip before writing ROM tables.

Nearby environment surfaces can sample their original primary and secondary
detail maps independently of the coarse base texture. Supported source multiply
functions use their actual detail-map means in the far bake, then restore detail
with the original integer UV scales nearby. This replaces the old practice of
folding a high-frequency detail map into one 64x64 texture at an artificial scale.
Other shader functions and noninteger scales retain the existing composite.

The GBA adaptation stores four-bit source luminance at 64, 32, 16 and 8 pixels,
box-filtered directly from the original bitmap. The base texture retains color.
Each map's palette lookup has 16 brightness ratios; the neutral ratio is exactly
identity. Source base-alpha blends keep all 16 quantized alpha weights. A detail
map that becomes too small uses its source mean. Data and lookup tables stay in
ROM; the pixel loops execute in IWRAM. PERFORMANCE / SURFACE DETAIL is local to
the console and does not affect commands or simulation hashes.

`tools/cook_map.py --textures-only <map>` refreshes rendering tables while checking
material dimensions and retaining geometry, UVs, collision, navigation and PVS
tables. Keep a complete earlier bake when changing material recipes. A fresh full
cook writes `texture_layout.json` so subsequent refreshes can verify UV dimensions.

World triangles reserve ten bits for the material number and four for lighting.
Ice Fields has 553 source materials; an eight-bit material field overlaps the
light level. `tools/upgrade_world_materials.py` migrates existing cooks. For large
tables it reconstructs source material numbers and lighting from the owned render
input, requiring exact position, UV and legacy-word matches. It changes only the
packed material/light word. The packer refuses an unmigrated world.

The generated loading images, original textures, receipts and ROM tables belong
in ignored local output folders. They are not publication assets.
