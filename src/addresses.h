#pragma once
// game.dll 1.26a (base 0x6F000000) addresses and offsets

#define GAMEDLL_BASE            0x6F000000

// JASS VM
#define OFF_BIND_NATIVE         0x455110   // void BindNative(funcPtr, name, prototype)
#define OFF_JASS_ENV             0xADA848   // JASS environment pointer
#define OFF_VM_RUN_FUNCTION     0x45F8B0   // RunFunction(vm, name, ...)
#define OFF_VM_RUN_CODE         0x45E9D0   // RunCode(vm, opcode, ...)
#define OFF_GET_TLS             0x4C34C0   // GetThreadLocalStorage
#define OFF_GET_TLS_SLOT        0x4C34D0   // GetThreadLocalStorage(index)
#define OFF_STRING_TO_INDEX     0x3BAA20   // StringToJassStringIndex
#define OFF_INDEX_TO_STRING     0x4C4630   // JassStringHandleToString

// Game state
#define OFF_GAME_STATE          0xAB65F4   // game state pointer
#define OFF_GAME_STARTED        0xACF678   // 1 = in game, 0 = not
#define OFF_PLAYER_COUNT        0xACF660   // number of joined players
#define OFF_TEMPEST_THREAD      0xAB7788   // handle table root

// Multiplayer-capable SaveGame/LoadGame core (from game126.c RE)
// sub_6F3AF8D0: void __fastcall(const char* path_ecx, int show_ui_edx)
#define OFF_SAVE_GAME_CORE      0x3AF8D0
#define OFF_LOAD_GAME_CORE      0x3AFE90
#define OFF_LOAD_NEW_MAP        0x3B0750   // void __thiscall(void* game_state), prologue=7
#define OFF_NETGLUE_START_SAVED 0x5C1270
#define OFF_NETGLUE_OPEN_W3Z    0x5C24E0   // int __thiscall(const char* rel_path)
#define OFF_NETGLUE_CLOSE_W3Z   0x5BD1C0   // int __cdecl(void)
#define OFF_NETGLUE_POST_W3Z    0x5C0EE0   // void __thiscall(uintptr_t w3z_reader)
#define OFF_W3Z_READER_GLOBAL   0xACCE88   // dword_6FACCE88
// Permanent WC3 1.26a .w3z loader bugfixes (long UTF-8 strings + 8192-element JASS arrays)
#define OFF_W3Z_READ_STRING     0x309A00   // int __fastcall(int stream, int str_obj), prologue=6
#define OFF_W3Z_STREAM_READ_STR 0x4C2E10   // int __thiscall(int stream, char* dst, uint32_t max_len), prologue=5
#define OFF_W3Z_JASS_ARR_CLAMP  0x45C1D6   // jb +9; mov eax, 0x1FFF -> jbe +9; mov eax, 0x2000

// Deterministic PRNG (from game126.c reverse). GetRandomInt (sub_6F3B3560) ->
// sub_6F011390(dword_6FAB73D8). The PRNG is a heap object (~2424 bytes,
// Storm_401) whose pointer lives at OFF_PRNG_STATE_PTR; its first 8 bytes
// (*(this+0) accumulator, *(this+4) packed rolling indices) mutate every draw.
// sub_6F011390 also reads/writes a 64-dword (256-byte) lookup table at
// OFF_PRNG_TABLE. The combined fingerprint = state(this+0,+4) + table[256].
// There are TWO PRNG state objects, both advanced by sub_6F011390:
//  - dword_6FAB73D8: a PTR to a heap object — used by the JASS GetRandomInt
//    native (sub_6F3B3560). Frozen unless the map calls GetRandomInt.
//  - dword_6FAB58CC: an INLINE 8-byte object (int[2]) — drawn from ~15
//    simulation/AI sites (e.g. sub_6F30FDA0, unit scatter/decision code). THIS
//    is the one that should move during combat / auto-acquire / rab scatter.
// Both share the read-only table dword_6F953650[64].
#define OFF_PRNG_STATE_PTR      0xAB73D8   // dword_6FAB73D8: JASS RNG (ptr) — copy
#define OFF_SIM_PRNG_INLINE     0xAB58CC   // dword_6FAB58CC: SOUND RNG — do NOT copy
#define OFF_PRNG_TABLE          0x953650   // dword_6F953650[64]: LF lookup table
#define OFF_PRNG_ADVANCE        0x011390   // sub_6F011390: advance/draw
#define OFF_GET_RANDOM_INT      0x3B3560   // sub_6F3B3560: JASS GetRandomInt(II)I
#define PRNG_TABLE_BYTES        256        // 64 dwords

