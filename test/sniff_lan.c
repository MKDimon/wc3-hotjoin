// Sends SEARCHGAME and captures GAMEINFO responses.
// Usage: sniff_lan.exe [listen_port]
// 1. Start WC3 and create a game in LAN lobby
// 2. Run this tool - it sends SEARCHGAME and dumps the real GAMEINFO response

#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#pragma comment(lib, "ws2_32.lib")

static unsigned int le32(const unsigned char* p) {
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8) |
           ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
}

static unsigned short le16(const unsigned char* p) {
    return (unsigned short)(p[0] | (p[1] << 8));
}

static int DecodeStatString(const unsigned char* data, int len,
                            unsigned char* out, int outsize) {
    int out_pos = 0;

    for (int i = 0; i < len; ) {
        unsigned char mask = data[i++];

        for (int j = 0; j < 7 && i < len; j++, i++) {
            if (out_pos >= outsize) return out_pos;

            if (mask & (unsigned char)(1 << (j + 1)))
                out[out_pos++] = data[i];
            else
                out[out_pos++] = (unsigned char)(data[i] - 1);
        }
    }

    return out_pos;
}

static void DumpBytes(const char* label, const unsigned char* data, int len) {
    printf("  %s (%d bytes):", label, len);
    for (int i = 0; i < len; i++) {
        if (i % 16 == 0) printf("\n    %04X: ", i);
        printf("%02X ", data[i]);
    }
    printf("\n");
}

