#pragma once
#include "hotjoin.h"
#include "packets.h"

// Simulates the lobby→loading→game flow for a joining player
// so their vanilla WC3 client transitions into gameplay

// Lobby simulation states
typedef enum {
    LOBBY_STATE_CONNECTED = 0,     // TCP connected, waiting for REQJOIN
    LOBBY_STATE_JOINED,            // REQJOIN received, sent SLOTINFOJOIN
    LOBBY_STATE_MAP_CHECK,         // Sent MAPCHECK, waiting for MAPSIZE reply
    LOBBY_STATE_COUNTDOWN,         // Sent COUNTDOWN_START + COUNTDOWN_END
    LOBBY_STATE_LOADING,           // Client is loading the map
    LOBBY_STATE_LOADED,            // Client sent GAMELOADED_SELF
    LOBBY_STATE_IN_GAME,           // Fully in game, receiving ticks
    LOBBY_STATE_ERROR
} LobbySimState;

typedef struct {
    LobbySimState state;
    SOCKET        socket;
    uint8_t       pid;             // assigned player ID (1-based)
    uint8_t       slot;            // assigned slot (0-based)
    char          name[32];
    DWORD         state_tick;      // when current state was entered
    uint32_t      entry_key;
    uint32_t      host_counter;
} LobbySimContext;

// Run the lobby simulation state machine for one player
// Returns TRUE if still active, FALSE if should be removed
BOOL LobbySim_Process(LobbySimContext* ctx);

// Initialize a lobby sim context after TCP accept
void LobbySim_Init(LobbySimContext* ctx, SOCKET sock, uint8_t pid, uint8_t slot);
