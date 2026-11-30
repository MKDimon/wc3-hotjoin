#include "inject.h"
#include "broadcast.h"
#include "game_net.h"
#include "storm_hook.h"
#include "diagnostics.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

InjectPipeline g_inject = {0};

extern void HotJoin_Log(const char* fmt, ...);

static DWORD g_last_direct_forward_empty_log_tick = 0;
static DWORD g_suppressed_direct_forward_empty = 0;
static DWORD g_last_warmup_empty_log_tick = 0;
static DWORD g_suppressed_warmup_empty = 0;
static DWORD g_last_barrier_replay_log_tick = 0;
static DWORD g_suppressed_barrier_empty_replay = 0;
static DWORD g_last_preregister_tick = 0;
static BOOL g_preregister_reserved_done = FALSE;
static SlotData g_pending_observed_slots[MAX_TOTAL_SLOTS];
static int g_pending_observed_num_slots = 0;
static uint32_t g_pending_observed_seed = 0;
static uint8_t g_pending_observed_layout = 0;
static uint8_t g_pending_observed_player_slots = 0;
static BOOL g_pending_observed_available = FALSE;
static BOOL g_late_storm_hooks_attempted = FALSE;
static BOOL g_late_storm_hooks_installed = FALSE;

static void Inject_UpdateBroadcastSlotCountsFromLobby(const char* reason);
static void Inject_LockSlots(void);
static void Inject_UnlockSlots(void);
static BOOL Inject_ReadHostPlayerNameFromGame(char* out_name,
                                              size_t out_size,
                                              const char* reason);
static BOOL Inject_ApplyDiscoveryFallback(const char* reason);
static BOOL Inject_GetMapFileInfo(const char* map_path,
                                  uint32_t* map_size,
                                  uint32_t* file_crc);

// Diagnostic switch: the external W3GS bridge can keep a late client loaded
// without promoting it into WC3's live CGameWar3 player table. Transport-only
// mode crashes when the host receives real pid=2 commands, so the default path
// still promotes the late player before routing client turns through NetRouter.
#ifndef HOTJOIN_REGISTER_LATE_PLAYER
#define HOTJOIN_REGISTER_LATE_PLAYER 1
#endif

#ifndef HOTJOIN_AUTO_HOTSTART_DELAY_MS
#define HOTJOIN_AUTO_HOTSTART_DELAY_MS 7000
#endif

#ifndef HOTJOIN_DISCOVERY_PROBE_STORM_API
#define HOTJOIN_DISCOVERY_PROBE_STORM_API 0
#endif

#ifndef HOTJOIN_DISCOVERY_READ_HOST_FROM_MEMORY
#define HOTJOIN_DISCOVERY_READ_HOST_FROM_MEMORY 0
#endif

#ifndef HOTJOIN_DISCOVERY_FILE_FALLBACK
#define HOTJOIN_DISCOVERY_FILE_FALLBACK 1
#endif

typedef enum {
    INJECT_JOIN_NONE = 0,
    INJECT_JOIN_WAIT_MAPSIZE,
    INJECT_JOIN_DOWNLOADING,
    INJECT_JOIN_WAIT_FINAL_MAPSIZE,
    INJECT_JOIN_READY_LOBBY,
    INJECT_JOIN_COUNTDOWN_SENT,
    INJECT_JOIN_WAIT_LOADED,
    INJECT_JOIN_SYNC_BARRIER,
    INJECT_JOIN_CATCHUP,
    INJECT_JOIN_ACTIVE,
    INJECT_JOIN_FAILED
} InjectJoinState;

static const char* Inject_StateName(int state) {
    switch (state) {
    case INJECT_JOIN_NONE:           return "NONE";
    case INJECT_JOIN_WAIT_MAPSIZE:   return "WAIT_MAPSIZE";
    case INJECT_JOIN_DOWNLOADING:    return "DOWNLOADING";
    case INJECT_JOIN_WAIT_FINAL_MAPSIZE: return "WAIT_FINAL_MAPSIZE";
    case INJECT_JOIN_READY_LOBBY:     return "READY_LOBBY";
    case INJECT_JOIN_COUNTDOWN_SENT: return "COUNTDOWN_SENT";
    case INJECT_JOIN_WAIT_LOADED:    return "WAIT_LOADED";
    case INJECT_JOIN_SYNC_BARRIER:   return "SYNC_BARRIER";
    case INJECT_JOIN_CATCHUP:        return "CATCHUP";
    case INJECT_JOIN_ACTIVE:         return "ACTIVE";
    case INJECT_JOIN_FAILED:         return "FAILED";
    default:                         return "UNKNOWN";
    }
}

static const char* Inject_PacketName(uint8_t id) {
    switch (id) {
    case W3GS_REQJOIN:            return "REQJOIN";
    case W3GS_MAPSIZE:            return "MAPSIZE";
    case W3GS_MAPPARTOK:          return "MAPPARTOK";
    case W3GS_MAPPARTNOTOK:       return "MAPPARTNOTOK";
    case W3GS_GAMELOADED_SELF:    return "GAMELOADED_SELF";
    case W3GS_OUTGOING_ACTION:    return "OUTGOING_ACTION";
    case W3GS_OUTGOING_KEEPALIVE: return "OUTGOING_KEEPALIVE";
    case W3GS_CHAT_TO_HOST:       return "CHAT_TO_HOST";
    case W3GS_PONG_TO_HOST:       return "PONG_TO_HOST";
    case W3GS_LEAVEREQ:           return "LEAVEREQ";
    default:                      return "?";
    }
}

static const char* Inject_LeaveReasonName(uint32_t code) {
    switch (code) {
    case 1:  return "DISCONNECT";
    case 7:  return "LOST";
    case 8:  return "LOSTBUILDINGS";
    case 9:  return "WON";
    case 10: return "DRAW";
    case 11: return "OBSERVER";
    case 13: return "LOBBY";
    case 100: return "GPROXY";
    default: return "UNKNOWN";
    }
}

static void Inject_CopyString(char* dst, int dst_size, const char* src) {
    if (!dst || dst_size <= 0) return;
    if (!src) src = "";
    snprintf(dst, (size_t)dst_size, "%s", src);
}

static void Inject_LogHexDump(const char* label, const uint8_t* data, int len) {
    char line[128];
    int pos = 0;

    HotJoin_Log("%s (%d bytes):", label, len);
    for (int i = 0; i < len; i++) {
        pos += snprintf(line + pos, sizeof(line) - pos, "%02X ", data[i]);
        if ((i % 16) == 15 || i == len - 1) {
            HotJoin_Log("  %s", line);
            pos = 0;
            line[0] = 0;
        }
    }
}

static void Inject_LockReplay(void) {
    if (g_inject.replay_lock_initialized) {
        EnterCriticalSection(&g_inject.replay_lock);
    }
}

static void Inject_UnlockReplay(void) {
    if (g_inject.replay_lock_initialized) {
        LeaveCriticalSection(&g_inject.replay_lock);
    }
}

static void Inject_LockActions(void) {
    if (g_inject.action_lock_initialized) {
        EnterCriticalSection(&g_inject.action_lock);
    }
}

static void Inject_UnlockActions(void) {
    if (g_inject.action_lock_initialized) {
        LeaveCriticalSection(&g_inject.action_lock);
    }
}

static uint32_t Inject_Fnv1a32(uint32_t hash, const void* data, size_t len) {
    const uint8_t* bytes = (const uint8_t*)data;
    for (size_t i = 0; i < len; i++) {
        hash ^= bytes[i];
        hash *= 16777619u;
    }
    return hash;
}

static uint32_t Inject_SlotInfoHash(const SlotData* slots,
                                    int num_slots,
                                    uint32_t seed,
                                    uint8_t layout,
                                    uint8_t num_players) {
    uint32_t hash = 2166136261u;
    uint8_t n = (uint8_t)num_slots;

    hash = Inject_Fnv1a32(hash, &n, sizeof(n));
    if (slots && num_slots > 0) {
        hash = Inject_Fnv1a32(hash, slots, (size_t)num_slots * sizeof(SlotData));
    }
    hash = Inject_Fnv1a32(hash, &seed, sizeof(seed));
    hash = Inject_Fnv1a32(hash, &layout, sizeof(layout));
    hash = Inject_Fnv1a32(hash, &num_players, sizeof(num_players));
    return hash;
}

static void Inject_LogSlotInfoState(const char* reason,
                                    const SlotData* slots,
                                    int num_slots,
                                    uint32_t seed,
                                    uint8_t layout,
                                    uint8_t num_players) {
    int open_slots = 0;
    int occupied_slots = 0;
    int human_slots = 0;
    int computer_slots = 0;
    int random_races = 0;
    uint32_t hash;

    if (!slots || num_slots <= 0) {
        HotJoin_Log("Inject: slotinfo[%s] empty/invalid slots=%d",
                    reason ? reason : "-", num_slots);
        return;
    }

    hash = Inject_SlotInfoHash(slots, num_slots, seed, layout, num_players);

    for (int i = 0; i < num_slots; i++) {
        const SlotData* s = &slots[i];
        if (s->slot_status == SLOT_EMPTY) open_slots++;
        if (s->slot_status == SLOT_OCCUPIED) occupied_slots++;
        if (s->slot_status == SLOT_OCCUPIED && s->computer == 0) human_slots++;
        if (s->slot_status == SLOT_OCCUPIED && s->computer != 0) computer_slots++;
        if (s->race & 0x20) random_races++;
    }

    HotJoin_Log("Inject: slotinfo[%s] hash=0x%08lX seed=0x%08lX slots=%d layout=%u players=%u open=%d occupied=%d humans=%d computers=%d random_races=%d",
                reason ? reason : "-",
                (unsigned long)hash,
                (unsigned long)seed,
                num_slots,
                (unsigned)layout,
                (unsigned)num_players,
                open_slots,
                occupied_slots,
                human_slots,
                computer_slots,
                random_races);

    for (int i = 0; i < num_slots; i++) {
        const SlotData* s = &slots[i];
        HotJoin_Log("Inject: slotinfo[%s] slot[%d] pid=%u dl=%u status=%u computer=%u team=%u color=%u race=0x%02X ctype=%u handicap=%u%s",
                    reason ? reason : "-",
                    i,
                    (unsigned)s->player_id,
                    (unsigned)s->download_status,
                    (unsigned)s->slot_status,
                    (unsigned)s->computer,
                    (unsigned)s->team,
                    (unsigned)s->color,
                    (unsigned)s->race,
                    (unsigned)s->computer_type,
                    (unsigned)s->handicap,
                    (s->race & 0x20) ? " RANDOM_RACE" : "");
    }
}

int Inject_ObserveSlotInfoPacket(const uint8_t* pkt,
                                 uint16_t pkt_len,
                                 const char* source) {
    uint16_t slot_info_size;
    uint8_t num_slots;
    uint32_t seed;
    uint8_t layout;
    uint8_t num_players;
    int seed_pos;
    int expected_slot_info_size;

    if (!pkt || pkt_len < 13 || pkt[0] != W3GS_HEADER ||
        (pkt[1] != W3GS_SLOTINFO && pkt[1] != W3GS_SLOTINFOJOIN)) {
        return 0;
    }

    slot_info_size = *(const uint16_t*)(pkt + 4);
    num_slots = pkt[6];
    if (num_slots == 0 || num_slots > MAX_TOTAL_SLOTS) {
        return 0;
    }

    expected_slot_info_size = 1 + (int)num_slots * 9 + 4 + 1 + 1;
    seed_pos = 7 + (int)num_slots * 9;
    if (slot_info_size < expected_slot_info_size ||
        seed_pos + 6 > pkt_len) {
        return 0;
    }

    seed = *(const uint32_t*)(pkt + seed_pos);
    layout = pkt[seed_pos + 4];
    num_players = pkt[seed_pos + 5];

    {
        int copy_slots = num_slots;
        if (copy_slots > MAX_TOTAL_SLOTS) copy_slots = MAX_TOTAL_SLOTS;
        memcpy(g_pending_observed_slots, pkt + 7,
               (size_t)copy_slots * sizeof(SlotData));
        g_pending_observed_num_slots = copy_slots;
        g_pending_observed_seed = seed;
        g_pending_observed_layout = layout;
        g_pending_observed_player_slots = num_players;
        g_pending_observed_available = TRUE;

        if (g_inject.initialized) {
            Inject_LockSlots();
            memcpy(g_inject.slots, g_pending_observed_slots,
                   (size_t)copy_slots * sizeof(SlotData));
            g_inject.num_slots = copy_slots;
            g_inject.random_seed = seed;
            g_inject.observed_slotinfo_seed = TRUE;
            g_inject.lobby_template_configured = TRUE;
            g_inject.slot_layout = layout;
            g_inject.num_player_slots = num_players;
            Inject_UnlockSlots();
        }
    }

    if (g_inject.initialized) {
        Inject_LogSlotInfoState("observed-real", g_inject.slots,
                                g_inject.num_slots, g_inject.random_seed,
                                g_inject.slot_layout,
                                g_inject.num_player_slots);
    } else {
        Inject_LogSlotInfoState("observed-pending", g_pending_observed_slots,
                                g_pending_observed_num_slots,
                                g_pending_observed_seed,
                                g_pending_observed_layout,
                                g_pending_observed_player_slots);
    }

    HotJoin_Log("Inject: observed real %s seed=0x%08lX slots=%u layout=%u players=%u source=%s",
                pkt[1] == W3GS_SLOTINFOJOIN ? "SLOTINFOJOIN" : "SLOTINFO",
                (unsigned long)seed,
                (unsigned)num_slots,
                (unsigned)layout,
                (unsigned)num_players,
                source ? source : "-");
    return 1;
}

int Inject_ApplyObservedLobbyTemplate(const SlotData* slots,
                                      int num_slots,
                                      uint32_t seed,
                                      uint8_t layout,
                                      uint8_t num_player_slots,
                                      const char* source) {
    int copy_slots;

    if (!slots || num_slots <= 0 || num_slots > MAX_TOTAL_SLOTS ||
        num_player_slots == 0 || num_player_slots > MAX_TOTAL_SLOTS) {
        HotJoin_Log("Inject_ApplyObservedLobbyTemplate: invalid source=%s slots=%d players=%u",
                    source ? source : "-",
                    num_slots,
                    (unsigned)num_player_slots);
        return 0;
    }

    copy_slots = num_slots;
    if (copy_slots > MAX_TOTAL_SLOTS) copy_slots = MAX_TOTAL_SLOTS;

    memcpy(g_pending_observed_slots, slots,
           (size_t)copy_slots * sizeof(SlotData));
    g_pending_observed_num_slots = copy_slots;
    // Keep a zero seed as zero: a fabricated GetTickCount() value here would be
    // later returned to the joiner as if it were the real host seed (M1 desync).
    // Inject_GetRandomSeed treats 0 as "not ready" and withholds it.
    g_pending_observed_seed = seed;
    g_pending_observed_layout = layout;
    g_pending_observed_player_slots = num_player_slots;
    g_pending_observed_available = TRUE;

    if (g_inject.initialized && !g_inject.lobby_template_configured) {
        Inject_LockSlots();
        memcpy(g_inject.slots, g_pending_observed_slots,
               (size_t)copy_slots * sizeof(SlotData));
        g_inject.num_slots = copy_slots;
        // Only mark the seed observed if it is a real (non-zero) captured value
        // (M1: a zero/tick seed must not be handed to the joiner as authoritative).
        if (g_pending_observed_seed != 0) {
            g_inject.random_seed = g_pending_observed_seed;
            g_inject.observed_slotinfo_seed = TRUE;
        }
        g_inject.lobby_template_configured = TRUE;
        g_inject.slot_layout = layout;
        g_inject.num_player_slots = num_player_slots;
        Inject_UnlockSlots();
        Inject_LogSlotInfoState("observed-start-setup", g_inject.slots,
                                g_inject.num_slots, g_inject.random_seed,
                                g_inject.slot_layout,
                                g_inject.num_player_slots);
    } else if (g_inject.initialized) {
        HotJoin_Log("Inject_ApplyObservedLobbyTemplate: kept existing configured template source=%s slots=%d",
                    source ? source : "-",
                    g_inject.num_slots);
    } else {
        Inject_LogSlotInfoState("observed-start-pending",
                                g_pending_observed_slots,
                                g_pending_observed_num_slots,
                                g_pending_observed_seed,
                                g_pending_observed_layout,
                                g_pending_observed_player_slots);
    }

    HotJoin_Log("Inject_ApplyObservedLobbyTemplate: source=%s seed=0x%08lX slots=%d layout=%u players=%u applied=%d",
                source ? source : "-",
                (unsigned long)g_pending_observed_seed,
                copy_slots,
                (unsigned)layout,
                (unsigned)num_player_slots,
                (g_inject.initialized && g_inject.lobby_template_configured) ? 1 : 0);
    return 1;
}

int Inject_HasObservedSeed(void) {
    if (g_inject.initialized) {
        return g_inject.observed_slotinfo_seed ? 1 : 0;
    }
    return (g_pending_observed_available && g_pending_observed_seed != 0) ? 1 : 0;
}

uint32_t Inject_GetRandomSeed(void) {
    // Only hand back a seed that was actually OBSERVED from the host's start
    // setup / SLOTINFO. A GetTickCount() fallback seed (set in Inject_Init when
    // no real seed has been seen yet) is unrelated to the host RNG and would
    // desync the joiner from tick 0, so return the sentinel 0 instead.
    //
    // IMPORTANT: 0 here means "seed not ready", NOT a usable seed. The map must
    // gate with HotJoin_IsSyncSeedReady() before calling SetRandomSeed(); the
    // currently deployed war3map.j does `SetRandomSeed(HotJoin_GetSyncSeed())`
    // UNCONDITIONALLY, which would feed it a constant 0. Until the map is
    // re-imported with the gate, this getter prevents a *fabricated tick* seed
    // from reaching the joiner but cannot by itself guarantee the right seed.
    if (g_inject.initialized) {
        if (g_inject.observed_slotinfo_seed) {
            return g_inject.random_seed;
        }
        return 0;
    }
    if (g_pending_observed_available && g_pending_observed_seed != 0) {
        return g_pending_observed_seed;
    }
    return 0;
}

static void Inject_LockClientTurns(void) {
    if (g_inject.client_turn_lock_initialized) {
        EnterCriticalSection(&g_inject.client_turn_lock);
    }
}

static void Inject_UnlockClientTurns(void) {
    if (g_inject.client_turn_lock_initialized) {
        LeaveCriticalSection(&g_inject.client_turn_lock);
    }
}

static void Inject_LockSelection(void) {
    if (g_inject.selection_lock_initialized) {
        EnterCriticalSection(&g_inject.selection_lock);
    }
}

static void Inject_UnlockSelection(void) {
    if (g_inject.selection_lock_initialized) {
        LeaveCriticalSection(&g_inject.selection_lock);
    }
}

static void Inject_LockSends(void) {
    if (g_inject.send_lock_initialized) {
        EnterCriticalSection(&g_inject.send_lock);
    }
}

static void Inject_UnlockSends(void) {
    if (g_inject.send_lock_initialized) {
        LeaveCriticalSection(&g_inject.send_lock);
    }
}

static void Inject_InitLocks(void) {
    InitializeCriticalSection(&g_inject.replay_lock);
    g_inject.replay_lock_initialized = TRUE;
    InitializeCriticalSection(&g_inject.action_lock);
    g_inject.action_lock_initialized = TRUE;
    InitializeCriticalSection(&g_inject.client_turn_lock);
    g_inject.client_turn_lock_initialized = TRUE;
    InitializeCriticalSection(&g_inject.selection_lock);
    g_inject.selection_lock_initialized = TRUE;
    InitializeCriticalSection(&g_inject.send_lock);
    g_inject.send_lock_initialized = TRUE;
    InitializeCriticalSection(&g_inject.slot_lock);
    g_inject.slot_lock_initialized = TRUE;
}

// Guards the shared lobby snapshot (slots[]/num_slots/random_seed/slot_layout/
// num_player_slots) which is written from the TCP sniff thread and a Storm hook
// thread and read on the game thread when building SLOTINFOJOIN for a joiner.
static void Inject_LockSlots(void) {
    if (g_inject.slot_lock_initialized) {
        EnterCriticalSection(&g_inject.slot_lock);
    }
}

static void Inject_UnlockSlots(void) {
    if (g_inject.slot_lock_initialized) {
        LeaveCriticalSection(&g_inject.slot_lock);
    }
}

static void Inject_DeleteLocks(void) {
    if (g_inject.slot_lock_initialized) {
        DeleteCriticalSection(&g_inject.slot_lock);
        g_inject.slot_lock_initialized = FALSE;
    }
    if (g_inject.send_lock_initialized) {
        DeleteCriticalSection(&g_inject.send_lock);
        g_inject.send_lock_initialized = FALSE;
    }
    if (g_inject.selection_lock_initialized) {
        DeleteCriticalSection(&g_inject.selection_lock);
        g_inject.selection_lock_initialized = FALSE;
    }
    if (g_inject.client_turn_lock_initialized) {
        DeleteCriticalSection(&g_inject.client_turn_lock);
        g_inject.client_turn_lock_initialized = FALSE;
    }
    if (g_inject.action_lock_initialized) {
        DeleteCriticalSection(&g_inject.action_lock);
        g_inject.action_lock_initialized = FALSE;
    }
    if (g_inject.replay_lock_initialized) {
        DeleteCriticalSection(&g_inject.replay_lock);
        g_inject.replay_lock_initialized = FALSE;
    }
}

