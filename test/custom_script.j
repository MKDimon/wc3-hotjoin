// HotJoin Test - with recvfrom inject for LAN visibility
native HotJoin_Enable              takes nothing returns nothing
native HotJoin_Probe               takes nothing returns nothing
native HotJoin_DebugCanSave        takes nothing returns integer
native HotJoin_DebugPause          takes boolean pause returns nothing
native HotJoin_DebugSaveSnapshot   takes string name returns boolean
native HotJoin_InitPipeline        takes nothing returns boolean
native HotJoin_SetSlotOpen         takes integer slot returns nothing
native HotJoin_ResetLobbySlots     takes integer slots, integer layout, integer players returns boolean
native HotJoin_DefineLobbySlot     takes integer entry, integer pid, integer status, integer computer, integer team, integer color, integer race, integer ctype, integer handicap returns boolean
native HotJoin_RefreshLobbyBroadcast takes nothing returns nothing
native HotJoin_GetPendingCount     takes nothing returns integer
native HotJoin_GetPendingPlayerId  takes integer index returns integer
native HotJoin_AcceptPlayer        takes integer index returns boolean
native HotJoin_ProcessTick         takes nothing returns nothing
native HotJoin_StartReadyPlayers   takes nothing returns integer
native HotJoin_GetRuntimeRole      takes nothing returns integer
native HotJoin_ReportMapHash       takes integer tag, integer hash, integer units, integer aux returns nothing
native HotJoin_WorldSnapshotBegin  takes integer tick, integer expectedUnits returns boolean
native HotJoin_WorldSnapshotUnit   takes integer index, integer tag, integer owner, integer typeId, integer x10, integer y10, integer life10, integer mana10, integer orderId returns nothing
native HotJoin_WorldSnapshotEnd    takes integer tick, integer hash, integer units returns boolean
native HotJoin_WorldSnapshotLoad   takes nothing returns integer
native HotJoin_WorldSnapshotTick   takes nothing returns integer
native HotJoin_WorldSnapshotHash   takes nothing returns integer
native HotJoin_WorldSnapshotGet    takes integer index, integer field returns integer

globals
    timer udg_HotJoinPoll = null
    timer udg_HotJoinDebug = null
    timer udg_HotJoinWorldTimer = null
    boolean udg_HotJoinSetupDone = false
    integer udg_HotJoinWorldTick = 0
    integer udg_HotJoinLastSnapshotTick = -1
    integer udg_HotJoinSnapshotApplies = 0
endglobals

function HotJoin_MixHash takes integer hash, integer value returns integer
    return hash * 33 + value * 17 + 97
endfunction

function HotJoin_TagWorldUnits takes nothing returns nothing
    local group g = CreateGroup()
    local unit u
    local integer tag = 1

    call GroupEnumUnitsInRect(g, bj_mapInitialPlayableArea, null)
    loop
        set u = FirstOfGroup(g)
        exitwhen u == null
        call GroupRemoveUnit(g, u)
        if GetUnitUserData(u) <= 0 then
            call SetUnitUserData(u, tag)
        endif
        set tag = tag + 1
    endloop

    call DestroyGroup(g)
    set u = null
    set g = null
endfunction

function HotJoin_ReportWorldHash takes integer reportTag returns nothing
    local group g = CreateGroup()
    local unit u
    local integer hash = 17
    local integer count = 0
    local integer tag

    call GroupEnumUnitsInRect(g, bj_mapInitialPlayableArea, null)
    loop
        set u = FirstOfGroup(g)
        exitwhen u == null
        call GroupRemoveUnit(g, u)
        if GetWidgetLife(u) > 0.405 then
            set tag = GetUnitUserData(u)
            set hash = HotJoin_MixHash(hash, tag)
            set hash = HotJoin_MixHash(hash, GetPlayerId(GetOwningPlayer(u)))
            set hash = HotJoin_MixHash(hash, GetUnitTypeId(u))
            set hash = HotJoin_MixHash(hash, R2I(GetUnitX(u) * 10.0))
            set hash = HotJoin_MixHash(hash, R2I(GetUnitY(u) * 10.0))
            set hash = HotJoin_MixHash(hash, R2I(GetWidgetLife(u) * 10.0))
            set hash = HotJoin_MixHash(hash, R2I(GetUnitState(u, UNIT_STATE_MANA) * 10.0))
            set count = count + 1
        endif
    endloop

    call HotJoin_ReportMapHash(reportTag, hash, count, udg_HotJoinWorldTick)
    call DestroyGroup(g)
    set u = null
    set g = null
