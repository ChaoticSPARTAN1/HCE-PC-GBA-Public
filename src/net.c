// System Link protocol on top of link.h: lobby presence/settings/start, and
// the lockstep command streams for a match.
//
// Lockstep: each human sends two command words per tick, for tick T + D
// (input delay D). Tick T runs when every human's words for T are in. The
// stream counts words (index 2T + half); every word carries its index mod 8
// in its low bits. A receiver that sees a gap (lost or duplicated word, e.g.
// a late cable IRQ or a brief cable pull) asks the owner to resend (RESEND),
// and the owner answers with REWIND + the words from that index (go-back-N,
// from its 128-word history). Every 30 ticks each console sends a 19-bit
// state hash; a mismatch is SYNC LOST.
#include "engine.h"
#include "link.h"
#include "net.h"
#include "map.h"

#define RING 128                   // command ring per slot in words (two per tick: 64 ticks), power of two
#define REQ_VB 20                  // re-ask for a resend after this many VBlanks
#define HASH_SLOTS 8

EWRAM_BSS NetPeer net_peer[5];
u8 net_start_mask, net_start_delay;
u8 net_aim[5];
u32 net_start_seed;
u8 net_sync_lost;
u32 net_hash_checks, net_resends;

// ---- transport (real link, or the debug loopback peer)
static u8 loop;
static void lp_take(u16 w);
static int lp_recv(int id, u16 *w);
static int tx(u16 w) { if (loop) { lp_take(w); return 1; } return link_send(w); }
static int rx(int id, u16 *w) { return loop ? lp_recv(id, w) : link_recv(id, w); }

// ---- build hash
u16 net_build_hash(void) {
    static u16 cached;
    if (cached) return cached;
    extern const u32 __text_start[], __text_end[], __iwram_lma[], __data_lma[];
    u32 h = 2166136261u;
    for (const u32 *p = __text_start; p < __text_end; p++) h = (h ^ *p) * 16777619u;
    for (const u32 *p = __iwram_lma; p < __data_lma; p++) h = (h ^ *p) * 16777619u;
    // Every map's tables, in map_table order: hashed at pack time (tools/pack_maps.py).
    // Hashing ~8 MB of 19 maps' sim data here froze the menu for seconds.
    extern const u32 map_data_hash;
    h = (h ^ map_data_hash) * 16777619u;
    h = (h ^ MAP_COUNT) * 16777619u;
    extern const u32 veh_data_hash;              // vehicle meshes, spheres and placements (tools/cook_vehicles.py)
    h = (h ^ veh_data_hash) * 16777619u;
    h ^= NET_PROTO * 0x9E3779B9u;
    cached = ((h >> 11) ^ h) & 0x7FF;
    if (!cached) cached = 1;
    return cached;
}

int net_peer_compatible(int id) {
    NetPeer *p = &net_peer[id];
    return p->proto == NET_PROTO && p->has_build && p->build == net_build_hash();
}

// ---- lobby
static u32 hello_vb;
static u8 start_seq, last_start_seq = 0xFF;
static u32 seed_hi, seed_lo;
static u8 seed_seen;                       // bit 0 SEED_HI, bit 1 SEED_LO of the current bundle copy

void net_lobby_begin(void) {
    for (int i = 0; i < 5; i++) net_peer[i] = (NetPeer){ 0 };
    last_start_seq = 0xFF; seed_seen = 0;    // a rebooted host restarts its seq: never ignore its first START
    hello_vb = vblank_count - 100;
    net_build_hash();
}

static u8 prof_field, aim_seen;

// Our profile, a few fields per HELLO (a full round every 4 HELLOs): the cable
// queue holds 15 words.
static u16 profile_word(int f) {
    int v = f < 11 ? profile.name[f] & 0x7F : f == 11 ? profile.armor : (profile.aim_assist & 7) | (profile.auto_pitch ? 8 : 0);
    return NET_MSG(M_PROFILE, (f << 7) | v);
}

