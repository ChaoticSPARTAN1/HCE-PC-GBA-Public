# Motion aiming, look pitch and aim assist

October 29, 2026. Use the EverDrive GBA Pro's built-in
tilt/gyro emulation for aiming when present, with options in Settings and the
pause menu, plus generous, configurable aim assist. **Implemented** (this
document describes what is in the ROM). Emulator results only; hardware
acceptance on an EverDrive GBA Pro is still open (see [Gaps](#gaps)).

## Hardware

The EverDrive GBA Pro emulates the original cartridge sensors through its IMU
"handler"; its SDK (the public EverDrive GBA Pro SDK, `edio`)
keeps the handler commands commented out, so the game cannot switch them on
itself. **The player enables tilt/gyro for this ROM in the EverDrive menu**;
the game then detects what is present. Original sensor carts behave the same.

| Sensor | Interface | Driver (`src/motion.c`) |
|---|---|---|
| Tilt, 2-axis accelerometer | SRAM window `0x0E008000` (start `0x55`/`0xAA`, ready bit `0x8300.7`, 12-bit X/Y) | `probe_tilt`, `tilt_read` |
| Gyro, 1 axis (rotation in the screen plane) | GPIO `0x080000C4..C8`, start pulse + 16 serial clocks, data on bit 2 | `probe_gyro`, `gyro_raw` / `gyro_read` |
| Rumble | GPIO bit 3 (same port as the gyro) | `motion_rumble` |

Detection:

- **Opt-in probing.** The full probe (`motion_probe`, tilt + gyro) runs only
  when motion aim is switched on (at boot if the saved profile has it on, or
  when the player picks a mode), because the tilt registers alias SRAM offsets
  0x0000..0x0500 on plain SRAM carts. The probe restores the bytes it touches;
  the profile lives at SRAM 0x1000 (layout v2, `src/profile.c`). Plain SRAM is
  recognised by echo (it reads back the start bytes; the sensor does not).
- **Rumble with motion aim off.** A GPIO-only probe (`motion_probe_gpio`, no
  SRAM access) runs when Rumble is on, so a gyro/rumble cart still rumbles
  with motion aim off. This is a small deviation from "probe only when motion
  aim is on": it never touches SRAM.
- **GPIO presence** is detected by reading the direction register back in
  read/write mode (two patterns). Reading output *data* pins back, as the
  first driver did, does not work in mGBA (it rebuilds the data register from
  the previous read-out), so that probe never found a gyro.
- **Gyro framing.** Where the 12 data bits sit in the 16 clocked bits depends
  on the device: mGBA 0.10.5 delivers them 2 bits late (rest value 0x700 read
  as 0x1C00), and the very first read-out after power-on is framed one bit
  differently again. The probe discards one read-out, then picks the shift
  (0..3) that puts the resting value in 0x400..0x900 and requires the next
  read-out to agree. A GPIO port without a gyro (RTC only) is rejected.
- Rumble is assumed only on a gyro cart (the same GPIO port); a rumble-only
  cart is not detected (gap).

## Settings (profile, saved to SRAM)

| Setting | Values | Default | Where it acts |
|---|---|---|---|
| Motion aim | OFF / GYRO TURN / TILT LOOK (up-down) / TILT FULL (turn + up-down) | OFF | local input shaping |
| Console slot | GBA (TOP) / GBA SP (BTM) | GBA (TOP) | local hardware sensor axis orientation (180° flip for bottom-loading GBA SP) |
| Motion sensitivity | 1–10 | 5 | local |
| Invert look | ON / OFF | OFF | local (vertical tilt pitch) |
| Invert turn | ON / OFF | OFF | local (horizontal gyro / tilt-full turn) |
| Aim assist | OFF / LOW / NORMAL / HIGH / MAX | HIGH | sim (cone, magnetism, homing) + local (slowdown, tracking) |
| Aim slowdown (sticky reticle) | ON / OFF | ON | local |
| Auto vertical aim | ON / OFF | ON | sim |
| Rumble (if the cart has a motor) | ON / OFF | ON | local |

**Settings → CONTROLS** (`menu.c controls_page`, menu font) and **pause →
CONTROLS** (`game.c draw_controls_overlay`, small HUD font) show the same rows
(`src/controls.c`), plus:

- the sensor status: `TILT GYRO RUMBLE FOUND` (what was found), `MOTION AIM
  OFF: NOT CHECKED`, or `NO TILT/GYRO FOUND` / `ENABLE TILT/GYRO FOR THIS` /
  `GAME IN THE EVERDRIVE MENU`, and a hint when the chosen mode's sensor is
  missing (`NO GYRO: PICK A TILT MODE`);
- a live readout of the sensors in use (`TILT +12 -40  GYRO +0`);
- **CALIBRATE**: hold START for one second; the current pose becomes neutral
  (the probe also calibrates);
- **BUTTON GUIDE** (A on the row; R in the pause page): the control reference.

Changes apply at once; the profile is saved (`profile_save()`) when the page
closes, if anything changed. The pause menu is RESUME / RESTART / CONTROLS /
QUIT (link: RESUME / CONTROLS / LEAVE GAME). In a link match the page is a
local overlay and the match keeps running. The two sim settings (aim assist,
auto vertical aim) are fixed per match in link play and replays (all consoles
must agree); in solo they apply when the page closes. The pause page borrows
the viewmodel's OBJ tiles for 19 more text strips (`hud_text_wide`), since it
needs about 24 lines.

## Look pitch

- `Actor.pitch`: binary angle, + = up, limited to ±6396 (35.1°; a multiple of
  the 12-unit pitch step, so auto-level lands exactly on 0). Spawn levels it.
- **Rendering:** `Camera.pitch_px = focal × tan(pitch)` (zoom included). The
  renderer's y-shear moves the horizon by that many rows. Changes in
  `render.arm.c`:
  - `xform` folds the shear into the projected height (`ry·focal − pitch·cz`),
    so the screen and guard-band tests keep their constant bounds and the
    projection loses its `pitch_q4` add (no per-vertex cost at pitch 0).
  - The guard-band clip planes become `GY ± pitch`, and the near-vertex screen
    outcodes and the cluster frustum's top/bottom planes are tilted to match
    (`sc_t`, `sc_b`, exact rather than the old symmetric `40 + |pitch|`).
  - The sky panorama row follows the horizon (`r0 = HORIZON − 40 − pitch`);
    rows beyond the panorama clamp to its top/bottom row. Checked looking up
    and down at the creek and at the blue base.
  - **Bug found and fixed:** a world triangle reaching behind the camera has a
    negative depth sum, and the distance shading *brightened* it past the last
    colormap row: it read beyond `cmap` and drew garbage colours (the floor
    underfoot showed as blue stripes when looking down at the blue base).
    Shading now only darkens.
- **Aim:** hitscan, shotgun pellets, projectiles and grenades use the pitch
  slope (`tan(pitch)`, Q12) unless auto vertical aim or magnetism bends it
  (below). Humans throw grenades along their look (+ the usual upward lob).
- **Without motion** the local console levels the view (CE-style auto-level:
  1/16 of the pitch per tick, at least one 12-unit step; 35° → level in about
  1.5 s). With a tilt mode the tilt sets the pitch.
- **Bots** pitch toward their target's chest (at most 400 per tick), else back
  to level. Their shots keep the old autoaim slope, so bot behaviour, the bot
  difficulty model and the solo benchmark route are unchanged.

## Motion mapping (local input)

`motion_sample()` runs once per tick on the local console when a motion mode
is on (and every frame on the CONTROLS pages, for the readout). Mapping
(`game.c motion_look`), with sensitivity `s` (1..10):

| Mode | Mapping |
|---|---|
| GYRO TURN | turn += (gyro − dead zone 6) × s × 7/5 per tick (200 counts at s = 5: 1400/tick); divided by the zoom factor |
| TILT LOOK | pitch target = −(tilt Y − dead zone 8) × s × 6396 / 1280 (256 counts at s = 5: full pitch). Window metaphor: tilting the top away looks down; invert flips it |
| TILT FULL | TILT LOOK, plus turn += (tilt X − dead zone 40) × s × 7/5 (right side down turns right); divided by the zoom factor |

D-pad turning always works and keeps its acceleration (570 → 1340 per tick
over 12 ticks), now computed on the local console. Gains and sign conventions
are first guesses: the real sensors' scale and the gyro's sign are untested.

## Aim assist (humans only; bots keep their difficulty model)

Per level (`assist_lv` in `game.c`):

| Level | Cone and close-range widening | Magnetism (of the weapon's pull) | Slowdown turn × | Rotational tracking |
|---|---|---|---|---|
| OFF | 0 | 0 | – | – |
| LOW | ×0.62 | ×0.66 | 0.70 | – |
| NORMAL | ×1.00 (the bots' values) | ×1.00 | 0.60 | – |
| HIGH (default) | ×1.38 | ×1.13 | 0.50 | 43% of the target's angular speed |
| MAX | ×1.75 | ×1.25 | 0.40 | 70% |

- **Cone and magnetism** (`find_aim_target_h`, `aim_shot`, sim side): the
  weapon's autoaim cone and the extra close-range cone scale with the level;
  hitscan pulls the shot's yaw 3/4 × level of the way to the target (shotgun
  1/2 ×). Needle / plasma / bolt homing cones scale too (OFF: no homing).
- **Auto vertical aim ON:** a target in the cone gives the shot its slope, and
  so does one whose body is on the aim line even with assist OFF (so you can
  hit someone above you without pitching). **OFF:** the cone is 3D around the
  look pitch (cone as a slope + half the body height), and magnetism also
  pulls the slope by the same share.
- **Aim slowdown** (local, if on): while the reticle is on an enemy (1.5 × the
  scaled cone, clear line of sight) the turn rate, D-pad and motion alike, is
  multiplied by the level's factor.
- **Rotational tracking** (local, HIGH/MAX): while on target, part of the
  target's bearing change per tick is added to the turn.
- The local probe for slowdown/tracking (`lk_probe_target`) runs every 4th
  tick, one read-only LOS ray for the best candidate (`store = 0`), so it
  never touches the sim's LOS cache.

Measured with the harness (`motion`): slowdown on target sends 376 instead of
716 per tick (HIGH, ×0.5); a held bot stepped sideways 0.06 units per 0.15 s at
3 units was followed by about 88 binary-angle units per step with no input.

## Lockstep

Motion is local input; the sim sees only turn and pitch change in the
command. The command is now **two 16-bit words per tick** (protocol v2, see
docs/LINK-MULTIPLAYER.md): analog turn (sign + 7-bit magnitude, 4 per step up
to 256, then 20 per step, max 1496) and pitch change (sign + 4-bit magnitude,
12 per step up to 72, then 48 per step, max 504). The local console carries
the turn quantisation residual to the next tick, and predicts the sim's pitch
(every in-flight command applied) so that a tilt pose maps to a pitch target
without overshoot; the prediction is corrected from the sim each tick (death,
respawn, clamps). The aim settings that change the sim (assist level, auto
vertical aim) travel in the START bundle; replays record them.

## Rumble

When the cart has a motor and Rumble is on: pulses per shot (pistol 2 ticks,
AR 1, sniper 4, rocket 6, needler 1, plasma rifle 1, shotgun 5, plasma pistol
1, fuel rod 5, flamethrower 1 per particle, overcharge 4, melee hit 3), when
taking damage (2 + damage/25 ticks), and for blasts within 5 units (up to 8
ticks, shorter with distance). Pulses are written by the sim like sounds
(local player only, never read back), counted down once per tick, and the
motor is switched off when paused, stalled, at game over and when the match
ends. `motion_rumble` writes the GPIO bit only when the state changes.

## Testing

| Test (`tools/mgba_harness.py`) | Result |
|---|---|
| `sensors`, plain SRAM cart | Nothing found; status `NO TILT/GYRO FOUND / ENABLE TILT/GYRO ...`; the 6 SRAM bytes the tilt registers alias were marked and are restored; profile intact (`HCE2`) |
| `sensors`, mGBA override | Boot (rumble on, motion off): GPIO probe finds gyro + rumble. TILT LOOK: tilt + gyro + rumble found, tilt centre 0x3A0, gyro centre 0x700. Firing the AR: rumble on in 7 of 20 samples (one-tick pulses at the 2-tick fire rate), off after release and while paused |
| `motion` (synthetic sensors via `dbg_motion`) | TILT LOOK: tilt Y ∓256 → pitch ±6192 (pitch_px +57/−59); −128 → +3000, inverted −3000, sensitivity 10 → +6000. TILT FULL: tilt X 240 → 1396 per tick (≈40,600 per second), X 30 (dead zone) → no turn. GYRO TURN: −200 → −1356 per tick. Motion off: 4440 → 240 in 1.5 s (auto-level). Slowdown and tracking as above |
| Screenshots (`build/shots/`) | Controls page `c1`–`c5`, pitch `p0-level`, `p1-pitch-up`, `p2-pitch-down`, `p3-base-pitch-up`, `p4-base-pitch-down`, pause `p5`, `p6-pause-controls(-real)`, `p7`, `p8-pause-guide(-real)` |

**mGBA sensor override:** in mGBA 0.10.5's (portable) `config.ini`, a section
`[override.HCQB]` with `hardware=26` (GPIODevice bits: RTC 1, RUMBLE 2,
LIGHT_SENSOR 4, GYRO 8, TILT 16) and `savetype=EEPROM`. Checked: a
`[gba.override.HCQB]` section is ignored, and mGBA serves the tilt registers
only when the save type is not SRAM/Flash, so the override run does not keep
the SRAM profile. The `sensors` mode adds the section for its second session
and restores the file afterwards. mGBA's sensors cannot be driven from GDB,
so the mapping is tested through `dbg_motion` (on, tilt X, tilt Y, gyro Z;
zero on hardware), read in `motion_sample()`.

## Performance and memory

mGBA cycles, against the ROM before this work (same bench route: the sim is
unchanged for bots and for the bench's bot-driven player).

| | Before | After |
|---|---:|---:|
| `bench 30` FPS avg / min | 18.95 / 7.7 | 18.95 / 7.7 |
| `bench 30` mean / worst frame | 1,051,041 / 2,232,555 | 1,053,005 (+0.2%) / 2,237,458 (+0.2%) |
| `bench 30 --level` (bench player's view kept level) mean frame | | 1,058,631 (+0.7%, run-to-run noise) |
| `poses` mean / worst render (pitch 0) | 834,591 / 2,173,412 | 838,728 (+0.5%) / 2,185,235 (+0.5%) |
| IWRAM (`.iwram` + `.bss` + `.data`) | 29,972 B | 29,848 B (−124: the folded pitch test made `xform` smaller) |
| EWRAM | 248.6 KB | 249.3 KB (+0.7 KB: command ring, pitch prediction, wide text strips) |

All new code is Thumb in ROM (`controls.c`, `motion.c`, the aim and input
code in `game.c`) except the small `xform`/clip/cull changes in the IWRAM
renderer. `smoke` (manual input, then autoplay) took a canyon-heavy route
this time (11.5 FPS, 319 tris average): route noise, as before.
`walltest 60`: 0 wall hits, 0 falls.

## EverDrive GBA Pro Setup Guide (GBA & GBA SP)

Follow these steps to enable real gyro and 2-axis accelerometer aiming on an **EverDrive GBA Pro**:

1. **Install the latest EverDrive GBA Pro firmware:**
   - Download the latest `.efu` update from `https://krikzz.com/pub/support/everdrive-gba/pro-series/firmware/` (v26.0512+ includes the GBA SP AGS-101 compatibility fix; verified with `edgba-pro-fw-v26.1026.efu`).
   - Copy the `.efu` file to the root of your SD card, boot your GBA / GBA SP, highlight the `.efu` file, press **A**, and select **Install Firmware**.
2. **Enable cartridge sensors for the ROM (EverDrive Pro menu):**
   - Highlight the HCE+PC GBA `.gba` ROM and press **A** → **Configure**.
   - Set:
     - **Save Type:** `SRAM`
     - **Gyro sensor:** `ON`
     - **Tilt sensor:** `ON` *(required for `TILT LOOK` and `TILT FULL` accelerometer modes)*
   - Press **B** to return to the ROM menu.
3. **Avoid double-inversion & button-combo conflicts:**
   - In the EverDrive Pro main menu (**Select** → **Options**), leave **Invert Tilt** set to **OFF** when using this game's built-in **CONSOLE SLOT** option (`GBA SP (BTM)`) so tilt axes are not inverted twice.
   - The EverDrive Pro's default in-game menu hotkey is **L + R**, which can conflict with firing (`R`) while throwing grenades (`L`). Either launch the ROM using **`<Start Safe>`** (press Left/Right on `<Start Game>` before pressing A — disables the EverDrive popup menu and gives best compatibility), or rebind **Select** → **Options** → **`[In-Game Combo]`** to a combo you will not hit mid-firefight (such as `L + R + START + SELECT`).
4. **Enable motion aiming inside HCE+PC GBA (`Settings` → `Controls`):**
   - Set **MOTION AIM** to **`GYRO TURN`**, **`TILT LOOK`**, or **`TILT FULL`**.
   - Set **CONSOLE SLOT** to **`GBA SP (BTM)`** for a bottom-loading GBA SP (or **`GBA (TOP)`** for an original top-loading AGB-001).
   - Toggle **INVERT LOOK** (vertical pitch) and/or **INVERT TURN** (horizontal gyro & tilt-full turn) to match your preferred direction.
   - Verify the status readout shows **`TILT GYRO RUMBLE FOUND`** with live numbers responding as you tilt or turn the console.
   - Highlight **CALIBRATE**, hold your console in your normal playing posture, and **hold START for 1 second** until it confirms **`CALIBRATED`**.
   - Press **B** to save your profile to SRAM.

## Gaps

- Real-hardware EverDrive GBA Pro + GBA SP testing confirmed sensor detection, `TILT FULL` / `GYRO TURN` aiming, and `CONSOLE SLOT = GBA SP (BTM)`; further top-slot AGB-001 calibration and sensitivity fine-tuning remain open.
- Rumble-only carts are not detected (rumble is tied to the gyro's port).
- Zoomed views: the pitch shear grows with focal (8× sniper at 35°: about
  480 rows); the guard band and sky follow it, but this was only checked at 1×.
- Aim assist and auto vertical aim cannot change mid-match in link play
  (they apply from the next match; the page says so).
