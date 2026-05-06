// HotJoin Test - with recvfrom inject for LAN visibility
native HotJoin_Enable              takes nothing returns nothing
native HotJoin_Probe               takes nothing returns nothing
native HotJoin_InitPipeline        takes nothing returns boolean
native HotJoin_SetSlotOpen         takes integer slot returns nothing
native HotJoin_GetPendingCount     takes nothing returns integer
native HotJoin_GetPendingPlayerId  takes integer index returns integer
native HotJoin_AcceptPlayer        takes integer index returns boolean
native HotJoin_ProcessTick         takes nothing returns nothing

globals
    timer udg_HotJoinPoll = null
endglobals

function HotJoin_OnPoll takes nothing returns nothing
    local integer count
    local integer pid

    call HotJoin_ProcessTick()
    set count = HotJoin_GetPendingCount()

    if count > 0 then
        set pid = HotJoin_GetPendingPlayerId(0)
        call DisplayTimedTextToForce(bj_FORCE_ALL_PLAYERS, 10.0, "|cff00ff00[HotJoin]|r Player joining slot " + I2S(pid))
        if HotJoin_AcceptPlayer(0) then
            call DisplayTimedTextToForce(bj_FORCE_ALL_PLAYERS, 10.0, "|cff00ff00[HotJoin]|r ACCEPTED!")
        endif
    endif
endfunction

function HotJoin_Setup takes nothing returns nothing
    call HotJoin_InitPipeline()
    call HotJoin_SetSlotOpen(1)
    call HotJoin_SetSlotOpen(11)
    call HotJoin_Enable()

    set udg_HotJoinPoll = CreateTimer()
    call TimerStart(udg_HotJoinPoll, 0.50, true, function HotJoin_OnPoll)

    call DisplayTimedTextToForce(bj_FORCE_ALL_PLAYERS, 10.0, "|cff00ff00[HotJoin]|r Active! LAN inject enabled.")
endfunction
