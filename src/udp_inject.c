#include "udp_inject.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <tlhelp32.h>

extern void HotJoin_Log(const char* fmt, ...);

// Packets to inject
static unsigned char g_gameinfo_buf[512];
static int g_gameinfo_len = 0;
static volatile int g_inject_pending = 0;
static int g_inject_phase = 0;  // 0=creategame, 1=refreshgame, 2+=gameinfo cycle
static DWORD g_last_inject_tick = 0;
static uint32_t g_inject_hc = 888;

// Pre-built CREATEGAME and REFRESHGAME
static unsigned char g_create[16] = {
    0xF7, 0x31, 0x10, 0x00,
    0x50, 0x58, 0x33, 0x57,
    0x1A, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00
};
static unsigned char g_refresh[16] = {
    0xF7, 0x32, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00,
    0x02, 0x00, 0x00, 0x00
};

// Original recvfrom
static int (WSAAPI *Real_recvfrom)(SOCKET s, char* buf, int len, int flags,
                                    struct sockaddr* from, int* fromlen) = NULL;

static void FillFakeFrom(struct sockaddr* from, int* fromlen) {
    if (from && fromlen && *fromlen >= (int)sizeof(struct sockaddr_in)) {
        struct sockaddr_in* sin = (struct sockaddr_in*)from;
        sin->sin_family = AF_INET;
        sin->sin_port = htons(6112);
        sin->sin_addr.s_addr = inet_addr("192.168.1.145");
    }
}

static volatile int g_recvfrom_calls = 0;
static DWORD g_last_log_tick = 0;

static int WSAAPI Hooked_recvfrom(SOCKET s, char* buf, int len, int flags,
                                   struct sockaddr* from, int* fromlen) {
    g_recvfrom_calls++;
    DWORD now_log = GetTickCount();
    if (now_log - g_last_log_tick > 5000) {
        g_last_log_tick = now_log;
        HotJoin_Log("RECVFROM: calls=%d pending=%d phase=%d",
                    g_recvfrom_calls, g_inject_pending, g_inject_phase);
    }

    if (!g_inject_pending) {
        return Real_recvfrom(s, buf, len, flags, from, fromlen);
    }

    // Call real recvfrom with MSG_PEEK first to not starve real traffic
    // But simpler: alternate between real and injected
    DWORD now = GetTickCount();

    // Call real recvfrom
    int result = Real_recvfrom(s, buf, len, flags, from, fromlen);

    // Check if we got our dummy wake packet (0xF7 0xFF)
    if (result >= 4 && (unsigned char)buf[0] == 0xF7 && (unsigned char)buf[1] == 0xFF) {
        if (len >= g_gameinfo_len && now - g_last_inject_tick >= 2000) {
            g_last_inject_tick = now;
            g_inject_phase++;

            int cycle = g_inject_phase % 4;
            if (cycle == 0) {
                // CREATEGAME
                memcpy(buf, g_create, 16);
                FillFakeFrom(from, fromlen);
                return 16;
            } else if (cycle == 2 && g_gameinfo_len > 0) {
                // GAMEINFO (full game details)
                memcpy(buf, g_gameinfo_buf, g_gameinfo_len);
                FillFakeFrom(from, fromlen);
                return g_gameinfo_len;
            } else {
                // REFRESHGAME
                memcpy(buf, g_refresh, 16);
                FillFakeFrom(from, fromlen);
                return 16;
            }
        }
        WSASetLastError(WSAEWOULDBLOCK);
        return SOCKET_ERROR;
    }

    return result;
}

void UdpInject_SetGameInfo(const unsigned char* data, int len) {
    if (len > (int)sizeof(g_gameinfo_buf)) return;
    memcpy(g_gameinfo_buf, data, len);
    g_gameinfo_len = len;

    // Set host counter in all packets
    *(uint32_t*)(g_create + 12) = g_inject_hc;
    *(uint32_t*)(g_refresh + 4) = g_inject_hc;

    g_inject_phase = 0;
    g_inject_pending = 1;
    HotJoin_Log("UdpInject: queued CREATEGAME+REFRESHGAME+GAMEINFO (hc=%d, gi=%d bytes)",
                g_inject_hc, len);
}