// THE real simulation RNG: a 45-slot pool reached via TLS, NOT a fixed global.
// Chain (game126.c sub_6F285320/sub_6F2852D0): tls = sub_6F6D98E0(dwTlsIndex);
// pool_base = *(*(tls[13] + 16) + 12); slot N object = pool_base + 4 + 8*N,
// N=0..44 (seed loop sub_6F2852D0:741408 writes v3=pool_base+4, step +8, x45).
// Auto-acquire tie-break draws slot 33 (sub_6F29FF40:767456); scatter slot 42.
// The whole pool region to snapshot = [pool_base+4 .. +4+360).
#define TLS_SIM_RNG_SLOT        13         // tls[13] holds the game context
#define OFF_TLS_POOL_A          16         // tls[13] + 16
#define OFF_TLS_POOL_B          12         // *(tls[13]+16) + 12 -> pool_base
#define SIM_RNG_POOL_OFFSET     4          // first slot object at pool_base+4
#define SIM_RNG_POOL_SLOTS      45
#define SIM_RNG_POOL_BYTES      360        // 45 * 8

// Object system
#define OFF_GET_UNIT_FROM_HANDLE  0x3BDCB0
#define OFF_GET_TRIGGER_FROM_HANDLE 0x3BDEF0
#define OFF_TRIGGER_EXECUTE     0x448360   // CTriggerWar3::Execute

// CUnit order/target snapshot (from game126.c RE, cross-validated 4 ways:
// NetCmd handler sub_6F2CD4E0, GetUnitCurrentOrder, Issue*OrderById, apply core).
// KEY MODEL: the CUnit does NOT store order/target flat. CUnit+0x19C/+0x1A0 is an
// AgentRef HANDLE-PAIR (id, serial) -> a refcounted COrder object; order id and
// target live INSIDE that COrder. Snapshot must RESOLVE, never copy the pair
// (serial is process-local). Restore must REBUILD via the issue pipeline, never
// poke +412 raw (refcounts/chaining -> crash).
#define OFF_CUNIT_ORDER_REF      0x19C   // AgentRef pair (id @+0x19C, serial @+0x1A0) -> COrder; empty=(id&serial)==-1
#define OFF_CUNIT_QUEUED_ORDER   0x1A8   // AgentRef pair, shift-queued next order
#define OFF_CUNIT_AGENT_INDEX    0x0C    // engine CAgent ref (index @+0x0C, type-key @+0x10)
#define OFF_RESOLVE_ORDER_REF    0x4786B0 // sub_6F4786B0(CUnit+0x19C) -> live COrder*
#define OFF_CORDER_ID            0x24    // COrder: int active order id (FourCC; 852290=none)
#define OFF_CORDER_PARAM         0x28    // COrder: secondary order param
#define OFF_CORDER_TARGET_REF    0x58    // COrder: AgentRef pair (id @+0x58, serial @+0x5C) -> issued target
#define OFF_CORDER_SECONDARY_REF 0x38    // COrder: AgentRef pair (+0x38/+0x3C) secondary/preferred target
#define OFF_CORDER_POINT_X       0x68    // COrder: float target x (point orders)
#define OFF_CORDER_POINT_Y       0x6C    // COrder: float target y
// handle <-> CUnit (portable target identity = JASS handle id, >=0x100000)
#define OFF_CUNIT_TO_HANDLE_ID   0x430C80 // sub_6F430C80(mgr, CUnit, 0) -> handle id
#define OFF_GET_HANDLE_MGR       0x3A8060 // sub_6F3A8060(*(g_gamedll+OFF_GAME_STATE)) -> mgr
// order rebuild/apply pipeline (RESTORE path — same as NetCmd handler + Issue natives)
#define OFF_BUILD_ORDER          0x294D40 // sub_6F294D40(orderId,param,secWidget,tgtWidget,&xy,...) -> COrder
#define OFF_APPLY_ORDER          0x2A4AB0 // sub_6F2A4AB0(CUnit, COrder, 1, 1) — atomic apply