const char *net_peer_name(int id) {
    NetPeer *p = &net_peer[id];
    return (p->prof_bits & NETP_NAME_BITS) == NETP_NAME_BITS && p->name[0] ? p->name : 0;
}

// Vehicle options: field 0/1 red/blue set, 2 respawn time, 3..14 custom counts (red's 6, blue's 6).
#define VEH_FIELDS 16
EWRAM_BSS static u8 veh_field_tx;
static u16 veh_word(const NetSettings *c, int f) {
    int v = f < 2 ? c->veh.vset[f] : f == 2 ? c->veh.vresp : f == 15 ? c->veh.wraith[0] | (c->veh.wraith[1] << 3) : c->veh.vcount[(f - 3) / 6][(f - 3) % 6];
    return NET_MSG(M_VEH, (f << 7) | (v & 0x7F));
}
static void veh_word_rx(NetSettings *c, int v) {
    int f = v >> 7, x = v & 0x7F;
    if (f < 2) c->veh.vset[f] = x < 9 ? x : 0;
    else if (f == 2) c->veh.vresp = x < 7 ? x : 0;
    else if (f < 15) c->veh.vcount[(f - 3) / 6][(f - 3) % 6] = x <= 4 ? x : 4;
    else if (f == 15) { c->veh.wraith[0] = (x & 7) <= 4 ? x & 7 : 4; c->veh.wraith[1] = (x >> 3) <= 4 ? x >> 3 : 4; }
}

static u16 settings_word(const NetSettings *c) {
    return NET_MSG(M_SETTINGS, (c->bots & 3) | ((c->difficulty & 3) << 2) | ((c->score_idx & 7) << 4) | (c->suicide ? 0 : 128) | (c->ladders == LADDERS_CLASSIC ? 256 : 0) | (c->pistol_auto ? 512 : 0));   // bit 7: no suicide penalty; bit 8: ladders CLASSIC
}

int net_lobby_frame(int ready, NetSettings *cfg, int is_host) {
    link_poll();
    int self = link_self();
    u32 now = vblank_count;
    for (int id = 0; id < 5; id++) {
        if (id == self) continue;
        u16 w;
        while (link_recv(id, &w)) {
            if (w & NET_INPUT) continue;             // command words of a match still running elsewhere
            NetPeer *p = &net_peer[id];
            int t = NET_TYPE(w), v = w & 0x7FF;
            if (t == M_HELLO) {
                p->present = 1; p->seen = now;
                p->proto = v & 15; p->ready = (v >> 4) & 1; p->in_lobby = (v >> 5) & 1;
            } else if (t == M_BUILD) { p->build = v; p->has_build = 1; }
            else if (t == M_PROFILE) {
                int f = v >> 7, c = v & 0x7F;
                if (f < 11) p->name[f] = c >= 32 ? c : 0;
                else if (f == 11) p->armor = c < ARMOR_COLOURS ? c : 0;
                else if (f == 12) p->aimcfg = c & 15;
                if (f <= 12) p->prof_bits |= 1 << f;
                p->name[11] = 0;
            }
            else if (id == 0 && !is_host) {          // the host is link id 0 on cable and wireless
                if (t == M_SETTINGS && cfg) { cfg->bots = v & 3; cfg->difficulty = (v >> 2) & 3; cfg->score_idx = (v >> 4) & 7; cfg->suicide = !((v >> 7) & 1); cfg->ladders = (v >> 8) & 1 ? LADDERS_CLASSIC : LADDERS_LIFT; cfg->pistol_auto = (v >> 9) & 1; }
                else if (t == M_MAP && cfg) cfg->map = v < MAP_COUNT ? v : 0;
                else if (t == M_VEH && cfg) veh_word_rx(cfg, v);
                else if (t == M_SEED_HI) { seed_hi = v; aim_seen = 0; seed_seen = 1; }
                else if (t == M_SEED_LO) { seed_lo = v; seed_seen |= seed_seen & 1 ? 2 : 0; }
                else if (t == M_AIMCFG) { int k = (v >> 4) & 7; if (k < 5) { net_aim[k] = v & 15; aim_seen |= 1 << k; } }
                else if (t == M_START && ((v >> 8) & 7) != last_start_seq) {
                    // Aim settings change the sim: start only from a copy that carried every human's.
                    if ((aim_seen & v & 31) != (v & 31) || seed_seen != 3) continue;
                    last_start_seq = (v >> 8) & 7;
                    net_start_mask = v & 31; net_start_delay = (v >> 5) & 7;
                    net_start_seed = (seed_hi << 11) | seed_lo;
                    return 1;
                }
            }
        }
        if (net_peer[id].present && now - net_peer[id].seen > 150) net_peer[id].present = 0;
    }
    if (now - hello_vb >= 20 && link_connected()) {
        hello_vb = now;
        tx(NET_MSG(M_HELLO, NET_PROTO | (ready ? 16 : 0) | 32));
        tx(NET_MSG(M_BUILD, net_build_hash()));
        if (is_host && cfg) {
            tx(settings_word(cfg)); tx(NET_MSG(M_MAP, cfg->map));
            for (int k = 0; k < 4; k++) { tx(veh_word(cfg, veh_field_tx)); veh_field_tx = veh_field_tx + 1 == VEH_FIELDS ? 0 : veh_field_tx + 1; }
        }
        for (int k = 0; k < 4; k++) { tx(profile_word(prof_field)); prof_field = prof_field == 12 ? 0 : prof_field + 1; }
    }
    return 0;
}

