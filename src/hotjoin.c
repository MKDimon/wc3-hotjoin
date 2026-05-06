#include "hotjoin.h"
#include "inject.h"
#include "broadcast.h"
#include "native_hook.h"
#include "udp_sniff.h"
#include "addresses.h"
#include <stdio.h>

// Global context
HotJoinContext g_hotjoin = {0};
HMODULE g_gamedll = NULL;

// Log file for debugging
static FILE* g_logfile = NULL;

void HotJoin_Log(const char* fmt, ...) {
    if (!g_logfile) return;
    va_list args;
    va_start(args, fmt);

    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(g_logfile, "[%02d:%02d:%02d.%03d] ",
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    vfprintf(g_logfile, fmt, args);
    fprintf(g_logfile, "\n");
    fflush(g_logfile);

    va_end(args);
}

// ------------------------------------------------------------------
// Find a free player slot from the open_slots list
// ------------------------------------------------------------------
int HotJoin_FindFreeSlot(void) {
    // Must be called with lock held
    for (int i = 0; i < g_hotjoin.open_slot_count; i++) {
        int slot = g_hotjoin.open_slots[i];
        // Check if this slot is not already assigned to a pending player
        int in_use = 0;
        for (int j = 0; j < g_hotjoin.pending_count; j++) {
            if (g_hotjoin.pending[j].player_id == slot) {
                in_use = 1;
                break;
            }
        }
        if (!in_use) return slot;
    }
    return -1;
}

// ------------------------------------------------------------------
// Remove a pending player entry (shifts array)
// ------------------------------------------------------------------
void HotJoin_RemovePending(int index) {
    // Must be called with lock held
    if (index < 0 || index >= g_hotjoin.pending_count) return;
    for (int i = index; i < g_hotjoin.pending_count - 1; i++) {
        g_hotjoin.pending[i] = g_hotjoin.pending[i + 1];
    }
    g_hotjoin.pending_count--;
}

// ------------------------------------------------------------------
// Inject an accepted player into the running game
// This is the hardest part - manipulating game.dll internal structures
// ------------------------------------------------------------------
BOOL HotJoin_InjectPlayer(PendingPlayer* player) {
    if (!g_gamedll) return FALSE;

    uintptr_t base = (uintptr_t)g_gamedll;

    DWORD* pGameStarted = (DWORD*)(base + OFF_GAME_STARTED);
    if (*pGameStarted != 1) {
        HotJoin_Log("InjectPlayer: game not started (state=%d)", *pGameStarted);
        return FALSE;
    }

    DWORD* pPlayerCount = (DWORD*)(base + OFF_PLAYER_COUNT);
    HotJoin_Log("InjectPlayer: player_count=%d, injecting '%s' to slot %d",
                *pPlayerCount, player->name, player->player_id);

    if (!g_inject.initialized) {
        HotJoin_Log("InjectPlayer: inject pipeline not initialized");
        return FALSE;
    }

    return Inject_BeginPlayerInjection(player);
}

// ------------------------------------------------------------------
// Process accepted players (called from game thread context)
// This should be hooked into the game's main loop
// ------------------------------------------------------------------
void HotJoin_ProcessAccepted(void) {
    EnterCriticalSection(&g_hotjoin.lock);

    for (int i = g_hotjoin.pending_count - 1; i >= 0; i--) {
        PendingPlayer* pp = &g_hotjoin.pending[i];

        if (pp->accepted) {
            HotJoin_InjectPlayer(pp);
            if (pp->socket != INVALID_SOCKET) {
                // Keep socket for now - will be needed for network integration
            }
            HotJoin_RemovePending(i);
        }

        // Timeout: deny after 60 seconds of no response
        if (pp->pending && (GetTickCount() - pp->request_tick > 60000)) {
            HotJoin_Log("ProcessAccepted: player '%s' timed out", pp->name);
            if (pp->socket != INVALID_SOCKET) {
                closesocket(pp->socket);
            }
            HotJoin_RemovePending(i);
        }
    }

    LeaveCriticalSection(&g_hotjoin.lock);
}

// ------------------------------------------------------------------
// Init / Shutdown
// ------------------------------------------------------------------
BOOL HotJoin_Init(void) {
    // Open log file
    g_logfile = fopen("hotjoin.log", "a");
    HotJoin_Log("=== HotJoin %s initializing ===", HOTJOIN_VERSION);

    // Find game.dll
    g_gamedll = GetModuleHandleA("game.dll");
    if (!g_gamedll) {
        HotJoin_Log("ERROR: game.dll not found");
        return FALSE;
    }
    HotJoin_Log("game.dll base = 0x%08X", (uintptr_t)g_gamedll);

    // Verify we're on 1.26a by checking base address
    if ((uintptr_t)g_gamedll != GAMEDLL_BASE) {
        HotJoin_Log("WARNING: game.dll base 0x%08X != expected 0x%08X (version mismatch?)",
                    (uintptr_t)g_gamedll, GAMEDLL_BASE);
    }

    // Initialize context
    memset(&g_hotjoin, 0, sizeof(g_hotjoin));
    InitializeCriticalSection(&g_hotjoin.lock);
    g_hotjoin.state = HOTJOIN_STATE_DISABLED;
    g_hotjoin.max_players = MAX_PLAYER_SLOTS;

    // Hook InitNatives so our natives are registered AFTER
    // game.dll fills its native table (not before, or they get wiped)
    if (!NativeHook_Install()) {
        HotJoin_Log("ERROR: failed to hook InitNatives");
        return FALSE;
    }

    // Force early InitNatives call so natives are registered BEFORE
    // the first Create Game attempt (fixes double-lobby bug)
    {
        typedef void (__cdecl *InitNatives_t)(void);
        uintptr_t addr = (uintptr_t)g_gamedll + OFF_INIT_NATIVES;
        HotJoin_Log("Forcing early InitNatives at 0x%08X", addr);
        InitNatives_t pfn = (InitNatives_t)addr;
        pfn();  // this triggers our hook which registers natives
        HotJoin_Log("Early InitNatives done");
    }

    // Install network listener
    if (!HotJoin_InstallNetworkHook()) {
        HotJoin_Log("ERROR: failed to install network hook");
        return FALSE;
    }
    HotJoin_Log("Network listener started on port %d", 6120);

    // Initialize injection pipeline (Storm.dll + game structure probing)
    if (!Inject_Init()) {
        HotJoin_Log("WARNING: Inject pipeline init failed (Storm.dll not ready?)");
        // Non-fatal: may succeed later when game is fully loaded
    }

    // UdpSniff disabled — IAT hook on sendto breaks LAN discovery
    // Need alternative approach (hook inside game.dll networking, not winsock)
    // UdpSniff_Install();

    HotJoin_Log("=== HotJoin initialized successfully ===");
    return TRUE;
}

void HotJoin_Shutdown(void) {
    HotJoin_Log("=== HotJoin shutting down ===");

    UdpSniff_Remove();
    NativeHook_Remove();
    Broadcast_Stop();
    Inject_Shutdown();
    HotJoin_RemoveNetworkHook();

    // Close any remaining pending sockets
    EnterCriticalSection(&g_hotjoin.lock);
    for (int i = 0; i < g_hotjoin.pending_count; i++) {
        if (g_hotjoin.pending[i].socket != INVALID_SOCKET) {
            closesocket(g_hotjoin.pending[i].socket);
        }
    }
    g_hotjoin.pending_count = 0;
    g_hotjoin.state = HOTJOIN_STATE_DISABLED;
    LeaveCriticalSection(&g_hotjoin.lock);

    DeleteCriticalSection(&g_hotjoin.lock);

    if (g_logfile) {
        fclose(g_logfile);
        g_logfile = NULL;
    }
}
