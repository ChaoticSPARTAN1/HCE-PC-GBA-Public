// Boot, interrupts, input, video pages, math helpers.
#include <stdarg.h>
#include "engine.h"
#include "map.h"

volatile u32 vblank_count;
static volatile u16 vb_pressed;      // edges seen by the VBlank sampler since last tick
static volatile u16 vb_chords;
static u16 prev_keys;
u16 key_held, key_hit, key_chords;
u16 key_start_age, key_select_age;
EWRAM_BSS static volatile u32 vb_start_at,vb_select_at;
EWRAM_BSS static volatile u16 vb_start_age,vb_select_age;
// Triple buffering: three 120x80 views fit in the two Mode 4 pages (BG2's
// reference point selects the top or bottom 80 rows), so a finished frame is
// queued for the next VBlank and drawing continues at once in the third.
static const u16 buf_page[3] = { 0, DCNT_PAGE, 0 };
static const u16 buf_row[3] = { 0, 0, 80 };
volatile s8 buf_disp, buf_pend = -1;  // shown / queued for VBlank (-1 none); harness reads buf_disp
static s8 buf_draw = 1;
EWRAM_BSS static u16 oam_pend[128 * 4] ALIGN4;   // HUD sprites belonging to the queued frame
static volatile u8 oam_pend_ready;
extern u16 oam_shadow[128 * 4];
extern volatile int oam_ready;
#define REG_DMA0SAD REG32(0x040000B0)
#define REG_DMA0DAD REG32(0x040000B4)
#define REG_DMA0CNT REG32(0x040000B8)

__attribute__((section(".ewram"))) MatchSetup setup = { 3, 1, 15, 10, { 1, 0 }, 0, 1, LADDERS_LIFT };   // EWRAM: IWRAM is the stack's; starting weapons: assault rifle + pistol

// Test harness hooks (tools/mgba_harness.py writes these through the GDB
// stub). Bit 15 of dbg_keys marks an override; zero on real hardware.
volatile u16 dbg_keys;
volatile u16 dbg_bg2pd = 0x100;     // mirror of write-only BG2PD for the harness compositor
volatile u16 dbg_bg2pa = 0x100;
volatile u16 dbg_autoplay;

void audio_vblank(void);
void oam_commit(void);
void hud_queue(void);
#include "link.h"
#define IRQ_TIMER3 0x0040
#define IRQ_SERIAL 0x0080

// ---- interrupts
// The BIOS enters isr_entry in IRQ mode on the 160-byte IRQ stack. isr_entry
// switches to System mode (IRQs still masked) so isr_body and the link
// library's handlers run on the user stack, then switches back.
// Order: serial first (cable slaves must reload SIOMLT_SEND before the
// master's next transfer), then the link timer, then VBlank.
__attribute__((used)) static void IWRAM_CODE isr_body(void) {
    u16 f = REG_IF & REG_IE;
    REG_IF = f;                      // acknowledge first: a repeat during the handler re-enters
    REG_IFBIOS |= f;
    if (f & (IRQ_SERIAL | IRQ_TIMER3)) {
        if (f & IRQ_SERIAL) link_isr_serial();
        if (f & IRQ_TIMER3) link_isr_timer();
    }
    if (f & IRQ_VBLANK) {
        audio_vblank();              // first: keeps the sound DMA in step with the frame
        vblank_count++;
        u16 k = (dbg_keys & 0x8000) ? (dbg_keys & 0x03FF) : (~REG_KEYINPUT & 0x03FF);
        u16 pressed=k&~prev_keys,released=prev_keys&~k;
        if (pressed&KEY_START) vb_start_at=vblank_count;
        if (pressed&KEY_SELECT) vb_select_at=vblank_count;
        if ((k|released)&KEY_START) { u32 age=vblank_count-vb_start_at; vb_start_age=age>65535 ? 65535 : age; }
        if ((k|released)&KEY_SELECT) { u32 age=vblank_count-vb_select_at; vb_select_age=age>65535 ? 65535 : age; }
        vb_pressed |= k & ~prev_keys;
        if ((k & (KEY_L | KEY_R)) == (KEY_L | KEY_R) && ((k & ~prev_keys) & (KEY_L | KEY_R))) vb_chords |= INPUT_CHORD_LR;
        if ((k & (KEY_START | KEY_SELECT)) == (KEY_START | KEY_SELECT) && ((k & ~prev_keys) & (KEY_START | KEY_SELECT))) vb_chords |= INPUT_CHORD_ST;
        prev_keys = k;
        int b = buf_pend;
        if (b >= 0) {
            REG_DISPCNT = (REG_DISPCNT & ~DCNT_PAGE) | buf_page[b];
            REG_BG2Y = buf_row[b] << 8;
            if (oam_pend_ready) {            // DMA0: main code owns DMA3
                oam_commit();
                REG_DMA0SAD = (u32)oam_pend; REG_DMA0DAD = (u32)OAM; REG_DMA0CNT = DMA_ENABLE | DMA_32 | 256;
                __asm__ volatile("nop\n\tnop\n\tnop" ::: "memory");
                oam_pend_ready = 0;
            }
            buf_disp = b; buf_pend = -1;
        }
        if (link_irq_on) link_isr_vblank();
    }
}