endfunction

function HotJoin_WriteWorldSnapshot takes nothing returns nothing
    local group g = CreateGroup()
    local unit u
    local integer hash = 17
    local integer count = 0
    local integer tag
    local integer owner
    local integer typeId
    local integer x10
    local integer y10
    local integer life10
    local integer mana10
    local integer orderId

    call HotJoin_WorldSnapshotBegin(udg_HotJoinWorldTick, 0)
    call GroupEnumUnitsInRect(g, bj_mapInitialPlayableArea, null)
    loop
        set u = FirstOfGroup(g)
        exitwhen u == null
        call GroupRemoveUnit(g, u)
        if GetWidgetLife(u) > 0.405 then
            set tag = GetUnitUserData(u)
            set owner = GetPlayerId(GetOwningPlayer(u))
            set typeId = GetUnitTypeId(u)
            set x10 = R2I(GetUnitX(u) * 10.0)
            set y10 = R2I(GetUnitY(u) * 10.0)
            set life10 = R2I(GetWidgetLife(u) * 10.0)
            set mana10 = R2I(GetUnitState(u, UNIT_STATE_MANA) * 10.0)
            set orderId = 0
            set hash = HotJoin_MixHash(hash, tag)
            set hash = HotJoin_MixHash(hash, owner)
            set hash = HotJoin_MixHash(hash, typeId)
            set hash = HotJoin_MixHash(hash, x10)
            set hash = HotJoin_MixHash(hash, y10)
            set hash = HotJoin_MixHash(hash, life10)
            set hash = HotJoin_MixHash(hash, mana10)
            call HotJoin_WorldSnapshotUnit(count, tag, owner, typeId, x10, y10, life10, mana10, orderId)
            set count = count + 1
        endif
    endloop

    call HotJoin_WorldSnapshotEnd(udg_HotJoinWorldTick, hash, count)
    call HotJoin_ReportMapHash(10, hash, count, udg_HotJoinWorldTick)
    call DestroyGroup(g)
    set u = null
    set g = null
endfunction

function HotJoin_FindUnitByTag takes integer wantedTag returns unit
    local group g = CreateGroup()
    local unit u
    local unit found = null

    call GroupEnumUnitsInRect(g, bj_mapInitialPlayableArea, null)
    loop
        set u = FirstOfGroup(g)
        exitwhen u == null or found != null
        call GroupRemoveUnit(g, u)
        if GetUnitUserData(u) == wantedTag then
            set found = u
        endif
    endloop

    call DestroyGroup(g)
    set u = null
    set g = null
    return found
endfunction

function HotJoin_SnapshotHasTag takes integer count, integer wantedTag returns boolean
    local integer i = 0

    loop
        exitwhen i >= count
        if HotJoin_WorldSnapshotGet(i, 0) == wantedTag then
            return true
        endif
        set i = i + 1
    endloop

    return false
endfunction

function HotJoin_ApplySnapshotUnit takes integer index returns nothing
    local integer tag = HotJoin_WorldSnapshotGet(index, 0)
    local integer owner = HotJoin_WorldSnapshotGet(index, 1)
    local integer typeId = HotJoin_WorldSnapshotGet(index, 2)
    local integer x10 = HotJoin_WorldSnapshotGet(index, 3)
    local integer y10 = HotJoin_WorldSnapshotGet(index, 4)
    local integer life10 = HotJoin_WorldSnapshotGet(index, 5)
    local integer mana10 = HotJoin_WorldSnapshotGet(index, 6)
    local unit u = HotJoin_FindUnitByTag(tag)

    if tag <= 0 then
        return
    endif

    if u == null then
        set u = CreateUnit(Player(owner), typeId, I2R(x10) / 10.0, I2R(y10) / 10.0, 0.0)
        if u != null then
            call SetUnitUserData(u, tag)
        endif
    endif

    if u != null then
        if GetPlayerId(GetOwningPlayer(u)) != owner then
            call SetUnitOwner(u, Player(owner), true)
        endif
        call SetUnitPosition(u, I2R(x10) / 10.0, I2R(y10) / 10.0)
        call SetWidgetLife(u, I2R(life10) / 10.0)
        call SetUnitState(u, UNIT_STATE_MANA, I2R(mana10) / 10.0)
    endif

    set u = null
