// Minimal GAMEINFO broadcaster - like GHost++ does it.
// Ephemeral port -> broadcast:6112, just GAMEINFO (0x30).

#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>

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

int main(void) {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2,2), &wsa);

    // Ephemeral port - NO bind, just like GHost++
    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    BOOL b = TRUE;
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, (char*)&b, sizeof(b));

    // Build stat string raw data
    unsigned char raw[256];
    int rs = 0;

    // MapFlags: fast speed + default vis + teams + fixed
    unsigned int mf = 0x00064802;
    memcpy(raw+rs, &mf, 4); rs += 4;
    // Unknown byte
    raw[rs++] = 0;
    // Map width
    unsigned short w = 32; memcpy(raw+rs, &w, 2); rs += 2;
    // Map height
    unsigned short h = 32; memcpy(raw+rs, &h, 2); rs += 2;
    // Map CRC
    unsigned int crc = 0xDEADBEEF;
    memcpy(raw+rs, &crc, 4); rs += 4;
    // Map path (null terminated)
    const char* path = "Maps\\(2)BootyBay.w3m";
    memcpy(raw+rs, path, strlen(path)+1); rs += (int)strlen(path)+1;
    // Host name (null terminated)
    const char* host = "Test";
    memcpy(raw+rs, host, strlen(host)+1); rs += (int)strlen(host)+1;
    // Extra null
    raw[rs++] = 0;

    unsigned char enc[512];
    int el = EncodeStatString(raw, rs, enc, sizeof(enc));

    // Build GAMEINFO packet
    const char* gamename = "HotJoin Test";
    int nl = (int)strlen(gamename);

    unsigned char pkt[1024];
    int p = 0;

    // Header
    pkt[p++] = 0xF7;
    pkt[p++] = 0x30;
    p += 2; // length placeholder

    // Product: PX3W
    pkt[p++] = 0x50; pkt[p++] = 0x58; pkt[p++] = 0x33; pkt[p++] = 0x57;

    // Version: 26
    *(unsigned int*)(pkt+p) = 26; p += 4;

    // HostCounter
    *(unsigned int*)(pkt+p) = 1; p += 4;

    // EntryKey
    *(unsigned int*)(pkt+p) = 1337; p += 4;

    // GameName + null
    memcpy(pkt+p, gamename, nl+1); p += nl+1;

    // Password (empty = just null)
    pkt[p++] = 0;

    // Encoded stat string + null terminator
    memcpy(pkt+p, enc, el); p += el;
    pkt[p++] = 0;

    // SlotsTotal
    *(unsigned int*)(pkt+p) = 12; p += 4;
    // MapGameType (1 = custom)
    *(unsigned int*)(pkt+p) = 1; p += 4;
    // Unknown (always 1)
    *(unsigned int*)(pkt+p) = 1; p += 4;
    // SlotsOpen
    *(unsigned int*)(pkt+p) = 10; p += 4;
    // Uptime
    *(unsigned int*)(pkt+p) = 0; p += 4;
    // GamePort
    *(unsigned short*)(pkt+p) = 6112; p += 2;

    // Write length
    *(unsigned short*)(pkt+2) = (unsigned short)p;

    printf("GAMEINFO packet: %d bytes\n", p);
    printf("Hex: ");
    for (int i = 0; i < (p < 40 ? p : 40); i++) printf("%02X ", pkt[i]);
    printf("...\n\n");

    struct sockaddr_in dest;
    dest.sin_family = AF_INET;
    dest.sin_addr.s_addr = INADDR_BROADCAST;
    dest.sin_port = htons(6112);

    printf("Broadcasting GAMEINFO to multiple targets:6112 every 3 sec...\n");
    printf("Start WC3, open LAN browser.\n\n");

    while (1) {
        // Try ALL possible delivery methods
        struct sockaddr_in d;
        d.sin_family = AF_INET;
        d.sin_port = htons(6112);

        // 1. 255.255.255.255 (limited broadcast)
        d.sin_addr.s_addr = INADDR_BROADCAST;
        sendto(sock, (char*)pkt, p, 0, (struct sockaddr*)&d, sizeof(d));

        // 2. 127.0.0.1 (loopback)
        d.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        sendto(sock, (char*)pkt, p, 0, (struct sockaddr*)&d, sizeof(d));

        // 3. 192.168.1.145 (direct to own IP)
        d.sin_addr.s_addr = inet_addr("192.168.1.145");
        sendto(sock, (char*)pkt, p, 0, (struct sockaddr*)&d, sizeof(d));

        // 4. 192.168.1.255 (subnet broadcast)
        d.sin_addr.s_addr = inet_addr("192.168.1.255");
        sendto(sock, (char*)pkt, p, 0, (struct sockaddr*)&d, sizeof(d));

        printf("Sent to broadcast, loopback, own-IP, subnet (%d bytes)\n", p);
        Sleep(3000);
    }
}
