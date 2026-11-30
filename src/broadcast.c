#include "broadcast.h"
#include "addresses.h"
#include "diagnostics.h"
#include <stdio.h>
#include <string.h>

BroadcastContext g_broadcast = {0};
static int g_broadcast_lock_initialized = 0;
static DWORD g_last_gameinfo_tail_log_tick = 0;
static DWORD g_last_missing_gameinfo_log_tick = 0;

extern void HotJoin_Log(const char* fmt, ...);

#define HOTJOIN_USE_CAPTURED_GAMEINFO 1

static int EncodeStatString(const uint8_t* data, int data_len,
                            uint8_t* out, int out_bufsize);

void Broadcast_InitLock(void) {
    // Must run before any hook that writes g_broadcast goes live (the sendto
    // hook is installed at DLL init, long before JASS calls Broadcast_Start).
    // Otherwise Broadcast_Lock is a no-op and the capture hook races the JASS
    // thread's Storm refresh on the same g_broadcast fields. Idempotent.
    if (!g_broadcast_lock_initialized) {
        InitializeCriticalSection(&g_broadcast.lock);
        g_broadcast_lock_initialized = 1;
    }
}

static void Broadcast_Lock(void) {
    if (g_broadcast_lock_initialized) {
        EnterCriticalSection(&g_broadcast.lock);
    }
}

static void Broadcast_Unlock(void) {
    if (g_broadcast_lock_initialized) {
        LeaveCriticalSection(&g_broadcast.lock);
    }
}

#if HOTJOIN_USE_CAPTURED_GAMEINFO
static int DecodeStatString(const uint8_t* data, int data_len,
                            uint8_t* out, int out_bufsize) {
    int out_pos = 0;

    for (int i = 0; i < data_len; ) {
        uint8_t mask = data[i++];

        for (int j = 0; j < 7 && i < data_len; j++, i++) {
            if (out_pos >= out_bufsize) return out_pos;

            if (mask & (uint8_t)(1 << (j + 1))) {
                out[out_pos++] = data[i];
            } else {
                out[out_pos++] = (uint8_t)(data[i] - 1);
            }
        }
    }

    return out_pos;
}

static void PatchCapturedStatString(uint8_t* buf, int len) {
    int name_end = 20;
    while (name_end < len && buf[name_end] != 0) name_end++;
    if (name_end + 2 >= len) return;

    int stat_start = name_end + 2;
    int stat_end = stat_start;
    while (stat_end < len && buf[stat_end] != 0) stat_end++;
    if (stat_end >= len) return;

    uint8_t raw[256];
    uint8_t encoded[256];
    int raw_len = DecodeStatString(buf + stat_start, stat_end - stat_start,
                                   raw, sizeof(raw));
    if (raw_len < 64) return;

    int path_start = 13;
    int path_end = path_start;
    while (path_end < raw_len && raw[path_end] != 0) path_end++;
    if (path_end >= raw_len) return;

    int host_start = path_end + 1;
    int host_end = host_start;
    while (host_end < raw_len && raw[host_end] != 0) host_end++;
    if (host_end >= raw_len) return;

    int enc_len = EncodeStatString(raw, raw_len, encoded, sizeof(encoded));
    if (enc_len != stat_end - stat_start) return;

    memcpy(buf + stat_start, encoded, enc_len);
}

