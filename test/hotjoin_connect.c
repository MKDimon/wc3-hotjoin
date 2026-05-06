// HotJoin Connect - подключается к хосту и имитирует WC3 клиент
// Тестирует весь pipeline: TCP connect → REQJOIN → lobby_sim → загрузка
//
// Использование: hotjoin_connect.exe [host_ip] [port]
// По умолчанию: localhost 6120

#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>

#pragma comment(lib, "ws2_32.lib")

void hex_dump(const unsigned char* data, int len) {
    for (int i = 0; i < len; i++) {
        if (i % 16 == 0) printf("  %04X: ", i);
        printf("%02X ", data[i]);
        if (i % 16 == 15 || i == len - 1) printf("\n");
    }
}

int main(int argc, char** argv) {
    const char* host = "127.0.0.1";
    int port = 6120;
    if (argc > 1) host = argv[1];
    if (argc > 2) port = atoi(argv[2]);

    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);

    printf("=== HotJoin Connect ===\n");
    printf("Connecting to %s:%d...\n", host, port);

    SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in addr;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr(host);
    addr.sin_port = htons((unsigned short)port);

    if (connect(sock, (struct sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        printf("FAILED to connect (err=%d)\n", WSAGetLastError());
        printf("Make sure WC3 is running with HotJoin map.\n");
        closesocket(sock);
        WSACleanup();
        return 1;
    }
    printf("Connected!\n\n");

    // Build W3GS_REQJOIN (0x1E)
    // Format: header(4) + host_counter(4) + entry_key(4) + unknown(1) +
    //         listen_port(2) + peer_key(4) + player_name(N+1) +
    //         padding(1-4) + internal_sockaddr(16)
    unsigned char reqjoin[128];
    int p = 0;

    reqjoin[p++] = 0xF7;  // header
    reqjoin[p++] = 0x1E;  // REQJOIN
    p += 2;               // length placeholder

    // Host counter (from CREATEGAME, we use 1)
    *(unsigned int*)(reqjoin + p) = 1; p += 4;
    // Entry key
    *(unsigned int*)(reqjoin + p) = 0; p += 4;
    // Unknown byte
    reqjoin[p++] = 0;
    // Listen port
    *(unsigned short*)(reqjoin + p) = htons(6112); p += 2;
    // Peer key
    *(unsigned int*)(reqjoin + p) = 12345; p += 4;
    // Player name
    const char* name = "HotJoinPlayer";
    memcpy(reqjoin + p, name, strlen(name) + 1);
    p += (int)strlen(name) + 1;
    // Padding to align
    reqjoin[p++] = 0;
    // Internal sockaddr_in (16 bytes)
    struct sockaddr_in internal = {0};
    internal.sin_family = AF_INET;
    internal.sin_port = htons(6112);
    internal.sin_addr.s_addr = inet_addr("127.0.0.1");
    memcpy(reqjoin + p, &internal, 16);
    p += 16;

    // Write length
    *(unsigned short*)(reqjoin + 2) = (unsigned short)p;

    printf("Sending REQJOIN (%d bytes):\n", p);
    hex_dump(reqjoin, p);
    send(sock, (char*)reqjoin, p, 0);
    printf("\nWaiting for responses...\n\n");

    // Read responses
    unsigned char buf[4096];
    int total_received = 0;

    while (1) {
        // Non-blocking check with timeout
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(sock, &fds);
        struct timeval tv = {5, 0}; // 5 sec timeout

        int sel = select(0, &fds, NULL, NULL, &tv);
        if (sel <= 0) {
            if (sel == 0) printf("[timeout - no data for 5 sec]\n");
            else printf("[select error %d]\n", WSAGetLastError());
            continue;
        }

        int received = recv(sock, (char*)buf, sizeof(buf), 0);
        if (received <= 0) {
            printf("Connection closed (recv=%d, err=%d)\n", received, WSAGetLastError());
            break;
        }

        total_received += received;

        // Parse W3GS packets
        int offset = 0;
        while (offset + 4 <= received) {
            if (buf[offset] != 0xF7) {
                printf("Non-W3GS data at offset %d\n", offset);
                break;
            }
            unsigned char pkt_id = buf[offset + 1];
            unsigned short pkt_len = *(unsigned short*)(buf + offset + 2);

            const char* pkt_name = "UNKNOWN";
            switch (pkt_id) {
                case 0x04: pkt_name = "SLOTINFOJOIN"; break;
                case 0x05: pkt_name = "REJECTJOIN"; break;
                case 0x06: pkt_name = "PLAYERINFO"; break;
                case 0x08: pkt_name = "PLAYERLOADED"; break;
                case 0x09: pkt_name = "SLOTINFO"; break;
                case 0x0A: pkt_name = "COUNTDOWN_START"; break;
                case 0x0B: pkt_name = "COUNTDOWN_END"; break;
                case 0x0C: pkt_name = "INCOMING_ACTION"; break;
                case 0x0F: pkt_name = "CHAT_FROM_HOST"; break;
                case 0x3D: pkt_name = "MAPCHECK"; break;
                case 0x01: pkt_name = "PING_FROM_HOST"; break;
            }

            printf("<<< %s (0x%02X) %d bytes\n", pkt_name, pkt_id, pkt_len);
            if (pkt_len <= 64) {
                hex_dump(buf + offset, pkt_len > received - offset ? received - offset : pkt_len);
            }
            printf("\n");

            // Auto-respond to some packets
            if (pkt_id == 0x3D) {
                // MAPCHECK -> respond with MAPSIZE (0x42)
                unsigned char mapsize[8] = {0xF7, 0x42, 0x08, 0x00, 0x01, 0x00, 0x00, 0x00};
                // Pretend we have the map (size matches)
                // Copy map size from MAPCHECK if present
                if (pkt_len > 8) {
                    // Find map size in MAPCHECK packet
                    // For now just send a simple response
                }
                printf(">>> Sending MAPSIZE response\n");
                send(sock, (char*)mapsize, 8, 0);
            }

            if (pkt_id == 0x0B) {
                // COUNTDOWN_END -> respond with GAMELOADED_SELF (0x23)
                unsigned char loaded[4] = {0xF7, 0x23, 0x04, 0x00};
                printf(">>> Sending GAMELOADED_SELF\n");
                send(sock, (char*)loaded, 4, 0);
            }

            if (pkt_id == 0x01) {
                // PING -> respond with PONG (0x46)
                unsigned char pong[8] = {0xF7, 0x46, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00};
                if (pkt_len >= 8) memcpy(pong + 4, buf + offset + 4, 4);
                send(sock, (char*)pong, 8, 0);
            }

            if (pkt_id == 0x0C) {
                // INCOMING_ACTION -> respond with KEEPALIVE (0x27)
                unsigned char keepalive[8] = {0xF7, 0x27, 0x08, 0x00, 0x01, 0x00, 0x00, 0x00};
                send(sock, (char*)keepalive, 8, 0);
            }

            offset += pkt_len;
            if (pkt_len == 0) break;
        }
    }

    printf("\nTotal received: %d bytes\n", total_received);
    closesocket(sock);
    WSACleanup();
    return 0;
}
