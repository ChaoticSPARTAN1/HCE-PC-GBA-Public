# Link multiplayer (System Link)

![System Link Multiplayer Guide (2-4 Players)](link-multiplayer.png)

**October 29, 2026. GBA link cable, the four-player
splitter, and the GBA Wireless Adapter.** The design below is implemented
(see [Implementation status](#implementation-status)). Lockstep, gap recovery and
determinism are tested in one emulator. Cable play between two consoles has not
been run yet, and wireless needs hardware.

## Hardware covered

| Setup | Players | Notes |
|---|---|---|
| Game Link cable (AGB-005) | 2 | GBA SP/original GBA. |
| Cable + 4-player adapter / splitter | 3–4 | Same multi-play protocol; the GBA on the master end is player 0. |
| GBA Wireless Adapter (AGB-015) | 2–4 | Host broadcasts a room; others join from a list. Library supports 5; the game caps at 4. |

Every system needs the cartridge. Multiboot cannot carry the game (map, art and
music are several MB), so download play is out of scope. GameCube link, the e-Reader and
online adapters are not targets.

Transport: the vendored `third_party/gba-link-connection` (MIT). The game uses
its `LinkCable` and `LinkWireless` drivers directly, behind `src/link.cpp`
(**deviation:** the first design named `LinkUniversal`, which wraps the same
two drivers. Its wireless mode pairs consoles into a random room on its own,
so it cannot offer HOST / JOIN and a room list). Timer 3, the serial IRQ and
VBlank hooks go to the library. The profiler uses Timer 1+2 and audio keeps
Timer 0.

## Menu flow

Main menu **SYSTEM LINK** → link screen: shows the detected transport
(CABLE / WIRELESS / NOT CONNECTED) and a four-slot roster.

- Cable: no host choice. Player 0 is the host automatically.
- Wireless: **HOST GAME** (broadcasts room `ROOMnnnn` under the game name
  `HCE-GBA-LINK`) or **JOIN GAME** (lists rooms with player count; A joins).

Roster rows show each player's armour colour and profile name (exchanged in
the lobby, below; `PLAYER n` until a name has arrived, bots show the colour
they will get), ready state and HOST. The host sets the score limit,
the number of bots that fill empty slots (up to four actors) and the
difficulty. Map and game type are fixed for now (Battle Creek, Slayer). Each
player presses START to ready. The host presses A once every compatible player
is ready. Cable loss or host loss shows a message on this screen. After the
match, everybody gets the scoreboard and then returns to the link screen, where
they ready up again for a rematch. B leaves the lobby (on wireless it leaves
the room first).

## Protocol (16-bit messages)

**Protocol version 2** (October 29, 2026: motion aim and look pitch). Words
with bit 15 set are command words, two per tick. The other words carry a
4-bit type in bits 14..11 and an 11-bit payload. `0x0000` and `0xFFFF` never
occur: the library reserves them (the command encoding below cannot produce
`0xFFFF`).

| Type | Payload | Use |
|---|---|---|
| HELLO | protocol version, ready, in-lobby | every 20 frames in the lobby (presence) |
| BUILD | 11-bit hash of ROM code + collision, spawn, pickup and nav tables | compatibility |
| SETTINGS | bots, difficulty, score-limit index | host, every 20 frames and in the START bundle |
| SEED_HI / SEED_LO | 22-bit match seed | START bundle |
| START | human mask (link ids), input delay, sequence | START bundle, sent three times |
| PROFILE | field (4 bits) + value (7 bits): fields 0..10 name characters, 11 armour colour, 12 aim config (assist level, auto vertical aim) | every console, 4 fields with each HELLO (a full round every 80 frames; the cable queue holds 15 words) |
| AIMCFG | link id + aim config (assist level 3 bits, auto vertical aim 1 bit) | START bundle, one per human, before START |
| LEAVE | – | a player quit the match |
| HASH_HI / HASH_LO | hash slot (tick/30 mod 8) + 19-bit state hash | every 30 ticks |
| RESEND | link id + tick (low 8 bits) | receiver saw a gap, or is stalled |
| REWIND | tick (low 11 bits) | owner resends its words from this tick |

A peer whose protocol version or build hash differs shows as
**INCOMPATIBLE**. It cannot ready, and the host leaves it out of the match.

### Match: deterministic lockstep

- Simulation is integer fixed-point at 30 Hz. Every peer runs the identical
  simulation, including all bots (bots cost no bandwidth).
- **Command (v2): two words per human per tick**, sent for tick `T + D`. The
  stream counts words (index `2T + half`) and bits 0-2 of every word hold the
  index mod 8.
  - Low word: bits 3-4 forward/back, 5-6 strafe, 7 fire held, 8 fire
    pressed, 9 jump, 10-13 the action (swap, zoom, grenade type, flashlight,
    crouch, reload/pick up, melee, throw grenade), 14 the pitch change's sign.
  - High word: bits 3-10 the analog **turn** (sign + 7-bit magnitude: 4 per
    step up to 256, then 20 per step, max 1496 per tick) and bits 11-14 the
    **pitch change** magnitude (12 per step up to 72, then 48 per step, max
    504 per tick).
  - Everything that shapes turn and pitch runs on the local console: the
    D-pad's turn acceleration (it moved out of the sim), motion aim
    (gyro/tilt), sensitivity, invert, aim slowdown, rotational tracking and
    the pitch auto-level (docs/MOTION-AND-AIM.md). The radial menu and pause
    stay local too. Only the chosen action travels, and it is checked again
    against the actor's state when it applies. Two actions in one tick: the
    grenade throw waits one tick.
  - v1 (one word per tick, digital turn) is gone; a v1 console shows as
    INCOMPATIBLE.
- Tick `T` runs only once both words of every human for `T` are in. Input
  delay `D` is 2 ticks on cable and 4 on wireless, fixed per match. Ticks 1..D
  are neutral everywhere.
- **Gap recovery** (the cable has no retransmission, and a slave whose serial
  IRQ is late can lose or repeat a word). A receiver that sees an unexpected
  word index mod 8, or that waits 20 frames without the next word, sends
  RESEND (low 8 bits of the word index). The owner answers with REWIND (11
  bits of the word index) and resends from that word out of its 128-word
  (64-tick) history (go-back-N). Other receivers skip the duplicates. This
  also carries a match over a brief cable pull. Wireless has the library's
  retransmission underneath. As in v1, the tag aliases if exactly 8
  consecutive words are lost while 8 are outstanding (cable: 2D ticks x 2
  words); the hash check would catch the result.
- A leaver's last command words go out before its LEAVE, and a tick whose
  second word never arrived is not played (`left_at` is the first tick
  without both words).
- Every 30 ticks each peer sends a 19-bit hash: every actor's position, yaw,
  pitch, aim settings, health/shields, weapons, ammo and score, the projectiles, pickup presence,
  `npick` and the RNG state. A mismatch ends the match with **SYNC LOST** on
  the scoreboard. The full state is not resent, and v1 has no resync.
- No data from the peer we wait on for 3 s shows **WAITING FOR `<name>`**.
  After 10 s the match ends (**CONNECTION LOST**) to the scoreboard. While
  stalled, the pause menu still works.
- Pause in a link match is a local overlay (RESUME / CONTROLS / LEAVE GAME).
  The sim keeps going with neutral input. CONTROLS changes the local input
  settings at once; aim assist and auto vertical aim apply from the next
  match. **LEAVE GAME** flushes our words and sends
  LEAVE. On every other console, a bot takes over that slot from the first
  tick without its words, so the match continues. The leaver returns to the
  lobby.
- Host START: the RNG seed is agreed (host picks it), plus the human mask
  (humans are actors 0..n-1 in link-id order, bots after), the settings and
  every human's aim config (AIMCFG, from the profiles the host received; a
  client starts only from a START copy that carried all of them).