// Background thread: sends dummy UDP to localhost:6112 to wake up select()
static DWORD WINAPI WakeThread(LPVOID param) {
    (void)param;
    WSADATA wsa;
    WSAStartup(MAKEWORD(2,2), &wsa);

    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(6112);

    unsigned char dummy[4] = {0xF7, 0xFF, 0x04, 0x00};

    while (g_inject_pending) {
        for (int port = 6112; port <= 6120; port++) {
            addr.sin_port = htons((unsigned short)port);
            sendto(sock, (char*)dummy, 4, 0, (struct sockaddr*)&addr, sizeof(addr));
        }
        Sleep(2000);
    }
    closesocket(sock);
    return 0;
}

// IAT patching (same as udp_sniff.c)
static BOOL PatchIAT(HMODULE mod, const char* dll_name, void* old_func, void* new_func) {
    if (!mod || !old_func || !new_func) return FALSE;
    unsigned char* base = (unsigned char*)mod;
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return FALSE;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return FALSE;
    DWORD import_rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (!import_rva) return FALSE;
    IMAGE_IMPORT_DESCRIPTOR* imports = (IMAGE_IMPORT_DESCRIPTOR*)(base + import_rva);
    for (; imports->Name; imports++) {
        const char* name = (const char*)(base + imports->Name);
        if (_stricmp(name, dll_name) != 0) continue;
        IMAGE_THUNK_DATA* thunk = (IMAGE_THUNK_DATA*)(base + imports->FirstThunk);
        for (; thunk->u1.Function; thunk++) {
            if ((void*)(uintptr_t)thunk->u1.Function == old_func) {
                DWORD old_protect;
                VirtualProtect(&thunk->u1.Function, sizeof(void*), PAGE_EXECUTE_READWRITE, &old_protect);
                thunk->u1.Function = (ULONG_PTR)new_func;
                VirtualProtect(&thunk->u1.Function, sizeof(void*), old_protect, &old_protect);
                return TRUE;
            }
        }
    }
    return FALSE;
}

static HMODULE g_hooked_mod = NULL;
static char g_hooked_dll[64] = {0};

BOOL UdpInject_Install(void) {
    HMODULE wsock32 = GetModuleHandleA("wsock32.dll");
    if (!wsock32) { HotJoin_Log("UdpInject: no wsock32.dll"); return FALSE; }

    Real_recvfrom = (void*)GetProcAddress(wsock32, "recvfrom");
    if (!Real_recvfrom) { HotJoin_Log("UdpInject: no recvfrom"); return FALSE; }

    HotJoin_Log("UdpInject: recvfrom at 0x%08X", (uintptr_t)Real_recvfrom);

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return FALSE;

    MODULEENTRY32 me;
    me.dwSize = sizeof(me);
    int found = 0;

    if (Module32First(snap, &me)) {
        do {
            if (PatchIAT(me.hModule, "wsock32.dll", Real_recvfrom, Hooked_recvfrom)) {
                if (!g_hooked_mod) {
                    g_hooked_mod = me.hModule;
                    strncpy(g_hooked_dll, "wsock32.dll", sizeof(g_hooked_dll));
                }
                HotJoin_Log("UdpInject: hooked recvfrom in %s", me.szModule);
                found++;
            }
        } while (Module32Next(snap, &me));
    }
    CloseHandle(snap);

    // Start a thread that sends dummy UDP packets to wake up select()
    {
        static HANDLE wake_thread = NULL;
        if (!wake_thread) {
            wake_thread = CreateThread(NULL, 0, WakeThread, NULL, 0, NULL);
        }
    }

    HotJoin_Log("UdpInject: hooked %d modules", found);

    // Auto-inject hardcoded GAMEINFO so ALL instances see it in LAN
    if (found > 0) {
        static unsigned char gi[] = {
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
        *(uint32_t*)(gi + 12) = 888;
        *(uint16_t*)(gi + sizeof(gi) - 2) = 6120;
        UdpInject_SetGameInfo(gi, sizeof(gi));
    }

    return (found > 0);
}

void UdpInject_Remove(void) {
    g_inject_pending = 0;
    if (g_hooked_mod && Real_recvfrom) {
        PatchIAT(g_hooked_mod, g_hooked_dll, Hooked_recvfrom, Real_recvfrom);
        HotJoin_Log("UdpInject: removed");
    }
}
