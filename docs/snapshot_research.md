# HotJoin snapshot/save research

Warcraft III 1.26a, `game.dll` base `0x6F000000`.

Goal: find an engine-supported way to pause an already running game, snapshot current state, transfer/apply it to a newly connected client, then resume lockstep and raise a map-facing hotjoin event.

## Current direction

The best first path is to reuse Warcraft III's own save/load machinery instead of serializing all units/items/timers/destructables manually. JASS state alone is not enough for hotjoin: the new client must receive the engine state that the current players already have.

Working hypothesis:

1. Host pauses the game.
2. Host creates a temporary save/snapshot through internal `SaveGame`/`.w3z` path.
3. DLL transfers that snapshot to the joining client.
4. Joining client loads/initializes from snapshot or equivalent internal structures.
5. Host admits the new player into live lockstep.
6. DLL fires JASS event for map logic: spawn/load hero/etc.

## Useful strings and xrefs

String references found by scanning absolute VA immediates in `game.dll`.

| String | String VA | Xrefs |
| --- | ---: | --- |
| `SaveGame` | `0x6F946ED0` | `0x6F3D7393`, `0x6F720D5B` |
| `LoadGame` | `0x6F946EDC` | `0x6F3D737F`, `0x6F720D47` |
| `ReloadGame` | `0x6F946EE8` | `0x6F3D736B`, `0x6F720D33` |
| `CopySaveGame` | `0x6F946E88` | `0x6F3D73CF`, `0x6F720D97` |
| `SaveGameExists` | `0x6F946E78` | `0x6F3D73E3`, `0x6F720DAB` |
| `SaveGameCache` | `0x6F946B38` | `0x6F3D7627`, `0x6F720FEF` |
| `.w3z` | `0x6F93AA44` | `0x6F338175`, `0x6F352182`, `0x6F3A4CED`, `0x6F3A6B2C`, `0x6F56CBAB` |
| `%s%s.w3z` | `0x6F93CC60` | `0x6F3458FD` |
| `PauseGame` | `0x6F93D824` | `0x6F34EEB2`, `0x6F34FE8F`, `0x6F3738B6`, `0x6F3D82E3`, `0x6F721CAB` |

The duplicate registration block near `0x6F72....` appears to bind many natives to a common dispatcher (`0x6F71D9D0`). The direct registration block around `0x6F3D....` is more useful because it exposes the native function pointers.

## Native binding candidates

All are registered through known `BindNative` at `game.dll+0x455110` (`0x6F455110`), convention `ECX=func_ptr`, `EDX=name`, stack=`prototype`.

| JASS native | Prototype | Native wrapper VA | Notes |
| --- | --- | ---: | --- |
| `ReloadGame` | `()V` | `0x6F3BBBE0` | Calls `0x6F3A6AA0(0,0,0,0)` when game allows it. |
| `LoadGame` | `(SB)V` | `0x6F3BBE60` | Converts JASS string through `JassIndexToString`, builds save path through `0x6F3BBC70`, then passes the path into the game context through `0x6F3A4C70`/related load flow. |
| `SaveGame` | `(S)V` | `0x6F3BBEE0` | Converts JASS string, builds `.w3z` path via `0x6F3BBC70`, creates/initializes save object via `0x6F3AF8D0` + `0x6F3A1680`, then calls method `0x6F443D10` on that object. |
| `CopySaveGame` | `(SS)B` | `0x6F3BC180` | Builds two save paths, likely file-level save copy helper. |
| `SaveGameExists` | `(S)B` | `0x6F3BC100` | Builds save path and checks existence. |
| `PauseGame` | `(B)V` | `0x6F3BC4D0` | Uses local player/current game object and calls `0x6F2FA7E0`; probably emits the normal pause command. For now JASS `PauseGame(true/false)` may be safer than direct call. |

## Internal helpers seen so far