- **Names and colours** (presentation only): each human's profile name and
  armour colour arrive in PROFILE words. They are used for the roster rows and
  swatches, the kill feed, the radial scoreboard, the results screen, the
  WAITING / LEFT messages and the armour palette (a human without a received
  colour falls back to an offset of ours). Duplicate colours are allowed.

### Determinism rules for game code

- Only sim code may call `rng()`; renderer/HUD/sound must not.
- No sim decision may depend on frame rate, VBlank counts or render results.
  HUD-only `find_aim_target` calls must not mutate state. **Found and fixed:**
  the HUD's on-target probe filled the shared LOS cache at frame-dependent
  moments. In lockstep and replay it is now read-only (`actor_los(..., store=0)`).
  Solo keeps the old behaviour so its benchmark route stays the same.
- `local_player` replaces the hard-coded `act[0]` for the camera, HUD, radar,
  messages ("YOU"), local-only sounds, the radial, the fire latch and the
  autoplay hook. Everything else treats humans alike.
- Catch-up ticks run only when inputs for those ticks are present.
- Audited, no change needed: integer-only sim and collision; LOS cache and bot
  back-off keyed on `tick`; audio, fx, messages and camo flicker are written
  by the sim but never read back by it.
- Audited, fixed: the LOS cache was not cleared between matches, so a stale
  entry could leak from a previous match. `match_init` clears it now. With
  more than one human, bots pick which human to hunt with `rng()`. Solo is
  unchanged.
