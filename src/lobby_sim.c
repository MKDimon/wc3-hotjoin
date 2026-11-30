#include "lobby_sim.h"
#include "broadcast.h"
#include "addresses.h"
#include <string.h>

extern void HotJoin_Log(const char* fmt, ...);

void LobbySim_Init(LobbySimContext* ctx, SOCKET sock, uint8_t pid, uint8_t slot) {
    memset(ctx, 0, sizeof(LobbySimContext));
    ctx->socket = sock;
    ctx->pid = pid;
    ctx->slot = slot;
    ctx->state = LOBBY_STATE_CONNECTED;
    ctx->state_tick = GetTickCount();
    ctx->host_counter = g_broadcast.host_counter;
    ctx->entry_key = g_broadcast.host_counter ^ 0xDEADBEEF;
}

// Try to receive a W3GS packet (non-blocking)
// Returns packet length, 0 if no data, -1 on error
static int LobbySim_Recv(LobbySimContext* ctx, uint8_t* buf, int bufsize) {
    u_long avail = 0;
    ioctlsocket(ctx->socket, FIONREAD, &avail);
    if (avail == 0) return 0;

    int received = recv(ctx->socket, (char*)buf,
                        (int)(avail < (u_long)bufsize ? avail : (u_long)bufsize), 0);
    if (received <= 0) return -1;
    return received;
}

static BOOL LobbySim_Send(LobbySimContext* ctx, const uint8_t* data, int len) {
    int sent = send(ctx->socket, (const char*)data, len, 0);
    return (sent == len);
}

