#include "inject.h"
#include <stdio.h>

InjectPipeline g_inject = {0};

extern void HotJoin_Log(const char* fmt, ...);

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
        ctx->pending->name,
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

// ------------------------------------------------------------------
// Begin injection of an accepted player
// This is the main entry point called from HotJoin_ProcessAccepted
// ------------------------------------------------------------------
BOOL Inject_BeginPlayerInjection(PendingPlayer* player) {
    if (g_inject.inject_count >= HOTJOIN_MAX_PENDING) {
        HotJoin_Log("BeginPlayerInjection: too many concurrent injections");
        return FALSE;
    }

    InjectContext* ctx = &g_inject.players[g_inject.inject_count];
    memset(ctx, 0, sizeof(InjectContext));

    ctx->pending = player;
    ctx->assigned_pid = (uint8_t)(player->player_id + 1); // PIDs are 1-based in W3GS
    ctx->assigned_slot = (uint8_t)player->player_id;
    ctx->team = 0;
    ctx->color = (uint8_t)player->player_id;
    ctx->race = 0x20; // Random
    ctx->game_socket = player->socket;
    ctx->is_loading = TRUE;
    ctx->is_active = FALSE;
    ctx->inject_tick = GetTickCount();
    ctx->join_counter = GetTickCount(); // unique counter

    // Build sockaddr structures
    ctx->external_addr.sin_family = AF_INET;
    ctx->external_addr.sin_port = htons(player->external_port);
    ctx->external_addr.sin_addr = player->external_ip;

    ctx->internal_addr.sin_family = AF_INET;
    ctx->internal_addr.sin_port = htons(player->internal_port);
    ctx->internal_addr.sin_addr = player->internal_ip;

    HotJoin_Log("BeginPlayerInjection: player='%s' pid=%d slot=%d",
                player->name, ctx->assigned_pid, ctx->assigned_slot);

    // Step 1: Update our cached slot state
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

    // Skip Storm calls (wrong calling convention crashes)
    // Just send lobby flow directly to the new player's TCP socket

    // Send SlotInfoJoin to the new player
    {
        uint8_t buf[512];
        int pkt_len = Packets_BuildSlotInfoJoin(
            buf, sizeof(buf),
            g_inject.slots, g_inject.num_slots,
            g_inject.random_seed, g_inject.slot_layout,
            g_inject.num_player_slots,
            ctx->assigned_pid,
            &ctx->external_addr
        );
        if (pkt_len > 0 && ctx->game_socket != INVALID_SOCKET) {
            send(ctx->game_socket, (char*)buf, pkt_len, 0);
            HotJoin_Log("BeginPlayerInjection: sent SLOTINFOJOIN (%d bytes)", pkt_len);
        }
    }

    // Send PlayerInfo for the host (player 0)
    {
        uint8_t buf[512];
        W3GSSockAddr zero_addr = {0};
        zero_addr.sin_family = AF_INET;
        int pkt_len = Packets_BuildPlayerInfo(
            buf, sizeof(buf), 1, 1, "Host", &zero_addr, &zero_addr);
        if (pkt_len > 0 && ctx->game_socket != INVALID_SOCKET) {
            send(ctx->game_socket, (char*)buf, pkt_len, 0);
            HotJoin_Log("BeginPlayerInjection: sent host PLAYERINFO");
        }
    }

    g_inject.inject_count++;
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
    for (int i = 0; i < g_inject.inject_count; i++) {
        InjectContext* ctx = &g_inject.players[i];

        if (ctx->is_loading && !ctx->is_active) {
            DWORD elapsed = GetTickCount() - ctx->inject_tick;

            // Phase 1 (0-500ms): send MAPCHECK
            if (elapsed > 500 && !(ctx->inject_tick & 0x80000000)) {
                // Mark that we sent mapcheck (use high bit of inject_tick as flag)
                ctx->inject_tick |= 0x80000000;
                if (ctx->game_socket != INVALID_SOCKET) {
                    // COUNTDOWN_START
                    uint8_t cs[4] = {0xF7, 0x0A, 0x04, 0x00};
                    send(ctx->game_socket, (char*)cs, 4, 0);
                    // COUNTDOWN_END
                    uint8_t ce[4] = {0xF7, 0x0B, 0x04, 0x00};
                    send(ctx->game_socket, (char*)ce, 4, 0);
                    HotJoin_Log("OnGameTick: sent COUNTDOWN to pid=%d", ctx->assigned_pid);
                }
            }

            // Phase 2 (2s): send PLAYERLOADED and go active
            elapsed = GetTickCount() - (ctx->inject_tick & 0x7FFFFFFF);
            if (elapsed > 2000) {
                if (ctx->game_socket != INVALID_SOCKET) {
                    for (int p = 1; p <= 12; p++) {
                        uint8_t loaded_pkt[5] = {0xF7, 0x08, 0x05, 0x00, (uint8_t)p};
                        send(ctx->game_socket, (char*)loaded_pkt, 5, 0);
                    }
                }
                ctx->is_loading = FALSE;
                ctx->is_active = TRUE;
                HotJoin_Log("OnGameTick: player '%s' (pid=%d) now active",
                            ctx->pending->name, ctx->assigned_pid);
            }
        }

        if (ctx->is_active) {
            // Send empty actions every ~150ms to keep client in lockstep
            DWORD now = GetTickCount();
            DWORD last = ctx->inject_tick & 0x7FFFFFFF;
            if (now - last > 150) {
                ctx->inject_tick = (ctx->inject_tick & 0x80000000) | (now & 0x7FFFFFFF);
                if (ctx->game_socket != INVALID_SOCKET) {
                    uint8_t empty[6] = {0xF7, 0x0C, 0x06, 0x00, 0x64, 0x00}; // interval=100ms
                    send(ctx->game_socket, (char*)empty, 6, 0);
                }
            }
            // Forward any actions from the new player's socket into the game
            if (ctx->game_socket != INVALID_SOCKET) {
                // Non-blocking check for data from the new player
                u_long available = 0;
                ioctlsocket(ctx->game_socket, FIONREAD, &available);

                if (available > 0) {
                    uint8_t recv_buf[4096];
                    int received = recv(ctx->game_socket, (char*)recv_buf,
                                       (int)(available < sizeof(recv_buf) ? available : sizeof(recv_buf)), 0);

                    if (received > 0) {
                        // Parse W3GS packets from the new player
                        int offset = 0;
                        while (offset + 4 <= received) {
                            if (recv_buf[offset] != 0xF7) break;
                            uint16_t pkt_len = *(uint16_t*)(recv_buf + offset + 2);
                            if (offset + pkt_len > received) break;

                            uint8_t pkt_id = recv_buf[offset + 1];

                            switch (pkt_id) {
                            case W3GS_OUTGOING_ACTION: {
                                // Player's game action - inject into the turn system
                                // The action data starts at offset+4, length = pkt_len-4
                                HotJoin_Log("OnGameTick: got action from pid=%d (%d bytes)",
                                            ctx->assigned_pid, pkt_len);
                                // TODO: Inject this action into the current turn
                                // via Storm.SendTurn or by hooking SNetReceiveTurns
                                break;
                            }
                            case W3GS_OUTGOING_KEEPALIVE: {
                                // Acknowledge - update turn counter
                                g_inject.current_turn++;
                                break;
                            }
                            case W3GS_CHAT_TO_HOST: {
                                // Forward chat to all players
                                HotJoin_Log("OnGameTick: chat from pid=%d", ctx->assigned_pid);
                                break;
                            }
                            case W3GS_PONG_TO_HOST: {
                                // Ping response - ignore
                                break;
                            }
                            default:
                                HotJoin_Log("OnGameTick: unknown packet 0x%02X from pid=%d",
                                            pkt_id, ctx->assigned_pid);
                                break;
                            }

                            offset += pkt_len;
                        }
                    } else if (received == 0) {
                        // Connection closed
                        HotJoin_Log("OnGameTick: player '%s' disconnected", ctx->pending->name);
                        closesocket(ctx->game_socket);
                        ctx->game_socket = INVALID_SOCKET;
                        ctx->is_active = FALSE;
                    }
                }

                // Forward game turns to this player
                // The game sends W3GS_INCOMING_ACTION to all players each turn
                // We need to relay these to our hot-joined player too
            }
        }
    }
}

