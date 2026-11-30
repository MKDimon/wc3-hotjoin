#pragma once
#include <winsock2.h>
#include <windows.h>
#include <stdint.h>
#include "addresses.h"

#define HOTJOIN_VERSION "0.1.0"
#define HOTJOIN_MAX_PENDING 4

typedef enum {
    HOTJOIN_STATE_DISABLED = 0,
    HOTJOIN_STATE_ENABLED,
    HOTJOIN_STATE_WAITING_ACCEPT
} HotJoinState;

typedef struct {
    int      player_id;        // assigned slot index (0-11)
    char     name[32];         // player name
    uint32_t external_ip;
    uint16_t external_port;
    uint32_t internal_ip;
    uint16_t internal_port;
    SOCKET   socket;           // TCP connection socket
    int      pending;          // 1 = waiting for JASS accept/deny
    int      accepted;         // 1 = JASS accepted this player
    DWORD    request_tick;     // GetTickCount() when request arrived
} PendingPlayer;

typedef struct {
    HotJoinState   state;
    PendingPlayer  pending[HOTJOIN_MAX_PENDING];
    int            pending_count;
    int            max_players;         // map author's limit
    int            open_slots[MAX_PLAYER_SLOTS]; // which slots are open for hot-join
    int            open_slot_count;
    CRITICAL_SECTION lock;
} HotJoinContext;

// Global context
extern HotJoinContext g_hotjoin;
extern HMODULE g_gamedll;

// Core functions
BOOL  HotJoin_Init(void);
void  HotJoin_Shutdown(void);
int   HotJoin_FindFreeSlot(void);
BOOL  HotJoin_HandleJoinRequest(const uint8_t* packet, int len, SOCKET sock);
BOOL  HotJoin_InjectPlayer(PendingPlayer* player);
void  HotJoin_RemovePending(int index);

// Network hook
BOOL  HotJoin_InstallNetworkHook(void);
void  HotJoin_RemoveNetworkHook(void);

// JASS native registration
void  HotJoin_RegisterNatives(void);

// Runtime role: 0=unknown, 1=host, 2=hotjoin client. Cross-module accessor
// (the backing state is private to natives.c).
int   HotJoin_GetRuntimeRoleValue(void);
void  HotJoin_SetRuntimeRoleValue(int role);

// Logging (used across modules)
void  HotJoin_Log(const char* fmt, ...);

// Process accepted players in game thread context
void  HotJoin_ProcessAccepted(void);
