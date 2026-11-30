#pragma once
#include <winsock2.h>
#include <windows.h>
#include <stdint.h>

#pragma pack(push, 1)

// W3GS packet header (4 bytes)
typedef struct {
    uint8_t  magic;     // always 0xF7
    uint8_t  id;        // packet type
    uint16_t length;    // total packet length including header
} W3GSHeader;

// SlotData (9 bytes per slot)
typedef struct {
    uint8_t player_id;
    uint8_t download_status;  // 0-100, 255 = complete
    uint8_t slot_status;      // 0=Open, 1=Closed, 2=Occupied
    uint8_t computer;         // 0=Human, 1=Computer
    uint8_t team;
    uint8_t color;
    uint8_t race;             // 0x01=Human, 0x02=Orc, 0x04=NE, 0x08=UD, 0x20=Random
    uint8_t computer_type;    // 0=Easy, 1=Normal, 2=Insane
    uint8_t handicap;         // default 100
} SlotData;

// sockaddr_in as sent in W3GS (16 bytes)
typedef struct {
    uint16_t sin_family;     // AF_INET = 2
    uint16_t sin_port;
    uint32_t sin_addr;
    uint8_t  sin_zero[8];
} W3GSSockAddr;

// W3GS_INCOMING_ACTION (0x0C) - TimeSlot/Turn
// Empty: Header + uint16_t send_interval
// With actions: Header + uint16_t send_interval + low uint16_t crc32 + [action_blocks...]
typedef struct {
    W3GSHeader header;
    uint16_t   send_interval;  // milliseconds since last turn
    // optionally followed by crc + action data blocks
} W3GSIncomingAction;

// Action block header within a turn
typedef struct {
    uint8_t  player_id;
    uint16_t action_length;
    // followed by action_length bytes of action data
} ActionBlockHeader;

// W3GS_OUTGOING_KEEPALIVE (0x27)
typedef struct {
    W3GSHeader header;
    uint32_t   unknown;  // checksum/gamestate CRC
} W3GSKeepAlive;

#pragma pack(pop)

// Packet builder functions - return total packet size, write into buf
int Packets_BuildPlayerInfo(uint8_t* buf, int bufsize,
                            uint32_t join_counter,
                            uint8_t player_id,
                            const char* player_name,
                            const W3GSSockAddr* external_addr,
                            const W3GSSockAddr* internal_addr);

int Packets_BuildSlotInfo(uint8_t* buf, int bufsize,
                          const SlotData* slots, int num_slots,
                          uint32_t random_seed, uint8_t layout,
                          uint8_t num_players);

int Packets_BuildPlayerLeft(uint8_t* buf, int bufsize,
                            uint8_t player_id, uint32_t reason);

int Packets_BuildPingFromHost(uint8_t* buf, int bufsize,
                              uint32_t ping_value);

int Packets_BuildEmptyAction(uint8_t* buf, int bufsize,
                             uint16_t send_interval);

int Packets_BuildIncomingAction(uint8_t* buf, int bufsize,
                                uint16_t send_interval,
                                const uint8_t* action_blocks,
                                int action_blocks_len);

int Packets_BuildChatFromHost(uint8_t* buf, int bufsize,
                              uint8_t from_player,
                              const uint8_t* to_players, int to_count,
                              const char* message);

int Packets_BuildSlotInfoJoin(uint8_t* buf, int bufsize,
                              const SlotData* slots, int num_slots,
                              uint32_t random_seed, uint8_t layout,
                              uint8_t num_players,
                              uint8_t assigned_pid,
                              const W3GSSockAddr* external_addr);

int Packets_BuildMapCheck(uint8_t* buf, int bufsize,
                          const char* map_path,
                          uint32_t map_size,
                          uint32_t file_crc,
                          uint32_t map_xoro,
                          uint32_t map_sha1[5]);

int Packets_BuildStartDownload(uint8_t* buf, int bufsize,
                               uint8_t from_player);

int Packets_BuildMapPart(uint8_t* buf, int bufsize,
                         uint8_t from_player,
                         uint8_t to_player,
                         uint32_t start,
                         const uint8_t* map_data,
                         uint32_t map_size,
                         uint32_t chunk_crc);
