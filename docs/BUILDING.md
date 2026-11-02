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

## Compare with a tested build

On Options, choose **Tested build (optional)**, or pass
`--reference-build <folder>`. The separate folder must contain exactly one
`.gba` and one `.elf`. Keep the Build ROM stage enabled. The installer hashes
these reference files, runs independent comparison after compilation, and
shows a separate verification stage after compilation, and checks the report
against the current ROM hash before reporting success or copying to a card.
After a successful match, the Done page can open the local report folder. A missing/stale report, changed reference or any
unexplained ROM difference stops completion and copying. Only the cartridge
title and its header checksum may differ.

Leave the field empty for an ordinary build. A mismatch records a difference;
it does not decide which version is more faithful. Investigate the source
recipes and version deliberately. Do not replace freshly extracted graphics or
audio with old bakes just to force equality. The GUI field/navigation has been observed; successful final verification and
a full fresh installation remain separate from command-planning unit tests.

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

The normal pipeline retains owned-source water materials and does not run the
stylized water preview. That developer preview requires its explicit flag and
is refused in strict installer mode. Source-material checks reject both its
new marker and the older cached-preview note; regenerate affected world
materials from the owned files rather than accepting the preview as an install.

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

## Installer reuse and preview limits

The content preview has native correctness evidence, with disclosed cinematic
performance of 2.5 FPS versus 3.6 FPS previously. Physical QA and the complete
performance/AI pass are unfinished. It reuses earlier cooked map packages; a
full current cold installer/world rebuild has not been accepted.

Before expensive art work, the installer checks source vehicle metadata,
regenerates that metadata locally, and derives the vehicle combat contracts.
The vehicle pipeline reuses work only when source/tool dependencies, stage
contracts and required output inventories match. Missing, changed or malformed
checkpoints are cache misses; legacy stamps without inventories are not silently
accepted. This preserves failures rather than substituting old output.

Installer activity reports and cancellation handle the build's own children.
Cache/activity unit tests and independent dependency/failure probes have passed;
actual new cold/warm GUI behavior and full output/runtime acceptance remain
separate. No cache optimisation result is an overall frame-rate claim.

## Source player-bank and row-dictionary contracts

World pistol fire is captured from its original world-camera emitter layers.
The raw/display receipts bind source layers, registration, source alpha, armor
masks and shared-bank conversion to a fresh source firing capture. The output
verifier and strict art/bake checks reject the older mixed-camera approximation,
even when cached hashes are made self-consistent.

A fresh installer declares `fresh-source-histogram` palette selection. A scoped
incremental operation can explicitly select `--only pistol
--preserve-declared-bank`; it must retain audited colors and unchanged-sheet
receipts. These distinct modes do not establish byte-identical cold and
incremental artifacts. Do not silently inject a frozen palette or replace source
renders to force a comparison pass.

The shared row dictionary interns identical complete row-reference sequences
losslessly. Row decoding, source pixel/alpha/profile-color identity and generated
bounds remain acceptance checks. Its measured storage saving is an artifact
comparison, not proof of runtime FPS or physical behavior.

## Installer RAM workspace fix

Navigation and far-cluster workspaces now share storage only across their
separate simulation/render ownership phases. The storage-only change is tested
with actual C ownership/poison cases covering all nineteen fresh navigation and
cluster bounds. The older complete cold-GUI diagnostic was recovered using this
fix and its unchanged prepared/build/output guards; this is not a claim of an
untouched latest-source cold installation. Native and physical acceptance of
the current content build remain separate.
