#pragma once
#include <stdint.h>

// Promotes an already-loaded hotjoin client from our fake W3GS flow into
// WC3's live CGameWar3 player table.
int GameNet_RegisterLatePlayer(uint8_t player_id,
                               uint8_t team,
                               uint8_t color,
                               uint8_t race,
                               const char* name);

// Feeds a W3GS_OUTGOING_ACTION payload (CRC32 + action bytes, without the
// W3GS header) into WC3's internal NetRouter turn queue.
int GameNet_InjectClientTurn(uint8_t player_id,
                             const uint8_t* outgoing_payload,
                             uint16_t outgoing_payload_len,
                             uint16_t interval_ms);

// Diagnostic: ask CNetData to wait for a player during the hotjoin sync
// barrier. This should freeze host lockstep if the field is the normal
// "waiting for player" marker.
int GameNet_SetWaitingPlayer(uint8_t player_id,
                             int enable,
                             const char* name,
                             const char* reason);

// Returns local CGameWar3 player slot index (0..11), or -1 if unavailable.
int GameNet_GetLocalPlayerSlot(void);

// Sets CPlayerWar3->slot_state (0=EMPTY, 1=PLAYING, 2=LEFT) for player_slot (0..11).
int GameNet_SetPlayerSlotState(int player_slot, uint32_t slot_state);

// Calls Game.dll's internal SaveGameCore (0x3AF8D0) silently (show_ui=0) on
// the game thread to write a full engine+JASS .w3z checkpoint in multiplayer.
int GameNet_SaveCheckpointW3Z(const char* rel_path);