static void Inject_DescribeActionBlocks(const uint8_t* action_blocks,
                                        uint16_t action_blocks_len,
                                        int* out_count,
                                        uint8_t* out_first_pid,
                                        uint8_t* out_first_opcode,
                                        uint16_t* out_first_action_len,
                                        uint16_t* out_trailing_bytes) {
    uint16_t pos = 0;
    int count = 0;
    uint8_t first_pid = 0;
    uint8_t first_opcode = 0;
    uint16_t first_action_len = 0;

    if (action_blocks && action_blocks_len >= 3) {
        while (pos + 3 <= action_blocks_len) {
            uint8_t pid = action_blocks[pos];
            uint16_t action_len = *(const uint16_t*)(action_blocks + pos + 1);
            uint16_t next_pos;

            if (pos + 3 + action_len > action_blocks_len) {
                break;
            }

            if (count == 0) {
                first_pid = pid;
                first_action_len = action_len;
                first_opcode = action_len ? action_blocks[pos + 3] : 0;
            }

            next_pos = (uint16_t)(pos + 3 + action_len);
            if (next_pos <= pos) {
                break;
            }
            pos = next_pos;
            count++;
        }
    }

    if (out_count) *out_count = count;
    if (out_first_pid) *out_first_pid = first_pid;
    if (out_first_opcode) *out_first_opcode = first_opcode;
    if (out_first_action_len) *out_first_action_len = first_action_len;
    if (out_trailing_bytes) *out_trailing_bytes = (uint16_t)(action_blocks_len - pos);
}

static void Inject_GetReplayWindow(uint32_t* start_seq,
                                   uint32_t* next_seq,
                                   uint32_t* count,
                                   uint32_t* dropped,
                                   uint32_t* dropped_large) {
    Inject_LockReplay();
    if (start_seq) *start_seq = g_inject.replay_start_seq;
    if (next_seq) *next_seq = g_inject.replay_next_seq;
    if (count) *count = g_inject.replay_count;
    if (dropped) *dropped = g_inject.replay_dropped_turns;
    if (dropped_large) *dropped_large = g_inject.replay_dropped_large_turns;
    Inject_UnlockReplay();
}

static BOOL Inject_CopyReplayTurn(uint32_t seq,
                                  HotJoinReplayTurn* out_turn,
                                  uint32_t* window_start,
                                  uint32_t* window_next,
                                  uint32_t* dropped) {
    BOOL ok = FALSE;

    if (!out_turn) {
        return FALSE;
    }

    Inject_LockReplay();
    if (window_start) *window_start = g_inject.replay_start_seq;
    if (window_next) *window_next = g_inject.replay_next_seq;
    if (dropped) *dropped = g_inject.replay_dropped_turns;

    if (seq >= g_inject.replay_start_seq &&
        seq < g_inject.replay_next_seq &&
        g_inject.replay_count > 0) {
        HotJoinReplayTurn* turn = &g_inject.replay_turns[seq % HOTJOIN_REPLAY_MAX_TURNS];
        if (turn->seq == seq) {
            memcpy(out_turn, turn, sizeof(*out_turn));
            ok = TRUE;
        }
    }
    Inject_UnlockReplay();
    return ok;
}

static BOOL Inject_SendAll(SOCKET sock, const uint8_t* data, int len, const char* label) {
    int done = 0;
    BOOL ok = TRUE;

    Diag_DumpPacket("W3GS", "send", label, data, len);
    Inject_LockSends();
    while (done < len) {
        int sent = send(sock, (const char*)data + done, len - done, 0);
        if (sent <= 0) {
            HotJoin_Log("Inject_SendAll: %s failed sent=%d err=%d",
                        label, sent, WSAGetLastError());
            ok = FALSE;
            break;
        }
        done += sent;
    }
    Inject_UnlockSends();

    return ok;
}

static BOOL Inject_SendSlotInfo(InjectContext* ctx, const char* reason);
static BOOL Inject_SendCountdown(InjectContext* ctx);
static BOOL Inject_SendPlayerLoaded(InjectContext* ctx, uint8_t player_id, const char* reason);
static BOOL Inject_ProceedToLoading(InjectContext* ctx, const char* reason);
static void Inject_BeginReplayCatchup(InjectContext* ctx);

static void Inject_TryPreregisterReservedPlayer(DWORD now) {
#if HOTJOIN_PREREGISTER_RESERVED_PLAYER
    if (g_preregister_reserved_done) {
        return;
    }
    if (g_inject.inject_count > 0) {
        return;
    }
    if (g_last_preregister_tick != 0 &&
        now - g_last_preregister_tick < 1000) {
        return;
    }
    g_last_preregister_tick = now;

    if (GameNet_RegisterLatePlayer(2, 1, 1, 0x20, "HotJoinReserved")) {
        g_preregister_reserved_done = TRUE;
        HotJoin_Log("Inject: preregistered reserved hotjoin player pid=2 at game start");
    } else {
        HotJoin_Log("Inject: reserved hotjoin player pid=2 preregister not ready yet");
    }
#else
    (void)now;
#endif
}

static BOOL Inject_SendPingFromHost(InjectContext* ctx, DWORD now) {
    uint8_t buf[16];
    int pkt_len = Packets_BuildPingFromHost(buf, sizeof(buf), now);
    if (pkt_len <= 0) return FALSE;
    if (!Inject_SendAll(ctx->game_socket, buf, pkt_len, "PING_FROM_HOST")) {
        return FALSE;
    }
    ctx->last_ping_tick = now;
    return TRUE;
}

static BOOL Inject_IsHostGameStarted(void) {
    if (!g_gamedll) {
        return FALSE;
    }

    return (*(volatile DWORD*)((uintptr_t)g_gamedll + OFF_GAME_STARTED) != 0);
}

static void Inject_ResetFailedPlayer(InjectContext* ctx);

static void Inject_SetState(InjectContext* ctx, int state) {
    if (ctx->join_state != state) {
        HotJoin_Log("Inject: pid=%d state %s -> %s",
                    ctx->assigned_pid,
                    Inject_StateName(ctx->join_state),
                    Inject_StateName(state));
        Diag_RecordEvent("JOIN", "pid=%d state %s -> %s",
                         ctx->assigned_pid,
                         Inject_StateName(ctx->join_state),
                         Inject_StateName(state));
    }
    Diag_SetPhase(Inject_StateName(state));
    ctx->join_state = state;
    ctx->state_tick = GetTickCount();
    if (state == INJECT_JOIN_FAILED) {
        Inject_ResetFailedPlayer(ctx);
    }
}

static void Inject_ResetFailedPlayer(InjectContext* ctx) {
    if (!ctx) return;

#if HOTJOIN_USE_CNETDATA_WAIT_PLAYER
    if (ctx->join_state == INJECT_JOIN_SYNC_BARRIER) {
        GameNet_SetWaitingPlayer(ctx->assigned_pid, FALSE,
                                 ctx->player_name, "sync barrier reset");
    }
#endif

    if (ctx->assigned_slot < g_inject.num_slots &&
        g_inject.slots[ctx->assigned_slot].player_id == ctx->assigned_pid) {
        SlotData* slot = &g_inject.slots[ctx->assigned_slot];

        slot->player_id = 0;
        slot->download_status = 255;
        slot->slot_status = SLOT_EMPTY;
        slot->computer = 0;
        slot->team = ctx->team;
        slot->color = ctx->template_color;
        slot->race = 0x20;
        slot->computer_type = 0;
        slot->handicap = 100;
        HotJoin_Log("Inject: pid=%d released slot %u after failed/leave",
                    ctx->assigned_pid, (unsigned)ctx->assigned_slot);
        Inject_UpdateBroadcastSlotCountsFromLobby("release-slot");
    }

    if (ctx->wait_barrier_set) {
        GameNet_SetWaitingPlayer(ctx->assigned_pid, FALSE,
                                 ctx->player_name,
                                 "failed/leave reset live-edge catchup barrier");
        ctx->wait_barrier_set = FALSE;
    }

    if (ctx->game_socket != INVALID_SOCKET) {
        closesocket(ctx->game_socket);
        ctx->game_socket = INVALID_SOCKET;
    }
    // Release the per-player map download buffer so a later slot reclaim
    // (Inject_BeginPlayerInjection memsets the ctx) cannot drop this pointer
    // and leak it. Safe to call when null/zero.
    if (ctx->map_data) {
        free(ctx->map_data);
        ctx->map_data = NULL;
        ctx->map_data_size = 0;
    }
    ctx->is_active = FALSE;
    ctx->is_loading = FALSE;
}

static void Inject_InitDefaultSlots(void) {
    memset(g_inject.slots, 0, sizeof(g_inject.slots));
    g_inject.num_slots = 0;
    g_inject.num_player_slots = 0;
    g_inject.slot_layout = 0;
    g_inject.lobby_template_configured = FALSE;
}

static int Inject_FindLobbyEntryForPlayerSlot(int player_slot) {
    if (player_slot < 0 || player_slot >= MAX_TOTAL_SLOTS) {
        return -1;
    }

    for (int i = 0; i < g_inject.num_slots; i++) {
        const SlotData* slot = &g_inject.slots[i];
        if (slot->slot_status != SLOT_EMPTY || slot->computer != 0) {
            continue;
        }
        if ((int)slot->color == player_slot || (int)slot->team == player_slot) {
            return i;
        }
    }

    return -1;
}

static int Inject_IsColorUsedByOtherSlot(int color, int exclude_slot) {
    if (color < 0 || color >= MAX_PLAYER_SLOTS) {
        return 0;
    }

    for (int i = 0; i < g_inject.num_slots; i++) {
        const SlotData* slot = &g_inject.slots[i];
        if (i == exclude_slot) {
            continue;
        }
        if (slot->slot_status != SLOT_OCCUPIED || slot->color >= MAX_PLAYER_SLOTS) {
            continue;
        }
        if ((int)slot->color == color) {
            return 1;
        }
    }

    return 0;
}

static uint8_t Inject_ChooseHotjoinColor(int slot_entry,
                                         int preferred_player_slot,
                                         uint8_t template_color) {
    if (template_color < MAX_PLAYER_SLOTS &&
        !Inject_IsColorUsedByOtherSlot(template_color, slot_entry)) {
        return template_color;
    }

    if (preferred_player_slot >= 0 &&
        preferred_player_slot < MAX_PLAYER_SLOTS &&
        !Inject_IsColorUsedByOtherSlot(preferred_player_slot, slot_entry)) {
        return (uint8_t)preferred_player_slot;
    }

    for (int color = 0; color < MAX_PLAYER_SLOTS; color++) {
        if (!Inject_IsColorUsedByOtherSlot(color, slot_entry)) {
            return (uint8_t)color;
        }
    }

    return (preferred_player_slot >= 0 && preferred_player_slot < MAX_PLAYER_SLOTS) ?
        (uint8_t)preferred_player_slot : 0;
}

int Inject_ConfigureLobbySlots(int num_slots,
                               uint8_t layout,
                               uint8_t num_player_slots) {
    if (!g_inject.initialized) {
        HotJoin_Log("Inject_ConfigureLobbySlots: ignored before Inject_Init");
        return 0;
    }
    if (num_slots <= 0 || num_slots > MAX_TOTAL_SLOTS ||
        num_player_slots == 0 || num_player_slots > MAX_TOTAL_SLOTS) {
        HotJoin_Log("Inject_ConfigureLobbySlots: invalid num_slots=%d players=%u",
                    num_slots, (unsigned)num_player_slots);
        return 0;
    }

    memset(g_inject.slots, 0, sizeof(g_inject.slots));
    g_inject.num_slots = num_slots;
    g_inject.slot_layout = layout;
    g_inject.num_player_slots = num_player_slots;
    g_inject.lobby_template_configured = TRUE;

    for (int i = 0; i < g_inject.num_slots; i++) {
        SlotData* slot = &g_inject.slots[i];
        slot->player_id = 0;
        slot->download_status = 255;
        slot->slot_status = SLOT_EMPTY;
        slot->computer = 0;
        slot->team = (uint8_t)i;
        slot->color = (uint8_t)i;
        slot->race = 0x20;
        slot->computer_type = 0;
        slot->handicap = 100;
    }

    HotJoin_Log("Inject_ConfigureLobbySlots: slots=%d layout=%u players=%u",
                num_slots, (unsigned)layout, (unsigned)num_player_slots);
    Inject_LogSlotInfoState("configured-reset", g_inject.slots,
                            g_inject.num_slots, g_inject.random_seed,
                            g_inject.slot_layout, g_inject.num_player_slots);
    return 1;
}

int Inject_SetLobbySlot(int index,
                        uint8_t player_id,
                        uint8_t slot_status,
                        uint8_t computer,
                        uint8_t team,
                        uint8_t color,
                        uint8_t race,
                        uint8_t computer_type,
                        uint8_t handicap) {
    SlotData* slot;

    if (!g_inject.initialized) {
        HotJoin_Log("Inject_SetLobbySlot: ignored before Inject_Init");
        return 0;
    }
    if (index < 0 || index >= g_inject.num_slots ||
        slot_status > SLOT_OCCUPIED ||
        computer > 1) {
        HotJoin_Log("Inject_SetLobbySlot: invalid index=%d status=%u computer=%u slots=%d",
                    index, (unsigned)slot_status, (unsigned)computer,
                    g_inject.num_slots);
        return 0;
    }

    slot = &g_inject.slots[index];
    slot->player_id = player_id;
    slot->download_status = 255;
    slot->slot_status = slot_status;
    slot->computer = computer;
    slot->team = team;
    slot->color = color;
    slot->race = race ? race : 0x20;
    slot->computer_type = computer_type;
    slot->handicap = handicap ? handicap : 100;
    g_inject.lobby_template_configured = TRUE;

    HotJoin_Log("Inject_SetLobbySlot: entry=%d pid=%u status=%u computer=%u team=%u color=%u race=0x%02X ctype=%u handicap=%u",
                index,
                (unsigned)slot->player_id,
                (unsigned)slot->slot_status,
                (unsigned)slot->computer,
                (unsigned)slot->team,
                (unsigned)slot->color,
                (unsigned)slot->race,
                (unsigned)slot->computer_type,
                (unsigned)slot->handicap);
    Inject_LogSlotInfoState("configured-slot", g_inject.slots,
                            g_inject.num_slots, g_inject.random_seed,
                            g_inject.slot_layout, g_inject.num_player_slots);
    return 1;
}

int Inject_IsLobbyPlayerSlotOpen(int player_slot) {
    if (!g_inject.initialized ||
        !g_inject.lobby_template_configured ||
        g_inject.num_slots <= 0) {
        return 0;
    }

    return Inject_FindLobbyEntryForPlayerSlot(player_slot) >= 0 ? 1 : 0;
}

int Inject_GetLobbySlotCounts(int* total, int* used, int* open) {
    int used_humans = 0;
    int available_human_slots = 0;

    if (!g_inject.initialized ||
        !g_inject.lobby_template_configured ||
        g_inject.num_slots <= 0) {
        return 0;
    }

    for (int i = 0; i < g_inject.num_slots; i++) {
        const SlotData* slot = &g_inject.slots[i];
        if (slot->computer != 0 || slot->slot_status == SLOT_CLOSED) {
            continue;
        }

        available_human_slots++;
        if (slot->slot_status == SLOT_OCCUPIED) {
            used_humans++;
        }
    }

    if (total) *total = g_inject.num_slots;
    if (used) *used = used_humans;
    if (open) *open = available_human_slots;
    return 1;
}

static void Inject_UpdateBroadcastSlotCountsFromLobby(const char* reason) {
    int total = 0;
    int used = 0;
    int open = 0;

    if (!Inject_GetLobbySlotCounts(&total, &used, &open)) {
        return;
    }

    Broadcast_SetSlotCounts(total, used, open);
    HotJoin_Log("Inject: broadcast slot counts reason=%s total=%d used_humans=%d available_humans=%d",
                reason ? reason : "-", total, used, open);
}

