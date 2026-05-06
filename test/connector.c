// HotJoin Connector v2 — binds to port 6120, responds to SEARCHGAME
// WC3 sends SEARCHGAME to broadcast:6112. We can't receive that.
// But if we bind to 6120 and WC3 also checks 6120... maybe not.
//
// Alternative: intercept SEARCHGAME by binding to 6112 with SO_REUSEADDR
// and respond with GAMEINFO from port 6112.

#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int EncodeStatString(const unsigned char* data, int len,
                            unsigned char* out, int outsize) {
    int o = 0;
    for (int i = 0; i < len; ) {
        if (o >= outsize - 8) break;
        int bs = o;
        unsigned char mask = 1;
        out[o++] = 0;
        for (int j = 0; j < 7 && i < len; j++, i++) {
            if ((data[i] % 2) == 0)
                out[o++] = data[i] + 1;
            else {
                out[o++] = data[i];
                mask |= (unsigned char)(1 << (j + 1));
            }
        }
        out[bs] = mask;
    }
    return o;
}

static int BuildGameInfo(unsigned char* pkt, int bufsize, unsigned int hc, unsigned short game_port) {
    unsigned char raw[256];
    int rs = 0;
    unsigned int mf = 0x00064802;
    memcpy(raw+rs, &mf, 4); rs += 4;
    raw[rs++] = 0;
    unsigned short mw = 32, mh = 32;
    memcpy(raw+rs, &mw, 2); rs += 2;
    memcpy(raw+rs, &mh, 2); rs += 2;
    unsigned int crc = 0xDEADBEEF;
    memcpy(raw+rs, &crc, 4); rs += 4;
    const char* path = "Maps\\Download\\HotJoinTest.w3x";
    memcpy(raw+rs, path, strlen(path)+1); rs += (int)strlen(path)+1;
    const char* host = "HotJoin";
    memcpy(raw+rs, host, strlen(host)+1); rs += (int)strlen(host)+1;
    raw[rs++] = 0;

    unsigned char enc[512];
    int el = EncodeStatString(raw, rs, enc, sizeof(enc));

    const char* name = "HotJoin Game";
    int nl = (int)strlen(name);
    int p = 0;

    pkt[p++] = 0xF7; pkt[p++] = 0x30; p += 2;
    pkt[p++] = 0x50; pkt[p++] = 0x58; pkt[p++] = 0x33; pkt[p++] = 0x57;
    *(unsigned int*)(pkt+p) = 26; p += 4;
    *(unsigned int*)(pkt+p) = hc & 0x0FFFFFFF; p += 4;
    *(unsigned int*)(pkt+p) = hc ^ 0xBEEF; p += 4;
    memcpy(pkt+p, name, nl+1); p += nl+1;
    pkt[p++] = 0;
    memcpy(pkt+p, enc, el); p += el;
    pkt[p++] = 0;
    *(unsigned int*)(pkt+p) = 24; p += 4;
    *(unsigned int*)(pkt+p) = 1; p += 4;
    *(unsigned int*)(pkt+p) = 1; p += 4;
    *(unsigned int*)(pkt+p) = 23; p += 4;
    *(unsigned int*)(pkt+p) = 0; p += 4;
    *(unsigned short*)(pkt+p) = game_port; p += 2;
    *(unsigned short*)(pkt+2) = (unsigned short)p;
    return p;
}

