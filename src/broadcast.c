#include "broadcast.h"
#include "udp_sniff.h"
#include "addresses.h"
#include <stdio.h>
#include <string.h>

BroadcastContext g_broadcast = {0};

extern void HotJoin_Log(const char* fmt, ...);

// ------------------------------------------------------------------
// Stat string encoding - exact GHost++ algorithm
// Processes raw bytes in blocks of 7, prepends a mask byte per block.
// Guarantees no zero bytes in the output.
// ------------------------------------------------------------------
static int EncodeStatString(const uint8_t* data, int data_len,
                            uint8_t* out, int out_bufsize) {
    int out_pos = 0;

    for (int i = 0; i < data_len; ) {
        int block_start = out_pos;
        uint8_t mask = 1;  // bit 0 always set

        if (out_pos >= out_bufsize - 8) break;

        out[out_pos++] = 0; // placeholder for mask

        for (int j = 0; j < 7 && i < data_len; j++, i++) {
            if (out_pos >= out_bufsize - 1) break;

            if ((data[i] % 2) == 0) {
                out[out_pos++] = data[i] + 1;  // even → add 1, mask bit stays 0
            } else {
                out[out_pos++] = data[i];       // odd → keep, set mask bit
                mask |= (uint8_t)(1 << (j + 1));
            }
        }

        out[block_start] = mask;  // write actual mask
    }

    return out_pos;
}

// ------------------------------------------------------------------
// Build W3GS_GAMEINFO (0x30) - exact GHost++ format
// ------------------------------------------------------------------
int Broadcast_BuildGameInfo(uint8_t* buf, int bufsize) {
    EnterCriticalSection(&g_broadcast.lock);

    if (g_broadcast.status == HOTJOIN_STATUS_HIDDEN) {
        LeaveCriticalSection(&g_broadcast.lock);
        return 0;
    }

    // -- Build raw stat string --
    uint8_t raw_stat[512];
    int rs = 0;

    // Map flags (4 bytes LE): Fast speed + Default vis + TeamsTogether + FixedTeams
    uint32_t map_flags = 0x00064802;
    memcpy(raw_stat + rs, &map_flags, 4); rs += 4;

    // Unknown byte (always 0x00)
    raw_stat[rs++] = 0x00;

    // Map width (2 bytes LE)
    uint16_t map_width = 256;
    memcpy(raw_stat + rs, &map_width, 2); rs += 2;

    // Map height (2 bytes LE)
    uint16_t map_height = 256;
    memcpy(raw_stat + rs, &map_height, 2); rs += 2;

    // Map CRC / Xoro (4 bytes LE)
    uint32_t map_xoro = g_broadcast.map_crc;
    memcpy(raw_stat + rs, &map_xoro, 4); rs += 4;

    // Map path (null-terminated string)
    int path_len = (int)strlen(g_broadcast.map_path);
    memcpy(raw_stat + rs, g_broadcast.map_path, path_len + 1); rs += path_len + 1;

    // Host name (null-terminated string)
    const char* host_name = "HotJoin";
    int host_len = (int)strlen(host_name);
    memcpy(raw_stat + rs, host_name, host_len + 1); rs += host_len + 1;

    // Extra trailing null
    raw_stat[rs++] = 0x00;

    // Encode stat string
    uint8_t encoded_stat[1024];
    int enc_len = EncodeStatString(raw_stat, rs, encoded_stat, sizeof(encoded_stat));

    // -- Build game name --
    const char* status_str = "";
    switch (g_broadcast.status) {
    case HOTJOIN_STATUS_IN_PROGRESS: status_str = " - In Progress"; break;
    case HOTJOIN_STATUS_WAITING:     status_str = " - Waiting"; break;
    case HOTJOIN_STATUS_FULL:        status_str = " - Full"; break;
    default: break;
    }

    char game_name[128];
    snprintf(game_name, sizeof(game_name), "[HotJoin] %s%s",
             g_broadcast.game_name, status_str);
    int name_len = (int)strlen(game_name);

    // -- Calculate total packet size --
    int total = 4             // header
              + 4             // product ID
              + 4             // version
              + 4             // host counter
              + 4             // entry key
              + name_len + 1  // game name + null
              + 1             // unknown byte (0x00)
              + enc_len + 1   // encoded stat string + null
              + 4             // slots total
              + 4             // game type
              + 4             // unknown (always 1)
              + 4             // slots open
              + 4             // uptime
              + 2;            // port

    if (total > bufsize) {
        LeaveCriticalSection(&g_broadcast.lock);
        return -1;
    }

    memset(buf, 0, total);
    int pos = 0;

    // Header
    buf[pos++] = 0xF7;
    buf[pos++] = 0x30;
    *(uint16_t*)(buf + 2) = (uint16_t)total;
    pos = 4;

    // Product ID: W3XP as bytes {80, 88, 51, 87} = {'P','X','3','W'}
    buf[pos++] = 80; buf[pos++] = 88; buf[pos++] = 51; buf[pos++] = 87;

    // Version: 26
    *(uint32_t*)(buf + pos) = 26; pos += 4;

    // Host counter
    *(uint32_t*)(buf + pos) = g_broadcast.host_counter & 0x0FFFFFFF; pos += 4;

    // Entry key
    *(uint32_t*)(buf + pos) = g_broadcast.host_counter ^ 0xDEADBEEF; pos += 4;

    // Game name + null
    memcpy(buf + pos, game_name, name_len + 1); pos += name_len + 1;

    // Unknown byte after name (0x00)
    buf[pos++] = 0x00;

    // Encoded stat string + null terminator
    memcpy(buf + pos, encoded_stat, enc_len); pos += enc_len;
    buf[pos++] = 0x00;

    // Slots total
    *(uint32_t*)(buf + pos) = (uint32_t)g_broadcast.slots_total; pos += 4;

    // Game type: custom game = 1
    *(uint32_t*)(buf + pos) = 0x00000001; pos += 4;

    // Unknown (always 1) - GHost++ writes 1 here
    *(uint32_t*)(buf + pos) = 0x00000001; pos += 4;

    // Slots open
    *(uint32_t*)(buf + pos) = (uint32_t)g_broadcast.slots_open; pos += 4;

    // Uptime (seconds)
    *(uint32_t*)(buf + pos) = g_broadcast.uptime_sec; pos += 4;

    // Port (uint16 LE)
    *(uint16_t*)(buf + pos) = g_broadcast.game_port; pos += 2;

    LeaveCriticalSection(&g_broadcast.lock);
    return total;
}

