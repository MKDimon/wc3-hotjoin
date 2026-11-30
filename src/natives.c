#include "hotjoin.h"
#include "inject.h"
#include "broadcast.h"
#include "udp_sniff.h"
#include "udp_inject.h"
#include "storm_hook.h"
#include "game_net.h"
#include "addresses.h"
#include "diagnostics.h"
#include <stdio.h>
#include <string.h>

// BindNative is __fastcall:
//   ECX = native function pointer (implementation)
//   EDX = name string
//   stack arg = prototype string
typedef void (__fastcall *BindNative_t)(void* func, const char* name, const char* prototype);

// JASS string conversion routines in game.dll 1.26a are __thiscall: the single
// argument is passed in ECX, not on the stack. Calling them through a __cdecl
// pointer left ECX undefined and the engine dereferenced garbage as the source
// string (crash / bogus index). __thiscall with one arg places it in ECX.
typedef int (__thiscall *StringToJassIndex_t)(const char* str);
typedef const char* (__thiscall *JassIndexToString_t)(int index);

static BindNative_t       pfnBindNative = NULL;
static StringToJassIndex_t pfnStringToIndex = NULL;
static JassIndexToString_t pfnIndexToString = NULL;
static BOOL g_host_storm_hook_installed = FALSE;
static volatile LONG g_runtime_role = 0; // 0=unknown/disabled, 1=host, 2=hotjoin client

#define HOTJOIN_WORLD_MAX_UNITS 512
#define HOTJOIN_WORLD_SNAPSHOT_FILE "hotjoin_world_snapshot.txt"
#define HOTJOIN_WORLD_SNAPSHOT_TMP  "hotjoin_world_snapshot.tmp"

typedef struct {
    int tag;
    int owner;
    int type_id;
    int x10;
    int y10;
    int life10;
    int mana10;
    int order_id;
} HotJoinWorldUnit;

typedef struct {
    int active;
    int tick;
    int hash;
    int units;
    HotJoinWorldUnit unit[HOTJOIN_WORLD_MAX_UNITS];
} HotJoinWorldSnapshot;

static HotJoinWorldSnapshot g_world_build;
static HotJoinWorldSnapshot g_world_loaded;

static int HotJoin_ReadablePtr(uintptr_t addr, size_t size);

static void HotJoin_RefreshBroadcastSlotCounts(const char* reason) {
    int total = 0;
    int used = 0;
    int open = 0;

    if (!Inject_GetLobbySlotCounts(&total, &used, &open)) {
        HotJoin_Log("BroadcastSlotCounts: skipped reason=%s no lobby template",
                    reason ? reason : "-");
        return;
    }

    Broadcast_SetSlotCounts(total, used, open);
    HotJoin_Log("BroadcastSlotCounts: reason=%s total=%d used_humans=%d available_humans=%d",
                reason ? reason : "-", total, used, open);
}

typedef int  (__cdecl *EngineBool0_t)(void);
typedef void (__cdecl *EngineSaveGame_t)(int name_index);
typedef void (__cdecl *EnginePauseGame_t)(int pause);

static BOOL HotJoin_WriteCode(void* addr, const void* data, size_t len, BYTE* old_bytes) {
    DWORD old_protect;

    if (old_bytes) {
        memcpy(old_bytes, addr, len);
    }

    if (!VirtualProtect(addr, len, PAGE_EXECUTE_READWRITE, &old_protect)) {
        HotJoin_Log("WriteCode: VirtualProtect RW failed at 0x%08X len=%lu err=%lu",
                    (uintptr_t)addr, (unsigned long)len, GetLastError());
        return FALSE;
    }

    memcpy(addr, data, len);
    FlushInstructionCache(GetCurrentProcess(), addr, len);

    if (!VirtualProtect(addr, len, old_protect, &old_protect)) {
        HotJoin_Log("WriteCode: VirtualProtect restore failed at 0x%08X len=%lu err=%lu",
                    (uintptr_t)addr, (unsigned long)len, GetLastError());
        return FALSE;
    }

    return TRUE;
}

static int HotJoin_DebugReadEngineState(const char* tag) {
    uintptr_t base;
    DWORD game_started = 0;
    DWORD player_count = 0;
    DWORD game_state = 0;
    uintptr_t global_class = 0;
    int pred_a = -1;
    int pred_b = -1;
    int allowed = -1;
    uint32_t mode_tag = 0;
    char mode_text[5];

    if (!g_gamedll) {
        HotJoin_Log("%s: no game.dll", tag);
        return 0;
    }

    base = (uintptr_t)g_gamedll;
    game_started = *(DWORD*)(base + OFF_GAME_STARTED);
    player_count = *(DWORD*)(base + OFF_PLAYER_COUNT);
    game_state = *(DWORD*)(base + OFF_GAME_STATE);
    global_class = *(uintptr_t*)(base + OFF_GLOBAL_CLASS);

    mode_tag = (uint32_t)((EngineBool0_t)(base + OFF_SAVELOAD_MODE_TAG))();
    mode_text[0] = (char)(mode_tag & 0xFF);
    mode_text[1] = (char)((mode_tag >> 8) & 0xFF);
    mode_text[2] = (char)((mode_tag >> 16) & 0xFF);
    mode_text[3] = (char)((mode_tag >> 24) & 0xFF);
    mode_text[4] = '\0';

    pred_a = ((EngineBool0_t)(base + OFF_SAVELOAD_PRED_A))();
    pred_b = ((EngineBool0_t)(base + OFF_SAVELOAD_PRED_B))();
    allowed = ((EngineBool0_t)(base + OFF_SAVELOAD_ALLOWED))();

    HotJoin_Log("%s: game_started=%lu player_count=%lu game_state=0x%08lX global_class=0x%08lX "
                "inject_count=%d client_turn_queue=%u dropped=%lu mode='%s'/0x%08lX "
                "saveload_allowed=%d predA(0x53E670)=%d predB(0x53F160)=%d",
                tag, game_started, player_count, game_state, (unsigned long)global_class,
                g_inject.inject_count, (unsigned)g_inject.client_turn_count,
                (unsigned long)g_inject.client_turn_dropped,
                mode_text, (unsigned long)mode_tag, allowed, pred_a, pred_b);

    return (allowed & 0xFF)
         | ((pred_a & 0xFF) << 8)
         | ((pred_b & 0xFF) << 16);
}

