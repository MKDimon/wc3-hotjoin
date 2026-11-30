param(
    [string]$LogPath = "C:\Raznoe\Warcraft 3 Frozen Throne\hotjoin.log",
    [string]$TraceRoot = "C:\Raznoe\Warcraft 3 Frozen Throne\hotjoin_trace"
)

$ErrorActionPreference = "SilentlyContinue"

function Mark($Name, $Pattern) {
    $hits = $lines | Select-String -Pattern $Pattern
    [pscustomobject]@{
        Name = $Name
        Ok = [bool]$hits
        Count = @($hits).Count
        Last = if ($hits) { $hits[-1].Line } else { "" }
    }
}

if (!(Test-Path -LiteralPath $LogPath)) {
    Write-Host "log not found: $LogPath"
    exit 1
}

$lines = Get-Content -LiteralPath $LogPath
function Get-TraceInfo($Dir) {
    $files = @(Get-ChildItem -LiteralPath $Dir.FullName -Recurse -File)
    $latestFile = $files | Sort-Object LastWriteTime -Descending | Select-Object -First 1
    $packetFiles = @($files | Where-Object { $_.FullName -like "*\packets\*" })
    [pscustomobject]@{
        Path = $Dir.FullName
        Latest = if ($latestFile) { $latestFile.LastWriteTime } else { $Dir.LastWriteTime }
        PacketCount = $packetFiles.Count
    }
}

$latestTrace = Get-ChildItem -LiteralPath $TraceRoot -Directory |
    ForEach-Object { Get-TraceInfo $_ } |
    Sort-Object @{Expression = "Latest"; Descending = $true}, @{Expression = "PacketCount"; Descending = $true} |
    Select-Object -First 1

$checks = @(
    Mark "INIT" "HotJoin .* initializing"
    Mark "CONFIG" "Build fingerprint:"
    Mark "DISCOVERY_FALLBACK" "discovery fallback applied"
    Mark "GAMEINFO_BUILT" "Broadcast: GAMEINFO "
    Mark "SEARCHGAME" "SEARCHGAME from"
    Mark "REQJOIN" "REQJOIN raw|received .* pkt=0x1E"
    Mark "SLOTINFOJOIN" "SLOTINFOJOIN"
    Mark "COLOR_ASSIGN" "normalized hotjoin color|template_color="
    Mark "PLAYERINFO" "PLAYERINFO\(host\)"
    Mark "MAPCHECK" "MAPCHECK"
    Mark "MAPSIZE" "MAPSIZE flag="
    Mark "READY_LOBBY" "READY_LOBBY|is ready in lobby"
    Mark "SYNTHETIC_SETUP" "synthetic setup installed|synthetic setup refused|setup-validation snapshot"
    Mark "APPLY_START" "CNetGlueApplyStartSetup|ApplyStartSetup|BuildSetupForStart"
    Mark "COUNTDOWN" "COUNTDOWN_START|COUNTDOWN_END"
    Mark "GAMELOADED" "GAMELOADED_SELF"
    Mark "REPLAY_CATCHUP" "catchup begin|catchup progress|catchup complete|bounded catchup|live-edge catchup|live-edge caught up|realtime-bounded|REPLAY_INCOMING_ACTION"
    Mark "WORLD_SNAPSHOT" "WorldSnapshot: saved|WorldSnapshot: loaded"
    Mark "MAPSYNC_HASH" "MapSync:"
    Mark "WAIT_BARRIER" "wait_player|wait barrier"
    Mark "ACTIVE" "reached ACTIVE"
    Mark "CLIENT_ACTION" "OUTGOING_ACTION|OUTGOING_KEEPALIVE"
    Mark "TURN_BRIDGE_DROP" "dropped OUTGOING_ACTION|disables turn bridge"
    Mark "TURN_BRIDGE_LIVE" "active warmup released|direct forwarded turn|warmup forwarded empty host turn|GameNet_RegisterLatePlayer|routed client OUTGOING_ACTION"
    Mark "LEAVE" "LEAVEREQ|LeaveRequest|NetProviderLeave"
    Mark "CRASH_HINT" "shutting down|Unhandled|Exception|crash"
)

Write-Host "HotJoin log analysis"
Write-Host "log: $LogPath"
if ($latestTrace) {
    Write-Host "latest_trace: $($latestTrace.Path)"
    Write-Host "packet_dumps: $($latestTrace.PacketCount)"
}
Write-Host ""

foreach ($c in $checks) {
    $status = if ($c.Ok) { "ok" } else { "miss" }
    Write-Host ("{0,-20} {1,4} count={2}" -f $c.Name, $status, $c.Count)
    if ($c.Last) {
        Write-Host "  $($c.Last)"
    }
}

Write-Host ""
Write-Host "last important lines:"
$lines |
    Select-String -Pattern "ERROR|WARNING|failed|REJECTED|blocked|mismatch|LEAVEREQ|LeaveRequest|NetProviderLeave|state .* ->|discovery fallback|GAMEINFO|MAPSIZE|READY_LOBBY|normalized hotjoin color|template_color=|synthetic setup|ApplyStartSetup|BuildSetupForStart|COUNTDOWN|GAMELOADED|catchup|live-edge|realtime-bounded|REPLAY_INCOMING_ACTION|WorldSnapshot|MapSync|wait_player|wait barrier|ACTIVE|OUTGOING_ACTION|OUTGOING_KEEPALIVE|turn bridge|active warmup|warmup forwarded empty host turn|direct forwarded turn|GameNet_RegisterLatePlayer" |
    Select-Object -Last 40 |
    ForEach-Object { Write-Host $_.Line }

if ($latestTrace) {
    $crash = Get-ChildItem -LiteralPath $latestTrace.Path -Filter "crash_*.txt" |
        Select-Object -First 1
    if ($crash) {
        Write-Host ""
        Write-Host "crash file:"
        Write-Host $crash.FullName
        Get-Content -LiteralPath $crash.FullName -TotalCount 80 | ForEach-Object { Write-Host $_ }
    }
}
