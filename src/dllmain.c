#include "hotjoin.h"

// ------------------------------------------------------------------
// DLL entry point
// This DLL is loaded either:
//   1. As a .mix file (renamed to hotjoin.mix, placed in WC3 root)
//   2. Via memhack's LoadLibrary mechanism
//   3. Via the natives loader (loader.dll + libraries.txt)
// ------------------------------------------------------------------

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID reserved) {
    (void)reserved;

    switch (reason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(hModule);
        HotJoin_Init();
        break;

    case DLL_PROCESS_DETACH:
        HotJoin_Shutdown();
        break;
    }

    return TRUE;
}
