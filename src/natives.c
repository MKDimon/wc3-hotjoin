#include "hotjoin.h"
#include "inject.h"
#include "broadcast.h"
#include "udp_sniff.h"
#include "udp_inject.h"
#include "addresses.h"
#include <stdio.h>

// BindNative is __fastcall:
//   ECX = native function pointer (implementation)
//   EDX = name string
//   stack arg = prototype string
typedef void (__fastcall *BindNative_t)(void* func, const char* name, const char* prototype);

// JASS string conversion types (also likely thiscall)
typedef int (__cdecl *StringToJassIndex_t)(const char* str);
typedef const char* (__cdecl *JassIndexToString_t)(int index);

static BindNative_t       pfnBindNative = NULL;
static StringToJassIndex_t pfnStringToIndex = NULL;
static JassIndexToString_t pfnIndexToString = NULL;

// ------------------------------------------------------------------
// JASS native implementations
// All JASS natives use __cdecl convention and return int (jass integer)
// ------------------------------------------------------------------

// native HotJoin_Enable takes nothing returns nothing
static int __cdecl Native_HotJoin_Enable(void) {
    HotJoin_Log("NATIVE CALL: HotJoin_Enable");
    EnterCriticalSection(&g_hotjoin.lock);
    g_hotjoin.state = HOTJOIN_STATE_ENABLED;
    LeaveCriticalSection(&g_hotjoin.lock);

    // Inject GAMEINFO into recvfrom so other WC3 instances see us in LAN
    // Using captured REAL WC3 GAMEINFO bytes with modified port
    static unsigned char gi[] = {
        0xF7, 0x30, 0x8B, 0x00, 0x50, 0x58, 0x33, 0x57,
        0x1A, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
        0x3E, 0xD4, 0x59, 0x80, 0xD0, 0x98, 0xD0, 0xB3,
        0xD1, 0x80, 0xD0, 0xB0, 0x20, 0x28, 0x4D, 0x4B,
        0x44, 0x69, 0x6D, 0x6F, 0x6E, 0x32, 0x29, 0x00,
        0x00, 0x01, 0x03, 0x49, 0x07, 0x01, 0x01, 0x41,
        0x01, 0xE1, 0x41, 0x01, 0x07, 0x23, 0xE9, 0xE9,
        0x4D, 0x8B, 0x61, 0x71, 0x73, 0x5D, 0x29, 0x33,
        0x29, 0xF7, 0x4F, 0x67, 0x73, 0x65, 0x4D, 0x6F,
        0x75, 0x71, 0x6F, 0x65, 0x2F, 0x77, 0x33, 0x6D,
        0x01, 0x77, 0x4D, 0x4B, 0x45, 0x69, 0x6D, 0x6F,
        0x6F, 0x51, 0x33, 0x01, 0x01, 0x2D, 0x25, 0xBD,
        0x73, 0x23, 0x0B, 0x7D, 0x29, 0x93, 0x61, 0x61,
        0x6F, 0x67, 0xE3, 0x63, 0x27, 0x0B, 0x3D, 0xC5,
        0xE1, 0x01, 0xE3, 0x05, 0x00, 0x02, 0x00, 0x00,
        0x00, 0x09, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
        0x00, 0x02, 0x00, 0x00, 0x00, 0x0C, 0x00, 0x00,
        0x00, 0x05, 0x00
    };
    // Set unique host counter
    *(uint32_t*)(gi + 12) = 888;
    // Set port to 6120
    *(uint16_t*)(gi + sizeof(gi) - 2) = 6120;
    UdpInject_SetGameInfo(gi, sizeof(gi));

    return 0;
}

// native HotJoin_Disable takes nothing returns nothing
static int __cdecl Native_HotJoin_Disable(void) {
    EnterCriticalSection(&g_hotjoin.lock);
    g_hotjoin.state = HOTJOIN_STATE_DISABLED;
    LeaveCriticalSection(&g_hotjoin.lock);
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
    LeaveCriticalSection(&g_hotjoin.lock);
    return 0;
}

// native HotJoin_SetSlotClosed takes integer slot returns nothing
static int __cdecl Native_HotJoin_SetSlotClosed(int slot) {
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
    LeaveCriticalSection(&g_hotjoin.lock);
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
    BIND(Native_HotJoin_GetVersion,             "HotJoin_GetVersion",           "()S");
    BIND(Native_HotJoin_Probe,                  "HotJoin_Probe",                "()V");
    BIND(Native_HotJoin_InitPipeline,           "HotJoin_InitPipeline",         "()B");
    BIND(Native_HotJoin_ProcessTick,            "HotJoin_ProcessTick",          "()V");
    BIND(Native_HotJoin_SetBroadcastStatus,     "HotJoin_SetBroadcastStatus",   "(I)V");
    BIND(Native_HotJoin_SetGameName,            "HotJoin_SetGameName",          "(S)V");
    BIND(Native_HotJoin_SetMapPath,             "HotJoin_SetMapPath",           "(SI)V");
    BIND(Native_HotJoin_StartBroadcast,         "HotJoin_StartBroadcast",       "()V");
    BIND(Native_HotJoin_StopBroadcast,          "HotJoin_StopBroadcast",        "()V");

    #undef BIND
    HotJoin_Log("RegisterNatives: all %d natives registered", 20);
}
