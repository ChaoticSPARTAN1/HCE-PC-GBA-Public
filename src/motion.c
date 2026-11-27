// Motion sensors: the EverDrive GBA Pro emulates the original cartridge
// sensors when its IMU handler is enabled for this ROM, and a few original
// carts have them too.
//  - Tilt (2-axis accelerometer) in the SRAM window at 0x0E008000.
//  - Gyro (one axis, rotation in the screen plane) on the GPIO port at
//    0x080000C4, read serially; GPIO bit 3 drives the rumble motor.
// Probing is opt-in (options menu) because the tilt registers alias SRAM
// offsets 0x0000..0x0500 on a plain SRAM cart; profile.c keeps its data
// clear of that range and the probe restores what it touches.
#include "engine.h"
#include "motion.h"
#include "controls.h"

#define GPIO_DATA (*(vu16 *)0x080000C4)
#define GPIO_DIR  (*(vu16 *)0x080000C6)
#define GPIO_CTRL (*(vu16 *)0x080000C8)
#define SRAMB     ((volatile u8 *)0x0E000000)

MotionState motion;

// ---- tilt
static int tilt_start(void) {
    SRAMB[0x8000] = 0x55;
    SRAMB[0x8100] = 0xAA;
    return 1;
}
static int tilt_read(s16 *x, s16 *y) {
    int n = 0;
    while (!(SRAMB[0x8300] & 0x80)) if (++n > 2000) { tilt_start(); return 0; }
    *x = SRAMB[0x8200] | ((SRAMB[0x8300] & 0x0F) << 8);
    *y = SRAMB[0x8400] | ((SRAMB[0x8500] & 0x0F) << 8);
    tilt_start();                                  // next sample converts while we play
    return 1;
}

static int probe_tilt(void) {
    // Back up the SRAM bytes the tilt registers alias, then look for SRAM
    // echo (plain SRAM reads back what we wrote; the sensor doesn't).
    static const u16 alias[] = { 0x0000, 0x0100, 0x0200, 0x0300, 0x0400, 0x0500 };
    u8 keep[6];
    for (int i = 0; i < 6; i++) keep[i] = SRAMB[alias[i]];
    tilt_start();
    int echo = SRAMB[0x8000] == 0x55 && SRAMB[0x8100] == 0xAA;
    s16 x = 0, y = 0;
    int ok = !echo && tilt_read(&x, &y) && x > 0x100 && x < 0x700 && y > 0x100 && y < 0x700;
    if (!ok) for (int i = 0; i < 6; i++) SRAMB[alias[i]] = keep[i];
    return ok;
}

// ---- gyro (serial: start pulse, then 16 clocks, data on bit 2, MSB first)
// Where the 12 data bits sit in the 16 clocked bits depends on the device's
// ADC framing (mGBA 0.10.5 delivers them 2 bits late, a real MCP3201-style
// ADC puts a null bit first), so the probe finds the alignment that puts the
// resting value in the plausible range (about 0x6C0-0x700) and keeps it.
volatile u16 motion_gyro_raw;                     // last 16-bit read-out (harness / diagnostics)
static u8 gyro_shift;
static u16 gyro_raw(void) {
    u16 rumble = motion.rumble ? 8 : 0;
    GPIO_DATA = rumble | 1;                       // start a conversion
    __asm__ volatile("nop\n\tnop" ::: "memory");
    GPIO_DATA = rumble;
    __asm__ volatile("nop\n\tnop" ::: "memory");
    u16 v = 0;
    for (int i = 0; i < 16; i++) {
        GPIO_DATA = rumble | 2;                   // clock high
        __asm__ volatile("nop\n\tnop" ::: "memory");
        GPIO_DATA = rumble;                       // falling edge shifts the next bit out
        __asm__ volatile("nop\n\tnop" ::: "memory");
        v = (v << 1) | ((GPIO_DATA >> 2) & 1);
    }
    motion_gyro_raw = v;
    return v;
}
static u16 gyro_read(void) { return (gyro_raw() >> gyro_shift) & 0x0FFF; }