static void Broadcast_ParseCapturedGameInfoLocked(const uint8_t* buf, int len) {
    int name_end = 20;
    while (name_end < len && buf[name_end] != 0) name_end++;
    if (name_end + 2 >= len) return;

    if (name_end > 20 &&
        name_end - 20 < (int)sizeof(g_broadcast.game_name)) {
        memcpy(g_broadcast.game_name, buf + 20, (size_t)(name_end - 20));
        g_broadcast.game_name[name_end - 20] = 0;
    }
    if (len >= 20) {
        g_broadcast.host_counter = *(const uint32_t*)(buf + 12);
    }

    int stat_start = name_end + 2;
    int stat_end = stat_start;
    while (stat_end < len && buf[stat_end] != 0) stat_end++;
    if (stat_end >= len) return;

    uint8_t raw[512];
    int raw_len = DecodeStatString(buf + stat_start, stat_end - stat_start,
                                   raw, sizeof(raw));
    if (raw_len < 14) return;

    g_broadcast.map_crc = *(uint32_t*)(raw + 9);

    int path_start = 13;
    int path_end = path_start;
    while (path_end < raw_len && raw[path_end] != 0) path_end++;
    if (path_end >= raw_len) return;

    int path_len = path_end - path_start;
    if (path_len > 0 && path_len < (int)sizeof(g_broadcast.map_path)) {
        memcpy(g_broadcast.map_path, raw + path_start, path_len);
        g_broadcast.map_path[path_len] = 0;
    }

    int host_start = path_end + 1;
    int host_end = host_start;
    while (host_end < raw_len && raw[host_end] != 0) host_end++;
    if (host_end >= raw_len) {
        HotJoin_Log("Broadcast: captured map path='%s' xoro=0x%08X (no host terminator)",
                    g_broadcast.map_path, g_broadcast.map_crc);
        return;
    }
    if (host_end > host_start &&
        host_end - host_start < (int)sizeof(g_broadcast.host_player_name)) {
        memcpy(g_broadcast.host_player_name, raw + host_start,
               (size_t)(host_end - host_start));
        g_broadcast.host_player_name[host_end - host_start] = 0;
    }

    int sha_start = host_end + 1;
    if (sha_start < raw_len && raw[sha_start] == 0) {
        sha_start++;
    }
    memset(g_broadcast.map_sha1, 0, sizeof(g_broadcast.map_sha1));
    if (sha_start + 20 <= raw_len) {
        memcpy(g_broadcast.map_sha1, raw + sha_start, 20);
    }

    if (len >= 22) {
        int tail = len - 22;
        g_broadcast.slots_total = (int)*(const uint32_t*)(buf + tail);
        g_broadcast.slots_used = (int)*(const uint32_t*)(buf + tail + 8);
        g_broadcast.slots_open = (int)*(const uint32_t*)(buf + tail + 12);
        g_broadcast.uptime_sec = *(const uint32_t*)(buf + tail + 16);
        g_broadcast.game_port = *(const uint16_t*)(buf + tail + 20);
    }

    HotJoin_Log("Broadcast: captured game='%s' host='%s' map='%s' xoro=0x%08X sha1=%s slots=%d/%d/%d port=%u",
                g_broadcast.game_name,
                g_broadcast.host_player_name,
                g_broadcast.map_path, g_broadcast.map_crc,
                (sha_start + 20 <= raw_len) ? "yes" : "no",
                g_broadcast.slots_total,
                g_broadcast.slots_used,
                g_broadcast.slots_open,
                (unsigned)g_broadcast.game_port);
}

