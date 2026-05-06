#pragma once
#include <windows.h>
#include <stdint.h>

// Hook game.dll's InitNatives function to register our natives
// AFTER all built-in natives are registered.
//
// InitNatives is at game.dll + 0x3D4020
// It fills the native table. If we register before it runs,
// our natives get wiped. So we hook it and add ours at the end.

#define OFF_INIT_NATIVES 0x3D4020

BOOL NativeHook_Install(void);
void NativeHook_Remove(void);