// Sends the START bundle three times, a few frames apart (one seq: clients
// act on the first complete copy, a lost word must not strand anyone).
void net_lobby_launch(const NetSettings *cfg, u8 human_mask, u8 delay, u32 seed) {
    start_seq = (start_seq + 1) & 7;
    if (start_seq == 0) start_seq = 1;           // 0xFF never matches; keep 1..7
    net_start_mask = human_mask; net_start_delay = delay; net_start_seed = seed & 0x3FFFFF;
    // Everyone's aim settings, as the host knows them: all consoles then agree.
    int self = link_self();
    for (int id = 0; id < 5; id++) if (human_mask & (1 << id))
        net_aim[id] = id == self ? (u8)((profile.aim_assist & 7) | (profile.auto_pitch ? 8 : 0))
                    : (net_peer[id].prof_bits & (1 << 12)) ? net_peer[id].aimcfg : (u8)(ASSIST_HIGH | 8);
    for (int k = 0; k < 3; k++) {
        tx(settings_word(cfg));
        tx(NET_MSG(M_MAP, cfg->map));
        for (int f = 0; f < VEH_FIELDS; f++) tx(veh_word(cfg, f));
        tx(NET_MSG(M_SEED_HI, net_start_seed >> 11));
        tx(NET_MSG(M_SEED_LO, net_start_seed));
        for (int id = 0; id < 5; id++) if (human_mask & (1 << id)) tx(NET_MSG(M_AIMCFG, (id << 4) | net_aim[id]));
        tx(NET_MSG(M_START, (human_mask & 31) | ((delay & 7) << 5) | (start_seq << 8)));
        for (int f = 0; f < 4; f++) { video_wait_vblank(); link_poll(); }
    }
}

// ---- lockstep
static u8 nslot, self_slot, slot_id[4], id_slot[5], delay;
EWRAM_BSS static u16 cmdq[4][RING];
EWRAM_BSS static u32 recv_next[4];           // word index (2 * tick + half). Remote: next expected; local: next to generate
static u32 send_next, cur_tick;
EWRAM_BSS static u8 awaiting[4];
EWRAM_BSS static u16 skip[4];
EWRAM_BSS static u32 req_vb[4], last_rx[4], left_at[4], stall_vb[4];   // left_at: first tick without both words
EWRAM_BSS static u32 my_hash[HASH_SLOTS], my_hash_t[HASH_SLOTS];
EWRAM_BSS static u8 my_hash_ok[HASH_SLOTS];
EWRAM_BSS static u32 rem_hash[4][HASH_SLOTS];
EWRAM_BSS static u8 rem_ok[4][HASH_SLOTS];
EWRAM_BSS static u16 pend_hi[4];
static u32 rewind_x, rewind_vb;
EWRAM_BSS static u16 ctl[24];
static u8 nctl;

