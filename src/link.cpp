// System Link transport: LinkCable (multi-play: 2 GBAs, or 3-4 through the
// four-player adapter) and LinkWireless (AGB-015 adapter) from the vendored
// gba-link-connection library (MIT, third_party/gba-link-connection), behind
// the small C API in link.h.
//
// LinkUniversal is not used directly: its wireless mode pairs consoles into a
// random room on its own, while the lobby needs an explicit HOST / JOIN and a
// room list. The two drivers it wraps are used the same way it uses them.
//
// Both driver objects live in EWRAM (placement new) to keep IWRAM free; the
// interrupt handlers run from the ROM (Thumb). Timer 3 belongs to the library.
#include <new>
#define LINK_CABLE_QUEUE_SIZE 15
#define LINK_WIRELESS_QUEUE_SIZE 30
#include "LinkCable.hpp"
#include "LinkWireless.hpp"

extern "C" {
#include "link.h"
u32 timer_cycles(void);
}

#define GAME_NAME "HCE-GBA-LINK"   // wireless rooms of other games are not listed
#define GAME_ID   0x4C4B           // adapter game id filter (<= 0x7FFF)
#define RXN       64               // rx ring per link id (power of two)

static LinkCable *cab;
static LinkWireless *wl;
alignas(4) EWRAM_BSS static unsigned char cab_mem[sizeof(LinkCable)];
alignas(4) EWRAM_BSS static unsigned char wl_mem[sizeof(LinkWireless)];
EWRAM_BSS static u16 rx[LINK_MAX_IDS][RXN];
alignas(4) EWRAM_BSS static LinkWireless::Server servers[LINK_WIRELESS_MAX_SERVERS];   // room scan results (off the lobby stack)
static u8 rx_head[LINK_MAX_IDS], rx_tail[LINK_MAX_IDS];
static volatile u8 mode;           // LT_*: which driver the ISRs serve
static u8 wl_sub, overflow;
volatile u8 link_irq_on;
volatile u32 link_isr_cycles;

#define IRQ_TIMER3 0x0040
#define IRQ_SERIAL 0x0080

static void rx_clear(void) {
    for (int i = 0; i < LINK_MAX_IDS; i++) rx_head[i] = rx_tail[i] = 0;
}

static void rx_push(int id, u16 w) {
    if (id < 0 || id >= LINK_MAX_IDS) return;
    u8 t = rx_tail[id], n = (t + 1) & (RXN - 1);
    if (n == rx_head[id]) { overflow = 1; return; }
    rx[id][t] = w; rx_tail[id] = n;
}

static void start_cable(void) {
    REG_IME = 0; mode = LT_NONE; REG_IME = 1;
    cab->activate();
    REG_IME = 0; mode = LT_CABLE; REG_IME = 1;
}

// Returns 1 when an adapter answered (state AUTHENTICATED). About 80 scanlines
// when nothing is plugged in.
static int try_wireless(void) {
    REG_IME = 0; mode = LT_NONE; REG_IME = 1;
    if (cab->isActive()) cab->deactivate();
    REG_IME = 0; mode = LT_WIRELESS; REG_IME = 1;     // activate() needs its own IRQs
    if (wl->activate()) { wl_sub = LW_IDLE; return 1; }
    REG_IME = 0; mode = LT_NONE; REG_IME = 1;
    wl->deactivate(false);
    return 0;
}

extern "C" void link_open(void) {
    if (!cab) {
        cab = new (cab_mem) LinkCable(LinkCable::BaudRate::BAUD_RATE_1, 3, 50, 3);
        wl = new (wl_mem) LinkWireless(true, true, 4, 10, 75, 3);
    }
    rx_clear(); overflow = 0; wl_sub = LW_OFF;
    link_isr_cycles = 0;
    link_irq_on = 1;
    REG_IE |= IRQ_SERIAL | IRQ_TIMER3;
    if (!try_wireless()) start_cable();
}

extern "C" void link_close(void) {
    if (!cab) return;
    int m = mode;
    REG_IME = 0; mode = LT_NONE; REG_IME = 1;
    if (m == LT_WIRELESS) wl->deactivate(true);       // adapter into low power
    else if (cab->isActive()) cab->deactivate();
    REG_IE &= ~(IRQ_SERIAL | IRQ_TIMER3);
    link_irq_on = 0;
    REG(0x0400010E) = 0;                              // TM3 off
    REG(0x04000134) = 0x8000;                         // RCNT: general purpose, SIO idle
    rx_clear(); wl_sub = LW_OFF;
}

extern "C" int link_probe(void) {
    if (mode == LT_CABLE && !cab->isConnected()) {
        if (!try_wireless()) start_cable();
        rx_clear();
    }
    return mode;
}

extern "C" void link_poll(void) {
    if (mode == LT_CABLE) {
        cab->sync();
        int self = cab->currentPlayerId();
        for (int i = 0; i < LINK_CABLE_MAX_PLAYERS; i++) {
            while (cab->canRead(i)) { u16 w = cab->read(i); if (i != self) rx_push(i, w); }
        }
        if (cab->didQueueOverflow()) overflow = 1;
    } else if (mode == LT_WIRELESS) {
        if (!wl->isSessionActive()) return;
        LinkWireless::Message msg[LINK_WIRELESS_QUEUE_SIZE];
        Link::u32 n = 0;
        wl->receive(msg, n);
        int self = wl->currentPlayerId();
        for (Link::u32 i = 0; i < n; i++) if (msg[i].playerId != self) rx_push(msg[i].playerId, msg[i].data);
        if (wl->didQueueOverflow()) overflow = 1;
        if (wl_sub == LW_JOINED && wl->getState() != LinkWireless::State::CONNECTED) wl_sub = LW_IDLE;
        if (wl_sub == LW_HOSTING && wl->getState() != LinkWireless::State::SERVING) wl_sub = LW_IDLE;
    }
}

