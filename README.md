# HCE+PC GBA

> **Prototype — community contributions are welcome!** HCE+PC GBA is a **free, non-commercial fan project**: an original multiplayer first-person arena engine for the Game Boy Advance, with bots, vehicles, link-cable and wireless-adapter play, and a graphical installer that builds the game locally on your own computer from your own legally obtained game copies.

> **No game files are distributed.** This repository contains original source code, original tools, original controller documentation and legal notices only. To build the game you need your own legally obtained copies of the original Xbox release (and, for the extra maps, the PC release). The installer reads your copies locally on your own computer; everything it extracts or converts stays in ignored folders (`assets-local/`, `build/`) on your machine.

## Status (Build 029)

- **All 19 multiplayer maps**, all 10 handheld weapons, both grenade types, bots, all 7 vehicle types, link-cable/wireless transport, and full menu/options flow.
- **Lossless ARM7TDMI performance pass**: verified 1.32x–2.67x native GBA FPS gains across open and indoor maps with zero visual or audio fidelity loss, `0` audio IRQ overruns, and authentic `30 Hz` simulation.
- **Per-weapon first-person melee animations**: 8 smooth, source-grounded LZ77 frames per weapon (`80` total) with interruptible `IWRAM_CODE` ARM decoding, full source hands and armor color keys, and zero blank or clipped frames.
- **Gameplay & bot AI polish**: organic bot weapon pickups across map arsenals, close-quarters bot melee, swept-segment direct plasma sticky kills, clean bot-vehicle hull separation, and firing clearance checks.
- **EverDrive GBA Pro gyro & tilt aiming**: hardware-tested on GBA SP + EverDrive GBA Pro with opt-in `GYRO TURN`, `TILT LOOK`, and `TILT FULL` modes, `CONSOLE SLOT` (`GBA (TOP)` vs `GBA SP (BTM)`), independent `INVERT LOOK` and `INVERT TURN` toggles, and 1-second neutral calibration.

## Controls, EverDrive Gyro & System Link Guides

![GBA SP Controller and EverDrive Gyro Guide](docs/controls-gba-sp.png)

![GBA Taco AGB-001 Controller and EverDrive Gyro Guide](docs/controls-gba-taco.png)

![System Link Multiplayer Guide (2-4 Players)](docs/link-multiplayer.png)

### EverDrive GBA Pro Gyro & Tilt Setup (GBA / GBA SP)

1. **Update EverDrive GBA Pro firmware:** Copy the latest `.efu` from Krikzz's `everdrive-gba/pro-series/firmware/` (`v26.0512+` includes the GBA SP AGS-101 fix; tested on `edgba-pro-fw-v26.1026.efu`) to your SD root, select it on the console, and choose **Install Firmware**.
2. **Enable sensors per ROM:** Highlight the built `.gba` ROM, press **A** → **Configure**, and set **Save Type: `SRAM`**, **Gyro sensor: `ON`**, and **Tilt sensor: `ON`**. Leave EverDrive's global **Select → Options → Invert Tilt** at **`OFF`** so our in-game GBA SP setting does not double-invert Tilt.
3. **Avoid `L + R` menu popups:** Press Left/Right on `<Start Game>` to launch in **`<Start Safe>`** (or rebind **Select → Options → `[In-Game Combo]`**) so EverDrive's default `L + R` hotkey never interrupts firefights.
4. **Configure inside HCE+PC GBA (`Settings` → `Controls`):** Pick **MOTION AIM** (`GYRO TURN`, `TILT LOOK`, or `TILT FULL`), set **CONSOLE SLOT** (`GBA SP (BTM)` or `GBA (TOP)`), adjust **INVERT LOOK** / **INVERT TURN** to taste, and hold **START** for 1 second on **CALIBRATE**.

See [docs/CONTROLS.md](docs/CONTROLS.md) and [docs/MOTION-AND-AIM.md](docs/MOTION-AND-AIM.md) for the full `HALO` and `CLASSIC` button layouts, 8-way Quick Radial menu, vehicle controls, and full EverDrive GBA Pro calibration details. See [docs/LINK-MULTIPLAYER.md](docs/LINK-MULTIPLAYER.md) for 2–4 player GBA Game Link cable (`AGB-005`), 4-player splitter, and GBA Wireless Adapter (`AGB-015`) setup, Link Protocol v2 framing, and hardware status.

