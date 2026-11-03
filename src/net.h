// System Link protocol: lobby messages and deterministic lockstep over the
// 16-bit words of link.h. See docs/LINK-MULTIPLAYER.md.
#pragma once
#include "gba.h"
#include "engine.h"

#define NET_PROTO   8              // source first-person animation clock for magazine reloads
                                   // 7: held mounted secondary trigger; simulation corrections
                                   // 2: two command words per tick (analog turn + pitch), profiles, aim settings
                                   // 3: M_MAP; 4: SETTINGS bit 7 = suicide penalty off
                                   // 5: SETTINGS bit 8 = ladders CLASSIC; teleporters, ladders, CE jump/gravity/air control in the sim
#define NET_INPUT   0x8000         // bit 15 set: command word (two per tick; game.c defines the bits)
#define NET_NEUTRAL 0x8000         // no keys
#define NET_SEQ     7              // bits 0-2 of every command word: word index (2 * tick + half) mod 8
#define NET_TYPE(w) (((w) >> 11) & 15)
#define NET_MSG(t, p) ((u16)(((t) << 11) | ((p) & 0x7FF)))
enum { M_HELLO = 1, M_BUILD, M_SETTINGS, M_SEED_HI, M_SEED_LO, M_START, M_LEAVE,
       M_HASH_HI, M_HASH_LO, M_RESEND, M_REWIND, M_PROFILE, M_AIMCFG, M_MAP, M_VEH };   // M_MAP: map_table index; M_VEH: vehicle options (field << 7 | value)

// ---- lobby
// Profile fields arrive one M_PROFILE word each (field << 7 | value):
// 0..10 name characters, 11 armour colour, 12 aim config (assist | auto vertical << 3).
#define NETP_NAME_BITS 0x07FF
typedef struct { u8 present, ready, proto, in_lobby, has_build; u16 build; u32 seen;
                 char name[12]; u8 armor, aimcfg; u16 prof_bits; } NetPeer;
typedef struct { u8 bots, difficulty, score_idx, map, suicide, ladders; VehSettings veh; u8 pistol_auto; } NetSettings;
extern NetPeer net_peer[5];
extern u8 net_start_mask, net_start_delay;
extern u8 net_aim[5];                      // per link id for the match (assist | auto vertical << 3), agreed in START
const char *net_peer_name(int id);         // received profile name, or 0 while incomplete
extern u32 net_start_seed;
u16 net_build_hash(void);                  // 11-bit hash of the ROM code and map tables
int net_peer_compatible(int id);
void net_lobby_begin(void);
// Once per lobby frame. Returns 1 when the host's START bundle arrived (client);
// processing stops right after it so the match finds the words that follow.
int net_lobby_frame(int ready, NetSettings *cfg, int is_host);
void net_lobby_launch(const NetSettings *cfg, u8 human_mask, u8 delay, u32 seed);

// ---- lockstep match (slots = humans in link-id order)
void net_match_begin(u8 human_mask, int self_id, int delay, int loopback);
void net_match_end(void);
void net_match_poll(void);                 // drain, handle control words, send pending
int net_ready(u32 t);                      // every human's word for tick t is in
// A tick's command is two words, packed as low | high << 16 (seq bits are filled in here).
#define NET_NEUTRAL2 ((u32)NET_NEUTRAL | ((u32)NET_NEUTRAL << 16))
u32 net_word(int slot, u32 t);             // command for tick t (neutral once the slot left)
void net_gen(u32 t, u32 cmd);              // local command for tick t (= current tick + delay)
void net_hash(u32 t, u32 h);               // local state hash after tick t (t % 30 == 0)
void net_leave(void);                      // flush and announce LEAVE (local quit)
u32 net_left_at(int slot);                 // first tick without words from slot (0 = playing)
int net_stalled_slot(u32 t, u32 *silent_vb);   // slot holding up tick t, and its silence
extern u8 net_sync_lost;                   // 1 hash mismatch, 2 unrecoverable gap
extern u32 net_hash_checks, net_resends;   // diagnostics (harness)

// Implemented in game.c: local input robot (debug autoplay / loopback peer).
u32 net_autopilot_word(int slot, u32 t);
