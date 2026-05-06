#pragma once
#include <windows.h>
#include <stdint.h>

// Storm.dll SNet API - Blizzard's networking layer
// Functions are exported by ordinal, not by name

// Ordinals
#define STORM_SNET_CREATEGAME           100
#define STORM_SNET_DESTROY              101
#define STORM_SNET_DROPPLAYER           106
#define STORM_SNET_GETGAMEINFO          107
#define STORM_SNET_GETNUMPLAYERS        108
#define STORM_SNET_GETOWNERTURNSWAITING 109
#define STORM_SNET_GETPLAYERCAPS        112
#define STORM_SNET_GETPLAYERNAME        113
#define STORM_SNET_GETTURNSINTRANSIT    115
#define STORM_SNET_INITIALIZEDEVICE     116
#define STORM_SNET_INITIALIZEPROVIDER   117
#define STORM_SNET_JOINGAME             118
#define STORM_SNET_LEAVEGAME            119
#define STORM_SNET_RECEIVEMESSAGE       121
#define STORM_SNET_RECEIVETURNS         122
#define STORM_SNET_REGISTEREVENTHANDLER 123
#define STORM_SNET_SENDMESSAGE          127
#define STORM_SNET_SENDTURN             128
#define STORM_SNET_SETGAMEMODE          130
#define STORM_SNET_ENUMGAMESEX          131
#define STORM_SNET_DISCONNECTALL        133
#define STORM_SNET_GETPLAYERNAMES       139

// Player ID constants
#define SNPLAYER_ALL    ((int)-1)
#define SNPLAYER_OTHERS ((int)-2)

// Player status flags (from SNetReceiveTurns)
#define SNET_PS_OK             0x00000
#define SNET_PS_WAITING        0x00002
#define SNET_PS_NOTRESPONDING  0x00003
#define SNET_PS_CONNECTED      0x10000
#define SNET_PS_TURN_ARRIVED   0x20000
#define SNET_PS_ACTIVE         0x40000

// Game mode flags (SNetSetGameMode)
#define SNET_GM_PRIVATE  0x01
#define SNET_GM_FULL     0x02
#define SNET_GM_ACTIVE   0x04
#define SNET_GM_STARTED  0x08
#define SNET_GM_REPLAY   0x80

// Leave types
#define SNET_LEAVE_ENDING  0x40000004
#define SNET_LEAVE_DROP    0x40000006

// Event structure
typedef struct {
    DWORD dwFlags;
    int   dwPlayerId;
    void* pData;
    DWORD dwSize;
} SNETEVENT;

// Event callback type
typedef void (__cdecl *SNETEVENTPROC)(SNETEVENT* evt);

// Function typedefs
typedef BOOL (__cdecl *SNetSendMessage_t)(int playerID, void* data, DWORD databytes);
typedef BOOL (__cdecl *SNetReceiveMessage_t)(int* senderplayerid, void** data, DWORD* databytes);
typedef BOOL (__cdecl *SNetReceiveTurns_t)(int a1, int arraysize, void** arraydata, DWORD* arraydatabytes, DWORD* arrayplayerstatus);
typedef BOOL (__cdecl *SNetSendTurn_t)(void* data, DWORD databytes);
typedef BOOL (__cdecl *SNetGetNumPlayers_t)(int* firstplayerid, int* lastplayerid, int* activeplayers);
typedef BOOL (__cdecl *SNetGetPlayerName_t)(int playerid, char* buffer, DWORD buffersize);
typedef BOOL (__cdecl *SNetDropPlayer_t)(int playerid, DWORD flags);
typedef BOOL (__cdecl *SNetSetGameMode_t)(DWORD modeFlags, BOOL makePublic);
typedef BOOL (__cdecl *SNetGetGameInfo_t)(int type, void* dst, DWORD length, DWORD* byteswritten);
typedef BOOL (__cdecl *SNetRegisterEventHandler_t)(int eventType, SNETEVENTPROC callback);
typedef BOOL (__cdecl *SNetGetPlayerNames_t)(char** names);

// Storm function pointers (resolved at runtime)
typedef struct {
    HMODULE                       hStorm;
    SNetSendMessage_t             SendMessage;
    SNetReceiveMessage_t          ReceiveMessage;
    SNetReceiveTurns_t            ReceiveTurns;
    SNetSendTurn_t                SendTurn;
    SNetGetNumPlayers_t           GetNumPlayers;
    SNetGetPlayerName_t           GetPlayerName;
    SNetDropPlayer_t              DropPlayer;
    SNetSetGameMode_t             SetGameMode;
    SNetGetGameInfo_t             GetGameInfo;
    SNetRegisterEventHandler_t    RegisterEventHandler;
    SNetGetPlayerNames_t          GetPlayerNames;
} StormAPI;

// Initialize Storm API function pointers
BOOL Storm_Init(StormAPI* api);