int main(void) {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2,2), &wsa);

    // Create TWO sockets:
    // sock_6112 — bound to 6112 with SO_REUSEADDR to catch SEARCHGAME
    // sock_send — unbound, for sending broadcasts

    SOCKET sock_6112 = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    SOCKET sock_send = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

    BOOL opt = TRUE;
    setsockopt(sock_6112, SOL_SOCKET, SO_REUSEADDR, (char*)&opt, sizeof(opt));
    setsockopt(sock_6112, SOL_SOCKET, SO_BROADCAST, (char*)&opt, sizeof(opt));
    setsockopt(sock_send, SOL_SOCKET, SO_BROADCAST, (char*)&opt, sizeof(opt));

    struct sockaddr_in bind_addr = {0};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = INADDR_ANY;
    bind_addr.sin_port = htons(6112);

    if (bind(sock_6112, (struct sockaddr*)&bind_addr, sizeof(bind_addr)) == SOCKET_ERROR) {
        printf("Cannot bind to 6112 (err=%d). Run BEFORE WC3 or use SO_REUSEADDR.\n",
               WSAGetLastError());
        printf("Trying anyway with send-only mode...\n");
        closesocket(sock_6112);
        sock_6112 = INVALID_SOCKET;
    } else {
        printf("Bound to UDP 6112 — can respond to SEARCHGAME\n");
    }

    unsigned int hc = 777;
    unsigned char gameinfo[1024];
    int gi_len = BuildGameInfo(gameinfo, sizeof(gameinfo), hc, 6120);

    unsigned char create[16] = {
        0xF7, 0x31, 0x10, 0x00,
        0x50, 0x58, 0x33, 0x57,
        0x1A, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00
    };
    *(unsigned int*)(create+12) = hc & 0x0FFFFFFF;

    unsigned char refresh[16] = {
        0xF7, 0x32, 0x10, 0x00,
        0x00, 0x00, 0x00, 0x00,
        0x01, 0x00, 0x00, 0x00,
        0x17, 0x00, 0x00, 0x00
    };
    *(unsigned int*)(refresh+4) = hc & 0x0FFFFFFF;

    printf("=== HotJoin Connector v2 ===\n");
    printf("GAMEINFO: %d bytes, game_port=6120, hc=%d\n", gi_len, hc & 0x0FFFFFFF);
    printf("Listening for SEARCHGAME + broadcasting every 3 sec...\n\n");

    // Initial CREATEGAME
    struct sockaddr_in bcast = {0};
    bcast.sin_family = AF_INET;
    bcast.sin_addr.s_addr = INADDR_BROADCAST;
    bcast.sin_port = htons(6112);
    sendto(sock_send, (char*)create, 16, 0, (struct sockaddr*)&bcast, sizeof(bcast));

    bcast.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sendto(sock_send, (char*)create, 16, 0, (struct sockaddr*)&bcast, sizeof(bcast));
    printf("Sent CREATEGAME\n");

    DWORD last_send = 0;
    while (1) {
        // Listen for SEARCHGAME on port 6112
        if (sock_6112 != INVALID_SOCKET) {
            struct timeval tv = {0, 100000};
            fd_set fds;
            FD_ZERO(&fds);
            FD_SET(sock_6112, &fds);
            if (select(0, &fds, NULL, NULL, &tv) > 0) {
                unsigned char buf[256];
                struct sockaddr_in from = {0};
                int fromlen = sizeof(from);
                int r = recvfrom(sock_6112, (char*)buf, sizeof(buf), 0,
                                 (struct sockaddr*)&from, &fromlen);
                if (r >= 4 && buf[0] == 0xF7) {
                    printf("Received 0x%02X (%d bytes) from %s:%d\n", buf[1], r,
                           inet_ntoa(from.sin_addr), ntohs(from.sin_port));

                    // Hex dump GAMEINFO packets (0x30) — this is the REAL format!
                    if (buf[1] == 0x30) {
                        printf("  === REAL WC3 GAMEINFO ===\n");
                        for (int i = 0; i < r && i < 256; i++) {
                            if (i % 16 == 0) printf("  %04X: ", i);
                            printf("%02X ", buf[i]);
                            if (i % 16 == 15 || i == r - 1) printf("\n");
                        }
                        printf("  === OUR GAMEINFO ===\n");
                        for (int i = 0; i < gi_len && i < 256; i++) {
                            if (i % 16 == 0) printf("  %04X: ", i);
                            printf("%02X ", gameinfo[i]);
                            if (i % 16 == 15 || i == gi_len - 1) printf("\n");
                        }
                    }

                    if (buf[1] == 0x2F) {
                        sendto(sock_6112, (char*)gameinfo, gi_len, 0,
                               (struct sockaddr*)&from, sizeof(from));
                        printf("  -> Replied GAMEINFO to %s:%d\n",
                               inet_ntoa(from.sin_addr), ntohs(from.sin_port));
                    }
                }
            }
        }

        // Broadcast GAMEINFO + REFRESHGAME every 3 sec
        DWORD now = GetTickCount();
        if (now - last_send >= 3000) {
            last_send = now;
            struct sockaddr_in addr = {0};
            addr.sin_family = AF_INET;

            for (int port = 6112; port <= 6120; port++) {
                addr.sin_port = htons((unsigned short)port);
                addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                sendto(sock_send, (char*)gameinfo, gi_len, 0, (struct sockaddr*)&addr, sizeof(addr));
                sendto(sock_send, (char*)refresh, 16, 0, (struct sockaddr*)&addr, sizeof(addr));
            }
            printf("Broadcast GAMEINFO+REFRESH\n");
        }

        Sleep(50);
    }
}
