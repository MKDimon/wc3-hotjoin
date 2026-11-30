# HotJoin Debug Notes

## Current state

- Client sees LAN game and sends `REQJOIN`.
- Host accepts, sends `SLOTINFOJOIN`, `PLAYERINFO(host)`, `MAPCHECK`, `SLOTINFO`.
- Client replies `MAPSIZE flag=1 size=18580`; expected map size is also `18580`.
- Host moves pending client to `READY_LOBBY` and receives `PONG_TO_HOST`.
- About one second later the client self-sends `LEAVEREQ reason=7 (LOST)`.

## Important addresses

- `Game.dll+0x6DF040` (`OFF_OSNET_TCP_SEND`): low-level TCP send wrapper.
- `Game.dll+0x6DAE20` (`OFF_NET_CONNECTION_SEND`): NetConnection send wrapper.
- `Game.dll+0x677970` (`OFF_NET_SEND_LEAVEREQ`): builds/sends `W3GS_LEAVEREQ`.
- `Game.dll+0x680BE0` (`OFF_NET_CLIENT_LEAVE`): Net client leave/disconnect path.
- `Game.dll+0x65D670` (`OFF_NET_PROVIDER_LEAVE`): NetProvider leave wrapper.
- `Game.dll+0x65C900` (`OFF_NET_PROVIDER_ADD_GAME`): internal LAN game registration.
- `Game.dll+0x6501F0` (`OFF_NET_PROVIDER_LEAVE_REQUEST`): high-level leave request wrapper.
- `Game.dll+0x54C7E0` (`OFF_CNETDATA_LEAVE_REQUEST`): CNetData leave request wrapper before provider leave.
- `Game.dll+0x54FDF0` (`OFF_CNETDATA_POST_PLAYER_LEAVE`): `CNetData::OnPostPlayerLeave`.

## Findings

- The latest diagnostics show `NetProviderAddGame` succeeds:
  - `result=1` and later `result=2`
  - `mismatch=0`
  - `too_many=0`
  - `info_slots=3`
- Therefore the current lobby kick is not caused by a failed LAN `GAMEINFO` registration.
- `LEAVEREQ reason=7` currently originates from `NetProviderLeave caller=Game.dll+0x650217`.
- `0x650217` is only the return site inside wrapper `sub_6F6501F0`, not the real caller.
- Next level down showed `NetProviderLeaveRequest caller=Game.dll+0x54C85A reason=7`.
- `0x54C85A` is the return site inside `sub_6F54C7E0`, also not the root caller.
- Next level up showed `CNetDataLeaveRequest caller=Game.dll+0x5C3249 reason=7 session=0`.
- `0x5C3249` is the failure branch in `sub_6F5C3180` / `CNetGlueGameSetup` setup validation:
  it calls `sub_6F54C7E0(7, 0, *(this + 44))` if the selected game setup blob cannot be validated/applied.
- After suppressing only `Game.dll+0x5C3249`, the client stays in lobby and `-hotstart` sends
  `SLOTINFO`, `COUNTDOWN_START`, `COUNTDOWN_END`; then it self-leaves from
  `CNetDataLeaveRequest caller=Game.dll+0x5C40D5 reason=7`.
- `0x5C40D5` is the failure branch in `sub_6F5C4030`: it calls `sub_6F5C37A0(mode=6)`,
  and if that returns `0`, it leaves with reason `7` before running the loading-start branch.
- On the 03:51 run the call was actually `sub_6F5C37A0(mode=3)`, not `mode=6`:
  `CNetGlueBuildSetupForStart result=0 mode=3 age=6078`, then immediate leave from `0x5C40D5`.
- On the 03:54 run direct forced success made `sub_6F5C4030` take the loading branch, but the
  joining client immediately reset the TCP connection (`10054`) before `GAMELOADED_SELF`.
  That means direct `return 1` is unsafe: the setup builder returned before filling required
  loading structures.
- On the 04:00 run temporarily setting only `CNetData+1552` did not help:
  `setup_gate=0`, real builder returned `0`, then the client left from `0x5C40D5`.
  Disassembly shows `0x54C760` also requires `CNetData+1556 >= 1`.
