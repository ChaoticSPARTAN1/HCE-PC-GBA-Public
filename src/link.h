// System Link transport (C API over the vendored gba-link-connection library).
// Link ids: cable = multi-play position (0 = master), wireless = adapter
// player id (0 = host). Messages are 16-bit words; 0x0000 and 0xFFFF are
// reserved by the library.
#pragma once
#include "gba.h"

enum { LT_NONE, LT_CABLE, LT_WIRELESS };
enum { LW_OFF, LW_IDLE, LW_HOSTING, LW_SCANNING, LW_JOINING, LW_JOINED };
#define LINK_MAX_IDS 5
#define LINK_MAX_ROOMS 6

typedef struct { u16 id; u8 players; char name[9]; } LinkRoom;

void link_open(void);            // start detection (wireless adapter first, else cable)
void link_close(void);           // stop everything; SIO back to general purpose, TM3 off
int link_probe(void);            // cable idle: look for an adapter again; returns transport
void link_poll(void);            // once per frame at least: library sync + drain into rx rings
int link_transport(void);        // LT_*
int link_connected(void);        // at least two consoles in the session
int link_count(void);            // consoles in the session
int link_self(void);             // local link id
int link_send(u16 w);            // queue for every other console; 0 when the queue is full
int link_recv(int id, u16 *w);   // pop the next word from console `id`
int link_overflowed(void);       // queue overflow since the last call (lost words)

// Wireless adapter (LT_WIRELESS only)
int link_wl_state(void);         // LW_*
int link_wl_host(const char *room);
int link_wl_scan(void);          // start a room search (results after ~1 s)
int link_wl_scan_end(LinkRoom *rooms, int max);   // -1 failed, else room count
int link_wl_join(u16 room_id);
int link_wl_tick(void);          // while joining: 1 joined, 0 still joining, -1 failed
void link_wl_leave(void);        // drop the session, keep the adapter

// Interrupt entry points (called from the IWRAM ISR in sys.c).
extern volatile u8 link_irq_on;
extern volatile u32 link_isr_cycles;   // cycles spent in the library ISRs (profiling)
void link_isr_vblank(void) __attribute__((long_call));
void link_isr_serial(void) __attribute__((long_call));
void link_isr_timer(void) __attribute__((long_call));
