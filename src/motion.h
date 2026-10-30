#pragma once
// Cartridge motion sensors (EverDrive GBA Pro IMU handler or original carts).
typedef struct {
    u8 has_tilt, has_gyro, has_rumble, rumble;
    u8 probed, gpio_probed;     // full probe (tilt + gyro) done / GPIO-only probe (gyro + rumble) done
    u8 injected;                // harness: dbg_motion is feeding the values (sensors stand in as present)
    s16 tilt_x, tilt_y;         // centred accelerometer, +x = right side down, +y = top away
    s16 gyro_z;                 // centred rotation rate in the screen plane, + = clockwise (assumed)
    s16 tilt_cx, tilt_cy, gyro_c;
} MotionState;
extern MotionState motion;

void motion_probe(void);        // opt-in: only after the player enables motion aim (touches the SRAM alias range)
void motion_probe_gpio(void);   // gyro + rumble only (GPIO port, no SRAM access): rumble with motion aim off
void motion_calibrate(void);    // current pose becomes neutral
void motion_sample(void);       // once per sim tick when enabled
void motion_rumble(int on);     // writes the motor bit only when the state changes
static inline int motion_tilt_ok(void) { return motion.has_tilt || motion.injected || profile.motion_sim; }
static inline int motion_gyro_ok(void) { return motion.has_gyro || motion.injected || profile.motion_sim; }