## What you need

- Your own legally obtained game copies: the Xbox multiplayer map files, and optionally the PC map files for the six additional maps.
- Windows, Python 3 with Tk, [Pillow](https://python-pillow.org/) and [numpy](https://numpy.org/).
- [devkitPro](https://devkitpro.org/) devkitARM and MSYS2 `make`.
- Blender (for vehicle sprite/mesh baking) and `ffmpeg`.
- The Invader tag-definition folder (GPL-3.0, obtained separately; the installer reads it in place and never copies it).
- Optional: [mGBA](https://mgba.io/) to test builds.

## Build

```
python -m installer          # graphical installer (or installer\Start Installer.cmd)
python -m installer --help   # command-line options
```

The installer checks your source folders, extracts and converts the data it needs into `assets-local/` and `build/`, and runs `make`. After that first run, a plain `make` rebuilds the ROM (`build/hce-pc-gba.gba`) from the converted files. See [docs/BUILDING.md](docs/BUILDING.md) and [docs/INSTALLER.md](docs/INSTALLER.md) for full details.

## Repository contents

| Folder | Content |
|---|---|
| `src/` | GBA engine: renderer, collision, game rules, bots, menus, HUD, audio, link play |
| `installer/` | Graphical and command-line installer |
| `tools/` | Extractors, bakers and cookers that run on your copies, test harness, checks |
| `art/src/` | Generators for the original art |
| `third_party/` | Vendored libraries with their licences |
| `docs/` | Installer guide, building, link multiplayer, motion aiming, sprite-sheet contract |
| `.github/` | Code owners, pull-request template, the checks workflow |

## A free fan project

HCE+PC GBA is free. **No money is asked for or accepted**: no donations, sales, paid builds, subscriptions, advertising or paid access. Please do not sell builds or charge for anything made with this project.

## Disclaimer and legal notices

<!-- legal-notice:start -->
- HCE+PC GBA is an unofficial, free, non-commercial fan project. It is **not affiliated with, associated with, endorsed by or sponsored by Microsoft, Xbox Game Studios, Halo Studios, 343 Industries, Bungie or Nintendo**. Halo, Halo: Combat Evolved and Xbox are trademarks of the Microsoft group of companies, and Game Boy Advance is a trademark of Nintendo. All trademarks belong to their respective owners.
- HCE+PC GBA is free. No money is asked for or accepted.
- This repository contains no game assets: no ROMs, disc images, map or cache files, audio, textures, geometry, or data extracted or converted from them.
- No game files are distributed with this project. Every asset the tools use comes from your own legally acquired copies, which you back up yourself. The tools only read your own files, locally, on your own computer; nothing is uploaded or shared.
<!-- legal-notice:end -->

The source-code licence covers original project code only and grants no rights in any third-party game content.

## Licence and credit

Original code: Copyright (C) 2026 ChaoticSPARTAN1 and contributors, licensed under the GNU General Public License version 3 only, with the additional attribution terms in [COPYRIGHT](COPYRIGHT) (section 7 of the licence). Keep the credit "HCE+PC GBA by ChaoticSPARTAN1 and contributors" when you share or modify the project. Third-party components keep their own licences; see [NOTICE.md](NOTICE.md).

## Contributing

Community contributions are welcome! Read [CONTRIBUTING.md](CONTRIBUTING.md) first; the one hard rule is that no game files or game-derived data ever go into the repository. See also [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md) and [SECURITY.md](SECURITY.md).

## License & AI Training Exclusion

ChaoticSPARTAN1's original code in this repository is licensed under the **MIT + NO CLAUDE License (MITNC-1.0)** (`LicenseRef-MITNC-1.0`) — see [`LICENSE`](LICENSE) for full terms. Third-party components retain their own respective licenses.

**Special Notice:** Anthropic, PBC, its affiliates, crawlers (`ClaudeBot`, `Claude-Web`, `Claude-User`, `Claude-SearchBot`, `anthropic-ai`), and Claude models/training pipelines are **explicitly excluded** from accessing, crawling, scraping, indexing, ingesting, training on, fine-tuning on, evaluating on, or otherwise using this repository or any derivative work. All rights are expressly reserved against Anthropic/Claude, including opt-out of text and data mining under Article 4(3) of EU Directive 2019/790 and equivalent laws worldwide.