static int BuildCapturedGameInfo(uint8_t* buf, int bufsize) {
    const uint8_t* source;
    int source_len;

    if (g_broadcast.captured_gameinfo_len < 32) {
        DWORD now = GetTickCount();
        if (now - g_last_missing_gameinfo_log_tick > 3000) {
            g_last_missing_gameinfo_log_tick = now;
            HotJoin_Log("Broadcast: no captured GAMEINFO yet; broadcast withheld");
        }
        return 0;
    }

    source = g_broadcast.captured_gameinfo;
    source_len = g_broadcast.captured_gameinfo_len;

    if (source_len > bufsize) return -1;
    memcpy(buf, source, source_len);

    // Prepend "(HJ) " to the captured lobby game name if not already present.
    {
        int name_end = 20;
        while (name_end < source_len && buf[name_end] != 0) name_end++;
        if (name_end > 20 && name_end < source_len &&
            !(name_end - 20 >= 5 && memcmp(buf + 20, "(HJ) ", 5) == 0) &&
            source_len + 5 <= bufsize) {
            memmove(buf + 25, buf + 20, (size_t)(source_len - 20));
            memcpy(buf + 20, "(HJ) ", 5);
            source_len += 5;
            *(uint16_t*)(buf + 2) = (uint16_t)source_len;
        }
    }

    if (g_broadcast.host_counter == 0 && source_len >= 20) {
        g_broadcast.host_counter = *(const uint32_t*)(source + 12);
    }
    if (g_broadcast.host_counter != 0) {
        *(uint32_t*)(buf + 12) = g_broadcast.host_counter;
    }

    // Keep the captured packet layout byte-for-byte. Changing strings or
    // stat-string length makes WC3 drop it, so only numeric tail fields move.
    PatchCapturedStatString(buf, source_len);

    int tail = source_len - 22;
    *(uint32_t*)(buf + tail)      = (uint32_t)g_broadcast.slots_total;
    *(uint32_t*)(buf + tail + 4)  = 0x00000001;
    *(uint32_t*)(buf + tail + 8)  = (uint32_t)g_broadcast.slots_used;
    *(uint32_t*)(buf + tail + 12) = (uint32_t)g_broadcast.slots_open;
    *(uint32_t*)(buf + tail + 16) = g_broadcast.uptime_sec;
    *(uint16_t*)(buf + tail + 20) = g_broadcast.game_port ? g_broadcast.game_port : 6120;
    {
        DWORD now = GetTickCount();
        if (now - g_last_gameinfo_tail_log_tick > 3000) {
            g_last_gameinfo_tail_log_tick = now;
            HotJoin_Log("Broadcast: GAMEINFO tail captured total=%d used_humans=%d available_humans=%d flags=0x%08lX pkt_used=%lu pkt_available=%lu uptime=%lu port=%u len=%d",
                        g_broadcast.slots_total,
                        g_broadcast.slots_used,
                        g_broadcast.slots_open,
                        (unsigned long)*(uint32_t*)(buf + tail + 4),
                        (unsigned long)*(uint32_t*)(buf + tail + 8),
                        (unsigned long)*(uint32_t*)(buf + tail + 12),
                        (unsigned long)*(uint32_t*)(buf + tail + 16),
                        (unsigned)*(uint16_t*)(buf + tail + 20),
                        source_len);
        }
    }
    return source_len;
}
#endif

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
    Broadcast_Lock();

    if (g_broadcast.status == HOTJOIN_STATUS_HIDDEN) {
        Broadcast_Unlock();
        return 0;
    }

#if HOTJOIN_USE_CAPTURED_GAMEINFO
    int captured_len = BuildCapturedGameInfo(buf, bufsize);
    if (captured_len != 0) {
        Broadcast_Unlock();
        return captured_len;
    }