// ------------------------------------------------------------------
// Init / Shutdown
// ------------------------------------------------------------------
BOOL Inject_Init(void) {
    memset(&g_inject, 0, sizeof(g_inject));

    // Initialize Storm API
    if (!Storm_Init(&g_inject.storm)) {
        HotJoin_Log("Inject_Init: Storm.dll API init failed");
        return FALSE;
    }
    HotJoin_Log("Inject_Init: Storm.dll API initialized");
    HotJoin_Log("  SendMessage  = 0x%08X", (uintptr_t)g_inject.storm.SendMessage);
    HotJoin_Log("  ReceiveTurns = 0x%08X", (uintptr_t)g_inject.storm.ReceiveTurns);
    HotJoin_Log("  SendTurn     = 0x%08X", (uintptr_t)g_inject.storm.SendTurn);
    HotJoin_Log("  GetNumPlayers= 0x%08X", (uintptr_t)g_inject.storm.GetNumPlayers);

    // Default slot setup (will be overwritten when game state is read)
    g_inject.num_slots = MAX_PLAYER_SLOTS;
    g_inject.slot_layout = 1; // CustomForces
    g_inject.num_player_slots = MAX_PLAYER_SLOTS;
    g_inject.turn_interval_ms = 150;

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
    }
    g_inject.inject_count = 0;
    g_inject.initialized = FALSE;
}
