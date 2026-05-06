#include "storm.h"

BOOL Storm_Init(StormAPI* api) {
    api->hStorm = GetModuleHandleA("Storm.dll");
    if (!api->hStorm) return FALSE;

    api->SendMessage       = (SNetSendMessage_t)GetProcAddress(api->hStorm, (LPCSTR)STORM_SNET_SENDMESSAGE);
    api->ReceiveMessage    = (SNetReceiveMessage_t)GetProcAddress(api->hStorm, (LPCSTR)STORM_SNET_RECEIVEMESSAGE);
    api->ReceiveTurns      = (SNetReceiveTurns_t)GetProcAddress(api->hStorm, (LPCSTR)STORM_SNET_RECEIVETURNS);
    api->SendTurn          = (SNetSendTurn_t)GetProcAddress(api->hStorm, (LPCSTR)STORM_SNET_SENDTURN);
    api->GetNumPlayers     = (SNetGetNumPlayers_t)GetProcAddress(api->hStorm, (LPCSTR)STORM_SNET_GETNUMPLAYERS);
    api->GetPlayerName     = (SNetGetPlayerName_t)GetProcAddress(api->hStorm, (LPCSTR)STORM_SNET_GETPLAYERNAME);
    api->DropPlayer        = (SNetDropPlayer_t)GetProcAddress(api->hStorm, (LPCSTR)STORM_SNET_DROPPLAYER);
    api->SetGameMode       = (SNetSetGameMode_t)GetProcAddress(api->hStorm, (LPCSTR)STORM_SNET_SETGAMEMODE);
    api->GetGameInfo       = (SNetGetGameInfo_t)GetProcAddress(api->hStorm, (LPCSTR)STORM_SNET_GETGAMEINFO);
    api->RegisterEventHandler = (SNetRegisterEventHandler_t)GetProcAddress(api->hStorm, (LPCSTR)STORM_SNET_REGISTEREVENTHANDLER);
    api->GetPlayerNames    = (SNetGetPlayerNames_t)GetProcAddress(api->hStorm, (LPCSTR)STORM_SNET_GETPLAYERNAMES);

    return (api->SendMessage != NULL && api->ReceiveTurns != NULL);
}
