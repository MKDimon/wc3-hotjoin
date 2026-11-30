#include <stdint.h>
#include <stdio.h>
#include <string.h>

static const uint8_t captured_gameinfo[] = {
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

static uint16_t le16(const uint8_t* p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int decode_stat_string(const uint8_t* data, int len,
                              uint8_t* out, int out_size) {
    int out_pos = 0;

    for (int i = 0; i < len; ) {
        uint8_t mask = data[i++];

        for (int j = 0; j < 7 && i < len; j++, i++) {
            if (out_pos >= out_size) return out_pos;

            if (mask & (uint8_t)(1 << (j + 1))) {
                out[out_pos++] = data[i];
            } else {
                out[out_pos++] = (uint8_t)(data[i] - 1);
            }
        }
    }

    return out_pos;
}

static void print_hex(const char* label, const uint8_t* data, int len) {
    printf("%s (%d):", label, len);
    for (int i = 0; i < len; i++) {
        if (i % 16 == 0) printf("\n  %04X: ", i);
        printf("%02X ", data[i]);
    }
    printf("\n");
}

static void print_cstr_bytes(const char* label, const uint8_t* data, int len) {
    printf("%s len=%d value=\"", label, len);
    for (int i = 0; i < len; i++) {
        uint8_t c = data[i];
        putchar((c >= 32 && c < 127) ? (char)c : '.');
    }
    printf("\"\n");
}

static void dump_gameinfo(const char* label, const uint8_t* pkt, int len) {
    printf("=== %s ===\n", label);
    printf("packet_len=%d header_len=%u id=0x%02X product=%c%c%c%c version=%u\n",
           len, le16(pkt + 2), pkt[1], pkt[4], pkt[5], pkt[6], pkt[7],
           le32(pkt + 8));
    printf("host_counter=0x%08X entry_key=0x%08X\n",
           le32(pkt + 12), le32(pkt + 16));

    int game_start = 20;
    int game_end = game_start;
    while (game_end < len && pkt[game_end] != 0) game_end++;
    print_cstr_bytes("game_name", pkt + game_start, game_end - game_start);

    int password_start = game_end + 1;
    int password_end = password_start;
    while (password_end < len && pkt[password_end] != 0) password_end++;
    print_cstr_bytes("password", pkt + password_start, password_end - password_start);

    int stat_start = password_end + 1;
    int stat_end = stat_start;
    while (stat_end < len && pkt[stat_end] != 0) stat_end++;
    print_hex("encoded_stat", pkt + stat_start, stat_end - stat_start);

    uint8_t raw[512];
    int raw_len = decode_stat_string(pkt + stat_start, stat_end - stat_start,
                                     raw, sizeof(raw));
    print_hex("raw_stat", raw, raw_len);

    if (raw_len >= 13) {
        printf("map_flags=0x%08X unknown=%u width=%u height=%u map_crc=0x%08X\n",
               le32(raw), raw[4], le16(raw + 5), le16(raw + 7), le32(raw + 9));
    }

    int path_start = 13;
    int path_end = path_start;
    while (path_end < raw_len && raw[path_end] != 0) path_end++;
    if (path_end < raw_len) {
        print_cstr_bytes("map_path", raw + path_start, path_end - path_start);
    }

    int host_start = path_end + 1;
    int host_end = host_start;
    while (host_end < raw_len && raw[host_end] != 0) host_end++;
    if (host_end < raw_len) {
        print_cstr_bytes("host_name", raw + host_start, host_end - host_start);
    }

    int extra_start = host_end + 1;
    if (extra_start < raw_len) {
        print_hex("stat_extra_after_host", raw + extra_start, raw_len - extra_start);
    }

    int tail = stat_end + 1;
    printf("tail_offset=%d tail_len=%d\n", tail, len - tail);
    if (tail + 22 <= len) {
        printf("slots_total=%u game_type=0x%08X unknown2=%u slots_open=%u uptime=%u port=%u\n",
               le32(pkt + tail), le32(pkt + tail + 4), le32(pkt + tail + 8),
               le32(pkt + tail + 12), le32(pkt + tail + 16), le16(pkt + tail + 20));
    }
    printf("\n");
}

int main(void) {
    dump_gameinfo("captured", captured_gameinfo, (int)sizeof(captured_gameinfo));
    return 0;
}