static int probe_gyro(void) {
    GPIO_CTRL = 1;                                // GPIO registers readable
    // A GPIO port reads its direction register back; plain ROM data at this
    // address doesn't change. (Output data pins do not read back reliably:
    // mGBA, for one, rebuilds them from the previous read-out.)
    GPIO_DIR = 0x05; int a = GPIO_DIR & 15;
    GPIO_DIR = 0x0B; int b = GPIO_DIR & 15;       // bits 0,1,3 out; bit 2 in
    if (!(a == 0x05 && b == 0x0B)) { GPIO_CTRL = 0; return 0; }
    GPIO_DATA = 0;
    gyro_raw();                                   // the first read-out after power-on can be framed differently
    u16 raw = gyro_raw();
    for (int k = 0; k < 4; k++) {
        u16 g = (raw >> k) & 0x0FFF;
        if (g >= 0x400 && g <= 0x900) {
            u16 g2 = (gyro_raw() >> k) & 0x0FFF;  // and the framing must hold for the next one
            if (g2 < 0x400 || g2 > 0x900) break;
            gyro_shift = k; return 1;
        }
    }
    GPIO_CTRL = 0;                                // a GPIO port without a gyro (RTC, rumble only)
    return 0;
}

void motion_probe(void) {
    motion.has_tilt = probe_tilt();
    motion.has_gyro = probe_gyro();
    motion.has_rumble = motion.has_gyro;          // the gyro cart's GPIO also carries the motor
    motion.probed = motion.gpio_probed = 1;
    motion_calibrate();
}

// Rumble with motion aim off: the GPIO port only (no SRAM writes, so plain
// SRAM carts are never touched). Finds the gyro too, which carries the motor.
void motion_probe_gpio(void) {
    if (motion.gpio_probed) return;
    motion.has_gyro = probe_gyro();
    motion.has_rumble = motion.has_gyro;
    motion.gpio_probed = 1;
    if (motion.has_gyro) motion_calibrate();
}

// Neutral pose: average a few samples where the player holds the GBA now.
void motion_calibrate(void) {
    s32 tx = 0, ty = 0, gz = 0; int n = 0;
    for (int i = 0; i < 8; i++) {
        s16 x, y;
        if (motion.has_tilt && tilt_read(&x, &y)) { tx += x; ty += y; n++; }
        if (motion.has_gyro) gz += gyro_read();
    }
    if (n) { motion.tilt_cx = tx / n; motion.tilt_cy = ty / n; }
    if (motion.has_gyro) motion.gyro_c = gz / 8;
}

// Harness: synthetic sensor values (on, tilt x, tilt y, gyro z; already
// centred). Zero on hardware. While on, the mapping sees tilt and gyro as present.
volatile s16 dbg_motion[4];

// Sample once per sim tick. Outputs are signed and centred, roughly +-512.
void motion_sample(void) {
    if (profile.motion_sim) {
        // Simulated sensor: hold L and the D-pad tilts (up = look up, right =
        // right side down) and spins the gyro, eased like a real pose change.
        u16 k = key_held;
        s32 tx = 0, ty = 0;
        if (controls_sim_modifier(k)) {
            tx = (k & KEY_RIGHT) ? 256 : (k & KEY_LEFT) ? -256 : 0;
            ty = (k & KEY_UP) ? -256 : (k & KEY_DOWN) ? 256 : 0;
        }
        motion.tilt_x += (tx - motion.tilt_x) / 4;
        motion.tilt_y += (ty - motion.tilt_y) / 4;
        motion.gyro_z = (s16)(motion.tilt_x * 3 / 4);
        return;
    }
    motion.injected = dbg_motion[0] != 0;
    if (motion.injected) {
        motion.tilt_x = dbg_motion[1]; motion.tilt_y = dbg_motion[2]; motion.gyro_z = dbg_motion[3];
        return;
    }
    // Cartridge slot orientation stub (pending physical GBA vs GBA SP EverDrive
    // hardware calibration): the GBA SP bottom slot mounts the cartridge rotated
    // 180 degrees relative to the original GBA top slot, inverting the real
    // sensor axes. Simulated and dbg_motion paths above stay unaffected.
    int inv = profile.gyro_console == CONSOLE_GBA_SP ? -1 : 1;
    if (motion.has_tilt) {
        s16 x, y;
        if (tilt_read(&x, &y)) {
            motion.tilt_x = (s16)((x - motion.tilt_cx) * inv);
            motion.tilt_y = (s16)((y - motion.tilt_cy) * inv);
        }
    }
    if (motion.has_gyro) motion.gyro_z = (s16)(((int)gyro_read() - motion.gyro_c) * inv);
}

// The motor bit lives on the gyro's GPIO port; gyro_read() keeps it as set here.
void motion_rumble(int on) {
    on = on && motion.has_rumble;
    if (on == motion.rumble) return;
    motion.rumble = on;
    if (motion.has_rumble) GPIO_DATA = on ? 8 : 0;
}
