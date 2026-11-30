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