// ------------------------------------------------------------------
// JASS native implementations
// All JASS natives use __cdecl convention and return int (jass integer)
// ------------------------------------------------------------------

// native HotJoin_Enable takes nothing returns nothing
static int __cdecl Native_HotJoin_Enable(void) {
    BOOL host_features_enabled;

    HotJoin_Log("NATIVE CALL: HotJoin_Enable");
    EnterCriticalSection(&g_hotjoin.lock);
    g_hotjoin.state = HOTJOIN_STATE_ENABLED;
    LeaveCriticalSection(&g_hotjoin.lock);

    host_features_enabled = HotJoin_InstallNetworkHook();
    if (!host_features_enabled) {
        int local_slot;
        InterlockedExchange(&g_runtime_role, 2);
        EnterCriticalSection(&g_hotjoin.lock);
        g_hotjoin.state = HOTJOIN_STATE_DISABLED;
        LeaveCriticalSection(&g_hotjoin.lock);
        HotJoin_Log("HotJoin_Enable: TCP listener unavailable; running as hotjoin client");
        local_slot = GameNet_GetLocalPlayerSlot();
        if (local_slot > 0) {
            // Keep the late joiner's slot as EMPTY during tick-0 map init and
            // replay catchup so map init triggers see the exact same slot state
            // as the host; CNetDataUnpackTurns restores PLAYING on the synced
            // join event turn.
            if (GameNet_SetPlayerSlotState(local_slot, 0u)) {
                HotJoin_Log("HotJoin_Enable: masked late-joiner slot=%d to EMPTY until synced join event",
                            local_slot);
            }
        }
        if (!g_host_storm_hook_installed) {
            if (StormHook_Install()) {
                g_host_storm_hook_installed = TRUE;
                HotJoin_Log("StormHook: installed on hotjoin client map path");
            } else {
                HotJoin_Log("WARNING: StormHook not installed on hotjoin client map path");
            }
        }
        return 0;
    }
    InterlockedExchange(&g_runtime_role, 1);
    HotJoin_Log("HotJoin_Enable: TCP listener active; running as hotjoin host");

    HotJoin_Log("TcpSniff: already installed at init for W3GS diagnostics");
    if (!g_host_storm_hook_installed) {
        if (StormHook_Install()) {
            g_host_storm_hook_installed = TRUE;
            HotJoin_Log("StormHook: installed on host lobby path");
        } else {
            HotJoin_Log("WARNING: StormHook not installed on host lobby path");
        }
    }

    Inject_RefreshBroadcastInfoFromStorm("HotJoin_Enable");
    Broadcast_Start();
    HotJoin_RefreshBroadcastSlotCounts("enable");
    Broadcast_SetStatus(HOTJOIN_STATUS_IN_PROGRESS);

    // Keep the old recvfrom injection path alive for single-machine tests.
    // Real LAN visibility is handled by BroadcastThread.
    {
        unsigned char gi[1024];
        int gi_len = Broadcast_BuildGameInfo(gi, sizeof(gi));
        if (gi_len > 0) {
            UdpInject_SetGameInfo(gi, gi_len);
        }
    }

    return 0;
}

// native HotJoin_Disable takes nothing returns nothing
static int __cdecl Native_HotJoin_Disable(void) {
    InterlockedExchange(&g_runtime_role, 0);
    EnterCriticalSection(&g_hotjoin.lock);
    g_hotjoin.state = HOTJOIN_STATE_DISABLED;
    LeaveCriticalSection(&g_hotjoin.lock);
    Broadcast_SetStatus(HOTJOIN_STATUS_HIDDEN);
    return 0;
}

// native HotJoin_IsEnabled takes nothing returns boolean
static int __cdecl Native_HotJoin_IsEnabled(void) {
    return (g_hotjoin.state != HOTJOIN_STATE_DISABLED) ? 1 : 0;
}

// native HotJoin_GetPendingCount takes nothing returns integer
static int __cdecl Native_HotJoin_GetPendingCount(void) {
    int count;
    EnterCriticalSection(&g_hotjoin.lock);
    count = g_hotjoin.pending_count;
    LeaveCriticalSection(&g_hotjoin.lock);
    return count;
}

// native HotJoin_GetPendingPlayerId takes integer index returns integer
// Returns the player_id of the pending player at given index, or -1
static int __cdecl Native_HotJoin_GetPendingPlayerId(int index) {
    int result = -1;
    EnterCriticalSection(&g_hotjoin.lock);
    if (index >= 0 && index < g_hotjoin.pending_count) {
        result = g_hotjoin.pending[index].player_id;
    }
    LeaveCriticalSection(&g_hotjoin.lock);
    return result;
}

// native HotJoin_GetPendingPlayerName takes integer index returns string
static int __cdecl Native_HotJoin_GetPendingPlayerName(int index) {
    const char* name = "";
    EnterCriticalSection(&g_hotjoin.lock);
    if (index >= 0 && index < g_hotjoin.pending_count) {
        name = g_hotjoin.pending[index].name;
    }
    LeaveCriticalSection(&g_hotjoin.lock);

    if (pfnStringToIndex) {
        return pfnStringToIndex(name);
    }
    return 0;
}