| VA | Current label | Observed behavior |
| ---: | --- | --- |
| `0x6F3BBC70` | build save path | Takes a save name/path plus flags and returns normalized path, appends/recognizes `.w3z`. |
| `0x6F3A4C70` | load/open save flow | Checks `.w3z`, fills fields around global save/game object offsets `+0x324`, `+0x32C`, `+0x330`, then continues into load flow. |
| `0x6F3A6AA0` | reload/load selected save flow | Handles `.w3z`, sets fields around `+0x320/+0x324/+0x328`, may drive UI or command layer depending flags. |
| `0x6F3B28C0` | save/load allowed check | Returns `1` only when `0x6F53E670()==0` and `0x6F53F160()==0`. Need identify both predicates, but this is the gate used by `SaveGame`, `LoadGame`, `CopySaveGame`, etc. |
| `0x6F3AF8D0` | save object/path setup | Early exits if `0x6F53F160()!=0`; if second arg is nonzero also calls `0x6F333950`. Used by `SaveGame` before marking save object active. |
| `0x6F333950` | unsafe UI-side-effect function | Not a pure predicate. Calling it from `DebugCanSave` can trigger/stick the "Saving game" UI. Do not call from diagnostics. |
| `0x6F443D10` | save object method | Very small method: `mov [ecx+0x78], 1; ret`. Called after save object lookup; likely marks object/action active rather than writing the file directly. |
| `0x6FAB65F4` | global game/save context pointer | Used by save/load wrappers and many game natives. |
| `0x6FAB6608` | command/data context pointer | Used inside `0x6F3A49E0` when enqueueing constructed save/load data. |

## Next experiments

1. Done: added controlled debug natives:
   - `HotJoin_DebugCanSave() -> integer`
   - `HotJoin_DebugPause(boolean)`
   - `HotJoin_DebugSaveSnapshot(string) -> boolean`
   - `HotJoin_DebugSaveSnapshotBypass(string) -> boolean` (disabled after crash)
2. Run the map-side probe from `test/custom_script.j` and inspect `hotjoin.log`.
3. Verify whether host can create a `.w3z` during active multiplayer after `PauseGame(true)`.
4. If `.w3z` is created, inspect file path, size, and whether another Warcraft instance can load/consume it without UI.
5. Only after save path is proven, wire it into hotjoin flow. The fake lobby/slot selection should wait until we know how snapshot handoff works.

## Risks

- The normal `SaveGame` path may be disabled or host-only in multiplayer. The wrapper checks `0x6F3B28C0`; we need to identify what condition this is.
- `.w3z` loading may restart the whole session instead of attaching a new client. If so, the save machinery is still useful as a serializer, but applying it into a live process will need deeper hooks.
- `PauseGame` is probably available through JASS already, so direct engine pause hooks are lower priority than save/load proof.

## Runtime finding

In a live LAN game, `HotJoin_DebugCanSave()` logged:

```text
mode='NPCT'/0x5443504E saveload_allowed=0 predA=1 predB=0
```

The text is little-endian, so `NPCT` means current mode tag `TCPN`. `0x6F53E670` returns `1` for mode tags other than `LOOP` and `NONE`; therefore the normal `SaveGame(S)` wrapper refuses to continue in network mode.

`HotJoin_DebugPause(true)` direct wrapper call was unsafe and left the game in a stuck "Saving game" UI state. It is now a no-op. Use regular JASS `PauseGame` only if pause behavior needs testing.

`0x6F333950` also turned out to be unsafe; it can trigger the same "Saving game" UI. It has been removed from `HotJoin_DebugCanSave()`.

`HotJoin_DebugSaveSnapshotBypass("hotjoin_tmp")` was tested from chat and crashed before it emitted its own log line. The likely failure point is entering the wrapper/string/path/save setup in a context the engine does not support for `TCPN`. This route is now disabled; do not use the normal `SaveGame(S)` wrapper bypass in live network mode.

Next direction should avoid the UI/JASS wrapper entirely: instrument lower-level file/archive writes or find the actual serializer call chain that can be driven without switching the normal save UI state.
