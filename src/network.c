#include "hotjoin.h"
#include "addresses.h"
#include "diagnostics.h"
#include "storm_hook.h"
#include <stdio.h>

// Storm.dll network functions we'll hook
// Storm uses ordinals, not names. Key functions:
//   SNetReceiveMessage (ordinal 119) - receives network messages
//   SNetSendMessage    (ordinal 127) - sends network messages
// Alternatively, we hook Winsock recv/send at the IAT level in game.dll

// Original function pointers (saved before hooking)
static int (WINAPI *Original_recv)(SOCKET s, char* buf, int len, int flags) = NULL;
static int (WINAPI *Original_send)(SOCKET s, const char* buf, int len, int flags) = NULL;

// Listen socket for incoming hot-join connections
static SOCKET g_listen_socket = INVALID_SOCKET;
static HANDLE g_listen_thread = NULL;
static HANDLE g_listen_ready_event = NULL;
static volatile BOOL g_listen_running = FALSE;
static volatile BOOL g_listen_bound = FALSE;

static void LogHexDump(const char* label, const uint8_t* data, int len) {
    char line[128];
    int pos = 0;

    HotJoin_Log("%s (%d bytes):", label, len);
    for (int i = 0; i < len; i++) {
        pos += snprintf(line + pos, sizeof(line) - pos, "%02X ", data[i]);
        if ((i % 16) == 15 || i == len - 1) {
            HotJoin_Log("  %s", line);
            pos = 0;
            line[0] = 0;
        }
    }
}

// ------------------------------------------------------------------
// Parse W3GS_REQJOIN (0x1E) packet
// Format:
//   [0] 0xF7
//   [1] 0x1E
//   [2-3] packet length (uint16 LE)
//   [4-7] host counter (uint32)
//   [8-11] entry key (uint32)
//   [12] unknown
//   [13-14] listen port (uint16)
//   [15-18] peer key (uint32)
//   [19+] player name (null-terminated)
//   [after name] padding to uint32 boundary
//   [+] internal sockaddr_in (16 bytes)
// ------------------------------------------------------------------
static BOOL ParseJoinRequest(const uint8_t* data, int len, PendingPlayer* out) {
    if (len < 20) return FALSE;
    if (data[0] != W3GS_HEADER || data[1] != W3GS_REQJOIN) return FALSE;

    uint16_t pkt_len = *(uint16_t*)(data + 2);
    if (pkt_len > len) return FALSE;

    out->external_port = *(uint16_t*)(data + 13);

    // Player name starts at offset 19
    int name_start = 19;
    int name_len = 0;
    while (name_start + name_len < len && data[name_start + name_len] != 0) {
        name_len++;
        if (name_len >= 31) break;
    }
    memcpy(out->name, data + name_start, name_len);
    out->name[name_len] = 0;

    // Internal sockaddr-ish block follows after name + 4 unknown bytes.
    // GHost++ parses internal IP at name_len + 26 from packet start.
    int after_name = name_start + name_len + 1;
    if (after_name + 10 <= len) {
        out->internal_port = *(uint16_t*)(data + after_name + 4);
        out->internal_ip   = *(uint32_t*)(data + after_name + 6);
    }

    out->pending = 1;
    out->accepted = 0;
    out->request_tick = GetTickCount();

    return TRUE;
}

// ------------------------------------------------------------------
// Listener thread: accepts TCP connections on a secondary port
// This is separate from the main game port (6112).
// Hot-joining players connect to this port.
// ------------------------------------------------------------------
#define HOTJOIN_LISTEN_PORT 6120