static uint32_t Inject_Crc32Update(uint32_t crc, const uint8_t* data, DWORD len) {
    crc = ~crc;
    for (DWORD i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            uint32_t mask = (uint32_t)-(int)(crc & 1);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static int Inject_DecodeStatString(const uint8_t* data, int data_len,
                                   uint8_t* out, int out_bufsize) {
    int out_pos = 0;

    for (int i = 0; i < data_len; ) {
        uint8_t mask = data[i++];

        for (int j = 0; j < 7 && i < data_len; j++, i++) {
            if (out_pos >= out_bufsize) return out_pos;

            if (mask & (uint8_t)(1 << (j + 1))) {
                out[out_pos++] = data[i];
            } else {
                out[out_pos++] = (uint8_t)(data[i] - 1);
            }
        }
    }

    return out_pos;
}

static int Inject_ParseStormStatString(const uint8_t* stat,
                                       int stat_len,
                                       const char* reason) {
    uint8_t raw[512];
    const uint8_t* src = stat;
    int src_len = stat_len;
    int path_start = 13;
    int path_end;
    int host_start;
    int host_end;
    int sha_start;
    char map_path[260];
    char host_name[64];
    uint32_t map_crc;

    if (!stat || stat_len < 16) {
        return 0;
    }

    if (stat_len < 13 || stat[13] == 0 || stat[13] > 0x7Fu) {
        src_len = Inject_DecodeStatString(stat, stat_len, raw, sizeof(raw));
        src = raw;
    }
    if (src_len < 14) {
        return 0;
    }

    path_end = path_start;
    while (path_end < src_len && src[path_end] != 0) {
        path_end++;
    }
    if (path_end >= src_len || path_end == path_start ||
        path_end - path_start >= (int)sizeof(map_path)) {
        return 0;
    }
    memcpy(map_path, src + path_start, (size_t)(path_end - path_start));
    map_path[path_end - path_start] = 0;
    if (strstr(map_path, ".w3") == NULL && strstr(map_path, ".W3") == NULL) {
        return 0;
    }

    host_start = path_end + 1;
    host_end = host_start;
    while (host_end < src_len && src[host_end] != 0) {
        host_end++;
    }
    host_name[0] = '\0';
    if (host_end < src_len && host_end > host_start &&
        host_end - host_start < (int)sizeof(host_name)) {
        memcpy(host_name, src + host_start, (size_t)(host_end - host_start));
        host_name[host_end - host_start] = 0;
    }

    map_crc = *(const uint32_t*)(src + 9);
    sha_start = host_end + 1;
    if (sha_start < src_len && src[sha_start] == 0) {
        sha_start++;
    }

    if (sha_start + 20 <= src_len) {
        Broadcast_SetMapCheckData(map_path, map_crc, src + sha_start);
    } else {
        Broadcast_SetMapCheckData(map_path, map_crc, NULL);
    }
    if (host_name[0]) {
        Broadcast_SetHostPlayerName(host_name);
        if (!g_broadcast.game_name[0]) {
            Broadcast_SetGameName(host_name);
        }
    }

    HotJoin_Log("Inject: Storm statstring parsed reason=%s map='%s' host='%s' crc=0x%08lX sha1=%s raw_len=%d",
                reason ? reason : "-",
                map_path,
                host_name,
                (unsigned long)map_crc,
                (sha_start + 20 <= src_len) ? "yes" : "no",
                src_len);
    return 1;
}

static void Inject_FormatAsciiPreview(const uint8_t* data,
                                      int data_len,
                                      char* out,
                                      int out_size) {
    int limit;

    if (!out || out_size <= 0) {
        return;
    }
    out[0] = 0;
    if (!data || data_len <= 0) {
        return;
    }

    limit = data_len;
    if (limit > out_size - 1) {
        limit = out_size - 1;
    }
    if (limit > 64) {
        limit = 64;
    }

    for (int i = 0; i < limit; i++) {
        uint8_t c = data[i];
        out[i] = (c >= 32 && c < 127) ? (char)c : '.';
    }
    out[limit] = 0;
}

int Inject_RefreshBroadcastInfoFromStorm(const char* reason) {
    uint8_t statbuf[2048];
    DWORD written = 0;
    int parsed = 0;
    int any_gameinfo = 0;

    if (!g_inject.initialized || !g_inject.storm.GetGameInfo) {
        HotJoin_Log("Inject: Storm gameinfo unavailable reason=%s initialized=%d api=%d",
                    reason ? reason : "-",
                    g_inject.initialized ? 1 : 0,
                    g_inject.storm.GetGameInfo ? 1 : 0);
        Inject_ApplyDiscoveryFallback(reason);
        return 0;
    }

    if (Diag_EnableStormProbe()) {
        for (int type = 0; type <= 15; type++) {
            BOOL ok;
            int type_parsed = 0;
            char preview[80];

            memset(statbuf, 0, sizeof(statbuf));
            written = 0;
            ok = g_inject.storm.GetGameInfo(type, statbuf, sizeof(statbuf), &written);

            if (ok && written > 0 && written <= sizeof(statbuf)) {
                any_gameinfo = 1;
                type_parsed = Inject_ParseStormStatString(statbuf, (int)written, reason);
                if (type_parsed) {
                    parsed = 1;
                }
                Inject_FormatAsciiPreview(statbuf, (int)written,
                                          preview, sizeof(preview));
                HotJoin_Log("Inject: SNetGetGameInfo type=%d reason=%s ok=1 written=%lu parsed=%d first=%02X %02X %02X %02X %02X %02X %02X %02X ascii='%s'",
                            type,
                            reason ? reason : "-",
                            (unsigned long)written,
                            type_parsed,
                            statbuf[0], statbuf[1], statbuf[2], statbuf[3],
                            statbuf[4], statbuf[5], statbuf[6], statbuf[7],
                            preview);
                if (type_parsed) {
                    break;
                }
            } else {
                HotJoin_Log("Inject: SNetGetGameInfo type=%d reason=%s ok=%d written=%lu",
                            type,
                            reason ? reason : "-",
                            ok ? 1 : 0,
                            (unsigned long)written);
            }
        }

        if (!any_gameinfo) {
            HotJoin_Log("Inject: SNetGetGameInfo probe found no non-empty buffers reason=%s",
                        reason ? reason : "-");
        }

        if (g_inject.storm.GetPlayerName && !g_broadcast.host_player_name[0]) {
            char name[64];
            for (int pid = 0; pid < 16; pid++) {
                BOOL ok;

                memset(name, 0, sizeof(name));
                ok = g_inject.storm.GetPlayerName(pid, name, sizeof(name));
                HotJoin_Log("Inject: SNetGetPlayerName pid=%d ok=%d name='%s'",
                            pid, ok ? 1 : 0, ok ? name : "");
                if (ok && name[0]) {
                    Broadcast_SetHostPlayerName(name);
                    if (!g_broadcast.game_name[0]) {
                        Broadcast_SetGameName(name);
                    }
                    break;
                }
            }
        }
    } else {
        HotJoin_Log("Inject: Storm discovery probe disabled reason=%s",
                    reason ? reason : "-");
    }

    if (Diag_EnableMemoryProbe() && !g_broadcast.host_player_name[0]) {
        char name[64];
        memset(name, 0, sizeof(name));
        if (Inject_ReadHostPlayerNameFromGame(name, sizeof(name), reason) &&
            name[0]) {
            Broadcast_SetHostPlayerName(name);
            if (!g_broadcast.game_name[0]) {
                Broadcast_SetGameName(name);
            }
            HotJoin_Log("Inject: host player name from game memory '%s'",
                        name);
        }
    } else if (!Diag_EnableMemoryProbe()) {
        HotJoin_Log("Inject: host-name memory probe disabled reason=%s",
                    reason ? reason : "-");
    }

    if (!parsed) {
        Inject_ApplyDiscoveryFallback(reason);
    }

    return parsed;
}

static BOOL Inject_GetMapFileInfo(const char* map_path,
                                  uint32_t* map_size,
                                  uint32_t* file_crc) {
    char exe_path[MAX_PATH];
    char full_path[MAX_PATH * 2];
    DWORD attrs;
    HANDLE file;
    LARGE_INTEGER size;
    uint8_t buf[4096];
    DWORD read = 0;
    uint32_t crc = 0;

    if (map_size) *map_size = 0;
    if (file_crc) *file_crc = 0;

    if (!map_path || !map_path[0]) return FALSE;
    if (!GetModuleFileNameA(NULL, exe_path, sizeof(exe_path))) return FALSE;

    char* last_slash = strrchr(exe_path, '\\');
    if (!last_slash) return FALSE;
    last_slash[1] = 0;

    snprintf(full_path, sizeof(full_path), "%s%s", exe_path, map_path);
    attrs = GetFileAttributesA(full_path);
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        return FALSE;
    }

    file = CreateFileA(full_path, GENERIC_READ, FILE_SHARE_READ, NULL,
                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;

    if (!GetFileSizeEx(file, &size)) {
        CloseHandle(file);
        return FALSE;
    }
    if (size.QuadPart > 0xFFFFFFFFu) {
        CloseHandle(file);
        return FALSE;
    }

    while (ReadFile(file, buf, sizeof(buf), &read, NULL) && read > 0) {
        crc = Inject_Crc32Update(crc, buf, read);
    }

    CloseHandle(file);

    if (map_size) *map_size = (uint32_t)size.QuadPart;
    if (file_crc) *file_crc = crc;
    HotJoin_Log("Inject_GetMapFileInfo: '%s' size=%u file_crc=0x%08X",
                full_path, map_size ? *map_size : 0, crc);
    return TRUE;
}

static BOOL Inject_LoadMapData(InjectContext* ctx) {
    char exe_path[MAX_PATH];
    char full_path[MAX_PATH * 2];
    HANDLE file;
    LARGE_INTEGER size;
    DWORD read_total = 0;

    if (ctx->map_data && ctx->map_data_size > 0) {
        return TRUE;
    }
    if (!ctx->map_path[0]) return FALSE;
    if (!GetModuleFileNameA(NULL, exe_path, sizeof(exe_path))) return FALSE;

    char* last_slash = strrchr(exe_path, '\\');
    if (!last_slash) return FALSE;
    last_slash[1] = 0;

    snprintf(full_path, sizeof(full_path), "%s%s", exe_path, ctx->map_path);

    file = CreateFileA(full_path, GENERIC_READ, FILE_SHARE_READ, NULL,
                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        HotJoin_Log("Inject_LoadMapData: open failed path='%s' err=%lu",
                    full_path, GetLastError());
        return FALSE;
    }

    if (!GetFileSizeEx(file, &size) ||
        size.QuadPart <= 0 || size.QuadPart > 0xFFFFFFFFu) {
        CloseHandle(file);
        return FALSE;
    }

    ctx->map_data = (uint8_t*)malloc((size_t)size.QuadPart);
    if (!ctx->map_data) {
        CloseHandle(file);
        return FALSE;
    }

    while (read_total < (DWORD)size.QuadPart) {
        DWORD got = 0;
        DWORD want = (DWORD)size.QuadPart - read_total;
        if (want > 65536) want = 65536;

        if (!ReadFile(file, ctx->map_data + read_total, want, &got, NULL) || got == 0) {
            free(ctx->map_data);
            ctx->map_data = NULL;
            CloseHandle(file);
            return FALSE;
        }
        read_total += got;
    }

    CloseHandle(file);
    ctx->map_data_size = read_total;
    HotJoin_Log("Inject_LoadMapData: loaded '%s' (%u bytes)",
                full_path, ctx->map_data_size);
    return TRUE;
}

static BOOL Inject_HasSyncBarrierPlayer(void) {
    if (!g_inject.initialized) {
        return FALSE;
    }

    for (int i = 0; i < g_inject.inject_count; i++) {
        InjectContext* ctx = &g_inject.players[i];
        if (ctx->game_socket != INVALID_SOCKET &&
            ctx->join_state == INJECT_JOIN_SYNC_BARRIER) {
            return TRUE;
        }
    }

    return FALSE;
}

void Inject_RecordReplayTurn(uint16_t interval_ms,
                             const uint8_t* action_blocks,
                             uint16_t action_blocks_len) {
    HotJoinReplayTurn* turn;
    uint32_t seq;
    uint32_t slot;
    uint32_t window_start;
    uint32_t window_next;
    uint32_t replay_count;
    uint32_t dropped;
    uint32_t dropped_large;
    int block_count = 0;
    uint8_t first_pid = 0;
    uint8_t first_opcode = 0;
    uint16_t first_action_len = 0;
    uint16_t trailing_bytes = 0;
    BOOL should_log;

    if (!g_inject.initialized) {
        return;
    }
    if (action_blocks_len > HOTJOIN_REPLAY_BLOCK_MAX_BYTES) {
        Inject_LockReplay();
        g_inject.replay_dropped_large_turns++;
        dropped_large = g_inject.replay_dropped_large_turns;
        Inject_UnlockReplay();
        HotJoin_Log("Replay: drop large turn interval=%u action_blocks=%u dropped_large=%lu",
                    interval_ms,
                    action_blocks_len,
                    (unsigned long)dropped_large);
        return;
    }
    if (action_blocks_len > 0 && !action_blocks) {
        return;
    }

    // Match Inject_ForwardAuthoritativeTurn: drop 1 ms internal NetRouter
    // flush turns emitted right after an injected late-player command so
    // subsequent joiners do not replay them either.
    if (action_blocks_len == 0 && interval_ms < 20) {
        HotJoin_Log("Replay: suppressed empty authoritative turn interval=%u",
                    interval_ms);
        return;
    }

    if (action_blocks_len == 0 && Inject_HasSyncBarrierPlayer()) {
        DWORD now = GetTickCount();
        g_suppressed_barrier_empty_replay++;
        if (g_last_barrier_replay_log_tick == 0 ||
            now - g_last_barrier_replay_log_tick >= 5000) {
            uint32_t start_seq = 0;
            uint32_t next_seq = 0;
            uint32_t count = 0;
            uint32_t dropped_empty = g_suppressed_barrier_empty_replay;

            Inject_GetReplayWindow(&start_seq, &next_seq, &count, NULL, NULL);
            g_last_barrier_replay_log_tick = now;
            g_suppressed_barrier_empty_replay = 0;
            HotJoin_Log("Replay: sync barrier ignored empty host turns count=%lu last_interval=%u window=%lu..%lu replay_count=%lu",
                        (unsigned long)dropped_empty,
                        interval_ms,
                        (unsigned long)start_seq,
                        (unsigned long)next_seq,
                        (unsigned long)count);
        }
        return;
    }

    Inject_DescribeActionBlocks(action_blocks, action_blocks_len,
                                &block_count, &first_pid, &first_opcode,
                                &first_action_len, &trailing_bytes);

    Inject_LockReplay();
    seq = g_inject.replay_next_seq++;
    slot = seq % HOTJOIN_REPLAY_MAX_TURNS;
    turn = &g_inject.replay_turns[slot];
    turn->seq = seq;
    turn->interval_ms = interval_ms;
    turn->action_blocks_len = action_blocks_len;
    if (action_blocks_len > 0) {
        memcpy(turn->action_blocks, action_blocks, action_blocks_len);
    }

    if (g_inject.replay_count < HOTJOIN_REPLAY_MAX_TURNS) {
        g_inject.replay_count++;
    } else {
        g_inject.replay_start_seq++;
        g_inject.replay_dropped_turns++;
    }

    window_start = g_inject.replay_start_seq;
    window_next = g_inject.replay_next_seq;
    replay_count = g_inject.replay_count;
    dropped = g_inject.replay_dropped_turns;
    dropped_large = g_inject.replay_dropped_large_turns;
    Inject_UnlockReplay();

    should_log = action_blocks_len > 0 ||
                 seq < 8 ||
                 (seq % 512u) == 0 ||
                 (dropped && (dropped % 256u) == 1u);
    if (should_log) {
        HotJoin_Log("Replay: recorded seq=%lu interval=%u block_bytes=%u blocks=%d first=%u/0x%02X len=%u tail=%u window=%lu..%lu count=%lu dropped=%lu large=%lu",
                    (unsigned long)seq,
                    interval_ms,
                    action_blocks_len,
                    block_count,
                    first_pid,
                    first_opcode,
                    first_action_len,
                    trailing_bytes,
                    (unsigned long)window_start,
                    (unsigned long)window_next,
                    (unsigned long)replay_count,
                    (unsigned long)dropped,
                    (unsigned long)dropped_large);
    }
}

int Inject_ForwardAuthoritativeTurn(const uint8_t* turn_pkt,
                                    uint16_t turn_len) {
    uint16_t interval_ms;
    const uint8_t* action_blocks;
    uint16_t action_blocks_len;
    int block_count = 0;
    uint8_t first_pid = 0;
    uint8_t first_opcode = 0;
    uint16_t first_action_len = 0;
    uint16_t trailing_bytes = 0;
    int forwarded = 0;
    DWORD now;
    BOOL should_log_empty = FALSE;

    if (!g_inject.initialized || !turn_pkt || turn_len < 6 ||
        turn_pkt[0] != W3GS_HEADER ||
        (turn_pkt[1] != W3GS_INCOMING_ACTION &&
         turn_pkt[1] != W3GS_INCOMING_ACTION2)) {
        return 0;
    }
    if (!Diag_EnableTurnBridge()) {
        return 0;
    }

    interval_ms = *(const uint16_t*)(turn_pkt + 4);
    action_blocks = turn_len > 8 ? turn_pkt + 8 : NULL;
    action_blocks_len = turn_len > 8 ? (uint16_t)(turn_len - 8) : 0;

    // NetRouter can emit a zero-action flush turn with an interval of 1 ms
    // immediately after an injected late-player command. It is an internal
    // host bookkeeping packet, not a real lockstep turn. In the failing trace
    // it was followed by the late client closing the join socket, after which
    // the next ordinary empty turn reported WSAECONNABORTED.
    // Keep normal 100-110 ms empty turns on the wire.
    if (action_blocks_len == 0 && interval_ms < 20) {
        HotJoin_Log("Inject: suppressed empty authoritative turn interval=%u for late clients",
                    interval_ms);
        return 0;
    }

    Inject_DescribeActionBlocks(action_blocks, action_blocks_len,
                                &block_count, &first_pid, &first_opcode,
                                &first_action_len, &trailing_bytes);

    now = GetTickCount();
    for (int i = 0; i < g_inject.inject_count; i++) {
        InjectContext* ctx = &g_inject.players[i];

        if (ctx->game_socket == INVALID_SOCKET ||
            ctx->join_state == INJECT_JOIN_FAILED ||
            !(ctx->join_state == INJECT_JOIN_ACTIVE || ctx->is_active)) {
            continue;
        }

        if (ctx->active_warmup_pending) {
            DWORD warmup_age = now - ctx->state_tick;

            if (action_blocks_len == 0 &&
                warmup_age >= HOTJOIN_ACTIVE_WARMUP_EMPTY_DELAY_MS) {
                if (Inject_SendAll(ctx->game_socket, turn_pkt, turn_len,
                                   "WARMUP_DIRECT_INCOMING_ACTION(empty)")) {
                    forwarded++;
                    if (now - g_last_warmup_empty_log_tick >= 5000) {
                        HotJoin_Log("Inject: warmup forwarded empty host turn pid=%d age=%lu interval=%u suppressed_empty=%lu; waiting client keepalive/action",
                                    ctx->assigned_pid,
                                    (unsigned long)warmup_age,
                                    interval_ms,
                                    (unsigned long)g_suppressed_warmup_empty);
                        g_last_warmup_empty_log_tick = now;
                        g_suppressed_warmup_empty = 0;
                    } else {
                        g_suppressed_warmup_empty++;
                    }
                } else {
                    Inject_SetState(ctx, INJECT_JOIN_FAILED);
                }
            }
            continue;
        }

        if (Inject_SendAll(ctx->game_socket, turn_pkt, turn_len,
                           action_blocks_len ?
                               "DIRECT_INCOMING_ACTION(actions)" :
                               "DIRECT_INCOMING_ACTION(empty)")) {
            forwarded++;
        } else {
            Inject_SetState(ctx, INJECT_JOIN_FAILED);
        }
    }

    if (action_blocks_len == 0) {
        if (forwarded > 0 &&
            now - g_last_direct_forward_empty_log_tick >= 5000) {
            should_log_empty = TRUE;
        }
        if (!should_log_empty) {
            g_suppressed_direct_forward_empty++;
            return forwarded;
        }
        g_last_direct_forward_empty_log_tick = now;
    }

    if (forwarded > 0 && (action_blocks_len > 0 || should_log_empty)) {
        HotJoin_Log("Inject: direct forwarded turn clients=%d pkt_len=%u interval=%u block_bytes=%u blocks=%d first=%u/0x%02X len=%u tail=%u suppressed_empty=%lu",
                    forwarded,
                    turn_len,
                    interval_ms,
                    action_blocks_len,
                    block_count,
                    first_pid,
                    first_opcode,
                    first_action_len,
                    trailing_bytes,
                    (unsigned long)g_suppressed_direct_forward_empty);
        if (action_blocks_len == 0) {
            g_suppressed_direct_forward_empty = 0;
        }
    }

    return forwarded;
}

typedef struct {
    const char* name;
    uint32_t xoro;
    uint8_t sha1[20];
} InjectMapCheckVariant;

static const InjectMapCheckVariant g_mapcheck_variants[] = {
    {
        "patch_common+patch_blizzard",
        0x63153B82u,
        {
            0xF9, 0x49, 0x20, 0x97, 0xBA, 0xFD, 0x66, 0xD2,
            0x81, 0x56, 0x9B, 0x5D, 0x99, 0x1A, 0x57, 0xB9,
            0x46, 0x8D, 0x50, 0x70
        }
    },
    {
        "captured_old",
        0x3C48478Au,
        {
            0x46, 0xEE, 0x4C, 0xBD, 0x0E, 0xD3, 0x9F, 0x8A,
            0x54, 0x8E, 0xC1, 0xE1, 0x20, 0x3B, 0x0C, 0x1C,
            0xF0, 0x04, 0xAF, 0x59
        }
    },
    {
        "war3x_common+war3x_blizzard",
        0x34CE700Cu,
        {
            0x21, 0x63, 0x41, 0x9C, 0x81, 0xA3, 0xD0, 0x3F,
            0x67, 0x7A, 0x26, 0xB3, 0x8A, 0x25, 0x10, 0xF1,
            0xE1, 0x02, 0x3B, 0xC1
        }
    },
    {
        "war3_common+war3_blizzard",
        0x50D40867u,
        {
            0x4B, 0x25, 0x93, 0x9A, 0x84, 0xD0, 0xD9, 0xAC,
            0x5A, 0xAD, 0xEA, 0xEB, 0x5B, 0x4A, 0x3E, 0x3B,
            0xF1, 0x85, 0x2C, 0x5E
        }
    },
    {
        "war3x_common+war3_blizzard",
        0x96A430A8u,
        {
            0xBE, 0x5F, 0xE8, 0x58, 0x3E, 0x18, 0x94, 0x62,
            0x2D, 0x25, 0x75, 0xD4, 0xB3, 0x39, 0x55, 0xA1,
            0x48, 0x19, 0xD2, 0xDD
        }
    },
    {
        "war3_common+war3x_blizzard",
        0xF2BE48C3u,
        {
            0x03, 0xC0, 0xAE, 0x07, 0xF6, 0xE1, 0x8E, 0xE5,
            0x48, 0x17, 0xFC, 0xD0, 0x5C, 0x2A, 0xFC, 0xE5,
            0x49, 0xB9, 0x53, 0xCC
        }
    }
};

static int Inject_MapCheckVariantCount(void) {
    return (int)(sizeof(g_mapcheck_variants) / sizeof(g_mapcheck_variants[0]));
}

static const InjectMapCheckVariant* Inject_GetMapCheckVariant(int variant_index) {
    int count = Inject_MapCheckVariantCount();
    if (variant_index < 0 || variant_index >= count) {
        variant_index = 0;
    }
    return &g_mapcheck_variants[variant_index];
}

static BOOL Inject_HasBroadcastSha1(void) {
    for (int i = 0; i < 5; i++) {
        if (g_broadcast.map_sha1[i] != 0) {
            return TRUE;
        }
    }
    return FALSE;
}

static BOOL Inject_ReadWar3LocalUserName(char* out_name, size_t out_size) {
    HKEY key;
    DWORD type = 0;
    DWORD bytes;

    if (!out_name || out_size == 0 || out_size > 1024) {
        return FALSE;
    }
    out_name[0] = 0;
    if (RegOpenKeyExA(HKEY_CURRENT_USER,
                      "Software\\Blizzard Entertainment\\Warcraft III\\String",
                      0, KEY_READ, &key) != ERROR_SUCCESS) {
        return FALSE;
    }

    bytes = (DWORD)out_size;
    if (RegQueryValueExA(key, "userlocal", NULL, &type,
                         (LPBYTE)out_name, &bytes) != ERROR_SUCCESS) {
        RegCloseKey(key);
        out_name[0] = 0;
        return FALSE;
    }
    RegCloseKey(key);

    out_name[out_size - 1] = 0;
    return (type == REG_SZ || type == REG_EXPAND_SZ) && out_name[0] != 0;
}

static void Inject_DeriveGameNameFromPath(const char* map_path,
                                          char* out_name,
                                          size_t out_size) {
    const char* base;
    const char* dot;
    size_t len;

    if (!out_name || out_size == 0) {
        return;
    }
    out_name[0] = 0;
    if (!map_path || !map_path[0]) {
        return;
    }

    base = strrchr(map_path, '\\');
    if (!base) {
        base = strrchr(map_path, '/');
    }
    base = base ? base + 1 : map_path;

    dot = strrchr(base, '.');
    len = dot && dot > base ? (size_t)(dot - base) : strlen(base);
    if (len >= out_size) {
        len = out_size - 1;
    }
    memcpy(out_name, base, len);
    out_name[len] = 0;
}

static BOOL Inject_ApplyDiscoveryFallback(const char* reason) {
#if HOTJOIN_DISCOVERY_FILE_FALLBACK
    static const char* candidates[] = {
        "Maps\\hot\\HotJoinTest.w3x",
        "Maps\\download\\HotJoinTest~15.w3x",
        "Maps\\download\\HotJon.w3x"
    };
    char selected_path[260];
    char host_name[64];
    char game_name[128];
    uint32_t map_size = 0;
    uint32_t file_crc = 0;
    const InjectMapCheckVariant* variant = Inject_GetMapCheckVariant(0);

    selected_path[0] = 0;
    if (g_broadcast.map_path[0] &&
        Inject_GetMapFileInfo(g_broadcast.map_path, &map_size, &file_crc)) {
        Inject_CopyString(selected_path, sizeof(selected_path),
                          g_broadcast.map_path);
    } else {
        for (int i = 0;
             i < (int)(sizeof(candidates) / sizeof(candidates[0])); i++) {
            if (Inject_GetMapFileInfo(candidates[i], &map_size, &file_crc)) {
                Inject_CopyString(selected_path, sizeof(selected_path),
                                  candidates[i]);
                break;
            }
        }
    }

    if (!selected_path[0]) {
        HotJoin_Log("Inject: discovery fallback failed reason=%s no known map file",
                    reason ? reason : "-");
        return FALSE;
    }

    if (!g_broadcast.map_path[0] || !Inject_HasBroadcastSha1()) {
        Broadcast_SetMapInfo(selected_path, map_size, file_crc);
        Broadcast_SetMapCheckData(selected_path, variant->xoro, variant->sha1);
    }

    host_name[0] = 0;
    if (!g_broadcast.host_player_name[0]) {
        if (!Inject_ReadWar3LocalUserName(host_name, sizeof(host_name))) {
            Inject_CopyString(host_name, sizeof(host_name), "Host");
        }
        Broadcast_SetHostPlayerName(host_name);
    } else {
        Inject_CopyString(host_name, sizeof(host_name),
                          g_broadcast.host_player_name);
    }

    game_name[0] = 0;
    if (!g_broadcast.game_name[0]) {
        Inject_DeriveGameNameFromPath(selected_path,
                                      game_name, sizeof(game_name));
        if (!game_name[0]) {
            Inject_CopyString(game_name, sizeof(game_name), "HotJoin");
        }
        Broadcast_SetGameName(game_name);
    } else {
        Inject_CopyString(game_name, sizeof(game_name),
                          g_broadcast.game_name);
    }

    HotJoin_Log("Inject: discovery fallback applied reason=%s map='%s' size=%lu file_crc=0x%08lX xoro=0x%08lX sha1_variant='%s' host='%s' game='%s'",
                reason ? reason : "-",
                selected_path,
                (unsigned long)map_size,
                (unsigned long)file_crc,
                (unsigned long)variant->xoro,
                variant->name,
                host_name,
                game_name);
    return TRUE;
#else
    HotJoin_Log("Inject: discovery fallback disabled reason=%s",
                reason ? reason : "-");
    return FALSE;
#endif
}

static BOOL Inject_GetMapCheckInfo(char* map_path, int map_path_size,
                                   uint32_t* map_size,
                                   uint32_t* file_crc,
                                   uint32_t* map_xoro,
                                   uint32_t map_sha1[5],
                                   int variant_index,
                                   const char** variant_name) {
    const InjectMapCheckVariant* variant = Inject_GetMapCheckVariant(variant_index);
    int have_sha1 = 0;

    if (variant_name) {
        *variant_name = variant->name;
    }
    memset(map_sha1, 0, 20);

    if (!g_broadcast.map_path[0]) {
        HotJoin_Log("Inject_GetMapCheckInfo: no captured map path; stop handshake");
        return FALSE;
    }
    Inject_CopyString(map_path, map_path_size, g_broadcast.map_path);

    *map_size = g_broadcast.map_size;
    *file_crc = 0;
    if (!Inject_GetMapFileInfo(map_path, map_size, file_crc)) {
        HotJoin_Log("Inject_GetMapCheckInfo: file lookup failed for '%s'", map_path);
        return FALSE;
    }
    if (*map_size == 0) {
        HotJoin_Log("Inject_GetMapCheckInfo: map size is zero for '%s'; stop handshake",
                    map_path);
        return FALSE;
    }

    *map_xoro = g_broadcast.map_crc ? g_broadcast.map_crc : variant->xoro;

    for (int i = 0; i < 5; i++) {
        if (g_broadcast.map_sha1[i] != 0) {
            have_sha1 = 1;
            break;
        }
    }

    if (have_sha1) {
        memcpy(map_sha1, g_broadcast.map_sha1, 20);
    } else {
        memcpy(map_sha1, variant->sha1, sizeof(variant->sha1));
    }

    return TRUE;
}

static BOOL Inject_SendMapCheck(InjectContext* ctx) {
    uint8_t buf[512];
    char map_path[260];
    uint32_t map_size;
    uint32_t file_crc;
    uint32_t map_xoro;
    uint32_t map_sha1[5];
    const char* variant_name = "-";

    if (!Inject_GetMapCheckInfo(map_path, sizeof(map_path),
                                &map_size, &file_crc, &map_xoro, map_sha1,
                                ctx->mapcheck_variant, &variant_name)) {
        HotJoin_Log("Inject_SendMapCheck: no real map info; stop handshake");
        return FALSE;
    }

    int pkt_len = Packets_BuildMapCheck(buf, sizeof(buf),
                                        map_path, map_size, file_crc, map_xoro, map_sha1);
    if (pkt_len <= 0) {
        HotJoin_Log("Inject_SendMapCheck: build failed path='%s'", map_path);
        return FALSE;
    }

    if (!Inject_SendAll(ctx->game_socket, buf, pkt_len, "MAPCHECK")) {
        return FALSE;
    }

    HotJoin_Log("Inject_SendMapCheck: pid=%d variant=%d/%d '%s' path='%s' size=%u file_crc=0x%08X xoro=0x%08X len=%d",
                ctx->assigned_pid,
                ctx->mapcheck_variant + 1,
                Inject_MapCheckVariantCount(),
                variant_name,
                map_path, map_size, file_crc, map_xoro, pkt_len);
    Inject_LogHexDump("Inject_SendMapCheck: MAPCHECK raw", buf, pkt_len);
    Inject_CopyString(ctx->map_path, sizeof(ctx->map_path), map_path);
    ctx->expected_map_size = map_size;
    ctx->expected_map_info = file_crc;
    ctx->expected_map_crc = map_xoro;
    return TRUE;
}

static BOOL Inject_SendStartDownload(InjectContext* ctx) {
    uint8_t buf[32];
    int pkt_len = Packets_BuildStartDownload(buf, sizeof(buf), 1);

    if (pkt_len <= 0) return FALSE;
    if (!Inject_SendAll(ctx->game_socket, buf, pkt_len, "STARTDOWNLOAD")) {
        return FALSE;
    }

    HotJoin_Log("Inject_SendStartDownload: pid=%d", ctx->assigned_pid);
    return TRUE;
}

static BOOL Inject_SendMapParts(InjectContext* ctx) {
    uint8_t buf[1600];
    uint32_t limit;
    uint32_t remaining;
    uint32_t chunk_len;
    uint32_t crc;
    int pkt_len;
    DWORD now = GetTickCount();
    const uint32_t chunk_size = 1442u;
    // Sliding window of outstanding (unacked) parts and a per-call batch cap.
    // The old window=1 / 1-part-per-50ms throttle capped throughput at ~28.8
    // KB/s, which against the 120s download deadline made any map larger than
    // ~3.4 MB impossible. window 16 * batch 8 raises the ceiling well past
    // normal custom-map sizes while staying bounded.
    const uint32_t max_ahead_parts = 16u;
    const int max_parts_per_call = 8;
    const DWORD min_part_interval_ms = 50;
    int sent_parts = 0;

    if (!Inject_LoadMapData(ctx)) {
        HotJoin_Log("Inject_SendMapParts: pid=%d cannot load map data",
                    ctx->assigned_pid);
        return FALSE;
    }

    if (ctx->last_map_ack > ctx->map_data_size) {
        ctx->last_map_ack = ctx->map_data_size;
    }

    if (ctx->last_map_sent >= ctx->map_data_size) {
        return TRUE;
    }

    if (ctx->last_map_part_tick != 0 &&
        now - ctx->last_map_part_tick < min_part_interval_ms) {
        return TRUE;
    }

    limit = ctx->last_map_ack + chunk_size * max_ahead_parts;
    if (limit < ctx->last_map_ack || limit > ctx->map_data_size) {
        limit = ctx->map_data_size;
    }

    while (ctx->last_map_sent < limit && sent_parts < max_parts_per_call) {
        remaining = ctx->map_data_size - ctx->last_map_sent;
        chunk_len = remaining > chunk_size ? chunk_size : remaining;
        crc = Inject_Crc32Update(0, ctx->map_data + ctx->last_map_sent, chunk_len);
        pkt_len = Packets_BuildMapPart(
            buf, sizeof(buf),
            1, ctx->assigned_pid,
            ctx->last_map_sent,
            ctx->map_data, ctx->map_data_size,
            crc
        );

        if (pkt_len <= 0) return FALSE;
        if (!Inject_SendAll(ctx->game_socket, buf, pkt_len, "MAPPART")) {
            return FALSE;
        }

        ctx->last_map_sent += chunk_size;
        if (ctx->last_map_sent > ctx->map_data_size) {
            ctx->last_map_sent = ctx->map_data_size;
        }
        ctx->last_map_part_tick = now;
        sent_parts++;
    }

    if (sent_parts > 0) {
        HotJoin_Log("Inject_SendMapParts: pid=%d sent_parts=%d sent=%u/%u ack=%u",
                    ctx->assigned_pid, sent_parts, ctx->last_map_sent,
                    ctx->map_data_size, ctx->last_map_ack);
    }
    return TRUE;
}

static BOOL Inject_BeginMapDownload(InjectContext* ctx, uint32_t client_map_size) {
    ctx->is_downloading = TRUE;
    ctx->last_map_ack = client_map_size;
    ctx->last_map_sent = client_map_size;
    ctx->last_map_part_tick = 0;

    HotJoin_Log("Inject_BeginMapDownload: pid=%d client_size=%u expected=%u",
                ctx->assigned_pid, client_map_size, ctx->expected_map_size);

    if (!Inject_SendStartDownload(ctx)) return FALSE;
    Inject_SetState(ctx, INJECT_JOIN_DOWNLOADING);
    if (!Inject_SendMapParts(ctx)) return FALSE;
    return TRUE;
}

static BOOL Inject_HandleDownloadProgress(InjectContext* ctx, uint32_t ack) {
    if (ack > ctx->last_map_ack) {
        ctx->last_map_ack = ack;
        // Forward progress: refresh the state clock so the DOWNLOADING timeout
        // (now - state_tick > 120000) behaves as an INACTIVITY timer, not an
        // absolute wall-clock deadline that kills a healthy, slow transfer.
        ctx->state_tick = GetTickCount();
    }

    if (ctx->expected_map_size != 0 && ctx->last_map_ack >= ctx->expected_map_size) {
        ctx->is_downloading = FALSE;
        HotJoin_Log("Inject: pid=%d map data ack complete; waiting final MAPSIZE",
                    ctx->assigned_pid);
        Inject_SetState(ctx, INJECT_JOIN_WAIT_FINAL_MAPSIZE);
        return TRUE;
    }

    if (!Inject_SendMapParts(ctx)) {
        Inject_SetState(ctx, INJECT_JOIN_FAILED);
        return FALSE;
    }

    return TRUE;
}

static BOOL Inject_MarkReadyLobby(InjectContext* ctx, const char* reason, BOOL map_verified) {
    ctx->map_verified = map_verified;
    if (ctx->assigned_slot < g_inject.num_slots) {
        g_inject.slots[ctx->assigned_slot].download_status = map_verified ? 100 : 255;
    }

    if (map_verified && !Inject_SendSlotInfo(ctx, reason)) {
        Inject_SetState(ctx, INJECT_JOIN_FAILED);
        return FALSE;
    }

    ctx->is_loading = FALSE;
    HotJoin_Log("Inject: pid=%d is ready in lobby after %s; map_verified=%d",
                ctx->assigned_pid, reason ? reason : "-", map_verified ? 1 : 0);
    Inject_SetState(ctx, INJECT_JOIN_READY_LOBBY);
    if (map_verified && Inject_IsHostGameStarted()) {
        if (!ctx->w3z_checkpoint_requested) {
            ctx->w3z_checkpoint_requested = TRUE;
            ctx->w3z_checkpoint_req_tick = GetTickCount();
            StormHook_RequestW3zCheckpoint();
            HotJoin_Log("Inject: pid=%d requested on-demand .w3z checkpoint on READY_LOBBY",
                        ctx->assigned_pid);
        }
        if (Diag_AutoHotstartEnabled()) {
            HotJoin_Log("Inject: pid=%d host already in game; auto-hotstart armed after %d ms lobby settle",
                        ctx->assigned_pid, HOTJOIN_AUTO_HOTSTART_DELAY_MS);
        } else {
            HotJoin_Log("Inject: pid=%d host already in game; auto-hotstart disabled by diagnostic mode '%s'",
                        ctx->assigned_pid, Diag_ModeName());
        }
    }
    return TRUE;
}

static BOOL Inject_ProceedToLoading(InjectContext* ctx, const char* reason) {
    if (!g_late_storm_hooks_installed && !g_late_storm_hooks_attempted) {
        g_late_storm_hooks_attempted = TRUE;
        if (StormHook_Install()) {
            g_late_storm_hooks_installed = TRUE;
            HotJoin_Log("Inject_ProceedToLoading: StormHook installed for hotstart/loading");
        } else {
            HotJoin_Log("Inject_ProceedToLoading: WARNING StormHook install failed");
        }
    }

    if (ctx->assigned_slot < g_inject.num_slots) {
        g_inject.slots[ctx->assigned_slot].download_status = 100;
    }

    if (!Inject_SendSlotInfo(ctx, reason)) {
        Inject_SetState(ctx, INJECT_JOIN_FAILED);
        return FALSE;
    }
    if (!Inject_SendCountdown(ctx)) {
        Inject_SetState(ctx, INJECT_JOIN_FAILED);
        return FALSE;
    }
    // Do not send GAMELOADED_OTHERS immediately after countdown. In the
    // late-join path the host is already in game, but the joining client may
    // not have switched into its loading state yet. Queue this until the
    // client proves it reached loading by sending GAMELOADED_SELF.
    HotJoin_Log("Inject_ProceedToLoading: pid=%d waiting GAMELOADED_SELF before loaded markers",
                ctx->assigned_pid);
    Inject_SetState(ctx, INJECT_JOIN_WAIT_LOADED);
    return TRUE;
}

static void Inject_BuildZeroAddr(W3GSSockAddr* addr, uint32_t ip) {
    memset(addr, 0, sizeof(*addr));
    addr->sin_family = AF_INET;
    addr->sin_port = 0;
    addr->sin_addr = ip;
}

static BOOL Inject_SendHostPlayerInfo(InjectContext* ctx) {
    uint8_t buf[512];
    W3GSSockAddr external_addr;
    W3GSSockAddr internal_addr;
    const char* host_name = g_broadcast.host_player_name;
    int pkt_len;

    if (!host_name || !host_name[0]) {
        HotJoin_Log("Inject_SendHostPlayerInfo: no captured host player name; stop handshake");
        return FALSE;
    }

    // Keep this aligned with the earlier stable lobby path. Using the joining
    // client's IP here makes the remote client believe Host is itself, and it
    // can leave with PLAYERLEAVE_LOST after the map-check/download phase.
    Inject_BuildZeroAddr(&external_addr, 0);
    Inject_BuildZeroAddr(&internal_addr, 0);

    pkt_len = Packets_BuildPlayerInfo(
        buf, sizeof(buf), 2, 1, host_name, &external_addr, &internal_addr);
    if (pkt_len <= 0) {
        HotJoin_Log("Inject_SendHostPlayerInfo: build failed");
        return FALSE;
    }

    if (!Inject_SendAll(ctx->game_socket, buf, pkt_len, "PLAYERINFO(host)")) {
        return FALSE;
    }

    HotJoin_Log("Inject_SendHostPlayerInfo: sent host='%s' (%d bytes)", host_name, pkt_len);
    Inject_LogHexDump("Inject_SendHostPlayerInfo: PLAYERINFO raw", buf, pkt_len);
    return TRUE;
}

static BOOL Inject_SendSlotInfo(InjectContext* ctx, const char* reason) {
    uint8_t buf[512];
    int pkt_len = Packets_BuildSlotInfo(
        buf, sizeof(buf),
        g_inject.slots, g_inject.num_slots,
        g_inject.random_seed, g_inject.slot_layout,
        g_inject.num_player_slots
    );

    if (pkt_len <= 0) {
        HotJoin_Log("Inject_SendSlotInfo: build failed");
        return FALSE;
    }

    if (!Inject_SendAll(ctx->game_socket, buf, pkt_len, "SLOTINFO")) {
        return FALSE;
    }

    HotJoin_Log("Inject_SendSlotInfo: pid=%d reason=%s len=%d seed=0x%08lX slots=%d players=%u",
                ctx->assigned_pid, reason ? reason : "-", pkt_len,
                (unsigned long)g_inject.random_seed,
                g_inject.num_slots,
                (unsigned)g_inject.num_player_slots);
    Inject_LogHexDump("Inject_SendSlotInfo: SLOTINFO raw", buf, pkt_len);
    return TRUE;
}

static BOOL Inject_SendCountdown(InjectContext* ctx) {
    uint8_t countdown_start[4] = { W3GS_HEADER, W3GS_COUNTDOWN_START, 0x04, 0x00 };
    uint8_t countdown_end[4] = { W3GS_HEADER, W3GS_COUNTDOWN_END, 0x04, 0x00 };

    if (!Inject_SendAll(ctx->game_socket, countdown_start, sizeof(countdown_start), "COUNTDOWN_START"))
        return FALSE;
    if (!Inject_SendAll(ctx->game_socket, countdown_end, sizeof(countdown_end), "COUNTDOWN_END"))
        return FALSE;

    HotJoin_Log("Inject_SendCountdown: pid=%d", ctx->assigned_pid);
    return TRUE;
}

static BOOL Inject_SendPlayerLoaded(InjectContext* ctx, uint8_t player_id, const char* reason) {
    uint8_t loaded_pkt[5] = {
        W3GS_HEADER, W3GS_PLAYERLOADED, 0x05, 0x00, player_id
    };

    if (!Inject_SendAll(ctx->game_socket, loaded_pkt, sizeof(loaded_pkt), "PLAYERLOADED")) {
        return FALSE;
    }

    HotJoin_Log("Inject_SendPlayerLoaded: pid=%d loaded_pid=%u reason=%s",
                ctx->assigned_pid, player_id, reason ? reason : "-");
    return TRUE;
}

static BOOL Inject_SendLoadedForEveryone(InjectContext* ctx) {
    if (!Inject_SendPlayerLoaded(ctx, 1, "after GAMELOADED_SELF host"))
        return FALSE;

    if (ctx->assigned_pid != 1) {
        if (!Inject_SendPlayerLoaded(ctx, ctx->assigned_pid,
                                     "after GAMELOADED_SELF self"))
            return FALSE;
    }

    HotJoin_Log("Inject_SendLoadedForEveryone: pid=%d sent loaded markers for host/self",
                ctx->assigned_pid);
    return TRUE;
}

static BOOL Inject_ReleaseSyncBarrier(InjectContext* ctx, const char* reason) {
    uint32_t replay_start = 0;
    uint32_t replay_next = 0;
    uint32_t replay_count = 0;
    uint32_t replay_dropped = 0;
    uint32_t replay_large = 0;
    DWORD now;

    if (!ctx) {
        return FALSE;
    }

    now = GetTickCount();
    Inject_GetReplayWindow(&replay_start, &replay_next,
                           &replay_count, &replay_dropped,
                           &replay_large);
    HotJoin_Log("Inject: pid=%d sync barrier release reason=%s age=%lu live_seq=%lu window_start=%lu count=%lu dropped=%lu large=%lu",
                ctx->assigned_pid,
                reason ? reason : "-",
                (unsigned long)(now - ctx->state_tick),
                (unsigned long)replay_next,
                (unsigned long)replay_start,
                (unsigned long)replay_count,
                (unsigned long)replay_dropped,
                (unsigned long)replay_large);

    if (!Inject_SendLoadedForEveryone(ctx)) {
#if HOTJOIN_USE_CNETDATA_WAIT_PLAYER
        GameNet_SetWaitingPlayer(ctx->assigned_pid, FALSE,
                                 ctx->player_name,
                                 "sync barrier release send-loaded failed");
#endif
        return FALSE;
    }

#if HOTJOIN_USE_CNETDATA_WAIT_PLAYER
    GameNet_SetWaitingPlayer(ctx->assigned_pid, FALSE,
                             ctx->player_name,
                             reason ? reason : "sync barrier release");
#else
    HotJoin_Log("Inject: pid=%d sync barrier release without CNetData wait_player reason=%s",
                ctx->assigned_pid,
                reason ? reason : "-");
#endif
    Inject_BeginReplayCatchup(ctx);
    return TRUE;
}

static int Inject_RecvAvailable(InjectContext* ctx, uint8_t* buf, int bufsize) {
    u_long available = 0;
    int received;

    if (ctx->game_socket == INVALID_SOCKET) return -1;
    if (ioctlsocket(ctx->game_socket, FIONREAD, &available) != 0) {
        HotJoin_Log("Inject_RecvAvailable: FIONREAD failed err=%d", WSAGetLastError());
        return -1;
    }
    if (available == 0) {
        fd_set readfds;
        struct timeval tv;
        char peek;

        FD_ZERO(&readfds);
        FD_SET(ctx->game_socket, &readfds);
        tv.tv_sec = 0;
        tv.tv_usec = 0;

        if (select(0, &readfds, NULL, NULL, &tv) > 0 &&
            FD_ISSET(ctx->game_socket, &readfds)) {
            received = recv(ctx->game_socket, &peek, 1, MSG_PEEK);
            if (received == 0) {
                HotJoin_Log("Inject_RecvAvailable: pid=%d socket closed by client",
                            ctx->assigned_pid);
                return -1;
            }
            if (received < 0) {
                int err = WSAGetLastError();
                if (err != WSAEWOULDBLOCK) {
                    HotJoin_Log("Inject_RecvAvailable: pid=%d peek failed err=%d",
                                ctx->assigned_pid, err);
                    return -1;
                }
            }
        }

        return 0;
    }

    received = recv(ctx->game_socket, (char*)buf,
                    (int)(available < (u_long)bufsize ? available : (u_long)bufsize), 0);
    if (received <= 0) {
        HotJoin_Log("Inject_RecvAvailable: recv=%d err=%d", received, WSAGetLastError());
        return -1;
    }

    return received;
}

static BOOL Inject_ParseChatMessage(const uint8_t* pkt, int pkt_len,
                                    char* out, int out_size) {
    int pos = 4;
    int msg_len = 0;

    if (!pkt || !out || out_size <= 0) return FALSE;
    out[0] = 0;
    if (pkt_len < 8) return FALSE;

    uint8_t targets = pkt[pos++];
    if (targets == 0 || targets > 16) return FALSE;
    if (pos + targets + 2 > pkt_len) return FALSE;

    pos += targets; // ToPIDs
    pos++;          // FromPID
    uint8_t flag = pkt[pos++];

    if (flag == 0x20) {
        if (pos + 4 > pkt_len) return FALSE;
        pos += 4; // ExtraFlags
    } else if (flag != 0x10) {
        return FALSE;
    }

    while (pos + msg_len < pkt_len &&
           pkt[pos + msg_len] != 0 &&
           msg_len + 1 < out_size) {
        out[msg_len] = (char)pkt[pos + msg_len];
        msg_len++;
    }
    out[msg_len] = 0;
    return msg_len > 0;
}

static BOOL Inject_IsStartCommand(const char* message) {
    while (message && *message == ' ') {
        message++;
    }
    return message &&
           (_stricmp(message, "-hotstart") == 0 ||
            _stricmp(message, "!hotstart") == 0 ||
            _stricmp(message, ".hotstart") == 0);
}

static BOOL Inject_IsDownloadCommand(const char* message) {
    while (message && *message == ' ') {
        message++;
    }
    return message &&
           (_stricmp(message, "-hotdl") == 0 ||
            _stricmp(message, "!hotdl") == 0 ||
            _stricmp(message, ".hotdl") == 0 ||
            _stricmp(message, "-hotdownload") == 0);
}

static BOOL Inject_QueueActionBlock(InjectContext* ctx,
                                    uint8_t player_id,
                                    const uint8_t* action_data,
                                    uint16_t action_len,
                                    const char* source) {
    uint16_t block_len;
    uint16_t pos;
    uint16_t queued_bytes;
    uint32_t queued_actions;
    uint32_t dropped_actions;

    if (!ctx || !action_data || action_len == 0) {
        return TRUE;
    }

    block_len = (uint16_t)(1 + 2 + action_len);

    Inject_LockActions();
    if (block_len > sizeof(ctx->pending_action_blocks) ||
        ctx->pending_action_blocks_len + block_len > sizeof(ctx->pending_action_blocks)) {
        ctx->dropped_action_count++;
        queued_bytes = ctx->pending_action_blocks_len;
        dropped_actions = ctx->dropped_action_count;
        Inject_UnlockActions();
        HotJoin_Log("Inject: pid=%d action queue full source=%s player=%u opcode=0x%02X dropped action_len=%u queued=%u dropped=%u",
                    ctx->assigned_pid, source ? source : "?",
                    player_id, action_data[0], action_len,
                    queued_bytes,
                    dropped_actions);
        return TRUE;
    }

    pos = ctx->pending_action_blocks_len;
    ctx->pending_action_blocks[pos++] = player_id;
    *(uint16_t*)(ctx->pending_action_blocks + pos) = action_len;
    pos += 2;
    memcpy(ctx->pending_action_blocks + pos, action_data, action_len);
    pos += action_len;

    ctx->pending_action_blocks_len = pos;
    ctx->pending_action_count++;
    queued_bytes = ctx->pending_action_blocks_len;
    queued_actions = ctx->pending_action_count;
    Inject_UnlockActions();

    HotJoin_Log("Inject: queued action target_pid=%d source=%s player=%u opcode=0x%02X action_len=%u queued_bytes=%u queued_actions=%u",
                ctx->assigned_pid, source ? source : "?",
                player_id, action_data[0], action_len,
                queued_bytes,
                queued_actions);
    return TRUE;
}

static void Inject_CacheSelectionAction(uint8_t player_id,
                                        const uint8_t* action_data,
                                        uint16_t action_len) {
    HotJoinClientTurnAction* cached;
    DWORD tick;

    if (!g_inject.initialized || !action_data || action_len == 0 ||
        action_len > HOTJOIN_CLIENT_TURN_MAX_BYTES ||
        player_id == 0 || player_id > 12) {
        return;
    }
    if (action_data[0] != 0x16u) {
        return;
    }

    tick = GetTickCount();
    Inject_LockSelection();
    cached = &g_inject.cached_selection[player_id];
    cached->player_id = player_id;
    cached->action_len = action_len;
    memcpy(cached->action_data, action_data, action_len);
    g_inject.cached_selection_tick[player_id] = tick;
    Inject_UnlockSelection();

    HotJoin_Log("Inject: cached selection player=%u action_len=%u",
                player_id, action_len);
}

static int Inject_ReplayCachedSelection(InjectContext* ctx,
                                        uint8_t player_id,
                                        const char* source) {
    HotJoinClientTurnAction cached_copy;
    DWORD cached_tick = 0;
    DWORD age_ms;

    if (!ctx || player_id == 0 || player_id > 12) {
        return 0;
    }

    memset(&cached_copy, 0, sizeof(cached_copy));
    Inject_LockSelection();
    cached_copy = g_inject.cached_selection[player_id];
    cached_tick = g_inject.cached_selection_tick[player_id];
    Inject_UnlockSelection();

    if (cached_copy.action_len == 0 ||
        cached_copy.action_len > HOTJOIN_CLIENT_TURN_MAX_BYTES) {
        HotJoin_Log("Inject: no cached selection to replay target_pid=%u player=%u",
                    ctx->assigned_pid, player_id);
        return 0;
    }

    age_ms = GetTickCount() - cached_tick;
    if (!Inject_QueueActionBlock(ctx, player_id,
                                 cached_copy.action_data,
                                 cached_copy.action_len,
                                 source ? source : "selection-replay")) {
        return 0;
    }

    HotJoin_Log("Inject: replayed cached selection target_pid=%u player=%u action_len=%u age_ms=%lu",
                ctx->assigned_pid,
                player_id,
                cached_copy.action_len,
                (unsigned long)age_ms);
    return 1;
}

static BOOL Inject_ActivateAfterCatchup(InjectContext* ctx);
static void Inject_ReleaseActiveWarmup(InjectContext* ctx, const char* reason);

static void Inject_BeginReplayCatchup(InjectContext* ctx) {
    uint32_t start_seq;
    uint32_t next_seq;
    uint32_t count;
    uint32_t dropped;
    uint32_t dropped_large;

    if (!ctx) {
        return;
    }

    Inject_GetReplayWindow(&start_seq, &next_seq, &count, &dropped, &dropped_large);

    if (ctx->w3z_checkpoint_seq > 0 &&
        ctx->w3z_checkpoint_seq >= start_seq &&
        ctx->w3z_checkpoint_seq <= next_seq) {
        HotJoin_Log("Replay: pid=%u using .w3z checkpoint tail start_seq=%lu (was %lu, live=%lu, tail=%lu turns)",
                    ctx->assigned_pid,
                    (unsigned long)ctx->w3z_checkpoint_seq,
                    (unsigned long)start_seq,
                    (unsigned long)next_seq,
                    (unsigned long)(next_seq - ctx->w3z_checkpoint_seq));
        start_seq = ctx->w3z_checkpoint_seq;
    }

    ctx->replay_started_seq = start_seq;
    ctx->replay_next_seq = start_seq;
    ctx->replay_target_seq = next_seq;
    ctx->replay_sent_turns = 0;
    ctx->replay_sent_action_turns = 0;
    ctx->replay_tick = 0;
    ctx->is_loading = FALSE;
    ctx->is_active = FALSE;

    if (!Diag_EnableReplayCatchup()) {
        ctx->replay_started_seq = next_seq;
        ctx->replay_next_seq = next_seq;
        ctx->replay_target_seq = next_seq;
        HotJoin_Log("Replay: pid=%u catchup disabled by config; activating immediately at live_seq=%lu window=%lu..%lu count=%lu dropped=%lu large=%lu",
                    ctx->assigned_pid,
                    (unsigned long)next_seq,
                    (unsigned long)start_seq,
                    (unsigned long)next_seq,
                    (unsigned long)count,
                    (unsigned long)dropped,
                    (unsigned long)dropped_large);
        Inject_SetState(ctx, INJECT_JOIN_CATCHUP);
        if (!Inject_ActivateAfterCatchup(ctx)) {
            Inject_SetState(ctx, INJECT_JOIN_FAILED);
        }
        return;
    }

    if (Diag_EnableWaitBarrier()) {
        ctx->wait_barrier_set = GameNet_SetWaitingPlayer(
            ctx->assigned_pid, TRUE, ctx->player_name,
            "live-edge replay catchup enter") ? TRUE : FALSE;
    } else {
        ctx->wait_barrier_set = FALSE;
        HotJoin_Log("Replay: pid=%u live-edge catchup without wait barrier",
                    ctx->assigned_pid);
    }

    HotJoin_Log("Replay: pid=%u %s catchup begin window=%lu..%lu initial_target=%lu span=%lu count=%lu dropped=%lu large=%lu interval=%u seed=%lu slots=%d layout=%u player_slots=%u wait_barrier=%d activate_lag=%u burst=%u",
                ctx->assigned_pid,
                Diag_EnableReplayRealtime() ? "realtime-bounded" : "live-edge",
                (unsigned long)start_seq,
                (unsigned long)next_seq,
                (unsigned long)ctx->replay_target_seq,
                (unsigned long)(next_seq - start_seq),
                (unsigned long)count,
                (unsigned long)dropped,
                (unsigned long)dropped_large,
                g_inject.turn_interval_ms,
                (unsigned long)g_inject.random_seed,
                g_inject.num_slots,
                g_inject.slot_layout,
                g_inject.num_player_slots,
                ctx->wait_barrier_set ? 1 : 0,
                (unsigned)HOTJOIN_REPLAY_ACTIVATE_LAG_TURNS,
                (unsigned)HOTJOIN_REPLAY_SEND_BURST);
    if (count == 0 || start_seq == next_seq) {
        HotJoin_Log("Replay: pid=%u catchup has empty history; will activate after loaded packets",
                    ctx->assigned_pid);
    }
    Inject_SetState(ctx, INJECT_JOIN_CATCHUP);
}

static void Inject_RegisterLatePlayerIfNeeded(InjectContext* ctx,
                                              const char* reason);

static uint32_t Inject_CalcActionCRC32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
        }
    }
    return ~crc;
}