- Motion aim, aim slowdown and rotational tracking read sim state on the
  local console (target positions, the sim's pitch to correct the pitch
  prediction) and only ever produce command values. Their target probe uses
  read-only LOS (`store = 0`). Aim assist level and auto vertical aim change
  sim results, so they are per-match values every console gets from START
  (replays record them in `rep_info.aim`).
- Bots' pitch is sim state (hashed) but never feeds a bot decision or shot.
- Debug autoplay in deterministic modes is an input robot that produces
  command words (now with analog turn and pitch). It uses its own random
  state and reads sim state only. The
  legacy solo autoplay, which drives the player through the bot brain, is used
  only by the solo benchmark.

## Implementation status

| Part | Where | State |
|---|---|---|
| Transport (cable, wireless, detection, room host/scan/join) | `src/link.cpp`, `src/link.h` | Builds. Cable runs single-console in mGBA (lobby, ISR). Two-console cable and wireless are untested |
| IRQs | `src/sys.c` | ISR now switches to System mode (user stack) before calling handlers. Order: serial, Timer 3, VBlank (audio, flip, link). IF acknowledged first |
| Lobby | `src/menu.c` `system_link()` | Done. Screens checked in mGBA (`lobby` harness mode) |
| Lockstep, gap recovery, hashes, leave/botify, waiting/timeouts | `src/net.c`, `src/game.c` | Done. Tested with the in-ROM loopback peer |
| Record / replay / determinism test | `src/game.c`, `tools/mgba_harness.py determinism` | Passes |
| Protocol v2: two command words per tick (analog turn + pitch), PROFILE names/colours/aim config, AIMCFG in START | `src/net.c`, `src/game.c`, `src/menu.c` | Done (October 29). Determinism and loopback pass; names/colours checked single-console (lobby shows our profile name and colour) |

Not in IWRAM: the library ISRs and objects (ROM Thumb code, EWRAM objects).
The library's `LINK_WIRELESS_PUT_ISR_IN_IWRAM` option (`make LINK_WL_IWRAM=1`)
needs 7.7 KB of IWRAM and does not link: IWRAM is full.

### Measured costs (mGBA, cycles at 16.78 MHz)

| Item | Cost |
|---|---|
| IWRAM total (`.iwram` + `.bss` + `.data`) | 28,820 → 29,300 bytes (+480: ISR entry and dispatch +184, link/net/game state +296). About 3.4 KB left for the stack. The ISR now runs on the user stack |
| EWRAM | 188.7 → 209.8 KB (+21.4 KB): driver objects, rx rings, command rings, 16 KB replay buffer |
| ROM code | `link.o` 7.8 KB, `net.o` 3.8 KB |
| Cable ISRs, one console in the lobby (Timer 3 + VBlank, no partner) | about 3.0k cycles/frame (1%). With a partner, add about 5 serial IRQs per frame (unmeasured) |
| Protocol per frame in a match (poll, handle, flush; loopback peer with loss) | about 1.5k–3.1k cycles/frame, mean 1.8k (0.2% of an 800k frame) |
| Wireless ISRs | not measured (no adapter emulation). The library documents about 20 serial IRQs per frame. Ours run from ROM |
| Solo `bench 30`, same route | 12.87 → 12.75 FPS. Mean frame 1,493k → 1,498k cycles (+0.3%). Worst frame 2,219.5k → 2,219.7k |
| v2 (two words per tick, profiles) | Protocol per frame in the loopback match about 2.5k cycles/frame (was 1.8k). Command ring 64 → 128 words per slot (+0.5 KB EWRAM); replay buffer stays 16 KB (u32 commands, 1024 ticks). Bandwidth: 60 command words/s per human on a cable that moves about 330 transfers/s |