// native HotJoin_GetPendingPlayerWaitTime takes integer index returns integer
// Returns milliseconds since request was received
static int __cdecl Native_HotJoin_GetPendingPlayerWaitTime(int index) {
    DWORD result = 0;
    EnterCriticalSection(&g_hotjoin.lock);
    if (index >= 0 && index < g_hotjoin.pending_count) {
        result = GetTickCount() - g_hotjoin.pending[index].request_tick;
    }
    LeaveCriticalSection(&g_hotjoin.lock);
    return (int)result;
}

// native HotJoin_AcceptPlayer takes integer index returns boolean
static int __cdecl Native_HotJoin_AcceptPlayer(int index) {
    int result = 0;
    EnterCriticalSection(&g_hotjoin.lock);
    if (index >= 0 && index < g_hotjoin.pending_count) {
        g_hotjoin.pending[index].accepted = 1;
        g_hotjoin.pending[index].pending = 0;
        result = 1;
    }
    LeaveCriticalSection(&g_hotjoin.lock);
    return result;
}

// native HotJoin_DenyPlayer takes integer index returns nothing
static int __cdecl Native_HotJoin_DenyPlayer(int index) {
    EnterCriticalSection(&g_hotjoin.lock);
    if (index >= 0 && index < g_hotjoin.pending_count) {
        if (g_hotjoin.pending[index].socket != INVALID_SOCKET) {
            closesocket(g_hotjoin.pending[index].socket);
        }
        HotJoin_RemovePending(index);
    }
    LeaveCriticalSection(&g_hotjoin.lock);
    return 0;
}

// native HotJoin_SetSlotOpen takes integer slot returns nothing
static int __cdecl Native_HotJoin_SetSlotOpen(int slot) {
    int open_count;
    int valid_template_slot;

    EnterCriticalSection(&g_hotjoin.lock);
    if (slot >= 0 && slot < MAX_PLAYER_SLOTS && g_hotjoin.open_slot_count < MAX_PLAYER_SLOTS) {
        // Check if slot is already open
        int already = 0;
        for (int i = 0; i < g_hotjoin.open_slot_count; i++) {
            if (g_hotjoin.open_slots[i] == slot) {
                already = 1;
                break;
            }
        }
        if (!already) {
            g_hotjoin.open_slots[g_hotjoin.open_slot_count++] = slot;
        }
    }
    open_count = g_hotjoin.open_slot_count;
    LeaveCriticalSection(&g_hotjoin.lock);

    valid_template_slot = Inject_IsLobbyPlayerSlotOpen(slot);
    HotJoin_Log("NATIVE CALL: HotJoin_SetSlotOpen(%d) configured_open=%d template_open=%d",
                slot, open_count, valid_template_slot);
    HotJoin_RefreshBroadcastSlotCounts("set-slot-open");
    return 0;
}

// native HotJoin_SetSlotClosed takes integer slot returns nothing
static int __cdecl Native_HotJoin_SetSlotClosed(int slot) {
    int open_count;

    EnterCriticalSection(&g_hotjoin.lock);
    for (int i = 0; i < g_hotjoin.open_slot_count; i++) {
        if (g_hotjoin.open_slots[i] == slot) {
            // Shift remaining
            for (int j = i; j < g_hotjoin.open_slot_count - 1; j++) {
                g_hotjoin.open_slots[j] = g_hotjoin.open_slots[j + 1];
            }
            g_hotjoin.open_slot_count--;
            break;
        }
    }
    open_count = g_hotjoin.open_slot_count;
    LeaveCriticalSection(&g_hotjoin.lock);

    HotJoin_Log("NATIVE CALL: HotJoin_SetSlotClosed(%d) configured_open=%d",
                slot, open_count);
    HotJoin_RefreshBroadcastSlotCounts("set-slot-closed");
    return 0;
}

// native HotJoin_ResetLobbySlots takes integer slots, integer layout, integer players returns boolean
static int __cdecl Native_HotJoin_ResetLobbySlots(int slots, int layout, int players) {
    int result;

    HotJoin_Log("NATIVE CALL: HotJoin_ResetLobbySlots(slots=%d layout=%d players=%d)",
                slots, layout, players);
    result = Inject_ConfigureLobbySlots(slots, (uint8_t)layout, (uint8_t)players);
    HotJoin_RefreshBroadcastSlotCounts("reset-lobby-slots");
    return result;
}

// native HotJoin_DefineLobbySlot takes integer entry, integer pid, integer status, integer computer, integer team, integer color, integer race, integer ctype, integer handicap returns boolean
static int __cdecl Native_HotJoin_DefineLobbySlot(int entry,
                                                  int player_id,
                                                  int status,
                                                  int computer,
                                                  int team,
                                                  int color,
                                                  int race,
                                                  int computer_type,
                                                  int handicap) {
    int result;

    HotJoin_Log("NATIVE CALL: HotJoin_DefineLobbySlot(entry=%d pid=%d status=%d computer=%d team=%d color=%d race=0x%02X ctype=%d handicap=%d)",
                entry, player_id, status, computer, team, color, race,
                computer_type, handicap);
    result = Inject_SetLobbySlot(entry,
                                 (uint8_t)player_id,
                                 (uint8_t)status,
                                 (uint8_t)computer,
                                 (uint8_t)team,
                                 (uint8_t)color,
                                 (uint8_t)race,
                                 (uint8_t)computer_type,
                                 (uint8_t)handicap);
    HotJoin_RefreshBroadcastSlotCounts("define-lobby-slot");
    return result;
}