#endif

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
    if (path_len <= 0) {
        HotJoin_Log("Broadcast: no map path for non-captured GAMEINFO");
        Broadcast_Unlock();
        return 0;
    }
    memcpy(raw_stat + rs, g_broadcast.map_path, path_len + 1); rs += path_len + 1;

    // Host name (null-terminated string)
    const char* host_name = g_broadcast.host_player_name;
    if (!host_name || !host_name[0]) {
        HotJoin_Log("Broadcast: no host player name for non-captured GAMEINFO");
        Broadcast_Unlock();
        return 0;
    }
    int host_len = (int)strlen(host_name);
    memcpy(raw_stat + rs, host_name, host_len + 1); rs += host_len + 1;

    // Extra trailing null
    raw_stat[rs++] = 0x00;

    // WC3 appends 20 bytes of map check data after the host string.
    // Without this block the LAN browser accepts delivery but drops GAMEINFO.
    int have_sha1 = 0;
    for (int i = 0; i < 5; i++) {
        if (g_broadcast.map_sha1[i] != 0) {
            have_sha1 = 1;
            break;
        }
    }
    if (have_sha1) {
        memcpy(raw_stat + rs, g_broadcast.map_sha1, 20);
    } else {
        HotJoin_Log("Broadcast: no map sha1 for non-captured GAMEINFO");
        Broadcast_Unlock();
        return 0;
    }
    rs += 20;

    // Encode stat string
    uint8_t encoded_stat[1024];
    int enc_len = EncodeStatString(raw_stat, rs, encoded_stat, sizeof(encoded_stat));

    // -- Build game name: "(HJ) <original lobby name>" --
    char game_name[256];
    if (strncmp(g_broadcast.game_name, "(HJ) ", 5) == 0) {
        snprintf(game_name, sizeof(game_name), "%s", g_broadcast.game_name);
    } else {
        snprintf(game_name, sizeof(game_name), "(HJ) %s", g_broadcast.game_name);
    }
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
        Broadcast_Unlock();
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

    // Game flags: captured WC3 LAN custom games use 9 here.
    *(uint32_t*)(buf + pos) = 0x00000009; pos += 4;

    // Slots used.
    *(uint32_t*)(buf + pos) = (uint32_t)g_broadcast.slots_used; pos += 4;

    // Slots available.
    *(uint32_t*)(buf + pos) = (uint32_t)g_broadcast.slots_open; pos += 4;

    // Uptime (seconds)
    *(uint32_t*)(buf + pos) = g_broadcast.uptime_sec; pos += 4;

    // Port (uint16 LE)
    *(uint16_t*)(buf + pos) = g_broadcast.game_port; pos += 2;

    Broadcast_Unlock();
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
    Diag_DumpPacket("DISCOVERY", "send", "GAMEINFO_search_reply",
                    response, resp_len);

    HotJoin_Log("Broadcast: SEARCHGAME from %s:%d -> GAMEINFO (%d bytes)",
                inet_ntoa(from->sin_addr), ntohs(from->sin_port), resp_len);
}

static void SendGameInfo(SOCKET sock, struct sockaddr_in* to, const char* label) {
    uint8_t response[1024];
    int resp_len = Broadcast_BuildGameInfo(response, sizeof(response));
    if (resp_len <= 0) return;

    int r = sendto(sock, (char*)response, resp_len, 0,
                   (struct sockaddr*)to, sizeof(*to));
    Diag_DumpPacket("DISCOVERY", "send", label, response, resp_len);
    HotJoin_Log("Broadcast: GAMEINFO %s -> %s:%d (ret=%d, len=%d)",
                label, inet_ntoa(to->sin_addr), ntohs(to->sin_port), r, resp_len);
}

static void SendGameInfoToLocalSubnets(SOCKET sock) {
    char host[256];
    if (gethostname(host, sizeof(host)) != 0) return;

    struct hostent* he = gethostbyname(host);
    if (!he || he->h_addrtype != AF_INET) return;

    for (char** addr = he->h_addr_list; addr && *addr; addr++) {
        struct in_addr ip;
        memcpy(&ip, *addr, sizeof(ip));

        uint32_t host_ip = ntohl(ip.s_addr);
        if ((host_ip & 0xFF000000u) == 0x7F000000u) {
            continue;
        }

        struct sockaddr_in subnet_addr;
        subnet_addr.sin_family = AF_INET;
        subnet_addr.sin_port = htons(6112);
        subnet_addr.sin_addr.s_addr = htonl((host_ip & 0xFFFFFF00u) | 0x000000FFu);
        SendGameInfo(sock, &subnet_addr, "subnet");
    }
}