static void Inject_EmitSyncedJoinEvent(InjectContext* ctx) {
    /* Queue a genuine local CNetCommandSyncStoreInteger (0x6B) via Game.dll+0x441550
       on the host's own client stack. This produces a 100% native 0x6B action
       attributed to host pid=1 that BOTH host and joiner accept and unpack on
       the exact same game turn. */
    typedef void (__fastcall *QueueSyncInt_t)(const char* cache_name,
                                              const char* mission_key,
                                              const char* key_str,
                                              const void* val_obj);
    uint32_t fake_val_obj[8];
    uint32_t slot;

    if (!ctx || !g_gamedll) return;
    slot = (uint32_t)ctx->assigned_player_slot;
    memset(fake_val_obj, 0, sizeof(fake_val_obj));
    fake_val_obj[6] = slot; /* sub_6F441550 reads *(DWORD*)(a2 + 24) */

    const char* pname = (ctx->player_name[0] != '\0') ? ctx->player_name : "Player";
    QueueSyncInt_t queue_sync = (QueueSyncInt_t)((uintptr_t)g_gamedll + 0x441550);
    queue_sync("HotJoin", "join", pname, fake_val_obj);
    HotJoin_Log("Inject: queued native host SyncStoredInteger(0x6B) for joiner_pid=%d slot=%lu name='%s'",
                ctx->assigned_pid, (unsigned long)slot, pname);
}

