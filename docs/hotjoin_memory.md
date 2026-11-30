# HotJoin working memory

## Current goal

Implement late join for Warcraft III 1.26a LAN games:

1. Host starts the map normally.
2. Second WC3 sees the running game in LAN.
3. Second joins a fake/bridged lobby.
4. Lobby shows real join state: occupied players, in-game players, available hotjoin slots.
5. Hotstart moves the second client through loading.
6. After loading, a sync barrier/catchup makes the second client match the host before live actions are mixed in.

## Current rule

Do not mix lobby/setup fixes with world sync fixes in the same step.

Layers:

- LAN discovery: GAMEINFO, map path/checksums, open count.
- Lobby/setup: SLOTINFOJOIN/SLOTINFO, assigned pid, slot entries, team/color/race/handicap.
- Loading: COUNTDOWN, GAMELOADED_SELF, PLAYERLOADED.
- Sync barrier: replay/snapshot/catchup until the late client reaches the host turn.
- Live transport: host actions to joiner and joiner actions to host.
- Determinism/world state: RNG, auto-targeting, AI, timers, projectiles, pathing.

## Known working/near-working state

- Lobby entry was achieved.
- Hotstart/loading was achieved.
- At one point actions were visible in both directions.
- Remaining gameplay problem was world divergence: auto-attack/targeting/random state differed between clients.

## Current regression pattern

Recent sync experiments added fixed seed, synthetic setup, replay catchup, late-player registration, and direct forwarding. The latest observed failure reached `ACTIVE`, then the second client reset the socket with `10054` shortly after catchup/direct empty turn forwarding. This means the current sync layer can destabilize loading/join, not just gameplay determinism.

## Important current observation

Fresh init logs show default SLOTINFO:

- `slots=3`
- slot entry 0: host, pid 1, color/team 0
- slot entry 1: open human, color/team 1
- slot entry 2: occupied computer, color/team 11

This means the code must not treat the array index and WC3 player slot as always the same thing. Slot entry `2` can represent player/color `11`. A future open player slot can also be represented by a slot entry whose array index is not equal to the WC3 player index.

## Immediate technical direction

Start with a real lobby model:

- Keep a lobby slot template in C.
- Let JASS/map setup define exact slot entries when needed.
- Allocate only player slots that are present and open in the lobby template.
- Keep LAN browser slot counts derived from the same template.
- Do not touch replay/catchup while fixing this layer.

## 2026-05-09 lobby-template step

Implemented:

- Added explicit lobby-template natives:
  - `HotJoin_ResetLobbySlots`
  - `HotJoin_DefineLobbySlot`
  - `HotJoin_IsLobbySlotOpen`
  - `HotJoin_GetLobbyOpenCount`
  - `HotJoin_GetLobbyUsedCount`
  - `HotJoin_GetLobbyTotalSlots`
  - `HotJoin_RefreshLobbyBroadcast`
- `HotJoin_FindFreeSlot` now rejects configured open slots that are not actually open in the SLOTINFO template.
- `Inject_BeginPlayerInjection` now distinguishes:
  - `assigned_player_slot`: WC3 player/color index
  - `assigned_slot`: SLOTINFO entry index
- Broadcast slot counts are refreshed from the lobby template, not from a separate guessed value.
- Test custom script now defines the 3-entry test lobby template and opens only player slot `1`; slot/color `11` is kept as the occupied computer.

Build/deploy:

- Built successfully with `build.bat`.
- Deployed `C:\Raznoe\Warcraft 3 Frozen Throne\hotjoin.mix` size `215194`.
- Previous deployed mix backed up as `hotjoin.before-lobby-template-20260509-205621.mix`.

## Current test-map lobby template

The current HotJoin test map should be treated as:

- entry 0: host, pid 1, occupied human, team 0, color 0
- entry 1: hotjoin player slot, open human, team 1, color 1
- entry 2: computer, occupied computer, team 11, color 11

So `HotJoin_SetSlotOpen(1)` is valid. `HotJoin_SetSlotOpen(11)` is not a free human slot for this map if entry 2 is the computer.

## Safety rules

- No broad git reset/checkout in the main worktree.
- No deployed `hotjoin.mix` replacement except after a small reviewed change builds.
- Never store backup files with `.mix` extension in the Warcraft III root. KLoader/WC3 can load multiple `.mix` files from the root, causing duplicated hooks and crashes. Put backups outside the Warcraft root or use a non-`.mix` extension outside the load path.
- Preserve logs before clearing.
- Make one behavioral change per test when possible.

## 2026-05-09 multi-mix crash note

After the lobby-template deploy, entering LAN crashed because old backup files were still in `C:\Raznoe\Warcraft 3 Frozen Throne` with `.mix` extension:

- `hotjoin.baseline-stash-20260509-restore-point.mix`
- `hotjoin.before-baseline-20260509-203834.mix`
- `hotjoin.before-lobby-template-20260509-205621.mix`

