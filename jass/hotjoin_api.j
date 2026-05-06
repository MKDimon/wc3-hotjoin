// ============================================================
// HotJoin API v0.2.0 - JASS Native Declarations
// Include this file in your map's custom script section
// ============================================================

// --- Core ---
native HotJoin_Enable                  takes nothing returns nothing
native HotJoin_Disable                 takes nothing returns nothing
native HotJoin_IsEnabled               takes nothing returns boolean
native HotJoin_GetVersion              takes nothing returns string

// --- Pending player management ---
native HotJoin_GetPendingCount         takes nothing returns integer
native HotJoin_GetPendingPlayerId      takes integer index returns integer
native HotJoin_GetPendingPlayerName    takes integer index returns string
native HotJoin_GetPendingPlayerWaitTime takes integer index returns integer
native HotJoin_AcceptPlayer            takes integer index returns boolean
native HotJoin_DenyPlayer              takes integer index returns nothing

// --- Slot management ---
native HotJoin_SetSlotOpen             takes integer slot returns nothing
native HotJoin_SetSlotClosed           takes integer slot returns nothing

// --- Pipeline & debug ---
native HotJoin_Probe                   takes nothing returns nothing
native HotJoin_InitPipeline            takes nothing returns boolean
native HotJoin_ProcessTick             takes nothing returns nothing

// --- LAN broadcast (game appears in Local Network browser) ---
// status: 0=hidden, 1=in_progress, 2=waiting_for_players, 3=full
native HotJoin_SetBroadcastStatus      takes integer status returns nothing
native HotJoin_SetGameName             takes string name returns nothing
native HotJoin_SetMapPath              takes string path, integer filesize returns nothing
native HotJoin_StartBroadcast          takes nothing returns nothing
native HotJoin_StopBroadcast           takes nothing returns nothing