- On the 04:04 run temporarily setting both gates still did not help:
  `local=0->1 setup_gate=0->1`, but `setup_blob=00000000/00000000/00000000`
  and `sub_6F5C37A0(mode=3)` returned `0`. This means the earlier lobby setup
  validator was only suppressed; it did not initialize the client's internal
  setup blob.
- Decompile shows one known `sub_6F6501F0(7, 0, 0)` path inside `CNetData::OnPostPlayerLeave` (`Game.dll+0x54FDF0`).
- The 03:29 second-client crash was caused by diagnostic hooks cutting instructions:
  - `Game.dll+0x6501F0` must be patched with length `9`, not `7`.
  - `Game.dll+0x54FDF0` must be patched with length `7`, not `5`.

## Next step

- Use the setup diagnostics added on 09 May to find the failed lobby setup predicate:
  - `0x53EFF0`: session setup copy
  - `0x5BE710`: setup slot validation/copy
  - `0x5C02A0`: final setup consistency check
  - `0x5C05E0`: apply setup to `CGameWar3`
  - `0x5C0340`: setup initialization from current game
  - `0x54C760`: current setup blob copy during hotstart
- These deep setup diagnostics crashed normal lobby creation when installed at process
  startup, so `HOTJOIN_ENABLE_SETUP_TRACE` is disabled by default. Re-enable only in a
  narrowed test window after the lobby path is isolated.
- 04:25 run returned to the same stop: after `COUNTDOWN_END`, `sub_6F5C37A0(mode=3)`
  returned `0`, then `CNetDataLeaveRequest caller=Game.dll+0x5C40D5 reason=7`.
  The experiment that patched the `0x5C3249` jump (`E9 -> NOPs`) did not create the
  internal setup blob: hotstart still logged `setup_blob=00000000/00000000/00000000`.
  It is disabled by default (`HOTJOIN_ENABLE_SETUP_FAIL_FALLTHROUGH=0`).
- Current deployed diagnostic logs a safe `setup-validation snapshot` at
  `Game.dll+0x5C3249` without installing the risky deep setup hooks. It then writes a
  synthetic internal session setup blob into `CNetData + session*0x304 + 0x13c` and
  logs a second snapshot. The important fields are `session_state`, `copy_session_ok`,
  `rough_validate_ok`, `raw_b31`, `raw_b54`, and `raw_b8a`.
- 04:33 run: snapshot confirms `0x53EFF0`/session copy would pass
  (`session_state=1`, `copy_session_ok=1`), but the setup payload itself is not a
  valid game setup (`rough_validate_ok=0`, `raw_b31=3`, `raw_b8a=0`). The copied
  bytes look like ASCII lobby/game info (`d0=0x4A746F48`, `slots=0x74736554`),
  not the slot setup object expected by `0x5BE710`. Hotstart then still fails at
  `0x5C40D5` with empty `current_blob=00000000/00000000/00000000`.
- 14:55 build installs the synthetic setup when `Game.dll+0x5C3249` tries to leave.
  Expected next-test log:
  - `StormHook: observed MAPCHECK path='...'`
  - `StormHook: synthetic setup installed ...`
  - second `setup-validation snapshot` should move to `rough_validate_ok=1`,
    `raw_b31=1`, and non-zero `raw_b54`/`raw_b8a`.
  If hotstart still leaves at `0x5C40D5`, the next target is the current setup copy
  path (`0x54C760`/`sub_6F5C37A0`) with this now-valid session setup.
- 15:15 run showed the 14:55 build did not actually write the blob:
  `synthetic setup write failed session=0`. Root cause was using the short code-patch
  helper, which rejects writes longer than 32 bytes; the setup blob is `0xB8` bytes.
  15:17 build uses a separate data-memory writer for the synthetic setup block.
- 15:19 run wrote the session setup, but hotstart still had
  `setup_blob=00000000/00000000/00000000` and failed at `0x5C40D5`. This confirms the
  write at `0x5C3249` is after the normal lobby setup success path; suppressing the
  leave does not populate current setup. 15:22 build also writes the same synthetic
  source setup to `CNetData+0x960` and sets `CNetData+0x614` so
  `CNetGlueBuildSetupForStart` can copy current setup during hotstart.
