# HCE+PC GBA

HCE+PC GBA is a **free, non-commercial fan project**: an original multiplayer
first-person arena engine for the Game Boy Advance, with bots, link-cable and
wireless-adapter play, and an installer that builds the game on your own
computer from your own game copies.

> **No game files are distributed.** This repository contains original source
> code, original tools and documentation only. To build the game you need your
> own legally obtained copies of the original Xbox release (and, for the extra
> maps, the PC release). The installer reads them locally on your computer;
> everything it extracts or converts stays in ignored folders on your machine.

## Status

Development preview. All 19 multiplayer maps build into one ROM, with bots and
link play, and run in the mGBA emulator. Hardware acceptance is still open, and
not every feature is complete yet.

## What you need

- Your own legally obtained game copies: the Xbox multiplayer map files, and
  optionally the PC map files for the six additional maps.
- Windows, Python 3 with Tk, [Pillow](https://python-pillow.org/) and
  [numpy](https://numpy.org/).
- [devkitPro](https://devkitpro.org/) devkitARM and MSYS2 `make`.
- The Invader tag-definition folder (GPL-3.0, obtained separately; the
  installer reads it in place and never copies it).
- Optional: [mGBA](https://mgba.io/) to test builds.

## Build

```
python -m installer          # graphical installer (or installer\Start Installer.cmd)
python -m installer --help   # command-line options
```

The installer checks your source folders, extracts and converts the data it
needs into `assets-local/` and `build/`, and runs `make`. After that first run,
a plain `make` rebuilds the ROM (`build/hce-pc-gba.gba`) from the converted
files. See [docs/BUILDING.md](docs/BUILDING.md) for the details and the
developer workflow.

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

HCE+PC GBA is free. **No money is asked for or accepted**: no donations, sales,
paid builds, subscriptions, advertising or paid access. Please do not sell
builds or charge for anything made with this project.

## Disclaimer and legal notices

<!-- legal-notice:start -->
- HCE+PC GBA is an unofficial fan project. It is not affiliated with, endorsed
  by or sponsored by Microsoft, Xbox Game Studios, Halo Studios, 343 Industries,
  Bungie or Nintendo. Halo, Halo: Combat Evolved and Xbox are trademarks of the
  Microsoft group of companies, and Game Boy Advance is a trademark of
  Nintendo. All trademarks belong to their respective owners.
- HCE+PC GBA is free. No money is asked for or accepted.
- This repository contains no game assets: no ROMs, disc images, map or cache
  files, audio, textures, geometry, or data extracted or converted from them.
- Every asset the tools use comes from your own legally acquired copies,
  which you back up yourself. The tools only read your own files, locally, on
  your own computer; nothing is uploaded or shared.

Microsoft owns the original game content. Microsoft's
[Game Content Usage Rules](https://www.xbox.com/en-US/developers/rules)
restrict reverse engineering used to access game assets. This project does not
claim permission under those rules. Ownership of a game copy does not establish
permission to extract, adapt or redistribute its content. Authorization for this
installer and its derived local builds remains unresolved; publication is on
hold pending owner review of these legal findings. Qualified legal review is
recommended. The project is not endorsed by or affiliated with Microsoft.
<!-- legal-notice:end -->

No game files are distributed with this project. The source-code licence
covers original project code only and grants no rights in any game content.

## Licence and credit

Original code: Copyright (C) 2026 ChaoticSPARTAN1 and contributors, licensed
under the GNU General Public License version 3 only, with the additional
attribution terms in [COPYRIGHT](COPYRIGHT) (section 7 of the licence). Keep
the credit "HCE+PC GBA by ChaoticSPARTAN1 and contributors" when you share or
modify the project. Third-party components keep their own licences; see
[NOTICE.md](NOTICE.md).

## Contributing

Pull requests are welcome. Read [CONTRIBUTING.md](CONTRIBUTING.md) first; the
one hard rule is that no game files or game-derived data ever go into the
repository. See also [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md) and
[SECURITY.md](SECURITY.md).
