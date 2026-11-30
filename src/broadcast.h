#pragma once
#include "hotjoin.h"
#include "packets.h"

// Game status shown in LAN browser
typedef enum {
    HOTJOIN_STATUS_HIDDEN = 0,      // don't broadcast
    HOTJOIN_STATUS_IN_PROGRESS,     // "[HotJoin] MapName - Game In Progress"
    HOTJOIN_STATUS_WAITING,         // "[HotJoin] MapName - Waiting for Players"
    HOTJOIN_STATUS_FULL             // "[HotJoin] MapName - Full"
} HotJoinBroadcastStatus;

typedef struct {
    HANDLE              thread;
    volatile BOOL       running;
    SOCKET              udp_socket;

    HotJoinBroadcastStatus status;
    char                game_name[128];    // displayed in LAN browser
    char                host_player_name[64];
    char                map_path[260];     // e.g. "Maps\Download\MyMap.w3x"
    uint32_t            map_size;
    uint32_t            map_crc;
    uint32_t            map_sha1[5];
    uint32_t            host_counter;      // unique game ID

    int                 slots_total;
    int                 slots_used;        // occupied human slots
    int                 slots_open;        // GAMEINFO/REFRESHGAME SlotsAvailable: total human capacity

    uint16_t            game_port;         // TCP port for joining (our listener port)
    uint32_t            uptime_sec;        // seconds since game started

    uint8_t             captured_gameinfo[512];
    int                 captured_gameinfo_len;

    CRITICAL_SECTION    lock;
} BroadcastContext;

extern BroadcastContext g_broadcast;

// Initialize the broadcast lock early (before any g_broadcast-writing hook is
// installed). Idempotent. Call from HotJoin_Init.
void Broadcast_InitLock(void);

// Start/stop the LAN broadcaster
BOOL Broadcast_Start(void);
void Broadcast_Stop(void);

// Update broadcast info (called from JASS natives)
void Broadcast_SetStatus(HotJoinBroadcastStatus status);
void Broadcast_SetGameName(const char* name);
void Broadcast_SetMapInfo(const char* path, uint32_t size, uint32_t crc);
void Broadcast_SetHostPlayerName(const char* name);
void Broadcast_SetMapCheckData(const char* path, uint32_t crc, const uint8_t* sha1);
void Broadcast_SetSlotCounts(int total, int used, int open);
int Broadcast_GetSlotCounts(int* total, int* used, int* open);
uint32_t Broadcast_GetHostCounter(void);
void Broadcast_SetCapturedGameInfo(const uint8_t* data, int len);

// Build the GAMEINFO packet that appears in LAN browser
int Broadcast_BuildGameInfo(uint8_t* buf, int bufsize);