__attribute__((section(".iwram"), target("arm"), naked, noinline)) static void isr_entry(void) {
    __asm__ volatile(
        "mrs   r0, spsr\n"
        "stmfd sp!, {r0, lr}\n"         // IRQ stack: interrupted SPSR, lr_irq
        "mov   r0, #0x9F\n"             // System mode, IRQ masked
        "msr   cpsr_c, r0\n"
        "stmfd sp!, {r0, lr}\n"         // lr_sys (two words keep the stack 8-aligned)
        "ldr   r0, 1f\n"
        "mov   lr, pc\n"
        "bx    r0\n"
        "ldmfd sp!, {r0, lr}\n"
        "mov   r0, #0x92\n"             // back to IRQ mode, IRQ masked
        "msr   cpsr_c, r0\n"
        "ldmfd sp!, {r0, lr}\n"
        "msr   spsr_cf, r0\n"
        "bx    lr\n"
        "1: .word isr_body\n");
}

// Harness: hold dbg_tap_mask for exactly dbg_tap_ticks input ticks (a press
// edge on the first), independent of emulator/GDB timing; 0x8000 = the press
// edge alone (pressed and released between two ticks). Zero on hardware.
volatile u16 dbg_tap_mask, dbg_tap_ticks;
void input_frame(void) {
    static u8 tap_on;
    static u16 tap_age;
    static u16 tap_release_mask,tap_release_age;
    REG_IME = 0;
    key_hit = vb_pressed;
    vb_pressed = 0;
    key_chords = vb_chords;
    vb_chords = 0;
    key_held = prev_keys;
    key_start_age=vb_start_age;key_select_age=vb_select_age;
    REG_IME = 1;
    if (!dbg_tap_ticks && tap_release_mask) {
        if (tap_release_mask&KEY_START) key_start_age=tap_release_age;
        if (tap_release_mask&KEY_SELECT) key_select_age=tap_release_age;
        tap_release_mask=0;
    }
    if (dbg_tap_ticks == 0x8000) {
        key_hit |= dbg_tap_mask;
        if ((dbg_tap_mask & (KEY_L | KEY_R)) == (KEY_L | KEY_R)) key_chords |= INPUT_CHORD_LR;
        if ((dbg_tap_mask & (KEY_START | KEY_SELECT)) == (KEY_START | KEY_SELECT)) key_chords |= INPUT_CHORD_ST;
        if (dbg_tap_mask&KEY_START) key_start_age=0;
        if (dbg_tap_mask&KEY_SELECT) key_select_age=0;
        dbg_tap_ticks=0;
    }
    else if (dbg_tap_ticks) {
        if (!tap_on) {
            key_hit |= dbg_tap_mask;tap_age=0;
            if ((dbg_tap_mask & (KEY_L | KEY_R)) == (KEY_L | KEY_R)) key_chords |= INPUT_CHORD_LR;
            if ((dbg_tap_mask & (KEY_START | KEY_SELECT)) == (KEY_START | KEY_SELECT)) key_chords |= INPUT_CHORD_ST;
            tap_on=1;
        }
        if (tap_age<65533) tap_age+=2;
        if (dbg_tap_mask&KEY_START) key_start_age=tap_age;
        if (dbg_tap_mask&KEY_SELECT) key_select_age=tap_age;
        key_held |= dbg_tap_mask;
        if (--dbg_tap_ticks == 0) { tap_on=0;tap_release_mask=dbg_tap_mask;tap_release_age=tap_age; }
    } else tap_on = 0;
}