## Testing

### Automated (one mGBA, `tools/mgba_harness.py`)

- `lobby`: main menu → SYSTEM LINK → lobby (NOT CONNECTED with no partner) →
  START refused → wireless probe → B back → a solo match. Screenshots
  `build/shots/l*.png`.
- `loopback 50`: a 2-human lockstep Quick Battle against a virtual second
  console inside the ROM (`dbg_link_loop`). The link drops 1 in 64 words,
  doubles 1 in 128, delays 0–4 frames, and goes silent for 4 s at tick 600.
  Last run (v2): 1,323 ticks, 44 hash checks, 80 resend requests (twice the
  words, so about twice the losses), the 4 s stall, then recovery, no sync
  loss. (v1: 1,342 ticks, 44 checks, 52 resends.)
- `determinism [ticks] [--selftest]`: records a match (900 ticks, input robot)
  into an EWRAM buffer. It then replays it twice: once normally, once with
  random per-frame delays so ticks fall into different frames. All three hash
  sequences must match. It does this for a solo match and for a 2-human
  lockstep match over the lossy loopback (words delivered through gap
  recovery). Last run (v2, with analog turn and pitch from the input robot):
  both OK, 30/30/30 hashes, loopback 28 hash checks and 50 resends. `--selftest` nudges one
  actor at tick 450 in the second replay. The test must report the mismatch at
  hash 14, and it does.

A deliberately reintroduced HUD LOS-cache write did **not** change any hash in
900 ticks. A stale entry rarely flips an autoaim result. Cache-style leaks can
therefore hide from short replays. The rule above is enforced by code review,
and the in-match HASH exchange is the last line of defence.

### Cable in mGBA (manual, two players)

1. Open the ROM in mGBA (`mGBA.exe build\hce-pc-gba.gba`).
2. **File → New multiplayer window**. This opens a second window (player 2)
   with the same ROM. Both windows share one emulated link cable. For 3-4
   players, open more windows.
3. In each window: START at the title → **SYSTEM LINK**. The header turns from
   NOT CONNECTED to **CABLE** and the roster lists both players. Window 1 (the
   master) is HOST.
4. The host sets SCORE / BOTS / SKILL (UP/DOWN, LEFT/RIGHT). Press START in
   each window to ready. The host presses **A** to launch.
5. Things to watch: the WAITING overlay should not appear in steady play. The
   scoreboard should be reached at the score limit. A pause → LEAVE GAME in one
   window should turn that player into a bot in the other. Closing a window
   mid-match should give WAITING FOR … after 3 s and CONNECTION LOST after 10 s.

mGBA does not emulate the wireless adapter. The lobby probes for an adapter
on entry, and again every 3 s while no cable partner is connected. In mGBA it
always falls back to cable.

### Hardware acceptance (later)

2-player cable, 4-player splitter, 2 and 4 wireless adapters. Soak with cable
pulls, power-offs and long matches. Check that `didQueueOverflow` never fires
and that resends stay rare (see `net_resends`).

## Known gaps

- Names, colours and AIMCFG have only run single-console (loopback peer has
  no profile: it shows as PLAYER 2 with an offset colour). A v1 build on the
  other console shows as INCOMPATIBLE.
- Two humans may pick the same armour colour; both keep it.

- **Not run on two consoles yet**, emulated or real. The cable path has run as
  a single master in mGBA only. The lockstep protocol is tested through the
  loopback peer, not through the library's queues.
- **Wireless is untested** (no emulator support). Untested: the room scan and
  join timing, reconnects after the host leaves, and the CPU cost of ISRs
  running from ROM.
- No resync after SYNC LOST. No mid-match join. A peer that leaves while its
  words are still missing ends the match for that receiver (LINK ERROR).
- Input delay is fixed per match (2 cable / 4 wireless). It is not tuned from
  measured round trips.
- Wireless: the room stays open during a match. A late joiner shows in the
  lobby but plays only from the next match.
- Only Battle Creek / Slayer, the same as Quick Battle.
- The roster swatches take free palette entries of the animated menu
  background. The fourth (GOLD) repaints the rarest background colour.
- The lobby probes for an adapter while cable-idle. This briefly takes the
  serial port out of multi-play mode (about 1/3 frame every 3 s) until a cable
  partner connects.
