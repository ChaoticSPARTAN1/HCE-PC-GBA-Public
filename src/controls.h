#pragma once
// CONTROLS options page model (controls.c), shared by the front end and the pause menu.
enum { CR_LAYOUT, CR_MOTION, CR_SENSOR, CR_CONSOLE, CR_SENS, CR_INVERT, CR_INVERT_X, CR_ASSIST, CR_SLOWDOWN, CR_AUTOPITCH, CR_RUMBLE, CR_CALIBRATE, CR_GUIDE, CR_ROWS };
#define CONTROLS_GUIDE_LINES 12
const char *controls_label(int row);
void controls_value(int row, char *out);        // value text of a row (at most 12 chars)
int controls_change(int row, int d);            // LEFT/RIGHT (d = -1/+1) or A; 1 if the profile changed
void controls_sensors(void);                    // probe what the settings need (opt-in)
void controls_status(char l[3][32]);            // sensor detection status
void controls_readout(char *out);               // live sensor values (empty when none)
const char *const *controls_guide(void);      // CONTROLS_GUIDE_LINES lines for the current layout
int controls_sim_modifier(u16 held);            // simulated sensor: the layout's tilt modifier is held
