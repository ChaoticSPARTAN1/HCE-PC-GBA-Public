# Contributing to HCE+PC GBA

Thanks for helping. HCE+PC GBA is a free, non-commercial fan project, and pull
requests are welcome: engine and renderer work, bots, link play, the
installer, tools, tests and documentation.

## The one hard rule: no game files

Never upload anything that came from a retail game, here or anywhere on the
project's pages (issues, pull requests, comments and attachments count too):

- ROMs, disc images, map or cache files, saves, or other game files;
- data extracted or converted from them: geometry, collision, textures,
  sprites, palettes, audio, music, text, tuning tables, generated C tables;
- build outputs that embed that data (`*.gba`, `build/`, `assets-local/`);
- screenshots, captures or video showing extracted game content;
- code copied from decompilations, disassemblies or retail binaries.

Everything the installer produces stays in the ignored `assets-local/` and
`build/` folders on your own machine. Commit generators, never their output.

## Set up

1. Clone the repository (invited collaborators), or fork it and clone your
   fork.
2. Turn on the repository hooks:

   ```
   git config core.hooksPath .githooks
   ```

   Before every push the hook checks every commit you are pushing (personal
   data, tool wording, game files) and runs the release checks on the pushed
   commit. A clean push goes through. Never push with `--no-verify`.
3. Optional but recommended: commit with your GitHub noreply address
   (`git config user.email <id>+<login>@users.noreply.github.com`), so your
   private e-mail address never enters the history.
4. Build following [docs/INSTALLER.md](docs/INSTALLER.md) and
   [docs/BUILDING.md](docs/BUILDING.md), with your own legally obtained game
   copies.

## How changes get in

1. Create a branch for your change (`git switch -c my-change`); never commit
   to `main` directly.
2. Push the branch and open a pull request against `main`. Fill in the
   checklist in the pull-request template.
3. The checks workflow runs on the pull request (no-IP guard, security scan,
   legal check, Python compile). It must pass.
4. The owner (see `.github/CODEOWNERS`) reviews every pull request, may ask
   for changes, and merges it.

Review happens by agreement through pull requests: CODEOWNERS requests the
owner's review and the checks workflow runs on every pull request. While the
repository is private on a free plan, GitHub does not enforce this (branch
protection is unavailable there), so please never push to `main` directly.
Enforcement is switched on once the repository is public or on a paid plan.

## Before you open a pull request

Run the checks from the repository root. All three must pass:

```
python -B tools/check_no_ip.py
python -I tools/release/security_scan.py --root .
python -I tools/release/legal_check.py --root .
```

- Keep pull requests focused, and say how you tested: emulator (which one and
  version) or hardware (which console and cartridge).
- Keep local paths, e-mail addresses, tokens, logs and personal notes out of
  commits. The security scan reports them by file and line.
- Use neutral, project-specific names in code. Do not add any game's logos,
  title lettering or characters to new art.
- Art must be original. Do not trace, copy or recolour game or other games'
  art.

## Sign-off, licence and attribution

- Sign off every commit (`git commit -s`). The `Signed-off-by:` line certifies
  the [Developer Certificate of Origin 1.1](https://developercertificate.org/):
  you wrote the change or otherwise have the right to submit it under the
  project's licence. A consistent pseudonym and a GitHub noreply address are
  fine.
- Your contribution is licensed under GPL-3.0-only with the section 7
  attribution terms in [COPYRIGHT](COPYRIGHT). You keep your copyright.
- Add yourself to [AUTHORS](AUTHORS) in your first pull request. Keep existing
  copyright notices, credits and the in-game credits screen intact.
- Third-party code needs a GPL-3.0-compatible licence. Add it with its
  licence file under `third_party/` and list it in [NOTICE.md](NOTICE.md).
  Code under incompatible terms, or without a licence, cannot be merged.

## If something slips through

If game-derived data or a secret is pushed by mistake, tell the maintainer
right away through a private channel (see [SECURITY.md](SECURITY.md)) and do
not push on top of it. Removing it needs a history rewrite.

## Conduct

Everyone taking part follows the [code of conduct](CODE_OF_CONDUCT.md).