static void stack_guard(void);
void video_wait_vblank(void) {
    stack_guard();
    u32 v = vblank_count;
    while (vblank_count == v) __asm__ volatile("swi 0x02" ::: "memory");   // Halt until an IRQ
}

void video_init_mode4(void) {
    // Clear both pages first: until the first world frame is flipped in, the
    // display would otherwise show the last menu page with rows doubled and
    // the world palette (it looks like a crash if that first frame is late).
    dma3_fill32((void *)VRAM, 0, 0x9600 / 4);
    dma3_fill32((void *)VRAM_PAGE1, 0, 0x9600 / 4);
    REG_DISPCNT = DCNT_MODE4 | DCNT_BG2 | DCNT_OBJ | DCNT_OBJ_1D;
    REG_BG2CNT = 3;                  // lowest priority so every sprite draws over the world
    // 120 doubled-byte pixels per 240-byte row horizontally 1:1, rows doubled.
    render_resize(profile.view_scale);
    dbg_bg2pa = (render_width * 512 + 120) / 240;
    dbg_bg2pd = (render_height * 256 + 80) / 160;
    REG_BG2PA = dbg_bg2pa; REG_BG2PB = 0; REG_BG2PC = 0; REG_BG2PD = dbg_bg2pd;
    REG_BG2X = 0; REG_BG2Y = 0;
    buf_pend = -1; buf_disp = 0; buf_draw = 1; oam_pend_ready = 0;
}

// Menus and the results screen: one 240x160 page at 1:1. Any queued match
// frame is dropped first, so a late VBlank flip can never put the match's
// page/row back on a menu, and BG2's scale and reference point are reset
// (the match leaves rows doubled and BG2Y at row 80 for its third buffer).
void video_init_menu(const u16 *pal) {
    REG_IME = 0;
    buf_pend = -1; oam_pend_ready = 0;
    REG_IME = 1;
    REG_DISPCNT = DCNT_MODE4 | DCNT_BG2;
    REG_BG2CNT = 3;
    REG_BG2PA = 0x100; REG_BG2PB = 0; REG_BG2PC = 0; REG_BG2PD = 0x100; dbg_bg2pd = dbg_bg2pa = 0x100;
    REG_BG2X = 0; REG_BG2Y = 0;
    buf_disp = 0;
    for (int i = 0; i < 256; i++) PAL_BG[i] = pal[i];
}

u16 *video_backbuffer(void) {
    return (u16 *)((u8 *)(buf_page[buf_draw] ? VRAM_PAGE1 : VRAM) + buf_row[buf_draw] * 240);
}

// Wait until no frame is queued (before handing the display to a menu).
void video_flush(void) {
    while (buf_pend >= 0) video_wait_vblank();
}

void oam_commit(void);
int hud_reload_stage_pending(void);

void video_flip(void) {
    while (buf_pend >= 0) video_wait_vblank();     // previous frame not shown yet (> 60 fps)
    if (oam_ready) { dma3_copy32(oam_pend, oam_shadow, 256); hud_queue(); oam_ready = 0; oam_pend_ready = 1; }
    int reload_staged = hud_reload_stage_pending();
    int free_buf = 3 - buf_disp - buf_draw;        // nothing queued, so buf_disp is stable here
    __asm__ volatile("" ::: "memory");
    buf_pend = buf_draw;
    buf_draw = free_buf;
    // Only a changed reload pose borrows renderer VRAM as an upload staging
    // range. Consume its normal VBlank DMA before the next render reuses dtv/dtri.
    // Ordinary idle/fire/melee frames retain the original asynchronous pipeline.
    while (reload_staged && buf_pend >= 0) video_wait_vblank();
}

// ---- math
const s16 sin_lut[1024] = {
#include "sin_lut.inc"
};

u32 isqrt(u32 v) {
    u32 r = 0, b = 1u << 30;
    while (b > v) b >>= 2;
    while (b) {
        if (v >= r + b) { v -= r + b; r = (r >> 1) + b; } else r >>= 1;
        b >>= 2;
    }
    return r;
}