static BOOL Inject_ActivateAfterCatchup(InjectContext* ctx) {
    uint32_t live_seq = 0;
    uint16_t pending_bytes = 0;
    uint32_t pending_actions = 0;
    DWORD now;

    if (!ctx) {
        return FALSE;
    }

    now = GetTickCount();
    Inject_GetReplayWindow(NULL, &live_seq, NULL, NULL, NULL);

    if (ctx->wait_barrier_set) {
        GameNet_SetWaitingPlayer(ctx->assigned_pid, FALSE,
                                 ctx->player_name,
                                 "live-edge replay catchup complete");
        ctx->wait_barrier_set = FALSE;
    }

    Inject_LockActions();
    pending_bytes = ctx->pending_action_blocks_len;
    pending_actions = ctx->pending_action_count;
    Inject_UnlockActions();

    ctx->is_loading = FALSE;
    ctx->is_active = TRUE;
    ctx->late_player_registered = FALSE;
    ctx->last_action_tick = now;
    if (ctx->replay_sent_turns > 0) {
        // Client already consumed replay turns up to live_seq; deferring live
        // turns here drops authoritative host turns (including 0x16 selections
        // and empty turns) across the CATCHUP -> ACTIVE seam.
        ctx->active_warmup_pending = FALSE;
        Inject_SetState(ctx, INJECT_JOIN_ACTIVE);
        Inject_RegisterLatePlayerIfNeeded(ctx, "replay-catchup-complete");
        Inject_EmitSyncedJoinEvent(ctx);
        HotJoin_Log("Inject: pid=%d live turns enabled immediately after catchup (sent_turns=%lu)",
                    ctx->assigned_pid,
                    (unsigned long)ctx->replay_sent_turns);
    } else {
        HotJoin_Log("Inject: pid=%d transport-only ACTIVE until client keepalive/action; GameNet registration deferred",
                    ctx->assigned_pid);
        ctx->active_warmup_pending = TRUE;
        HotJoin_Log("Inject: pid=%d active warmup pending client keepalive/action; live turns deferred",
                    ctx->assigned_pid);
        Inject_SetState(ctx, INJECT_JOIN_ACTIVE);
    }
    Inject_ReplayCachedSelection(ctx, 1, "host-selection-replay");
    HotJoin_Log("Replay: pid=%u catchup complete sent_turns=%lu action_turns=%lu live_seq=%lu replay_next=%lu started_seq=%lu pending_before_selection=%u/%lu",
                ctx->assigned_pid,
                (unsigned long)ctx->replay_sent_turns,
                (unsigned long)ctx->replay_sent_action_turns,
                (unsigned long)live_seq,
                (unsigned long)ctx->replay_next_seq,
                (unsigned long)ctx->replay_started_seq,
                pending_bytes,
                (unsigned long)pending_actions);
    HotJoin_Log("Inject: player '%s' (pid=%d) reached ACTIVE",
                ctx->player_name, ctx->assigned_pid);
    HotJoin_Log("Inject: pid=%d empty turn clock started interval=%ums",
                ctx->assigned_pid, g_inject.turn_interval_ms);
    return TRUE;
}

static void Inject_RegisterLatePlayerIfNeeded(InjectContext* ctx,
                                              const char* reason) {
    if (!ctx || ctx->late_player_registered) {
        return;
    }
    if (!Diag_EnableTurnBridge()) {
        ctx->late_player_registered = TRUE;
        HotJoin_Log("Inject: pid=%d skipped GameNet_RegisterLatePlayer because diagnostic mode '%s' disables active sync after %s",
                    ctx->assigned_pid,
                    Diag_ModeName(),
                    reason ? reason : "client-live");
        return;
    }

#if HOTJOIN_REGISTER_LATE_PLAYER
    if (GameNet_RegisterLatePlayer(ctx->assigned_pid,
                                   ctx->team,
                                   ctx->color,
                                   ctx->race,
                                   ctx->player_name)) {
        ctx->late_player_registered = TRUE;
        HotJoin_Log("Inject: pid=%d GameNet_RegisterLatePlayer after %s",
                    ctx->assigned_pid,
                    reason ? reason : "client-live");
    } else {
        HotJoin_Log("Inject: pid=%d GameNet_RegisterLatePlayer failed after %s",
                    ctx->assigned_pid,
                    reason ? reason : "client-live");
    }
#else
    ctx->late_player_registered = TRUE;
    HotJoin_Log("Inject: pid=%d transport-only ACTIVE; skipped GameNet_RegisterLatePlayer after %s",
                ctx->assigned_pid,
                reason ? reason : "client-live");
#endif
}

static BOOL Inject_SendPostLoadWarmupTurn(InjectContext* ctx, DWORD now) {
    uint8_t turn_pkt[16];
    int pkt_len;

    if (!ctx || ctx->game_socket == INVALID_SOCKET) {
        return FALSE;
    }

    if (ctx->last_action_tick != 0 &&
        now - ctx->last_action_tick < HOTJOIN_POST_LOAD_WARMUP_INTERVAL_MS) {
        return TRUE;
    }

    pkt_len = Packets_BuildIncomingAction(
        turn_pkt, sizeof(turn_pkt),
        HOTJOIN_POST_LOAD_WARMUP_INTERVAL_MS,
        NULL, 0);
    if (pkt_len <= 0 ||
        !Inject_SendAll(ctx->game_socket, turn_pkt, pkt_len,
                        "WARMUP_INCOMING_ACTION(empty)")) {
        return FALSE;
    }

    ctx->last_action_tick = now;
    HotJoin_Log("Replay: pid=%u post-load warmup empty turn interval=%u age=%lu",
                ctx->assigned_pid,
                HOTJOIN_POST_LOAD_WARMUP_INTERVAL_MS,
                (unsigned long)(now - ctx->state_tick));
    return TRUE;
}

static BOOL Inject_SendReplayCatchup(InjectContext* ctx) {
    uint32_t target_seq;
    uint32_t window_start;
    uint32_t window_next;
    uint32_t replay_count;
    uint32_t dropped;
    uint32_t dropped_large;
    int sent = 0;
    int sent_actions = 0;
    DWORD now = GetTickCount();
    BOOL realtime_replay;
    uint16_t replay_pace_ms;
    int burst_limit;

    if (!ctx || ctx->game_socket == INVALID_SOCKET) {
        return FALSE;
    }

#if HOTJOIN_REPLAY_POST_LOAD_SETTLE_MS > 0
    if (now - ctx->state_tick < HOTJOIN_REPLAY_POST_LOAD_SETTLE_MS) {
        if (ctx->replay_tick == 0) {
            ctx->replay_tick = now;
            HotJoin_Log("Replay: pid=%u post-load settle %u ms before catchup",
                        ctx->assigned_pid,
                        HOTJOIN_REPLAY_POST_LOAD_SETTLE_MS);
        }
        if (!Inject_SendPostLoadWarmupTurn(ctx, now)) {
            return FALSE;
        }
        return TRUE;
    }
#endif

    realtime_replay = Diag_EnableReplayRealtime() ? TRUE : FALSE;
    replay_pace_ms = realtime_replay ?
        (g_inject.turn_interval_ms ? g_inject.turn_interval_ms : 100) :
        HOTJOIN_REPLAY_SEND_INTERVAL_MS;
    burst_limit = realtime_replay ? 1 : HOTJOIN_REPLAY_SEND_BURST;

    if (ctx->replay_tick != 0 &&
        now - ctx->replay_tick < replay_pace_ms) {
        return TRUE;
    }
    ctx->replay_tick = now;

    Inject_GetReplayWindow(&window_start, &window_next, &replay_count,
                           &dropped, &dropped_large);

    if (!Diag_EnableReplayCatchup()) {
        HotJoin_Log("Replay: pid=%u post-load settle complete; skipping config-disabled catchup to current live_seq=%lu window=%lu..%lu count=%lu dropped=%lu large=%lu",
                    ctx->assigned_pid,
                    (unsigned long)window_next,
                    (unsigned long)window_start,
                    (unsigned long)window_next,
                    (unsigned long)replay_count,
                    (unsigned long)dropped,
                    (unsigned long)dropped_large);
        ctx->replay_next_seq = window_next;
        return Inject_ActivateAfterCatchup(ctx);
    }

    if (ctx->replay_next_seq < window_start) {
        HotJoin_Log("Replay: pid=%u cannot catch up, history truncated next=%lu window=%lu..%lu count=%lu dropped=%lu large=%lu",
                    ctx->assigned_pid,
                    (unsigned long)ctx->replay_next_seq,
                    (unsigned long)window_start,
                    (unsigned long)window_next,
                    (unsigned long)replay_count,
                    (unsigned long)dropped,
                    (unsigned long)dropped_large);
        return FALSE;
    }

    if (ctx->replay_target_seq == 0 ||
        ctx->replay_target_seq < ctx->replay_started_seq) {
        ctx->replay_target_seq = window_next;
        HotJoin_Log("Replay: pid=%u repaired missing initial catchup target to current live_seq=%lu",
                    ctx->assigned_pid,
                    (unsigned long)ctx->replay_target_seq);
    }

    if (realtime_replay) {
        /*
         * Diagnostic mode for the "wall-clock time matters" hypothesis:
         * replay the pre-join history at approximately the host turn cadence
         * while the host is in wait_player. We intentionally do not chase the
         * wait-barrier empty turns produced after initial_target.
         */
        target_seq = ctx->replay_target_seq;
    } else {
        /*
         * Fast normal mode: chase the actual live edge. Skipping the tail that
         * appears while catchup is running leaves the late client behind.
         */
        target_seq = window_next;
    }

    while (ctx->replay_next_seq < target_seq &&
           sent < burst_limit) {
        uint8_t pkt[4 + 2 + 2 + HOTJOIN_REPLAY_BLOCK_MAX_BYTES];
        HotJoinReplayTurn turn;
        int pkt_len;

        memset(&turn, 0, sizeof(turn));
        if (!Inject_CopyReplayTurn(ctx->replay_next_seq, &turn,
                                   &window_start, &window_next, &dropped)) {
            HotJoin_Log("Replay: pid=%u missing turn seq=%lu window=%lu..%lu dropped=%lu",
                        ctx->assigned_pid,
                        (unsigned long)ctx->replay_next_seq,
                        (unsigned long)window_start,
                        (unsigned long)window_next,
                        (unsigned long)dropped);
            return FALSE;
        }

        pkt_len = Packets_BuildIncomingAction(
            pkt, sizeof(pkt), turn.interval_ms,
            turn.action_blocks_len ? turn.action_blocks : NULL,
            turn.action_blocks_len);
        if (pkt_len <= 0 ||
            !Inject_SendAll(ctx->game_socket, pkt, pkt_len,
                            turn.action_blocks_len ?
                                "REPLAY_INCOMING_ACTION(actions)" :
                                "REPLAY_INCOMING_ACTION(empty)")) {
            return FALSE;
        }

        if (turn.action_blocks_len > 0) {
            int block_count = 0;
            uint8_t first_pid = 0;
            uint8_t first_opcode = 0;
            uint16_t first_action_len = 0;
            uint16_t trailing_bytes = 0;

            Inject_DescribeActionBlocks(turn.action_blocks, turn.action_blocks_len,
                                        &block_count, &first_pid, &first_opcode,
                                        &first_action_len, &trailing_bytes);
            sent_actions++;
            ctx->replay_sent_action_turns++;
            HotJoin_Log("Replay: pid=%u sent action seq=%lu interval=%u block_bytes=%u blocks=%d first=%u/0x%02X len=%u tail=%u",
                        ctx->assigned_pid,
                        (unsigned long)turn.seq,
                        turn.interval_ms,
                        turn.action_blocks_len,
                        block_count,
                        first_pid,
                        first_opcode,
                        first_action_len,
                        trailing_bytes);
        }
        ctx->replay_next_seq++;
        ctx->replay_sent_turns++;
        sent++;
    }

    Inject_GetReplayWindow(&window_start, &window_next, &replay_count,
                           &dropped, &dropped_large);
    if (sent > 0 &&
        (sent_actions > 0 ||
         (realtime_replay &&
          (ctx->replay_sent_turns <= 8u ||
           (ctx->replay_sent_turns % 32u) == 0u ||
           ctx->replay_next_seq >= target_seq)) ||
         (!realtime_replay &&
          (ctx->replay_sent_turns <= (uint32_t)HOTJOIN_REPLAY_SEND_BURST * 4u ||
           (ctx->replay_sent_turns % 512u) < (uint32_t)sent)))) {
        uint32_t live_lag = window_next >= ctx->replay_next_seq ?
            window_next - ctx->replay_next_seq : 0;
        uint32_t initial_lag = ctx->replay_target_seq >= ctx->replay_next_seq ?
            ctx->replay_target_seq - ctx->replay_next_seq : 0;
        HotJoin_Log("Replay: pid=%u %s catchup progress next=%lu initial_target=%lu current=%lu initial_lag=%lu live_lag=%lu burst=%d/%d pace=%u sent_total=%lu action_total=%lu",
                    ctx->assigned_pid,
                    realtime_replay ? "realtime-bounded" : "live-edge",
                    (unsigned long)ctx->replay_next_seq,
                    (unsigned long)ctx->replay_target_seq,
                    (unsigned long)window_next,
                    (unsigned long)initial_lag,
                    (unsigned long)live_lag,
                    sent,
                    sent_actions,
                    (unsigned)replay_pace_ms,
                    (unsigned long)ctx->replay_sent_turns,
                    (unsigned long)ctx->replay_sent_action_turns);
    }

    if (ctx->replay_next_seq >= ctx->replay_target_seq) {
        uint32_t live_lag = window_next >= ctx->replay_next_seq ?
            window_next - ctx->replay_next_seq : 0;
        if (realtime_replay) {
            HotJoin_Log("Replay: pid=%u realtime-bounded caught up next=%lu initial_target=%lu current=%lu skipped_wait_tail=%lu pace=%u",
                        ctx->assigned_pid,
                        (unsigned long)ctx->replay_next_seq,
                        (unsigned long)ctx->replay_target_seq,
                        (unsigned long)window_next,
                        (unsigned long)live_lag,
                        (unsigned)replay_pace_ms);
            return Inject_ActivateAfterCatchup(ctx);
        }
        if (live_lag <= HOTJOIN_REPLAY_ACTIVATE_LAG_TURNS) {
            HotJoin_Log("Replay: pid=%u live-edge caught up next=%lu current=%lu live_lag=%lu activate_lag=%u",
                        ctx->assigned_pid,
                        (unsigned long)ctx->replay_next_seq,
                        (unsigned long)window_next,
                        (unsigned long)live_lag,
                        (unsigned)HOTJOIN_REPLAY_ACTIVATE_LAG_TURNS);
            return Inject_ActivateAfterCatchup(ctx);
        }
        if (sent == 0) {
            HotJoin_Log("Replay: pid=%u waiting for live edge next=%lu current=%lu live_lag=%lu activate_lag=%u",
                        ctx->assigned_pid,
                        (unsigned long)ctx->replay_next_seq,
                        (unsigned long)window_next,
                        (unsigned long)live_lag,
                        (unsigned)HOTJOIN_REPLAY_ACTIVATE_LAG_TURNS);
        }
    }

    return TRUE;
}

