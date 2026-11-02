# Notices and attribution

## Project attribution

HCE+PC GBA by ChaoticSPARTAN1 and contributors. The original code is licensed
under GPL-3.0-only with the additional section 7 attribution terms in
[COPYRIGHT](COPYRIGHT). Keep this credit, the in-game credits screen and these
notices in any copy or modified version.

## Game content and disclaimer

<!-- legal-notice:start -->
HCE+PC GBA is an unofficial fan project. It is not affiliated with, endorsed by
or sponsored by Microsoft, Xbox Game Studios, Halo Studios, 343 Industries,
Bungie or Nintendo. Halo, Halo: Combat Evolved and Xbox are trademarks of the
Microsoft group of companies, and Game Boy Advance is a trademark of Nintendo.
All trademarks belong to their respective owners.

Microsoft owns the original game content. Microsoft's
[Game Content Usage Rules](https://www.xbox.com/en-US/developers/rules)
restrict reverse engineering used to access game assets. This project does not
claim permission under those rules. Ownership of a game copy does not establish
permission to extract, adapt or redistribute its content. Authorization for this
installer and its derived local builds remains unresolved. The owner has
acknowledged these unresolved findings and authorized source-only distribution
to these private repositories. This approval does not clear content permissions
or authorize distributing game assets or generated ROMs. Technical validation
and normal publication checks remain mandatory under PUBLICATION-HOLD.json.
Qualified legal review is recommended. The project is not endorsed by or
affiliated with Microsoft.
<!-- legal-notice:end -->

The source-code licence covers original project code only. It supplies no
permission for third-party game content, extraction, conversion or derivative
builds. The notices and automated checks are not legal clearance.

HCE+PC GBA is free. No money is asked for or accepted.

This repository contains no game assets. No game files are distributed in
this repository or with any release: no ROMs, disc images, map or cache files,
audio, textures, geometry, or tables generated from them. Every asset the
tools use comes from your own legally acquired copies, which you back up
yourself. The tools only read your own files, locally, on your own computer;
their outputs (`assets-local/`, `build/`) are ignored by Git and must never be
uploaded.

## Third-party material

<!-- provenance:start -->
| Component | Licence | Where and how it is used |
|---|---|---|
| gba-link-connection by Rodrigo Alfonso (afska), commit `0b36d57618809e267e65769f377d17e41d838ca0` | MIT | Vendored unmodified in `third_party/gba-link-connection/` (licence and notice in that folder). Link-cable and wireless-adapter transport, compiled into the ROM. |
| Cache, tag-layout and bitmap readers (`xboxmap.py`, `tagdefs.py`, `bitmaps.py`) from the Halo64 PC Expansion project, snapshot `main-45a76cd` | CC0-1.0 | Unmodified copies in `tools/bake/cc0/` with their licence text and a provenance note; SHA-256 pinned by `tools/bake/halo.py`. Build-time only. |
| Invader tag definitions (SnowyMouse) | GPL-3.0-only | Not included. The installer reads the JSON definitions from the user's own Invader checkout at build time. |
| devkitARM, gbafix and the GBA runtime (devkitPro) | GPL-3.0 toolchain; runtime libraries under their own licences (newlib, libgcc with the GCC Runtime Library Exception) | Not included. Installed by the user; a locally built ROM links the toolchain's start-up code and C runtime. |
| Python, Tk, Pillow, numpy | PSF-2.0, Tcl/Tk licence, MIT-CMU (HPND), BSD-3-Clause | Not included. Installed by the user for the tools and installer. |
| mGBA | MPL-2.0 | Not included. Optional emulator used by the developer test harness (`tools/mgba_harness.py`). |
| Earlier HCE+PC SNES project by the same author | GPL-3.0-only | Design reference; the radial menu design and the sound-bank walk in `tools/bake/audio/xbox_sound.py` are adapted from it by its author. |
<!-- provenance:end -->

### Reference-only sources

These were read for facts. None of their code is included, compiled, linked
or executed here.

- Public decompilation projects of the original game (AGPL-3.0). Some numeric
  constants and behaviour descriptions in tool comments were checked against
  them, and the comments cite the file consulted. No decompiled code is
  included; contributions must not copy any.
- Aleph One (Marathon 2) source, GPL-3.0: flamethrower behaviour facts for a
  bake tool. No code or art is used.
- EverDrive GBA Pro public SDK documentation: register-level facts for the
  cartridge motion-sensor interface in `src/motion.c`.
- The cartridge, link-port and sound hardware facts come from public GBA
  hardware documentation.
- M. Garland and P. Heckbert, "Surface Simplification Using Quadric Error
  Metrics" (SIGGRAPH 1997): the published algorithm behind
  `tools/simplify_mesh.py`, implemented here from the paper's description.