// native HotJoin_IsLobbySlotOpen takes integer slot returns boolean
static int __cdecl Native_HotJoin_IsLobbySlotOpen(int slot) {
    int result = Inject_IsLobbyPlayerSlotOpen(slot);
    HotJoin_Log("NATIVE CALL: HotJoin_IsLobbySlotOpen(%d) -> %d", slot, result);
    return result;
}

// native HotJoin_GetLobbyOpenCount takes nothing returns integer
static int __cdecl Native_HotJoin_GetLobbyOpenCount(void) {
    int open = 0;
    Inject_GetLobbySlotCounts(NULL, NULL, &open);
    return open;
}

// native HotJoin_GetLobbyUsedCount takes nothing returns integer
static int __cdecl Native_HotJoin_GetLobbyUsedCount(void) {
    int used = 0;
    Inject_GetLobbySlotCounts(NULL, &used, NULL);
    return used;
}

// native HotJoin_GetLobbyTotalSlots takes nothing returns integer
static int __cdecl Native_HotJoin_GetLobbyTotalSlots(void) {
    int total = 0;
    Inject_GetLobbySlotCounts(&total, NULL, NULL);
    return total;
}

// native HotJoin_RefreshLobbyBroadcast takes nothing returns nothing
static int __cdecl Native_HotJoin_RefreshLobbyBroadcast(void) {
    HotJoin_RefreshBroadcastSlotCounts("native-refresh");
    return 0;
}

// native HotJoin_GetVersion takes nothing returns string
static int __cdecl Native_HotJoin_GetVersion(void) {
    HotJoin_Log("NATIVE CALL: HotJoin_GetVersion");
    if (pfnStringToIndex) {
        return pfnStringToIndex(HOTJOIN_VERSION);
    }
    return 0;
}

// native HotJoin_Probe takes nothing returns nothing
static int __cdecl Native_HotJoin_Probe(void) {
    HotJoin_Log("NATIVE CALL: HotJoin_Probe");
    Inject_ProbePlayerStructures();
    HotJoin_DebugReadEngineState("HotJoin_Probe engine");
    return 0;
}

// native HotJoin_DebugCanSave takes nothing returns integer
// Return byte layout: allowed | predA<<8 | predB<<16 | setupOK<<24
static int __cdecl Native_HotJoin_DebugCanSave(void) {
    HotJoin_Log("NATIVE CALL: HotJoin_DebugCanSave");
    return HotJoin_DebugReadEngineState("DebugCanSave");
}

// native HotJoin_DebugPause takes boolean pause returns nothing
static int __cdecl Native_HotJoin_DebugPause(int pause) {
    HotJoin_Log("NATIVE CALL: HotJoin_DebugPause(%d)", pause);
    HotJoin_Log("DebugPause: direct engine PauseGame wrapper call disabled after crash; use map JASS PauseGame for testing");
    return 0;
}

// native HotJoin_DebugSaveSnapshot takes string name returns boolean
static int __cdecl Native_HotJoin_DebugSaveSnapshot(int name_index) {
    uintptr_t base;
    const char* name = NULL;
    int state_bits;
    int allowed;

    if (!g_gamedll) return 0;
    base = (uintptr_t)g_gamedll;

    if (pfnIndexToString) {
        name = pfnIndexToString(name_index);
    }
    if (!name) name = "";

    HotJoin_Log("NATIVE CALL: HotJoin_DebugSaveSnapshot(index=%d, name='%s')", name_index, name);
    state_bits = HotJoin_DebugReadEngineState("DebugSaveSnapshot before");
    allowed = state_bits & 0xFF;

    if (!allowed) {
        HotJoin_Log("DebugSaveSnapshot: NOT calling engine SaveGame, save/load gate is closed");
        return 0;
    }

    ((EngineSaveGame_t)(base + OFF_NATIVE_SAVEGAME))(name_index);
    HotJoin_Log("DebugSaveSnapshot: engine SaveGame wrapper called for '%s'", name);
    HotJoin_DebugReadEngineState("DebugSaveSnapshot after");
    return 1;
}

// native HotJoin_DebugSaveSnapshotBypass takes string name returns boolean
// Manually bypasses only the SaveGame wrapper gate for one call. Do not run from an auto timer.
static int __cdecl Native_HotJoin_DebugSaveSnapshotBypass(int name_index) {
    (void)name_index;
    HotJoin_Log("NATIVE CALL: HotJoin_DebugSaveSnapshotBypass disabled; SaveGame wrapper bypass crashed in TCPN");
    HotJoin_DebugReadEngineState("DebugSaveSnapshotBypass disabled state");
    return 0;
}

// native HotJoin_InitPipeline takes nothing returns boolean
static int __cdecl Native_HotJoin_InitPipeline(void) {
    HotJoin_Log("NATIVE CALL: HotJoin_InitPipeline");
    if (g_inject.initialized) return 1;
    return Inject_Init() ? 1 : 0;
}

// native HotJoin_ProcessTick takes nothing returns nothing
// Explicitly process injection tick from JASS timer (game thread safe)
static int __cdecl Native_HotJoin_ProcessTick(void) {
    Inject_OnGameTick();
    HotJoin_ProcessAccepted();
    return 0;
}

// native HotJoin_StartReadyPlayers takes nothing returns integer
static int __cdecl Native_HotJoin_StartReadyPlayers(void) {
    HotJoin_Log("NATIVE CALL: HotJoin_StartReadyPlayers");
    return Inject_StartReadyPlayers();
}