// Global unit list (walk all CUnits in C, no map help). From sub_6F294890
// @756424: head index dword_6FAB4468; next link = *(dword_6FAB4460 + node + 4).
// Each node IS a CUnit ptr: *(node+448)==7 => live unit; *(node+20)=handle id.
#define OFF_UNIT_LIST_HEAD       0xAB4468 // dword_6FAB4468: first unit node
#define OFF_UNIT_LIST_TABLE      0xAB4460 // dword_6FAB4460: base for next-link
#define OFF_CUNIT_NEXT_REL       4        // next = *(TABLE + node + 4)
#define OFF_CUNIT_HANDLE_ID      20       // *(node+20) = unit handle id (0x14)
#define OFF_CUNIT_SERIAL         24       // *(node+24) = unit serial (0x18)
#define OFF_CUNIT_LIVE_FLAG      448      // *(node+448)==7 => live unit (0x1C0)

// LIVE auto-acquire/attack target (the field the order-probe missed). From RE:
// COrder+0x58 holds only the ISSUED-order target (empty during auto-acquire);
// the real current combat target is on the CAbilityAttack ('Aatk') component.
//   CUnit+0x1E8 -> CAbilityAttack* (0 if unit has no attack); +0x6C/+0x70 =
//   active target AgentRef (id=target handle, serial); +0x78/+0x7C = pending.
#define OFF_CUNIT_ATTACK_ABILITY 0x1E8   // CUnit+488 -> CAbilityAttack* ('Aatk')
#define OFF_ATKAB_TARGET_ID      0x6C    // CAbilityAttack: active target AgentRef id
#define OFF_ATKAB_TARGET_SERIAL  0x70    // active target serial
#define OFF_ATKAB_PENDING_ID     0x78    // pending/queued auto-acquire target id
#define OFF_ATKAB_PENDING_SERIAL 0x7C    // pending serial
// handle-table root for self-resolving AgentRefs (mirror sub_6F03FA30):
//   table ptr = *(g_gamedll+OFF_TEMPEST_THREAD 0xAB7788); slot = base+8*id;
//   slot[0]==-2 live, slot[1]=obj; validate *(obj+0x18)==serial.
#define OFF_HANDLE_TABLE_ROOT    0xAB7788 // == OFF_TEMPEST_THREAD (handle table root)

// Engine natives / save-load research
#define OFF_NATIVE_SAVEGAME     0x3BBEE0   // JASS SaveGame(S) wrapper
#define OFF_NATIVE_PAUSEGAME    0x3BC4D0   // JASS PauseGame(B) wrapper
#define OFF_SAVELOAD_MODE_TAG   0x53E640   // returns current 4-byte mode tag, or 'NONE'
#define OFF_SAVELOAD_ALLOWED    0x3B28C0   // returns 1 if save/load native path is allowed
#define OFF_SAVELOAD_PRED_A     0x53E670   // predicate used by OFF_SAVELOAD_ALLOWED
#define OFF_SAVELOAD_PRED_B     0x53F160   // predicate used by OFF_SAVELOAD_ALLOWED
#define OFF_SAVE_UI_SIDE_EFFECT 0x333950   // unsafe: can trigger/stick "Saving game" UI

