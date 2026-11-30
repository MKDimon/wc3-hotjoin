#include "udp_inject.h"
#include "addresses.h"
#include "broadcast.h"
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
static volatile LONG g_wake_running = 0;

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

// Original recvfrom. Resolved from ws2_32 (the actual implementation body);
// on Win32 wsock32!recvfrom is a 1:1 wrapper over this, so calling the ws2_32
// version from the hook is correct regardless of which winsock DLL the caller
// originally imported recvfrom from.
static int (WSAAPI *Real_recvfrom)(SOCKET s, char* buf, int len, int flags,
                                    struct sockaddr* from, int* fromlen) = NULL;

static void FillFakeFrom(struct sockaddr* from, int* fromlen) {
    if (from && fromlen && *fromlen >= (int)sizeof(struct sockaddr_in)) {
        struct sockaddr_in* sin = (struct sockaddr_in*)from;
        sin->sin_family = AF_INET;
        sin->sin_port = htons(6112);
        sin->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    }
}

static volatile int g_recvfrom_calls = 0;
static DWORD g_last_log_tick = 0;

static DWORD WINAPI WakeThread(LPVOID param);

static void ReplyToSearchGame(SOCKET s, const char* buf, int result,
                              struct sockaddr* from, int* fromlen) {
    if (result < 4) return;
    if ((unsigned char)buf[0] != W3GS_HEADER || (unsigned char)buf[1] != W3GS_SEARCHGAME) return;
    if (!from || !fromlen || *fromlen < (int)sizeof(struct sockaddr_in)) return;

    unsigned char response[1024];
    int resp_len = Broadcast_BuildGameInfo(response, sizeof(response));
    if (resp_len <= 0) {
        HotJoin_Log("UdpInject: SEARCHGAME received, but broadcast is hidden");
        return;
    }

    int r = sendto(s, (char*)response, resp_len, 0, from, *fromlen);
    struct sockaddr_in* sin = (struct sockaddr_in*)from;
    HotJoin_Log("UdpInject: SEARCHGAME from %s:%d -> GAMEINFO via WC3 socket (ret=%d, len=%d)",
                inet_ntoa(sin->sin_addr), ntohs(sin->sin_port), r, resp_len);
}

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

    ReplyToSearchGame(s, buf, result, from, fromlen);

    return result;
}

void UdpInject_SetGameInfo(const unsigned char* data, int len) {
    int total = 0;
    int used = 0;
    int open = 0;

    if (len > (int)sizeof(g_gameinfo_buf)) return;
    memcpy(g_gameinfo_buf, data, len);
    g_gameinfo_len = len;

    // Use the REAL captured host counter so the injected CREATEGAME/REFRESHGAME
    // correlate with the GAMEINFO body (which carries the real counter). The old
    // hardcoded 888 made WC3's LAN list fail to match the trio and drop the entry.
    {
        uint32_t real_hc = Broadcast_GetHostCounter();
        if (real_hc != 0) {
            g_inject_hc = real_hc;
        }
    }

    // Set host counter in all packets
    *(uint32_t*)(g_create + 12) = g_inject_hc;
    *(uint32_t*)(g_refresh + 4) = g_inject_hc;
    if (Broadcast_GetSlotCounts(&total, &used, &open)) {
        if (total > 0 && open >= 0 && open <= total) {
            *(uint32_t*)(g_refresh + 8) = (uint32_t)used;
            *(uint32_t*)(g_refresh + 12) = (uint32_t)open;
        }
    }

    g_inject_phase = 0;
    g_inject_pending = 1;
    HotJoin_Log("UdpInject: queued CREATEGAME+REFRESHGAME+GAMEINFO (hc=%d, gi=%d bytes, refresh_used=%lu refresh_available=%lu)",
                g_inject_hc, len,
                (unsigned long)*(uint32_t*)(g_refresh + 8),
                (unsigned long)*(uint32_t*)(g_refresh + 12));

    if (InterlockedCompareExchange(&g_wake_running, 1, 0) == 0) {
        HANDLE thread = CreateThread(NULL, 0, WakeThread, NULL, 0, NULL);
        if (thread) {
            CloseHandle(thread);
        } else {
            InterlockedExchange(&g_wake_running, 0);
        }
    }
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
    InterlockedExchange(&g_wake_running, 0);
    return 0;
}