// ------------------------------------------------------------------
// Handle SEARCHGAME queries
// ------------------------------------------------------------------
static void HandleSearchGame(const uint8_t* pkt, int pkt_len,
                             struct sockaddr_in* from, SOCKET sock) {
    (void)pkt_len;
    if (pkt[0] != 0xF7 || pkt[1] != W3GS_SEARCHGAME) return;

    uint8_t response[1024];
    int resp_len = Broadcast_BuildGameInfo(response, sizeof(response));
    if (resp_len <= 0) return;

    sendto(sock, (char*)response, resp_len, 0,
           (struct sockaddr*)from, sizeof(*from));
}

// ------------------------------------------------------------------
// Broadcaster thread
// ------------------------------------------------------------------
static DWORD WINAPI BroadcastThread(LPVOID param) {
    (void)param;

    g_broadcast.udp_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_broadcast.udp_socket == INVALID_SOCKET) {
        HotJoin_Log("Broadcast: failed to create UDP socket");
        return 1;
    }

    BOOL bcast = TRUE;
    setsockopt(g_broadcast.udp_socket, SOL_SOCKET, SO_BROADCAST,
               (char*)&bcast, sizeof(bcast));

    int reuse = 1;
    setsockopt(g_broadcast.udp_socket, SOL_SOCKET, SO_REUSEADDR,
               (char*)&reuse, sizeof(reuse));

    // Try to bind to 6112 (WC3 LAN port), fallback to 6120
    struct sockaddr_in bind_addr;
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = INADDR_ANY;
    bind_addr.sin_port = htons(6112);

    if (bind(g_broadcast.udp_socket, (struct sockaddr*)&bind_addr, sizeof(bind_addr)) == SOCKET_ERROR) {
        HotJoin_Log("Broadcast: port 6112 busy, using 6120");
        bind_addr.sin_port = htons(6120);
        bind(g_broadcast.udp_socket, (struct sockaddr*)&bind_addr, sizeof(bind_addr));
    } else {
        HotJoin_Log("Broadcast: bound to UDP 6112");
    }

    g_broadcast.running = TRUE;
    DWORD start_tick = GetTickCount();
    DWORD last_broadcast = 0;
    int sent_create = 0;

    // Use a unique host counter (different from WC3's own counter of 1)
    uint32_t hc = 99;

    // Pre-build CREATEGAME packet (exact WC3 format)
    uint8_t create_pkt[16] = {
        0xF7, 0x31, 0x10, 0x00,
        0x50, 0x58, 0x33, 0x57,  // PX3W
        0x1A, 0x00, 0x00, 0x00,  // version 26
        0x00, 0x00, 0x00, 0x00   // host counter
    };
    *(uint32_t*)(create_pkt + 12) = hc;

    // Pre-build REFRESHGAME packet (exact WC3 format)
    uint8_t refresh_pkt[16] = {
        0xF7, 0x32, 0x10, 0x00,
        0x00, 0x00, 0x00, 0x00,  // host counter
        0x01, 0x00, 0x00, 0x00,  // slots used
        0x02, 0x00, 0x00, 0x00   // slots available
    };
    *(uint32_t*)(refresh_pkt + 4) = hc;

    HotJoin_Log("Broadcast: thread started, hostcounter=%d", hc);

    struct sockaddr_in bcast_addr;
    bcast_addr.sin_family = AF_INET;
    bcast_addr.sin_addr.s_addr = INADDR_BROADCAST;
    bcast_addr.sin_port = htons(6112);

    while (g_broadcast.running) {
        Sleep(200);

        DWORD now = GetTickCount();
        if (now - last_broadcast >= 5000) {
            last_broadcast = now;

            if (g_broadcast.status == HOTJOIN_STATUS_HIDDEN) continue;

            SOCKET send_sock = UdpSniff_GetWC3Socket();
            if (send_sock == INVALID_SOCKET) {
                HotJoin_Log("Broadcast: no WC3 socket yet, waiting...");
                continue;
            }

            // Send CREATEGAME once
            if (!sent_create) {
                int r = UdpSniff_Real_sendto(send_sock, (char*)create_pkt, 16, 0,
                                    (struct sockaddr*)&bcast_addr, sizeof(bcast_addr));
                HotJoin_Log("Broadcast: CREATEGAME sent (ret=%d) via sock %d", r, (int)send_sock);
                sent_create = 1;
            }

            // Send REFRESHGAME every 5 sec
            int r = UdpSniff_Real_sendto(send_sock, (char*)refresh_pkt, 16, 0,
                                (struct sockaddr*)&bcast_addr, sizeof(bcast_addr));
            HotJoin_Log("Broadcast: REFRESHGAME sent (ret=%d)", r);
        }
    }

    HotJoin_Log("Broadcast: thread stopping");
    closesocket(g_broadcast.udp_socket);
    g_broadcast.udp_socket = INVALID_SOCKET;
    return 0;
}

