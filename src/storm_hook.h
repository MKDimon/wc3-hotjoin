#pragma once
#include <winsock2.h>
#include <windows.h>
#include <stdint.h>

#define HOTJOIN_W3Z_MAGIC 0x5A335748u /* "HW3Z" */
#define HOTJOIN_W3Z_REQ   "HJW3Z1"
#define HOTJOIN_W3Z_HOST_PATH "Save\\Multiplayer\\hotjoin_host.w3z"
#define HOTJOIN_W3Z_JOIN_PATH "Save\\Multiplayer\\hotjoin_join.w3z"

#pragma pack(push, 1)
typedef struct {
    uint32_t magic;          /* HOTJOIN_W3Z_MAGIC */
    uint32_t save_seq;       /* 1-based replay seq to start tail replay from */
    uint32_t w3z_size;       /* byte size of hotjoin_snap.w3z */
    uint32_t reserved;       /* 0 */
    uint8_t  prng_pool[360]; /* 45-slot sim RNG pool at T_save */
    uint8_t  prng_jass[8];   /* JASS GetRandomInt state at T_save */
} HotJoinW3zHeader;
#pragma pack(pop)

BOOL StormHook_Install(void);
void StormHook_Remove(void);
void StormHook_ObserveMapCheck(const uint8_t* pkt, uint16_t pkt_len);
int StormHook_SendIncomingActionToHost(uint8_t player_id,
                                       const uint8_t* action_data,
                                       uint16_t action_len,
                                       uint16_t interval_ms);

/* Host-side on-demand .w3z checkpoint API */
void StormHook_RequestW3zCheckpoint(void);
BOOL StormHook_IsW3zCheckpointReady(uint32_t* out_seq);
BOOL StormHook_ServeW3zCheckpoint(SOCKET sock);

/* Joiner-side host IP tracking (recorded when connecting to port 6120) */
void StormHook_SetJoinHostIp(uint32_t ip_net_order);
uint32_t StormHook_GetJoinHostIp(void);