The log showed multiple HotJoin builds registering natives/hooks in one process (`all 25 natives` from old builds and `all 26 natives` from the current build). These backups were moved to `C:\Raznoe\wc3_hotjoin\mix_backups\war3-root\` with `.mix.bak` names. The Warcraft root should now contain only the active `hotjoin.mix` plus the unrelated existing `GameDll_fix_mapsize_limit.mix`.

## 2026-05-09 LAN full-slot display note

After removing duplicate `.mix` files, the second client saw the HotJoin entry as `3/3` with no free slots. Host logs still showed the intended lobby model:

- `BroadcastSlotCounts: total=3 used=2 open=1`
- old map script still calls `HotJoin_SetSlotOpen(11)`, but the template rejects it (`template_open=0`), so the real open count remains `1`.

Applied next diagnostic/fix build:

- `UdpInject_SetGameInfo` now writes fake `REFRESHGAME` counts from `Broadcast_GetSlotCounts`.
- `Broadcast_BuildGameInfo` logs the actual patched GAMEINFO tail.
- `NetProviderAddGame` logs parsed info fields around the slot-count area (`info180..196`).
- Deployed `hotjoin.mix` size `216310`.

Follow-up after test still showed `3/3`:

- Host sent `total=3 open=1`.
- Joiner parsed `info_slots=3 info180=1 info184=1 info188=1 info192=2`.
- Root bug: `W3GS_GAMEINFO` tail field after `GameFlags` is `SlotsUsed`, not an unknown constant. The code wrote `1` there while `REFRESHGAME` wrote `used=2`.
- Fixed captured and generated GAMEINFO builders to write `SlotsUsed=g_broadcast.slots_used` and `SlotsAvailable=g_broadcast.slots_open`.

Follow-up after test showed `4/3`, which means the offset fix was right but the count semantics were still wrong:

- Host sent/second parsed `SlotsTotal=3`, `SlotsUsed=2`, `SlotsAvailable=1`.
- WC3 LAN UI appears to derive the visible occupancy from both `SlotsUsed` and `SlotsAvailable`; for the current test map this produced `4/3`.
- Correct model for host + one open hotjoin human + one computer is:
  - `SlotsTotal=3`
  - `SlotsUsed=1` (occupied human players only)
  - `SlotsAvailable=2` (human capacity: host + open late-join slot; computer excluded)
- Therefore `Inject_GetLobbySlotCounts` now returns occupied humans and available human capacity for the network fields, and broadcast status is waiting while `used_humans < available_humans`.
- Built successfully and deployed `hotjoin.mix` size `216822`; previous active mix backed up outside the Warcraft root as `hotjoin.before-human-capacity-20260509-212703.mix.bak`.

## 2026-05-09 load-kick after fixed LAN count

Fresh test with correct LAN display entered lobby, verified map, then auto-hotstart reached loading:

- second sent `GAMELOADED_SELF`
- host sent `PLAYERLOADED` for host/self
- replay catchup immediately sent 107 empty turns in two bursts (`64 + 43`) within about 90 ms
- second then closed/reset the TCP socket (`10054`) about one second later

Next change: keep `GAMELOADED_SELF` as the trigger, but add a 1000 ms post-load settle before replay catchup and throttle catchup to 8 turns per 100 ms instead of a 64-turn burst.
- Built successfully and deployed `hotjoin.mix` size `216310`; previous active mix backed up outside the Warcraft root as `hotjoin.before-replay-throttle-20260509-213147.mix.bak`.

Follow-up still reset before catchup:

- second sent `GAMELOADED_SELF`
- host sent `PLAYERLOADED` host and self
- catchup did not send any replay yet because of post-load settle
- second reset the TCP socket (`10054`) about 1s later

Next change: after `GAMELOADED_SELF`, send only `PLAYERLOADED` for the already-loaded host. Do not echo `PLAYERLOADED` for the joining client's own pid, because the client already reported its own loaded state and this may prematurely finalize the synthetic loading state.
- Built successfully and deployed `hotjoin.mix` size `216310`; previous active mix backed up outside the Warcraft root as `hotjoin.before-host-loaded-only-20260509-213540.mix.bak`.

Follow-up with host-only marker reached the first replay turn, then returned to LAN:

- `GAMELOADED_SELF` arrived
- host sent only `PLAYERLOADED host`
- first `REPLAY_INCOMING_ACTION(empty)` was delivered to the second process, but the client immediately posted leave events (`leave_code=1`, `reason=1`) and host saw `10054`
- second-side `NetClientIncomingAction` showed `flags=0x00010000`, while earlier self-marker runs had shown `0x00010001`

Next diagnostic change: restore self `PLAYERLOADED`, but disable historical replay catchup (`HOTJOIN_ENABLE_REPLAY_CATCHUP=0`) so the client gets live forwarded host turns after activation instead of the old turn backlog.
- Built successfully and deployed `hotjoin.mix` size `216936`; previous active mix backed up outside the Warcraft root as `hotjoin.before-no-replay-catchup-20260509-214008.mix.bak`.

## 2026-05-09 sync-barrier diagnostic

Fresh no-replay test reached `ACTIVE`, delivered 8 empty host turns to the second client, then the second reset the socket with `10054` without a WC3 crash dump or explicit leave event. This supports the hypothesis that the late client is entering simulation without a host-world snapshot/state sync.

Next diagnostic build adds a hard `SYNC_BARRIER`: after the second sends `GAMELOADED_SELF`, the host withholds `PLAYERLOADED` and live/replay turns instead of activating the player. Expected result: the second should stay in loading/waiting rather than crash after the first live turns. If stable, the next real feature is host pause + snapshot/state transfer, not more direct live-turn forwarding.

Build succeeded, but deploy was blocked because `war3.exe` still had
`C:\Raznoe\Warcraft 3 Frozen Throne\hotjoin.mix` open. Active mix is still the
previous no-replay build until WC3 is closed and `build\hotjoin.mix` is copied
over.

After deploying the barrier build, the second client reached the loading bar's
"waiting for other players" phase and stayed there. Log confirmed:

- `GAMELOADED_SELF`
- `WAIT_LOADED -> SYNC_BARRIER`
- no `PLAYERLOADED`
- no live `INCOMING_ACTION`
- no `10054`/`FAILED` for more than a minute

This confirms the crash/reset is after entering live simulation, not during map
check/loading itself. The next diagnostic build writes CNetData `wait_player`
on the host when entering `SYNC_BARRIER`, to test whether Warcraft's own
"waiting for player" state can freeze the host lockstep while a future snapshot
is prepared.

Follow-up: `wait_player` changed `0xFF -> 0x01` and the host UI/menu entered a
pause-like state (`Resume game` visible), but host `NetConnectionSend` continued
emitting empty `0x0C` turns and replay `live_seq` kept growing. The write also
logged `mapped=0xFF`, meaning pid 2 was not yet present in the host CNetData
registry.

Next diagnostic build:

- Registers pid 2 into the host CNetData registry when entering `SYNC_BARRIER`,
  but still does not promote it to live game/NetClient active simulation.
- Ignores empty host turns in the replay recorder while any hotjoin client is in
  `SYNC_BARRIER`, so `live_seq` no longer grows from pure network keepalives.

Follow-up: withholding `PLAYERLOADED` during `SYNC_BARRIER` makes the second
client's "waiting for other players" loading bar crawl very slowly, then the
client resets the TCP socket around one second after delayed `PLAYERLOADED`.
Even with CNetData `wait_player` disabled and 150 ms warmup turns, the client
does not send `OUTGOING_KEEPALIVE`. Conclusion: pre-`PLAYERLOADED` barrier is
the wrong layer. The next build restores immediate `PLAYERLOADED` on
`GAMELOADED_SELF` and keeps only post-load warmup/catchup as the diagnostic
barrier.

Follow-up: immediate `PLAYERLOADED` fixed the slow loading phase, but keeping
the late client in `INJECT_JOIN_CATCHUP` for a 2s post-load settle still caused
a fast socket reset (`10054`) after several 150ms warmup turns. The second
client sent no `OUTGOING_KEEPALIVE`. This means the intermediate post-load
`CATCHUP` state itself is unsafe for the WC3 client.

Superseded diagnostic build:

- `GAMELOADED_SELF` now sends host/self `PLAYERLOADED` and activates the late
  client immediately, matching the old known-good `WAIT_LOADED -> ACTIVE`
  pattern.
- The fixed 2s active warmup was rejected as too arbitrary.

Current diagnostic build:

- The active warmup is event-driven, not duration-driven.
- After `ACTIVE`, all host-to-client turn forwarding is deferred. No synthetic
  `INCOMING_ACTION` is sent before the late client speaks.
- Warmup releases only when the late client sends `OUTGOING_KEEPALIVE` or
  `OUTGOING_ACTION`. Those are the first reliable signals that the client has
  entered the post-load game protocol.
- Expected log markers:
  - `catchup disabled ... activating immediately`
  - `state CATCHUP -> ACTIVE`
  - `active warmup pending client keepalive/action`
  - `active warmup released by OUTGOING_KEEPALIVE` or
    `active warmup released by OUTGOING_ACTION`

Fresh regression: sending a synthetic empty `INCOMING_ACTION` immediately after
`ACTIVE` made the second client reset before it produced any `OUTGOING_KEEPALIVE`.
The old known-good 04:05 path did not send an incoming turn before the first
client keepalive. Current build restores that ordering.

Build/deploy:

- Built successfully and deployed `hotjoin.mix` size `220324`.

## 2026-05-10 rejected direct setup-source diagnostic

Fresh log after the no-prekeepalive-turns build proved the client reset is not
caused by host turns: the late client reached `GAMELOADED_SELF`, host sent
`PLAYERLOADED`, then `ACTIVE`, but the client never sent `OUTGOING_KEEPALIVE`
or `OUTGOING_ACTION` and reset the TCP socket about one second later.

This kept the root cause at lobby/start setup:

- Before hotstart, the joining client leaves from
  `CNetDataLeaveRequest caller=Game.dll+0x5C3249 reason=7`.
- The current code suppresses that leave and writes a synthetic setup.
- A direct setup-source experiment wrote `+0x34 flags`, `+0x3c seed`,
  `+0x54 map path`, and `+0x8a game name` directly into the synthetic setup.
- Result: early `rough_validate_ok` became `1`, but `CNetGlueApplyStartSetup`
  later received a broken `accepted setup` (`f34` looked like a stack pointer
  instead of `0x00400010`). The loading screen lost map/player details.
- Conclusion: the setup blob at `+0x30` is supposed to be encoded for the
  current hotstart copy/decode path. Do not use the direct-field version.
- The direct setup-source experiment was reverted. Active direction returns to
  the encoded setup blob and focuses on why the client resets before producing
  `OUTGOING_KEEPALIVE`.

Next diagnostic:

- Old 04:05 working path reached `ACTIVE` and the second produced
  `OUTGOING_KEEPALIVE` about 500 ms later without any host-side
  `GameNet_RegisterLatePlayer` step.
- Current builds registered the late player in host GameNet immediately after
  `PLAYERLOADED`, before the second had proven it entered the live protocol.
- `GameNet_RegisterLatePlayer` is now deferred until the first
  `OUTGOING_KEEPALIVE` or non-empty `OUTGOING_ACTION`.
- Expected markers:
  - `transport-only ACTIVE until client keepalive/action`
  - then either `GameNet_RegisterLatePlayer after OUTGOING_KEEPALIVE` or no
    keepalive, which means the reset is still entirely inside the second
    client's setup/start state.

Map restore:

- The current `Maps\hot\HotJoinTest.w3x` had drifted to size `18580`,
  `file_crc=0x147AD770`.
- The old 04:05 working log used size `18733`, `file_crc=0x4428D2EF`.
- Matching `18733` copies were found in `Maps\Download` (`HotJoinTest~*.w3x`).
- Restored `Maps\hot\HotJoinTest.w3x` from
  `Maps\Download\HotJoinTest~15.w3x`; backed up the `18580` file as
  `HotJoinTest.w3x.bak-before-restore-18733-*`.
- Both WC3 clients must be fully restarted after this map replacement.

## 2026-05-10 no-hardcoded lobby/setup build

The previous path still hid too much behind fixed test values. Current build
removes those C fallbacks from the active hotjoin path:

- LAN `GAMEINFO` is rebuilt only from the real captured WC3 `GAMEINFO`.
  It no longer renames the lobby to `HotJoin Test Lobby`.
- Captured `GAMEINFO` now stores the real game name, host player name, map
  path, map xoro/sha1, port, and slot counts.
- `PLAYERINFO(host)` uses the captured host player name. If it is missing,
  the handshake stops with `Inject_SendHostPlayerInfo: no captured host player
  name`.
- Map check refuses missing map path, missing file, and zero map size instead
  of falling back to `HotJoinTest`, `18733`, or fixed sha/xoro data.
- `Inject_Init` starts with an empty lobby template. The C side no longer
  creates a 3-slot host/open/computer layout by itself.
- Synthetic setup copies only configured/observed lobby slots. If the map did
  not call `HotJoin_ResetLobbySlots` and `HotJoin_DefineLobbySlot`, setup is
  refused with `StormHook: synthetic slots refused`.
- The random seed is runtime-generated or taken from observed real SLOTINFO;
  the old fixed `0x484A0001` seed is gone.
- Refresh/broadcast slot counts use real captured/JASS slot counts; no default
  `1/2` or `3/2` counts are sent before real data exists.

Build/deploy:

- Built successfully and deployed
  `C:\Raznoe\Warcraft 3 Frozen Throne\hotjoin.mix` size `221758`.
- Previous active mix and log were backed up under
  `C:\Raznoe\wc3_hotjoin\backups`.

Expected first-test markers:

- `Broadcast: captured game='...' host='...' map='...'`
- `Inject_ConfigureLobbySlots: slots=...`
- `Inject_SetLobbySlot: entry=...`
- `BeginPlayerInjection: seed=... configured=1`

If any of those are missing, fix capture/JASS setup first; do not reintroduce
C fallbacks.

Follow-up after first test:

- Fresh log showed the lobby disappeared because no real `GAMEINFO` was
  captured: `Broadcast: no captured GAMEINFO yet; broadcast withheld`.
- The restored `18733` map also appears to contain the older script that calls
  only `HotJoin_SetSlotOpen(1)` and `HotJoin_SetSlotOpen(11)`, not the newer
  `HotJoin_ResetLobbySlots` / `HotJoin_DefineLobbySlot` template.
- Added runtime observation of the real `CNetGlueApplyStartSetup` slots. This
  supplies the lobby template from game.dll's actual start setup when the map
  script is old.
- Expanded `UdpSniff` from `Game.dll`-only `wsock32.sendto` to both
  `war3.exe` and `Game.dll`, covering `wsock32.dll!sendto` and
  `ws2_32.dll!sendto`, so the real pre-start LAN `GAMEINFO` has a chance to be
  captured instead of relying on a fallback.
- Captured `GAMEINFO` now preserves the original host counter from the real
  packet instead of generating a new one that could mismatch the captured
  entry key.
- Built successfully and deployed
  `C:\Raznoe\Warcraft 3 Frozen Throne\hotjoin.mix` size `223925`.

Expected markers now:

- `UdpSniff: HOOKED war3.exe ... sendto`
- `UdpSniff: captured outgoing GAMEINFO`
- `Broadcast: captured game='...' host='...' map='...'`
- `Inject: slotinfo[observed-start-setup] ...`

## 2026-05-16 no LAN entry after setup observation

Fresh test:

- Slot setup observation works:
  - `Inject: slotinfo[observed-start-setup] ... slots=3`
  - `HotJoin_SetSlotOpen(1) ... template_open=1`
  - broadcast counts become `total=3 used_humans=1 available_humans=2`.
- LAN entry is still invisible because there is still no captured outgoing
  `GAMEINFO`:
  - `Broadcast: no captured GAMEINFO yet; broadcast withheld`
  - no `UdpSniff: captured outgoing GAMEINFO`.

Next fix:

- `Broadcast_BuildGameInfo` now falls through to the generated builder when no
  captured `GAMEINFO` exists, instead of returning `0` immediately.
- Added `Inject_RefreshBroadcastInfoFromStorm("HotJoin_Enable")`, called before
  `Broadcast_Start()`.
- It calls `SNetGetGameInfo(3)` on the game thread, parses the real Storm
  statstring into map path, map CRC, sha1, and host name, then feeds
  `Broadcast_SetMapCheckData` / `Broadcast_SetHostPlayerName`.
- Generated `GAMEINFO` is still gated: if Storm does not provide map sha1 or
  host name, it logs why and still withholds broadcast.
- Built successfully and deployed
  `C:\Raznoe\Warcraft 3 Frozen Throne\hotjoin.mix` size `227680`.

Expected markers:

- `Inject: SNetGetGameInfo type=3 reason=HotJoin_Enable ... parsed=1`
- `Inject: Storm statstring parsed ... map='...' host='...' sha1=yes`
- either captured `GAMEINFO`, or `Broadcast: GAMEINFO ... len=...`

## 2026-05-17 LAN entry still invisible after slot repair

Fresh test after slot-template observation:

- Real start setup is being observed and open slots are now sane:
  `slots=3`, host + computer occupied, one human slot open.
- The visible failure moved back to LAN discovery metadata:
  - no `UdpSniff: captured outgoing GAMEINFO`;
  - `SNetGetGameInfo type=3` returned empty/failure;
  - generated `GAMEINFO` was withheld because host/map metadata was missing.

Patch applied:

- `Inject_RefreshBroadcastInfoFromStorm` now probes `SNetGetGameInfo` types
  `0..15`, logs success/failure, first bytes, ASCII preview, and parses the
  first buffer that looks like a WC3 statstring.
- `SNetGetPlayerName` is logged for player ids `0..15` instead of silently
  trying only `0..1`.
- Added fallback host-name extraction from the live NetClient player blob
  (`OFF_NET_CLIENT_LIST`, `client + 328`, official player data at `+181`).
- `Broadcast_BuildGameInfo` now logs `no map path for non-captured GAMEINFO`
  explicitly before trying to build invalid stat data.
- Built successfully and deployed
  `C:\Raznoe\Warcraft 3 Frozen Throne\hotjoin.mix` size `229728`.

Next log markers to inspect:

- `Inject: SNetGetGameInfo type=N ... written=... parsed=... ascii='...'`
- `Inject: SNetGetPlayerName pid=N ok=... name='...'`
- `Inject: host name memory candidate ...`
- `Broadcast: no map path ...` or `Broadcast: no map sha1 ...`

## 2026-05-17 process change after repeated LAN-discovery crash

Fresh crash:

- `SNetGetGameInfo` types `0..15` all returned empty/failure.
- `SNetGetPlayerName` ids `0..15` all returned empty/failure.
- The log stopped before the new host-name memory probe could log anything,
  so the likely crash point is the `NetClient` memory fallback.

Process change:

- Stop using risky Storm/player-memory probing as the default path for LAN
  discovery. They are now compile-time disabled:
  - `HOTJOIN_DISCOVERY_PROBE_STORM_API=0`
  - `HOTJOIN_DISCOVERY_READ_HOST_FROM_MEMORY=0`
- Added a safe discovery fallback:
  - host name from registry
    `HKCU\Software\Blizzard Entertainment\Warcraft III\String\userlocal`;
  - current test map from real file
    `Maps\hot\HotJoinTest.w3x` (fallback candidates only);
  - map xoro/sha1 from the existing `patch_common+patch_blizzard`
    MAPCHECK variant (`xoro=0x63153B82`), which matches the latest
    observed start-setup `accepted.f3c`.
- Added `advapi32` to linker flags for registry reads.
- Built successfully and deployed
  `C:\Raznoe\Warcraft 3 Frozen Throne\hotjoin.mix` size `230001`.

Expected marker:

- `Inject: discovery fallback applied reason=HotJoin_Enable map='Maps\hot\HotJoinTest.w3x' ... host='MKDimon2' ...`
- Then either `Broadcast: GAMEINFO ... len=...` or an explicit missing-field log.

## 2026-05-17 diagnostic harness / phased testing

Implemented a bigger diagnostic layer to stop the repeated blind-test loop.

New files:

- `src/diagnostics.c`
- `src/diagnostics.h`
- `hotjoin.example.ini`
- `tools/analyze_hotjoin_log.ps1`

Runtime config:

- Deployed `C:\Raznoe\Warcraft 3 Frozen Throne\hotjoin.ini`.
- Current deployed mode is `active_sync`.
- Modes:
  - `discover_only`: build/send LAN `GAMEINFO`; reject `REQJOIN` intentionally.
  - `lobby_join`: allow `REQJOIN` -> lobby; block hotstart/loading.
  - `hotstart_loading`: allow lobby + loading; block active turn bridge.
  - `active_sync`: full current experiment.

Trace output:

- Per-process trace directory:
  `C:\Raznoe\Warcraft 3 Frozen Throne\hotjoin_trace\<run_id>\`
- Process log:
  `process_<pid>.log`
- Packet dumps:
  `packets\NNNNN_<phase>_<direction>_<label>.bin`
  and matching `.txt` decoded view.
- Crash recorder:
  `crash_<pid>.txt` with exception code, EIP/module+offset, phase, build, and
  the last 64 trace events.

Gates now controlled by diagnostics:

- `ListenThread` dumps `REQJOIN` and rejects it in `discover_only`.
- `Inject_StartReadyPlayers` is blocked unless mode is at least
  `hotstart_loading`.
- Auto-hotstart uses `auto_hotstart=1` plus mode at least `hotstart_loading`.
- Turn bridge and late `GameNet_RegisterLatePlayer` are blocked unless
  `enable_turn_bridge=1` and mode is `active_sync`.
- Synthetic setup writes are blocked unless `enable_synthetic_setup=1` and mode
  is at least `hotstart_loading`.
- Risky Storm/player-memory discovery probes are runtime-gated by
  `enable_storm_probe` and `enable_memory_probe`; deployed config has both `0`.

Central packet dump points:

- `ListenThread`: `REQJOIN`
- `Inject_SendAll`: all host -> joining-client W3GS packets
- `Inject_ProcessIncoming`: all joining-client -> host W3GS packets
- `Broadcast`: generated/sent `GAMEINFO`

Analyzer:

- Run:
  `powershell -ExecutionPolicy Bypass -File .\tools\analyze_hotjoin_log.ps1`
- It summarizes phase markers, latest trace directory, packet dump count, last
  important lines, and crash file if present.

Deployed build:

- `C:\Raznoe\Warcraft 3 Frozen Throne\hotjoin.mix` size `246420`.
- `C:\Raznoe\Warcraft 3 Frozen Throne\hotjoin.ini` copied from
  `hotjoin.example.ini`.

Result of `discover_only` test:

- Host creates the map.
- Second client opens LAN list.
- Observed:
  - lobby visible;
  - two `REQJOIN` attempts from the second client;
  - both intentionally rejected with
    `REJECTED - diagnostic mode 'discover_only' blocks lobby join`.
- This means LAN discovery and the generated `GAMEINFO` layer are currently
  good enough for the next phase.

Analyzer fix:

- `tools/analyze_hotjoin_log.ps1` now selects the latest trace by newest child
  file timestamp and packet count, not only by directory `LastWriteTime`.
- This matters because the empty second-client trace could look newer than the
  host trace even when the host trace contained the useful packet dumps.

Next test in current mode:

- Runtime config was `mode=lobby_join`.
- Host created the map.
- Second client joined the visible lobby.
- Observed:
  - `REQJOIN`
  - `SLOTINFOJOIN`
  - `MAPCHECK`
  - `MAPSIZE flag=1 client_size=18733 expected_size=18733`
  - `READY_LOBBY`
  - ping/pong continued for roughly a minute.
- The final `LEAVEREQ reason=4` came after the second client process shut down
  and should be treated as user/manual exit unless reproduced without closing.

Analyzer update:

- Added explicit `SYNTHETIC_SETUP` and `APPLY_START` markers so the next
  hotstart/loading test does not require manually scanning the long trace.

Next test in current mode:

- Runtime config is now:
  - `mode=hotstart_loading`
  - `auto_hotstart=0`
  - `enable_synthetic_setup=1`
  - `enable_turn_bridge=0`
- Host creates the map.
- Second client joins the lobby.
- Trigger hotstart manually with `-hotstart`.
- Expected next markers:
  - `synthetic setup installed` or an explicit refusal reason;
  - `CNetGlueApplyStartSetup` / `BuildSetupForStart`;
  - `COUNTDOWN_START` / `COUNTDOWN_END`;
  - `GAMELOADED_SELF`.
- Active turn bridge and gameplay sync remain blocked in this phase.

Result of `hotstart_loading` test:

- Second client entered lobby.
- Manual `-hotstart` moved it into game.
- It reached `ACTIVE`.
- The client displayed "waiting for administrator" / disconnect UI.
- Log reason:
  - second sent `OUTGOING_ACTION`;
  - `Inject_QueueOutgoingAction` dropped it because mode
    `hotstart_loading` disables turn bridge;
  - since warmup releases only on accepted client keepalive/action, live host
    turn forwarding stayed blocked;
  - client later sent `LEAVEREQ reason=1`.
- This is expected for the diagnostic mode, not a fresh handshake failure.

Analyzer update:

- Added `CLIENT_ACTION`, `TURN_BRIDGE_DROP`, and `TURN_BRIDGE_LIVE` markers.

Next test in current mode:

- Runtime config is now:
  - `mode=active_sync`
  - `auto_hotstart=0`
  - `enable_synthetic_setup=1`
  - `enable_turn_bridge=1`
- Host creates the map.
- Second client joins lobby.
- Trigger `-hotstart`.
- After entering game, immediately try a simple unit selection/order on the
  second client.
- Expected markers:
  - first `OUTGOING_ACTION` releases active warmup;
  - `GameNet_RegisterLatePlayer after OUTGOING_ACTION` or an explicit failure;
  - `routed client OUTGOING_ACTION via NetRouter`;
  - `direct forwarded turn`.

Follow-up active-sync test:

- `mode=active_sync` was loaded correctly.
- Second joined, hotstarted, sent `GAMELOADED_SELF`, and reached `ACTIVE`.
- It then displayed "waiting for administrator" and sent no
  `OUTGOING_KEEPALIVE` / `OUTGOING_ACTION`.
- Root cause in this build: `active_warmup_pending` deferred all host turns
  until the second client spoke first, but the second client was waiting for
  host turn traffic before speaking.
- Change:
  - while `active_warmup_pending`, forward only real empty host
    `W3GS_INCOMING_ACTION` turns after
    `HOTJOIN_ACTIVE_WARMUP_EMPTY_DELAY_MS=750`;
  - still suppress host action turns until client keepalive/action releases the
    warmup;
  - log `warmup forwarded empty host turn ... waiting client keepalive/action`.
- This should clear the "waiting for administrator" state without immediately
  enabling the full action stream.

Result after warmup-empty forwarding:

- Transport is now live:
  - `OUTGOING_KEEPALIVE` arrives from the late client;
  - host `INCOMING_ACTION` packets are directly forwarded;
  - action turns from pid 1 are observed on both clients with matching order
    payloads.
- User reports the old remaining issue: autonomous unit decisions diverge
  between clients, e.g. auto-attack picks different targets.
- This is not a packet-routing failure. Auto-acquisition/AI decisions are local
  simulation. If the late client did not consume the same world history before
  `ACTIVE`, both clients can receive the same future commands and still choose
  different automatic targets.

Next build:

- Replay catchup is now controlled by runtime config instead of the old
  compile-time `HOTJOIN_ENABLE_REPLAY_CATCHUP=0`.
- New config:
  - `enable_replay_catchup=1`
- Deployed runtime config also raises `packet_dump_limit=2048`.
- Expected next-test markers:
  - `Replay: ... catchup begin`
  - `REPLAY_INCOMING_ACTION(...)`
  - `Replay: ... catchup progress`
  - `Replay: ... catchup complete`
- The goal is to let the second client consume the captured host turn history
  before live activation, reducing local world/AI/RNG divergence.

Replay-catchup result:

- `enable_replay_catchup=1` is not usable in the current form.
- Second client entered `CATCHUP` but never reached `ACTIVE` before user
  actions:
  - catchup progress was far behind the moving live window;
  - `OUTGOING_ACTION` from the second client was ignored because state was
    still `CATCHUP`;
  - host actions were not visible because active direct forwarding never
    enabled;
  - second eventually sent `LEAVEREQ reason=7`.
- Runtime config was restored to `enable_replay_catchup=0` to return to the
  known working live-bridge behavior.
- Do not re-enable full-history catchup without changing the design. A safer
  next attempt would need either a bounded pre-join quiescent window, host pause
  plus finite snapshot/replay target, or activation while draining only a short
  fixed backlog.

Bounded catchup attempt:

- Replay catchup was changed from "chase moving live window" to fixed-target
  bounded catchup:
  - `ctx->replay_target_seq` is captured once in `Inject_BeginReplayCatchup`;
  - `Inject_SendReplayCatchup` only drains until that fixed target;
  - activation uses `replay_next_seq >= replay_target_seq`, not current
    `window_next`;
  - progress logs both `target_lag` and `live_lag`.
- Added runtime `enable_wait_barrier`.
  - If enabled, `GameNet_SetWaitingPlayer(pid, TRUE, ...)` is called at bounded
    catchup entry and released on catchup completion or failure.
  - Deployed config for the next test enables both:
    `enable_replay_catchup=1`, `enable_wait_barrier=1`.
- Increased catchup throughput modestly:
  - `HOTJOIN_REPLAY_SEND_BURST=16`
  - `HOTJOIN_REPLAY_SEND_INTERVAL_MS=50`
- Goal: finite bounded catchup that can actually reach `ACTIVE`, while trying
  to keep host lockstep from running too far ahead during catchup.

Bounded catchup result:

- The bounded design reached `ACTIVE`, but still allowed desync.
- Fresh log showed the concrete flaw:
  - catchup started with `window=0..217 target=217`;
  - while catchup was sending history, the host advanced to `live_seq=277`;
  - activation happened after `replay_next=217`, so the late client skipped
    roughly 60 host turns between the original target and activation.
- Explicit command payloads after activation were visible on both clients with
  matching `NetCommandOrder` data, so the live bridge was not the immediate
  failure. The missed tail and/or missing world snapshot leaves local
  auto-acquire/AI state divergent.
- Current follow-up build changes replay from fixed-target bounded catchup to
  live-edge catchup:
  - keep the original target only as a progress marker;
  - continue replaying until `replay_next` reaches the current recorded
    `live_seq`;
  - activate only when `live_lag <= HOTJOIN_REPLAY_ACTIVATE_LAG_TURNS`
    (currently `0`);
  - increase replay burst from `16` to `24` turns.
- Expected markers:
  - `Replay: ... live-edge catchup begin`
  - `Replay: ... live-edge catchup progress ... live_lag=...`
  - `Replay: ... live-edge caught up ... live_lag=0`
  - `Replay: ... catchup complete ... live_seq=... replay_next=...`

Live-edge catchup result:

- New test confirmed the tail bug is fixed:
  - `Replay: ... live-edge caught up next=185 current=185 live_lag=0`
  - `catchup complete ... live_seq=185 replay_next=185`
- The game stayed synced longer, then desynced around 50 seconds after `ACTIVE`.
- Explicit post-activation actions were still mirrored correctly:
  - pid 2 selection arrived on host and second;
  - pid 1 selection/orders had matching `NetCommandSelect`/`NetCommandOrder`
    payloads on both clients.
- Therefore the remaining issue is not a missed live-edge turn or direct action
  bridge failure. The leading hypothesis is now timing/simulation state: the
  late client consumed about 18.5 seconds of replay history in about 3.5
  seconds, and WC3 auto-acquire/AI/animation-side state may not tolerate that.

Current follow-up build:

- Added runtime config `enable_replay_realtime`.
- Deployed config sets:
  - `enable_replay_catchup=1`
  - `enable_replay_realtime=1`
  - `enable_wait_barrier=1`
- In realtime replay mode:
  - replay target stays the initial pre-join target;
  - replay sends one turn roughly per host turn interval instead of bursting;
  - activation ignores wait-barrier empty tail and logs it as
    `skipped_wait_tail`, relying on host `wait_player` to keep the world
    quiescent.
- Expected markers:
  - `Replay: ... realtime-bounded catchup begin`
  - `Replay: ... realtime-bounded catchup progress ... pace=...`
  - `Replay: ... realtime-bounded caught up ... skipped_wait_tail=...`

Realtime replay scalability rejection:

- User pointed out the known architectural problem: if the host has been
  running for 30+ minutes, realtime catchup means a 30+ minute join. This is not
  acceptable as a hotjoin design.
- `enable_replay_realtime` is therefore only a diagnostic switch, not a target
  solution. Runtime config was restored to `enable_replay_realtime=0`.
- Next scalable direction must avoid full-history replay:
  - take/apply a current-world snapshot, or
  - use a short quiescent barrier plus map/engine state transfer, or
  - redesign the test around deterministic map-owned state reconstruction.

Lobby color observation:

- User observed that the late-join row displayed a red/default color and the UI
  did not allow changing it.
- Root cause: the open slot can come from the real template with
  `color=12`, which is not a normal WC3 player color `0..11`. When the C side
  converted the open slot to occupied, it preserved that invalid/sentinel
  color.
- Fix:
  - store `template_color` separately for restoring the slot after leave;
  - when occupying a hotjoin slot, choose a valid color:
    1. keep template color if it is `0..11` and unused;
    2. otherwise try the requested player slot id if unused;
    3. otherwise choose the first unused color `0..11`;
  - log `normalized hotjoin color ... template_color=... assigned_color=...`.
- This does not implement interactive color changing in the fake late-join
  lobby; it only prevents invalid/default-red assignment.

World snapshot POC:

- User accepted trying a small-map snapshot approach because the test map is
  tiny.
- Implemented a deliberately limited same-machine POC, not final LAN transport:
  - `HotJoin_ReportMapHash(tag, hash, units, aux)` logs map-side world hashes;
  - `HotJoin_WorldSnapshotBegin/Unit/End` writes a text snapshot to
    `hotjoin_world_snapshot.txt` in the WC3 root;
  - `HotJoin_WorldSnapshotLoad/Tick/Hash/Get` lets the late client read that
    snapshot from the other WC3 process on the same machine;
  - map JASS tags initial units with `SetUnitUserData`, host writes alive unit
    owner/type/position/life/mana every 0.5s, and the late client applies up to
    20 fresh snapshots by tag.
- Deployed active files:
  - `C:\Raznoe\Warcraft 3 Frozen Throne\hotjoin.mix`
  - `C:\Raznoe\Warcraft 3 Frozen Throne\Maps\hot\HotJoinTest.w3x`
- Deployed map size after import: `23541`, CRC32/file_crc `0x1C100FC1`.
- Important limitation: vanilla JASS in this environment does not expose
  `GetUnitCurrentOrder`, so the POC does not transfer current orders/targets.
  If unit AI target choice still diverges after position/life/mana snapshot,
  next step is C/game.dll-level order/command state or a different sync layer.
- Expected log markers:
  - `WorldSnapshot: saved tick=... hash=... units=... role=1`
  - `WorldSnapshot: loaded tick=... hash=... units=... writer_role=1`
  - `MapSync: role=1 tag=10 ...`
  - `MapSync: role=2 tag=20 ...` after client applies a snapshot
  - `MapSync: role=2 tag=21 ...` after apply limit/no fresh snapshot

## 2026-05-29 determinism reframing + measure-only state-hash diagnostic

Status review:

- The world-snapshot POC mix (built 2026-05-18 02:41, size 256472) + map (23541)
  were deployed but never actually tested: no `hotjoin_world_snapshot.txt`, no
  `WorldSnapshot`/`MapSync` markers anywhere. Active `hotjoin.log` is empty; real
  output goes to per-process trace dirs.
- Last real test (trace `20260518_020517_32172`, 02:06) was the pre-snapshot
  build on the old 18733 map: live-edge catchup -> ACTIVE -> direct forwarded
  turns with matching order payloads, then desync ~50s after ACTIVE
  (`LEAVEREQ reason=7`). Seed plumbing looked correct: host observed its real
  seed `0x0828E708` from `CNetGlueApplyStartSetup` and sent it to the joiner in
  every SLOTINFO (`source=observed-slotinfo`); replay began with that same seed.

Reframing (user: "shouldn't matching the random just fix this?"):

- Auto-acquire / target choice is NOT networked. It is local deterministic
  simulation from (identical world state + identical RNG stream). If both hold,
  targets agree for free and transferring order/target is unnecessary.
- For a LATE joiner, "matching the random" needs three things together:
  (a) same start seed, (b) same tick-0 world state, (c) the complete input
  history replayed tick-by-tick (so the PRNG is drawn the same count/order).
  Seed alone only fixes tick 0; the host's PRNG has advanced for minutes.
- A C order/target correction layer is a symptom patch (and asymmetric unit
  mutation in lockstep is itself a desync source). Decision: verify determinism
  first.

Part 1 implemented (measure-only state-hash diagnostic, no map re-import):

- New runtime config `enable_world_sync_apply` (diagnostics.h/.c, read via
  `Diag_ReadBool`, default 0; also logged in the diagnostics startup config
  line as `world_sync_apply=`). When 0 (measure-only),
  `Native_HotJoin_WorldSnapshotLoad` returns 0 without reading/applying the host
  snapshot, so the map's role-2 branch falls through to
  `HotJoin_ReportWorldHash(21)`: the late client reports its NATURAL world hash
  without mutating units. Logs once:
  `WorldSnapshot: measure-only (enable_world_sync_apply=0); ...`.
- Host `HotJoin_WriteWorldSnapshot` already reports tag=10 over the same
  fields/order, so tag=10 (host) and tag=21 (client) hashes compare directly.
- Deployed `hotjoin.ini` + repo `hotjoin.example.ini` carry
  `enable_world_sync_apply=0`. The deployed map already runs the world-sync
  timer, so no remap is needed.
- New tool `tools/compare_worldsync.ps1`: pairs host tag=10 and client tag=21
  MapSync hashes from the newest trace process logs by wall-clock and reports
  first-divergence time relative to ACTIVE.
- Build/deploy gotcha: `build.bat` uses bundled MinGW `gcc -std=c11` (NOT MSVC);
  in this sandbox invoke it as `& "C:\Raznoe\wc3_hotjoin\build.bat"` (the
  `cmd /c build.bat` form fails with "not recognized"). Built + deployed
  `hotjoin.mix` size 257062 (2026-05-29 23:46). Previous active mix backed up to
  `mix_backups\hotjoin.before-worldsync-measure-20260529-234754.mix.bak`.

Interpretation of the first measure-only run:

- host tag=10 and client tag=21 match after ACTIVE, then diverge only once units
  fight -> RNG/decision desync (seed/init took; divergence in the live decision
  layer).
- diverge at/near ACTIVE -> init/catchup state reconstruction is wrong (incl.
  the seed not actually being applied to the joiner sim).

Part 2 (deferred unless Part 1 is ambiguous): explicit RNG-draw hash in JASS
(`GetRandomInt` folded into a hash on both sides) -- needs a `war3map.j`
re-import; or read the engine PRNG state directly from memory in C (needs the
RNG global offset, no remap, zero perturbation).

## 2026-06-14 full adversarial audit + all 12 fixes applied (autonomous)

Ran a 173-agent static audit (13 finders -> adversarial 3-lens verification ->
completeness critic -> gap round). 62 candidates -> 12 confirmed, 54 rejected.
Report: `docs/audit-2026-06-14.md`. Hand-verified facts: NO absolute 0x6F
addresses in any .c (ASLR rebasing clean); inline hook install/remove is
symmetric (32 vs 28 = 4 setup hooks installed twice — not a leak).

All 12 confirmed defects then fixed in one pass (autonomous), build green
(only pre-existing warnings), followed by a second workflow that adversarially
reviewed the diff (11 reviewers + deadlock + state-machine deep audits):

- M1 (inject.c) seed gating: `Inject_GetRandomSeed` returns 0 unless
  `observed_slotinfo_seed`; removed the GetTickCount-as-observed leak in
  Inject_Init AND Inject_ApplyObservedLobbyTemplate. **Directly serves the rng
  sync task** — joiner no longer seeded from a tick value. NOTE: map must treat
  seed 0 as "not ready".
- L1 (inject.c/.h) new non-recursive `slot_lock` guards slots[]/num_slots/
  random_seed writers (sniff + Storm-hook threads) and the SLOTINFOJOIN reader
  (game thread).
- H1 (inject.c) `Inject_BeginPlayerInjection` now reuses dead slots
  (socket==INVALID && !active && !loading); inject_count advances only on
  fresh-append success. Fixes "hot-join silently dies after 4 cumulative
  attempts" — a trap that polluted test sessions.
- H2 (broadcast.c/.h, hotjoin.c) `Broadcast_InitLock()` called in HotJoin_Init
  BEFORE sendto hook installs; lock now lives process-wide.
- C1 (natives.c) StringToJassIndex/IndexToString typedefs __cdecl -> __thiscall
  (arg in ECX). Latent (test map doesn't call the string natives) but a real
  crash if used. Build accepts __thiscall under MinGW.
- M2 (tcp_sniff.c) INCOMING_ACTION crc guard >6 -> >=8. M3 (inject.c) download
  timeout now idle-based (state_tick refreshed on ack). H3 (inject.c) map-part
  window 1->16, batch 8/call. L2 (udp_inject.c) injected CREATEGAME/REFRESHGAME
  use real Broadcast_GetHostCounter() not 888. L3 (tcp_sniff.c) LEAVEREQ stack
  scan gated behind trace_memory. L4 (diagnostics.c) REQJOIN name precision
  clamped to len-19. H4 (CMakeLists.txt) added diagnostics.c.

Adversarial diff review (12 reviewers + deadlock + state-machine deep audits):
10 correct, 0 regressions, 0 crashes introduced. 2 "incomplete" + low items,
all addressed with follow-up C fixes:
- M1 follow-up — CORRECTED: the diff-review's premise was wrong. Extracted the
  ACTUAL deployed war3map.j (19197 B, worldsync, 07.05; identical to
  map_active_fresh_extract / map_deployed_verify_extract): it does NOT call
  SetRandomSeed or GetSyncSeed AT ALL. The `SetRandomSeed(HotJoin_GetSyncSeed())`
  line only ever existed in a dead experimental branch (map_current_extract,
  08.05). User confirmed: maps never seed the RNG by hand — nobody does that.
  So there is NOTHING to re-import for a "seed gate"; doing so would only break
  the working map's checksum for dead code. The `HotJoin_IsSyncSeedReady` native
  was kept (harmless, diagnostic) but its JASS decl was de-emphasized as
  diagnostic-only; no map change.
- REAL seed mechanism (key insight): the joiner's RNG seed is written by C into
  the synthetic start setup at `storm_hook.c:1545` (`setup+0x0c = seed`), applied
  by the engine in CNetGlueApplyStartSetup — NOT by the map. storm_hook.c:1539
  still falls back to GetTickCount when `g_inject.random_seed` is 0, so the real
  M1-class desync guard belongs THERE (gate the synthetic setup on a real
  observed seed), not in Inject_GetRandomSeed. That getter feeds only the dead
  JASS path, so the original M1 C-fix is effectively a no-op on the live path —
  harmless but not the actual fix. NOT changed yet: editing the synthetic setup
  is the historically crash-prone path; treat as a separate, careful task.
- H1 follow-up: reclaim path memset dropped `ctx->map_data` (malloc leak) — now
  freed in Inject_ResetFailedPlayer AND defensively before the reclaim memset.
- state-machine follow-up: the two bare `return FALSE` paths in
  Inject_BeginPlayerInjection (no template / no slot entry) leaked the fresh
  socket — now closesocket on both.
- L1 is partial by design: slot_lock serializes the two background writers vs
  each other and vs the BeginPlayerInjection regions, but several game-thread
  readers (Inject_GetRandomSeed, Inject_SendSlotInfo, Inject_BroadcastSlotUpdate)
  remain unlocked. Benign on x86/MinGW (aligned word reads, TSO); revisit if a
  torn-seed/slot symptom appears.
- DEEP verdicts: no deadlock (10 CSes, acyclic order
  g_hotjoin.lock < {slot_lock, broadcast.lock, send_lock} < g_diag_lock); the
  inject_count lifecycle is single-threaded (game thread only), so the
  scan+append reuse is race-free.

## 2026-06-14 LAN-invisible regression FOUND + fixed (recvfrom hook by name)

Test after the audit fixes: host creates game, joiner can't see it in LAN (both
WC3 launched via kLoader). Diagnosed from host trace 20260614_223049_51812:
host side is FINE (L2 real hc=641218500 == broadcast hostcounter; H2 lock alive;
GAMEINFO sent ret=148). The regression is in MY prior-session recvfrom rewrite:
`UdpInject: hooked recvfrom in war3.exe + hotjoin.mix` but NOT Game.dll. The
working 18.05 run had `hooked recvfrom in war3.exe + Game.dll`. The SEARCHGAME
receive socket lives in Game.dll, so without that hook the host never answers the
joiner's search -> game invisible (no `SEARCHGAME ... via WC3 socket` marker).

Root cause: my UdpInject_Install matched IAT entries by ADDRESS equality vs
GetProcAddress(ws2_32/wsock32,"recvfrom"). Game.dll's bound recvfrom address does
not compare equal to either (wsock32 forwards to ws2_32; loader binding differs),
so the address-match missed Game.dll and wrongly hooked our own hotjoin.mix.

Fix: new `PatchIATByName()` matches the import by the STRING "recvfrom" in the
Import Name Table (OriginalFirstThunk), limited to wsock32.dll/ws2_32.dll import
descriptors, and returns the pre-bound pointer per module for call-through +
exact restore. UdpInject_Install now uses it, skips hotjoin.mix/.dll, and uses
the first real bound pointer as Real_recvfrom passthrough. UdpInject_Remove
restores by name. Expect markers next run:
`UdpInject: hooked recvfrom in Game.dll (orig=0x...)` AND
`UdpInject: SEARCHGAME ... -> GAMEINFO via WC3 socket`.
Built + DEPLOYED hotjoin.mix size 260380 (22:36), backup
mix_backups\hotjoin.before-recvfrom-byname-20260614-223630.mix.bak.

## 2026-06-14 desync root-cause (LAN+join WORK now) — adversarial 4-hypothesis run

After the ordinal recvfrom fix, LAN+join fully work (host hooked Game.dll,
SEARCHGAME answered, joiner REQJOIN->CATCHUP->ACTIVE, mutual orders). User
symptom: ~1s of divergence that ACCUMULATES gradually and becomes visible ~1 min
in, right when issuing a unit order. Ran a lean 4-hypothesis adversarial workflow.

REFUTED: (B) RNG/seed — seeds byte-identical 0x264520B2 (=642064562) on both
sides via real CNetGlueApplyStartSetup; GetTickCount fallback never ran; and a
wrong seed would desync from tick 0, not gradually. (D) catchup seam — replay
seq math closes exactly-once (sent=286==replay_next-started, dropped=0, no
"missing turn"). (A) host turn-interval jitter (93-125ms) — g_inject.turn_interval_ms
is INERT on the host->joiner forward path (Inject_ForwardAuthoritativeTurn copies
the host packet verbatim; the joiner-bound reader at inject.c:4143 is dead under
HOTJOIN_DIRECT_FORWARD_TURNS=1); jitter is symmetric to both peers so cannot drift.

CONFIRMED-but-INERT: (C) the joiner's world-sync timer callback fires 0 times
(0 MapSync lines vs host's 546) — role=2 measure/snapshot branch is DEAD on the
joiner. With world_sync_apply=0 it could only measure anyway, so it is a
measurement BLIND SPOT, not the cause. (Why it's dead: not yet root-caused; the
one-shot HotJoinDebug timer from the same HotJoin_Setup also needs checking.)

LEADING CAUSE: the joiner's OWN command is injected into its local NetRouter via
GameNet_InjectClientTurn (inject.c:2973) on a different game-time turn slot than
the host sequences it on -> small per-command skew, only after orders start,
accumulates -> ~1s/min. CAVEAT found while editing: the `interval_ms` param to
GameNet_InjectClientTurn is ONLY LOGGED (game_net.c:1152), never written into the
turn — so the synthesis's literal "restamp the interval" fix would be a NO-OP.
The real skew is the asymmetric local-injection turn slot, not an interval value.
Did NOT apply a blind fix. Instead shipped a DESYNC-DIAG instrument:
- inject.c:~2968 logs `DESYNC-DIAG: ... OUTGOING_ACTION inject t=<tick> first_op=..`
- storm_hook.c:~3055 logs `DESYNC-DIAG: authoritative INCOMING_ACTION echo t=<tick>
  ... first_op=..` for non-empty turns.
Next run: diff inject-time vs echo-time for the same opcode on the joiner; the
gap is the per-command turn-slot skew. Built+DEPLOYED hotjoin.mix 260370 (23:13),
backup mix_backups\hotjoin.before-desync-diag-<ts>.mix.bak.

---

UPDATE: the by-name fix ALSO failed (`hooked 0 recvfrom imports`). objdump of
war3.exe + Game.dll proved the real fact: **WC3 imports recvfrom from WSOCK32.dll
purely BY ORDINAL** — every WSOCK32 import entry is 0x8000xxxx with `<none>`
member-name, no name strings at all. `recvfrom` = wsock32 export index 16 /
**ordinal 17** (0x80000011), RVA 15d0 (matches logged wsock32 recvfrom). So:
- address-equality match: misses Game.dll (bound ptr != GetProcAddress result)
- by-name match: matches NOTHING (no name strings in the WSOCK32 import table)
- ORDINAL match: the only reliable key. Confirmed ordinal-17 present exactly once
  in BOTH war3.exe and Game.dll WSOCK32 imports.
Final fix: `PatchRecvfromIAT()` matches `IMAGE_ORDINAL(thunk)==17` on
wsock32.dll descriptors (plus by-name fallback for ws2_32). Used in both
UdpInject_Install and _Remove; skips hotjoin.mix/.dll. Built + DEPLOYED
hotjoin.mix 260370 (22:41), backup
mix_backups\hotjoin.before-recvfrom-ordinal-20260614-224202.mix.bak. Expect
next run: `UdpInject: hooked recvfrom in Game.dll (orig=0x...)`, hooked>=2,
then `SEARCHGAME ... -> GAMEINFO via WC3 socket`. NOTE: UdpSniff (sendto) has the
same address-match pattern and only logs war3.exe — if sendto-from-Game.dll ever
matters, apply the same ordinal fix there (sendto = wsock32 ordinal 20).

Built + DEPLOYED `hotjoin.mix` size 260352 (2026-06-14 22:22). Previous active
mix backed up to `mix_backups\hotjoin.before-audit-fixes-20260614-222221.mix.bak`.
WC3 root clean (hotjoin.mix + GameDll_fix_mapsize_limit.mix only). QA checklist
`docs/qa-checklist.html` key -v2. Full audit report `docs/audit-2026-06-14.md`.
Still cannot run the two-WC3 test myself; user runs it.