// native HotJoin_GetSyncSeed takes nothing returns integer
static int __cdecl Native_HotJoin_GetSyncSeed(void) {
    uint32_t seed = Inject_GetRandomSeed();
    HotJoin_Log("NATIVE CALL: HotJoin_GetSyncSeed -> 0x%08lX",
                (unsigned long)seed);
    return (int)seed;
}

// native HotJoin_IsSyncSeedReady takes nothing returns boolean
// The map MUST gate on this before SetRandomSeed(HotJoin_GetSyncSeed()):
// a 0 from GetSyncSeed means "not observed yet", not a real seed.
static int __cdecl Native_HotJoin_IsSyncSeedReady(void) {
    return Inject_HasObservedSeed();
}

// native HotJoin_GetRuntimeRole takes nothing returns integer
static int __cdecl Native_HotJoin_GetRuntimeRole(void) {
    return (int)InterlockedCompareExchange(&g_runtime_role, 0, 0);
}

// native HotJoin_GetJoinProgress takes nothing returns integer
static int __cdecl Native_HotJoin_GetJoinProgress(void) {
    return Inject_GetJoinProgress();
}

// native HotJoin_GetJoinPlayerId takes nothing returns integer
static int __cdecl Native_HotJoin_GetJoinPlayerId(void) {
    return Inject_GetJoinPlayerId();
}

// native HotJoin_PopJoinedSlot takes nothing returns integer
// Lockstep-safe: pops the next player slot (0..11) whose synced join event
// arrived in CNetDataUnpackTurns, or -1 if none. Identical on host & clients.
static int __cdecl Native_HotJoin_PopJoinedSlot(void) {
    return Inject_PopSyncedJoinedSlot();
}

// native HotJoin_OpenAllEmptySlots takes nothing returns integer
static int __cdecl Native_HotJoin_OpenAllEmptySlots(void) {
    int opened = Inject_OpenAllEmptyLobbySlots();
    HotJoin_RefreshBroadcastSlotCounts("open-all-empty");
    return opened;
}

// Cross-module accessor (see hotjoin.h) for the runtime role.
int HotJoin_GetRuntimeRoleValue(void) {
    return (int)InterlockedCompareExchange(&g_runtime_role, 0, 0);
}

void HotJoin_SetRuntimeRoleValue(int role) {
    InterlockedExchange(&g_runtime_role, (LONG)role);
    HotJoin_Log("HotJoin: runtime role set to %d", role);
}

// native HotJoin_ReportMapHash takes integer tag, integer hash, integer units, integer aux returns nothing
static int __cdecl Native_HotJoin_ReportMapHash(int tag, int hash, int units, int aux) {
    int role = (int)InterlockedCompareExchange(&g_runtime_role, 0, 0);
    HotJoin_Log("MapSync: role=%d tag=%d hash=0x%08lX units=%d aux=%d",
                role, tag, (unsigned long)(uint32_t)hash, units, aux);
    return 0;
}

// --- Phase 1 PRNG-divergence measurement (read-only, no mutation) -----------
// Fingerprint the live deterministic-PRNG state so host and joiner can be
// compared on the same tick. The PRNG (game126.c: GetRandomInt ->
// sub_6F011390(dword_6FAB73D8)) keeps its mutating state in the first 8 bytes of
// the heap object pointed to by OFF_PRNG_STATE_PTR (*(this+0) accumulator,
// *(this+4) packed rolling indices) plus a 256-byte lookup table at
// OFF_PRNG_TABLE. We hash exactly those. If host and joiner fingerprints differ
// on the same world tick, the auto-acquire desync is proven to be PRNG-phase.
static uint32_t HotJoin_FnvU32(uint32_t h, uint32_t v) {
    int i;
    for (i = 0; i < 4; i++) {
        h ^= (v & 0xFF);
        h *= 16777619u;
        v >>= 8;
    }
    return h;
}

