## What this changes

<!-- A short description, and the issue it closes if there is one. -->

## How it was tested

<!-- Emulator (which one and version) or hardware (console and cartridge). Emulator results are not hardware acceptance. -->

## Checklist

- [ ] No game files or game-derived data: no ROMs, maps or caches, saves, extracted textures, sprites, audio, geometry, generated tables, screenshots of extracted content, or code copied from decompilations.
- [ ] No personal information: no real names you do not want public, private e-mail addresses, local paths, machine names, tokens or logs.
- [ ] The checks pass locally (`python -B tools/check_no_ip.py`, `python -I tools/release/security_scan.py --root .`, `python -I tools/release/legal_check.py --root .`), and the hooks are on (`git config core.hooksPath .githooks`).
- [ ] Every commit is signed off (`git commit -s`, Developer Certificate of Origin 1.1).
- [ ] New art is original; new third-party code has a GPL-3.0-compatible licence and is listed in NOTICE.md.