int main(int argc, char** argv) {
    int my_port = 6115;
    if (argc > 1) my_port = atoi(argv[1]);

    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);

    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    BOOL bcast = TRUE;
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, (char*)&bcast, sizeof(bcast));
    int reuse = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, (char*)&reuse, sizeof(reuse));

    struct sockaddr_in bind_addr;
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = INADDR_ANY;
    bind_addr.sin_port = htons((unsigned short)my_port);

    if (bind(sock, (struct sockaddr*)&bind_addr, sizeof(bind_addr)) == SOCKET_ERROR) {
        printf("Failed to bind to port %d (err=%d)\n", my_port, WSAGetLastError());
        closesocket(sock);
        WSACleanup();
        return 1;
    }
    printf("Bound to UDP port %d\n", my_port);

    // Build W3GS_SEARCHGAME (0x2F) packet
    // Format: F7 2F len(2) product(4) version(4) unknown(4)
    unsigned char search[16];
    search[0] = 0xF7;
    search[1] = 0x2F;
    *(unsigned short*)(search + 2) = 16;  // length
    // Product: PX3W (W3XP reversed)
    search[4] = 'P'; search[5] = 'X'; search[6] = '3'; search[7] = 'W';
    *(unsigned int*)(search + 8) = 26;    // version
    *(unsigned int*)(search + 12) = 0;    // unknown

    printf("Sending SEARCHGAME to broadcast:6112 every 3 seconds...\n");
    printf("Have WC3 create a game in LAN lobby, then watch for responses.\n\n");

    while (1) {
        // Send SEARCHGAME to broadcast:6112
        struct sockaddr_in dest;
        dest.sin_family = AF_INET;
        dest.sin_addr.s_addr = INADDR_BROADCAST;
        dest.sin_port = htons(6112);
        sendto(sock, (char*)search, 16, 0, (struct sockaddr*)&dest, sizeof(dest));

        // Also to localhost:6112
        dest.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        sendto(sock, (char*)search, 16, 0, (struct sockaddr*)&dest, sizeof(dest));

        printf("Sent SEARCHGAME, waiting for responses...\n");

        // Wait for responses (up to 3 seconds)
        DWORD start = GetTickCount();
        while (GetTickCount() - start < 3000) {
            struct timeval tv = { 0, 500000 };
            fd_set fds;
            FD_ZERO(&fds);
            FD_SET(sock, &fds);

            if (select(0, &fds, NULL, NULL, &tv) > 0) {
                unsigned char buf[4096];
                struct sockaddr_in from;
                int from_len = sizeof(from);
                int received = recvfrom(sock, (char*)buf, sizeof(buf), 0,
                                        (struct sockaddr*)&from, &from_len);
                if (received <= 0) continue;

                printf("\n=== RESPONSE from %s:%d (%d bytes) ===\n",
                       inet_ntoa(from.sin_addr), ntohs(from.sin_port), received);

                // Full hex dump
                for (int i = 0; i < received; i++) {
                    if (i % 16 == 0) printf("  %04X: ", i);
                    printf("%02X ", buf[i]);
                    if (i % 16 == 15 || i == received - 1) {
                        int pad = 15 - (i % 16);
                        for (int p = 0; p < pad; p++) printf("   ");
                        printf(" | ");
                        int s = i - (i % 16);
                        for (int j = s; j <= i; j++)
                            printf("%c", (buf[j] >= 32 && buf[j] < 127) ? buf[j] : '.');
                        printf("\n");
                    }
                }

                if (received >= 4 && buf[0] == 0xF7) {
                    printf("\n  Packet ID: 0x%02X  Length: %d\n", buf[1], *(unsigned short*)(buf + 2));

                    if (buf[1] == 0x30 && received >= 20) {
                        printf("  --- GAMEINFO ---\n");
                        printf("  Product: %c%c%c%c\n", buf[4], buf[5], buf[6], buf[7]);
                        printf("  Version: %u\n", le32(buf + 8));
                        printf("  HostCounter: 0x%08X\n", le32(buf + 12));
                        printf("  EntryKey: 0x%08X\n", le32(buf + 16));

                        int n = 20;
                        while (n < received && buf[n] != 0) n++;
                        printf("  GameName: \"%.*s\"\n", n - 20, buf + 20);

                        int stat_start = n + 2;
                        int stat_end = stat_start;
                        while (stat_end < received && buf[stat_end] != 0) stat_end++;
                        printf("  StatString: %d bytes at offset %d\n",
                               stat_end - stat_start, stat_start);

                        unsigned char raw_stat[1024];
                        int raw_len = DecodeStatString(buf + stat_start, stat_end - stat_start,
                                                       raw_stat, sizeof(raw_stat));
                        DumpBytes("RawStat", raw_stat, raw_len);
                        if (raw_len >= 13) {
                            printf("  MapFlags: 0x%08X\n", le32(raw_stat));
                            printf("  MapSize: %ux%u\n", le16(raw_stat + 5), le16(raw_stat + 7));
                            printf("  MapCRC/Xoro: 0x%08X\n", le32(raw_stat + 9));

                            int path = 13;
                            int path_end = path;
                            while (path_end < raw_len && raw_stat[path_end] != 0) path_end++;
                            printf("  MapPath: \"%.*s\"\n", path_end - path, raw_stat + path);

                            int host = path_end + 1;
                            int host_end = host;
                            while (host_end < raw_len && raw_stat[host_end] != 0) host_end++;
                            printf("  HostName: \"%.*s\"\n", host_end - host, raw_stat + host);

                            int extra = host_end + 1;
                            if (extra < raw_len) {
                                DumpBytes("AfterHost", raw_stat + extra, raw_len - extra);
                            }
                        }

                        int r = stat_end + 1;
                        if (r + 22 <= received) {
                            printf("  SlotsTotal: %u\n", le32(buf + r));
                            printf("  GameType: 0x%08X\n", le32(buf + r + 4));
                            printf("  Unknown: %u\n", le32(buf + r + 8));
                            printf("  SlotsOpen: %u\n", le32(buf + r + 12));
                            printf("  Uptime: %u\n", le32(buf + r + 16));
                            printf("  Port: %u\n", le16(buf + r + 20));
                        }
                    }
                }
                printf("\n");
            }
        }
    }

    closesocket(sock);
    WSACleanup();
    return 0;
}