// ------------------------------------------------------------------
// Public API
// ------------------------------------------------------------------

BOOL Broadcast_Start(void) {
    if (g_broadcast.thread) return TRUE;

    InitializeCriticalSection(&g_broadcast.lock);
    g_broadcast.status = HOTJOIN_STATUS_HIDDEN;
    g_broadcast.game_port = 6120;
    g_broadcast.host_counter = GetTickCount();
    g_broadcast.slots_total = 12;
    g_broadcast.slots_used = 0;
    g_broadcast.slots_open = 2;
    strncpy(g_broadcast.game_name, "HotJoin Game", sizeof(g_broadcast.game_name) - 1);
    strncpy(g_broadcast.map_path, "Maps\\Download\\HotJoinTest.w3x", sizeof(g_broadcast.map_path) - 1);

    g_broadcast.thread = CreateThread(NULL, 0, BroadcastThread, NULL, 0, NULL);
    if (!g_broadcast.thread) {
        HotJoin_Log("Broadcast: failed to create thread");
        return FALSE;
    }

    HotJoin_Log("Broadcast: started");
    return TRUE;
}

void Broadcast_Stop(void) {
    g_broadcast.running = FALSE;
    if (g_broadcast.thread) {
        WaitForSingleObject(g_broadcast.thread, 3000);
        CloseHandle(g_broadcast.thread);
        g_broadcast.thread = NULL;
    }
    DeleteCriticalSection(&g_broadcast.lock);
    HotJoin_Log("Broadcast: stopped");
}

void Broadcast_SetStatus(HotJoinBroadcastStatus status) {
    EnterCriticalSection(&g_broadcast.lock);
    g_broadcast.status = status;
    LeaveCriticalSection(&g_broadcast.lock);
    HotJoin_Log("Broadcast: status = %d", status);
}

void Broadcast_SetGameName(const char* name) {
    EnterCriticalSection(&g_broadcast.lock);
    strncpy(g_broadcast.game_name, name, sizeof(g_broadcast.game_name) - 1);
    g_broadcast.game_name[sizeof(g_broadcast.game_name) - 1] = 0;
    LeaveCriticalSection(&g_broadcast.lock);
}

void Broadcast_SetMapInfo(const char* path, uint32_t size, uint32_t crc) {
    EnterCriticalSection(&g_broadcast.lock);
    strncpy(g_broadcast.map_path, path, sizeof(g_broadcast.map_path) - 1);
    g_broadcast.map_path[sizeof(g_broadcast.map_path) - 1] = 0;
    g_broadcast.map_size = size;
    g_broadcast.map_crc = crc;
    LeaveCriticalSection(&g_broadcast.lock);
}

void Broadcast_SetSlotCounts(int total, int used, int open) {
    EnterCriticalSection(&g_broadcast.lock);
    g_broadcast.slots_total = total;
    g_broadcast.slots_used = used;
    g_broadcast.slots_open = open;
    if (open > 0)
        g_broadcast.status = HOTJOIN_STATUS_WAITING;
    else
        g_broadcast.status = HOTJOIN_STATUS_FULL;
    LeaveCriticalSection(&g_broadcast.lock);
}
