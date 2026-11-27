# GBA & GBA SP Controls Guide

### Game Boy Advance SP (Bottom-Loading Cartridge Slot — `GBA SP (BTM)`)

![GBA SP Controller and EverDrive Gyro Guide](controls-gba-sp.png)

### Original Game Boy Advance ("Taco" AGB-001, Top-Loading Cartridge Slot — `GBA (TOP)`)

![GBA Taco AGB-001 Controller and EverDrive Gyro Guide](controls-gba-taco.png)

> This guide covers both built-in button layouts (`HALO` default and `CLASSIC`), the 8-way Quick Radial menu, vehicle controls, System Link, and the planned EverDrive gyro aiming & console slot orientation option.

---

## Button Layouts

Switch layouts anytime from **Settings -> Controls -> BUTTON LAYOUT** (or **Pause -> Controls** during a match).

| Control | `HALO` Layout (Default) | `CLASSIC` Layout |
|---|---|---|
| **D-Pad Up / Down** | Move Forward / Back | Move Forward / Back |
| **D-Pad Left / Right** | Turn Left / Right *(strafes automatically when Motion Aim is on)* | Turn Left / Right *(strafes automatically when Motion Aim is on)* |
| **R Trigger** | Fire Weapon / Hold for Auto-Fire or Charged Shot | Strafe Right *(L + R together throws grenade)* |
| **L Trigger** | Throw Grenade / Vehicle Secondary Fire | Strafe Left *(L + R together throws grenade)* |
| **A Button** | Tap: Jump / Hold **A + Left/Right**: Strafe | Fire Weapon / Smart Point-Blank Melee |
| **B Button** | Dedicated Melee *(back-hit is an instant kill)* | Jump |
| **SELECT** | Tap: Swap Weapon / Hold + D-Pad: 8-Way Quick Radial | Tap: Swap Weapon / Hold + D-Pad: 8-Way Quick Radial |
| **START** | Tap: Reload, Pick Up, Board, or Flip Vehicle / Hold: Scoreboard & Motion Calibrate | Pause Menu |
| **START + SELECT** | Pause Menu | Quick Radial / Pause |

---

## 8-Way Quick Radial Menu

Hold **SELECT** and point the **D-Pad** in any of the 8 directions to trigger fast combat actions without leaving gameplay:

- **Zoom** (2x / 8x on scoped weapons)
- **Switch Grenade Type** (Fragmentation / Plasma)
- **Flashlight** toggle
- **Crouch / Stand**
- **Scoreboard**
- **Reload / Pick Up**
- **Melee**
- **Pause Menu**

---

## Vehicles & System Link

- **Board / Exit / Flip:** Tap **START** near a vehicle (or use the Quick Radial interact slot).
- **Change Seat:** Tap **SELECT** while inside a multi-seat vehicle to switch between Driver and Gunner.
- **Primary / Secondary Fire:** **R** fires the main weapon; **L** fires the secondary weapon (where equipped, such as heavy cannon + coaxial gun or aircraft plasma + fuel bolt).
- **System Link:** Supports 2-player GBA Link Cable and GBA Wireless Adapter multiplayer across all 19 maps.

---

## Planned EverDrive Gyro Aiming & Console Slot Tuning

EverDrive gyro aiming is **planned** for compatible EverDrive GBA cartridge models with onboard IMU / Tilt + Gyro enabled in the EverDrive per-game menu, and is currently **stubbed in Settings ahead of physical hardware testing and calibration**.

### Why GBA ("Taco") vs. GBA SP Needs Separate Tuning

Original **Game Boy Advance ("Taco" AGB-001)** and **Game Boy Advance SP (AGS-001 / AGS-101)** consoles orient the cartridge slot in opposite directions:

- **GBA ("Taco" AGB-001) — Top Slot (`GBA (TOP)`):** The cartridge loads into the **top** of the handheld with the label facing away from the player.
- **GBA SP (AGS-001 / AGS-101) — Bottom Slot (`GBA SP (BTM)`):** The cartridge loads into the **bottom** of the handheld, rotating the cartridge's IMU axes **180 degrees** relative to the original GBA.

### Current Setting Stub (`Settings -> Controls`)

| Setting | Options | Notes |
|---|---|---|
| **MOTION AIM** | `OFF`, `GYRO TURN`, `TILT LOOK`, `TILT FULL` | Opt-in; off by default so plain cartridges are never probed. |
| **SENSOR** | `REAL`, `SIM A+B+PAD` / `SIM L+DPAD` | Simulated sensor mode lets you preview motion aiming without hardware. |
| **CONSOLE SLOT** | `GBA (TOP)`, `GBA SP (BTM)` | Experimental 180-degree axis orientation stub ahead of physical EverDrive calibration & tuning on both console shells. |
| **CALIBRATE** | Hold **START** | Re-centers the neutral handheld pose when Motion Aim is active. |

See [MOTION-AND-AIM.md](MOTION-AND-AIM.md) for the low-level sensor probing, SRAM safety window, and calibration details.

---

<!-- legal-notice:start -->
## Legal Notice

This is a **free, non-commercial fan project**, and **community contributions are welcome**. It is **not affiliated with, endorsed by, or associated with** Microsoft, Xbox Game Studios, Halo Studios, 343 Industries, Bungie, or Nintendo. All trademarks, trade names, and copyrighted material belong to their respective owners. No copyrighted game assets, retail maps, audio, or binaries are included in this repository.
<!-- legal-notice:end -->
