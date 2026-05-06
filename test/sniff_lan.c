// Sends SEARCHGAME and captures GAMEINFO responses.
// Usage: sniff_lan.exe [listen_port]
// 1. Start WC3 and create a game in LAN lobby
// 2. Run this tool - it sends SEARCHGAME and dumps the real GAMEINFO response

#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#pragma comment(lib, "ws2_32.lib")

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
                        printf("  Version: %d\n", *(unsigned int*)(buf + 8));
                        printf("  HostCounter: 0x%08X\n", *(unsigned int*)(buf + 12));
                        printf("  EntryKey: 0x%08X\n", *(unsigned int*)(buf + 16));

                        int n = 20;
                        while (n < received && buf[n] != 0) n++;
                        printf("  GameName: \"%.*s\"\n", n - 20, buf + 20);

                        int stat_start = n + 2;
                        int stat_end = stat_start;
                        while (stat_end < received && buf[stat_end] != 0) stat_end++;
                        printf("  StatString: %d bytes at offset %d\n",
                               stat_end - stat_start, stat_start);

                        int r = stat_end + 1;
                        if (r + 22 <= received) {
                            printf("  SlotsTotal: %d\n", *(unsigned int*)(buf + r));
                            printf("  GameType: 0x%08X\n", *(unsigned int*)(buf + r + 4));
                            printf("  Unknown: %d\n", *(unsigned int*)(buf + r + 8));
                            printf("  SlotsOpen: %d\n", *(unsigned int*)(buf + r + 12));
                            printf("  Uptime: %d\n", *(unsigned int*)(buf + r + 16));
                            printf("  Port: %d\n", *(unsigned short*)(buf + r + 20));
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
