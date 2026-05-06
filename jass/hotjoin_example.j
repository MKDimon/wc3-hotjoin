// ============================================================
// HotJoin Example - How to use in your map
// ============================================================
// 1. Place hotjoin.mix in Warcraft III root folder (both host and joiner)
// 2. Add hotjoin_api.j declarations to your map's custom script
// 3. Use this code as a template for your triggers
//
// HOW IT WORKS:
//   Host starts a game normally. After map loads, this code
//   broadcasts the game on LAN with "[HotJoin]" prefix.
//   The joining player opens WC3 → Local Area Network → sees the game
//   → clicks Join → enters the running game.

globals
    timer udg_HotJoinTimer = null
    timer udg_HotJoinTick  = null
endglobals

// Called every 0.05s - drives injection state machine
function HotJoin_TickCallback takes nothing returns nothing
    call HotJoin_ProcessTick()
endfunction

// Called every 0.5s - checks for new join requests
function HotJoin_PollCallback takes nothing returns nothing
    local integer count = HotJoin_GetPendingCount()
    local integer i = 0
    local integer pid
    local string name

    if count == 0 then
        return
    endif

    loop
        exitwhen i >= count
        pid  = HotJoin_GetPendingPlayerId(i)
        name = HotJoin_GetPendingPlayerName(i)

        call DisplayTextToForce(bj_FORCE_ALL_PLAYERS, "|cff00ff00[HotJoin]|r " + name + " wants to join (slot " + I2S(pid) + ")")

        // Auto-accept for testing
        if HotJoin_AcceptPlayer(i) then
            call DisplayTextToForce(bj_FORCE_ALL_PLAYERS, "|cff00ff00[HotJoin]|r " + name + " accepted!")

            // Give the new player starting stuff
            call SetPlayerState(Player(pid), PLAYER_STATE_RESOURCE_GOLD, 500)
            call SetPlayerState(Player(pid), PLAYER_STATE_RESOURCE_LUMBER, 150)
            call CreateUnit(Player(pid), 'hpea', 0.0, 0.0, 0.0)
            call SetPlayerAllianceStateBJ(Player(0), Player(pid), bj_ALLIANCE_ALLIED_VISION)

            // Update broadcast: one less open slot
            call HotJoin_SetBroadcastStatus(1) // in progress
        endif

        set i = i + 1
    endloop
endfunction

// Call this from your map initialization trigger
function InitHotJoin takes nothing returns nothing
    // Init the injection pipeline
    if not HotJoin_InitPipeline() then
        call DisplayTextToForce(bj_FORCE_ALL_PLAYERS, "|cffff0000[HotJoin]|r Pipeline init failed!")
        return
    endif

    // Dump debug info to hotjoin.log
    call HotJoin_Probe()

    // Configure broadcast: this game will appear in LAN browser
    call HotJoin_SetGameName("My RPG Map")
    call HotJoin_SetMapPath("Maps\\Download\\MyRPGMap.w3x", 4000000)

    // Open slots 10 and 11 for late joiners
    call HotJoin_SetSlotOpen(10)
    call HotJoin_SetSlotOpen(11)

    // Start broadcasting on LAN
    call HotJoin_StartBroadcast()

    // Enable the hot-join system
    call HotJoin_Enable()

    // Start timers
    set udg_HotJoinTick = CreateTimer()
    call TimerStart(udg_HotJoinTick, 0.05, true, function HotJoin_TickCallback)

    set udg_HotJoinTimer = CreateTimer()
    call TimerStart(udg_HotJoinTimer, 0.50, true, function HotJoin_PollCallback)

    call DisplayTextToForce(bj_FORCE_ALL_PLAYERS, "|cff00ff00[HotJoin]|r v" + HotJoin_GetVersion() + " active!")
    call DisplayTextToForce(bj_FORCE_ALL_PLAYERS, "|cff00ff00[HotJoin]|r Broadcasting on LAN. Slots 10-11 open.")
endfunction