endfunction

function HotJoin_KillUnitsMissingFromSnapshot takes integer count returns nothing
    local group g = CreateGroup()
    local unit u
    local integer tag

    call GroupEnumUnitsInRect(g, bj_mapInitialPlayableArea, null)
    loop
        set u = FirstOfGroup(g)
        exitwhen u == null
        call GroupRemoveUnit(g, u)
        set tag = GetUnitUserData(u)
        if tag > 0 and GetWidgetLife(u) > 0.405 and not HotJoin_SnapshotHasTag(count, tag) then
            call KillUnit(u)
        endif
    endloop

    call DestroyGroup(g)
    set u = null
    set g = null
endfunction

function HotJoin_ApplyLoadedSnapshot takes integer count returns nothing
    local integer i = 0

    loop
        exitwhen i >= count
        call HotJoin_ApplySnapshotUnit(i)
        set i = i + 1
    endloop

    call HotJoin_KillUnitsMissingFromSnapshot(count)
endfunction

function HotJoin_OnWorldSync takes nothing returns nothing
    local integer role = HotJoin_GetRuntimeRole()
    local integer count
    local integer tick

    set udg_HotJoinWorldTick = udg_HotJoinWorldTick + 1

    if role == 1 then
        call HotJoin_WriteWorldSnapshot()
    elseif role == 2 then
        set count = HotJoin_WorldSnapshotLoad()
        set tick = HotJoin_WorldSnapshotTick()
        if count > 0 and tick != udg_HotJoinLastSnapshotTick and udg_HotJoinSnapshotApplies < 20 then
            call HotJoin_ApplyLoadedSnapshot(count)
            set udg_HotJoinLastSnapshotTick = tick
            set udg_HotJoinSnapshotApplies = udg_HotJoinSnapshotApplies + 1
            call HotJoin_ReportWorldHash(20)
        else
            call HotJoin_ReportWorldHash(21)
        endif
    else
        call HotJoin_ReportWorldHash(0)
    endif
endfunction

function HotJoin_DebugSnapshotOnce takes nothing returns nothing
    local integer bits = HotJoin_DebugCanSave()

    call DisplayTimedTextToForce(bj_FORCE_ALL_PLAYERS, 10.0, "|cff00ff00[HotJoin]|r save bits=" + I2S(bits))
    call DisplayTimedTextToForce(bj_FORCE_ALL_PLAYERS, 10.0, "|cffffcc00[HotJoin]|r log has mode/gate details")
endfunction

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
    if udg_HotJoinSetupDone then
        return
    endif
    set udg_HotJoinSetupDone = true

    call HotJoin_InitPipeline()

    // Test map lobby template:
    // entry 0 = host, entry 1 = late human slot, entry 2 = computer at color 11.
    call HotJoin_ResetLobbySlots(3, 1, 3)
    call HotJoin_DefineLobbySlot(0, 1, 2, 0, 0, 0, 32, 0, 100)
    call HotJoin_DefineLobbySlot(1, 0, 0, 0, 1, 1, 32, 0, 100)
    call HotJoin_DefineLobbySlot(2, 0, 2, 1, 11, 11, 32, 1, 100)

    call HotJoin_SetSlotOpen(1)
    call HotJoin_RefreshLobbyBroadcast()
    call HotJoin_Enable()
    call HotJoin_TagWorldUnits()

    set udg_HotJoinPoll = CreateTimer()
    call TimerStart(udg_HotJoinPoll, 0.10, true, function HotJoin_OnPoll)

    set udg_HotJoinDebug = CreateTimer()
    call TimerStart(udg_HotJoinDebug, 3.00, false, function HotJoin_DebugSnapshotOnce)

    set udg_HotJoinWorldTimer = CreateTimer()
    call TimerStart(udg_HotJoinWorldTimer, 0.50, true, function HotJoin_OnWorldSync)

    call DisplayTimedTextToForce(bj_FORCE_ALL_PLAYERS, 10.0, "|cff00ff00[HotJoin]|r Active! LAN inject enabled.")
endfunction