// UI
#define OFF_GAMEUI_GETINSTANCE  0x300710
#define OFF_DISPLAY_CHAT        0x2FB480

// Win32 IAT in game.dll
#define OFF_IAT_GETMODULEHANDLE 0x86D1D0
#define OFF_IAT_GETPROCADDRESS  0x86D280
#define OFF_IAT_VIRTUALALLOC    0x86D0F4

// NetRouter internals, WC3 1.26a. These are from DracoL1ch's public
// WC3Memory/game126.c decompile and are used only for the hotjoin action bridge.
#define OFF_NET_ROUTER_LIST     0xACFF34   // dword_6FACFF34, linked list of NetRouter::Game
#define OFF_NET_ROUTER_FLUSH    0x670780   // builds/sends queued NetRouter::Turns
#define OFF_NET_CLIENT_TURN     0x671000   // handles OUTGOING_ACTION payload -> NetRouter::Turns
#define OFF_NET_CLIENT_LIST     0xACFFA4   // dword_6FACFFA4, linked list of NetClient::Game
#define OFF_NET_CLIENT_INCOMING_ACTION 0x67E3D0 // validates INCOMING_ACTION -> EngineNet
#define OFF_ENGINE_NET_ACTION   0x65AEF0   // EngineNet feed used by NetClient incoming turns
#define OFF_NETCMD_UNIT_ORDER   0x2CD4E0   // action 0x12 handler
#define OFF_NETCMD_UNIT_SELECT  0x2CEC70   // action 0x16 handler
#define OFF_CNETDATA_MAP_PLAYER 0x54E7E0   // CNetData::CNetSession player id -> command player
#define OFF_CNETDATA_ADD_PLAYER 0x551A80   // CNetData::CNetSession add official player
#define OFF_CNETDATA_SET_PLAYER_ID 0x5491D0 // converts pending 0x80|id mapping to command player
#define OFF_CNETDATA_UNPACK_TURNS 0x550730 // CNetData turn block unpack/dispatch
#define OFF_ENGINE_NET_ADD_PLAYER 0x65B7C0 // EngineNet player-added event
#define OFF_ENGINE_NET_LATE_PLAYER 0x65B9E0 // EngineNet live-game player-added event
#define OFF_NET_PROVIDER_ADD_GAME 0x65C900 // NetProvider game registration used by LAN join result
#define OFF_NET_PROVIDER_LEAVE 0x65D670 // NetProvider leave wrapper, feeds NetClientLeave
#define OFF_NET_PROVIDER_LEAVE_REQUEST 0x6501F0 // high-level leave request wrapper
#define OFF_CNETDATA_LEAVE_REQUEST 0x54C7E0 // CNetData local/session leave request
#define OFF_CNETGLUE_GAMESETUP_JOIN_FAIL_RET 0x5C3249 // setup validator calls CNetDataLeaveRequest(7,0,session)
#define OFF_CNETGLUE_BUILD_SETUP_FOR_START 0x5C37A0 // builds/applies setup before loading transition
#define OFF_CNETDATA_COPY_SESSION_SETUP 0x53EFF0 // CNetData session setup -> temporary setup object
#define OFF_CNETDATA_COPY_CURRENT_SETUP 0x54C760 // CNetData current setup blob -> temporary setup object
#define OFF_CNETGLUE_COPY_VALIDATE_SETUP 0x5BE710 // validates/copies setup slot info
#define OFF_CNETGLUE_VALIDATE_SLOT_LAYOUT 0x5BE740 // validates decoded setup slot layout
#define OFF_CNETGLUE_FINAL_SETUP_CHECK 0x5C02A0 // final CNetGlue setup consistency check
#define OFF_CNETGLUE_APPLY_SETUP_TO_GAME 0x5C05E0 // applies accepted setup to CGameWar3
#define OFF_CNETGLUE_APPLY_START_SETUP 0x5C0830 // applies start setup during loading transition
#define OFF_CNETGLUE_INIT_SETUP_FROM_GAME 0x5C0340 // initializes setup candidate before validation
#define OFF_CNETDATA_POST_PLAYER_LEAVE 0x54FDF0 // CNetData::OnPostPlayerLeave
#define OFF_NET_SEND_LEAVEREQ  0x677970   // builds/sends W3GS_LEAVEREQ
#define OFF_NET_CLIENT_LEAVE   0x680BE0   // Net client leave/disconnect path
#define OFF_NET_CONNECTION_SEND 0x6DAE20   // Net connection send used by NetRouter::Game
#define OFF_OSNET_TCP_SEND      0x6DF040   // OsNet TCP send wrapper before wsock32!send
#define OFF_STORM_ALLOC         0x6EB5B2   // Storm_401
#define OFF_NET_LOCK            0xACFF90   // dword_6FACFF90, NetClient global lock
#define OFF_NET_LOCK_ENTER      0x6D9820
#define OFF_NET_LOCK_LEAVE      0x6D8950
#define OFF_NET_PLAYER_TABLE    0xACFFAC   // stru_6FACFFAC
#define OFF_NET_PLAYER_CTOR     0x66F4F0   // Net::NetPlayer ctor
#define OFF_NET_PLAYER_TABLE_ADD 0x679E20  // registers NetPlayer instance id
#define OFF_NET_CLIENT_SET_STATE 0x67A960
#define OFF_NET_CLIENT_EVENT_CREATE 0x67C4A0
#define OFF_NET_CLIENT_MAYBE_HANDOFF 0x681770
#define OFF_GAME_ASSIGN_TEAM    0x3A82B0   // CGameWar3::SetPlayerTeam(playerIndex -> team list)
#define OFF_PLAYER_REFRESH      0x416700   // refresh CPlayerWar3 after controller changes

