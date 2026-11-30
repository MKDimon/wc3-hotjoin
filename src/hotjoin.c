#include "hotjoin.h"
#include "inject.h"
#include "broadcast.h"
#include "native_hook.h"
#include "udp_sniff.h"
#include "udp_inject.h"
#include "storm_hook.h"
#include "tcp_sniff.h"
#include "diagnostics.h"
#include "addresses.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

// Global context
HotJoinContext g_hotjoin = {0};
HMODULE g_gamedll = NULL;

// Log file for debugging
static FILE* g_logfile = NULL;

void HotJoin_Log(const char* fmt, ...) {
    char msg[2048];
    char line[2300];
    SYSTEMTIME st;
    va_list args;

    if (!fmt) return;
    va_start(args, fmt);
    vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    GetLocalTime(&st);
    snprintf(line, sizeof(line),
             "[%02d:%02d:%02d.%03d pid=%lu tid=%lu] %s",
             st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
             (unsigned long)GetCurrentProcessId(),
             (unsigned long)GetCurrentThreadId(),
             msg);

    if (g_logfile) {
        fprintf(g_logfile, "%s\n", line);
        fflush(g_logfile);
    }
    Diag_LogFullLine(line);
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
        if (!in_use && !Inject_IsLobbyPlayerSlotOpen(slot)) {
            HotJoin_Log("FindFreeSlot: configured slot %d is not open in lobby template",
                        slot);
            in_use = 1;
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
    Diag_Init();
    // Open log file
    g_logfile = fopen("hotjoin.log", "a");
    HotJoin_Log("=== HotJoin %s initializing ===", HOTJOIN_VERSION);
    HotJoin_Log("Build fingerprint: version=%s build=%s %s mode=%s config='%s' trace='%s'",
                HOTJOIN_VERSION,
                __DATE__, __TIME__,
                Diag_ModeName(),
                Diag_Config()->config_path,
                Diag_Config()->trace_dir);
    Diag_SetPhase("INIT");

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

    // Initialize injection pipeline (Storm.dll + game structure probing)
    if (!Inject_Init()) {
        HotJoin_Log("WARNING: Inject pipeline init failed (Storm.dll not ready?)");
        // Non-fatal: may succeed later when game is fully loaded
    }

    // Initialize the broadcast lock BEFORE installing any hook that writes
    // g_broadcast (UdpSniff's sendto capture). Otherwise Broadcast_Lock is a
    // no-op until JASS calls Broadcast_Start, and the capture hook races the
    // JASS-thread Storm refresh on the same fields (H2).
    Broadcast_InitLock();

    // The late-join lobby path currently depends on these hooks already being
    // active on the joining client before it sends REQJOIN. Without this, WC3
    // accepts MAPSIZE/PONG and then self-leaves with PLAYERLEAVE_LOST.
    if (!StormHook_Install()) {
        HotJoin_Log("WARNING: StormHook not installed at init");
    }

    if (!TcpSniff_Install()) {
        HotJoin_Log("WARNING: TcpSniff not installed at init");
    }

    // Hook recvfrom to inject GAMEINFO into WC3's receive buffer
    UdpSniff_Install();
    UdpInject_Install();

    HotJoin_Log("=== HotJoin initialized successfully ===");
    return TRUE;
}

void HotJoin_Shutdown(void) {
    Diag_SetPhase("SHUTDOWN");
    HotJoin_Log("=== HotJoin shutting down ===");

    UdpInject_Remove();
    UdpSniff_Remove();
    TcpSniff_Remove();
    StormHook_Remove();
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
    Diag_Shutdown();
}