// atan2 returning a binary angle where 0 points along +y (our +z) and angles
// grow toward +x, matching yaw (forward = (sin a, cos a)).
static const u16 atan_lut[257] = {
#include "atan_lut.inc"
};

u16 fatan2(s32 x, s32 y) {
    if (x == 0 && y == 0) return 0;
    s32 ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    while (ax > (1 << 22) || ay > (1 << 22)) { ax >>= 1; ay >>= 1; }
    u32 ang = ax <= ay ? atan_lut[(ax << 8) / ay] : atan_lut[(ay << 8) / ax];   // 0..8192 = 45 degrees
    u32 a = ax <= ay ? ang : 16384 - ang;    // angle from +y toward +x, 0..16384
    if (y < 0) a = 32768 - a;
    if (x < 0) a = 65536 - a;
    return (u16)a;
}

static u32 rng_state = 0x1234567u;
void rng_seed(u32 s) { rng_state = s ? s : 0x1234567u; }
u32 rng_peek(void) { return rng_state; }
u32 rng(void) {
    rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5;
    return rng_state;
}

// ---- mGBA debug output
void dbg_printf(const char *fmt, ...) {
    vu16 *enable = (vu16 *)0x04FFF780;
    *enable = 0xC0DE;
    if (*enable != 0x1DEA) return;
    // %d %u %s only; newlib's printf costs 6 KB of IWRAM.
    char *out = (char *)0x04FFF600; int n = 0;
    va_list ap; va_start(ap, fmt);
    for (; *fmt && n < 250; fmt++) {
        if (*fmt != '%') { out[n++] = *fmt; continue; }
        fmt++;
        char b[12];
        if (*fmt == 's') { const char *s = va_arg(ap, const char *); while (*s && n < 250) out[n++] = *s++; continue; }
        if (*fmt == 'u') { u32 v = va_arg(ap, u32); int k = 0; do { b[k++] = '0' + v % 10; v /= 10; } while (v); while (k) out[n++] = b[--k]; continue; }
        if (*fmt == 'd') { fmt_int(b, va_arg(ap, int)); for (char *s = b; *s; s++) out[n++] = *s; continue; }
        out[n++] = *fmt;
    }
    out[n] = 0;
    va_end(ap);
    *(vu16 *)0x04FFF700 = 0x100 | 2;   // level: info
}

// Stack watermark: the free IWRAM between the last section and the user stack
// is painted at boot; tools/mgba_harness.py (stack) reads how deep it was used.
extern u32 __iwram_overlay_end[];
#define STACK_PAINT 0x5AC3A55Cu
__attribute__((noinline)) static void stack_paint(void) {
    u32 *p = __iwram_overlay_end, *e;
    __asm__ volatile("mov %0, sp" : "=r"(e));
    for (e -= 32; p < e; p++) *p = STACK_PAINT;      // stop 128 bytes below the live frame
}

// The lowest painted words must survive: once they are overwritten the stack
// has reached .data/.bss (setup, profile, buf_pend, the link driver pointers).
// Stop loudly instead of running on with corrupted globals.
static void stack_guard(void) {
    const u32 *p = __iwram_overlay_end;
    if ((p[0] & p[1] & p[2] & p[3]) == STACK_PAINT && (p[0] | p[1] | p[2] | p[3]) == STACK_PAINT) return;
    REG_IME = 0;
    dbg_printf("STACK OVERFLOW");
    PAL_BG[0] = 0x001F;                      // red backdrop
    REG_DISPCNT = 0;
    for (;;) ;
}

int main(void) {
    stack_paint();
    REG_WAITCNT = 0x4317;            // standard cartridge timing (3/1 ROM, prefetch)
    REG_ISR_MAIN = isr_entry;
    REG_DISPSTAT = 0x0008;           // VBlank IRQ
    REG_IE = IRQ_VBLANK;
    REG_IME = 1;
    sound_init();
    profile_load();
    setup.suicide_penalty = profile.suicide_penalty;   // the saved Quick Battle choice
    setup.ladders = profile.ladders;
    setup.pistol_auto = profile.pistol_auto;
    void controls_sensors(void);
    controls_sensors();              // opt-in sensor probe for the saved settings (motion aim / rumble)
    render_init();
    map_select(0);
    rng_state ^= 0xA5A5u;
    for (;;) {
        menu_run();
        match_run();
    }
}
