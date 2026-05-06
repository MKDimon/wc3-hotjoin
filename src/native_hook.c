#include "native_hook.h"
#include "hotjoin.h"
#include "addresses.h"
#include <string.h>

extern HMODULE g_gamedll;
extern void HotJoin_Log(const char* fmt, ...);
extern void HotJoin_RegisterNativesWithThis(void* unused);

static uint8_t   g_saved_bytes[5] = {0};
static uintptr_t g_init_natives_addr = 0;
static BOOL      g_hook_active = FALSE;

// InitNatives is __cdecl, no args (confirmed: ECX=0 when called)
typedef void (__cdecl *InitNatives_t)(void);

static void __cdecl Hooked_InitNatives(void) {
    HotJoin_Log("NativeHook: InitNatives called");

    // Step 1: Restore original bytes so we can call the real function
    DWORD old;
    VirtualProtect((void*)g_init_natives_addr, 5, PAGE_EXECUTE_READWRITE, &old);
    memcpy((void*)g_init_natives_addr, g_saved_bytes, 5);
    VirtualProtect((void*)g_init_natives_addr, 5, old, &old);

    // Step 2: Call original InitNatives through a typed function pointer
    InitNatives_t pfnOriginal = (InitNatives_t)g_init_natives_addr;
    pfnOriginal();

    // Step 3: Re-install our hook for next map load
    VirtualProtect((void*)g_init_natives_addr, 5, PAGE_EXECUTE_READWRITE, &old);
    uint8_t jmp[5];
    jmp[0] = 0xE9;
    uintptr_t rel = (uintptr_t)&Hooked_InitNatives - g_init_natives_addr - 5;
    memcpy(jmp + 1, &rel, 4);
    memcpy((void*)g_init_natives_addr, jmp, 5);
    VirtualProtect((void*)g_init_natives_addr, 5, old, &old);

    // Step 4: Register our natives
    HotJoin_Log("NativeHook: registering HotJoin natives");
    HotJoin_RegisterNativesWithThis(NULL);
    HotJoin_Log("NativeHook: done");
}

BOOL NativeHook_Install(void) {
    if (!g_gamedll) return FALSE;

    g_init_natives_addr = (uintptr_t)g_gamedll + OFF_INIT_NATIVES;

    HotJoin_Log("NativeHook: InitNatives at 0x%08X", g_init_natives_addr);

    memcpy(g_saved_bytes, (void*)g_init_natives_addr, 5);
    HotJoin_Log("NativeHook: saved bytes: %02X %02X %02X %02X %02X",
                g_saved_bytes[0], g_saved_bytes[1], g_saved_bytes[2],
                g_saved_bytes[3], g_saved_bytes[4]);

    DWORD old;
    if (!VirtualProtect((void*)g_init_natives_addr, 5, PAGE_EXECUTE_READWRITE, &old)) {
        HotJoin_Log("NativeHook: VirtualProtect failed");
        return FALSE;
    }

    uint8_t jmp[5];
    jmp[0] = 0xE9;
    uintptr_t rel = (uintptr_t)&Hooked_InitNatives - g_init_natives_addr - 5;
    memcpy(jmp + 1, &rel, 4);
    memcpy((void*)g_init_natives_addr, jmp, 5);

    VirtualProtect((void*)g_init_natives_addr, 5, old, &old);

    g_hook_active = TRUE;
    HotJoin_Log("NativeHook: hook installed");
    return TRUE;
}

void NativeHook_Remove(void) {
    if (!g_hook_active || !g_init_natives_addr) return;

    DWORD old;
    VirtualProtect((void*)g_init_natives_addr, 5, PAGE_EXECUTE_READWRITE, &old);
    memcpy((void*)g_init_natives_addr, g_saved_bytes, 5);
    VirtualProtect((void*)g_init_natives_addr, 5, old, &old);

    g_hook_active = FALSE;
    HotJoin_Log("NativeHook: hook removed");
}
