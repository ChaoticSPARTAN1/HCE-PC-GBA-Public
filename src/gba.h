// Minimal GBA hardware definitions for this project.
#pragma once
#include <stdint.h>

typedef uint8_t u8;   typedef int8_t s8;
typedef uint16_t u16; typedef int16_t s16;
typedef uint32_t u32; typedef int32_t s32;
typedef volatile u16 vu16; typedef volatile u32 vu32;

#define IWRAM_CODE __attribute__((section(".iwram"), long_call, target("arm"), noinline))
#define IWRAM_DATA __attribute__((section(".iwram.data")))
#define EWRAM_BSS  __attribute__((section(".sbss")))
#define ALIGN4     __attribute__((aligned(4)))

#define REG(a) (*(vu16 *)(a))
#define REG32(a) (*(vu32 *)(a))

#define REG_DISPCNT   REG(0x04000000)
#define REG_DISPSTAT  REG(0x04000004)
#define REG_VCOUNT    REG(0x04000006)
#define REG_BG0CNT    REG(0x04000008)
#define REG_BG2CNT    REG(0x0400000C)
#define REG_BG2PA     REG(0x04000020)
#define REG_BG2PB     REG(0x04000022)
#define REG_BG2PC     REG(0x04000024)
#define REG_BG2PD     REG(0x04000026)
#define REG_BG2X      REG32(0x04000028)
#define REG_BG2Y      REG32(0x0400002C)
#define REG_BLDCNT    REG(0x04000050)
#define REG_BLDALPHA  REG(0x04000052)
#define REG_BLDY      REG(0x04000054)

#define REG_SOUNDCNT_L REG(0x04000080)
#define REG_SOUNDCNT_H REG(0x04000082)
#define REG_SOUNDCNT_X REG(0x04000084)
#define REG_SOUND1CNT_L REG(0x04000060)
#define REG_SOUND1CNT_H REG(0x04000062)
#define REG_SOUND1CNT_X REG(0x04000064)
#define REG_SOUND2CNT_L REG(0x04000068)
#define REG_SOUND2CNT_H REG(0x0400006C)
#define REG_SOUND4CNT_L REG(0x04000078)
#define REG_SOUND4CNT_H REG(0x0400007C)

#define REG_DMA3SAD   REG32(0x040000D4)
#define REG_DMA3DAD   REG32(0x040000D8)
#define REG_DMA3CNT   REG32(0x040000DC)
#define DMA_ENABLE    0x80000000
#define DMA_SRC_FIXED 0x01000000
#define DMA_32        0x04000000

#define REG_TM1CNT_L  REG(0x04000104)
#define REG_TM1CNT_H  REG(0x04000106)
#define REG_TM2CNT_L  REG(0x04000108)
#define REG_TM2CNT_H  REG(0x0400010A)
#define REG_TM3CNT_L  REG(0x0400010C)
#define REG_TM3CNT_H  REG(0x0400010E)

#define REG_KEYINPUT  REG(0x04000130)
#define REG_IE        REG(0x04000200)
#define REG_IF        REG(0x04000202)
#define REG_WAITCNT   REG(0x04000204)
#define REG_IME       REG(0x04000208)
#define REG_IFBIOS    (*(vu16 *)(0x03007FF8))
#define REG_ISR_MAIN  (*(void (**)(void))(0x03007FFC))

#define DCNT_MODE4    0x0004
#define DCNT_PAGE     0x0010
#define DCNT_OBJ_1D   0x0040
#define DCNT_BLANK    0x0080
#define DCNT_BG2      0x0400
#define DCNT_OBJ      0x1000

#define IRQ_VBLANK    0x0001

#define KEY_A      0x0001
#define KEY_B      0x0002
#define KEY_SELECT 0x0004
#define KEY_START  0x0008
#define KEY_RIGHT  0x0010
#define KEY_LEFT   0x0020
#define KEY_UP     0x0040
#define KEY_DOWN   0x0080
#define KEY_R      0x0100
#define KEY_L      0x0200
#define INPUT_CHORD_LR 1
#define INPUT_CHORD_ST 2

#define PAL_BG   ((vu16 *)0x05000000)
#define PAL_OBJ  ((vu16 *)0x05000200)
#define VRAM     ((vu16 *)0x06000000)
#define VRAM_PAGE1 ((vu16 *)0x0600A000)
#define OBJ_TILES ((vu32 *)0x06014000)   // bitmap modes: OBJ tiles 512..1023
#define OAM      ((vu16 *)0x07000000)

static inline void dma3_copy32(void *dst, const void *src, u32 words) {
    if (!words) return;
    REG_DMA3SAD = (u32)src; REG_DMA3DAD = (u32)dst;
    REG_DMA3CNT = DMA_ENABLE | DMA_32 | words;
    __asm__ volatile("nop\n\tnop\n\tnop" ::: "memory");
}
static inline void dma3_fill32(void *dst, u32 value, u32 words) {
    if (!words) return;
    volatile u32 v = value;
    REG_DMA3SAD = (u32)&v; REG_DMA3DAD = (u32)dst;
    REG_DMA3CNT = DMA_ENABLE | DMA_32 | DMA_SRC_FIXED | words;
    __asm__ volatile("nop\n\tnop\n\tnop" ::: "memory");
}

// mGBA debug log (no effect on hardware).
void dbg_printf(const char *fmt, ...);
