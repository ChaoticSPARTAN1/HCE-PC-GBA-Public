# Building HCE+PC GBA

The repositories contain source code and tools, not game data. Build locally
from your own legally acquired copies. Review the unresolved legal findings in
README and NOTICE before using the extraction tools. Generated content and ROMs
stay in ignored folders and must not be uploaded.

## Complete installer

Run from the repository root:

```
python -B -m installer
```

Use [INSTALLER.md](INSTALLER.md) for the current Sources tabs, required Xbox,
retail PC and campaign files, automatic PC conversion, external tools, all-map
selection and the complete build stages. The default install uses all stages;
skip a stage only when its prepared outputs are already current. The GUI and
command-line entry points use the same source validation and pipeline.

A complete build needs Python with Tk, Pillow and NumPy, devkitARM/MSYS make,
Invader definitions/tools, FFmpeg and Blender. External tools are not bundled.
Direct disc/ISO extraction and MCC inputs are not supported.

```
python -B -m installer --maps all --validate
python -B -m installer --maps all --plan
python -B -m installer --maps all --build
```

Validation and planning do not establish that a complete fresh installation
works. The installer guide records completed evidence and remaining tests.

## Rebuild

After source extraction and baking:

```
make
make MAPS="beavercreek bloodgulch"
make MAP=beavercreek
```

The release Makefile's plain make selects extracted maps in the declared map
order; the installer passes its selected map list explicitly. Output is
`build/hce-pc-gba.gba`. The release filename and cartridge header use neutral
project naming; they do not change the owned-source graphics or audio.

## Art and sound fidelity

A complete installation reads the title/menu art, multiplayer player model,
weapon animations, pickups, maps and audio from the user's owned files. The
owned-source menu title extractor is retained. Original fonts and other authored
interface code remain in source; protected hand-drawn title/character generator
scripts are excluded. No extracted image, sample, mesh or generated ROM table
is committed. Source and output guards must pass; a missing required owned bake
is an installation failure, not permission to substitute preview art or silence.

## Developer checks

```
python -B tools/check_no_ip.py
python -I tools/release/security_scan.py --root .
python -I tools/release/legal_check.py --root .
python -I tools/release/history_guard.py --range HEAD
python -B tools/mgba_harness.py smoke
```

The emulator harness needs a separate mGBA installation. Emulator results do
not establish hardware audio, frame rate or physical link-cable acceptance.