static void Inject_QueueClientTurn(uint8_t player_id,
                                   const uint8_t* action_data,
                                   uint16_t action_len) {
    HotJoinClientTurnAction* item;
    uint16_t queued_count;
    uint32_t dropped_count;

    if (!action_data || action_len == 0) {
        return;
    }

    if (action_len > HOTJOIN_CLIENT_TURN_MAX_BYTES) {
        Inject_LockClientTurns();
        g_inject.client_turn_dropped++;
        dropped_count = g_inject.client_turn_dropped;
        Inject_UnlockClientTurns();
        HotJoin_Log("Inject: drop client turn pid=%u action_len=%u too large dropped=%u",
                    player_id, action_len, dropped_count);
        return;
    }

    Inject_LockClientTurns();
    if (g_inject.client_turn_count >= HOTJOIN_CLIENT_TURN_QUEUE_SIZE) {
        g_inject.client_turn_dropped++;
        dropped_count = g_inject.client_turn_dropped;
        Inject_UnlockClientTurns();
        HotJoin_Log("Inject: drop client turn pid=%u action_len=%u queue full dropped=%u",
                    player_id, action_len, dropped_count);
        return;
    }

    item = &g_inject.client_turn_queue[g_inject.client_turn_tail];
    item->player_id = player_id;
    item->action_len = action_len;
    memcpy(item->action_data, action_data, action_len);

    g_inject.client_turn_tail =
        (uint16_t)((g_inject.client_turn_tail + 1) % HOTJOIN_CLIENT_TURN_QUEUE_SIZE);
    g_inject.client_turn_count++;
    queued_count = g_inject.client_turn_count;
    Inject_UnlockClientTurns();

    HotJoin_Log("Inject: queued client turn for Storm pid=%u action_len=%u queued=%u",
                player_id, action_len, queued_count);
}

static BOOL Inject_QueueOutgoingAction(InjectContext* ctx,
                                       const uint8_t* pkt,
                                       uint16_t pkt_len) {
    const uint16_t outgoing_header_len = 8;
    const uint16_t w3gs_header_len = 4;
    uint16_t action_len;
    int routed;

    if (pkt_len <= outgoing_header_len) {
        HotJoin_Log("Inject: pid=%d ignored empty OUTGOING_ACTION len=%u",
                    ctx->assigned_pid, pkt_len);
        return TRUE;
    }

    action_len = (uint16_t)(pkt_len - outgoing_header_len);

    if (!Diag_EnableTurnBridge()) {
        HotJoin_Log("Inject: pid=%d dropped OUTGOING_ACTION because diagnostic mode '%s' disables turn bridge action_len=%u opcode=0x%02X",
                    ctx->assigned_pid, Diag_ModeName(), action_len,
                    pkt[outgoing_header_len]);
        return TRUE;
    }

    if (ctx->join_state != INJECT_JOIN_ACTIVE && !ctx->is_active) {
        HotJoin_Log("Inject: pid=%d ignored OUTGOING_ACTION while state=%s; replay catchup not live yet action_len=%u opcode=0x%02X",
                    ctx->assigned_pid,
                    Inject_StateName(ctx->join_state),
                    action_len,
                    pkt[outgoing_header_len]);
        return TRUE;
    }

    Inject_ReleaseActiveWarmup(ctx, "OUTGOING_ACTION");

    // DESYNC DIAGNOSTIC (joiner-command timing skew). Root-cause analysis points
    // at the joiner's OWN command being injected into its local NetRouter on a
    // different game-time slot than the host sequences it on. Log the exact
    // wall-clock + first action opcode at injection time so we can diff it
    // against the host's mirrored INCOMING_ACTION echo (Hooked_NetConnectionSend)
    // for the same command. If inject-time and echo-time land on different turn
    // slots, the skew is confirmed.
    {
        uint8_t first_op = (pkt_len > w3gs_header_len)
            ? pkt[w3gs_header_len] : 0;
        HotJoin_Log("DESYNC-DIAG: pid=%d OUTGOING_ACTION inject t=%lu first_op=0x%02X "
                    "action_len=%u turn_interval_ms=%u",
                    ctx->assigned_pid, (unsigned long)GetTickCount(),
                    first_op, action_len, g_inject.turn_interval_ms);
    }

    // Feed the original client OUTGOING_ACTION payload into WC3's NetRouter.
    // The accepted router turn is mirrored back from Hooked_NetConnectionSend;
    // echoing it here would acknowledge a command before the host accepted it.
    routed = GameNet_InjectClientTurn(ctx->assigned_pid,
                                      pkt + w3gs_header_len,
                                      (uint16_t)(pkt_len - w3gs_header_len),
                                      g_inject.turn_interval_ms);
    HotJoin_Log("Inject: pid=%d routed client OUTGOING_ACTION via NetRouter result=%d action_len=%u payload_len=%u",
                ctx->assigned_pid, routed, action_len,
                (unsigned)(pkt_len - w3gs_header_len));
    return TRUE;
}

int Inject_QueueHostAction(const uint8_t* action_data, uint16_t action_len) {
    int queued = 0;

    if (!g_inject.initialized || !action_data || action_len == 0) {
        return 0;
    }

#if HOTJOIN_DIRECT_FORWARD_TURNS
    // Host actions are now forwarded as exact authoritative W3GS turns from
    // NetConnectionSend. Queueing raw SNetSendTurn payloads here would replay
    // the same command later with a synthetic interval.
    return 0;
#endif

    for (int i = 0; i < g_inject.inject_count; i++) {
        InjectContext* ctx = &g_inject.players[i];

        if (ctx->game_socket == INVALID_SOCKET ||
            ctx->join_state == INJECT_JOIN_FAILED ||
            !(ctx->join_state == INJECT_JOIN_ACTIVE || ctx->is_active)) {
            continue;
        }

        if (Inject_QueueActionBlock(ctx, 1, action_data, action_len, "host")) {
            queued++;
        }
    }

    return queued;
}

int Inject_QueueRouterAction(uint8_t player_id,
                             const uint8_t* action_data,
                             uint16_t action_len) {
    int queued = 0;

    if (!g_inject.initialized || !action_data || action_len == 0) {
        return 0;
    }

    Inject_CacheSelectionAction(player_id, action_data, action_len);

#if HOTJOIN_DIRECT_FORWARD_TURNS
    // The complete router turn is forwarded directly by
    // Inject_ForwardAuthoritativeTurn(). Keep this path for diagnostics and
    // cached selection only, not for delayed synthetic echo.
    for (int i = 0; i < g_inject.inject_count; i++) {
        InjectContext* ctx = &g_inject.players[i];

        if (ctx->game_socket == INVALID_SOCKET ||
            ctx->join_state == INJECT_JOIN_FAILED ||
            !(ctx->join_state == INJECT_JOIN_ACTIVE || ctx->is_active)) {
            continue;
        }
        queued++;
    }
    return queued;
#endif

    for (int i = 0; i < g_inject.inject_count; i++) {
        InjectContext* ctx = &g_inject.players[i];

        if (ctx->game_socket == INVALID_SOCKET ||
            ctx->join_state == INJECT_JOIN_FAILED ||
            !(ctx->join_state == INJECT_JOIN_ACTIVE || ctx->is_active)) {
            continue;
        }

        if (Inject_QueueActionBlock(ctx, player_id,
                                    action_data, action_len, "router")) {
            queued++;
        }
    }

    return queued;
}

int Inject_DequeueClientTurn(uint8_t* player_id,
                             uint8_t* out_action,
                             uint16_t out_cap,
                             uint16_t* out_len) {
    HotJoinClientTurnAction* item;
    uint8_t item_player_id;
    uint16_t item_action_len;
    uint16_t remaining;
    uint32_t dropped;

    if (!player_id || !out_action || !out_len || out_cap == 0) {
        return 0;
    }
    Inject_LockClientTurns();
    if (g_inject.client_turn_count == 0) {
        Inject_UnlockClientTurns();
        return 0;
    }

    item = &g_inject.client_turn_queue[g_inject.client_turn_head];
    if (item->action_len > out_cap) {
        item_player_id = item->player_id;
        item_action_len = item->action_len;
        g_inject.client_turn_head =
            (uint16_t)((g_inject.client_turn_head + 1) % HOTJOIN_CLIENT_TURN_QUEUE_SIZE);
        g_inject.client_turn_count--;
        g_inject.client_turn_dropped++;
        dropped = g_inject.client_turn_dropped;
        Inject_UnlockClientTurns();
        HotJoin_Log("Inject: drop queued client turn pid=%u len=%u cap=%u dropped=%u",
                    item_player_id, item_action_len, out_cap, dropped);
        return 0;
    }

    *player_id = item->player_id;
    *out_len = item->action_len;
    memcpy(out_action, item->action_data, item->action_len);

    g_inject.client_turn_head =
        (uint16_t)((g_inject.client_turn_head + 1) % HOTJOIN_CLIENT_TURN_QUEUE_SIZE);
    g_inject.client_turn_count--;
    remaining = g_inject.client_turn_count;
    item_player_id = *player_id;
    item_action_len = *out_len;
    Inject_UnlockClientTurns();

    HotJoin_Log("Inject: dequeued client turn for Storm pid=%u action_len=%u remaining=%u",
                item_player_id, item_action_len, remaining);
    return 1;
}

uint16_t Inject_ClientTurnQueueCount(void) {
    uint16_t count;

    Inject_LockClientTurns();
    count = g_inject.client_turn_count;
    Inject_UnlockClientTurns();
    return count;
}

static void Inject_ReleaseActiveWarmup(InjectContext* ctx, const char* reason) {
    DWORD now;

    if (!ctx || !ctx->active_warmup_pending) {
        return;
    }

    now = GetTickCount();
    ctx->active_warmup_pending = FALSE;
    ctx->last_action_tick = now;
    Inject_RegisterLatePlayerIfNeeded(ctx, reason);
    HotJoin_Log("Inject: pid=%d active warmup released by %s age=%lu; enabling live direct turns",
                ctx->assigned_pid,
                reason ? reason : "client",
                (unsigned long)(now - ctx->state_tick));
}

static BOOL Inject_HandleIncomingPacket(InjectContext* ctx,
                                        const uint8_t* pkt,
                                        uint16_t pkt_len) {
    uint8_t pkt_id = pkt[1];

    if (pkt_id != W3GS_OUTGOING_KEEPALIVE) {
        HotJoin_Log("Inject: pid=%d got %s/0x%02X len=%u state=%s",
                    ctx->assigned_pid, Inject_PacketName(pkt_id), pkt_id,
                    pkt_len, Inject_StateName(ctx->join_state));
        if (pkt_len <= 128) {
            Inject_LogHexDump("Inject: incoming raw", pkt, pkt_len);
        }
    }

    switch (pkt_id) {
    case W3GS_MAPSIZE:
        if (ctx->join_state == INJECT_JOIN_WAIT_MAPSIZE ||
            ctx->join_state == INJECT_JOIN_DOWNLOADING ||
            ctx->join_state == INJECT_JOIN_WAIT_FINAL_MAPSIZE) {
            uint8_t size_flag = 0;
            uint32_t client_map_size = 0;

            if (pkt_len >= 13) {
                size_flag = pkt[8];
                client_map_size = *(uint32_t*)(pkt + 9);
            }

            HotJoin_Log("Inject: pid=%d MAPSIZE flag=%u client_size=%u expected_size=%u",
                        ctx->assigned_pid, size_flag, client_map_size,
                        ctx->expected_map_size);

            if (pkt_len < 13) {
                Inject_SetState(ctx, INJECT_JOIN_FAILED);
                return FALSE;
            }

            if (size_flag == 1 &&
                ctx->expected_map_size != 0 &&
                client_map_size == ctx->expected_map_size) {
                return Inject_MarkReadyLobby(ctx, "map size verified", TRUE);
            }

            if ((ctx->join_state == INJECT_JOIN_DOWNLOADING ||
                 ctx->join_state == INJECT_JOIN_WAIT_FINAL_MAPSIZE) &&
                size_flag == 3) {
                HotJoin_Log("Inject: pid=%d download progress via MAPSIZE ack=%u/%u",
                            ctx->assigned_pid, client_map_size,
                            ctx->expected_map_size);
                return Inject_HandleDownloadProgress(ctx, client_map_size);
            }

            if (ctx->join_state == INJECT_JOIN_DOWNLOADING &&
                size_flag == 1 &&
                client_map_size == 0) {
                HotJoin_Log("Inject: pid=%d download phase MAPSIZE is still zero; continue",
                            ctx->assigned_pid);
                return Inject_SendMapParts(ctx);
            }

            if (ctx->join_state == INJECT_JOIN_WAIT_MAPSIZE &&
                size_flag == 1 &&
                client_map_size == 0) {
                HotJoin_Log("Inject: pid=%d MAPSIZE is zero; keep client in lobby for explicit start",
                            ctx->assigned_pid);
                return Inject_MarkReadyLobby(ctx, "zero map size dev path", FALSE);
            }

            HotJoin_Log("Inject: pid=%d MAPSIZE mismatch, stop handshake; countdown not sent",
                        ctx->assigned_pid);
            Inject_SetState(ctx, INJECT_JOIN_FAILED);
            return FALSE;
        }
        break;

    case W3GS_MAPPARTOK:
        if (ctx->join_state == INJECT_JOIN_DOWNLOADING) {
            uint32_t ack = 0;

            if (pkt_len >= 14) {
                ack = *(uint32_t*)(pkt + 10);
            }

            HotJoin_Log("Inject: pid=%d MAPPARTOK ack=%u expected=%u",
                        ctx->assigned_pid, ack, ctx->expected_map_size);

            if (ack > ctx->last_map_ack) {
                ctx->last_map_ack = ack;
            }

            return Inject_HandleDownloadProgress(ctx, ack);
        }
        break;

    case W3GS_MAPPARTNOTOK:
        HotJoin_Log("Inject: pid=%d got MAPPARTNOTOK", ctx->assigned_pid);
        if (ctx->join_state == INJECT_JOIN_DOWNLOADING) {
            ctx->last_map_sent = ctx->last_map_ack;
            ctx->last_map_part_tick = 0;
            if (!Inject_SendMapParts(ctx)) {
                Inject_SetState(ctx, INJECT_JOIN_FAILED);
                return FALSE;
            }
        }
        break;

    case W3GS_GAMELOADED_SELF:
        if (ctx->join_state == INJECT_JOIN_WAIT_LOADED ||
            ctx->join_state == INJECT_JOIN_COUNTDOWN_SENT) {
#if HOTJOIN_HOLD_FOR_SNAPSHOT_BARRIER
            uint32_t replay_start = 0;
            uint32_t replay_next = 0;
            uint32_t replay_count = 0;
            uint32_t replay_dropped = 0;
            uint32_t replay_large = 0;

            Inject_GetReplayWindow(&replay_start, &replay_next,
                                   &replay_count, &replay_dropped,
                                   &replay_large);
            ctx->is_loading = TRUE;
            ctx->is_active = FALSE;
            ctx->replay_tick = 0;
#if HOTJOIN_USE_CNETDATA_WAIT_PLAYER
            GameNet_SetWaitingPlayer(ctx->assigned_pid, TRUE,
                                     ctx->player_name, "sync barrier enter");
#else
            HotJoin_Log("Inject: pid=%d sync barrier diagnostic: CNetData wait_player disabled",
                        ctx->assigned_pid);
#endif
            HotJoin_Log("Inject: pid=%d reached GAMELOADED_SELF; holding at sync barrier up to %u ms before PLAYERLOADED release window=%lu..%lu count=%lu dropped=%lu large=%lu",
                        ctx->assigned_pid,
                        HOTJOIN_SYNC_BARRIER_RELEASE_MS,
                        (unsigned long)replay_start,
                        (unsigned long)replay_next,
                        (unsigned long)replay_count,
                        (unsigned long)replay_dropped,
                        (unsigned long)replay_large);
            Inject_SetState(ctx, INJECT_JOIN_SYNC_BARRIER);
            return TRUE;
#else
            if (!Inject_SendLoadedForEveryone(ctx)) {
                Inject_SetState(ctx, INJECT_JOIN_FAILED);
                return FALSE;
            }
            Inject_BeginReplayCatchup(ctx);
#endif
        }
        break;

    case W3GS_OUTGOING_ACTION:
        return Inject_QueueOutgoingAction(ctx, pkt, pkt_len);

    case W3GS_OUTGOING_KEEPALIVE:
        Inject_ReleaseActiveWarmup(ctx, "OUTGOING_KEEPALIVE");
        g_inject.current_turn++;
        break;

    case W3GS_CHAT_TO_HOST:
        {
            char message[128];
            if (Inject_ParseChatMessage(pkt, pkt_len, message, sizeof(message))) {
                HotJoin_Log("Inject: chat from pid=%d msg='%s'",
                            ctx->assigned_pid, message);
                if (Inject_IsDownloadCommand(message)) {
                    if (ctx->join_state == INJECT_JOIN_READY_LOBBY && !ctx->map_verified) {
                        if (!Inject_BeginMapDownload(ctx, ctx->last_map_ack)) {
                            Inject_SetState(ctx, INJECT_JOIN_FAILED);
                            return FALSE;
                        }
                    } else {
                        HotJoin_Log("Inject: hotdl ignored pid=%d state=%s map_verified=%d",
                                    ctx->assigned_pid,
                                    Inject_StateName(ctx->join_state),
                                    ctx->map_verified ? 1 : 0);
                    }
                } else if (Inject_IsStartCommand(message)) {
                    int started = Inject_StartReadyPlayers();
                    HotJoin_Log("Inject: hotstart command from pid=%d started=%d",
                                ctx->assigned_pid, started);
                }
            } else {
                HotJoin_Log("Inject: chat/control from pid=%d", ctx->assigned_pid);
            }
        }
        break;

    case W3GS_PONG_TO_HOST:
        {
            uint32_t pong = 0;
            if (pkt_len >= 8) {
                pong = *(uint32_t*)(pkt + 4);
            }
            HotJoin_Log("Inject: pid=%d PONG value=%u rtt=%u",
                        ctx->assigned_pid, pong, (uint32_t)(GetTickCount() - pong));
        }
        break;

    case W3GS_LEAVEREQ:
        {
            uint32_t leave_code = 0;
            if (pkt_len >= 8) {
                leave_code = *(uint32_t*)(pkt + 4);
            }
            HotJoin_Log("Inject: pid=%d sent LEAVEREQ code=%u (%s)",
                        ctx->assigned_pid, leave_code,
                        Inject_LeaveReasonName(leave_code));
        }
        ctx->is_active = FALSE;
        ctx->is_loading = FALSE;
        Inject_SetState(ctx, INJECT_JOIN_FAILED);
        return FALSE;

    default:
        break;
    }

    return TRUE;
}

