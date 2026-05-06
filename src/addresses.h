#pragma once
// game.dll 1.26a (base 0x6F000000) addresses and offsets

#define GAMEDLL_BASE            0x6F000000

// JASS VM
#define OFF_BIND_NATIVE         0x455110   // void BindNative(funcPtr, name, prototype)
#define OFF_JASS_ENV             0xADA848   // JASS environment pointer
#define OFF_VM_RUN_FUNCTION     0x45F8B0   // RunFunction(vm, name, ...)
#define OFF_VM_RUN_CODE         0x45E9D0   // RunCode(vm, opcode, ...)
#define OFF_GET_TLS             0x4C34C0   // GetThreadLocalStorage
#define OFF_STRING_TO_INDEX     0x3BAA20   // StringToJassStringIndex
#define OFF_INDEX_TO_STRING     0x4C4630   // JassStringHandleToString

// Game state
#define OFF_GAME_STATE          0xAB65F4   // game state pointer
#define OFF_GAME_STARTED        0xACF678   // 1 = in game, 0 = not
#define OFF_PLAYER_COUNT        0xACF660   // number of joined players
#define OFF_TEMPEST_THREAD      0xAB7788   // handle table root

// Object system
#define OFF_GET_UNIT_FROM_HANDLE  0x3BDCB0
#define OFF_GET_TRIGGER_FROM_HANDLE 0x3BDEF0
#define OFF_TRIGGER_EXECUTE     0x448360   // CTriggerWar3::Execute

// UI
#define OFF_GAMEUI_GETINSTANCE  0x300710
#define OFF_DISPLAY_CHAT        0x2FB480

// Win32 IAT in game.dll
#define OFF_IAT_GETMODULEHANDLE 0x86D1D0
#define OFF_IAT_GETPROCADDRESS  0x86D280
#define OFF_IAT_VIRTUALALLOC    0x86D0F4

// Network - W3GS packet IDs
#define W3GS_HEADER             0xF7
#define W3GS_PING_FROM_HOST     0x01
#define W3GS_SLOTINFOJOIN       0x04
#define W3GS_REJECTJOIN         0x05
#define W3GS_PLAYERINFO         0x06
#define W3GS_PLAYERLEFT         0x07
#define W3GS_PLAYERLOADED       0x08
#define W3GS_SLOTINFO           0x09
#define W3GS_COUNTDOWN_START    0x0A
#define W3GS_COUNTDOWN_END      0x0B
#define W3GS_INCOMING_ACTION    0x0C
#define W3GS_CHAT_FROM_HOST     0x0F
#define W3GS_REQJOIN            0x1E
#define W3GS_LEAVEREQ           0x21
#define W3GS_GAMELOADED_SELF    0x23
#define W3GS_OUTGOING_ACTION    0x26
#define W3GS_OUTGOING_KEEPALIVE 0x27
#define W3GS_CHAT_TO_HOST       0x28
#define W3GS_SEARCHGAME         0x2F
#define W3GS_GAMEINFO           0x30
#define W3GS_REFRESHGAME        0x32
#define W3GS_MAPCHECK           0x3D
#define W3GS_MAPSIZE            0x42
#define W3GS_MAPPART            0x43
#define W3GS_PONG_TO_HOST       0x46
#define W3GS_INCOMING_ACTION2   0x48

// Slot structure constants
#define MAX_PLAYER_SLOTS        12
#define MAX_TOTAL_SLOTS         24