extern "C" int link_transport(void) { return mode; }

extern "C" int link_connected(void) {
    if (mode == LT_CABLE) return cab->isConnected();
    if (mode == LT_WIRELESS) return wl->isSessionActive() && wl->isConnected();
    return 0;
}

extern "C" int link_count(void) {
    if (mode == LT_CABLE) return cab->playerCount();
    if (mode == LT_WIRELESS) return wl->isSessionActive() ? wl->playerCount() : 1;
    return 1;
}

extern "C" int link_self(void) {
    if (mode == LT_CABLE) return cab->currentPlayerId();
    if (mode == LT_WIRELESS) return wl->currentPlayerId();
    return 0;
}

extern "C" int link_send(u16 w) {
    if (w == 0 || w == 0xFFFF) return 1;
    if (mode == LT_CABLE) return cab->isConnected() ? cab->send(w) : 0;
    if (mode == LT_WIRELESS) return wl->isSessionActive() && wl->canSend() ? wl->send(w) : 0;
    return 0;
}

extern "C" int link_recv(int id, u16 *w) {
    if (id < 0 || id >= LINK_MAX_IDS || rx_head[id] == rx_tail[id]) return 0;
    *w = rx[id][rx_head[id]];
    rx_head[id] = (rx_head[id] + 1) & (RXN - 1);
    return 1;
}

extern "C" int link_overflowed(void) { int o = overflow; overflow = 0; return o; }

// ---- wireless
extern "C" int link_wl_state(void) { return mode == LT_WIRELESS ? wl_sub : LW_OFF; }

extern "C" int link_wl_host(const char *room) {
    if (mode != LT_WIRELESS) return 0;
    rx_clear();
    if (!wl->serve(GAME_NAME, room, GAME_ID)) return 0;
    wl_sub = LW_HOSTING;
    return 1;
}

extern "C" int link_wl_scan(void) {
    if (mode != LT_WIRELESS) return 0;
    if (wl->getState() != LinkWireless::State::AUTHENTICATED) wl->activate();
    if (!wl->getServersAsyncStart()) return 0;
    wl_sub = LW_SCANNING;
    return 1;
}

extern "C" int link_wl_scan_end(LinkRoom *rooms, int max) {
    if (mode != LT_WIRELESS || wl_sub != LW_SCANNING) return -1;
    Link::u32 n = 0;
    wl_sub = LW_IDLE;
    if (!wl->getServersAsyncEnd(servers, n)) return -1;
    int k = 0;
    for (Link::u32 i = 0; i < n && k < max; i++) {
        if (servers[i].gameId != GAME_ID || !Link::areStrEqual(servers[i].gameName, GAME_NAME)) continue;
        rooms[k].id = servers[i].id;
        rooms[k].players = servers[i].currentPlayerCount;     // 0 = full
        int j = 0;
        for (; j < 8 && servers[i].userName[j]; j++) rooms[k].name[j] = servers[i].userName[j];
        rooms[k].name[j] = 0;
        k++;
    }
    return k;
}

extern "C" int link_wl_join(u16 room_id) {
    if (mode != LT_WIRELESS) return 0;
    rx_clear();
    if (!wl->connect(room_id)) return 0;
    wl_sub = LW_JOINING;
    return 1;
}

extern "C" int link_wl_tick(void) {
    if (mode != LT_WIRELESS || wl_sub != LW_JOINING) return wl_sub == LW_JOINED ? 1 : -1;
    if (wl->getState() == LinkWireless::State::CONNECTING && !wl->keepConnecting()) { wl_sub = LW_IDLE; return -1; }
    if (wl->getState() == LinkWireless::State::CONNECTED) { wl_sub = LW_JOINED; return 1; }
    if (wl->getState() != LinkWireless::State::CONNECTING) { wl_sub = LW_IDLE; return -1; }
    return 0;
}

extern "C" void link_wl_leave(void) {
    if (mode != LT_WIRELESS) return;
    wl->activate();                                   // resets the adapter session
    wl_sub = LW_IDLE;
    rx_clear();
}

// ---- interrupts (dispatch on the active driver)
extern "C" void link_isr_vblank(void) {
    u32 t = timer_cycles();
    if (mode == LT_CABLE) cab->_onVBlank(); else if (mode == LT_WIRELESS) wl->_onVBlank();
    link_isr_cycles += timer_cycles() - t;
}

extern "C" void link_isr_serial(void) {
    u32 t = timer_cycles();
    if (mode == LT_CABLE) cab->_onSerial(); else if (mode == LT_WIRELESS) wl->_onSerial();
    link_isr_cycles += timer_cycles() - t;
}

extern "C" void link_isr_timer(void) {
    u32 t = timer_cycles();
    if (mode == LT_CABLE) cab->_onTimer(); else if (mode == LT_WIRELESS) wl->_onTimer();
    link_isr_cycles += timer_cycles() - t;
}