static void ctl_push(u16 w) { if (nctl < 24) ctl[nctl++] = w; }

static void flush(void) {
    int k = 0;
    while (k < nctl && tx(ctl[k])) k++;              // control words first: REWIND precedes its resend
    if (k) { for (int i = k; i < nctl; i++) ctl[i - k] = ctl[i]; nctl -= k; }
    if (nctl) return;
    u32 gen = recv_next[self_slot];
    while (send_next < gen && tx(cmdq[self_slot][send_next & (RING - 1)])) send_next++;
}

void net_match_begin(u8 human_mask, int self_id, int d, int loopback) {
    loop = loopback;
    nslot = 0;
    for (int i = 0; i < 5; i++) id_slot[i] = 0xFF;
    for (int i = 0; i < 5 && nslot < 4; i++) if (human_mask & (1 << i)) { id_slot[i] = nslot; slot_id[nslot++] = i; }
    self_slot = id_slot[self_id];
    delay = d;
    for (int s = 0; s < 4; s++) {
        for (int t = 0; t < RING; t++) cmdq[s][t] = NET_NEUTRAL;
        recv_next[s] = 2 * (d + 1);                  // ticks 1..D are neutral everywhere
        awaiting[s] = 0; skip[s] = 0; left_at[s] = 0; pend_hi[s] = 0;
        last_rx[s] = req_vb[s] = stall_vb[s] = vblank_count;
        for (int k = 0; k < HASH_SLOTS; k++) rem_ok[s][k] = 0;
    }
    for (int k = 0; k < HASH_SLOTS; k++) my_hash_ok[k] = 0;
    send_next = 2 * (d + 1); cur_tick = 0; nctl = 0;
    rewind_x = 0xFFFFFFFF; net_sync_lost = 0; net_hash_checks = 0; net_resends = 0;
}

void net_match_end(void) { loop = 0; }

static void ask_resend(int s) {
    ctl_push(NET_MSG(M_RESEND, (slot_id[s] << 8) | (recv_next[s] & 255)));
    req_vb[s] = vblank_count;
    net_resends++;
}

static void hash_compare(int s, int seq, u32 v) {
    if (my_hash_ok[seq] && cur_tick - my_hash_t[seq] < 120) {
        net_hash_checks++;
        if (my_hash[seq] != v) net_sync_lost = 1;
    } else { rem_hash[s][seq] = v; rem_ok[s][seq] = 1; }  // the peer is ahead of us
}

static void handle(int s, u16 w) {
    last_rx[s] = vblank_count;
    if (w & NET_INPUT) {
        if (left_at[s] || awaiting[s]) return;
        if (skip[s]) { skip[s]--; return; }
        if ((w & NET_SEQ) != (recv_next[s] & NET_SEQ)) { awaiting[s] = 1; ask_resend(s); return; }
        if (recv_next[s] - 2 * cur_tick >= RING - 2) return;  // cannot happen within the protocol
        cmdq[s][recv_next[s] & (RING - 1)] = w;
        recv_next[s]++;
        return;
    }
    int t = NET_TYPE(w), v = w & 0x7FF;
    switch (t) {
    case M_RESEND:
        if ((v >> 8) == slot_id[self_slot]) {
            u32 x = send_next - ((send_next - (v & 255)) & 255);   // newest tick <= send_next with these low bits
            u32 gen = recv_next[self_slot];
            if (x + RING - 2 > gen && !(x == rewind_x && vblank_count - rewind_vb < 10)) {
                ctl_push(NET_MSG(M_REWIND, x));
                send_next = x; rewind_x = x; rewind_vb = vblank_count;
            }
        }
        break;
    case M_REWIND: {
        u32 diff = (v - recv_next[s]) & 0x7FF;
        u32 x = diff < 1024 ? recv_next[s] + diff : recv_next[s] - (2048 - diff);
        if (x <= recv_next[s]) { skip[s] = recv_next[s] - x; awaiting[s] = 0; }
        else if (!awaiting[s]) { awaiting[s] = 1; ask_resend(s); }
        break; }
    case M_HASH_HI: pend_hi[s] = 0x8000 | v; break;
    case M_HASH_LO:
        if (pend_hi[s]) { hash_compare(s, (pend_hi[s] >> 8) & 7, ((u32)(pend_hi[s] & 0xFF) << 11) | v); pend_hi[s] = 0; }
        break;
    case M_LEAVE:
        if (!left_at[s]) {
            if (awaiting[s]) net_sync_lost = 2;      // its last words are gone with it
            else left_at[s] = recv_next[s] >> 1;     // a tick with only its first word is not played
        }
        break;
    }
}