static BOOL Inject_ProcessIncoming(InjectContext* ctx) {
    uint8_t recv_buf[4096];
    int received = Inject_RecvAvailable(ctx, recv_buf, sizeof(recv_buf));
    int offset = 0;

    if (received < 0) {
        Inject_SetState(ctx, INJECT_JOIN_FAILED);
        return FALSE;
    }
    if (received == 0) return TRUE;

    while (offset + 4 <= received) {
        if (recv_buf[offset] != W3GS_HEADER) {
            HotJoin_Log("Inject: pid=%d bad stream byte 0x%02X at off=%d/%d",
                        ctx->assigned_pid, recv_buf[offset], offset, received);
            return FALSE;
        }

        uint16_t pkt_len = *(uint16_t*)(recv_buf + offset + 2);
        if (pkt_len < 4) {
            HotJoin_Log("Inject: pid=%d invalid packet length=%u", ctx->assigned_pid, pkt_len);
            return FALSE;
        }
        if (offset + pkt_len > received) {
            HotJoin_Log("Inject: pid=%d partial packet id=0x%02X need=%u have=%d",
                        ctx->assigned_pid, recv_buf[offset + 1], pkt_len, received - offset);
            break;
        }

        Diag_DumpPacket("W3GS", "recv",
                        Inject_PacketName(recv_buf[offset + 1]),
                        recv_buf + offset, pkt_len);
        if (!Inject_HandleIncomingPacket(ctx, recv_buf + offset, pkt_len)) {
            return FALSE;
        }

        offset += pkt_len;
    }

    return TRUE;
}

// ------------------------------------------------------------------
// Safe memory read helpers (IsBadReadPtr instead of SEH)
// ------------------------------------------------------------------
static BOOL IsReadable(uintptr_t addr, size_t size) {
    return !IsBadReadPtr((const void*)addr, size);
}

static uintptr_t ReadPtr(uintptr_t addr) {
    if (!IsReadable(addr, sizeof(uintptr_t))) return 0;
    return *(uintptr_t*)addr;
}

static uint32_t ReadU32(uintptr_t addr) {
    if (!IsReadable(addr, sizeof(uint32_t))) return 0;
    return *(uint32_t*)addr;
}

static BOOL Inject_CopyOfficialPlayerName(uintptr_t net_player,
                                          char* out_name,
                                          size_t out_size) {
    const uintptr_t official = net_player + 181u;
    uint8_t name_len;

    if (!net_player || !out_name || out_size == 0) {
        return FALSE;
    }
    if (!IsReadable(official, 64)) {
        return FALSE;
    }

    name_len = *(const uint8_t*)(official + 16u);
    if (name_len == 0 || name_len >= out_size || name_len > 31) {
        return FALSE;
    }
    if (!IsReadable(official + 17u, name_len)) {
        return FALSE;
    }

    for (uint8_t i = 0; i < name_len; i++) {
        uint8_t c = *(const uint8_t*)(official + 17u + i);
        if (c < 32 || c >= 127) {
            return FALSE;
        }
        out_name[i] = (char)c;
    }
    out_name[name_len] = 0;
    return TRUE;
}

static BOOL Inject_ReadHostPlayerNameFromGame(char* out_name,
                                              size_t out_size,
                                              const char* reason) {
    uintptr_t base = (uintptr_t)g_gamedll;
    uintptr_t client;
    int visited = 0;

    if (!out_name || out_size == 0) {
        return FALSE;
    }
    out_name[0] = 0;
    if (!base) {
        HotJoin_Log("Inject: host name memory probe skipped reason=%s no Game.dll",
                    reason ? reason : "-");
        return FALSE;
    }

    client = ReadPtr(base + OFF_NET_CLIENT_LIST);
    while (client && visited < 16) {
        uintptr_t next = ReadPtr(client + 8u);
        uintptr_t main_player = ReadPtr(client + 328u);

        if (Inject_CopyOfficialPlayerName(main_player, out_name, out_size)) {
            HotJoin_Log("Inject: host name memory candidate reason=%s client=0x%08lX main_player=0x%08lX name='%s'",
                        reason ? reason : "-",
                        (unsigned long)client,
                        (unsigned long)main_player,
                        out_name);
            return TRUE;
        }

        client = next;
        visited++;
    }

    HotJoin_Log("Inject: host name memory probe failed reason=%s clients=%d",
                reason ? reason : "-",
                visited);
    return FALSE;
}

static uint8_t Inject_EncodeLiveRace(uint32_t live_race) {
    uint8_t race = (uint8_t)(live_race & 0xFFu);

    // WC3 stores slot races with the selectable bit (0x40). Keeping the
    // low byte from CPlayerWar3 preserves resolved random races such as 0x42.
    if (race == 0) {
        return 0x60;
    }
    return race;
}

static BOOL Inject_ReadLivePlayerSlot(uint8_t player_index,
                                      SlotData* out_slot,
                                      BOOL force_occupied_human,
                                      const char* reason) {
    uintptr_t base = (uintptr_t)g_gamedll;
    uintptr_t game_state;
    uintptr_t player;
    uint32_t live_race;
    uint32_t live_color;
    uint32_t live_controller;
    uint32_t live_comp_type;
    uint32_t live_slot_state;
    uint32_t live_team;

    if (!base || !out_slot || player_index >= MAX_PLAYER_SLOTS) {
        return FALSE;
    }

    game_state = ReadPtr(base + OFF_GAME_STATE);
    if (!game_state) {
        return FALSE;
    }

    player = ReadPtr(game_state + 88 + (uintptr_t)player_index * 4u);
    if (!player) {
        return FALSE;
    }

    live_race = ReadU32(player + 604);
    live_color = ReadU32(player + 612);
    live_controller = ReadU32(player + 616);
    live_comp_type = ReadU32(player + 620);
    live_slot_state = ReadU32(player + 624);
    live_team = ReadU32(player + 632);

    out_slot->player_id = (force_occupied_human || live_controller == 0) ?
        (uint8_t)(player_index + 1) : 0;
    out_slot->download_status = 255;
    out_slot->slot_status = (force_occupied_human || live_slot_state == 1) ?
        SLOT_OCCUPIED : SLOT_EMPTY;
    out_slot->computer = force_occupied_human ? 0 :
        (live_controller == 0 ? 0 : 1);
    out_slot->team = live_team < MAX_PLAYER_SLOTS ?
        (uint8_t)live_team : player_index;
    out_slot->color = live_color < MAX_PLAYER_SLOTS ?
        (uint8_t)live_color : player_index;
    out_slot->race = Inject_EncodeLiveRace(live_race);
    out_slot->computer_type = live_comp_type < 3 ? (uint8_t)live_comp_type : 0;
    out_slot->handicap = 100;

    HotJoin_Log("Inject: live slot hint[%s] index=%u player=0x%08lX race=0x%08lX->0x%02X color=%lu controller=%lu comp_type=%lu slot_state=%lu team=%ld force_human=%d",
                reason ? reason : "-",
                (unsigned)player_index,
                (unsigned long)player,
                (unsigned long)live_race,
                (unsigned)out_slot->race,
                (unsigned long)live_color,
                (unsigned long)live_controller,
                (unsigned long)live_comp_type,
                (unsigned long)live_slot_state,
                live_team < 0x80000000u ? (long)live_team : -1L,
                force_occupied_human ? 1 : 0);
    return TRUE;
}

static BOOL SafeWriteMemory(uintptr_t addr, const void* data, size_t size) {
    DWORD old;
    if (!VirtualProtect((void*)addr, size, PAGE_EXECUTE_READWRITE, &old))
        return FALSE;
    memcpy((void*)addr, data, size);
    VirtualProtect((void*)addr, size, old, &old);
    return TRUE;
}

// ------------------------------------------------------------------
// Probe game.dll memory to discover the player structure layout
// This logs what we find so we can iterate on offsets
// ------------------------------------------------------------------
void Inject_ProbePlayerStructures(void) {
    uintptr_t base = (uintptr_t)g_gamedll;
    if (!base) return;

    // Read GlobalClass pointer
    uintptr_t pGlobalClass = ReadPtr(base + OFF_GLOBAL_CLASS);
    HotJoin_Log("Probe: GlobalClass ptr = 0x%08X", pGlobalClass);
    if (!pGlobalClass) {
        HotJoin_Log("Probe: GlobalClass is NULL (game not loaded yet?)");
        return;
    }

    // Dump first 0x300 bytes of GlobalClass in 4-byte chunks to find
    // pointers to player-related structures
    HotJoin_Log("Probe: Dumping GlobalClass structure...");
    for (int off = 0; off < 0x300; off += 4) {
        uintptr_t val = ReadPtr(pGlobalClass + off);
        // Only log values that look like pointers (in valid memory range)
        if (val > 0x00400000 && val < 0x7FFFFFFF) {
            HotJoin_Log("  GC+0x%03X = 0x%08X (ptr?)", off, val);
        }
    }

    // Read game state
    uint32_t game_state = ReadU32(base + OFF_GAME_STARTED);
    uint32_t player_count = ReadU32(base + OFF_PLAYER_COUNT);
    HotJoin_Log("Probe: game_started=%d, player_count=%d", game_state, player_count);

    // Storm calls disabled until calling convention is confirmed
    HotJoin_Log("Probe: Storm calls skipped");

    // Scan for the local player index
    // OFF_GAME_STATE at +0xAB65F4 is actually the local player index
    uint32_t local_pid = ReadU32(base + OFF_GAME_STATE);
    HotJoin_Log("Probe: local player index (from 0xAB65F4) = %d", local_pid);
}

// ------------------------------------------------------------------
// Read current slot state from game memory
// We intercept this from the W3GS traffic or read from Storm
// ------------------------------------------------------------------
BOOL Inject_ReadSlotState(void) {
    // For now, we'll populate slot state when we hook W3GS_SLOTINFO packets
    // or call Storm.GetGameInfo to retrieve it
    if (!g_inject.storm.GetGameInfo) return FALSE;

    // Game info type 3 = StatString (contains encoded slot data)
    uint8_t statbuf[512];
    DWORD written = 0;
    if (g_inject.storm.GetGameInfo(3, statbuf, sizeof(statbuf), &written)) {
        HotJoin_Log("ReadSlotState: got stat string, %d bytes", written);
    }

    return TRUE;
}

// ------------------------------------------------------------------
// Announce a new player to all existing game clients
// Sends W3GS_PLAYERINFO then W3GS_SLOTINFO
// ------------------------------------------------------------------
BOOL Inject_AnnounceNewPlayer(InjectContext* ctx) {
    uint8_t buf[512];

    // Build W3GS_PLAYERINFO
    int pkt_len = Packets_BuildPlayerInfo(
        buf, sizeof(buf),
        ctx->join_counter,
        ctx->assigned_pid,
        ctx->player_name,
        &ctx->external_addr,
        &ctx->internal_addr
    );

    if (pkt_len <= 0) {
        HotJoin_Log("AnnounceNewPlayer: failed to build PLAYERINFO");
        return FALSE;
    }

    // Send to all other players via Storm
    if (g_inject.storm.SendMessage) {
        BOOL ok = g_inject.storm.SendMessage(SNPLAYER_OTHERS, buf, pkt_len);
        HotJoin_Log("AnnounceNewPlayer: sent PLAYERINFO (%d bytes), result=%d",
                    pkt_len, ok);
    }

    return TRUE;
}

// ------------------------------------------------------------------
// Broadcast updated slot info to all players
// ------------------------------------------------------------------
BOOL Inject_BroadcastSlotUpdate(void) {
    uint8_t buf[512];

    int pkt_len = Packets_BuildSlotInfo(
        buf, sizeof(buf),
        g_inject.slots, g_inject.num_slots,
        g_inject.random_seed, g_inject.slot_layout,
        g_inject.num_player_slots
    );

    if (pkt_len <= 0) return FALSE;

    if (g_inject.storm.SendMessage) {
        g_inject.storm.SendMessage(SNPLAYER_ALL, buf, pkt_len);
        HotJoin_Log("BroadcastSlotUpdate: sent SLOTINFO (%d bytes)", pkt_len);
    }

    return TRUE;
}

int Inject_StartReadyPlayers(void) {
    int started = 0;

    if (!Diag_AllowHotstart()) {
        HotJoin_Log("Inject_StartReadyPlayers: blocked by diagnostic mode '%s'",
                    Diag_ModeName());
        return 0;
    }

    for (int i = 0; i < g_inject.inject_count; i++) {
        InjectContext* ctx = &g_inject.players[i];

        if (ctx->game_socket == INVALID_SOCKET ||
            ctx->join_state != INJECT_JOIN_READY_LOBBY) {
            continue;
        }

        if (!ctx->map_verified) {
            HotJoin_Log("Inject_StartReadyPlayers: skip pid=%d, map not verified",
                        ctx->assigned_pid);
            continue;
        }

        if (!ctx->w3z_checkpoint_requested) {
            ctx->w3z_checkpoint_requested = TRUE;
            ctx->w3z_checkpoint_req_tick = GetTickCount();
            StormHook_RequestW3zCheckpoint();
            HotJoin_Log("Inject_StartReadyPlayers: pid=%d requested .w3z checkpoint; deferring start",
                        ctx->assigned_pid);
            continue;
        }
        {
            uint32_t save_seq = 0;
            if (!StormHook_IsW3zCheckpointReady(&save_seq)) {
                if (GetTickCount() - ctx->w3z_checkpoint_req_tick < 8000) {
                    HotJoin_Log("Inject_StartReadyPlayers: pid=%d waiting for .w3z checkpoint",
                                ctx->assigned_pid);
                    continue;
                }
                HotJoin_Log("Inject_StartReadyPlayers: pid=%d .w3z checkpoint timeout; falling back to full replay",
                            ctx->assigned_pid);
            } else {
                ctx->w3z_checkpoint_seq = save_seq;
                HotJoin_Log("Inject_StartReadyPlayers: pid=%d .w3z checkpoint ready at save_seq=%lu",
                            ctx->assigned_pid, (unsigned long)save_seq);
            }
        }

        if (Inject_ProceedToLoading(ctx, "explicit hotjoin start")) {
            started++;
        }
    }

    HotJoin_Log("Inject_StartReadyPlayers: started=%d", started);
    return started;
}

// ------------------------------------------------------------------
// Begin injection of an accepted player
// This is the main entry point called from HotJoin_ProcessAccepted
// ------------------------------------------------------------------
BOOL Inject_BeginPlayerInjection(PendingPlayer* player) {
    InjectContext* ctx = NULL;
    int slot_index = -1;

    // Reclaim a finished/dead slot first (socket closed by Inject_ResetFailedPlayer
    // on failure/leave). The old code only ever appended at g_inject.inject_count
    // and never decremented it, so after HOTJOIN_MAX_PENDING cumulative attempts —
    // even sequential ones that all failed — every further join was refused until
    // the process restarted. Scanning lets dead slots be reused.
    for (int i = 0; i < g_inject.inject_count; i++) {
        InjectContext* slot = &g_inject.players[i];
        if (slot->game_socket == INVALID_SOCKET &&
            !slot->is_active && !slot->is_loading) {
            slot_index = i;
            break;
        }
    }

    if (slot_index < 0) {
        if (g_inject.inject_count >= HOTJOIN_MAX_PENDING) {
            HotJoin_Log("BeginPlayerInjection: too many concurrent injections");
            return FALSE;
        }
        slot_index = g_inject.inject_count; // count advanced at success tail below
    } else {
        HotJoin_Log("BeginPlayerInjection: reusing freed inject slot %d", slot_index);
    }

    ctx = &g_inject.players[slot_index];
    // Defensive: free any leftover map buffer before memset drops the pointer.
    // Inject_ResetFailedPlayer already frees on the normal death path; this
    // covers any slot that became dead without going through it.
    if (ctx->map_data) {
        free(ctx->map_data);
        ctx->map_data = NULL;
        ctx->map_data_size = 0;
    }
    memset(ctx, 0, sizeof(InjectContext));

    ctx->pending = player;
    Inject_CopyString(ctx->player_name, sizeof(ctx->player_name), player->name);
    ctx->assigned_pid = (uint8_t)(player->player_id + 1); // PIDs are 1-based in W3GS
    ctx->assigned_player_slot = (uint8_t)player->player_id;
    ctx->game_socket = player->socket;
    ctx->is_loading = TRUE;
    ctx->is_active = FALSE;
    ctx->inject_tick = GetTickCount();
    ctx->map_verified = FALSE;
    ctx->state_tick = ctx->inject_tick;
    ctx->last_action_tick = 0;
    ctx->last_ping_tick = 0;
    ctx->last_map_part_tick = 0;
    ctx->replay_tick = 0;
    ctx->join_state = INJECT_JOIN_NONE;
    ctx->mapcheck_variant = 0;
    ctx->join_counter = GetTickCount(); // unique counter

    // Build sockaddr structures
    ctx->external_addr.sin_family = AF_INET;
    ctx->external_addr.sin_port = htons(player->external_port);
    ctx->external_addr.sin_addr = player->external_ip;

    ctx->internal_addr.sin_family = AF_INET;
    ctx->internal_addr.sin_port = htons(player->internal_port);
    ctx->internal_addr.sin_addr = player->internal_ip;

    if (!g_inject.lobby_template_configured || g_inject.num_slots <= 0) {
        HotJoin_Log("BeginPlayerInjection: no lobby slot template; stop handshake");
        // Fresh append never advanced inject_count and the caller does not close
        // the socket on failure, so close it here to avoid a socket leak.
        if (ctx->game_socket != INVALID_SOCKET) {
            closesocket(ctx->game_socket);
            ctx->game_socket = INVALID_SOCKET;
        }
        return FALSE;
    }

    {
        int slot_entry = Inject_FindLobbyEntryForPlayerSlot(player->player_id);
        if (slot_entry < 0) {
            HotJoin_Log("BeginPlayerInjection: no open lobby SLOTINFO entry for player_slot=%d",
                        player->player_id);
            if (ctx->game_socket != INVALID_SOCKET) {
                closesocket(ctx->game_socket);
                ctx->game_socket = INVALID_SOCKET;
            }
            return FALSE;
        }

        ctx->assigned_slot = (uint8_t)slot_entry;
        ctx->team = g_inject.slots[slot_entry].team;
        ctx->template_color = g_inject.slots[slot_entry].color;
        ctx->color = Inject_ChooseHotjoinColor(slot_entry,
                                               player->player_id,
                                               ctx->template_color);
        ctx->race = g_inject.slots[slot_entry].race ? g_inject.slots[slot_entry].race : 0x20;
        if (ctx->color != ctx->template_color) {
            HotJoin_Log("BeginPlayerInjection: normalized hotjoin color slot_entry=%d player_slot=%d template_color=%u assigned_color=%u",
                        slot_entry,
                        player->player_id,
                        (unsigned)ctx->template_color,
                        (unsigned)ctx->color);
        }
    }
    /*
     * Keep lobby SLOTINFO packets on the stable template WC3 already accepted.
     * Reading live CPlayerWar3 here can expose in-game values such as
     * race=0x60/0x42 or computer_type=1 for a human slot; clients then pass
     * MAPSIZE but leave the lobby with PLAYERLEAVE_LOST shortly after.
     */

    HotJoin_Log("BeginPlayerInjection: player='%s' pid=%d player_slot=%u slot_entry=%u team=%u color=%u template_color=%u race=0x%02X",
                player->name, ctx->assigned_pid,
                (unsigned)ctx->assigned_player_slot,
                (unsigned)ctx->assigned_slot,
                (unsigned)ctx->team,
                (unsigned)ctx->color,
                (unsigned)ctx->template_color,
                (unsigned)ctx->race);
    HotJoin_Log("BeginPlayerInjection: seed=0x%08lX source=%s slots=%d layout=%u players=%u configured=%d",
                (unsigned long)g_inject.random_seed,
                g_inject.observed_slotinfo_seed ? "observed-slotinfo" : "runtime-generated",
                g_inject.num_slots,
                (unsigned)g_inject.slot_layout,
                (unsigned)g_inject.num_player_slots,
                g_inject.lobby_template_configured ? 1 : 0);
    Inject_LogSlotInfoState("before-hotjoin", g_inject.slots,
                            g_inject.num_slots, g_inject.random_seed,
                            g_inject.slot_layout,
                            g_inject.num_player_slots);

    // Step 1: Update our cached slot state (guarded: sniff/hook threads may be
    // rewriting the same array concurrently — L1).
    Inject_LockSlots();
    if (ctx->assigned_slot < MAX_TOTAL_SLOTS && ctx->assigned_slot < g_inject.num_slots) {
        g_inject.slots[ctx->assigned_slot].player_id = ctx->assigned_pid;
        g_inject.slots[ctx->assigned_slot].download_status = 255;
        g_inject.slots[ctx->assigned_slot].slot_status = SLOT_OCCUPIED;
        g_inject.slots[ctx->assigned_slot].computer = 0; // Human
        g_inject.slots[ctx->assigned_slot].team = ctx->team;
        g_inject.slots[ctx->assigned_slot].color = ctx->color;
        g_inject.slots[ctx->assigned_slot].race = ctx->race;
        g_inject.slots[ctx->assigned_slot].computer_type = 0;
        g_inject.slots[ctx->assigned_slot].handicap = 100;
    }
    Inject_UnlockSlots();
    Inject_LogSlotInfoState("after-hotjoin", g_inject.slots,
                            g_inject.num_slots, g_inject.random_seed,
                            g_inject.slot_layout,
                            g_inject.num_player_slots);
    Inject_UpdateBroadcastSlotCountsFromLobby("accept-hotjoin");

    // Skip Storm calls (wrong calling convention crashes)
    // Just send lobby flow directly to the new player's TCP socket

    // Send SlotInfoJoin to the new player. Build the packet under the slot lock
    // so the slots[] snapshot and the embedded random_seed come from the same
    // consistent state (not torn by a concurrent sniff/hook-thread overwrite).
    {
        uint8_t buf[512];
        int pkt_len;
        Inject_LockSlots();
        pkt_len = Packets_BuildSlotInfoJoin(
            buf, sizeof(buf),
            g_inject.slots, g_inject.num_slots,
            g_inject.random_seed, g_inject.slot_layout,
            g_inject.num_player_slots,
            ctx->assigned_pid,
            &ctx->external_addr
        );
        Inject_UnlockSlots();
        if (pkt_len > 0 && ctx->game_socket != INVALID_SOCKET) {
            Inject_SendAll(ctx->game_socket, buf, pkt_len, "SLOTINFOJOIN");
            HotJoin_Log("BeginPlayerInjection: sent SLOTINFOJOIN (%d bytes)", pkt_len);
            Inject_LogHexDump("BeginPlayerInjection: SLOTINFOJOIN raw", buf, pkt_len);
        }
    }

    // Mirror the normal GHost++ lobby join flow: after SLOTINFOJOIN the
    // joining client needs PLAYERINFO for existing human players before
    // it transitions through map check/loading.
    if (!Inject_SendHostPlayerInfo(ctx)) {
        Inject_SetState(ctx, INJECT_JOIN_FAILED);
        return FALSE;
    }

    if (!Inject_SendMapCheck(ctx)) {
        Inject_SetState(ctx, INJECT_JOIN_FAILED);
        return FALSE;
    }
    if (!Inject_SendSlotInfo(ctx, "after MAPCHECK")) {
        Inject_SetState(ctx, INJECT_JOIN_FAILED);
        return FALSE;
    }
    Inject_SetState(ctx, INJECT_JOIN_WAIT_MAPSIZE);

    // Advance the high-water mark only when we appended a fresh slot AND we got
    // here (full success). Early failure returns above leave inject_count
    // untouched, so a failed begin never permanently consumes a slot; reused
    // (reclaimed) slots keep the count unchanged.
    if (slot_index == g_inject.inject_count) {
        g_inject.inject_count++;
    }
    return TRUE;
}