// ------------------------------------------------------------------
// State machine: runs one step per call
// ------------------------------------------------------------------
BOOL LobbySim_Process(LobbySimContext* ctx) {
    uint8_t buf[1024];
    uint8_t pkt[512];
    int received;
    DWORD elapsed = GetTickCount() - ctx->state_tick;

    switch (ctx->state) {

    // ---- CONNECTED: wait for W3GS_REQJOIN from client ----
    case LOBBY_STATE_CONNECTED:
        received = LobbySim_Recv(ctx, buf, sizeof(buf));
        if (received < 0) { ctx->state = LOBBY_STATE_ERROR; return FALSE; }
        if (received == 0) {
            if (elapsed > 10000) { ctx->state = LOBBY_STATE_ERROR; return FALSE; }
            return TRUE;
        }

        if (buf[0] == 0xF7 && buf[1] == W3GS_REQJOIN && received >= 20) {
            // Parse player name from REQJOIN (starts at offset 19)
            int name_pos = 19;
            int name_len = 0;
            while (name_pos + name_len < received && buf[name_pos + name_len] != 0 && name_len < 31) {
                name_len++;
            }
            memcpy(ctx->name, buf + name_pos, name_len);
            ctx->name[name_len] = 0;

            HotJoin_Log("LobbySim: REQJOIN from '%s'", ctx->name);

            // Build slot array for SLOTINFOJOIN
            // Minimal: just the new player's slot marked as occupied
            SlotData slots[MAX_PLAYER_SLOTS];
            memset(slots, 0, sizeof(slots));

            // Fill existing player slots as occupied (simplified)
            // The new player's slot:
            slots[ctx->slot].player_id = ctx->pid;
            slots[ctx->slot].download_status = 255; // fully loaded
            slots[ctx->slot].slot_status = 2; // occupied
            slots[ctx->slot].computer = 0; // human
            slots[ctx->slot].team = 0;
            slots[ctx->slot].color = ctx->slot;
            slots[ctx->slot].race = 0x20; // random
            slots[ctx->slot].computer_type = 0;
            slots[ctx->slot].handicap = 100;

            W3GSSockAddr ext_addr = {0};
            ext_addr.sin_family = AF_INET;

            int pkt_len = Packets_BuildSlotInfoJoin(
                pkt, sizeof(pkt),
                slots, MAX_PLAYER_SLOTS,
                GetTickCount(), // random seed
                1,              // layout: custom forces
                MAX_PLAYER_SLOTS,
                ctx->pid,
                &ext_addr
            );

            if (pkt_len > 0) {
                LobbySim_Send(ctx, pkt, pkt_len);
                HotJoin_Log("LobbySim: sent SLOTINFOJOIN (pid=%d)", ctx->pid);
            }

            ctx->state = LOBBY_STATE_JOINED;
            ctx->state_tick = GetTickCount();
        }
        break;

    // ---- JOINED: send map check ----
    case LOBBY_STATE_JOINED:
        // Small delay to let client process SLOTINFOJOIN
        if (elapsed > 200) {
            // Send MAPCHECK
            EnterCriticalSection(&g_broadcast.lock);
            int pkt_len = Packets_BuildMapCheck(
                pkt, sizeof(pkt),
                g_broadcast.map_path,
                g_broadcast.map_size,
                0,
                g_broadcast.map_crc,
                g_broadcast.map_sha1
            );
            LeaveCriticalSection(&g_broadcast.lock);

            if (pkt_len > 0) {
                LobbySim_Send(ctx, pkt, pkt_len);
                HotJoin_Log("LobbySim: sent MAPCHECK");
            }

            ctx->state = LOBBY_STATE_MAP_CHECK;
            ctx->state_tick = GetTickCount();
        }
        break;

    // ---- MAP_CHECK: wait for MAPSIZE response ----
    case LOBBY_STATE_MAP_CHECK:
        received = LobbySim_Recv(ctx, buf, sizeof(buf));
        if (received < 0) { ctx->state = LOBBY_STATE_ERROR; return FALSE; }

        if (received > 0) {
            // Parse packets - look for MAPSIZE (0x42)
            int off = 0;
            while (off + 4 <= received) {
                if (buf[off] != 0xF7) break;
                uint8_t pkt_id = buf[off + 1];
                uint16_t pkt_len = *(uint16_t*)(buf + off + 2);
                if (off + pkt_len > received) break;

                if (pkt_id == W3GS_MAPSIZE) {
                    HotJoin_Log("LobbySim: got MAPSIZE response");
                    // Client has the map, proceed to countdown
                    ctx->state = LOBBY_STATE_COUNTDOWN;
                    ctx->state_tick = GetTickCount();
                }
                off += pkt_len;
            }
        }

        if (elapsed > 30000) {
            HotJoin_Log("LobbySim: MAPCHECK timeout");
            ctx->state = LOBBY_STATE_ERROR;
            return FALSE;
        }
        break;

    // ---- COUNTDOWN: send countdown start + end ----
    case LOBBY_STATE_COUNTDOWN: {
        // W3GS_COUNTDOWN_START (0x0A): header only, 4 bytes
        uint8_t countdown_start[4] = { 0xF7, W3GS_COUNTDOWN_START, 0x04, 0x00 };
        LobbySim_Send(ctx, countdown_start, 4);

        // Brief pause simulated by state machine
        // W3GS_COUNTDOWN_END (0x0B): header only, 4 bytes
        uint8_t countdown_end[4] = { 0xF7, W3GS_COUNTDOWN_END, 0x04, 0x00 };
        LobbySim_Send(ctx, countdown_end, 4);

        HotJoin_Log("LobbySim: sent COUNTDOWN_START + COUNTDOWN_END");

        ctx->state = LOBBY_STATE_LOADING;
        ctx->state_tick = GetTickCount();
        break;
    }

    // ---- LOADING: wait for GAMELOADED_SELF ----
    case LOBBY_STATE_LOADING:
        received = LobbySim_Recv(ctx, buf, sizeof(buf));
        if (received < 0) { ctx->state = LOBBY_STATE_ERROR; return FALSE; }

        if (received > 0) {
            int off = 0;
            while (off + 4 <= received) {
                if (buf[off] != 0xF7) break;
                uint8_t pkt_id = buf[off + 1];
                uint16_t pkt_len = *(uint16_t*)(buf + off + 2);
                if (off + pkt_len > received) break;

                if (pkt_id == W3GS_GAMELOADED_SELF) {
                    HotJoin_Log("LobbySim: client finished loading!");

                    // Send PLAYERLOADED for all existing players
                    // so the client knows everyone is "ready"
                    for (int p = 1; p <= MAX_PLAYER_SLOTS; p++) {
                        uint8_t loaded[5] = { 0xF7, W3GS_PLAYERLOADED, 0x05, 0x00, (uint8_t)p };
                        LobbySim_Send(ctx, loaded, 5);
                    }

                    ctx->state = LOBBY_STATE_LOADED;
                    ctx->state_tick = GetTickCount();
                }
                off += pkt_len;
            }
        }

        if (elapsed > 120000) { // 2 min timeout for loading
            HotJoin_Log("LobbySim: loading timeout");
            ctx->state = LOBBY_STATE_ERROR;
            return FALSE;
        }
        break;

    // ---- LOADED: transition to in-game ----
    case LOBBY_STATE_LOADED:
        // Small delay then mark as in-game
        if (elapsed > 500) {
            HotJoin_Log("LobbySim: player '%s' (pid=%d) is now IN GAME",
                        ctx->name, ctx->pid);
            ctx->state = LOBBY_STATE_IN_GAME;
            ctx->state_tick = GetTickCount();

            // Start sending empty actions to keep the client alive
            // (real actions will be forwarded by the inject system)
            int pkt_len = Packets_BuildEmptyAction(pkt, sizeof(pkt), 100);
            if (pkt_len > 0) {
                LobbySim_Send(ctx, pkt, pkt_len);
            }
        }
        break;

    // ---- IN_GAME: handled by inject system, just forward ticks ----
    case LOBBY_STATE_IN_GAME:
        // This state is managed by Inject_OnGameTick
        // Here we just keep the connection alive with periodic empty actions
        // if the inject system hasn't taken over yet
        if (elapsed > 100) {
            int pkt_len = Packets_BuildEmptyAction(pkt, sizeof(pkt), 100);
            if (pkt_len > 0) {
                LobbySim_Send(ctx, pkt, pkt_len);
            }
            ctx->state_tick = GetTickCount();

            // Drain any incoming packets to prevent buffer overflow
            received = LobbySim_Recv(ctx, buf, sizeof(buf));
            if (received < 0) { ctx->state = LOBBY_STATE_ERROR; return FALSE; }
        }
        break;

    case LOBBY_STATE_ERROR:
        return FALSE;
    }

    return TRUE;
}
