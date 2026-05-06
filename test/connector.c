// HotJoin Connector v3 — replays EXACT captured WC3 GAMEINFO bytes
// Only changes: host counter and port field

#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2,2), &wsa);

    // EXACT bytes captured from real WC3 GAMEINFO (139 bytes)
    // Game: "Игра (MKDimon2)" on HotJoinTest map
    unsigned char real_gameinfo[] = {
        0xF7, 0x30, 0x8B, 0x00, 0x50, 0x58, 0x33, 0x57,
        0x1A, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
        0x3E, 0xD4, 0x59, 0x80, 0xD0, 0x98, 0xD0, 0xB3,
        0xD1, 0x80, 0xD0, 0xB0, 0x20, 0x28, 0x4D, 0x4B,
        0x44, 0x69, 0x6D, 0x6F, 0x6E, 0x32, 0x29, 0x00,
        0x00, 0x01, 0x03, 0x49, 0x07, 0x01, 0x01, 0x41,
        0x01, 0xE1, 0x41, 0x01, 0x07, 0x23, 0xE9, 0xE9,
        0x4D, 0x8B, 0x61, 0x71, 0x73, 0x5D, 0x29, 0x33,
        0x29, 0xF7, 0x4F, 0x67, 0x73, 0x65, 0x4D, 0x6F,
        0x75, 0x71, 0x6F, 0x65, 0x2F, 0x77, 0x33, 0x6D,
        0x01, 0x77, 0x4D, 0x4B, 0x45, 0x69, 0x6D, 0x6F,
        0x6F, 0x51, 0x33, 0x01, 0x01, 0x2D, 0x25, 0xBD,
        0x73, 0x23, 0x0B, 0x7D, 0x29, 0x93, 0x61, 0x61,
        0x6F, 0x67, 0xE3, 0x63, 0x27, 0x0B, 0x3D, 0xC5,
        0xE1, 0x01, 0xE3, 0x05, 0x00, 0x02, 0x00, 0x00,
        0x00, 0x09, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
        0x00, 0x02, 0x00, 0x00, 0x00, 0x0C, 0x00, 0x00,
        0x00, 0x05, 0x00
    };
    int gi_len = sizeof(real_gameinfo);

    // Change host counter to something unique (byte 12-15)
    *(unsigned int*)(real_gameinfo + 12) = 555;

    // Change port to 6120 (last 2 bytes)
    *(unsigned short*)(real_gameinfo + gi_len - 2) = 6120;

    // Socket bound to 6112
    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    BOOL opt = TRUE;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, (char*)&opt, sizeof(opt));
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, (char*)&opt, sizeof(opt));

    struct sockaddr_in bind_addr = {0};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = INADDR_ANY;
    bind_addr.sin_port = htons(6112);

    if (bind(sock, (struct sockaddr*)&bind_addr, sizeof(bind_addr)) == SOCKET_ERROR) {
        printf("Cannot bind 6112 (err=%d). Run BEFORE WC3.\n", WSAGetLastError());
        return 1;
    }
    printf("=== HotJoin Connector v3 (real bytes) ===\n");
    printf("Bound to 6112, GAMEINFO=%d bytes, port=6120\n", gi_len);
    printf("Responding to SEARCHGAME with REAL WC3 GAMEINFO bytes\n\n");

    // Also build CREATEGAME with same host counter
    unsigned char create[16] = {
        0xF7, 0x31, 0x10, 0x00,
        0x50, 0x58, 0x33, 0x57,
        0x1A, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00
    };
    *(unsigned int*)(create + 12) = 555;

    unsigned char refresh[16] = {
        0xF7, 0x32, 0x10, 0x00,
        0x00, 0x00, 0x00, 0x00,
        0x01, 0x00, 0x00, 0x00,
        0x02, 0x00, 0x00, 0x00
    };
    *(unsigned int*)(refresh + 4) = 555;

    // Send initial CREATEGAME
    struct sockaddr_in bcast = {0};
    bcast.sin_family = AF_INET;
    bcast.sin_addr.s_addr = INADDR_BROADCAST;
    bcast.sin_port = htons(6112);
    sendto(sock, (char*)create, 16, 0, (struct sockaddr*)&bcast, sizeof(bcast));
    printf("Sent CREATEGAME\n");

    DWORD last = 0;
    while (1) {
        struct timeval tv = {0, 100000};
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(sock, &fds);

        if (select(0, &fds, NULL, NULL, &tv) > 0) {
            unsigned char buf[512];
            struct sockaddr_in from = {0};
            int fromlen = sizeof(from);
            int r = recvfrom(sock, (char*)buf, sizeof(buf), 0,
                            (struct sockaddr*)&from, &fromlen);
            if (r >= 4 && buf[0] == 0xF7 && buf[1] == 0x2F) {
                printf("SEARCHGAME from %s:%d -> replying GAMEINFO\n",
                       inet_ntoa(from.sin_addr), ntohs(from.sin_port));
                sendto(sock, (char*)real_gameinfo, gi_len, 0,
                       (struct sockaddr*)&from, sizeof(from));
            }
        }

        DWORD now = GetTickCount();
        if (now - last >= 5000) {
            last = now;
            sendto(sock, (char*)refresh, 16, 0, (struct sockaddr*)&bcast, sizeof(bcast));
        }

        Sleep(10);
    }
}