static DWORD WINAPI ListenThread(LPVOID param) {
    (void)param;

    struct sockaddr_in addr;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(HOTJOIN_LISTEN_PORT);

    // Ensure Winsock is initialized (DLL may load before WC3 calls WSAStartup)
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);

    g_listen_socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (g_listen_socket == INVALID_SOCKET) {
        HotJoin_Log("ListenThread: socket() failed err=%d", WSAGetLastError());
        g_listen_bound = FALSE;
        if (g_listen_ready_event) SetEvent(g_listen_ready_event);
        return 1;
    }

    // NO SO_REUSEADDR — only one instance should own port 6120
    // Second instance's bind will fail silently, which is correct

    if (bind(g_listen_socket, (struct sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        HotJoin_Log("ListenThread: bind(%d) failed err=%d", HOTJOIN_LISTEN_PORT, WSAGetLastError());
        closesocket(g_listen_socket);
        g_listen_socket = INVALID_SOCKET;
        g_listen_bound = FALSE;
        if (g_listen_ready_event) SetEvent(g_listen_ready_event);
        return 1;
    }

    if (listen(g_listen_socket, 4) == SOCKET_ERROR) {
        HotJoin_Log("ListenThread: listen() failed err=%d", WSAGetLastError());
        closesocket(g_listen_socket);
        g_listen_socket = INVALID_SOCKET;
        g_listen_bound = FALSE;
        if (g_listen_ready_event) SetEvent(g_listen_ready_event);
        return 1;
    }

    g_listen_running = TRUE;
    g_listen_bound = TRUE;
    HotJoin_Log("ListenThread: listening on port %d", HOTJOIN_LISTEN_PORT);
    if (g_listen_ready_event) SetEvent(g_listen_ready_event);

    while (g_listen_running) {
        struct sockaddr_in client_addr;
        int client_len = sizeof(client_addr);

        // Set timeout so we can check g_listen_running
        struct timeval tv;
        tv.tv_sec = 1;
        tv.tv_usec = 0;

        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(g_listen_socket, &fds);

        int sel = select(0, &fds, NULL, NULL, &tv);
        if (sel <= 0) continue;

        SOCKET client = accept(g_listen_socket, (struct sockaddr*)&client_addr, &client_len);
        if (client == INVALID_SOCKET) continue;

        HotJoin_Log("ListenThread: connection from %s:%d",
                    inet_ntoa(client_addr.sin_addr), ntohs(client_addr.sin_port));

        // Read the W3GS join request
        uint8_t buf[512];
        int received = recv(client, (char*)buf, sizeof(buf), 0);
        if (received <= 0) {
            HotJoin_Log("ListenThread: recv failed (%d)", received);
            closesocket(client);
            continue;
        }
        HotJoin_Log("ListenThread: received %d bytes, pkt=0x%02X", received, buf[1]);

        // Sideband .w3z checkpoint download request ("HJW3Z1") on the same port 6120
        if (received >= 6 && memcmp(buf, HOTJOIN_W3Z_REQ, 6) == 0) {
            HotJoin_Log("ListenThread: serving .w3z checkpoint to %s:%d",
                        inet_ntoa(client_addr.sin_addr), ntohs(client_addr.sin_port));
            StormHook_ServeW3zCheckpoint(client);
            closesocket(client);
            continue;
        }

        LogHexDump("ListenThread: REQJOIN raw", buf, received);
        Diag_DumpPacket("JOIN", "recv", "REQJOIN", buf, received);

        // Check if it's a valid W3GS join request
        if (received >= 4 && buf[0] == W3GS_HEADER && buf[1] == W3GS_REQJOIN) {
            if (!Diag_AllowLobbyJoin()) {
                HotJoin_Log("ListenThread: REJECTED - diagnostic mode '%s' blocks lobby join",
                            Diag_ModeName());
                closesocket(client);
                continue;
            }

            EnterCriticalSection(&g_hotjoin.lock);

            if (g_hotjoin.state != HOTJOIN_STATE_ENABLED) {
                HotJoin_Log("ListenThread: REJECTED - hotjoin not enabled (state=%d)", g_hotjoin.state);
            } else if (g_hotjoin.pending_count >= HOTJOIN_MAX_PENDING) {
                HotJoin_Log("ListenThread: REJECTED - pending queue full");
            } else {
                PendingPlayer* pp = &g_hotjoin.pending[g_hotjoin.pending_count];
                memset(pp, 0, sizeof(PendingPlayer));

                if (ParseJoinRequest(buf, received, pp)) {
                    pp->socket = client;
                    uint16_t req_listen_port = pp->external_port;
                    pp->external_ip = client_addr.sin_addr.s_addr;
                    pp->external_port = ntohs(client_addr.sin_port);
                    pp->player_id = HotJoin_FindFreeSlot();

                    HotJoin_Log("ListenThread: player '%s' -> slot %d req_port=%u tcp_source=%u internal_port=%u (open_slots=%d)",
                                pp->name, pp->player_id, req_listen_port,
                                pp->external_port, pp->internal_port,
                                g_hotjoin.open_slot_count);

                    if (pp->player_id >= 0) {
                        pp->accepted = 1;
                        pp->pending = 0;
                        g_hotjoin.pending_count++;
                        client = INVALID_SOCKET;
                        HotJoin_Log("ListenThread: AUTO-ACCEPTED as pending[%d]", g_hotjoin.pending_count - 1);
                    } else {
                        HotJoin_Log("ListenThread: REJECTED - no free slot");
                    }
                } else {
                    HotJoin_Log("ListenThread: REJECTED - parse failed");
                }
            }

            LeaveCriticalSection(&g_hotjoin.lock);
        }

        // Close socket if we didn't keep it
        if (client != INVALID_SOCKET) {
            closesocket(client);
        }
    }

    return 0;
}

// ------------------------------------------------------------------
// Install / remove network hook
// ------------------------------------------------------------------
BOOL HotJoin_InstallNetworkHook(void) {
    DWORD wait_result;

    if (g_listen_thread) return g_listen_bound;

    g_listen_bound = FALSE;
    if (g_listen_ready_event) {
        CloseHandle(g_listen_ready_event);
    }
    g_listen_ready_event = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!g_listen_ready_event) {
        HotJoin_Log("ListenThread: CreateEvent failed err=%lu", GetLastError());
        return FALSE;
    }

    // Start the listener thread on a separate port
    g_listen_thread = CreateThread(NULL, 0, ListenThread, NULL, 0, NULL);
    if (!g_listen_thread) {
        HotJoin_Log("ListenThread: CreateThread failed err=%lu", GetLastError());
        CloseHandle(g_listen_ready_event);
        g_listen_ready_event = NULL;
        return FALSE;
    }

    wait_result = WaitForSingleObject(g_listen_ready_event, 1000);
    if (wait_result == WAIT_TIMEOUT) {
        HotJoin_Log("ListenThread: bind status timeout");
    }

    return g_listen_bound;
}

void HotJoin_RemoveNetworkHook(void) {
    g_listen_running = FALSE;

    if (g_listen_socket != INVALID_SOCKET) {
        closesocket(g_listen_socket);
        g_listen_socket = INVALID_SOCKET;
    }

    if (g_listen_thread) {
        WaitForSingleObject(g_listen_thread, 3000);
        CloseHandle(g_listen_thread);
        g_listen_thread = NULL;
    }

    if (g_listen_ready_event) {
        CloseHandle(g_listen_ready_event);
        g_listen_ready_event = NULL;
    }

    g_listen_bound = FALSE;
}