// Network - W3GS packet IDs
#define W3GS_HEADER             0xF7
#define W3GS_PING_FROM_HOST     0x01
#define W3GS_SLOTINFOJOIN       0x04
#define W3GS_REJECTJOIN         0x05
#define W3GS_PLAYERINFO         0x06
#define W3GS_PLAYERLEFT         0x07
#define W3GS_PLAYERLOADED       0x08
#define W3GS_SLOTINFO           0x09
#define W3GS_COUNTDOWN_START    0x0A
#define W3GS_COUNTDOWN_END      0x0B
#define W3GS_INCOMING_ACTION    0x0C
#define W3GS_CHAT_FROM_HOST     0x0F
#define W3GS_REQJOIN            0x1E
#define W3GS_LEAVEREQ           0x21
#define W3GS_GAMELOADED_SELF    0x23
#define W3GS_OUTGOING_ACTION    0x26
#define W3GS_OUTGOING_KEEPALIVE 0x27
#define W3GS_CHAT_TO_HOST       0x28
#define W3GS_SEARCHGAME         0x2F
#define W3GS_GAMEINFO           0x30
#define W3GS_CREATEGAME         0x31
#define W3GS_REFRESHGAME        0x32
#define W3GS_MAPCHECK           0x3D
#define W3GS_STARTDOWNLOAD      0x3F
#define W3GS_MAPSIZE            0x42
#define W3GS_MAPPART            0x43
#define W3GS_MAPPARTOK          0x44
#define W3GS_MAPPARTNOTOK       0x45
#define W3GS_PONG_TO_HOST       0x46
#define W3GS_INCOMING_ACTION2   0x48

// Slot structure constants
#define MAX_PLAYER_SLOTS        12
#define MAX_TOTAL_SLOTS         24
