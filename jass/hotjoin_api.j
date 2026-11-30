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
native HotJoin_ResetLobbySlots         takes integer slots, integer layout, integer players returns boolean
native HotJoin_DefineLobbySlot         takes integer entry, integer pid, integer status, integer computer, integer team, integer color, integer race, integer ctype, integer handicap returns boolean
native HotJoin_IsLobbySlotOpen         takes integer slot returns boolean
native HotJoin_GetLobbyOpenCount       takes nothing returns integer
native HotJoin_GetLobbyUsedCount       takes nothing returns integer
native HotJoin_GetLobbyTotalSlots      takes nothing returns integer
native HotJoin_RefreshLobbyBroadcast   takes nothing returns nothing

// --- Pipeline & debug ---
native HotJoin_Probe                   takes nothing returns nothing
native HotJoin_DebugCanSave            takes nothing returns integer
native HotJoin_DebugPause              takes boolean pause returns nothing
native HotJoin_DebugSaveSnapshot       takes string name returns boolean
native HotJoin_DebugSaveSnapshotBypass takes string name returns boolean
native HotJoin_InitPipeline            takes nothing returns boolean
native HotJoin_ProcessTick             takes nothing returns nothing
native HotJoin_GetSyncSeed             takes nothing returns integer
// Diagnostic only: 1 once a real host seed has been observed. Maps do NOT seed
// the RNG themselves in lockstep — the engine applies the seed from the start
// setup — so this is not part of the normal map flow.
native HotJoin_IsSyncSeedReady         takes nothing returns boolean
native HotJoin_GetRuntimeRole          takes nothing returns integer
native HotJoin_GetJoinProgress         takes nothing returns integer
native HotJoin_GetJoinPlayerId         takes nothing returns integer
native HotJoin_PopJoinedSlot           takes nothing returns integer
native HotJoin_OpenAllEmptySlots       takes nothing returns integer
native HotJoin_ReportMapHash           takes integer tag, integer hash, integer units, integer aux returns nothing
// Phase 1 PRNG-divergence measurement: fingerprint of the live engine PRNG
// state (0 if not ready). Fold into ReportMapHash so host tag=10 and joiner
// tag=21 lines carry comparable PRNG hashes on the same tick.
native HotJoin_PrngFingerprint         takes nothing returns integer
native HotJoin_WorldSnapshotBegin      takes integer tick, integer expectedUnits returns boolean
native HotJoin_WorldSnapshotUnit       takes integer index, integer tag, integer owner, integer typeId, integer x10, integer y10, integer life10, integer mana10, integer orderId returns nothing
native HotJoin_WorldSnapshotEnd        takes integer tick, integer hash, integer units returns boolean
native HotJoin_WorldSnapshotLoad       takes nothing returns integer
native HotJoin_WorldSnapshotTick       takes nothing returns integer
native HotJoin_WorldSnapshotHash       takes nothing returns integer
native HotJoin_WorldSnapshotGet        takes integer index, integer field returns integer

// --- LAN broadcast (game appears in Local Network browser) ---
// status: 0=hidden, 1=in_progress, 2=waiting_for_players, 3=full
native HotJoin_SetBroadcastStatus      takes integer status returns nothing
native HotJoin_SetGameName             takes string name returns nothing
native HotJoin_SetMapPath              takes string path, integer filesize returns nothing
native HotJoin_StartBroadcast          takes nothing returns nothing
native HotJoin_StopBroadcast           takes nothing returns nothing