- 15:25 run had `current_ok=1` and hotstart saw
  `setup_blob=00000001/00000003/<slots_ptr>`, but `CNetGlueBuildSetupForStart`
  still returned `0`. 15:31 build arms hotstart-only setup trace after the lobby
  validation failure: `CopySessionSetup`, `CopyCurrentSetup`, `CopyValidateSetup`,
  `ValidateSlotLayout`, and `ApplyStartSetup`.
- 15:36 run reset/crashed during lobby entry immediately after the hotstart-only setup
  trace hooks were armed. Keep those hooks compiled but disabled by default with
  `HOTJOIN_ENABLE_HOTSTART_SETUP_TRACE=0`; they patch too close to the normal setup
  path for a deployed test build.
- `CNetData+0x960` is the current-setup wrapper, not the source setup blob. The source
  setup copied by `sub_6F54BB00` starts at wrapper `+0x0c`, and wrapper dword `+0x08`
  must stay zero because `sub_6F5C37A0` rejects non-zero `v78`. The next test build
  writes `00000001/00000000/00000000` at `CNetData+0x960` and the `0xB8` synthetic
  setup at `CNetData+0x96c`.
- 15:49 run reached the next gate cleanly: wrapper was correct
  (`current_blob=00000001/00000000/00000000`), but `sub_6F5C37A0(mode=3)` still
  returned `0` and the client left via `0x5C40D5`. Disassembly of `0x5C0830`
  (`ApplyStartSetup`) shows its only early `return 0` is a count mismatch between
  the generated setup and accepted setup. The next build installs only the narrow
  `ApplyStartSetup` hook and, on the guarded hotstart path after suppressed
  `0x5C3249`, adopts the accepted setup's slot pointer/count/layout/player count
  into the generated setup before the check.
- 16:20 run confirmed adopting setup fields is still not enough:
  `CNetGlueApplyStartSetup result=0` after `adopted=1`, then immediate
  `CNetDataLeaveRequest caller=Game.dll+0x5C40D5 reason=7`. The likely mismatch is
  now between accepted setup and live `CGameWar3` player state. 16:27 build primes
  live human players from accepted setup right before the real
  `CNetGlueApplyStartSetup` call on the guarded hotstart path. Expected next-test
  markers:
  - `StormHook: live game player primed phase=apply_start pid=2 ...`
  - `StormHook: CNetGlueApplyStartSetup ... primed_players=... result=1`
- 16:47 run: human priming worked (`pid=1`, `pid=2`) but result stayed `0`.
  The missed piece is probably the occupied computer slot: `ApplyStartSetup` compares
  against 3 setup slots, while live priming only made 2 live players countable.
  16:51 build primes all occupied slots, including computer slots using `slot.color`
  as the CGameWar3 player index, and logs the exact internal computed counts via
  `0x5C0780` before the real apply call:
  - `live_players`
  - `live_slots`
  - `live_list`
- 19:37 run: all three occupied slots were primed (`pid=1`, `pid=2`, computer
  at index 11), then the second client reset the socket with `10054` before the
  `CNetGlueApplyStartSetup` result log. The crash happened before/inside the
  diagnostic `0x5C0780` call, so 19:40 build removes that reentrant call. It keeps
  all-slot priming, adds a passive approximate count reader, and logs a
  `CNetGlueApplyStartSetup pre-real ...` marker before calling the real function.
- If the failure is in `0x5C3180`, fix that path so it reaches the normal success branch
  and creates the internal setup blob. Avoid direct `sub_6F5C37A0 return 1`; that path
  enters loading with missing structures and can crash/reset the socket.
- 02:50 run with no pre-keepalive turns still reset after `GAMELOADED_SELF` and
  `ACTIVE`, before the client sent any `OUTGOING_KEEPALIVE`.
- 03:02 direct setup-source experiment was worse: it made the early synthetic
  `setup-validation snapshot` pass (`rough_validate_ok=1`), but the later
  `CNetGlueApplyStartSetup` accepted setup became broken (`f34` stack-like,
  `b54=0`, `b8a=0`) and the loading screen lost map/player details. Reverted.
  The encoded blob at setup `+0x30` is needed by the hotstart copy/decode path.