static int HotJoin_ReadablePtr(uintptr_t addr, size_t size) {
    MEMORY_BASIC_INFORMATION mbi;
    uintptr_t end;
    if (!addr || size == 0) return 0;
    end = addr + size;
    if (end < addr) return 0;
    if (!VirtualQuery((const void*)addr, &mbi, sizeof(mbi))) return 0;
    if (mbi.State != MEM_COMMIT) return 0;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return 0;
    return end <= (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
}

// native HotJoin_PrngFingerprint takes nothing returns integer
// Returns 0 if the PRNG state is not available yet (pre-game / unreadable).
static int __cdecl Native_HotJoin_PrngFingerprint(void) {
    uintptr_t base;
    uintptr_t state_ptr;
    uintptr_t table;
    uint32_t h = 2166136261u; /* FNV offset basis */
    int i;

    if (!g_gamedll) return 0;
    base = (uintptr_t)g_gamedll;

    // The state-ptr global holds a heap pointer; guard both the global and the
    // object it points to.
    if (!HotJoin_ReadablePtr(base + OFF_PRNG_STATE_PTR, sizeof(uintptr_t))) {
        return 0;
    }
    state_ptr = *(uintptr_t*)(base + OFF_PRNG_STATE_PTR);
    if (state_ptr && HotJoin_ReadablePtr(state_ptr, 8)) {
        h = HotJoin_FnvU32(h, *(uint32_t*)(state_ptr + 0)); /* accumulator */
        h = HotJoin_FnvU32(h, *(uint32_t*)(state_ptr + 4)); /* rolling idx */
    } else {
        h = HotJoin_FnvU32(h, 0xDEAD0000u); /* mark: state not ready */
    }

    table = base + OFF_PRNG_TABLE;
    if (HotJoin_ReadablePtr(table, PRNG_TABLE_BYTES)) {
        for (i = 0; i < PRNG_TABLE_BYTES; i += 4) {
            h = HotJoin_FnvU32(h, *(uint32_t*)(table + i));
        }
    }
    return (int)h;
}

// native HotJoin_WorldSnapshotBegin takes integer tick, integer expectedUnits returns boolean
static int __cdecl Native_HotJoin_WorldSnapshotBegin(int tick, int expected_units) {
    (void)expected_units;
    memset(&g_world_build, 0, sizeof(g_world_build));
    g_world_build.active = 1;
    g_world_build.tick = tick;
    return 1;
}

// native HotJoin_WorldSnapshotUnit takes integer index, integer tag, integer owner, integer typeId, integer x10, integer y10, integer life10, integer mana10, integer orderId returns nothing
static int __cdecl Native_HotJoin_WorldSnapshotUnit(int index,
                                                    int tag,
                                                    int owner,
                                                    int type_id,
                                                    int x10,
                                                    int y10,
                                                    int life10,
                                                    int mana10,
                                                    int order_id) {
    HotJoinWorldUnit* unit;

    if (!g_world_build.active) return 0;
    if (index < 0 || index >= HOTJOIN_WORLD_MAX_UNITS) return 0;

    unit = &g_world_build.unit[index];
    unit->tag = tag;
    unit->owner = owner;
    unit->type_id = type_id;
    unit->x10 = x10;
    unit->y10 = y10;
    unit->life10 = life10;
    unit->mana10 = mana10;
    unit->order_id = order_id;
    if (index + 1 > g_world_build.units) {
        g_world_build.units = index + 1;
    }
    return 0;
}

// native HotJoin_WorldSnapshotEnd takes integer tick, integer hash, integer units returns boolean
static int __cdecl Native_HotJoin_WorldSnapshotEnd(int tick, int hash, int units) {
    FILE* f;
    int written = 0;
    int role = (int)InterlockedCompareExchange(&g_runtime_role, 0, 0);

    if (!g_world_build.active) return 0;
    if (units < 0) units = 0;
    if (units > HOTJOIN_WORLD_MAX_UNITS) units = HOTJOIN_WORLD_MAX_UNITS;
    g_world_build.tick = tick;
    g_world_build.hash = hash;
    g_world_build.units = units;
    g_world_build.active = 0;

    f = fopen(HOTJOIN_WORLD_SNAPSHOT_TMP, "w");
    if (!f) {
        HotJoin_Log("WorldSnapshot: write open failed file='%s' err=%lu",
                    HOTJOIN_WORLD_SNAPSHOT_TMP, GetLastError());
        return 0;
    }

    fprintf(f, "HJWS1 %d %d %d %lu %d\n",
            g_world_build.tick,
            g_world_build.hash,
            g_world_build.units,
            (unsigned long)GetCurrentProcessId(),
            role);
    for (int i = 0; i < g_world_build.units; i++) {
        HotJoinWorldUnit* u = &g_world_build.unit[i];
        fprintf(f, "%d %d %d %d %d %d %d %d\n",
                u->tag,
                u->owner,
                u->type_id,
                u->x10,
                u->y10,
                u->life10,
                u->mana10,
                u->order_id);
    }
    written = !ferror(f);
    fclose(f);

    if (!written) {
        HotJoin_Log("WorldSnapshot: write failed file='%s'", HOTJOIN_WORLD_SNAPSHOT_TMP);
        DeleteFileA(HOTJOIN_WORLD_SNAPSHOT_TMP);
        return 0;
    }

    if (!MoveFileExA(HOTJOIN_WORLD_SNAPSHOT_TMP,
                     HOTJOIN_WORLD_SNAPSHOT_FILE,
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        HotJoin_Log("WorldSnapshot: publish failed tmp='%s' dst='%s' err=%lu",
                    HOTJOIN_WORLD_SNAPSHOT_TMP,
                    HOTJOIN_WORLD_SNAPSHOT_FILE,
                    GetLastError());
        DeleteFileA(HOTJOIN_WORLD_SNAPSHOT_TMP);
        return 0;
    }

    HotJoin_Log("WorldSnapshot: saved tick=%d hash=0x%08lX units=%d role=%d file='%s'",
                g_world_build.tick,
                (unsigned long)(uint32_t)g_world_build.hash,
                g_world_build.units,
                role,
                HOTJOIN_WORLD_SNAPSHOT_FILE);
    return 1;
}

// native HotJoin_WorldSnapshotLoad takes nothing returns integer
static int __cdecl Native_HotJoin_WorldSnapshotLoad(void) {
    FILE* f;
    char magic[16];
    int tick;
    int hash;
    int units;
    unsigned long pid;
    int role;
    int loaded = 0;

    // Measure-only diagnostic: when snapshot apply is disabled, do not read or
    // apply the host snapshot. The map's role-2 branch then falls through to
    // HotJoin_ReportWorldHash(21), reporting the late client's natural world
    // hash so it can be compared against the host hash (tag=10). This keeps the
    // simulation untouched (no asymmetric unit mutation) for a clean RNG/state
    // divergence measurement.
    if (!Diag_EnableWorldSyncApply()) {
        static LONG logged_once = 0;
        if (InterlockedCompareExchange(&logged_once, 1, 0) == 0) {
            HotJoin_Log("WorldSnapshot: measure-only (enable_world_sync_apply=0); "
                        "client reports natural hash, snapshot not applied");
        }
        return 0;
    }

    f = fopen(HOTJOIN_WORLD_SNAPSHOT_FILE, "r");
    if (!f) {
        return 0;
    }

    if (fscanf(f, "%15s %d %d %d %lu %d",
               magic, &tick, &hash, &units, &pid, &role) != 6 ||
        strcmp(magic, "HJWS1") != 0) {
        fclose(f);
        HotJoin_Log("WorldSnapshot: invalid snapshot header file='%s'",
                    HOTJOIN_WORLD_SNAPSHOT_FILE);
        return 0;
    }

    if (units < 0) units = 0;
    if (units > HOTJOIN_WORLD_MAX_UNITS) units = HOTJOIN_WORLD_MAX_UNITS;

    memset(&g_world_loaded, 0, sizeof(g_world_loaded));
    g_world_loaded.tick = tick;
    g_world_loaded.hash = hash;
    g_world_loaded.units = units;

    for (int i = 0; i < units; i++) {
        HotJoinWorldUnit* u = &g_world_loaded.unit[i];
        if (fscanf(f, "%d %d %d %d %d %d %d %d",
                   &u->tag,
                   &u->owner,
                   &u->type_id,
                   &u->x10,
                   &u->y10,
                   &u->life10,
                   &u->mana10,
                   &u->order_id) != 8) {
            break;
        }
        loaded++;
    }
    fclose(f);
    g_world_loaded.units = loaded;

    HotJoin_Log("WorldSnapshot: loaded tick=%d hash=0x%08lX units=%d writer_pid=%lu writer_role=%d",
                g_world_loaded.tick,
                (unsigned long)(uint32_t)g_world_loaded.hash,
                g_world_loaded.units,
                pid,
                role);
    return g_world_loaded.units;
}

// native HotJoin_WorldSnapshotTick takes nothing returns integer
static int __cdecl Native_HotJoin_WorldSnapshotTick(void) {
    return g_world_loaded.tick;
}

// native HotJoin_WorldSnapshotHash takes nothing returns integer
static int __cdecl Native_HotJoin_WorldSnapshotHash(void) {
    return g_world_loaded.hash;
}

// native HotJoin_WorldSnapshotGet takes integer index, integer field returns integer
static int __cdecl Native_HotJoin_WorldSnapshotGet(int index, int field) {
    HotJoinWorldUnit* u;

    if (index < 0 || index >= g_world_loaded.units) return 0;
    u = &g_world_loaded.unit[index];

    switch (field) {
        case 0: return u->tag;
        case 1: return u->owner;
        case 2: return u->type_id;
        case 3: return u->x10;
        case 4: return u->y10;
        case 5: return u->life10;
        case 6: return u->mana10;
        case 7: return u->order_id;
        default: return 0;
    }
}

// --- Broadcast natives ---

// native HotJoin_SetBroadcastStatus takes integer status returns nothing
// 0=hidden, 1=in_progress, 2=waiting, 3=full
static int __cdecl Native_HotJoin_SetBroadcastStatus(int status) {
    HotJoin_Log("NATIVE CALL: HotJoin_SetBroadcastStatus(%d)", status);
    Broadcast_SetStatus((HotJoinBroadcastStatus)status);
    return 0;
}

// native HotJoin_SetGameName takes string name returns nothing
static int __cdecl Native_HotJoin_SetGameName(int name_index) {
    if (pfnIndexToString) {
        const char* name = pfnIndexToString(name_index);
        if (name) Broadcast_SetGameName(name);
    }
    return 0;
}

// native HotJoin_SetMapPath takes string path, integer filesize returns nothing
static int __cdecl Native_HotJoin_SetMapPath(int path_index, int filesize) {
    if (pfnIndexToString) {
        const char* path = pfnIndexToString(path_index);
        if (path) Broadcast_SetMapInfo(path, (uint32_t)filesize, 0);
    }
    return 0;
}

// native HotJoin_StartBroadcast takes nothing returns nothing
static int __cdecl Native_HotJoin_StartBroadcast(void) {
    HotJoin_Log("NATIVE CALL: HotJoin_StartBroadcast");
    Broadcast_Start();
    HotJoin_RefreshBroadcastSlotCounts("start-broadcast");
    Broadcast_SetStatus(HOTJOIN_STATUS_WAITING);
    return 0;
}

// native HotJoin_StopBroadcast takes nothing returns nothing
static int __cdecl Native_HotJoin_StopBroadcast(void) {
    Broadcast_SetStatus(HOTJOIN_STATUS_HIDDEN);
    return 0;
}

// ------------------------------------------------------------------
// Register all natives with game.dll
// native_this = ECX captured from the original InitNatives call
// ------------------------------------------------------------------
void HotJoin_RegisterNativesWithThis(void* unused) {
    (void)unused;
    if (!g_gamedll) return;

    pfnBindNative    = (BindNative_t)((uintptr_t)g_gamedll + OFF_BIND_NATIVE);
    pfnStringToIndex = (StringToJassIndex_t)((uintptr_t)g_gamedll + OFF_STRING_TO_INDEX);
    pfnIndexToString = (JassIndexToString_t)((uintptr_t)g_gamedll + OFF_INDEX_TO_STRING);

    HotJoin_Log("RegisterNatives: BindNative=0x%08X (fastcall: ECX=func, EDX=name, PUSH=proto)",
                (uintptr_t)pfnBindNative);

    // BindNative is __fastcall: ECX=func_ptr, EDX=name, stack=proto
    #define BIND(func, name, proto) pfnBindNative((func), (name), (proto))

    HotJoin_Log("RegisterNatives: calling BindNative for HotJoin_Enable...");
    BIND(Native_HotJoin_Enable,                 "HotJoin_Enable",               "()V");
    HotJoin_Log("RegisterNatives: first native OK, registering rest...");
    BIND(Native_HotJoin_Disable,                "HotJoin_Disable",              "()V");
    BIND(Native_HotJoin_IsEnabled,              "HotJoin_IsEnabled",            "()B");
    BIND(Native_HotJoin_GetPendingCount,        "HotJoin_GetPendingCount",      "()I");
    BIND(Native_HotJoin_GetPendingPlayerId,     "HotJoin_GetPendingPlayerId",   "(I)I");
    BIND(Native_HotJoin_GetPendingPlayerName,   "HotJoin_GetPendingPlayerName", "(I)S");
    BIND(Native_HotJoin_GetPendingPlayerWaitTime,"HotJoin_GetPendingPlayerWaitTime","(I)I");
    BIND(Native_HotJoin_AcceptPlayer,           "HotJoin_AcceptPlayer",         "(I)B");
    BIND(Native_HotJoin_DenyPlayer,             "HotJoin_DenyPlayer",           "(I)V");
    BIND(Native_HotJoin_SetSlotOpen,            "HotJoin_SetSlotOpen",          "(I)V");
    BIND(Native_HotJoin_SetSlotClosed,          "HotJoin_SetSlotClosed",        "(I)V");
    BIND(Native_HotJoin_ResetLobbySlots,        "HotJoin_ResetLobbySlots",      "(III)B");
    BIND(Native_HotJoin_DefineLobbySlot,        "HotJoin_DefineLobbySlot",      "(IIIIIIIII)B");
    BIND(Native_HotJoin_IsLobbySlotOpen,        "HotJoin_IsLobbySlotOpen",      "(I)B");
    BIND(Native_HotJoin_GetLobbyOpenCount,      "HotJoin_GetLobbyOpenCount",    "()I");
    BIND(Native_HotJoin_GetLobbyUsedCount,      "HotJoin_GetLobbyUsedCount",    "()I");
    BIND(Native_HotJoin_GetLobbyTotalSlots,     "HotJoin_GetLobbyTotalSlots",   "()I");
    BIND(Native_HotJoin_RefreshLobbyBroadcast,  "HotJoin_RefreshLobbyBroadcast","()V");
    BIND(Native_HotJoin_GetVersion,             "HotJoin_GetVersion",           "()S");
    BIND(Native_HotJoin_Probe,                  "HotJoin_Probe",                "()V");
    BIND(Native_HotJoin_DebugCanSave,           "HotJoin_DebugCanSave",         "()I");
    BIND(Native_HotJoin_DebugPause,             "HotJoin_DebugPause",           "(B)V");
    BIND(Native_HotJoin_DebugSaveSnapshot,      "HotJoin_DebugSaveSnapshot",    "(S)B");
    BIND(Native_HotJoin_DebugSaveSnapshotBypass,"HotJoin_DebugSaveSnapshotBypass","(S)B");
    BIND(Native_HotJoin_InitPipeline,           "HotJoin_InitPipeline",         "()B");
    BIND(Native_HotJoin_ProcessTick,            "HotJoin_ProcessTick",          "()V");
    BIND(Native_HotJoin_StartReadyPlayers,      "HotJoin_StartReadyPlayers",    "()I");
    BIND(Native_HotJoin_GetSyncSeed,            "HotJoin_GetSyncSeed",          "()I");
    BIND(Native_HotJoin_IsSyncSeedReady,        "HotJoin_IsSyncSeedReady",      "()B");
    BIND(Native_HotJoin_GetRuntimeRole,         "HotJoin_GetRuntimeRole",       "()I");
    BIND(Native_HotJoin_GetJoinProgress,        "HotJoin_GetJoinProgress",      "()I");
    BIND(Native_HotJoin_GetJoinPlayerId,        "HotJoin_GetJoinPlayerId",      "()I");
    BIND(Native_HotJoin_PopJoinedSlot,          "HotJoin_PopJoinedSlot",        "()I");
    BIND(Native_HotJoin_OpenAllEmptySlots,      "HotJoin_OpenAllEmptySlots",    "()I");
    BIND(Native_HotJoin_ReportMapHash,          "HotJoin_ReportMapHash",        "(IIII)V");
    BIND(Native_HotJoin_PrngFingerprint,        "HotJoin_PrngFingerprint",      "()I");
    BIND(Native_HotJoin_WorldSnapshotBegin,     "HotJoin_WorldSnapshotBegin",   "(II)B");
    BIND(Native_HotJoin_WorldSnapshotUnit,      "HotJoin_WorldSnapshotUnit",    "(IIIIIIIII)V");
    BIND(Native_HotJoin_WorldSnapshotEnd,       "HotJoin_WorldSnapshotEnd",     "(III)B");
    BIND(Native_HotJoin_WorldSnapshotLoad,      "HotJoin_WorldSnapshotLoad",    "()I");
    BIND(Native_HotJoin_WorldSnapshotTick,      "HotJoin_WorldSnapshotTick",    "()I");
    BIND(Native_HotJoin_WorldSnapshotHash,      "HotJoin_WorldSnapshotHash",    "()I");
    BIND(Native_HotJoin_WorldSnapshotGet,       "HotJoin_WorldSnapshotGet",     "(II)I");
    BIND(Native_HotJoin_SetBroadcastStatus,     "HotJoin_SetBroadcastStatus",   "(I)V");
    BIND(Native_HotJoin_SetGameName,            "HotJoin_SetGameName",          "(S)V");
    BIND(Native_HotJoin_SetMapPath,             "HotJoin_SetMapPath",           "(SI)V");
    BIND(Native_HotJoin_StartBroadcast,         "HotJoin_StartBroadcast",       "()V");
    BIND(Native_HotJoin_StopBroadcast,          "HotJoin_StopBroadcast",        "()V");

    #undef BIND
    HotJoin_Log("RegisterNatives: all %d natives registered", 37);
}