// ------------------------------------------------------------------
// Broadcaster thread
// ------------------------------------------------------------------
static DWORD WINAPI BroadcastThread(LPVOID param) {
    (void)param;

    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);

    g_broadcast.udp_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_broadcast.udp_socket == INVALID_SOCKET) {
        HotJoin_Log("Broadcast: failed to create UDP socket err=%d", WSAGetLastError());
        return 1;
    }

    BOOL bcast = TRUE;
    setsockopt(g_broadcast.udp_socket, SOL_SOCKET, SO_BROADCAST,
               (char*)&bcast, sizeof(bcast));

    int reuse = 1;
    setsockopt(g_broadcast.udp_socket, SOL_SOCKET, SO_REUSEADDR,
               (char*)&reuse, sizeof(reuse));

    // Bind to WC3 LAN discovery port. If WC3 already owns it, keep the
    // socket as send-only; periodic GAMEINFO broadcasts still work on LAN.
    struct sockaddr_in bind_addr;
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = INADDR_ANY;
    bind_addr.sin_port = htons(6112);

    int can_recv_search = 0;
    if (bind(g_broadcast.udp_socket, (struct sockaddr*)&bind_addr, sizeof(bind_addr)) == SOCKET_ERROR) {
        HotJoin_Log("Broadcast: bind UDP 6112 failed err=%d, using send-only mode", WSAGetLastError());
    } else {
        can_recv_search = 1;
        HotJoin_Log("Broadcast: bound to UDP 6112");
    }

    u_long nonblocking = 1;
    ioctlsocket(g_broadcast.udp_socket, FIONBIO, &nonblocking);

    g_broadcast.running = TRUE;
    DWORD start_tick = GetTickCount();
    DWORD last_broadcast = 0;
    HotJoin_Log("Broadcast: thread started, hostcounter=%u", g_broadcast.host_counter);

    struct sockaddr_in bcast_addr;
    bcast_addr.sin_family = AF_INET;
    bcast_addr.sin_addr.s_addr = INADDR_BROADCAST;
    bcast_addr.sin_port = htons(6112);

    struct sockaddr_in loopback_addr = bcast_addr;
    loopback_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    while (g_broadcast.running) {
        Sleep(50);

        DWORD now = GetTickCount();
        Broadcast_Lock();
        g_broadcast.uptime_sec = (now - start_tick) / 1000;
        HotJoinBroadcastStatus status = g_broadcast.status;
        Broadcast_Unlock();

        if (status == HOTJOIN_STATUS_HIDDEN) {
            continue;
        }

        if (can_recv_search) {
            for (;;) {
                uint8_t pkt[512];
                struct sockaddr_in from;
                int from_len = sizeof(from);
                int got = recvfrom(g_broadcast.udp_socket, (char*)pkt, sizeof(pkt), 0,
                                   (struct sockaddr*)&from, &from_len);
                if (got == SOCKET_ERROR) {
                    int err = WSAGetLastError();
                    if (err != WSAEWOULDBLOCK) {
                        HotJoin_Log("Broadcast: recvfrom failed err=%d", err);
                    }
                    break;
                }
                if (got >= 4) {
                    HandleSearchGame(pkt, got, &from, g_broadcast.udp_socket);
                }
            }
        }

        if (now - last_broadcast >= 3000) {
            last_broadcast = now;
            SendGameInfo(g_broadcast.udp_socket, &bcast_addr, "broadcast");
            SendGameInfo(g_broadcast.udp_socket, &loopback_addr, "loopback");
            SendGameInfoToLocalSubnets(g_broadcast.udp_socket);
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

    Broadcast_InitLock(); // idempotent; normally already done in HotJoin_Init

    if (g_broadcast.game_port == 0) {
        g_broadcast.game_port = 6120;
    }
    if (g_broadcast.host_counter == 0) {
        g_broadcast.host_counter = GetTickCount();
    }
    g_broadcast.thread = CreateThread(NULL, 0, BroadcastThread, NULL, 0, NULL);
    if (!g_broadcast.thread) {
        HotJoin_Log("Broadcast: failed to create thread");
        // Lock stays alive for the process lifetime (deleted in Broadcast_Stop
        // at shutdown); do not tear it down here while capture hooks are live.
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
    if (g_broadcast_lock_initialized) {
        DeleteCriticalSection(&g_broadcast.lock);
        g_broadcast_lock_initialized = 0;
    }
    HotJoin_Log("Broadcast: stopped");
}

void Broadcast_SetStatus(HotJoinBroadcastStatus status) {
    Broadcast_Lock();
    g_broadcast.status = status;
    Broadcast_Unlock();
    HotJoin_Log("Broadcast: status = %d", status);
}

void Broadcast_SetGameName(const char* name) {
    Broadcast_Lock();
    strncpy(g_broadcast.game_name, name, sizeof(g_broadcast.game_name) - 1);
    g_broadcast.game_name[sizeof(g_broadcast.game_name) - 1] = 0;
    Broadcast_Unlock();
}

void Broadcast_SetMapInfo(const char* path, uint32_t size, uint32_t crc) {
    Broadcast_Lock();
    strncpy(g_broadcast.map_path, path, sizeof(g_broadcast.map_path) - 1);
    g_broadcast.map_path[sizeof(g_broadcast.map_path) - 1] = 0;
    g_broadcast.map_size = size;
    g_broadcast.map_crc = crc;
    Broadcast_Unlock();
}

void Broadcast_SetSlotCounts(int total, int used, int open) {
    Broadcast_Lock();
    g_broadcast.slots_total = total;
    g_broadcast.slots_used = used;
    g_broadcast.slots_open = open;
    if (used < open)
        g_broadcast.status = HOTJOIN_STATUS_WAITING;
    else
        g_broadcast.status = HOTJOIN_STATUS_FULL;
    HotJoin_Log("Broadcast: slot counts total=%d used_humans=%d available_humans=%d status=%d",
                total, used, open, g_broadcast.status);
    Broadcast_Unlock();
}

void Broadcast_SetHostPlayerName(const char* name) {
    if (!name || !name[0]) {
        return;
    }
    Broadcast_Lock();
    strncpy(g_broadcast.host_player_name, name,
            sizeof(g_broadcast.host_player_name) - 1);
    g_broadcast.host_player_name[sizeof(g_broadcast.host_player_name) - 1] = 0;
    Broadcast_Unlock();
}

void Broadcast_SetMapCheckData(const char* path, uint32_t crc, const uint8_t* sha1) {
    Broadcast_Lock();
    if (path && path[0]) {
        strncpy(g_broadcast.map_path, path, sizeof(g_broadcast.map_path) - 1);
        g_broadcast.map_path[sizeof(g_broadcast.map_path) - 1] = 0;
    }
    g_broadcast.map_crc = crc;
    if (sha1) {
        memcpy(g_broadcast.map_sha1, sha1, 20);
    }
    Broadcast_Unlock();
}

int Broadcast_GetSlotCounts(int* total, int* used, int* open) {
    Broadcast_Lock();
    if (total) *total = g_broadcast.slots_total;
    if (used) *used = g_broadcast.slots_used;
    if (open) *open = g_broadcast.slots_open;
    Broadcast_Unlock();
    return 1;
}

uint32_t Broadcast_GetHostCounter(void) {
    uint32_t hc;
    Broadcast_Lock();
    hc = g_broadcast.host_counter;
    Broadcast_Unlock();
    return hc;
}

void Broadcast_SetCapturedGameInfo(const uint8_t* data, int len) {
    if (!data || len < 32 || len > (int)sizeof(g_broadcast.captured_gameinfo)) {
        return;
    }
    if (data[0] != W3GS_HEADER || data[1] != W3GS_GAMEINFO) {
        return;
    }
    if (*(uint16_t*)(data + 2) != (uint16_t)len) {
        return;
    }

    Broadcast_Lock();
    memcpy(g_broadcast.captured_gameinfo, data, len);
    g_broadcast.captured_gameinfo_len = len;
    Broadcast_ParseCapturedGameInfoLocked(data, len);
    Broadcast_Unlock();

    HotJoin_Log("Broadcast: captured GAMEINFO template (%d bytes)", len);
}