void net_match_poll(void) {
    if (!loop) link_poll();
    for (int s = 0; s < nslot; s++) {
        if (s == self_slot) continue;
        u16 w;
        while (rx(slot_id[s], &w)) handle(s, w);
        u32 now = vblank_count;
        if (left_at[s]) continue;
        // Gap still open, or nothing new while we wait on this slot: ask (again).
        if (awaiting[s] && now - req_vb[s] > REQ_VB) ask_resend(s);
        else if (!awaiting[s] && recv_next[s] < 2 * cur_tick + 4 && now - stall_vb[s] > REQ_VB && now - req_vb[s] > REQ_VB) ask_resend(s);
        if (recv_next[s] >= 2 * cur_tick + 4) stall_vb[s] = now;
    }
    flush();
}

int net_ready(u32 t) {
    for (int s = 0; s < nslot; s++) {
        if (left_at[s] && t >= left_at[s]) continue;
        if (recv_next[s] < 2 * t + 2) return 0;
    }
    return 1;
}

u32 net_word(int s, u32 t) {
    cur_tick = t;
    if (left_at[s] && t >= left_at[s]) return NET_NEUTRAL2;
    return cmdq[s][(2 * t) & (RING - 1)] | (u32)cmdq[s][(2 * t + 1) & (RING - 1)] << 16;
}

static void lp_gen(u32 t);

void net_gen(u32 t, u32 cmd) {
    cmdq[self_slot][(2 * t) & (RING - 1)] = ((u16)cmd & ~NET_SEQ) | ((2 * t) & NET_SEQ);
    cmdq[self_slot][(2 * t + 1) & (RING - 1)] = ((u16)(cmd >> 16) & ~NET_SEQ) | ((2 * t + 1) & NET_SEQ);
    recv_next[self_slot] = 2 * t + 2;
    if (loop) lp_gen(t);
    flush();
}

void net_hash(u32 t, u32 h) {
    int seq = (t / 30) & 7;
    h = (h ^ (h >> 19)) & 0x7FFFF;
    my_hash[seq] = h; my_hash_t[seq] = t; my_hash_ok[seq] = 1;
    for (int s = 0; s < nslot; s++) if (rem_ok[s][seq]) { rem_ok[s][seq] = 0; hash_compare(s, seq, rem_hash[s][seq]); }
    ctl_push(NET_MSG(M_HASH_HI, (seq << 8) | (h >> 11)));
    ctl_push(NET_MSG(M_HASH_LO, h));
    flush();
}

void net_leave(void) {
    // Our last command words go out before LEAVE (flush sends control words
    // first), so every receiver marks the same first missing tick.
    for (int f = 0; f < 30 && send_next < recv_next[self_slot]; f++) {
        flush();
        if (send_next < recv_next[self_slot]) { video_wait_vblank(); if (!loop) link_poll(); }
    }
    for (int i = 0; i < 3; i++) ctl_push(NET_MSG(M_LEAVE, 0));
    for (int f = 0; f < 30 && (nctl || send_next < recv_next[self_slot]); f++) { flush(); video_wait_vblank(); if (!loop) link_poll(); }
}

