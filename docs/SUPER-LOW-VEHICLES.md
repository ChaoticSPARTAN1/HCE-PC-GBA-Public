# SUPER LOW vehicle rendering

November 3, 2026. Vehicle-detail value4 is the separate SUPER LOW render mode; saved values0..3 retain their existing meaning. This is a render setting and does not change vehicle simulation, source collision, seating, damage or lockstep hashes.

SUPER LOW handles vehicles through packed source sprites and never requests a mesh fallback. Normal close views use96px original-highest-source captures; camera-relative bank rotates those pixels and their source crop registration rather than substituting an enlarged distant sprite. The rotation follows the owned-source capture basis, uses nearest-neighbor sampling of packed4bpp pixels, retains keyed alpha and source-derived per-map colors, and uses identical geometry/texel sampling in world-face depth stencils and visible drawing.

The extended near source set has16yaw angles and five camera-relative pitches: -15,0,+15,+30,+45 degrees. The added +30/+45 views address the normal elevated chase-camera view, including the driven Ghost. Coverage is advertised per model by `near_pitch_max`; old zero-initialized descriptors retain their original +15degree coverage. Near turret tables have five pitch levels when that extended coverage is advertised; distant turret tables retain their three source levels.

When required pitch is outside the source set's nearest-view coverage (below-22.5 or above+52.5 degrees for the extended set), SUPER LOW uses genuine all-angle24px source poses, including baked rolls. That is an explicit extreme-view detail compromise, not full96px coverage. Distant views also keep their24px source cells. A view can become coarse when a vehicle origin passes behind/very near the camera; a billboard does not reproduce the full near-clipped mesh silhouette.

The packed-cell depth remains one registered billboard plane. It cannot reproduce all parallax of a close3D hull. Native wall/ramp/driving views must verify that the selected proxy and world-face masking do not introduce an unacceptable overlap. The additional near captures use original geometry/materials, rather than flattening or enlarging a low-resolution source view.

Packed projections use a16-entry tagged exact cache: each entry stores the four projected rectangle bounds and two nearest-neighbor derivatives. A collision recomputes the same result; it cannot change a pose or pixel. The400-byte cache resets each render frame and avoids repeating projection/division work for overlapping world-face rows. Rotation helpers run from ROM, preserving IWRAM stack space.

On frames with no submitted mesh vertices or triangles, a separate bounded cache stores exact opaque row masks in unused transformed-mesh VRAM. It is disabled on mixed mesh frames. It changes no source pixels or world-plane clipping. Its timing benefit must be measured per scene; cache presence is not an FPS guarantee.

## Lossless source-cell storage

`VehSpriteCell.encoding` occupies former padding, preserving its16-byte descriptor. Encoding0 is raw4bpp. Encoding1 is a little-endian16-bit compressed-stream length followed by a standard0x10 LZ77 stream. The stream decodes the same packed source bytes, padded to an even length; no pixel, palette or silhouette is reduced. Exact stream/array aliases and source-cell deduplication reduce ROM storage. `VehSprite.near_pitch_max` also uses former padding, keeping its28-byte descriptor.

The foreground decoder writes halfwords to the existing2,560-byte triangle-run VRAM scratch. It remains interruptible; no BIOS decompression call blocks audio/link IRQs. It checks stream envelope/header, output size, literal/token bounds and distance>=2 backreferences. Cooked cells must fit the bound; current maximum decoded cell size is2,410bytes. Failed input invalidates the cache and records a diagnostic rather than reading unchecked pixel data.

Triangle runs, actor wall masks and decoded cells have separate lifetimes in that same scratch region. Decoded-cell tags are invalidated before every triangle-run writer and actor-mask clear, and at frame start. Packed vehicle draws bypass the actor-mask branch; source flames and actors do not use the compressed-cell flag. World-face opacity is sampled before that face generates live runs; decals consume the resulting runs before the next packed-cell sample. Preserve these ordering rules. Viewmodel reload staging uses the separate transformed-mesh VRAM after rendering and retains its normal VBlank fence.

Capacity is bounded by the existing64-billboard queue. SUPER LOW reserves eight additional slots for later actor/projectile submission, in addition to the existing foliage share, and submits a whole body/turret pair only when room is available. A full queue records a dropped vehicle and suppresses mesh fallback. Vehicle submission must prioritize the locally occupied vehicle and nearer vehicles; the profile/preset/runtime integration owns that ordering. A capacity drop is not a visible-success result.

`dbg_veh_sprite[6]` resets per frame and records: submitted vehicles, near96 SUPER LOW vehicles, rotated96 vehicles, near extreme-pitch24 fallbacks, capacity drops and depth-culled/empty submissions. Use these with mesh triangle/instance counters, screenshots and actual driving inputs; a handled return alone does not prove a visible correct sprite.

The installer generates and hashes the extended96px original near set and all-angle24px far set. `tools/cook_vehicle_sprites.py` preserves source pose IDs, exact crop anchors and existing source-derived palettes, verifies lossless compressed bytes and emits the advertised pitch/encoding fields. Prepared/cooked output checks require original geometry, source sheet/checkpoint hashes and near fidelity. An old three-pitch cache cannot stand in for the new extended set.

Host checks cover actual-C sprite selection, source-basis rotation, exact projection/cache collisions, clipped world-plane masks, mixed raw/compressed sampling, every newly encoded cell and malformed/truncated streams. Native driving/wall/fleet/palette/viewport/reload tests and physical-device feedback remain distinct acceptance gates. No FPS gain is promised merely from those host proofs.
