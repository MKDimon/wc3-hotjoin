param(
    [string]$TraceRoot = "C:\Raznoe\Warcraft 3 Frozen Throne\hotjoin_trace",
    # Optional explicit logs. If omitted, the newest trace process logs are used.
    [string]$HostLog = "",
    [string]$JoinLog = "",
    [double]$AlignSeconds = 0.35
)

$ErrorActionPreference = "SilentlyContinue"

function Get-ProcessLogs {
    Get-ChildItem -LiteralPath $TraceRoot -Directory |
        ForEach-Object {
            $files = @(Get-ChildItem -LiteralPath $_.FullName -Recurse -File)
            $latest = ($files | Sort-Object LastWriteTime -Descending | Select-Object -First 1)
            [pscustomobject]@{
                Latest = if ($latest) { $latest.LastWriteTime } else { $_.LastWriteTime }
                Plog   = (Get-ChildItem -LiteralPath $_.FullName -Filter "process_*.log" -File | Select-Object -First 1)
            }
        } | Where-Object { $_.Plog } | Sort-Object Latest -Descending | Select-Object -First 6
}

function Parse-Log($path) {
    $rows = @(); $active = $null; $leave = $null
    if (!(Test-Path -LiteralPath $path)) { return [pscustomobject]@{ Rows=$rows; Active=$active; Leave=$leave } }
    foreach ($line in (Get-Content -LiteralPath $path)) {
        if ($line -match '^\[(\d\d):(\d\d):(\d\d)\.(\d+)') {
            $t = [double]$Matches[1]*3600 + [double]$Matches[2]*60 + [double]$Matches[3] + [double]("0." + $Matches[4])
        } else { continue }
        if ($line -match 'MapSync: role=(\d+) tag=(\d+) hash=0x([0-9A-Fa-f]+) units=(-?\d+) aux=(-?\d+)') {
            $rows += [pscustomobject]@{
                T=$t; Role=[int]$Matches[1]; Tag=[int]$Matches[2]
                Hash=$Matches[3].ToUpper().PadLeft(8,'0'); Units=[int]$Matches[4]; Aux=[int]$Matches[5]
            }
        }
        elseif ($line -match 'reached ACTIVE' -and -not $active) { $active = $t }
        elseif (($line -match 'LEAVEREQ' -or $line -match 'LeaveRequest') -and -not $leave) { $leave = $t }
    }
    [pscustomobject]@{ Rows=$rows; Active=$active; Leave=$leave }
}

function Fmt-Time($t) {
    if ($null -eq $t) { return "--:--:--" }
    $ts = [TimeSpan]::FromSeconds($t)
    "{0:00}:{1:00}:{2:00}.{3:000}" -f $ts.Hours,$ts.Minutes,$ts.Seconds,$ts.Milliseconds
}

$logs = @()
if ($HostLog -and $JoinLog) { $logs = @($HostLog, $JoinLog) }
else { $logs = @((Get-ProcessLogs) | ForEach-Object { $_.Plog.FullName }) }

$parsed = @()
foreach ($l in $logs) {
    $p = Parse-Log $l
    $hostHits = @($p.Rows | Where-Object { $_.Role -eq 1 -and $_.Tag -eq 10 }).Count
    $joinHits = @($p.Rows | Where-Object { $_.Role -eq 2 -and ($_.Tag -eq 20 -or $_.Tag -eq 21) }).Count
    $parsed += [pscustomobject]@{ Path=$l; P=$p; HostHits=$hostHits; JoinHits=$joinHits }
}

$hostP = ($parsed | Sort-Object HostHits -Descending | Select-Object -First 1)
$joinP = ($parsed | Where-Object { $_.Path -ne $hostP.Path } | Sort-Object JoinHits -Descending | Select-Object -First 1)

Write-Host "WorldSync compare (host tag=10  vs  client tag=20/21)"
Write-Host "host log: $($hostP.Path)  (tag10 samples=$($hostP.HostHits))"
if ($joinP) { Write-Host "join log: $($joinP.Path)  (tag20/21 samples=$($joinP.JoinHits))" } else { Write-Host "join log: NONE FOUND" }
Write-Host ("host ACTIVE: {0}   join ACTIVE: {1}" -f (Fmt-Time $hostP.P.Active), (Fmt-Time $joinP.P.Active))
Write-Host ""

if (-not $joinP -or $joinP.JoinHits -eq 0) {
    Write-Host "No client-side MapSync tag=20/21 samples found. Did the joiner reach ACTIVE with the world-sync timer running?"
    return
}

$hostRows = @($hostP.P.Rows | Where-Object { $_.Role -eq 1 -and $_.Tag -eq 10 } | Sort-Object T)
$joinRows = @($joinP.P.Rows | Where-Object { $_.Role -eq 2 -and ($_.Tag -eq 20 -or $_.Tag -eq 21) } | Sort-Object T)

$applied = @($joinRows | Where-Object { $_.Tag -eq 20 }).Count
if ($applied -gt 0) {
    Write-Host "NOTE: client has $applied tag=20 rows (snapshot WAS applied). For a clean natural-divergence read set enable_world_sync_apply=0 (-> tag=21)."
    Write-Host ""
}

$joinActive = $joinP.P.Active
Write-Host ("{0,-13}{1,9}  {2,10} {3,10} {4,5} {5,5}  {6}" -f "wall","t-ACTIVE","host_hash","join_hash","hU","jU","state")
Write-Host ("-" * 80)
$firstDiverge = $null; $matchStreak = 0
foreach ($j in $joinRows) {
    $h = $hostRows | Sort-Object { [math]::Abs($_.T - $j.T) } | Select-Object -First 1
    if (-not $h) { continue }
    if ([math]::Abs($h.T - $j.T) -gt $AlignSeconds) { $hostHash="  (none)"; $hUnits="-"; $state="no-pair" }
    elseif ($h.Hash -eq $j.Hash -and $h.Units -eq $j.Units) { $hostHash=$h.Hash; $hUnits=$h.Units; $state="match"; $matchStreak++ }
    else { $hostHash=$h.Hash; $hUnits=$h.Units; $state="DIVERGE"; if (-not $firstDiverge) { $firstDiverge=$j.T } }
    $rel = if ($joinActive) { "{0:+0.0;-0.0}" -f ($j.T - $joinActive) } else { "" }
    Write-Host ("{0,-13}{1,9}  {2,10} {3,10} {4,5} {5,5}  {6}" -f (Fmt-Time $j.T), $rel, $hostHash, $j.Hash, $hUnits, $j.Units, $state)
}

Write-Host ""
if ($firstDiverge) {
    $rel = if ($joinActive) { "{0:+0.0}s after ACTIVE" -f ($firstDiverge - $joinActive) } else { "" }
    Write-Host "FIRST DIVERGENCE: $(Fmt-Time $firstDiverge)  ($rel)"
    Write-Host "  matched samples before divergence: $matchStreak"
    Write-Host "  -> divergence only after units act/fight => RNG/decision desync (seed/init took, live decisions drift)."
    Write-Host "  -> divergence at/near ACTIVE => init/catchup state reconstruction wrong (incl. seed not applied to joiner sim)."
} else {
    Write-Host "NO DIVERGENCE across aligned samples: host and client world hashes match."
    Write-Host "  -> tracked state (pos/life/owner/type) stayed in sync; any residual desync is in state this hash omits (orders/anim/internal-RNG)."
}