u32 net_left_at(int s) { return left_at[s]; }

int net_stalled_slot(u32 t, u32 *silent) {
    int best = -1; u32 bs = 0;
    for (int s = 0; s < nslot; s++) {
        if (s == self_slot || (left_at[s] && t >= left_at[s]) || recv_next[s] >= 2 * t + 2) continue;
        u32 q = vblank_count - last_rx[s];
        if (best < 0 || q > bs) { best = s; bs = q; }
    }
    if (silent) *silent = bs;
    return best;
}

// ---- debug loopback peer (dbg_link_loop): a virtual second console with a
// laggy, lossy link. It drives slot 1 with the autopilot, answers RESEND, and
// echoes our hashes. Exercises delay, stalls, gap recovery and the hash path
// in one emulator.
#define LPQ 128
EWRAM_BSS static struct { u16 w; u32 due; } lpq[LPQ];
static u8 lp_h, lp_t;
static u32 lp_send, lp_due, lp_rng = 0x2545F491u, lp_quiet_until;
EWRAM_BSS static u16 lp_hist[RING];
static u32 lp_gen_next;
volatile u16 dbg_link_loss;            // harness: 1 = drop/duplicate/delay words, 2 = also a 4 s outage

static u32 lp_rand(void) { lp_rng = lp_rng * 1664525u + 1013904223u; return lp_rng >> 16; }

static void lp_push(u16 w) {
    u32 r = lp_rand();
    if (dbg_link_loss && (r & 63) == 0) return;                // lost
    u32 due = vblank_count + (dbg_link_loss ? (r >> 6) % 5 : 1);
    if (due < lp_due) due = lp_due;
    lp_due = due;
    for (int k = (dbg_link_loss && (r & 127) == 1) ? 2 : 1; k > 0; k--) {   // sometimes doubled
        u8 n = (lp_t + 1) & (LPQ - 1);
        if (n == lp_h) return;
        lpq[lp_t].w = w; lpq[lp_t].due = due; lp_t = n;
    }
}

static void lp_flush(void) {
    while (lp_send < lp_gen_next) { lp_push(lp_hist[lp_send & (RING - 1)]); lp_send++; }
}

static void lp_gen(u32 t) {
    if (!lp_gen_next) {
        lp_gen_next = lp_send = 2 * t;
        lp_h = lp_t = 0; lp_due = 0; lp_quiet_until = 0;
    }
    u32 c = net_autopilot_word(1, t);
    lp_hist[(2 * t) & (RING - 1)] = ((u16)c & ~NET_SEQ) | ((2 * t) & NET_SEQ);
    lp_hist[(2 * t + 1) & (RING - 1)] = ((u16)(c >> 16) & ~NET_SEQ) | ((2 * t + 1) & NET_SEQ);
    lp_gen_next = 2 * t + 2;
    if (dbg_link_loss == 2 && t == 600) lp_quiet_until = vblank_count + 240;
    lp_flush();
}

static void lp_take(u16 w) {                          // words we sent, as the virtual peer sees them
    int t = NET_TYPE(w), v = w & 0x7FF;
    if (w & NET_INPUT) return;
    if (t == M_RESEND && (v >> 8) == 1) {
        u32 x = lp_send - ((lp_send - (v & 255)) & 255);
        lp_push(NET_MSG(M_REWIND, x));
        lp_send = x;
        lp_flush();
    } else if (t == M_HASH_HI || t == M_HASH_LO) lp_push(w);   // same simulation, same hash
}

static int lp_recv(int id, u16 *w) {
    if (id != 1 || lp_h == lp_t || vblank_count < lp_quiet_until || vblank_count < lpq[lp_h].due) return 0;
    *w = lpq[lp_h].w;
    lp_h = (lp_h + 1) & (LPQ - 1);
    return 1;
}

void net_loop_reset(void) { lp_gen_next = 0; }
