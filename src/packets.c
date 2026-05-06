#include "packets.h"
#include "addresses.h"
#include <string.h>

static void write_header(uint8_t* buf, uint8_t id, uint16_t length) {
    buf[0] = W3GS_HEADER;
    buf[1] = id;
    *(uint16_t*)(buf + 2) = length;
}

// W3GS_PLAYERINFO (0x06) - announce a new player to existing clients
// Format: header(4) + join_counter(4) + pid(1) + name(N+1) + padding(1) +
//         external_addr(16) + internal_addr(16)
int Packets_BuildPlayerInfo(uint8_t* buf, int bufsize,
                            uint32_t join_counter,
                            uint8_t player_id,
                            const char* player_name,
                            const W3GSSockAddr* external_addr,
                            const W3GSSockAddr* internal_addr) {
    int name_len = (int)strlen(player_name);
    int total = 4 + 4 + 1 + name_len + 1 + 1 + 16 + 16;
    if (total > bufsize) return -1;

    memset(buf, 0, total);
    write_header(buf, W3GS_PLAYERINFO, (uint16_t)total);

    int pos = 4;
    *(uint32_t*)(buf + pos) = join_counter; pos += 4;
    buf[pos++] = player_id;
    memcpy(buf + pos, player_name, name_len); pos += name_len;
    buf[pos++] = 0; // null terminator
    buf[pos++] = 1; // padding/extra null (always 1 byte after name block)
    memcpy(buf + pos, external_addr, 16); pos += 16;
    memcpy(buf + pos, internal_addr, 16); pos += 16;

    return total;
}

// W3GS_SLOTINFO (0x09) - broadcast slot state
// Format: header(4) + slot_data_size(2) + num_slots(1) + slots(N*9) +
//         random_seed(4) + layout(1) + num_players(1)
int Packets_BuildSlotInfo(uint8_t* buf, int bufsize,
                          const SlotData* slots, int num_slots,
                          uint32_t random_seed, uint8_t layout,
                          uint8_t num_players) {
    int slot_block_size = 1 + num_slots * 9; // num_slots byte + slot data
    int total = 4 + 2 + slot_block_size + 4 + 1 + 1;
    if (total > bufsize) return -1;

    memset(buf, 0, total);
    write_header(buf, W3GS_SLOTINFO, (uint16_t)total);

    int pos = 4;
    *(uint16_t*)(buf + pos) = (uint16_t)slot_block_size; pos += 2;
    buf[pos++] = (uint8_t)num_slots;
    memcpy(buf + pos, slots, num_slots * 9); pos += num_slots * 9;
    *(uint32_t*)(buf + pos) = random_seed; pos += 4;
    buf[pos++] = layout;
    buf[pos++] = num_players;

    return total;
}

// W3GS_SLOTINFOJOIN (0x04) - sent to joining player
// Same as SlotInfo + pid(1) + external_addr(16)
int Packets_BuildSlotInfoJoin(uint8_t* buf, int bufsize,
                              const SlotData* slots, int num_slots,
                              uint32_t random_seed, uint8_t layout,
                              uint8_t num_players,
                              uint8_t assigned_pid,
                              const W3GSSockAddr* external_addr) {
    int slot_block_size = 1 + num_slots * 9;
    int total = 4 + 2 + slot_block_size + 4 + 1 + 1 + 1 + 16;
    if (total > bufsize) return -1;

    memset(buf, 0, total);
    write_header(buf, W3GS_SLOTINFOJOIN, (uint16_t)total);

    int pos = 4;
    *(uint16_t*)(buf + pos) = (uint16_t)slot_block_size; pos += 2;
    buf[pos++] = (uint8_t)num_slots;
    memcpy(buf + pos, slots, num_slots * 9); pos += num_slots * 9;
    *(uint32_t*)(buf + pos) = random_seed; pos += 4;
    buf[pos++] = layout;
    buf[pos++] = num_players;
    buf[pos++] = assigned_pid;
    memcpy(buf + pos, external_addr, 16); pos += 16;

    return total;
}

// W3GS_PLAYERLEFT (0x07)
// Format: header(4) + pid(1) + reason(4)
int Packets_BuildPlayerLeft(uint8_t* buf, int bufsize,
                            uint8_t player_id, uint32_t reason) {
    int total = 4 + 1 + 4;
    if (total > bufsize) return -1;

    write_header(buf, W3GS_PLAYERLEFT, (uint16_t)total);
    buf[4] = player_id;
    *(uint32_t*)(buf + 5) = reason;

    return total;
}

// W3GS_INCOMING_ACTION (0x0C) with no action data (empty turn)
// Used to keep the game alive (like GProxy does)
// Format: header(4) + send_interval(2) + crc(2)
int Packets_BuildEmptyAction(uint8_t* buf, int bufsize,
                             uint16_t send_interval) {
    int total = 4 + 2 + 2;
    if (total > bufsize) return -1;

    write_header(buf, W3GS_INCOMING_ACTION, (uint16_t)total);
    *(uint16_t*)(buf + 4) = send_interval;
    *(uint16_t*)(buf + 6) = 0; // empty CRC

    return total;
}

// W3GS_CHAT_FROM_HOST (0x0F) - system message
// Format: header(4) + num_recipients(1) + recipients(N) + from_pid(1) +
//         flags(1) + message(N+1)
int Packets_BuildChatFromHost(uint8_t* buf, int bufsize,
                              uint8_t from_player,
                              const uint8_t* to_players, int to_count,
                              const char* message) {
    int msg_len = (int)strlen(message);
    // flags byte 0x20 = chat message (in-game)
    int total = 4 + 1 + to_count + 1 + 1 + 4 + msg_len + 1;
    if (total > bufsize) return -1;

    memset(buf, 0, total);
    write_header(buf, W3GS_CHAT_FROM_HOST, (uint16_t)total);

    int pos = 4;
    buf[pos++] = (uint8_t)to_count;
    memcpy(buf + pos, to_players, to_count); pos += to_count;
    buf[pos++] = from_player;
    buf[pos++] = 0x20; // flag: chat message (in-game all)
    *(uint32_t*)(buf + pos) = 0; // extra flags for in-game chat mode
    pos += 4;
    memcpy(buf + pos, message, msg_len); pos += msg_len;
    buf[pos++] = 0;

    return total;
}

// W3GS_MAPCHECK (0x3D) - verify client has the map
// Format: header(4) + unknown(4) + map_path(N+1) + map_size(4) +
//         map_crc(4) + map_sha1(20)
int Packets_BuildMapCheck(uint8_t* buf, int bufsize,
                          const char* map_path,
                          uint32_t map_size,
                          uint32_t map_crc,
                          uint32_t map_sha1[5]) {
    int path_len = (int)strlen(map_path);
    int total = 4 + 4 + path_len + 1 + 4 + 4 + 20;
    if (total > bufsize) return -1;

    memset(buf, 0, total);
    write_header(buf, W3GS_MAPCHECK, (uint16_t)total);

    int pos = 4;
    *(uint32_t*)(buf + pos) = 1; pos += 4; // unknown, always 1
    memcpy(buf + pos, map_path, path_len); pos += path_len;
    buf[pos++] = 0;
    *(uint32_t*)(buf + pos) = map_size; pos += 4;
    *(uint32_t*)(buf + pos) = map_crc; pos += 4;
    memcpy(buf + pos, map_sha1, 20); pos += 20;

    return total;
}