// IAT patching by ADDRESS (legacy; used for the clean-removal restore path where
// we already know the exact pointer we wrote).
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

// Patch the recvfrom import thunk, matching by NAME *or* ORDINAL.
//
// CRITICAL WC3 fact (confirmed via objdump): war3.exe AND Game.dll import
// recvfrom from WSOCK32.dll purely BY ORDINAL (every WSOCK32 import entry is
// 0x8000xxxx with no name string). recvfrom is wsock32 ordinal 17. So a
// name-only matcher finds NOTHING (the prior bug: "hooked 0 imports"), and an
// address-equality matcher misses Game.dll (whose bound pointer != our
// GetProcAddress result). Matching the ordinal in the Import Name Table is the
// only reliable key. ws2_32 imports (if any) are matched by name as a fallback.
//
// WSOCK32_RECVFROM_ORDINAL: export index 16, ordinal base 1 => ordinal 17.
#define WSOCK32_RECVFROM_ORDINAL 17u
static BOOL PatchRecvfromIAT(HMODULE mod, void* new_func, void** out_orig) {
    unsigned char* base = (unsigned char*)mod;
    IMAGE_DOS_HEADER* dos;
    IMAGE_NT_HEADERS* nt;
    DWORD import_rva;
    IMAGE_IMPORT_DESCRIPTOR* imports;

    if (!mod || !new_func) return FALSE;
    dos = (IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return FALSE;
    nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return FALSE;
    import_rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (!import_rva) return FALSE;

    imports = (IMAGE_IMPORT_DESCRIPTOR*)(base + import_rva);
    for (; imports->Name; imports++) {
        const char* dll = (const char*)(base + imports->Name);
        int is_wsock32 = (_stricmp(dll, "wsock32.dll") == 0);
        int is_ws2 = (_stricmp(dll, "ws2_32.dll") == 0);
        if (!is_wsock32 && !is_ws2) continue;

        // INT (names/ordinals) parallel to the live IAT (addresses).
        IMAGE_THUNK_DATA* int_thunk = imports->OriginalFirstThunk
            ? (IMAGE_THUNK_DATA*)(base + imports->OriginalFirstThunk)
            : (IMAGE_THUNK_DATA*)(base + imports->FirstThunk);
        IMAGE_THUNK_DATA* iat_thunk = (IMAGE_THUNK_DATA*)(base + imports->FirstThunk);
        for (; int_thunk->u1.AddressOfData; int_thunk++, iat_thunk++) {
            int match = 0;
            if (IMAGE_SNAP_BY_ORDINAL(int_thunk->u1.Ordinal)) {
                // By ordinal (the WC3 case): wsock32 recvfrom == ordinal 17.
                if (is_wsock32 &&
                    IMAGE_ORDINAL(int_thunk->u1.Ordinal) == WSOCK32_RECVFROM_ORDINAL) {
                    match = 1;
                }
            } else {
                IMAGE_IMPORT_BY_NAME* ibn =
                    (IMAGE_IMPORT_BY_NAME*)(base + int_thunk->u1.AddressOfData);
                if (_stricmp((const char*)ibn->Name, "recvfrom") == 0) match = 1;
            }
            if (!match) continue;

            {
                DWORD old_protect;
                if (out_orig) *out_orig = (void*)(uintptr_t)iat_thunk->u1.Function;
                VirtualProtect(&iat_thunk->u1.Function, sizeof(void*),
                               PAGE_EXECUTE_READWRITE, &old_protect);
                iat_thunk->u1.Function = (ULONG_PTR)new_func;
                VirtualProtect(&iat_thunk->u1.Function, sizeof(void*),
                               old_protect, &old_protect);
                return TRUE;
            }
        }
    }
    return FALSE;
}

// Track recvfrom IAT hooks across modules for clean removal. Match-by-name
// (PatchIATByName) returns each module's pre-patch pointer, which we store for
// an exact restore. WC3 modules (notably Game.dll) may import recvfrom in a way
// whose bound address does NOT equal GetProcAddress(wsock32/ws2_32), so we must
// NOT key off a single global address.
typedef struct {
    HMODULE module;
    void* original;   // the pointer the loader had bound (call-through + restore)
} UdpInjectHook;

static UdpInjectHook g_recvfrom_hooks[32];
static int g_recvfrom_hook_count = 0;

static int UdpInject_RecordHook(HMODULE module, void* original) {
    if (g_recvfrom_hook_count >= (int)(sizeof(g_recvfrom_hooks) / sizeof(g_recvfrom_hooks[0]))) {
        return 0;
    }
    g_recvfrom_hooks[g_recvfrom_hook_count].module = module;
    g_recvfrom_hooks[g_recvfrom_hook_count].original = original;
    g_recvfrom_hook_count++;
    return 1;
}

BOOL UdpInject_Install(void) {
    HMODULE ws2 = GetModuleHandleA("ws2_32.dll");
    HMODULE wsock32 = GetModuleHandleA("wsock32.dll");

    void* recvfrom_ws2 = ws2 ? (void*)GetProcAddress(ws2, "recvfrom") : NULL;
    void* recvfrom_wsock32 = wsock32 ? (void*)GetProcAddress(wsock32, "recvfrom") : NULL;

    if (!recvfrom_ws2 && !recvfrom_wsock32) {
        HotJoin_Log("UdpInject: no recvfrom export in ws2_32 or wsock32");
        return FALSE;
    }

    // Default real call path; per-module originals (recorded below) are used to
    // restore exactly, but for the actual passthrough this export is correct
    // since wsock32!recvfrom forwards into ws2_32!recvfrom on Win32.
    Real_recvfrom = recvfrom_wsock32 ? recvfrom_wsock32 : recvfrom_ws2;

    HotJoin_Log("UdpInject: ws2_32 recvfrom=0x%08X, wsock32 recvfrom=0x%08X",
                (uintptr_t)recvfrom_ws2, (uintptr_t)recvfrom_wsock32);

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return FALSE;

    MODULEENTRY32 me;
    me.dwSize = sizeof(me);
    int found = 0;
    int scanned = 0;

    if (Module32First(snap, &me)) {
        do {
            void* orig = NULL;
            scanned++;
            // Skip the winsock DLLs themselves and our own module.
            if (me.hModule == ws2 || me.hModule == wsock32) continue;
            if (_stricmp(me.szModule, "hotjoin.mix") == 0 ||
                _stricmp(me.szModule, "hotjoin.dll") == 0) continue;

            // Match the recvfrom import by ordinal/name so it catches Game.dll
            // (which imports recvfrom by WSOCK32 ordinal 17, no name string).
            if (PatchRecvfromIAT(me.hModule, Hooked_recvfrom, &orig)) {
                UdpInject_RecordHook(me.hModule, orig);
                // First real bound pointer found becomes the passthrough target.
                if (orig && (!Real_recvfrom || Real_recvfrom == Hooked_recvfrom)) {
                    Real_recvfrom = orig;
                }
                HotJoin_Log("UdpInject: hooked recvfrom in %s (orig=0x%08X)",
                            me.szModule, (uintptr_t)orig);
                found++;
            }
        } while (Module32Next(snap, &me));
    }
    CloseHandle(snap);

    HotJoin_Log("UdpInject: scanned %d modules, hooked %d recvfrom imports", scanned, found);

    return (found > 0);
}

void UdpInject_Remove(void) {
    int removed = g_recvfrom_hook_count;
    g_inject_pending = 0;
    for (int i = 0; i < g_recvfrom_hook_count; i++) {
        if (g_recvfrom_hooks[i].module && g_recvfrom_hooks[i].original) {
            // Restore by writing the saved original back over our Hooked_recvfrom
            // in the same module's recvfrom IAT slot (match by ordinal/name).
            PatchRecvfromIAT(g_recvfrom_hooks[i].module,
                             g_recvfrom_hooks[i].original, NULL);
        }
        g_recvfrom_hooks[i].module = NULL;
        g_recvfrom_hooks[i].original = NULL;
    }
    g_recvfrom_hook_count = 0;
    HotJoin_Log("UdpInject: removed %d recvfrom hooks", removed);
}