// ------------------------------------------------------------------
// Hook the game's main loop
// We hook the WndProc message processing in game.dll
// (OFF_WNDPROC = 0x52C9C0) by inserting a call to our function
//
// Alternative: hook the game timer / frame update function
// For safety, we use a trampoline-style inline hook
// ------------------------------------------------------------------

// Type for the original function we're hooking
typedef void (__fastcall *GameUpdate_t)(void* this_ptr, void* edx);
static GameUpdate_t g_original_update = NULL;

// Our replacement that calls the original + our processing
static void __fastcall Hooked_GameUpdate(void* this_ptr, void* edx) {
    // Call original first
    if (g_original_update) {
        g_original_update(this_ptr, edx);
    }

    // Then do our processing (safe: we're in the game thread)
    Inject_OnGameTick();
}

BOOL Inject_InstallGameLoopHook(void) {
    // For the initial version, we DON'T hook the game loop directly.
    // Instead, the JASS timer (from the map script) calls our polling natives,
    // which are already synchronized to the game thread.
    //
    // The JASS VM runs in the game thread, so when a JASS native is called,
    // we're already in the right thread context.
    //
    // This avoids the risk of crashing from a bad hook address.

    HotJoin_Log("GameLoopHook: using JASS-timer driven approach (no binary hook)");
    g_inject.hook_installed = TRUE;
    return TRUE;
}

void Inject_RemoveGameLoopHook(void) {
    if (!g_inject.hook_installed) return;
    // Nothing to restore in the JASS-timer approach
    g_inject.hook_installed = FALSE;
}

// ------------------------------------------------------------------
// Called each "tick" - either from game loop hook or JASS timer
// Processes injecting players through their state machine
// ------------------------------------------------------------------
void Inject_OnGameTick(void) {
    DWORD tick_now = GetTickCount();

    Inject_TryPreregisterReservedPlayer(tick_now);

    for (int i = 0; i < g_inject.inject_count; i++) {
        InjectContext* ctx = &g_inject.players[i];
        DWORD now = GetTickCount();

        if (ctx->game_socket == INVALID_SOCKET) {
            continue;
        }

        if (ctx->join_state == INJECT_JOIN_FAILED) {
            continue;
        }

        Inject_ProcessIncoming(ctx);
        if (ctx->join_state == INJECT_JOIN_FAILED ||
            ctx->game_socket == INVALID_SOCKET) {
            continue;
        }
        now = GetTickCount();

        if (ctx->join_state == INJECT_JOIN_READY_LOBBY &&
            ctx->map_verified &&
            Inject_IsHostGameStarted() &&
            Diag_AutoHotstartEnabled() &&
            now - ctx->state_tick >= HOTJOIN_AUTO_HOTSTART_DELAY_MS) {
            if (!ctx->w3z_checkpoint_requested) {
                ctx->w3z_checkpoint_requested = TRUE;
                ctx->w3z_checkpoint_req_tick = now;
                StormHook_RequestW3zCheckpoint();
                HotJoin_Log("Inject: pid=%d requested on-demand .w3z checkpoint before countdown",
                            ctx->assigned_pid);
            }
            {
                uint32_t save_seq = 0;
                if (!StormHook_IsW3zCheckpointReady(&save_seq)) {
                    if (now - ctx->w3z_checkpoint_req_tick < 8000) {
                        continue;
                    }
                    HotJoin_Log("Inject: pid=%d .w3z checkpoint timeout after 8s; falling back to full replay",
                                ctx->assigned_pid);
                } else {
                    ctx->w3z_checkpoint_seq = save_seq;
                    HotJoin_Log("Inject: pid=%d .w3z checkpoint ready at save_seq=%lu; proceeding to countdown",
                                ctx->assigned_pid, (unsigned long)save_seq);
                }
            }
            HotJoin_Log("Inject: pid=%d auto-hotstart after lobby settle (%lu ms)",
                        ctx->assigned_pid,
                        (unsigned long)(now - ctx->state_tick));
            if (!Inject_ProceedToLoading(ctx, "auto hotstart after lobby settle")) {
                Inject_SetState(ctx, INJECT_JOIN_FAILED);
                continue;
            }
            now = GetTickCount();
        }

        if (ctx->join_state != INJECT_JOIN_ACTIVE && !ctx->is_active &&
            now - ctx->last_ping_tick >= 5000) {
            if (!Inject_SendPingFromHost(ctx, now)) {
                Inject_SetState(ctx, INJECT_JOIN_FAILED);
                continue;
            }
        }

        if (ctx->join_state == INJECT_JOIN_WAIT_MAPSIZE &&
            now - ctx->state_tick > 30000) {
            HotJoin_Log("Inject: pid=%d MAPSIZE timeout after 30s", ctx->assigned_pid);
            Inject_SetState(ctx, INJECT_JOIN_FAILED);
            continue;
        }

        if (ctx->join_state == INJECT_JOIN_DOWNLOADING &&
            now - ctx->state_tick > 120000) {
            HotJoin_Log("Inject: pid=%d map download timeout after 120s ack=%u/%u",
                        ctx->assigned_pid, ctx->last_map_ack, ctx->expected_map_size);
            Inject_SetState(ctx, INJECT_JOIN_FAILED);
            continue;
        }

        if (ctx->join_state == INJECT_JOIN_DOWNLOADING) {
            if (!Inject_SendMapParts(ctx)) {
                Inject_SetState(ctx, INJECT_JOIN_FAILED);
                continue;
            }
        }

        if (ctx->join_state == INJECT_JOIN_WAIT_FINAL_MAPSIZE &&
            now - ctx->state_tick > 30000) {
            HotJoin_Log("Inject: pid=%d final MAPSIZE confirmation timeout after 30s ack=%u/%u",
                        ctx->assigned_pid, ctx->last_map_ack, ctx->expected_map_size);
            Inject_SetState(ctx, INJECT_JOIN_FAILED);
            continue;
        }

        if (ctx->join_state == INJECT_JOIN_WAIT_LOADED &&
            now - ctx->state_tick > 120000) {
            HotJoin_Log("Inject: pid=%d GAMELOADED_SELF timeout after 120s", ctx->assigned_pid);
            Inject_SetState(ctx, INJECT_JOIN_FAILED);
            continue;
        }

        if (ctx->join_state == INJECT_JOIN_SYNC_BARRIER) {
            if (now - ctx->state_tick >= HOTJOIN_SYNC_BARRIER_RELEASE_MS) {
                if (!Inject_ReleaseSyncBarrier(ctx, "timed sync barrier release")) {
                    Inject_SetState(ctx, INJECT_JOIN_FAILED);
                    continue;
                }
                continue;
            }

            if (ctx->replay_tick == 0 || now - ctx->replay_tick >= 5000) {
                uint32_t live_seq = 0;
                uint32_t replay_start = 0;
                uint32_t replay_count = 0;
                uint32_t replay_dropped = 0;
                uint32_t replay_large = 0;

                Inject_GetReplayWindow(&replay_start, &live_seq,
                                       &replay_count, &replay_dropped,
                                       &replay_large);
                ctx->replay_tick = now;
                HotJoin_Log("Inject: pid=%d sync barrier holding for snapshot; age=%lu live_seq=%lu window_start=%lu count=%lu dropped=%lu large=%lu",
                            ctx->assigned_pid,
                            (unsigned long)(now - ctx->state_tick),
                            (unsigned long)live_seq,
                            (unsigned long)replay_start,
                            (unsigned long)replay_count,
                            (unsigned long)replay_dropped,
                            (unsigned long)replay_large);
            }
            continue;
        }

        if (ctx->join_state == INJECT_JOIN_CATCHUP &&
            now - ctx->state_tick > 300000) {
            uint32_t live_seq = 0;
            Inject_GetReplayWindow(NULL, &live_seq, NULL, NULL, NULL);
            HotJoin_Log("Replay: pid=%d catchup timeout after 300s next=%lu current=%lu",
                        ctx->assigned_pid,
                        (unsigned long)ctx->replay_next_seq,
                        (unsigned long)live_seq);
            Inject_SetState(ctx, INJECT_JOIN_FAILED);
            continue;
        }

        if (ctx->join_state == INJECT_JOIN_CATCHUP) {
            if (!Inject_SendReplayCatchup(ctx)) {
                Inject_SetState(ctx, INJECT_JOIN_FAILED);
                continue;
            }
            if (ctx->join_state != INJECT_JOIN_ACTIVE) {
                continue;
            }
        }

        if (ctx->join_state == INJECT_JOIN_ACTIVE || ctx->is_active) {
            if (ctx->active_warmup_pending) {
                continue;
            }

#if HOTJOIN_DIRECT_FORWARD_TURNS
            uint16_t stale_action_bytes = 0;
            uint32_t stale_action_count = 0;

            Inject_LockActions();
            stale_action_bytes = ctx->pending_action_blocks_len;
            stale_action_count = ctx->pending_action_count;
            ctx->pending_action_blocks_len = 0;
            ctx->pending_action_count = 0;
            Inject_UnlockActions();

            if (stale_action_bytes) {
                HotJoin_Log("Inject: pid=%d cleared legacy pending action queue bytes=%u actions=%lu; direct turn forwarding is active",
                            ctx->assigned_pid,
                            stale_action_bytes,
                            (unsigned long)stale_action_count);
            }
            ctx->last_action_tick = now;
#else
            // The JASS polling timer is slower than the WC3 turn interval in
            // our test map. Catch up by sending all elapsed empty turns, capped
            // so a long freeze does not flood the client with stale turns.
            uint16_t interval = g_inject.turn_interval_ms ? g_inject.turn_interval_ms : 150;
            int sent_turns = 0;

            if (ctx->last_action_tick == 0) {
                ctx->last_action_tick = now - interval;
            }

            while ((DWORD)(now - ctx->last_action_tick) >= interval && sent_turns < 8) {
                uint8_t turn_pkt[4096];
                uint8_t action_copy[HOTJOIN_ACTION_QUEUE_SIZE];
                uint16_t action_bytes = 0;
                uint32_t action_count = 0;
                int pkt_len;

                ctx->last_action_tick += interval;
                Inject_LockActions();
                action_bytes = ctx->pending_action_blocks_len;
                action_count = ctx->pending_action_count;
                if (action_bytes > 0) {
                    memcpy(action_copy, ctx->pending_action_blocks, action_bytes);
                    ctx->pending_action_blocks_len = 0;
                    ctx->pending_action_count = 0;
                }
                Inject_UnlockActions();

                pkt_len = Packets_BuildIncomingAction(
                    turn_pkt, sizeof(turn_pkt), interval,
                    action_bytes ? action_copy : NULL,
                    action_bytes);
                if (pkt_len <= 0 ||
                    !Inject_SendAll(ctx->game_socket, turn_pkt, pkt_len,
                                    action_bytes ? "INCOMING_ACTION(actions)" :
                                                   "INCOMING_ACTION(empty)")) {
                    Inject_SetState(ctx, INJECT_JOIN_FAILED);
                    break;
                }
                if (action_bytes) {
                    int block_count = 0;
                    uint8_t first_pid = 0;
                    uint8_t first_opcode = 0;
                    uint16_t first_action_len = 0;
                    uint16_t trailing_bytes = 0;

                    Inject_DescribeActionBlocks(action_copy, action_bytes,
                                                &block_count, &first_pid,
                                                &first_opcode,
                                                &first_action_len,
                                                &trailing_bytes);
                    HotJoin_Log("Inject: pid=%d echoed %u action(s), block_bytes=%u blocks=%d first=%u/0x%02X len=%u tail=%u",
                                ctx->assigned_pid, action_count, action_bytes,
                                block_count, first_pid, first_opcode,
                                first_action_len, trailing_bytes);
                }
                sent_turns++;
            }

            if (sent_turns == 8 && (DWORD)(now - ctx->last_action_tick) >= interval) {
                ctx->last_action_tick = now;
                HotJoin_Log("Inject: pid=%d empty turn catch-up capped; resyncing clock",
                            ctx->assigned_pid);
            }
#endif
        }
    }
}

int Inject_GetJoinProgress(void) {
    int best = -1;
    DWORD now = GetTickCount();

    for (int i = 0; i < g_inject.inject_count; i++) {
        InjectContext* ctx = &g_inject.players[i];
        int progress = -1;

        if (!ctx || ctx->join_state == INJECT_JOIN_FAILED ||
            ctx->join_state == INJECT_JOIN_NONE) {
            continue;
        }

        switch (ctx->join_state) {
        case INJECT_JOIN_WAIT_MAPSIZE:
            progress = 5;
            break;
        case INJECT_JOIN_DOWNLOADING:
            if (ctx->expected_map_size != 0) {
                uint64_t done = ctx->last_map_ack;
                uint64_t total = ctx->expected_map_size;
                progress = 10 + (int)((done * 45) / total);
                if (progress > 55) progress = 55;
            } else {
                progress = 10;
            }
            break;
        case INJECT_JOIN_WAIT_FINAL_MAPSIZE:
            progress = 60;
            break;
        case INJECT_JOIN_READY_LOBBY:
        case INJECT_JOIN_COUNTDOWN_SENT:
            progress = 65;
            break;
        case INJECT_JOIN_WAIT_LOADED:
            progress = 75;
            break;
        case INJECT_JOIN_SYNC_BARRIER: {
            DWORD age = now - ctx->state_tick;
            DWORD span = HOTJOIN_SYNC_BARRIER_RELEASE_MS;
            int offset = span ? (int)((age * 15) / span) : 15;
            if (offset > 15) offset = 15;
            progress = 80 + offset;
            break;
        }
        case INJECT_JOIN_CATCHUP: {
            uint32_t target = ctx->replay_target_seq;
            uint32_t next = ctx->replay_next_seq;
            uint32_t done = next >= ctx->replay_started_seq ?
                next - ctx->replay_started_seq : 0;
            uint32_t total = target >= ctx->replay_started_seq ?
                target - ctx->replay_started_seq : 0;
            progress = total ? 95 + (int)((done * 4) / total) : 99;
            if (progress > 99) progress = 99;
            break;
        }
        case INJECT_JOIN_ACTIVE:
            progress = 100;
            break;
        default:
            break;
        }

        if (progress > best) best = progress;
    }
    return best;
}

int Inject_GetJoinPlayerId(void) {
    for (int i = 0; i < g_inject.inject_count; i++) {
        InjectContext* ctx = &g_inject.players[i];
        if (ctx && ctx->join_state != INJECT_JOIN_NONE &&
            ctx->join_state != INJECT_JOIN_FAILED) {
            return ctx->assigned_pid;
        }
    }
    return -1;
}

#define HOTJOIN_SYNC_JOIN_QUEUE_CAP 32
static int g_sync_join_queue[HOTJOIN_SYNC_JOIN_QUEUE_CAP];
static int g_sync_join_head = 0;
static int g_sync_join_tail = 0;
static int g_sync_join_count = 0;

void Inject_PushSyncedJoinedSlot(int player_slot) {
    if (player_slot < 0 || player_slot >= 12) return;
    if (g_sync_join_count >= HOTJOIN_SYNC_JOIN_QUEUE_CAP) return;
    g_sync_join_queue[g_sync_join_tail] = player_slot;
    g_sync_join_tail = (g_sync_join_tail + 1) % HOTJOIN_SYNC_JOIN_QUEUE_CAP;
    g_sync_join_count++;
}

int Inject_PopSyncedJoinedSlot(void) {
    int slot;
    if (g_sync_join_count <= 0) return -1;
    slot = g_sync_join_queue[g_sync_join_head];
    g_sync_join_head = (g_sync_join_head + 1) % HOTJOIN_SYNC_JOIN_QUEUE_CAP;
    g_sync_join_count--;
    return slot;
}

int Inject_OpenAllEmptyLobbySlots(void) {
    int opened = 0;
    int num_slots;
    SlotData snapshot[MAX_TOTAL_SLOTS];

    Inject_LockSlots();
    num_slots = g_inject.num_slots;
    if (num_slots > MAX_TOTAL_SLOTS) num_slots = MAX_TOTAL_SLOTS;
    if (num_slots > 0) {
        memcpy(snapshot, g_inject.slots, (size_t)num_slots * sizeof(SlotData));
    }
    Inject_UnlockSlots();

    EnterCriticalSection(&g_hotjoin.lock);
    for (int i = 0; i < num_slots; i++) {
        if (snapshot[i].slot_status == SLOT_EMPTY && snapshot[i].computer == 0) {
            int slot_idx = i;
            if (slot_idx >= 0 && slot_idx < MAX_PLAYER_SLOTS) {
                int already = 0;
                for (int j = 0; j < g_hotjoin.open_slot_count; j++) {
                    if (g_hotjoin.open_slots[j] == slot_idx) {
                        already = 1;
                        break;
                    }
                }
                if (!already && g_hotjoin.open_slot_count < MAX_PLAYER_SLOTS) {
                    g_hotjoin.open_slots[g_hotjoin.open_slot_count++] = slot_idx;
                    opened++;
                }
            }
        }
    }
    LeaveCriticalSection(&g_hotjoin.lock);

    HotJoin_Log("Inject_OpenAllEmptyLobbySlots: template_slots=%d opened=%d total_open=%d",
                num_slots, opened, g_hotjoin.open_slot_count);
    return opened;
}

// ------------------------------------------------------------------
// Init / Shutdown
// ------------------------------------------------------------------
BOOL Inject_Init(void) {
    memset(&g_inject, 0, sizeof(g_inject));
    g_sync_join_head = 0;
    g_sync_join_tail = 0;
    g_sync_join_count = 0;
    g_last_preregister_tick = 0;
    g_preregister_reserved_done = FALSE;
    Inject_InitLocks();

    // Initialize Storm API
    if (!Storm_Init(&g_inject.storm)) {
        HotJoin_Log("Inject_Init: Storm.dll API init failed");
        Inject_DeleteLocks();
        return FALSE;
    }
    HotJoin_Log("Inject_Init: Storm.dll API initialized");
    HotJoin_Log("  SendMessage  = 0x%08X", (uintptr_t)g_inject.storm.SendMessage);
    HotJoin_Log("  ReceiveTurns = 0x%08X", (uintptr_t)g_inject.storm.ReceiveTurns);
    HotJoin_Log("  SendTurn     = 0x%08X", (uintptr_t)g_inject.storm.SendTurn);
    HotJoin_Log("  GetNumPlayers= 0x%08X", (uintptr_t)g_inject.storm.GetNumPlayers);

    Inject_InitDefaultSlots();
    g_inject.turn_interval_ms = 100;
    g_inject.random_seed = GetTickCount();
    g_inject.observed_slotinfo_seed = FALSE;
    if (g_pending_observed_available) {
        int copy_slots = g_pending_observed_num_slots;
        if (copy_slots > MAX_TOTAL_SLOTS) copy_slots = MAX_TOTAL_SLOTS;
        memcpy(g_inject.slots, g_pending_observed_slots,
               (size_t)copy_slots * sizeof(SlotData));
        g_inject.num_slots = copy_slots;
        // Only adopt the pending seed as "observed" if it is a real (non-zero)
        // captured value; otherwise keep the tick fallback flagged unobserved so
        // Inject_GetRandomSeed withholds it (M1).
        if (g_pending_observed_seed != 0) {
            g_inject.random_seed = g_pending_observed_seed;
            g_inject.observed_slotinfo_seed = TRUE;
        }
        g_inject.lobby_template_configured = TRUE;
        g_inject.slot_layout = g_pending_observed_layout;
        g_inject.num_player_slots = g_pending_observed_player_slots;
        HotJoin_Log("Inject_Init: applied pending observed SLOTINFO seed=0x%08lX slots=%d layout=%u players=%u",
                    (unsigned long)g_inject.random_seed,
                    g_inject.num_slots,
                    (unsigned)g_inject.slot_layout,
                    (unsigned)g_inject.num_player_slots);
    }
    Inject_LogSlotInfoState(g_inject.observed_slotinfo_seed ?
                            "init-observed" : "init-empty",
                            g_inject.slots,
                            g_inject.num_slots, g_inject.random_seed,
                            g_inject.slot_layout,
                            g_inject.num_player_slots);

    // Probe game structures
    Inject_ProbePlayerStructures();

    // Install game loop hook
    Inject_InstallGameLoopHook();

    g_inject.initialized = TRUE;
    HotJoin_Log("Inject_Init: injection pipeline ready");
    return TRUE;
}

void Inject_Shutdown(void) {
    Inject_RemoveGameLoopHook();

    // Close any active injection sockets
    for (int i = 0; i < g_inject.inject_count; i++) {
        if (g_inject.players[i].game_socket != INVALID_SOCKET) {
            closesocket(g_inject.players[i].game_socket);
        }
        if (g_inject.players[i].map_data) {
            free(g_inject.players[i].map_data);
            g_inject.players[i].map_data = NULL;
        }
    }
    g_inject.inject_count = 0;
    g_inject.initialized = FALSE;
    g_last_preregister_tick = 0;
    g_preregister_reserved_done = FALSE;
    Inject_DeleteLocks();
}
