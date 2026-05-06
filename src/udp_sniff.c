#include "udp_sniff.h"
#include <winsock2.h>
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <tlhelp32.h>

extern void HotJoin_Log(const char* fmt, ...);

sendto_func_t UdpSniff_Real_sendto = NULL;
#define Real_sendto UdpSniff_Real_sendto

static SOCKET g_wc3_socket = INVALID_SOCKET;
static volatile int g_captured = 0;
static uint32_t g_last_host_counter = 0;
static uint32_t g_last_slots_used = 1;
static uint32_t g_last_slots_avail = 2;
static HANDLE g_refresh_thread = NULL;
static volatile int g_refresh_running = 0;
static struct sockaddr_in g_bcast_addr;

SOCKET UdpSniff_GetWC3Socket(void) {
    return g_wc3_socket;
}

// Block DECREATEGAME only for host counters that had REFRESHGAME
static volatile int g_block_decreategame = 0;  // set by JASS HotJoin_Enable
static uint32_t g_refreshed_hc = 0;  // host counter that had REFRESHGAME

// Thread that keeps sending REFRESHGAME after WC3 stops
static DWORD WINAPI RefreshThread(LPVOID param) {
    (void)param;
    HotJoin_Log("RefreshThread: started");

    while (g_refresh_running) {
        Sleep(4000);
        if (g_wc3_socket != INVALID_SOCKET && g_last_host_counter != 0 && UdpSniff_Real_sendto) {
            uint8_t pkt[16] = {
                0xF7, 0x32, 0x10, 0x00,
                0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x00, 0x00
            };
            *(uint32_t*)(pkt + 4) = g_last_host_counter;
            *(uint32_t*)(pkt + 8) = g_last_slots_used;
            *(uint32_t*)(pkt + 12) = g_last_slots_avail;

            UdpSniff_Real_sendto(g_wc3_socket, (char*)pkt, 16, 0,
                                  (struct sockaddr*)&g_bcast_addr, sizeof(g_bcast_addr));
        }
    }
    HotJoin_Log("RefreshThread: stopped");
    return 0;
}

void UdpSniff_BlockDecreategame(int block) {
    g_block_decreategame = block;
    HotJoin_Log("UdpSniff: block DECREATEGAME = %d", block);
}

static int WSAAPI Hooked_sendto(SOCKET s, const char* buf, int len, int flags,
                                 const struct sockaddr* to, int tolen) {
    // Pure pass-through — zero processing
    return Real_sendto(s, buf, len, flags, to, tolen);
}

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
                VirtualProtect(&thunk->u1.Function, sizeof(void*),
                              PAGE_EXECUTE_READWRITE, &old_protect);
                thunk->u1.Function = (ULONG_PTR)new_func;
                VirtualProtect(&thunk->u1.Function, sizeof(void*),
                              old_protect, &old_protect);
                return TRUE;
            }
        }
    }
    return FALSE;
}

static HMODULE g_hooked_module = NULL;
static char g_hooked_dll[64] = {0};

BOOL UdpSniff_Install(void) {
    HMODULE ws2 = GetModuleHandleA("ws2_32.dll");
    if (!ws2) ws2 = LoadLibraryA("ws2_32.dll");
    if (!ws2) { HotJoin_Log("UdpSniff: no ws2_32.dll"); return FALSE; }

    Real_sendto = (void*)GetProcAddress(ws2, "sendto");
    if (!Real_sendto) { HotJoin_Log("UdpSniff: no sendto"); return FALSE; }

    HMODULE wsock32 = GetModuleHandleA("wsock32.dll");
    sendto_func_t sendto_wsock32 = NULL;
    if (wsock32) sendto_wsock32 = (sendto_func_t)GetProcAddress(wsock32, "sendto");

    HotJoin_Log("UdpSniff: ws2_32 sendto=0x%08X, wsock32 sendto=0x%08X",
                (uintptr_t)Real_sendto, (uintptr_t)sendto_wsock32);

    // Enumerate ALL loaded modules
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) {
        HotJoin_Log("UdpSniff: CreateToolhelp32Snapshot failed");
        return FALSE;
    }

    MODULEENTRY32 me;
    me.dwSize = sizeof(me);
    int tried = 0, found = 0;

    // Try hooking ONLY Game.dll (not war3.exe)
    if (sendto_wsock32) {
        Real_sendto = sendto_wsock32;
    }

    if (Module32First(snap, &me)) {
        do {
            tried++;
            // Only hook Game.dll
            if (_stricmp(me.szModule, "Game.dll") == 0 && sendto_wsock32) {
                if (PatchIAT(me.hModule, "wsock32.dll", sendto_wsock32, Hooked_sendto)) {
                    g_hooked_module = me.hModule;
                    strncpy(g_hooked_dll, "wsock32.dll", sizeof(g_hooked_dll));
                    HotJoin_Log("UdpSniff: HOOKED sendto in Game.dll only");
                    found++;
                }
            }
        } while (Module32Next(snap, &me));
    }
    CloseHandle(snap);

    HotJoin_Log("UdpSniff: scanned %d modules, hooked %d", tried, found);
    return (found > 0);
}

void UdpSniff_Remove(void) {
    g_refresh_running = 0;
    if (g_refresh_thread) {
        WaitForSingleObject(g_refresh_thread, 3000);
        CloseHandle(g_refresh_thread);
        g_refresh_thread = NULL;
    }
    if (g_hooked_module && Real_sendto && g_hooked_dll[0]) {
        PatchIAT(g_hooked_module, g_hooked_dll, Hooked_sendto, Real_sendto);
        HotJoin_Log("UdpSniff: hook removed");
    }
}
