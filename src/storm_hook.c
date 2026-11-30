#include "storm_hook.h"
#include "addresses.h"
#include "broadcast.h"
#include "hotjoin.h"
#include "inject.h"
#include "game_net.h"
#include "diagnostics.h"
#include "storm.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <tlhelp32.h>

extern void HotJoin_Log(const char* fmt, ...);

#if defined(__GNUC__)
#define HOTJOIN_RETURN_ADDRESS() __builtin_return_address(0)
#elif defined(_MSC_VER)
#include <intrin.h>
#define HOTJOIN_RETURN_ADDRESS() _ReturnAddress()
#else
#define HOTJOIN_RETURN_ADDRESS() NULL
#endif

/*
 * Deep setup tracing hooks are useful only for a short debugging run. They
 * patch hot CNetGlue setup constructors used by normal lobby creation, so keep
 * them disabled in the deployed mix unless we explicitly isolate a safe window.
 */
#define HOTJOIN_ENABLE_SETUP_TRACE 0
#define HOTJOIN_ENABLE_SETUP_FAIL_FALLTHROUGH 0
#define HOTJOIN_ENABLE_SYNTHETIC_SETUP 1
#define HOTJOIN_ENABLE_SYNTHETIC_CURRENT_SETUP 1
#define HOTJOIN_ENABLE_HOTSTART_SETUP_TRACE 0
#define HOTJOIN_ENABLE_APPLY_START_TRACE 1
#define HOTJOIN_ENABLE_APPLY_START_ADOPT_ACCEPTED 1
#define HOTJOIN_ENABLE_APPLY_START_COMPUTE_TRACE 1

static SNetSendTurn_t Real_SendTurn = NULL;
static SNetReceiveTurns_t Real_ReceiveTurns = NULL;
static SNetSendMessage_t Real_SendMessage = NULL;
static SNetReceiveMessage_t Real_ReceiveMessage = NULL;
typedef int (__fastcall *NetConnectionSend_t)(int conn, int data, int len);
static NetConnectionSend_t Real_NetConnectionSend = NULL;
typedef int (__thiscall *NetProviderAddGame_t)(void* self,
                                               int a2,
                                               int a3,
                                               int a4,
                                               int a5,
                                               LPCRITICAL_SECTION lp,
                                               int a7,
                                               int a8,
                                               int a9,
                                               int a10,
                                               int a11,
                                               int a12,
                                               int a13);
static NetProviderAddGame_t Real_NetProviderAddGame = NULL;
typedef void (__thiscall *NetProviderLeave_t)(void* self,
                                              int reason,
                                              char notify,
                                              int aux);
static NetProviderLeave_t Real_NetProviderLeave = NULL;
typedef int (__fastcall *NetProviderLeaveRequest_t)(int reason,
                                                    int aux1,
                                                    int aux2);
static NetProviderLeaveRequest_t Real_NetProviderLeaveRequest = NULL;
typedef int (__fastcall *CNetDataLeaveRequest_t)(int reason,
                                                 int notify,
                                                 int session);
static CNetDataLeaveRequest_t Real_CNetDataLeaveRequest = NULL;
typedef int (__stdcall *CNetGlueBuildSetupForStart_t)(int mode);
static CNetGlueBuildSetupForStart_t Real_CNetGlueBuildSetupForStart = NULL;
typedef int (__fastcall *CNetDataCopySessionSetup_t)(void* setup, int session);
static CNetDataCopySessionSetup_t Real_CNetDataCopySessionSetup = NULL;
typedef int (__thiscall *CNetDataCopyCurrentSetup_t)(void* setup);
static CNetDataCopyCurrentSetup_t Real_CNetDataCopyCurrentSetup = NULL;
typedef int (__fastcall *CNetGlueCopyValidateSetup_t)(void* dst, void* src);
static CNetGlueCopyValidateSetup_t Real_CNetGlueCopyValidateSetup = NULL;
typedef int (__fastcall *CNetGlueValidateSlotLayout_t)(void* setup, void* desc);
static CNetGlueValidateSlotLayout_t Real_CNetGlueValidateSlotLayout = NULL;
typedef int (__thiscall *CNetGlueSetupThiscall_t)(void* setup);
static CNetGlueSetupThiscall_t Real_CNetGlueFinalSetupCheck = NULL;
static CNetGlueSetupThiscall_t Real_CNetGlueApplySetupToGame = NULL;
static CNetGlueSetupThiscall_t Real_CNetGlueInitSetupFromGame = NULL;
typedef int (__fastcall *CNetGlueApplyStartSetup_t)(void* setup,
                                                   void* unused_edx,
                                                   int mode,
                                                   int accepted_setup);
static CNetGlueApplyStartSetup_t Real_CNetGlueApplyStartSetup = NULL;
typedef int (__thiscall *CNetDataPostPlayerLeave_t)(void* event);
static CNetDataPostPlayerLeave_t Real_CNetDataPostPlayerLeave = NULL;
typedef void (__fastcall *NetSendLeaveReq_t)(int conn, int* leave_reason);
static NetSendLeaveReq_t Real_NetSendLeaveReq = NULL;
typedef int (__thiscall *NetClientLeave_t)(void* self,
                                           int a2,
                                           DWORD reason,
                                           int a4,
                                           int a5,
                                           int a6);
static NetClientLeave_t Real_NetClientLeave = NULL;
typedef void (__thiscall *OsNetTcpSend_t)(void* conn, char* buf, int len);
static OsNetTcpSend_t Real_OsNetTcpSend = NULL;
typedef void (__stdcall *NetClientIncomingAction_t)(int net_player,
                                                   void* payload,
                                                   size_t payload_len,
                                                   int in_game_stream,
                                                   char packet_id);
typedef void* (__thiscall *EngineNetAction_t)(void* engine_net,
                                             int is_incoming_action,
                                             int interval_ms,
                                             void* action_blocks,
                                             size_t action_blocks_len);
typedef int (__thiscall *NetCommandThiscall_t)(void* command);
typedef char (__thiscall *CNetDataMapPlayer_t)(void* registry,
                                               unsigned char player_id);
typedef int (__thiscall *CNetDataAddPlayer_t)(void* registry,
                                              unsigned char player_id,
                                              int official_player);
typedef int (__thiscall *CNetDataSetPlayerId_t)(void* registry,
                                                char pending_player,
                                                unsigned char command_player);
typedef int (__thiscall *CNetDataUnpackTurns_t)(void* cnetdata,
                                               void* data_store,
                                               int session);
typedef int* (__thiscall *GameAssignTeam_t)(uintptr_t game_state,
                                            int team,
                                            int player_index);
typedef int (__thiscall *PlayerRefresh_t)(uintptr_t player);
typedef int (__thiscall *W3zStreamReadStr_t)(int stream, char* dst, uint32_t max_len);
typedef void (__thiscall *LoadNewMap_t)(void* game_state);
static NetClientIncomingAction_t Real_NetClientIncomingAction = NULL;
static EngineNetAction_t Real_EngineNetAction = NULL;
static NetCommandThiscall_t Real_NetCommandUnitOrder = NULL;
static NetCommandThiscall_t Real_NetCommandUnitSelect = NULL;
static CNetDataUnpackTurns_t Real_CNetDataUnpackTurns = NULL;
static W3zStreamReadStr_t Real_W3zStreamReadStr = NULL;
static LoadNewMap_t Real_LoadNewMap = NULL;

typedef struct {
    HMODULE module;
    void* original;
    void* hook;
    const char* name;
} StormHookRecord;

static StormHookRecord g_hooks[8];
static int g_hook_count = 0;
static DWORD g_seen_sendturn = 0;
static DWORD g_seen_receiveturns = 0;
static DWORD g_mirrored_sendturn = 0;
static DWORD g_last_log_tick = 0;
static DWORD g_suppressed_logs = 0;
static uint8_t g_receive_buffers[16][HOTJOIN_CLIENT_TURN_MAX_BYTES];
static DWORD g_seen_sendmessage = 0;
static DWORD g_seen_receivemessage = 0;
static DWORD g_last_message_log_tick = 0;
static DWORD g_suppressed_message_logs = 0;
static volatile int g_last_net_connection = 0;
static CRITICAL_SECTION g_net_connection_lock;
static BOOL g_net_connection_lock_initialized = FALSE;
static CRITICAL_SECTION g_setup_lock;
static BOOL g_setup_lock_initialized = FALSE;
static DWORD g_seen_net_connection_send = 0;
static DWORD g_last_net_connection_log_tick = 0;
static DWORD g_suppressed_net_connection_logs = 0;
static DWORD g_seen_netclient_incoming = 0;
static DWORD g_seen_engine_action = 0;
static DWORD g_seen_unit_order_action = 0;
static DWORD g_seen_unit_select_action = 0;
static DWORD g_seen_cnetdata_unpack = 0;
static DWORD g_credit_clamp_logged = 0;
static DWORD g_seen_net_provider_add_game = 0;
static DWORD g_suppressed_setup_validation_tick = 0;
static BOOL g_setup_join_fail_continue_patched = FALSE;
static uint8_t g_setup_join_fail_continue_original[5] = {0};
static BOOL g_w3z_jass_array_8192_patched = FALSE;
static uint8_t g_w3z_jass_array_8192_original[5] = {0};
static char g_observed_map_path[260] = "";
static BOOL g_observed_map_path_valid = FALSE;
static SlotData g_synthetic_setup_slots[MAX_TOTAL_SLOTS];
static uintptr_t g_primed_live_game_state = 0;
static uint32_t g_primed_live_player_mask = 0;

static void StormHook_InstallHotstartSetupTrace(void);

static const char* StormHook_BaseName(const char* path) {
    const char* slash;
    const char* fslash;
    const char* base = path;

    if (!path) return "?";

    slash = strrchr(path, '\\');
    fslash = strrchr(path, '/');
    if (slash && slash + 1 > base) base = slash + 1;
    if (fslash && fslash + 1 > base) base = fslash + 1;
    return base;
}

static void StormHook_FormatCaller(void* caller, char* out, size_t out_size) {
    MEMORY_BASIC_INFORMATION mbi;

    if (!out || out_size == 0) return;

    if (!caller) {
        snprintf(out, out_size, "unknown");
        return;
    }

    if (VirtualQuery(caller, &mbi, sizeof(mbi)) != 0 && mbi.AllocationBase) {
        HMODULE module = (HMODULE)mbi.AllocationBase;
        char path[MAX_PATH];

        if (GetModuleFileNameA(module, path, sizeof(path)) > 0) {
            path[sizeof(path) - 1] = '\0';
            snprintf(out, out_size, "%s+0x%lX",
                     StormHook_BaseName(path),
                     (unsigned long)((uintptr_t)caller - (uintptr_t)module));
            return;
        }
    }

    snprintf(out, out_size, "0x%08lX", (unsigned long)(uintptr_t)caller);
}

typedef struct {
    void* target;
    void* hook;
    void* trampoline;
    uint8_t original[16];
    uint8_t patch_len;
    const char* name;
    BOOL installed;
} StormInlineHook;

static StormInlineHook g_send_inline = {0};
static StormInlineHook g_receive_inline = {0};
static StormInlineHook g_send_message_inline = {0};
static StormInlineHook g_receive_message_inline = {0};
static StormInlineHook g_net_connection_send_inline = {0};
static StormInlineHook g_net_provider_add_game_inline = {0};
static StormInlineHook g_net_provider_leave_inline = {0};
static StormInlineHook g_net_provider_leave_request_inline = {0};
static StormInlineHook g_cnetdata_leave_request_inline = {0};
static StormInlineHook g_cnetglue_build_setup_for_start_inline = {0};
static StormInlineHook g_cnetdata_copy_session_setup_inline = {0};
static StormInlineHook g_cnetdata_copy_current_setup_inline = {0};
static StormInlineHook g_cnetglue_copy_validate_setup_inline = {0};
static StormInlineHook g_cnetglue_validate_slot_layout_inline = {0};
static StormInlineHook g_cnetglue_final_setup_check_inline = {0};
static StormInlineHook g_cnetglue_apply_setup_to_game_inline = {0};
static StormInlineHook g_cnetglue_init_setup_from_game_inline = {0};
static StormInlineHook g_cnetglue_apply_start_setup_inline = {0};
static StormInlineHook g_cnetdata_post_player_leave_inline = {0};
static StormInlineHook g_net_send_leave_req_inline = {0};
static StormInlineHook g_net_client_leave_inline = {0};
static StormInlineHook g_netclient_incoming_inline = {0};
static StormInlineHook g_engine_action_inline = {0};
static StormInlineHook g_unit_order_inline = {0};
static StormInlineHook g_unit_select_inline = {0};
static StormInlineHook g_cnetdata_unpack_inline = {0};
static StormInlineHook g_osnet_tcp_send_inline = {0};
static StormInlineHook g_w3z_read_string_inline = {0};
static StormInlineHook g_w3z_stream_read_str_inline = {0};
static StormInlineHook g_load_new_map_inline = {0};

/* On-demand .w3z checkpoint + 368-byte PRNG pipeline state */
static volatile LONG g_w3z_checkpoint_requested = 0;
static volatile BOOL g_w3z_checkpoint_ready = FALSE;
static uint32_t g_w3z_checkpoint_seq = 0;
static uint32_t g_w3z_checkpoint_size = 0;
static uint8_t  g_w3z_checkpoint_pool[SIM_RNG_POOL_BYTES];
static uint8_t  g_w3z_checkpoint_jass[8];
static uint32_t g_host_unpacked_seq = 0;

/* Joiner-side .w3z auto-load + PRNG restore state */
static volatile uint32_t g_join_host_ip = 0;
static BOOL    g_join_w3z_prng_pending = FALSE;
static uint8_t g_join_w3z_pool[SIM_RNG_POOL_BYTES];
static uint8_t g_join_w3z_jass[8];

static void StormHook_InitLocks(void) {
    if (!g_net_connection_lock_initialized) {
        InitializeCriticalSection(&g_net_connection_lock);
        g_net_connection_lock_initialized = TRUE;
    }
    if (!g_setup_lock_initialized) {
        InitializeCriticalSection(&g_setup_lock);
        g_setup_lock_initialized = TRUE;
    }
}

static void StormHook_DeleteLocks(void) {
    if (g_net_connection_lock_initialized) {
        DeleteCriticalSection(&g_net_connection_lock);
        g_net_connection_lock_initialized = FALSE;
    }
    if (g_setup_lock_initialized) {
        DeleteCriticalSection(&g_setup_lock);
        g_setup_lock_initialized = FALSE;
    }
}

static int StormHook_GetLastNetConnection(void) {
    int conn;

    if (g_net_connection_lock_initialized) {
        EnterCriticalSection(&g_net_connection_lock);
    }
    conn = g_last_net_connection;
    if (g_net_connection_lock_initialized) {
        LeaveCriticalSection(&g_net_connection_lock);
    }
    return conn;
}

static int StormHook_SetLastNetConnection(int conn) {
    int old_conn;

    if (g_net_connection_lock_initialized) {
        EnterCriticalSection(&g_net_connection_lock);
    }
    old_conn = g_last_net_connection;
    g_last_net_connection = conn;
    if (g_net_connection_lock_initialized) {
        LeaveCriticalSection(&g_net_connection_lock);
    }
    return old_conn;
}

static BOOL StormHook_InstallInline(StormInlineHook* h,
                                    void* target,
                                    void* hook,
                                    uint8_t patch_len,
                                    const char* name) {
    DWORD old_protect;
    uint8_t* tramp;
    intptr_t rel;

    if (!h || !target || !hook || patch_len < 5 || patch_len > sizeof(h->original)) {
        return FALSE;
    }
    if (h->installed) {
        return TRUE;
    }

    tramp = (uint8_t*)VirtualAlloc(NULL, patch_len + 5,
                                   MEM_COMMIT | MEM_RESERVE,
                                   PAGE_EXECUTE_READWRITE);
    if (!tramp) {
        HotJoin_Log("StormHook: inline %s trampoline alloc failed err=%lu",
                    name, GetLastError());
        return FALSE;
    }

    memcpy(h->original, target, patch_len);
    memcpy(tramp, target, patch_len);
    tramp[patch_len] = 0xE9;
    rel = ((uint8_t*)target + patch_len) - (tramp + patch_len + 5);
    *(int32_t*)(tramp + patch_len + 1) = (int32_t)rel;

    if (!VirtualProtect(target, patch_len, PAGE_EXECUTE_READWRITE, &old_protect)) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        HotJoin_Log("StormHook: inline %s VirtualProtect failed err=%lu",
                    name, GetLastError());
        return FALSE;
    }

    ((uint8_t*)target)[0] = 0xE9;
    rel = (uint8_t*)hook - ((uint8_t*)target + 5);
    *(int32_t*)((uint8_t*)target + 1) = (int32_t)rel;
    for (uint8_t i = 5; i < patch_len; i++) {
        ((uint8_t*)target)[i] = 0x90;
    }
    VirtualProtect(target, patch_len, old_protect, &old_protect);
    FlushInstructionCache(GetCurrentProcess(), target, patch_len);

    h->target = target;
    h->hook = hook;
    h->trampoline = tramp;
    h->patch_len = patch_len;
    h->name = name;
    h->installed = TRUE;
    HotJoin_Log("StormHook: inline hooked %s target=0x%08X trampoline=0x%08X len=%u",
                name, (uintptr_t)target, (uintptr_t)tramp, patch_len);
    return TRUE;
}

static void StormHook_RemoveInline(StormInlineHook* h) {
    DWORD old_protect;

    if (!h || !h->installed || !h->target || h->patch_len == 0) {
        return;
    }

    if (VirtualProtect(h->target, h->patch_len, PAGE_EXECUTE_READWRITE, &old_protect)) {
        memcpy(h->target, h->original, h->patch_len);
        VirtualProtect(h->target, h->patch_len, old_protect, &old_protect);
        FlushInstructionCache(GetCurrentProcess(), h->target, h->patch_len);
    }

    if (h->trampoline) {
        VirtualFree(h->trampoline, 0, MEM_RELEASE);
    }

    HotJoin_Log("StormHook: inline removed %s", h->name ? h->name : "?");
    memset(h, 0, sizeof(*h));
}

static int PatchIATByValue(HMODULE mod, void* old_func, void* new_func) {
    if (!mod || !old_func || !new_func) return FALSE;
    int patched = 0;

    unsigned char* base = (unsigned char*)mod;
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;

    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;

    DWORD import_rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (!import_rva) return 0;

    IMAGE_IMPORT_DESCRIPTOR* imports = (IMAGE_IMPORT_DESCRIPTOR*)(base + import_rva);
    for (; imports->Name; imports++) {
        IMAGE_THUNK_DATA* thunk = (IMAGE_THUNK_DATA*)(base + imports->FirstThunk);
        for (; thunk->u1.Function; thunk++) {
            if ((void*)(uintptr_t)thunk->u1.Function == old_func) {
                DWORD old_protect;
                if (!VirtualProtect(&thunk->u1.Function, sizeof(void*),
                                    PAGE_EXECUTE_READWRITE, &old_protect)) {
                    return FALSE;
                }
                thunk->u1.Function = (ULONG_PTR)new_func;
                VirtualProtect(&thunk->u1.Function, sizeof(void*),
                               old_protect, &old_protect);
                patched++;
            }
        }
    }

    return patched;
}

static void StormHook_Record(HMODULE module, void* original, void* hook, const char* name) {
    if (g_hook_count >= (int)(sizeof(g_hooks) / sizeof(g_hooks[0]))) {
        return;
    }
    g_hooks[g_hook_count].module = module;
    g_hooks[g_hook_count].original = original;
    g_hooks[g_hook_count].hook = hook;
    g_hooks[g_hook_count].name = name;
    g_hook_count++;
}

static void StormHook_MaybeLog(DWORD len, BOOL ok, int mirrored) {
    DWORD now = GetTickCount();
    BOOL should_log = FALSE;

    if (g_seen_sendturn <= 12) {
        should_log = TRUE;
    } else if (mirrored > 0 && now - g_last_log_tick >= 2000) {
        should_log = TRUE;
    } else if (mirrored == 0 && now - g_last_log_tick >= 5000) {
        should_log = TRUE;
    }

    if (should_log) {
        HotJoin_Log("StormHook: SNetSendTurn len=%lu ok=%d mirrored=%d seen=%lu total_mirrored=%lu suppressed=%lu",
                    (unsigned long)len, ok ? 1 : 0, mirrored,
                    (unsigned long)g_seen_sendturn,
                    (unsigned long)g_mirrored_sendturn,
                    (unsigned long)g_suppressed_logs);
        g_last_log_tick = now;
        g_suppressed_logs = 0;
    } else {
        g_suppressed_logs++;
    }
}

static void StormHook_LogReceiveSummary(int a1, int arraysize,
                                        DWORD* arraydatabytes,
                                        DWORD* arrayplayerstatus,
                                        BOOL ok,
                                        int injected,
                                        int marked) {
    DWORD now = GetTickCount();
    BOOL should_log = FALSE;
    char summary[256];
    int pos = 0;
    int limit = arraysize < 8 ? arraysize : 8;

    if (g_seen_receiveturns <= 12 || injected > 0 || now - g_last_log_tick >= 5000) {
        should_log = TRUE;
    }
    if (!should_log) {
        return;
    }

    summary[0] = 0;
    for (int i = 0; i < limit && pos < (int)sizeof(summary) - 32; i++) {
        DWORD len = arraydatabytes ? arraydatabytes[i] : 0;
        DWORD status = arrayplayerstatus ? arrayplayerstatus[i] : 0;
        if (len || status || injected > 0 || g_seen_receiveturns <= 4) {
            pos += snprintf(summary + pos, sizeof(summary) - pos,
                            "%d:%lu/0x%08lX ",
                            i, (unsigned long)len, (unsigned long)status);
        }
    }

    HotJoin_Log("StormHook: SNetReceiveTurns a1=%d arraysize=%d ok=%d injected=%d marked=%d queued=%u seen=%lu [%s]",
                a1, arraysize, ok ? 1 : 0, injected,
                marked,
                Inject_ClientTurnQueueCount(),
                (unsigned long)g_seen_receiveturns,
                summary);
    g_last_log_tick = now;
}

static uint8_t StormHook_ReadU8(const void* base, size_t len, size_t off) {
    if (!base || off >= len) {
        return 0;
    }
    return ((const uint8_t*)base)[off];
}

static uint16_t StormHook_ReadU16(const void* base, size_t len, size_t off) {
    const uint8_t* p = (const uint8_t*)base;
    if (!p || off + 1 >= len) {
        return 0;
    }
    return (uint16_t)(p[off] | ((uint16_t)p[off + 1] << 8));
}

static uint32_t StormHook_ReadU32Field(uintptr_t base, size_t off) {
    if (!base) {
        return 0;
    }
    return *(uint32_t*)(base + off);
}

static uint8_t StormHook_ReadU8Field(uintptr_t base, size_t off) {
    if (!base) {
        return 0;
    }
    return *(uint8_t*)(base + off);
}

static uint16_t StormHook_ReadU16Field(uintptr_t base, size_t off) {
    if (!base) {
        return 0;
    }
    return *(uint16_t*)(base + off);
}

static int32_t StormHook_ReadI32Field(uintptr_t base, size_t off) {
    if (!base) {
        return 0;
    }
    return *(int32_t*)(base + off);
}

static int StormHook_IsReadablePtr(uintptr_t addr, size_t size) {
    MEMORY_BASIC_INFORMATION mbi;
    uintptr_t end;
    uintptr_t region_end;

    if (!addr || size == 0) {
        return 0;
    }
    end = addr + size;
    if (end < addr) {
        return 0;
    }
    if (!VirtualQuery((const void*)addr, &mbi, sizeof(mbi))) {
        return 0;
    }
    if (mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
        return 0;
    }
    region_end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
    return end <= region_end;
}

static uintptr_t StormHook_ReadPtrSafe(uintptr_t addr) {
    if (!StormHook_IsReadablePtr(addr, sizeof(uintptr_t))) {
        return 0;
    }
    return *(uintptr_t*)addr;
}

static uint32_t StormHook_ReadU32Safe(uintptr_t addr) {
    if (!StormHook_IsReadablePtr(addr, sizeof(uint32_t))) {
        return 0;
    }
    return *(uint32_t*)addr;
}

// Phase 1 PRNG-divergence measurement. From game126.c: GetRandomInt ->
// sub_6F011390(dword_6FAB73D8). sub_6F011390 ONLY mutates the first 8 bytes of
// the heap object at OFF_PRNG_STATE_PTR (*(this+0) accumulator, *(this+4) packed
// rolling indices); it only READS the 256-byte table at OFF_PRNG_TABLE (table is
// fixed after seed-init). So the per-draw moving part is JUST those 8 bytes —
// report them RAW plus a separate table hash, so we see exactly which part
// differs host vs joiner without the static table drowning the moving state.
// Returns 1 if state read OK (out params filled), 0 if PRNG not ready.
// Reads BOTH RNGs:
//  - JASS RNG  (jacc/jidx) via the heap ptr at OFF_PRNG_STATE_PTR (moves only on
//    GetRandomInt — likely frozen on maps that don't call it).
//  - SIM  RNG  (sacc/sidx) inline at OFF_SIM_PRNG_INLINE — drawn by engine
//    AI/scatter/auto-acquire. THIS is expected to move during combat and is the
//    real desync suspect.
//  - table hash (static post-seed; equal host/joiner if seed-init matched).
// Returns 1 if at least the sim RNG read OK.
// Resolve the 45-slot simulation RNG pool via TLS (the real sim RNG, per the
// decompile). Returns pool_base (the buffer whose slot N object is at
// pool_base+4+8*N), or 0 if any link is unreadable. Must run on the SIM thread.
static uintptr_t StormHook_ResolveSimRngPool(void) {
    typedef uintptr_t (__fastcall *GetTlsSlot_t)(int index);
    GetTlsSlot_t get_tls_slot;
    uintptr_t tls_ctx;
    uintptr_t lvl1;
    uintptr_t pool_base;

    if (!g_gamedll) return 0;
    get_tls_slot = (GetTlsSlot_t)((uintptr_t)g_gamedll + OFF_GET_TLS_SLOT);
    tls_ctx = get_tls_slot(TLS_SIM_RNG_SLOT);          /* tls[13] */
    if (!tls_ctx || !StormHook_IsReadablePtr(tls_ctx + OFF_TLS_POOL_A, 4)) return 0;
    lvl1 = *(uintptr_t*)(tls_ctx + OFF_TLS_POOL_A);    /* *(tls[13]+16) */
    if (!lvl1 || !StormHook_IsReadablePtr(lvl1 + OFF_TLS_POOL_B, 4)) return 0;
    pool_base = *(uintptr_t*)(lvl1 + OFF_TLS_POOL_B);  /* *(...+12) */
    if (!pool_base ||
        !StormHook_IsReadablePtr(pool_base + SIM_RNG_POOL_OFFSET, SIM_RNG_POOL_BYTES)) {
        return 0;
    }
    return pool_base;
}

static int StormHook_PrngProbe(uint32_t* out_jacc, uint32_t* out_jidx,
                               uint32_t* out_poolhash, uintptr_t* out_poolbase,
                               uint32_t* out_tablehash) {
    uintptr_t base;
    uintptr_t state_ptr;
    uintptr_t table;
    uintptr_t pool_base;
    uint32_t th = 2166136261u;
    uint32_t ph = 2166136261u;
    int i;

    if (out_jacc) *out_jacc = 0;
    if (out_jidx) *out_jidx = 0;
    if (out_poolhash) *out_poolhash = 0;
    if (out_poolbase) *out_poolbase = 0;
    if (out_tablehash) *out_tablehash = 0;
    if (!g_gamedll) return 0;
    base = (uintptr_t)g_gamedll;

    // JASS RNG (pointer-indirect) — secondary, copy candidate.
    state_ptr = StormHook_ReadU32Safe(base + OFF_PRNG_STATE_PTR);
    if (state_ptr && StormHook_IsReadablePtr(state_ptr, 8)) {
        if (out_jacc) *out_jacc = *(uint32_t*)(state_ptr + 0);
        if (out_jidx) *out_jidx = *(uint32_t*)(state_ptr + 4);
    }

    // THE sim RNG: 45-slot pool via TLS. This is the real auto-acquire/scatter
    // source; expect it to MOVE and DIFFER host vs joiner.
    pool_base = StormHook_ResolveSimRngPool();
    if (out_poolbase) *out_poolbase = pool_base;
    if (!pool_base) {
        return 0; /* pool not ready / unreadable */
    }
    for (i = 0; i < SIM_RNG_POOL_BYTES; i += 4) {
        ph = (ph ^ *(uint32_t*)(pool_base + SIM_RNG_POOL_OFFSET + i)) * 16777619u;
    }
    if (out_poolhash) *out_poolhash = ph;

    table = base + OFF_PRNG_TABLE;
    if (StormHook_IsReadablePtr(table, PRNG_TABLE_BYTES)) {
        for (i = 0; i < PRNG_TABLE_BYTES; i += 4) {
            th = (th ^ *(uint32_t*)(table + i)) * 16777619u;
        }
    }
    if (out_tablehash) *out_tablehash = th;
    return 1;
}

// Phase: per-unit order/target instrumentation (read-only). Walks the global
// unit list (OFF_UNIT_LIST_HEAD/TABLE), resolves each live unit's active COrder
// (CUnit+OFF_CUNIT_ORDER_REF -> sub_6F4786B0 -> COrder), and logs
// handle/order-id/target/point so host vs joiner can be compared per unit. The
// target is logged as the TARGET UNIT handle id (*(targetCUnit+20)), which is the
// portable identity to diff across the two processes (raw AgentRef serials are
// process-local). NO writes — pure diagnostics for the snapshot design.
// Rate-limited by the caller. Returns number of units logged.
typedef int (__thiscall *ResolveOrderRef_t)(uintptr_t cunit_order_ref_field);

static int StormHook_LogUnitOrders(int role, unsigned long turn) {
    uintptr_t base;
    uintptr_t head;
    uintptr_t table;
    uintptr_t node;
    ResolveOrderRef_t resolve;
    int logged = 0;
    int guard = 0;

    if (!g_gamedll) return 0;
    base = (uintptr_t)g_gamedll;
    resolve = (ResolveOrderRef_t)(base + OFF_RESOLVE_ORDER_REF);

    head = StormHook_ReadU32Safe(base + OFF_UNIT_LIST_HEAD);
    table = StormHook_ReadU32Safe(base + OFF_UNIT_LIST_TABLE);
    if ((intptr_t)head <= 0 || !table) return 0;

    node = head;
    while ((intptr_t)node > 0 && guard++ < 600) {
        uintptr_t next;
        if (!StormHook_IsReadablePtr(node, 460)) break;

        if (*(uint32_t*)(node + OFF_CUNIT_LIVE_FLAG) == 7) {
            uint32_t handle = *(uint32_t*)(node + OFF_CUNIT_HANDLE_ID);
            uint32_t ref_id = *(uint32_t*)(node + OFF_CUNIT_ORDER_REF);
            uint32_t ref_ser = *(uint32_t*)(node + OFF_CUNIT_ORDER_REF + 4);
            uint32_t order_id = 0;
            uint32_t tgt_handle = 0;
            int32_t px = 0, py = 0;
            int have_order = 0;
            uint32_t atk_tgt = 0;   /* CAbilityAttack active target handle */
            uint32_t atk_pend = 0;  /* pending/queued auto-acquire target */

            /* LIVE attack target on the CAbilityAttack component (the field the
             * order-ref missed). cunit+0x1E8 -> CAbilityAttack*; +0x6C/+0x70 =
             * active target AgentRef (id is the portable target handle). */
            {
                uintptr_t atk = StormHook_ReadU32Safe(node + OFF_CUNIT_ATTACK_ABILITY);
                if (atk && StormHook_IsReadablePtr(atk + OFF_ATKAB_PENDING_SERIAL, 4)) {
                    uint32_t aid = *(uint32_t*)(atk + OFF_ATKAB_TARGET_ID);
                    uint32_t asr = *(uint32_t*)(atk + OFF_ATKAB_TARGET_SERIAL);
                    uint32_t pid = *(uint32_t*)(atk + OFF_ATKAB_PENDING_ID);
                    uint32_t psr = *(uint32_t*)(atk + OFF_ATKAB_PENDING_SERIAL);
                    if ((aid & asr) != 0xFFFFFFFFu) atk_tgt = aid;
                    if ((pid & psr) != 0xFFFFFFFFu) atk_pend = pid;
                }
            }

            if ((ref_id & ref_ser) != 0xFFFFFFFFu) {
                uintptr_t corder = (uintptr_t)resolve(node + OFF_CUNIT_ORDER_REF);
                if (corder && StormHook_IsReadablePtr(corder, 0x70)) {
                    have_order = 1;
                    order_id = *(uint32_t*)(corder + OFF_CORDER_ID);
                    px = *(int32_t*)(corder + OFF_CORDER_POINT_X);
                    py = *(int32_t*)(corder + OFF_CORDER_POINT_Y);
                    {
                        uint32_t t_id = *(uint32_t*)(corder + OFF_CORDER_TARGET_REF);
                        uint32_t t_ser = *(uint32_t*)(corder + OFF_CORDER_TARGET_REF + 4);
                        if ((t_id & t_ser) != 0xFFFFFFFFu) {
                            uintptr_t tgt = (uintptr_t)resolve(corder + OFF_CORDER_TARGET_REF);
                            if (tgt && StormHook_IsReadablePtr(tgt + OFF_CUNIT_HANDLE_ID, 4)) {
                                tgt_handle = *(uint32_t*)(tgt + OFF_CUNIT_HANDLE_ID);
                            }
                        }
                    }
                }
            }

            HotJoin_Log("UNIT-DIAG: role=%d turn=%lu unit=0x%08lX order=0x%08lX tgt=0x%08lX atk=0x%08lX pend=0x%08lX px=%ld py=%ld%s",
                        role, turn,
                        (unsigned long)handle,
                        (unsigned long)order_id,
                        (unsigned long)tgt_handle,
                        (unsigned long)atk_tgt,
                        (unsigned long)atk_pend,
                        (long)px, (long)py,
                        have_order ? "" : " (no-order)");
            logged++;
            if (logged >= 64) break; /* cap log volume per pass */
        }

        next = StormHook_ReadU32Safe(table + node + OFF_CUNIT_NEXT_REL);
        if (next == node) break;
        node = next;
    }
    return logged;
}

static uint16_t StormHook_ReadU16Safe(uintptr_t addr) {
    if (!StormHook_IsReadablePtr(addr, sizeof(uint16_t))) {
        return 0;
    }
    return *(uint16_t*)addr;
}

static uint8_t StormHook_ReadU8Safe(uintptr_t addr) {
    if (!StormHook_IsReadablePtr(addr, sizeof(uint8_t))) {
        return 0;
    }
    return *(uint8_t*)addr;
}

void StormHook_ObserveMapCheck(const uint8_t* pkt, uint16_t pkt_len) {
    int pos;
    int end;
    int path_len;

    if (!pkt || pkt_len < 9 ||
        pkt[0] != W3GS_HEADER || pkt[1] != W3GS_MAPCHECK) {
        return;
    }

    pos = 8;
    end = pos;
    while (end < (int)pkt_len && pkt[end] != 0) {
        end++;
    }
    if (end >= (int)pkt_len) {
        return;
    }

    path_len = end - pos;
    if (path_len <= 0) {
        return;
    }
    if (path_len >= (int)sizeof(g_observed_map_path)) {
        path_len = (int)sizeof(g_observed_map_path) - 1;
    }

    StormHook_InitLocks();
    if (g_setup_lock_initialized) {
        EnterCriticalSection(&g_setup_lock);
    }
    memcpy(g_observed_map_path, pkt + pos, (size_t)path_len);
    g_observed_map_path[path_len] = '\0';
    g_observed_map_path_valid = TRUE;
    if (g_setup_lock_initialized) {
        LeaveCriticalSection(&g_setup_lock);
    }

    HotJoin_Log("StormHook: observed MAPCHECK path='%s'", g_observed_map_path);
}

static uintptr_t StormHook_GetCNetData(void) {
    typedef uintptr_t (__fastcall *GetTlsSlot_t)(int index);
    GetTlsSlot_t get_tls_slot;
    uintptr_t tls;
    uintptr_t holder;

    if (!g_gamedll) {
        return 0;
    }

    get_tls_slot = (GetTlsSlot_t)((uintptr_t)g_gamedll + OFF_GET_TLS_SLOT);
    tls = get_tls_slot(13);
    holder = StormHook_ReadPtrSafe(tls + 16);
    return StormHook_ReadPtrSafe(holder + 8);
}

static int StormHook_WriteU8Safe(uintptr_t addr, uint8_t value) {
    DWORD old_protect;

    if (!StormHook_IsReadablePtr(addr, sizeof(uint8_t))) {
        return 0;
    }
    if (!VirtualProtect((void*)addr, sizeof(uint8_t),
                        PAGE_EXECUTE_READWRITE, &old_protect)) {
        return 0;
    }
    *(uint8_t*)addr = value;
    VirtualProtect((void*)addr, sizeof(uint8_t), old_protect, &old_protect);
    return 1;
}

static int StormHook_WriteU32Safe(uintptr_t addr, uint32_t value) {
    DWORD old_protect;

    if (!StormHook_IsReadablePtr(addr, sizeof(uint32_t))) {
        return 0;
    }
    if (!VirtualProtect((void*)addr, sizeof(uint32_t),
                        PAGE_EXECUTE_READWRITE, &old_protect)) {
        return 0;
    }
    *(uint32_t*)addr = value;
    VirtualProtect((void*)addr, sizeof(uint32_t), old_protect, &old_protect);
    return 1;
}

static int StormHook_WriteDataSafe(uintptr_t addr,
                                   const void* data,
                                   size_t len) {
    DWORD old_protect;

    if (!data || len == 0 || !StormHook_IsReadablePtr(addr, len)) {
        return 0;
    }
    if (!VirtualProtect((void*)addr, len, PAGE_READWRITE, &old_protect)) {
        return 0;
    }
    memcpy((void*)addr, data, len);
    VirtualProtect((void*)addr, len, old_protect, &old_protect);
    return 1;
}

static int StormHook_PatchBytes(uintptr_t addr,
                                const uint8_t* bytes,
                                size_t len,
                                uint8_t* out_original) {
    DWORD old_protect;

    if (!bytes || len == 0 || len > 32 ||
        !StormHook_IsReadablePtr(addr, len)) {
        return 0;
    }
    if (!VirtualProtect((void*)addr, len,
                        PAGE_EXECUTE_READWRITE, &old_protect)) {
        return 0;
    }
    if (out_original) {
        memcpy(out_original, (const void*)addr, len);
    }
    memcpy((void*)addr, bytes, len);
    VirtualProtect((void*)addr, len, old_protect, &old_protect);
    FlushInstructionCache(GetCurrentProcess(), (const void*)addr, len);
    return 1;
}

static int StormHook_RestoreBytes(uintptr_t addr,
                                  const uint8_t* bytes,
                                  size_t len) {
    return StormHook_PatchBytes(addr, bytes, len, NULL);
}

static int StormHook_PatchSetupJoinFailContinue(void) {
    static const uint8_t nops[5] = {0x90, 0x90, 0x90, 0x90, 0x90};
    uintptr_t addr;

    if (g_setup_join_fail_continue_patched) {
        return 1;
    }
    if (!g_gamedll) {
        return 0;
    }

    addr = (uintptr_t)g_gamedll + OFF_CNETGLUE_GAMESETUP_JOIN_FAIL_RET;
    if (!StormHook_IsReadablePtr(addr, sizeof(nops)) ||
        StormHook_ReadU8Safe(addr) != 0xE9u) {
        HotJoin_Log("StormHook: setup-validation continue patch refused addr=0x%08lX first=0x%02X",
                    (unsigned long)addr,
                    (unsigned)StormHook_ReadU8Safe(addr));
        return 0;
    }

    if (!StormHook_PatchBytes(addr, nops, sizeof(nops),
                              g_setup_join_fail_continue_original)) {
        HotJoin_Log("StormHook: setup-validation continue patch failed addr=0x%08lX",
                    (unsigned long)addr);
        return 0;
    }

    g_setup_join_fail_continue_patched = TRUE;
    HotJoin_Log("StormHook: setup-validation failure now falls through to success branch addr=Game.dll+0x%lX",
                (unsigned long)OFF_CNETGLUE_GAMESETUP_JOIN_FAIL_RET);
    return 1;
}

static void StormHook_RestoreSetupJoinFailContinue(void) {
    uintptr_t addr;

    if (!g_setup_join_fail_continue_patched || !g_gamedll) {
        return;
    }

    addr = (uintptr_t)g_gamedll + OFF_CNETGLUE_GAMESETUP_JOIN_FAIL_RET;
    StormHook_RestoreBytes(addr, g_setup_join_fail_continue_original,
                           sizeof(g_setup_join_fail_continue_original));
    g_setup_join_fail_continue_patched = FALSE;
    memset(g_setup_join_fail_continue_original, 0,
           sizeof(g_setup_join_fail_continue_original));
}

static uintptr_t StormHook_GameDllOffset(void* caller) {
    if (!g_gamedll || !caller ||
        (uintptr_t)caller < (uintptr_t)g_gamedll ||
        (uintptr_t)caller >= (uintptr_t)g_gamedll + 0x900000u) {
        return 0;
    }
    return (uintptr_t)caller - (uintptr_t)g_gamedll;
}

static BOOL StormHook_IsSetupTraceCaller(uintptr_t caller_offset) {
    return (caller_offset >= 0x5C0200u && caller_offset <= 0x5C4100u) ||
           (caller_offset >= 0x53EF80u && caller_offset <= 0x53F240u) ||
           (caller_offset >= 0x54C700u && caller_offset <= 0x54C820u);
}

static void StormHook_FormatSetupBrief(uintptr_t setup,
                                       char* out,
                                       size_t out_size) {
    uint32_t d0;
    uint32_t count;
    uintptr_t slots;
    uint8_t b10;
    uint8_t b11;
    uint8_t b30;
    uint8_t b31;
    uint8_t b54;
    uint8_t b8a;
    uint32_t flags34;
    uint32_t flags3c;
    int pos;
    int max_slots;

    if (!out || out_size == 0) {
        return;
    }
    out[0] = '\0';

    if (!setup || !StormHook_IsReadablePtr(setup, 0x44)) {
        snprintf(out, out_size, "setup=0x%08lX unreadable",
                 (unsigned long)setup);
        return;
    }

    d0 = StormHook_ReadU32Safe(setup);
    count = StormHook_ReadU32Safe(setup + 4);
    slots = StormHook_ReadPtrSafe(setup + 8);
    b10 = StormHook_ReadU8Safe(setup + 0x10);
    b11 = StormHook_ReadU8Safe(setup + 0x11);
    b30 = StormHook_ReadU8Safe(setup + 0x30);
    b31 = StormHook_ReadU8Safe(setup + 0x31);
    b54 = StormHook_ReadU8Safe(setup + 0x54);
    b8a = StormHook_ReadU8Safe(setup + 0x8a);
    flags34 = StormHook_ReadU32Safe(setup + 0x34);
    flags3c = StormHook_ReadU32Safe(setup + 0x3c);

    pos = snprintf(out, out_size,
                   "setup=0x%08lX d0=%lu count=%lu slots=0x%08lX b10=%u b11=%u b30=%u b31=%u b54=%u b8a=%u f34=0x%08lX f3c=0x%08lX",
                   (unsigned long)setup,
                   (unsigned long)d0,
                   (unsigned long)count,
                   (unsigned long)slots,
                   (unsigned)b10,
                   (unsigned)b11,
                   (unsigned)b30,
                   (unsigned)b31,
                   (unsigned)b54,
                   (unsigned)b8a,
                   (unsigned long)flags34,
                   (unsigned long)flags3c);
    if (pos < 0 || (size_t)pos >= out_size) {
        return;
    }

    max_slots = (count < 3u) ? (int)count : 3;
    if (count > 0 && count <= MAX_TOTAL_SLOTS &&
        slots && StormHook_IsReadablePtr(slots, (size_t)count * 9u)) {
        for (int i = 0; i < max_slots && (size_t)pos < out_size - 48; i++) {
            uintptr_t slot = slots + (uintptr_t)i * 9u;
            pos += snprintf(out + pos, out_size - (size_t)pos,
                            " s%d=%u/%u/%u/%u/%u/0x%02X/%u/%u",
                            i,
                            (unsigned)StormHook_ReadU8Safe(slot + 0),
                            (unsigned)StormHook_ReadU8Safe(slot + 1),
                            (unsigned)StormHook_ReadU8Safe(slot + 2),
                            (unsigned)StormHook_ReadU8Safe(slot + 3),
                            (unsigned)StormHook_ReadU8Safe(slot + 4),
                            (unsigned)StormHook_ReadU8Safe(slot + 6),
                            (unsigned)StormHook_ReadU8Safe(slot + 7),
                            (unsigned)StormHook_ReadU8Safe(slot + 8));
            if (pos < 0) {
                out[0] = '\0';
                return;
            }
        }
    }
}

static void StormHook_WriteLe16(uint8_t* dst, uint16_t value) {
    dst[0] = (uint8_t)(value & 0xFFu);
    dst[1] = (uint8_t)((value >> 8) & 0xFFu);
}

static void StormHook_WriteLe32(uint8_t* dst, uint32_t value) {
    dst[0] = (uint8_t)(value & 0xFFu);
    dst[1] = (uint8_t)((value >> 8) & 0xFFu);
    dst[2] = (uint8_t)((value >> 16) & 0xFFu);
    dst[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static int StormHook_AppendSetupString(uint8_t* decoded,
                                       int decoded_size,
                                       int pos,
                                       const char* text,
                                       int max_len) {
    int len;

    if (!decoded || decoded_size <= 0 || pos < 0 || pos >= decoded_size) {
        return pos;
    }
    if (!text) {
        text = "";
    }

    len = (int)strlen(text);
    if (len >= max_len) {
        len = max_len - 1;
    }
    if (pos + len + 1 > decoded_size) {
        len = decoded_size - pos - 1;
    }
    if (len < 0) {
        len = 0;
    }

    memcpy(decoded + pos, text, (size_t)len);
    pos += len;
    decoded[pos++] = 0;
    return pos;
}

static int StormHook_EncodeSetupStream(const uint8_t* decoded,
                                        int decoded_len,
                                        uint8_t* encoded,
                                        int encoded_size) {
    int in_pos = 0;
    int out_pos = 0;

    if (!decoded || !encoded || decoded_len <= 0 || encoded_size <= 1) {
        return 0;
    }

    while (in_pos < decoded_len) {
        uint8_t control = 1u;
        int group = decoded_len - in_pos;

        if (group > 7) {
            group = 7;
        }
        if (out_pos + 1 + group >= encoded_size) {
            return 0;
        }

        for (int i = 0; i < group; i++) {
            if (decoded[in_pos + i] & 1u) {
                control |= (uint8_t)(1u << (i + 1));
            }
        }

        encoded[out_pos++] = control;
        for (int i = 0; i < group; i++) {
            uint8_t value = decoded[in_pos + i];
            encoded[out_pos++] = value ? value : 1u;
        }
        in_pos += group;
    }

    encoded[out_pos++] = 0;
    return out_pos;
}

static int StormHook_DecodeSetupStream(uintptr_t encoded_addr,
                                       uint8_t* decoded,
                                       int decoded_size) {
    int in_pos = 0;
    int out_pos = 0;

    if (!encoded_addr || !decoded || decoded_size <= 0 ||
        !StormHook_IsReadablePtr(encoded_addr, 0x80u)) {
        return 0;
    }

    while (in_pos < 0x80 && out_pos < decoded_size) {
        uint8_t control = StormHook_ReadU8Safe(encoded_addr + (uintptr_t)in_pos);
        in_pos++;
        if (control == 0) {
            return out_pos;
        }

        for (int i = 0; i < 7 && in_pos < 0x80 && out_pos < decoded_size; i++) {
            uint8_t value = StormHook_ReadU8Safe(encoded_addr + (uintptr_t)in_pos);
            in_pos++;
            if (control & (uint8_t)(1u << (i + 1))) {
                decoded[out_pos++] = value;
            } else {
                decoded[out_pos++] = (value == 1u) ? 0u : value;
            }
        }
    }

    return out_pos;
}

static int StormHook_CopyDecodedString(const uint8_t* decoded,
                                       int decoded_len,
                                       int pos,
                                       char* out,
                                       size_t out_size) {
    int end = pos;
    int len;

    if (!decoded || !out || out_size == 0 || pos < 0 || pos >= decoded_len) {
        return -1;
    }

    while (end < decoded_len && decoded[end] != 0) {
        end++;
    }
    if (end >= decoded_len) {
        return -1;
    }

    len = end - pos;
    if (len >= (int)out_size) {
        len = (int)out_size - 1;
    }
    if (len < 0) {
        len = 0;
    }
    memcpy(out, decoded + pos, (size_t)len);
    out[len] = '\0';
    return end + 1;
}

static void StormHook_ObserveStartSetup(uintptr_t setup, int mode) {
    uint32_t count;
    uintptr_t slots;
    uint32_t seed;
    uint8_t layout;
    uint8_t players;
    char map_path[260];
    char game_name[128];
    uint8_t decoded[160];
    int decoded_len;
    int next;

    if (!setup || !StormHook_IsReadablePtr(setup, 0x44u)) {
        return;
    }

    count = StormHook_ReadU32Safe(setup + 0x04u);
    slots = StormHook_ReadPtrSafe(setup + 0x08u);
    seed = StormHook_ReadU32Safe(setup + 0x0cu);
    layout = StormHook_ReadU8Safe(setup + 0x10u);
    players = StormHook_ReadU8Safe(setup + 0x11u);

    if (count > 0 && count <= MAX_TOTAL_SLOTS &&
        players > 0 && players <= MAX_TOTAL_SLOTS &&
        slots && StormHook_IsReadablePtr(slots, (size_t)count * sizeof(SlotData))) {
        Inject_ApplyObservedLobbyTemplate((const SlotData*)slots,
                                          (int)count,
                                          seed,
                                          layout,
                                          players,
                                          "CNetGlueApplyStartSetup");
    }

    map_path[0] = '\0';
    game_name[0] = '\0';
    decoded_len = StormHook_DecodeSetupStream(setup + 0x30u,
                                              decoded,
                                              sizeof(decoded));
    if (decoded_len > 14) {
        next = StormHook_CopyDecodedString(decoded, decoded_len, 13,
                                           map_path, sizeof(map_path));
        if (next > 0) {
            StormHook_CopyDecodedString(decoded, decoded_len, next,
                                        game_name, sizeof(game_name));
        }
    }

    if (map_path[0]) {
        Broadcast_SetMapInfo(map_path, 0, 0);
    }
    if (game_name[0]) {
        Broadcast_SetGameName(game_name);
    }
    if (map_path[0] || game_name[0]) {
        HotJoin_Log("StormHook: observed start setup mode=%d map='%s' game='%s'",
                    mode, map_path, game_name);
    }
}

static int StormHook_CopySyntheticSlots(void) {
    int num_slots = g_inject.num_slots;
    BOOL use_configured_slots =
        (g_inject.lobby_template_configured || g_inject.observed_slotinfo_seed);

    if (!use_configured_slots || num_slots <= 0 || num_slots > MAX_TOTAL_SLOTS) {
        HotJoin_Log("StormHook: synthetic slots refused; no configured/observed lobby template slots=%d configured=%d observed=%d",
                    num_slots,
                    g_inject.lobby_template_configured ? 1 : 0,
                    g_inject.observed_slotinfo_seed ? 1 : 0);
        return 0;
    }

    memset(g_synthetic_setup_slots, 0, sizeof(g_synthetic_setup_slots));
    memcpy(g_synthetic_setup_slots, g_inject.slots,
           (size_t)num_slots * sizeof(SlotData));

    return num_slots;
}

static int StormHook_GetSlotLivePlayerIndex(const SlotData* slot,
                                            uint32_t slot_index,
                                            uint32_t* out_player_index,
                                            uint8_t* out_is_computer) {
    uint8_t player_id;
    uint8_t is_computer;
    uint32_t player_index;

    if (!slot || slot->slot_status != SLOT_OCCUPIED) {
        return 0;
    }

    player_id = slot->player_id;
    is_computer = slot->computer ? 1u : 0u;
    if (!is_computer) {
        if (player_id == 0 || player_id > 12) {
            return 0;
        }
        player_index = (uint32_t)player_id - 1u;
    } else if (slot->color < 12) {
        player_index = slot->color;
    } else if (slot_index < 12) {
        player_index = slot_index;
    } else {
        return 0;
    }

    if (out_player_index) {
        *out_player_index = player_index;
    }
    if (out_is_computer) {
        *out_is_computer = is_computer;
    }
    return 1;
}

typedef struct {
    uint32_t index;
    uintptr_t player;
    uint32_t controller;
    uint32_t slot_state;
} StormHookLivePlayerRestore;

static int StormHook_RestoreLiveGamePlayers(StormHookLivePlayerRestore* restore,
                                            int restore_count,
                                            const char* phase) {
    int restored = 0;
    char detail[192];
    int pos = 0;

    if (!restore || restore_count <= 0) {
        return 0;
    }

    detail[0] = '\0';
    for (int i = 0; i < restore_count; i++) {
        uintptr_t player = restore[i].player;

        if (!player || !StormHook_IsReadablePtr(player + 624u, 4u)) {
            continue;
        }

        StormHook_WriteU32Safe(player + 616u, restore[i].controller);
        StormHook_WriteU32Safe(player + 624u, restore[i].slot_state);
        if (restored < 6 && (size_t)pos < sizeof(detail) - 32u) {
            pos += snprintf(detail + pos,
                            sizeof(detail) - (size_t)pos,
                            " i%lu:%lu/%lu",
                            (unsigned long)restore[i].index,
                            (unsigned long)restore[i].controller,
                            (unsigned long)restore[i].slot_state);
            if (pos < 0) {
                detail[0] = '\0';
                pos = 0;
            }
        }
        restored++;
    }

    if (restored > 0) {
        HotJoin_Log("StormHook: live game unused players restored phase=%s restored=%d%s",
                    phase ? phase : "?",
                    restored,
                    detail);
    }
    return restored;
}

static int StormHook_NeutralizeUnusedLiveGamePlayers(uint32_t used_mask,
                                                     const char* phase,
                                                     StormHookLivePlayerRestore* restore,
                                                     int restore_cap,
                                                     int* out_restore_count) {
    uintptr_t base = (uintptr_t)g_gamedll;
    uintptr_t game_state;
    int changed = 0;
    int restore_count = 0;
    char detail[192];
    int pos = 0;

    if (out_restore_count) {
        *out_restore_count = 0;
    }
    if (!g_gamedll) {
        return 0;
    }

    game_state = StormHook_ReadPtrSafe(base + OFF_GAME_STATE);
    if (!game_state) {
        return 0;
    }

    detail[0] = '\0';
    for (uint32_t i = 0; i < 12; i++) {
        uintptr_t player;
        uint32_t old_controller;
        uint32_t old_slot_state;

        if (used_mask & (1u << i)) {
            continue;
        }

        player = StormHook_ReadPtrSafe(game_state + 88u + i * 4u);
        if (!player) {
            continue;
        }

        old_controller = StormHook_ReadU32Safe(player + 616u);
        if (old_controller != 5u) {
            continue;
        }

        old_slot_state = StormHook_ReadU32Safe(player + 624u);
        if (restore && restore_count < restore_cap) {
            restore[restore_count].index = i;
            restore[restore_count].player = player;
            restore[restore_count].controller = old_controller;
            restore[restore_count].slot_state = old_slot_state;
            restore_count++;
        }
        StormHook_WriteU32Safe(player + 616u, 2u);
        StormHook_WriteU32Safe(player + 624u, 0u);
        if (changed < 6 && (size_t)pos < sizeof(detail) - 32u) {
            pos += snprintf(detail + pos,
                            sizeof(detail) - (size_t)pos,
                            " i%lu:%lu/%lu->%lu/%lu",
                            (unsigned long)i,
                            (unsigned long)old_controller,
                            (unsigned long)old_slot_state,
                            (unsigned long)StormHook_ReadU32Safe(player + 616u),
                            (unsigned long)StormHook_ReadU32Safe(player + 624u));
            if (pos < 0) {
                detail[0] = '\0';
                pos = 0;
            }
        }
        changed++;
    }

    if (changed > 0) {
        HotJoin_Log("StormHook: live game unused players neutralized phase=%s used_mask=0x%03lX changed=%d%s",
                    phase ? phase : "?",
                    (unsigned long)(used_mask & 0xFFFu),
                    changed,
                    detail);
    }
    if (out_restore_count) {
        *out_restore_count = restore_count;
    }
    return changed;
}

static int StormHook_PrimeLiveGamePlayerFromSlot(const SlotData* slot,
                                                 uint32_t slot_index,
                                                 uint8_t expected_players,
                                                 const char* phase) {
    uintptr_t base = (uintptr_t)g_gamedll;
    uintptr_t game_state;
    uintptr_t player;
    uint8_t player_id;
    uint32_t player_index;
    uint8_t is_computer;
    uint32_t bit;
    uint32_t old_global_count;
    uint32_t old_game_count;
    uint32_t old_color;
    uint32_t old_controller;
    uint32_t old_ai;
    uint32_t old_slot_state;
    uint32_t old_race;
    GameAssignTeam_t assign_team;
    PlayerRefresh_t refresh_player;

    if (!slot || !g_gamedll) {
        return 0;
    }
    if (!StormHook_GetSlotLivePlayerIndex(slot, slot_index,
                                          &player_index,
                                          &is_computer)) {
        return 0;
    }
    player_id = slot->player_id;

    game_state = StormHook_ReadPtrSafe(base + OFF_GAME_STATE);
    if (!game_state) {
        HotJoin_Log("StormHook: live game prime skipped phase=%s pid=%u, CGameWar3 is NULL",
                    phase ? phase : "?",
                    (unsigned)player_id);
        return 0;
    }
    if (game_state != g_primed_live_game_state) {
        g_primed_live_game_state = game_state;
        g_primed_live_player_mask = 0;
    }

    bit = 1u << player_index;
    if (g_primed_live_player_mask & bit) {
        return 1;
    }

    player = StormHook_ReadPtrSafe(game_state + 88u + player_index * 4u);
    if (!player) {
        HotJoin_Log("StormHook: live game prime skipped phase=%s pid=%u computer=%u slot=%lu index=%lu, CPlayerWar3 is NULL game=0x%08lX",
                    phase ? phase : "?",
                    (unsigned)player_id,
                    (unsigned)is_computer,
                    (unsigned long)slot_index,
                    (unsigned long)player_index,
                    (unsigned long)game_state);
        return 0;
    }

    old_global_count = StormHook_ReadU32Safe(base + OFF_PLAYER_COUNT);
    old_game_count = StormHook_ReadU32Safe(game_state + 68u);
    old_race = StormHook_ReadU32Safe(player + 604u);
    old_color = StormHook_ReadU32Safe(player + 612u);
    old_controller = StormHook_ReadU32Safe(player + 616u);
    old_ai = StormHook_ReadU32Safe(player + 620u);
    old_slot_state = StormHook_ReadU32Safe(player + 624u);

    if (!is_computer && old_global_count < player_id) {
        StormHook_WriteU32Safe(base + OFF_PLAYER_COUNT, player_id);
    }
    if (old_game_count < expected_players) {
        StormHook_WriteU32Safe(game_state + 68u, expected_players);
    } else if (old_game_count < player_id) {
        StormHook_WriteU32Safe(game_state + 68u, player_id);
    }

    if (slot->color < 12) {
        StormHook_WriteU32Safe(player + 612u, slot->color);
    }
    StormHook_WriteU32Safe(player + 616u, is_computer ? 1u : 0u);
    StormHook_WriteU32Safe(player + 620u, is_computer ? slot->computer_type : 0u);
    StormHook_WriteU32Safe(player + 624u, 1);  /* PLAYER_SLOT_STATE_PLAYING */
    if (old_race == 0 || old_race == 0x60u) {
        StormHook_WriteU32Safe(player + 604u, slot->race ? slot->race : 0x20u);
    }

    assign_team = (GameAssignTeam_t)(base + OFF_GAME_ASSIGN_TEAM);
    refresh_player = (PlayerRefresh_t)(base + OFF_PLAYER_REFRESH);
    assign_team(game_state, slot->team, (int)player_index);
    refresh_player(player);

    g_primed_live_player_mask |= bit;
    HotJoin_Log("StormHook: live game player primed phase=%s pid=%u computer=%u slot=%lu index=%lu player=0x%08lX expected_players=%u global %lu->%lu game_count68 %lu->%lu color %lu->%lu controller %lu->%lu ai %lu->%lu slot_state %lu->%lu race 0x%02lX->0x%02lX team=%u",
                phase ? phase : "?",
                (unsigned)player_id,
                (unsigned)is_computer,
                (unsigned long)slot_index,
                (unsigned long)player_index,
                (unsigned long)player,
                (unsigned)expected_players,
                (unsigned long)old_global_count,
                (unsigned long)StormHook_ReadU32Safe(base + OFF_PLAYER_COUNT),
                (unsigned long)old_game_count,
                (unsigned long)StormHook_ReadU32Safe(game_state + 68u),
                (unsigned long)old_color,
                (unsigned long)StormHook_ReadU32Safe(player + 612u),
                (unsigned long)old_controller,
                (unsigned long)StormHook_ReadU32Safe(player + 616u),
                (unsigned long)old_ai,
                (unsigned long)StormHook_ReadU32Safe(player + 620u),
                (unsigned long)old_slot_state,
                (unsigned long)StormHook_ReadU32Safe(player + 624u),
                (unsigned long)old_race,
                (unsigned long)StormHook_ReadU32Safe(player + 604u),
                (unsigned)slot->team);
    return 1;
}

static int StormHook_PrimeLiveGamePlayersFromSlots(uintptr_t slots,
                                                   uint32_t slot_count,
                                                   uint8_t expected_players,
                                                   const char* phase,
                                                   StormHookLivePlayerRestore* restore,
                                                   int restore_cap,
                                                   int* out_restore_count) {
    int primed = 0;
    uint32_t used_mask = 0;

    if (out_restore_count) {
        *out_restore_count = 0;
    }
    if (!slots || slot_count == 0 || slot_count > MAX_TOTAL_SLOTS ||
        !StormHook_IsReadablePtr(slots, (size_t)slot_count * sizeof(SlotData))) {
        HotJoin_Log("StormHook: live game prime unavailable phase=%s slots=0x%08lX count=%lu expected_players=%u",
                    phase ? phase : "?",
                    (unsigned long)slots,
                    (unsigned long)slot_count,
                    (unsigned)expected_players);
        return 0;
    }

    if (expected_players == 0 || expected_players > MAX_TOTAL_SLOTS) {
        expected_players = (uint8_t)slot_count;
    }

    for (uint32_t i = 0; i < slot_count; i++) {
        const SlotData* slot = &((const SlotData*)slots)[i];
        uint32_t player_index;

        if (StormHook_GetSlotLivePlayerIndex(slot, i, &player_index, NULL)) {
            used_mask |= 1u << player_index;
        }

        if (StormHook_PrimeLiveGamePlayerFromSlot(slot, i, expected_players, phase)) {
            primed++;
        }
    }

    StormHook_NeutralizeUnusedLiveGamePlayers(used_mask, phase,
                                              restore, restore_cap,
                                              out_restore_count);
    return primed;
}

static int StormHook_ComputeApplyStartCounts(uintptr_t accepted_setup,
                                             uint32_t* out_live_players,
                                             uint32_t* out_live_slots,
                                             uint32_t* out_list,
                                             size_t out_list_count,
                                             uint32_t* out_cap,
                                             uint32_t* out_flags) {
    uintptr_t base = (uintptr_t)g_gamedll;
    uintptr_t game_state;
    uint32_t live_players = 0;
    uint32_t live_slots = 0;
    uint32_t cap;
    uint32_t flags = 0;
    BOOL include_ai;

    if (!g_gamedll || !out_live_players || !out_live_slots) {
        return 0;
    }

    game_state = StormHook_ReadPtrSafe(base + OFF_GAME_STATE);
    if (!game_state) {
        return 0;
    }

    if (accepted_setup && StormHook_IsReadablePtr(accepted_setup + 0x34u, 4)) {
        flags = StormHook_ReadU32Safe(accepted_setup + 0x34u);
    }
    include_ai = (flags & 0x00400010u) != 0;
    cap = StormHook_ReadU32Safe(game_state + 0x44u);
    if (cap == 0 || cap > 12) {
        cap = 12;
    }

    if (out_list && out_list_count > 0) {
        memset(out_list, 0, out_list_count * sizeof(out_list[0]));
    }

    for (uint32_t i = 0; i < 12; i++) {
        uintptr_t player = StormHook_ReadPtrSafe(game_state + 88u + i * 4u);
        uint32_t controller;

        if (!player) {
            continue;
        }
        controller = StormHook_ReadU32Safe(player + 616u);
        if (controller == 0 || controller == 1) {
            if (live_slots == cap) {
                break;
            }
            if (out_list && live_slots < out_list_count) {
                out_list[live_slots] = i;
            }
            live_slots++;
        }
    }

    live_players = live_slots;
    if (include_ai) {
        for (uint32_t i = 0; i < 12; i++) {
            uintptr_t player = StormHook_ReadPtrSafe(game_state + 88u + i * 4u);
            uint32_t controller;

            if (!player) {
                continue;
            }
            controller = StormHook_ReadU32Safe(player + 616u);
            if (controller == 5) {
                if (out_list && live_slots < out_list_count) {
                    out_list[live_slots] = i;
                }
                live_slots++;
            }
        }
    }

    *out_live_players = live_players;
    *out_live_slots = live_slots;
    if (out_cap) {
        *out_cap = cap;
    }
    if (out_flags) {
        *out_flags = flags;
    }
    return 1;
}

static int StormHook_BuildSyntheticSessionSetup(uint8_t* setup,
                                                int setup_size,
                                                const char* map_path,
                                                const char* game_name) {
    uint8_t decoded[96];
    int decoded_len = 0;
    int encoded_len;
    int num_slots;
    uint8_t layout;
    uint8_t num_players;
    uint32_t seed;

    if (!setup || setup_size < 0xb8) {
        return 0;
    }

    num_slots = StormHook_CopySyntheticSlots();
    if (num_slots <= 0) {
        return 0;
    }
    layout = g_inject.slot_layout;
    num_players = g_inject.num_player_slots ? g_inject.num_player_slots : (uint8_t)num_slots;
    if (num_players > (uint8_t)num_slots) {
        num_players = (uint8_t)num_slots;
    }
    seed = g_inject.random_seed ? g_inject.random_seed : GetTickCount();

    memset(setup, 0, (size_t)setup_size);
    StormHook_WriteLe32(setup + 0x00, 1);
    StormHook_WriteLe32(setup + 0x04, (uint32_t)num_slots);
    StormHook_WriteLe32(setup + 0x08, (uint32_t)(uintptr_t)g_synthetic_setup_slots);
    StormHook_WriteLe32(setup + 0x0c, seed);
    setup[0x10] = layout;
    setup[0x11] = num_players;

    StormHook_WriteLe32(setup + 0x20, seed);
    StormHook_WriteLe32(setup + 0x24, 0);
    StormHook_WriteLe32(setup + 0x28, 0);
    StormHook_WriteLe32(setup + 0x2c, 0);
    StormHook_WriteLe32(setup + 0xb0, (uint32_t)num_slots);
    StormHook_WriteLe32(setup + 0xb4, 0);

    decoded[decoded_len++] = 1;
    StormHook_WriteLe32(decoded + decoded_len, 0x00400010u);
    decoded_len += 4;
    StormHook_WriteLe16(decoded + decoded_len, 0);
    decoded_len += 2;
    StormHook_WriteLe16(decoded + decoded_len, 0);
    decoded_len += 2;
    StormHook_WriteLe32(decoded + decoded_len, seed);
    decoded_len += 4;
    decoded_len = StormHook_AppendSetupString(decoded, sizeof(decoded),
                                              decoded_len, map_path, 0x36);
    decoded_len = StormHook_AppendSetupString(decoded, sizeof(decoded),
                                              decoded_len, game_name, 0x10);
    if (decoded_len < 0 || decoded_len >= (int)sizeof(decoded)) {
        HotJoin_Log("StormHook: synthetic setup decoded stream full before layout len=%d",
                    decoded_len);
        return 0;
    }
    decoded[decoded_len++] = layout;

    encoded_len = StormHook_EncodeSetupStream(decoded, decoded_len,
                                              setup + 0x30, 0x80);
    if (encoded_len <= 0) {
        return 0;
    }

    return encoded_len;
}

static int StormHook_InstallSyntheticSetup(uintptr_t cnetdata, int session) {
    uint8_t setup[0xb8];
    uint8_t current_wrapper[0x160];
    char map_path[sizeof(g_observed_map_path)];
    char game_name[sizeof(g_broadcast.game_name)];
    uintptr_t session_setup;
    uintptr_t session_state_addr;
    uintptr_t current_setup;
    uintptr_t current_gate_addr;
    int encoded_len;
    int current_ok = 0;

    if (!Diag_EnableSyntheticSetup()) {
        HotJoin_Log("StormHook: synthetic setup refused; diagnostic mode '%s' disables synthetic setup",
                    Diag_ModeName());
        return 0;
    }

    if (!cnetdata || session < 0 || session > 1 ||
        !StormHook_IsReadablePtr(cnetdata, 0xac0)) {
        return 0;
    }

    StormHook_InitLocks();
    if (g_setup_lock_initialized) {
        EnterCriticalSection(&g_setup_lock);
    }
    if (g_observed_map_path_valid && g_observed_map_path[0]) {
        snprintf(map_path, sizeof(map_path), "%s", g_observed_map_path);
    } else if (g_broadcast.map_path[0]) {
        snprintf(map_path, sizeof(map_path), "%s", g_broadcast.map_path);
    } else {
        map_path[0] = '\0';
    }
    if (g_setup_lock_initialized) {
        LeaveCriticalSection(&g_setup_lock);
    }
    if (!map_path[0]) {
        HotJoin_Log("StormHook: synthetic setup refused; no observed/captured map path");
        return 0;
    }
    if (g_broadcast.game_name[0]) {
        snprintf(game_name, sizeof(game_name), "%s", g_broadcast.game_name);
    } else {
        game_name[0] = '\0';
    }
    if (!game_name[0]) {
        HotJoin_Log("StormHook: synthetic setup refused; no captured game name");
        return 0;
    }

    encoded_len = StormHook_BuildSyntheticSessionSetup(setup, sizeof(setup),
                                                       map_path, game_name);
    if (encoded_len <= 0) {
        HotJoin_Log("StormHook: synthetic setup build failed session=%d", session);
        return 0;
    }

    session_setup = cnetdata + 772u * (uint32_t)session + 0x13cu;
    session_state_addr = cnetdata + 772u * (uint32_t)session + 0x278u;
    current_setup = cnetdata + 0x960u;
    current_gate_addr = cnetdata + 0x614u;

    if (!StormHook_WriteDataSafe(session_setup, setup, sizeof(setup))) {
        HotJoin_Log("StormHook: synthetic setup write failed session=%d addr=0x%08lX",
                    session,
                    (unsigned long)session_setup);
        return 0;
    }
    if (StormHook_ReadU32Safe(session_state_addr) < 1) {
        StormHook_WriteU32Safe(session_state_addr, 1);
    }

#if HOTJOIN_ENABLE_SYNTHETIC_CURRENT_SETUP
    memset(current_wrapper, 0, sizeof(current_wrapper));
    StormHook_WriteLe32(current_wrapper + 0x00, 1);
    StormHook_WriteLe32(current_wrapper + 0x04, 0);
    StormHook_WriteLe32(current_wrapper + 0x08, 0);
    memcpy(current_wrapper + 0x0c, setup, sizeof(setup));

    if (StormHook_WriteDataSafe(current_setup, current_wrapper, sizeof(current_wrapper))) {
        current_ok = 1;
        if (StormHook_ReadU32Safe(current_gate_addr) < 1) {
            StormHook_WriteU32Safe(current_gate_addr, 1);
        }
    } else {
        HotJoin_Log("StormHook: synthetic current setup write failed session=%d addr=0x%08lX",
                    session,
                    (unsigned long)current_setup);
    }
#endif

#if HOTJOIN_ENABLE_HOTSTART_SETUP_TRACE
    StormHook_InstallHotstartSetupTrace();
#endif

    HotJoin_Log("StormHook: synthetic setup installed session=%d setup=0x%08lX current=0x%08lX current_src=0x%08lX current_ok=%d encoded=%d slots=%d seed=0x%08lX layout=%u players=%u observed_slotinfo=%d map='%s' observed_path=%d",
                session,
                (unsigned long)session_setup,
                (unsigned long)current_setup,
                (unsigned long)(current_setup + 0x0cu),
                current_ok,
                encoded_len,
                g_inject.num_slots,
                (unsigned long)g_inject.random_seed,
                (unsigned)g_inject.slot_layout,
                (unsigned)g_inject.num_player_slots,
                g_inject.observed_slotinfo_seed ? 1 : 0,
                map_path,
                g_observed_map_path_valid ? 1 : 0);
    return 1;
}

static void StormHook_LogSetupValidationSnapshot(int session) {
    uintptr_t cnetdata = StormHook_GetCNetData();
    uintptr_t session_base;
    uintptr_t session_setup;
    char setup_text[512];
    uint32_t local_session;
    uint32_t current_gate;
    uint32_t current0;
    uint32_t current1;
    uint32_t current2;
    uint32_t session_state;
    uint8_t b0;
    uint8_t b31;
    uint8_t b54;
    uint8_t b8a;
    int copy_session_ok;
    int rough_validate_ok;

    if (!cnetdata || !StormHook_IsReadablePtr(cnetdata, 0x970)) {
        HotJoin_Log("StormHook: setup-validation snapshot unavailable cnet=0x%08lX session=%d",
                    (unsigned long)cnetdata,
                    session);
        return;
    }

    local_session = StormHook_ReadU32Safe(cnetdata + 0x610);
    current_gate = StormHook_ReadU32Safe(cnetdata + 0x614);
    current0 = StormHook_ReadU32Safe(cnetdata + 0x960);
    current1 = StormHook_ReadU32Safe(cnetdata + 0x964);
    current2 = StormHook_ReadU32Safe(cnetdata + 0x968);

    if (session < 0 || session > 1) {
        HotJoin_Log("StormHook: setup-validation snapshot invalid session=%d cnet=0x%08lX local=%lu current_gate=%lu current_blob=%08lX/%08lX/%08lX",
                    session,
                    (unsigned long)cnetdata,
                    (unsigned long)local_session,
                    (unsigned long)current_gate,
                    (unsigned long)current0,
                    (unsigned long)current1,
                    (unsigned long)current2);
        return;
    }

    session_base = cnetdata + 772u * (uint32_t)session;
    session_setup = session_base + 0x13cu;
    session_state = StormHook_ReadU32Safe(session_base + 0x278u);
    b0 = StormHook_ReadU8Safe(session_setup);
    b31 = StormHook_ReadU8Safe(session_setup + 0x31u);
    b54 = StormHook_ReadU8Safe(session_setup + 0x54u);
    b8a = StormHook_ReadU8Safe(session_setup + 0x8au);
    copy_session_ok = (session_state >= 1u) &&
        StormHook_IsReadablePtr(session_setup, 0xb8u);
    rough_validate_ok = copy_session_ok &&
        b31 <= 2u &&
        b54 != 0u &&
        b8a != 0u;

    StormHook_FormatSetupBrief(session_setup, setup_text, sizeof(setup_text));
    HotJoin_Log("StormHook: setup-validation snapshot session=%d cnet=0x%08lX local=%lu current_gate=%lu current_blob=%08lX/%08lX/%08lX session_state=%lu copy_session_ok=%d rough_validate_ok=%d raw_b0=%u raw_b31=%u raw_b54=%u raw_b8a=%u %s",
                session,
                (unsigned long)cnetdata,
                (unsigned long)local_session,
                (unsigned long)current_gate,
                (unsigned long)current0,
                (unsigned long)current1,
                (unsigned long)current2,
                (unsigned long)session_state,
                copy_session_ok,
                rough_validate_ok,
                (unsigned)b0,
                (unsigned)b31,
                (unsigned)b54,
                (unsigned)b8a,
                setup_text);
}

static void StormHook_LogActionBlocks(const char* tag,
                                      int source_player,
                                      const void* data,
                                      size_t len) {
    size_t pos = 0;
    int blocks = 0;

    while (pos + 3 <= len && blocks < 4) {
        uint8_t pid = StormHook_ReadU8(data, len, pos);
        uint16_t action_len = StormHook_ReadU16(data, len, pos + 1);

        HotJoin_Log("StormHook: %s block[%d] source_pid=%d pid=%u action_len=%u first_action=0x%02X bytes_left=%lu",
                    tag ? tag : "action",
                    blocks,
                    source_player,
                    pid,
                    action_len,
                    StormHook_ReadU8(data, len, pos + 3),
                    (unsigned long)(len - pos));

        pos += 3u + action_len;
        blocks++;
        if (action_len == 0) {
            break;
        }
    }
}

static uintptr_t StormHook_FindActiveNetClient(uint32_t game_id) {
    uintptr_t base = (uintptr_t)g_gamedll;
    uintptr_t client;

    if (!g_gamedll) {
        return 0;
    }

    client = StormHook_ReadPtrSafe(base + OFF_NET_CLIENT_LIST);
    for (int i = 0; i < 16 && client; i++) {
        uint32_t id = StormHook_ReadU32Safe(client + 12);
        uint32_t state = StormHook_ReadU32Safe(client + 304);
        uintptr_t engine_net = StormHook_ReadPtrSafe(client + 88);
        uintptr_t next = StormHook_ReadPtrSafe(client + 8);

        if (engine_net && state >= 4 && (game_id == 0 || id == game_id)) {
            return client;
        }
        if (next == client) {
            break;
        }
        client = next;
    }

    return 0;
}

static uintptr_t StormHook_FindNetClientPlayer(uintptr_t client,
                                               uint8_t player_id) {
    uint32_t link_offset;
    uintptr_t player;

    if (!client || !player_id) {
        return 0;
    }

    link_offset = StormHook_ReadU32Safe(client + 276);
    player = StormHook_ReadPtrSafe(client + 284);

    for (int i = 0; i < 16 && player; i++) {
        uintptr_t next;

        if ((int32_t)(uint32_t)player <= 0 ||
            !StormHook_IsReadablePtr(player, 224)) {
            break;
        }
        if (StormHook_ReadU8Safe(player + 180) == player_id) {
            return player;
        }

        next = StormHook_ReadPtrSafe(player + link_offset + 4);
        if (next == player) {
            break;
        }
        player = next;
    }

    return 0;
}

static uintptr_t StormHook_CopyOfficialPlayerFromNetClient(uint8_t player_id,
                                                           uint8_t* out,
                                                           size_t out_len) {
    uintptr_t client;
    uintptr_t player;

    if (!out || out_len < 64) {
        return 0;
    }

    client = StormHook_FindActiveNetClient(0);
    player = StormHook_FindNetClientPlayer(client, player_id);
    if (!player || !StormHook_IsReadablePtr(player + 181, 64)) {
        memset(out, 0, out_len);
        return 0;
    }

    memcpy(out, (const void*)(player + 181), 64);
    return player;
}

static uint8_t StormHook_MapCNetDataPlayer(uintptr_t registry,
                                           uint8_t player_id) {
    CNetDataMapPlayer_t map_player;

    if (!g_gamedll || !registry || !StormHook_IsReadablePtr(registry, 76)) {
        return 0xFFu;
    }

    map_player = (CNetDataMapPlayer_t)((uintptr_t)g_gamedll +
                                       OFF_CNETDATA_MAP_PLAYER);
    return (uint8_t)map_player((void*)registry, player_id);
}

static uint8_t StormHook_EnsureCNetDataPlayer(void* cnetdata_ptr,
                                              int session,
                                              uint8_t player_id,
                                              uint8_t* out_before,
                                              uint8_t* out_after,
                                              uint8_t* out_added,
                                              uint8_t* out_assigned,
                                              uint8_t* out_wait_before,
                                              uint8_t* out_wait_after) {
    uintptr_t cnetdata = (uintptr_t)cnetdata_ptr;
    uintptr_t session_base;
    uintptr_t registry;
    uintptr_t net_player = 0;
    uint8_t official_player[64];
    uint8_t before = 0xFFu;
    uint8_t after = 0xFFu;
    uint8_t added = 0xFFu;
    uint8_t assigned = 0xFFu;
    uint8_t wait_before = 0xFFu;
    uint8_t wait_after = 0xFFu;
    uint8_t command_player;
    uint32_t session_state;

    if (!g_gamedll || !cnetdata || session < 0 || session > 1 ||
        player_id == 0 || player_id > 12) {
        goto done;
    }

    session_base = cnetdata + 772u * (uint32_t)session;
    registry = session_base + 656;
    if (!StormHook_IsReadablePtr(registry, 76)) {
        goto done;
    }

    before = StormHook_MapCNetDataPlayer(registry, player_id);
    after = before;
    command_player = (uint8_t)(player_id - 1u);

    if (after == 0xFFu) {
        CNetDataAddPlayer_t add_player =
            (CNetDataAddPlayer_t)((uintptr_t)g_gamedll +
                                  OFF_CNETDATA_ADD_PLAYER);
        net_player = StormHook_CopyOfficialPlayerFromNetClient(player_id,
                                                               official_player,
                                                               sizeof(official_player));
        if (net_player) {
            added = (uint8_t)add_player((void*)registry, player_id,
                                        (int)official_player);
            after = StormHook_MapCNetDataPlayer(registry, player_id);
        }
    }

    if ((after & 0x80u) != 0 && command_player < 12) {
        CNetDataSetPlayerId_t set_player_id =
            (CNetDataSetPlayerId_t)((uintptr_t)g_gamedll +
                                    OFF_CNETDATA_SET_PLAYER_ID);
        assigned = (uint8_t)set_player_id((void*)registry, (char)after,
                                          command_player);
        after = StormHook_MapCNetDataPlayer(registry, player_id);
    }

    session_state = StormHook_ReadU32Safe(session_base + 632);
    wait_before = StormHook_ReadU8Safe(session_base + 733);
    if (session_state >= 4 && wait_before != 0xFFu) {
        StormHook_WriteU8Safe(session_base + 733, 0xFFu);
    }
    wait_after = StormHook_ReadU8Safe(session_base + 733);

done:
    if (out_before) *out_before = before;
    if (out_after) *out_after = after;
    if (out_added) *out_added = added;
    if (out_assigned) *out_assigned = assigned;
    if (out_wait_before) *out_wait_before = wait_before;
    if (out_wait_after) *out_wait_after = wait_after;
    return after;
}

static void StormHook_ReadCNetDataStore(void* data_store,
                                        uintptr_t* out_data,
                                        uint32_t* out_len,
                                        uint32_t* out_pos,
                                        uint16_t* out_interval,
                                        uint8_t* out_first_pid,
                                        uint16_t* out_first_action_len,
                                        uint8_t* out_first_action) {
    uintptr_t store = (uintptr_t)data_store;
    uintptr_t data = 0;
    uint32_t len = 0;
    uint32_t pos = 0;
    uint16_t interval = 0;
    uint8_t first_pid = 0;
    uint16_t first_action_len = 0;
    uint8_t first_action = 0;

    if (store && StormHook_IsReadablePtr(store, 24)) {
        data = StormHook_ReadPtrSafe(store + 4);
        len = StormHook_ReadU32Safe(store + 16);
        pos = StormHook_ReadU32Safe(store + 20);
    }

    if (data && len >= 2 && StormHook_IsReadablePtr(data, len)) {
        interval = StormHook_ReadU16Safe(data);
        if (len >= 5) {
            first_pid = StormHook_ReadU8Safe(data + 2);
            first_action_len = StormHook_ReadU16Safe(data + 3);
            if (len >= 6) {
                first_action = StormHook_ReadU8Safe(data + 5);
            }
        }
    }

    if (out_data) *out_data = data;
    if (out_len) *out_len = len;
    if (out_pos) *out_pos = pos;
    if (out_interval) *out_interval = interval;
    if (out_first_pid) *out_first_pid = first_pid;
    if (out_first_action_len) *out_first_action_len = first_action_len;
    if (out_first_action) *out_first_action = first_action;
}

static int StormHook_MarkActiveHotjoinPlayers(int arraysize,
                                              void** arraydata,
                                              DWORD* arraydatabytes,
                                              DWORD* arrayplayerstatus) {
    int marked = 0;

    if (arraysize <= 0 || arraysize > 16 ||
        !arraydata || !arraydatabytes || !arrayplayerstatus) {
        return 0;
    }

    for (int i = 0; i < g_inject.inject_count; i++) {
        InjectContext* ctx = &g_inject.players[i];
        int index;

        if (!ctx->is_active || ctx->game_socket == INVALID_SOCKET ||
            ctx->assigned_pid == 0) {
            continue;
        }

        index = (int)ctx->assigned_pid - 1;
        if (index < 0 || index >= arraysize) {
            continue;
        }

        if (arraydatabytes[index] == 0) {
            arraydata[index] = g_receive_buffers[index];
        }
        arrayplayerstatus[index] = SNET_PS_CONNECTED |
                                   SNET_PS_ACTIVE |
                                   SNET_PS_TURN_ARRIVED;
        marked++;
    }

    return marked;
}

static void StormHook_FormatBytes(const uint8_t* data, DWORD len,
                                  char* out, size_t out_size) {
    DWORD limit;
    int pos = 0;

    if (!out || out_size == 0) return;
    out[0] = '\0';
    if (!data || len == 0) return;

    limit = len < 16 ? len : 16;
    for (DWORD i = 0; i < limit && pos < (int)out_size - 4; i++) {
        pos += snprintf(out + pos, out_size - (size_t)pos, "%02X ", data[i]);
    }
    if (len > limit && pos < (int)out_size - 5) {
        snprintf(out + pos, out_size - (size_t)pos, "...");
    }
}

static void StormHook_LogMessage(const char* name,
                                 int player_id,
                                 const void* data,
                                 DWORD databytes,
                                 BOOL ok,
                                 DWORD seen) {
    DWORD now = GetTickCount();
    BOOL should_log = FALSE;
    char head[96];

    if (seen <= 24 || now - g_last_message_log_tick >= 3000) {
        should_log = TRUE;
    }

    if (!should_log) {
        g_suppressed_message_logs++;
        return;
    }

    StormHook_FormatBytes((const uint8_t*)data, databytes, head, sizeof(head));
    HotJoin_Log("StormHook: %s player=%d len=%lu ok=%d seen=%lu suppressed=%lu data=%s",
                name,
                player_id,
                (unsigned long)databytes,
                ok ? 1 : 0,
                (unsigned long)seen,
                (unsigned long)g_suppressed_message_logs,
                head);
    g_last_message_log_tick = now;
    g_suppressed_message_logs = 0;
}

static BOOL WINAPI Hooked_SendTurn(void* data, DWORD databytes) {
    BOOL ok;
    int mirrored = 0;

    g_seen_sendturn++;

    ok = Real_SendTurn ? Real_SendTurn(data, databytes) : FALSE;

    if (data && databytes > 0 && databytes <= HOTJOIN_ACTION_QUEUE_SIZE) {
        mirrored = Inject_QueueHostAction((const uint8_t*)data, (uint16_t)databytes);
        if (mirrored > 0) {
            g_mirrored_sendturn += (DWORD)mirrored;
        }
    }

    StormHook_MaybeLog(databytes, ok, mirrored);
    return ok;
}

static BOOL WINAPI Hooked_SendMessage(int playerID, void* data, DWORD databytes) {
    BOOL ok;

    g_seen_sendmessage++;
    ok = Real_SendMessage ? Real_SendMessage(playerID, data, databytes) : FALSE;
    StormHook_LogMessage("SNetSendMessage", playerID, data, databytes,
                         ok, g_seen_sendmessage);
    return ok;
}

static int StormHook_QueueRouterActions(const uint8_t* data, int len) {
    int pos = 8;
    int queued = 0;

    if (!data || len < 8 || data[0] != W3GS_HEADER) {
        return 0;
    }
    if (data[1] != W3GS_INCOMING_ACTION &&
        data[1] != W3GS_INCOMING_ACTION2) {
        return 0;
    }

    while (pos + 3 <= len) {
        uint8_t player_id = data[pos];
        uint16_t action_len = *(const uint16_t*)(data + pos + 1);

        pos += 3;
        if (action_len == 0 || pos + action_len > len) {
            break;
        }

        queued += Inject_QueueRouterAction(player_id,
                                           data + pos,
                                           action_len);
        pos += action_len;
    }

    return queued;
}

int StormHook_SendIncomingActionToHost(uint8_t player_id,
                                       const uint8_t* action_data,
                                       uint16_t action_len,
                                       uint16_t interval_ms) {
    uint8_t action_block[1 + 2 + HOTJOIN_CLIENT_TURN_MAX_BYTES];
    uint8_t packet[4 + 2 + 2 + sizeof(action_block)];
    uint16_t block_len;
    int packet_len;
    int conn;
    int result;

    if (!Real_NetConnectionSend) {
        HotJoin_Log("StormHook: cannot push client action to host, NetConnectionSend hook is not ready");
        return 0;
    }
    conn = StormHook_GetLastNetConnection();
    if (!conn) {
        HotJoin_Log("StormHook: cannot push client action to host, no local NetConnection seen yet");
        return 0;
    }
    if (!action_data || action_len == 0) {
        return 0;
    }
    if (action_len > HOTJOIN_CLIENT_TURN_MAX_BYTES) {
        HotJoin_Log("StormHook: cannot push client action to host pid=%u action_len=%u too large",
                    player_id, action_len);
        return 0;
    }

    block_len = (uint16_t)(1 + 2 + action_len);
    action_block[0] = player_id;
    *(uint16_t*)(action_block + 1) = action_len;
    memcpy(action_block + 3, action_data, action_len);

    packet_len = Packets_BuildIncomingAction(packet, sizeof(packet),
                                             interval_ms,
                                             action_block, block_len);
    if (packet_len <= 0) {
        HotJoin_Log("StormHook: build push client action failed pid=%u action_len=%u block_len=%u",
                    player_id, action_len, block_len);
        return 0;
    }

    result = Real_NetConnectionSend(conn, (int)packet, packet_len);
    HotJoin_Log("StormHook: pushed client action to host pid=%u action_len=%u pkt_len=%d interval=%u conn=0x%08X result=%d",
                player_id, action_len, packet_len, interval_ms,
                (uintptr_t)conn, result);
    return result;
}

static int __fastcall Hooked_NetProviderAddGame(void* self,
                                                void* unused_edx,
                                                int a2,
                                                int a3,
                                                int a4,
                                                int a5,
                                                LPCRITICAL_SECTION lp,
                                                int a7,
                                                int a8,
                                                int a9,
                                                int a10,
                                                int a11,
                                                int a12,
                                                int a13) {
    char caller_text[MAX_PATH + 32];
    uintptr_t self_addr = (uintptr_t)self;
    uintptr_t info_addr = (uintptr_t)a8;
    uintptr_t expected_lp = StormHook_ReadPtrSafe(self_addr + 36);
    uint32_t expected_a7 = StormHook_ReadU32Safe(self_addr + 40);
    uint32_t used_games = StormHook_ReadU32Safe(self_addr + 1556);
    uint32_t max_games = StormHook_ReadU32Safe(self_addr + 1560);
    uint32_t info_slots = StormHook_ReadU32Safe(info_addr + 176);
    uint32_t info_tail_180 = StormHook_ReadU32Safe(info_addr + 180);
    uint32_t info_tail_184 = StormHook_ReadU32Safe(info_addr + 184);
    uint32_t info_tail_188 = StormHook_ReadU32Safe(info_addr + 188);
    uint32_t info_tail_192 = StormHook_ReadU32Safe(info_addr + 192);
    uint32_t info_tail_196 = StormHook_ReadU32Safe(info_addr + 196);
    uint32_t info0 = StormHook_ReadU32Safe(info_addr);
    uint32_t info4 = StormHook_ReadU32Safe(info_addr + 4);
    uint32_t key2 = StormHook_ReadU32Safe((uintptr_t)a2);
    uint32_t key3 = StormHook_ReadU32Safe((uintptr_t)a3);
    int early_mismatch = (!a12 &&
                          ((uintptr_t)lp != expected_lp ||
                           (uint32_t)a7 != expected_a7));
    int too_many_slots = info_slots > 16;
    int result;
    DWORD seen;

    (void)unused_edx;
    StormHook_FormatCaller(HOTJOIN_RETURN_ADDRESS(),
                           caller_text, sizeof(caller_text));

    result = Real_NetProviderAddGame ?
        Real_NetProviderAddGame(self, a2, a3, a4, a5, lp, a7, a8,
                                a9, a10, a11, a12, a13) :
        0;

    seen = ++g_seen_net_provider_add_game;
    if (result == 0 || seen <= 16 || early_mismatch || too_many_slots) {
        HotJoin_Log("StormHook: NetProviderAddGame caller=%s self=0x%08X result=%d a2=0x%08X[%08lX] a3=0x%08X[%08lX] a4=0x%08X a5=0x%08X lp=0x%08X exp_lp=0x%08X a7=0x%08X exp_a7=0x%08lX a8=0x%08X info0=0x%08lX info4=0x%08lX info_slots=%lu info180=%lu info184=%lu info188=%lu info192=%lu info196=%lu a9=0x%08X a10=0x%08X a11=0x%08X a12=0x%08X a13=0x%08X used=%lu max=%lu mismatch=%d too_many=%d seen=%lu",
                    caller_text,
                    (uintptr_t)self,
                    result,
                    (uintptr_t)a2,
                    (unsigned long)key2,
                    (uintptr_t)a3,
                    (unsigned long)key3,
                    (uintptr_t)a4,
                    (uintptr_t)a5,
                    (uintptr_t)lp,
                    expected_lp,
                    (uintptr_t)a7,
                    (unsigned long)expected_a7,
                    (uintptr_t)a8,
                    (unsigned long)info0,
                    (unsigned long)info4,
                    (unsigned long)info_slots,
                    (unsigned long)info_tail_180,
                    (unsigned long)info_tail_184,
                    (unsigned long)info_tail_188,
                    (unsigned long)info_tail_192,
                    (unsigned long)info_tail_196,
                    (uintptr_t)a9,
                    (uintptr_t)a10,
                    (uintptr_t)a11,
                    (uintptr_t)a12,
                    (uintptr_t)a13,
                    (unsigned long)used_games,
                    (unsigned long)max_games,
                    early_mismatch,
                    too_many_slots,
                    (unsigned long)seen);
    }

    return result;
}

static void __fastcall Hooked_NetProviderLeave(void* self,
                                               void* unused_edx,
                                               int reason,
                                               int notify,
                                               int aux) {
    char caller_text[MAX_PATH + 32];

    (void)unused_edx;
    StormHook_FormatCaller(HOTJOIN_RETURN_ADDRESS(),
                           caller_text, sizeof(caller_text));
    HotJoin_Log("StormHook: NetProviderLeave caller=%s self=0x%08X reason=%d notify=%d aux=0x%08X active_client=0x%08lX provider=0x%08lX",
                caller_text,
                (uintptr_t)self,
                reason,
                notify,
                (uintptr_t)aux,
                (unsigned long)StormHook_ReadU32Safe((uintptr_t)self + 696),
                (unsigned long)StormHook_ReadU32Safe((uintptr_t)self + 692));

    if (Real_NetProviderLeave) {
        Real_NetProviderLeave(self, reason, (char)notify, aux);
    }
}

static int __fastcall Hooked_NetProviderLeaveRequest(int reason,
                                                     int aux1,
                                                     int aux2) {
    char caller_text[MAX_PATH + 32];
    int result;

    StormHook_FormatCaller(HOTJOIN_RETURN_ADDRESS(),
                           caller_text, sizeof(caller_text));
    HotJoin_Log("StormHook: NetProviderLeaveRequest caller=%s reason=%d aux1=0x%08X aux2=0x%08X",
                caller_text,
                reason,
                (uintptr_t)aux1,
                (uintptr_t)aux2);

    result = Real_NetProviderLeaveRequest ?
        Real_NetProviderLeaveRequest(reason, aux1, aux2) :
        0;
    HotJoin_Log("StormHook: NetProviderLeaveRequest result=%d reason=%d caller=%s",
                result, reason, caller_text);
    return result;
}

static int __fastcall Hooked_CNetDataLeaveRequest(int reason,
                                                  int notify,
                                                  int session) {
    char caller_text[MAX_PATH + 32];
    void* caller = HOTJOIN_RETURN_ADDRESS();
    uintptr_t caller_offset = 0;
    uintptr_t cnetdata;
    uint32_t local_session = 0xFFFFFFFFu;
    uint32_t state0 = 0;
    uint32_t state1 = 0;
    uint32_t arg_state = 0;
    int result;

    StormHook_FormatCaller(caller, caller_text, sizeof(caller_text));
    if (g_gamedll &&
        (uintptr_t)caller >= (uintptr_t)g_gamedll &&
        (uintptr_t)caller < (uintptr_t)g_gamedll + 0x900000u) {
        caller_offset = (uintptr_t)caller - (uintptr_t)g_gamedll;
    }
    cnetdata = StormHook_GetCNetData();
    if (cnetdata && StormHook_IsReadablePtr(cnetdata, 1556)) {
        local_session = StormHook_ReadU32Safe(cnetdata + 1552);
        state0 = StormHook_ReadU32Safe(cnetdata + 632);
        state1 = StormHook_ReadU32Safe(cnetdata + 772 + 632);
        if (session >= 0 && session <= 1) {
            arg_state = StormHook_ReadU32Safe(cnetdata +
                                              772u * (uint32_t)session +
                                              632);
        }
    }

    HotJoin_Log("StormHook: CNetDataLeaveRequest caller=%s reason=%d notify=%d session=%d cnet=0x%08X local=%lu arg_state=%lu state0=%lu state1=%lu",
                caller_text,
                reason,
                notify,
                session,
                (uintptr_t)cnetdata,
                (unsigned long)local_session,
                (unsigned long)arg_state,
                (unsigned long)state0,
                (unsigned long)state1);

    if (reason == 7 &&
        caller_offset != OFF_CNETGLUE_GAMESETUP_JOIN_FAIL_RET) {
        /* Exiting game to menu: reset .w3z checkpoint state and hide LAN broadcast */
        g_host_unpacked_seq = 0;
        g_w3z_checkpoint_requested = 0;
        g_w3z_checkpoint_ready = FALSE;
        g_join_host_ip = 0;
        g_join_w3z_prng_pending = FALSE;
        if (g_broadcast.status != HOTJOIN_STATUS_HIDDEN) {
            Broadcast_SetStatus(HOTJOIN_STATUS_HIDDEN);
            g_hotjoin.state = HOTJOIN_STATE_DISABLED;
            HotJoin_Log("StormHook: hid LAN broadcast on game exit (caller=%s)", caller_text);
        }
    }

    if (reason == 7 &&
        notify == 0 &&
        caller_offset == OFF_CNETGLUE_GAMESETUP_JOIN_FAIL_RET) {
        int synthetic_installed = 0;
        g_suppressed_setup_validation_tick = GetTickCount();
        StormHook_LogSetupValidationSnapshot(session);
#if HOTJOIN_ENABLE_SYNTHETIC_SETUP
        if (StormHook_InstallSyntheticSetup(cnetdata, session)) {
            synthetic_installed = 1;
            StormHook_LogSetupValidationSnapshot(session);
        }
#endif
#if HOTJOIN_ENABLE_SETUP_FAIL_FALLTHROUGH
        StormHook_PatchSetupJoinFailContinue();
#endif
        if (synthetic_installed) {
            HotJoin_Log("StormHook: CNetDataLeaveRequest suppressed setup-validation leave caller=%s reason=%d session=%d state0=%lu state1=%lu",
                        caller_text,
                        reason,
                        session,
                        (unsigned long)state0,
                        (unsigned long)state1);
            return 1;
        }
        HotJoin_Log("StormHook: setup-validation leave not suppressed; synthetic setup unavailable caller=%s reason=%d session=%d",
                    caller_text,
                    reason,
                    session);
    }

    result = Real_CNetDataLeaveRequest ?
        Real_CNetDataLeaveRequest(reason, notify, session) :
        0;
    HotJoin_Log("StormHook: CNetDataLeaveRequest result=%d reason=%d session=%d caller=%s",
                result,
                reason,
                session,
                caller_text);
    return result;
}

static int __stdcall Hooked_CNetGlueBuildSetupForStart(int mode) {
    char caller_text[MAX_PATH + 32];
    void* caller = HOTJOIN_RETURN_ADDRESS();
    uintptr_t caller_offset = 0;
    uintptr_t cnetdata = 0;
    uint32_t saved_local = 0xFFFFFFFFu;
    uint32_t saved_setup_gate = 0xFFFFFFFFu;
    uint32_t setup_blob0 = 0;
    uint32_t setup_blob1 = 0;
    uint32_t setup_blob2 = 0;
    uint32_t state0 = 0;
    uint32_t state1 = 0;
    DWORD now = GetTickCount();
    DWORD age = g_suppressed_setup_validation_tick ?
        now - g_suppressed_setup_validation_tick :
        0xFFFFFFFFu;
    BOOL guarded_start;
    BOOL patched_local = FALSE;
    BOOL patched_setup_gate = FALSE;
    int result;

    StormHook_FormatCaller(caller, caller_text, sizeof(caller_text));
    if (g_gamedll &&
        (uintptr_t)caller >= (uintptr_t)g_gamedll &&
        (uintptr_t)caller < (uintptr_t)g_gamedll + 0x900000u) {
        caller_offset = (uintptr_t)caller - (uintptr_t)g_gamedll;
    }
    guarded_start = (mode == 3 || mode == 6) &&
        g_suppressed_setup_validation_tick != 0 &&
        age <= 120000u &&
        caller_offset >= 0x5C4030u &&
        caller_offset <= 0x5C40D5u;

    if (guarded_start) {
        cnetdata = StormHook_GetCNetData();
        if (cnetdata && StormHook_IsReadablePtr(cnetdata, 1560)) {
            saved_local = StormHook_ReadU32Safe(cnetdata + 1552);
            saved_setup_gate = StormHook_ReadU32Safe(cnetdata + 1556);
            setup_blob0 = StormHook_ReadU32Safe(cnetdata + 0x960);
            setup_blob1 = StormHook_ReadU32Safe(cnetdata + 0x964);
            setup_blob2 = StormHook_ReadU32Safe(cnetdata + 0x968);
            state0 = StormHook_ReadU32Safe(cnetdata + 632);
            state1 = StormHook_ReadU32Safe(cnetdata + 772 + 632);
            if (saved_local != 1 &&
                StormHook_WriteU32Safe(cnetdata + 1552, 1)) {
                patched_local = TRUE;
            }
            if (saved_setup_gate < 1 &&
                StormHook_WriteU32Safe(cnetdata + 1556, 1)) {
                patched_setup_gate = TRUE;
            }
            HotJoin_Log("StormHook: CNetGlueBuildSetupForStart temp setup gates caller=%s mode=%d local=%lu%s setup_gate=%lu%s state0=%lu state1=%lu setup_blob=%08lX/%08lX/%08lX age=%lu",
                        caller_text,
                        mode,
                        (unsigned long)saved_local,
                        patched_local ? "->1" : "",
                        (unsigned long)saved_setup_gate,
                        patched_setup_gate ? "->1" : "",
                        (unsigned long)state0,
                        (unsigned long)state1,
                        (unsigned long)setup_blob0,
                        (unsigned long)setup_blob1,
                        (unsigned long)setup_blob2,
                        (unsigned long)age);
        }
    }

    result = Real_CNetGlueBuildSetupForStart ?
        Real_CNetGlueBuildSetupForStart(mode) :
        0;

    if (patched_local) {
        StormHook_WriteU32Safe(cnetdata + 1552, saved_local);
    }
    if (patched_setup_gate) {
        StormHook_WriteU32Safe(cnetdata + 1556, saved_setup_gate);
    }
    if (patched_local || patched_setup_gate) {
        HotJoin_Log("StormHook: CNetGlueBuildSetupForStart temp setup restore caller=%s mode=%d result=%d local=%lu setup_gate=%lu",
                    caller_text,
                    mode,
                    result,
                    (unsigned long)saved_local,
                    (unsigned long)saved_setup_gate);
    }

    if (guarded_start && result != 0) {
        g_suppressed_setup_validation_tick = 0;
    }

    if (mode == 6 || result == 0 || guarded_start) {
        HotJoin_Log("StormHook: CNetGlueBuildSetupForStart caller=%s result=%d mode=%d age=%lu suppressed_tick=%lu",
                    caller_text,
                    result,
                    mode,
                    (unsigned long)age,
                    (unsigned long)g_suppressed_setup_validation_tick);
    }
    return result;
}

static int __fastcall Hooked_CNetDataCopySessionSetup(void* setup,
                                                      int session) {
    char caller_text[MAX_PATH + 32];
    char setup_text[512];
    void* caller = HOTJOIN_RETURN_ADDRESS();
    uintptr_t caller_offset = StormHook_GameDllOffset(caller);
    int result;

    result = Real_CNetDataCopySessionSetup ?
        Real_CNetDataCopySessionSetup(setup, session) :
        0;

    if (StormHook_IsSetupTraceCaller(caller_offset) || result == 0) {
        StormHook_FormatCaller(caller, caller_text, sizeof(caller_text));
        StormHook_FormatSetupBrief((uintptr_t)setup,
                                   setup_text, sizeof(setup_text));
        HotJoin_Log("StormHook: CNetDataCopySessionSetup caller=%s result=%d session=%d %s",
                    caller_text, result, session, setup_text);
    }
    return result;
}

static int __fastcall Hooked_CNetDataCopyCurrentSetup(void* setup,
                                                      void* unused_edx) {
    char caller_text[MAX_PATH + 32];
    char before_text[512];
    char after_text[512];
    void* caller = HOTJOIN_RETURN_ADDRESS();
    uintptr_t caller_offset = StormHook_GameDllOffset(caller);
    uintptr_t cnetdata = StormHook_GetCNetData();
    uint32_t local_session = 0xFFFFFFFFu;
    uint32_t setup_gate = 0xFFFFFFFFu;
    uint32_t blob0 = 0;
    uint32_t blob1 = 0;
    uint32_t blob2 = 0;
    int result;
    BOOL trace;

    (void)unused_edx;
    trace = StormHook_IsSetupTraceCaller(caller_offset) ||
        g_suppressed_setup_validation_tick != 0;

    if (trace) {
        StormHook_FormatSetupBrief((uintptr_t)setup,
                                   before_text, sizeof(before_text));
    }

    if (cnetdata && StormHook_IsReadablePtr(cnetdata, 0x970)) {
        local_session = StormHook_ReadU32Safe(cnetdata + 0x610);
        setup_gate = StormHook_ReadU32Safe(cnetdata + 0x614);
        blob0 = StormHook_ReadU32Safe(cnetdata + 0x960);
        blob1 = StormHook_ReadU32Safe(cnetdata + 0x964);
        blob2 = StormHook_ReadU32Safe(cnetdata + 0x968);
    }

    result = Real_CNetDataCopyCurrentSetup ?
        Real_CNetDataCopyCurrentSetup(setup) :
        0;

    if (trace || result == 0) {
        StormHook_FormatCaller(caller, caller_text, sizeof(caller_text));
        StormHook_FormatSetupBrief((uintptr_t)setup,
                                   after_text, sizeof(after_text));
        HotJoin_Log("StormHook: CNetDataCopyCurrentSetup caller=%s result=%d cnet=0x%08lX local=%lu setup_gate=%lu blob=%08lX/%08lX/%08lX before=[%s] after=[%s]",
                    caller_text,
                    result,
                    (unsigned long)cnetdata,
                    (unsigned long)local_session,
                    (unsigned long)setup_gate,
                    (unsigned long)blob0,
                    (unsigned long)blob1,
                    (unsigned long)blob2,
                    trace ? before_text : "-",
                    after_text);
    }
    return result;
}

static int __fastcall Hooked_CNetGlueCopyValidateSetup(void* dst,
                                                       void* src) {
    char caller_text[MAX_PATH + 32];
    char dst_text[512];
    char src_text[512];
    void* caller = HOTJOIN_RETURN_ADDRESS();
    uintptr_t caller_offset = StormHook_GameDllOffset(caller);
    int result;

    result = Real_CNetGlueCopyValidateSetup ?
        Real_CNetGlueCopyValidateSetup(dst, src) :
        0;

    if (StormHook_IsSetupTraceCaller(caller_offset) || result == 0) {
        StormHook_FormatCaller(caller, caller_text, sizeof(caller_text));
        StormHook_FormatSetupBrief((uintptr_t)dst, dst_text, sizeof(dst_text));
        StormHook_FormatSetupBrief((uintptr_t)src, src_text, sizeof(src_text));
        HotJoin_Log("StormHook: CNetGlueCopyValidateSetup caller=%s result=%d dst=[%s] src=[%s]",
                    caller_text, result, dst_text, src_text);
    }
    return result;
}

static int __fastcall Hooked_CNetGlueValidateSlotLayout(void* setup,
                                                        void* desc) {
    char caller_text[MAX_PATH + 32];
    char setup_text[512];
    void* caller = HOTJOIN_RETURN_ADDRESS();
    uintptr_t caller_offset = StormHook_GameDllOffset(caller);
    int result;

    result = Real_CNetGlueValidateSlotLayout ?
        Real_CNetGlueValidateSlotLayout(setup, desc) :
        0;

    if (StormHook_IsSetupTraceCaller(caller_offset) ||
        g_suppressed_setup_validation_tick != 0 ||
        result == 0) {
        StormHook_FormatCaller(caller, caller_text, sizeof(caller_text));
        StormHook_FormatSetupBrief((uintptr_t)setup,
                                   setup_text, sizeof(setup_text));
        HotJoin_Log("StormHook: CNetGlueValidateSlotLayout caller=%s result=%d desc=0x%08lX %s",
                    caller_text,
                    result,
                    (unsigned long)(uintptr_t)desc,
                    setup_text);
    }
    return result;
}

static int __fastcall Hooked_CNetGlueFinalSetupCheck(void* setup,
                                                     void* unused_edx) {
    char caller_text[MAX_PATH + 32];
    char setup_text[512];
    void* caller = HOTJOIN_RETURN_ADDRESS();
    uintptr_t caller_offset = StormHook_GameDllOffset(caller);
    int result;

    (void)unused_edx;
    result = Real_CNetGlueFinalSetupCheck ?
        Real_CNetGlueFinalSetupCheck(setup) :
        0;

    if (StormHook_IsSetupTraceCaller(caller_offset) || result == 0) {
        StormHook_FormatCaller(caller, caller_text, sizeof(caller_text));
        StormHook_FormatSetupBrief((uintptr_t)setup,
                                   setup_text, sizeof(setup_text));
        HotJoin_Log("StormHook: CNetGlueFinalSetupCheck caller=%s result=%d %s",
                    caller_text, result, setup_text);
    }
    return result;
}

static int __fastcall Hooked_CNetGlueApplySetupToGame(void* setup,
                                                      void* unused_edx) {
    char caller_text[MAX_PATH + 32];
    char setup_text[512];
    void* caller = HOTJOIN_RETURN_ADDRESS();
    uintptr_t caller_offset = StormHook_GameDllOffset(caller);
    int result;

    (void)unused_edx;
    result = Real_CNetGlueApplySetupToGame ?
        Real_CNetGlueApplySetupToGame(setup) :
        0;

    if (StormHook_IsSetupTraceCaller(caller_offset) || result == 0) {
        StormHook_FormatCaller(caller, caller_text, sizeof(caller_text));
        StormHook_FormatSetupBrief((uintptr_t)setup,
                                   setup_text, sizeof(setup_text));
        HotJoin_Log("StormHook: CNetGlueApplySetupToGame caller=%s result=%d %s",
                    caller_text, result, setup_text);
    }
    return result;
}

static int __fastcall Hooked_CNetGlueInitSetupFromGame(void* setup,
                                                       void* unused_edx) {
    char caller_text[MAX_PATH + 32];
    char setup_text[512];
    void* caller = HOTJOIN_RETURN_ADDRESS();
    uintptr_t caller_offset = StormHook_GameDllOffset(caller);
    int result;

    (void)unused_edx;
    result = Real_CNetGlueInitSetupFromGame ?
        Real_CNetGlueInitSetupFromGame(setup) :
        0;

    if (StormHook_IsSetupTraceCaller(caller_offset) || result == 0) {
        StormHook_FormatCaller(caller, caller_text, sizeof(caller_text));
        StormHook_FormatSetupBrief((uintptr_t)setup,
                                   setup_text, sizeof(setup_text));
        HotJoin_Log("StormHook: CNetGlueInitSetupFromGame caller=%s result=%d %s",
                    caller_text, result, setup_text);
    }
    return result;
}

static int StormHook_ReadSafeUtf8Name(uintptr_t addr, char* out, size_t cap) {
    size_t i = 0;

    if (!out || cap < 2) return 0;
    out[0] = '\0';
    if (!addr || !StormHook_IsReadablePtr(addr, 2u)) return 0;

    while (i + 1 < cap) {
        if (!StormHook_IsReadablePtr(addr + i, 1u)) {
            out[0] = '\0';
            return 0;
        }
        unsigned char ch = *(const unsigned char*)(addr + i);
        if (ch == 0) break;
        if (ch < 0x20u || ch == 0x7Fu) {
            out[0] = '\0';
            return 0;
        }
        out[i++] = (char)ch;
    }
    if (i == 0 || i + 1 >= cap) {
        out[0] = '\0';
        return 0;
    }
    out[i] = '\0';
    return (int)i;
}

static int __fastcall Hooked_CNetGlueApplyStartSetup(void* setup,
                                                     void* unused_edx,
                                                     int mode,
                                                     int accepted_setup) {
    char caller_text[MAX_PATH + 32];
    char setup_before[512];
    char setup_after[512];
    char accepted_text[512];
    void* caller = HOTJOIN_RETURN_ADDRESS();
    uintptr_t caller_offset = StormHook_GameDllOffset(caller);
    uintptr_t setup_addr = (uintptr_t)setup;
    uintptr_t accepted_addr = (uintptr_t)accepted_setup;
    DWORD now = GetTickCount();
    DWORD age = g_suppressed_setup_validation_tick ?
        now - g_suppressed_setup_validation_tick :
        0xFFFFFFFFu;
    BOOL guarded_start = (mode == 3 || mode == 6) &&
        g_suppressed_setup_validation_tick != 0 &&
        age <= 120000u;
    uint32_t gen_count = 0;
    uintptr_t gen_slots = 0;
    uint8_t gen_layout = 0;
    uint8_t gen_players = 0;
    uint32_t acc_count = 0;
    uintptr_t acc_slots = 0;
    uint8_t acc_layout = 0;
    uint8_t acc_players = 0;
    BOOL adopted = FALSE;
    int primed_players = 0;
    uint32_t live_players = 0xFFFFFFFFu;
    uint32_t live_slots = 0xFFFFFFFFu;
    uint32_t live_list[12] = {0};
    uint32_t live_cap = 0xFFFFFFFFu;
    uint32_t live_flags = 0;
    int live_counts_ok = 0;
    StormHookLivePlayerRestore live_restore[12];
    int live_restore_count = 0;
    int live_restored_players = 0;
    int result;

    (void)unused_edx;
    memset(live_restore, 0, sizeof(live_restore));
    if (guarded_start &&
        setup_addr && StormHook_IsReadablePtr(setup_addr, 0x14) &&
        accepted_addr && StormHook_IsReadablePtr(accepted_addr, 0x14)) {
        gen_count = StormHook_ReadU32Safe(setup_addr + 0x04);
        gen_slots = StormHook_ReadPtrSafe(setup_addr + 0x08);
        gen_layout = StormHook_ReadU8Safe(setup_addr + 0x10);
        gen_players = StormHook_ReadU8Safe(setup_addr + 0x11);

        acc_count = StormHook_ReadU32Safe(accepted_addr + 0x04);
        acc_slots = StormHook_ReadPtrSafe(accepted_addr + 0x08);
        acc_layout = StormHook_ReadU8Safe(accepted_addr + 0x10);
        acc_players = StormHook_ReadU8Safe(accepted_addr + 0x11);

#if HOTJOIN_ENABLE_APPLY_START_ADOPT_ACCEPTED
        if (acc_count > 0 && acc_count <= MAX_TOTAL_SLOTS &&
            acc_players > 0 && acc_players <= MAX_TOTAL_SLOTS &&
            acc_slots &&
            StormHook_IsReadablePtr(acc_slots, (size_t)acc_count * sizeof(SlotData))) {
            StormHook_WriteU32Safe(setup_addr + 0x04, acc_count);
            StormHook_WriteU32Safe(setup_addr + 0x08, (uint32_t)acc_slots);
            StormHook_WriteU8Safe(setup_addr + 0x10, acc_layout);
            StormHook_WriteU8Safe(setup_addr + 0x11, acc_players);
            adopted = TRUE;
        }
#endif
        if (acc_count > 0 && acc_count <= MAX_TOTAL_SLOTS && acc_slots) {
            primed_players =
                StormHook_PrimeLiveGamePlayersFromSlots(acc_slots,
                                                        acc_count,
                                                        acc_players,
                                                        "apply_start",
                                                        live_restore,
                                                        (int)(sizeof(live_restore) / sizeof(live_restore[0])),
                                                        &live_restore_count);
        }
#if HOTJOIN_ENABLE_APPLY_START_COMPUTE_TRACE
        live_counts_ok =
            StormHook_ComputeApplyStartCounts(accepted_addr,
                                              &live_players,
                                              &live_slots,
                                              live_list,
                                              sizeof(live_list) / sizeof(live_list[0]),
                                              &live_cap,
                                              &live_flags);
#endif
    }

    if (guarded_start) {
        HotJoin_Log("StormHook: CNetGlueApplyStartSetup pre-real mode=%d age=%lu adopted=%d primed_players=%d live_counts_ok=%d live_players=%lu live_slots=%lu live_cap=%lu live_flags=0x%08lX live_list=%lu/%lu/%lu/%lu accepted_count=%lu/%u",
                    mode,
                    (unsigned long)age,
                    adopted ? 1 : 0,
                    primed_players,
                    live_counts_ok,
                    (unsigned long)live_players,
                    (unsigned long)live_slots,
                    (unsigned long)live_cap,
                    (unsigned long)live_flags,
                    (unsigned long)live_list[0],
                    (unsigned long)live_list[1],
                    (unsigned long)live_list[2],
                    (unsigned long)live_list[3],
                    (unsigned long)acc_count,
                    (unsigned)acc_players);
    }

    result = Real_CNetGlueApplyStartSetup ?
        Real_CNetGlueApplyStartSetup(setup, unused_edx, mode, accepted_setup) :
        0;
    if (!guarded_start && result && (mode == 3 || mode == 6)) {
        char lobby_game_name[128];
        char lobby_map_path[260];
        StormHook_ObserveStartSetup(setup_addr, mode);
        if (mode == 3 &&
            StormHook_ReadSafeUtf8Name(accepted_addr,
                                       lobby_game_name,
                                       sizeof(lobby_game_name)) > 0) {
            Broadcast_SetGameName(lobby_game_name);
            HotJoin_Log("StormHook: captured lobby game_name='%s' from CNetGlueApplyStartSetup",
                        lobby_game_name);
        }
        if (mode == 3 &&
            StormHook_IsReadablePtr(accepted_addr + 0x3Cu, 0x18u) &&
            StormHook_ReadSafeUtf8Name(accepted_addr + 0x54u,
                                       lobby_map_path,
                                       sizeof(lobby_map_path)) > 0 &&
            (strstr(lobby_map_path, ".w3x") || strstr(lobby_map_path, ".w3m") ||
             strstr(lobby_map_path, ".W3X") || strstr(lobby_map_path, ".W3M"))) {
            uint32_t map_xoro = StormHook_ReadU32Safe(accepted_addr + 0x3Cu);
            uint32_t map_sha1[5];
            memcpy(map_sha1, (const void*)(accepted_addr + 0x40u), 20);
            Broadcast_SetMapInfo(lobby_map_path, 0, map_xoro);
            Broadcast_SetMapCheckData(lobby_map_path, map_xoro, (const uint8_t*)map_sha1);
            HotJoin_Log("StormHook: captured lobby map='%s' xoro=0x%08lX sha1=%08lX%08lX%08lX%08lX%08lX",
                        lobby_map_path,
                        (unsigned long)map_xoro,
                        (unsigned long)map_sha1[0],
                        (unsigned long)map_sha1[1],
                        (unsigned long)map_sha1[2],
                        (unsigned long)map_sha1[3],
                        (unsigned long)map_sha1[4]);
        }
    }
    live_restored_players =
        StormHook_RestoreLiveGamePlayers(live_restore,
                                         live_restore_count,
                                         "apply_start");

    if (StormHook_IsSetupTraceCaller(caller_offset) ||
        g_suppressed_setup_validation_tick != 0 ||
        result == 0) {
        StormHook_FormatCaller(caller, caller_text, sizeof(caller_text));
        StormHook_FormatSetupBrief((uintptr_t)setup,
                                   setup_after, sizeof(setup_after));
        StormHook_FormatSetupBrief((uintptr_t)accepted_setup,
                                   accepted_text, sizeof(accepted_text));
        if (guarded_start) {
            StormHook_FormatSetupBrief(setup_addr,
                                       setup_before, sizeof(setup_before));
            HotJoin_Log("StormHook: CNetGlueApplyStartSetup caller=%s result=%d mode=%d age=%lu adopted=%d primed_players=%d restored=%d live_counts_ok=%d live_players=%lu live_slots=%lu live_cap=%lu live_flags=0x%08lX live_list=%lu/%lu/%lu/%lu before_count=%lu/%u before_slots=0x%08lX before_layout=%u accepted_count=%lu/%u accepted_slots=0x%08lX accepted_layout=%u generated=[%s] accepted=[%s]",
                        caller_text,
                        result,
                        mode,
                        (unsigned long)age,
                        adopted ? 1 : 0,
                        primed_players,
                        live_restored_players,
                        live_counts_ok,
                        (unsigned long)live_players,
                        (unsigned long)live_slots,
                        (unsigned long)live_cap,
                        (unsigned long)live_flags,
                        (unsigned long)live_list[0],
                        (unsigned long)live_list[1],
                        (unsigned long)live_list[2],
                        (unsigned long)live_list[3],
                        (unsigned long)gen_count,
                        (unsigned)gen_players,
                        (unsigned long)gen_slots,
                        (unsigned)gen_layout,
                        (unsigned long)acc_count,
                        (unsigned)acc_players,
                        (unsigned long)acc_slots,
                        (unsigned)acc_layout,
                        setup_before,
                        accepted_text);
        } else {
            HotJoin_Log("StormHook: CNetGlueApplyStartSetup caller=%s result=%d mode=%d generated=[%s] accepted=[%s]",
                        caller_text,
                        result,
                        mode,
                        setup_after,
                        accepted_text);
        }
    }
    return result;
}

static void StormHook_InstallHotstartSetupTrace(void) {
    if (!g_gamedll) {
        return;
    }

    if (!g_cnetdata_copy_session_setup_inline.installed &&
        StormHook_InstallInline(&g_cnetdata_copy_session_setup_inline,
                                (uint8_t*)g_gamedll + OFF_CNETDATA_COPY_SESSION_SETUP,
                                Hooked_CNetDataCopySessionSetup, 9,
                                "CNetDataCopySessionSetup")) {
        Real_CNetDataCopySessionSetup =
            (CNetDataCopySessionSetup_t)g_cnetdata_copy_session_setup_inline.trampoline;
    }

    if (!g_cnetdata_copy_current_setup_inline.installed &&
        StormHook_InstallInline(&g_cnetdata_copy_current_setup_inline,
                                (uint8_t*)g_gamedll + OFF_CNETDATA_COPY_CURRENT_SETUP,
                                Hooked_CNetDataCopyCurrentSetup, 9,
                                "CNetDataCopyCurrentSetup")) {
        Real_CNetDataCopyCurrentSetup =
            (CNetDataCopyCurrentSetup_t)g_cnetdata_copy_current_setup_inline.trampoline;
    }

    if (!g_cnetglue_copy_validate_setup_inline.installed &&
        StormHook_InstallInline(&g_cnetglue_copy_validate_setup_inline,
                                (uint8_t*)g_gamedll + OFF_CNETGLUE_COPY_VALIDATE_SETUP,
                                Hooked_CNetGlueCopyValidateSetup, 8,
                                "CNetGlueCopyValidateSetup")) {
        Real_CNetGlueCopyValidateSetup =
            (CNetGlueCopyValidateSetup_t)g_cnetglue_copy_validate_setup_inline.trampoline;
    }

    if (!g_cnetglue_validate_slot_layout_inline.installed &&
        StormHook_InstallInline(&g_cnetglue_validate_slot_layout_inline,
                                (uint8_t*)g_gamedll + OFF_CNETGLUE_VALIDATE_SLOT_LAYOUT,
                                Hooked_CNetGlueValidateSlotLayout, 8,
                                "CNetGlueValidateSlotLayout")) {
        Real_CNetGlueValidateSlotLayout =
            (CNetGlueValidateSlotLayout_t)g_cnetglue_validate_slot_layout_inline.trampoline;
    }

    if (!g_cnetglue_apply_start_setup_inline.installed &&
        StormHook_InstallInline(&g_cnetglue_apply_start_setup_inline,
                                (uint8_t*)g_gamedll + OFF_CNETGLUE_APPLY_START_SETUP,
                                Hooked_CNetGlueApplyStartSetup, 6,
                                "CNetGlueApplyStartSetup")) {
        Real_CNetGlueApplyStartSetup =
            (CNetGlueApplyStartSetup_t)g_cnetglue_apply_start_setup_inline.trampoline;
    }

    HotJoin_Log("StormHook: hotstart setup trace armed copy_session=%d copy_current=%d copy_validate=%d slot_layout=%d apply_start=%d",
                g_cnetdata_copy_session_setup_inline.installed ? 1 : 0,
                g_cnetdata_copy_current_setup_inline.installed ? 1 : 0,
                g_cnetglue_copy_validate_setup_inline.installed ? 1 : 0,
                g_cnetglue_validate_slot_layout_inline.installed ? 1 : 0,
                g_cnetglue_apply_start_setup_inline.installed ? 1 : 0);
}

static int __fastcall Hooked_CNetDataPostPlayerLeave(void* event,
                                                     void* unused_edx) {
    char caller_text[MAX_PATH + 32];
    uintptr_t e = (uintptr_t)event;
    uint32_t session = StormHook_ReadU32Safe(e + 16);
    uint8_t net_id = StormHook_ReadU8Safe(e + 24);
    uint32_t leave_code = StormHook_ReadU32Safe(e + 28);
    uint32_t aux = StormHook_ReadU32Safe(e + 32);
    int result;

    (void)unused_edx;
    StormHook_FormatCaller(HOTJOIN_RETURN_ADDRESS(),
                           caller_text, sizeof(caller_text));
    HotJoin_Log("StormHook: CNetDataPostPlayerLeave enter caller=%s event=0x%08X session=%lu net_id=%u leave_code=%lu aux=0x%08lX",
                caller_text,
                (uintptr_t)event,
                (unsigned long)session,
                (unsigned)net_id,
                (unsigned long)leave_code,
                (unsigned long)aux);

    result = Real_CNetDataPostPlayerLeave ?
        Real_CNetDataPostPlayerLeave(event) :
        0;
    HotJoin_Log("StormHook: CNetDataPostPlayerLeave result=%d event=0x%08X session=%lu net_id=%u leave_code=%lu",
                result,
                (uintptr_t)event,
                (unsigned long)session,
                (unsigned)net_id,
                (unsigned long)leave_code);
    return result;
}

static void __fastcall Hooked_NetSendLeaveReq(int conn, int* leave_reason) {
    char caller_text[MAX_PATH + 32];
    uint32_t reason = leave_reason ? (uint32_t)*leave_reason : 0;

    StormHook_FormatCaller(HOTJOIN_RETURN_ADDRESS(),
                           caller_text, sizeof(caller_text));
    HotJoin_Log("StormHook: NetSendLeaveReq caller=%s conn=0x%08X reason=%lu",
                caller_text, (uintptr_t)conn, (unsigned long)reason);

    if (Real_NetSendLeaveReq) {
        Real_NetSendLeaveReq(conn, leave_reason);
    }
}

static int __fastcall Hooked_NetClientLeave(void* self,
                                            void* unused_edx,
                                            int a2,
                                            DWORD reason,
                                            int a4,
                                            int a5,
                                            int a6) {
    char caller_text[MAX_PATH + 32];

    (void)unused_edx;
    StormHook_FormatCaller(HOTJOIN_RETURN_ADDRESS(),
                           caller_text, sizeof(caller_text));
    HotJoin_Log("StormHook: NetClientLeave caller=%s self=0x%08X a2=0x%08X reason=%lu a4=0x%08X a5=0x%08X a6=0x%08X",
                caller_text,
                (uintptr_t)self,
                (uintptr_t)a2,
                (unsigned long)reason,
                (uintptr_t)a4,
                (uintptr_t)a5,
                (uintptr_t)a6);

    return Real_NetClientLeave ?
        Real_NetClientLeave(self, a2, reason, a4, a5, a6) :
        0;
}

static int __fastcall Hooked_NetConnectionSend(int conn, int data, int len) {
    int result;
    int queued = 0;
    const uint8_t* bytes = (const uint8_t*)data;
    DWORD now;
    BOOL should_log;

    if (!conn || !data || len <= 0) {
        return 0;
    }

    if (len >= 8 && bytes[0] == W3GS_HEADER &&
        bytes[1] == W3GS_LEAVEREQ) {
        char caller_text[MAX_PATH + 32];
        uint32_t reason = *(const uint32_t*)(bytes + 4);
        StormHook_FormatCaller(HOTJOIN_RETURN_ADDRESS(),
                               caller_text, sizeof(caller_text));
        HotJoin_Log("StormHook: NetConnectionSend LEAVEREQ caller=%s conn=0x%08X len=%d reason=%lu",
                    caller_text, (uintptr_t)conn, len, (unsigned long)reason);
    }

    result = Real_NetConnectionSend ?
        Real_NetConnectionSend(conn, data, len) :
        0;

    if (len >= 6 && bytes[0] == W3GS_HEADER &&
        (bytes[1] == W3GS_INCOMING_ACTION ||
         bytes[1] == W3GS_INCOMING_ACTION2)) {
        uint16_t interval = *(const uint16_t*)(bytes + 4);
        const uint8_t* replay_blocks = len > 8 ? bytes + 8 : NULL;
        uint16_t replay_blocks_len = len > 8 ?
            (uint16_t)(len - 8) : 0;

        // DESYNC DIAGNOSTIC: log the authoritative (host-accepted) action turn as
        // it is mirrored, with wall-clock + first action's pid/opcode. Correlate
        // this echo time against the joiner's "DESYNC-DIAG ... OUTGOING_ACTION
        // inject t=..." for the same opcode: a large inject-vs-echo time gap on
        // the joiner's own command is the per-command turn-slot skew. Only log
        // non-empty turns (len>8) to avoid keepalive spam.
        if (len > 8 && replay_blocks) {
            // block layout: [pid(1)][action_len(2)][action bytes...]; first
            // action opcode is at block+3 when present.
            uint8_t blk_pid = replay_blocks[0];
            uint8_t first_op = (replay_blocks_len >= 4) ? replay_blocks[3] : 0;
            HotJoin_Log("DESYNC-DIAG: authoritative INCOMING_ACTION echo t=%lu "
                        "interval=%u blk_pid=%u first_op=0x%02X blocks_len=%u",
                        (unsigned long)GetTickCount(), interval,
                        blk_pid, first_op, replay_blocks_len);
        }

        Inject_RecordReplayTurn(interval, replay_blocks, replay_blocks_len);
        Inject_ForwardAuthoritativeTurn(bytes, (uint16_t)len);

        if (interval >= 90 && interval <= 150 &&
            g_inject.turn_interval_ms != interval) {
            uint16_t old_interval = g_inject.turn_interval_ms;
            g_inject.turn_interval_ms = interval;
            if (old_interval == 0 ||
                old_interval + 10 < interval ||
                interval + 10 < old_interval) {
                HotJoin_Log("StormHook: adopting host turn interval %u ms (was %u)",
                            interval, old_interval);
            }
        }

        {
            int old_conn = StormHook_SetLastNetConnection(conn);
            if (old_conn != 0 && old_conn != conn) {
                HotJoin_Log("StormHook: NetConnection changed old=0x%08X new=0x%08X",
                            (uintptr_t)old_conn, (uintptr_t)conn);
            }
        }
        g_seen_net_connection_send++;
        queued = StormHook_QueueRouterActions(bytes, len);
        now = GetTickCount();
        should_log = g_seen_net_connection_send <= 12 ||
                     len > 6 ||
                     queued > 0 ||
                     now - g_last_net_connection_log_tick >= 5000;
        if (should_log) {
            HotJoin_Log("StormHook: NetConnectionSend W3GS id=0x%02X len=%d queued_router_actions=%d conn=0x%08X seen=%lu suppressed=%lu",
                        bytes[1], len, queued, (uintptr_t)conn,
                        (unsigned long)g_seen_net_connection_send,
                        (unsigned long)g_suppressed_net_connection_logs);
            g_last_net_connection_log_tick = now;
            g_suppressed_net_connection_logs = 0;
        } else {
            g_suppressed_net_connection_logs++;
        }
    }

    return result;
}

static void __thiscall Hooked_OsNetTcpSend(void* conn, char* buf, int len) {
    const uint8_t* bytes = (const uint8_t*)buf;

    if (bytes && len >= 8 && bytes[0] == W3GS_HEADER &&
        bytes[1] == W3GS_LEAVEREQ) {
        char caller_text[MAX_PATH + 32];
        uint32_t reason = *(const uint32_t*)(bytes + 4);
        StormHook_FormatCaller(HOTJOIN_RETURN_ADDRESS(),
                               caller_text, sizeof(caller_text));
        HotJoin_Log("StormHook: OsNetTcpSend LEAVEREQ caller=%s conn=0x%08X len=%d reason=%lu",
                    caller_text, (uintptr_t)conn, len, (unsigned long)reason);
    }

    if (Real_OsNetTcpSend) {
        Real_OsNetTcpSend(conn, buf, len);
    }
}

static void __stdcall Hooked_NetClientIncomingAction(int net_player,
                                                     void* payload,
                                                     size_t payload_len,
                                                     int in_game_stream,
                                                     char packet_id) {
    uint8_t source_pid = StormHook_ReadU8Field((uintptr_t)net_player, 180);
    uint32_t game_id = StormHook_ReadU32Field((uintptr_t)net_player, 64);
    uint32_t flags = StormHook_ReadU32Field((uintptr_t)net_player, 128);
    uint16_t interval = StormHook_ReadU16(payload, payload_len, 0);
    uint16_t crc = StormHook_ReadU16(payload, payload_len, 2);
    const uint8_t* blocks = payload_len > 4 ? (const uint8_t*)payload + 4 : NULL;
    size_t blocks_len = payload_len > 4 ? payload_len - 4 : 0;
    uint8_t first_block_pid = StormHook_ReadU8(blocks, blocks_len, 0);
    uint16_t first_action_len = StormHook_ReadU16(blocks, blocks_len, 1);
    DWORD seen;
    BOOL should_log;

    seen = ++g_seen_netclient_incoming;
    should_log = seen <= 16 || first_block_pid == 2 || blocks_len > 0;
    if (should_log) {
        HotJoin_Log("StormHook: NetClientIncomingAction source_pid=%u net_player=0x%08X game_id=%lu flags=0x%08lX stream=%d packet=0x%02X payload_len=%lu interval=%u crc=0x%04X first_pid=%u first_action_len=%u seen=%lu",
                    source_pid,
                    (uintptr_t)net_player,
                    (unsigned long)game_id,
                    (unsigned long)flags,
                    in_game_stream,
                    (unsigned char)packet_id,
                    (unsigned long)payload_len,
                    interval,
                    crc,
                    first_block_pid,
                    first_action_len,
                    (unsigned long)seen);
        if (blocks_len > 0) {
            StormHook_LogActionBlocks("NetClientIncomingAction",
                                      source_pid,
                                      blocks,
                                      blocks_len);
        }
    }

    if (Real_NetClientIncomingAction) {
        Real_NetClientIncomingAction(net_player, payload, payload_len,
                                     in_game_stream, packet_id);
    }
}

static void* __thiscall Hooked_EngineNetAction(void* engine_net,
                                               int is_incoming_action,
                                               int interval_ms,
                                               void* action_blocks,
                                               size_t action_blocks_len) {
    uint8_t first_block_pid = StormHook_ReadU8(action_blocks, action_blocks_len, 0);
    uint16_t first_action_len = StormHook_ReadU16(action_blocks, action_blocks_len, 1);
    DWORD seen = ++g_seen_engine_action;
    BOOL should_log = seen <= 16 || first_block_pid == 2 || action_blocks_len > 0;
    void* result;

    if (should_log) {
        HotJoin_Log("StormHook: EngineNetAction engine=0x%08X incoming=%d interval=%d blocks_len=%lu first_pid=%u first_action_len=%u seen=%lu",
                    (uintptr_t)engine_net,
                    is_incoming_action,
                    interval_ms,
                    (unsigned long)action_blocks_len,
                    first_block_pid,
                    first_action_len,
                    (unsigned long)seen);
        if (action_blocks_len > 0) {
            StormHook_LogActionBlocks("EngineNetAction",
                                      -1,
                                      action_blocks,
                                      action_blocks_len);
        }
    }

    result = Real_EngineNetAction ?
        Real_EngineNetAction(engine_net, is_incoming_action, interval_ms,
                             action_blocks, action_blocks_len) :
        NULL;
    return result;
}

static void StormHook_ActivateJoinedPlayerInGame(uint32_t slot, const char* name) {
    if (!g_gamedll || slot >= 12u) return;
    uintptr_t base = (uintptr_t)g_gamedll;
    uintptr_t game_state = StormHook_ReadPtrSafe(base + OFF_GAME_STATE);
    if (!game_state) return;
    uintptr_t player = StormHook_ReadPtrSafe(game_state + 88u + slot * 4u);
    if (!player) return;

    typedef int (__thiscall *AssignStr_t)(uintptr_t str_obj, const char* src);
    AssignStr_t assign_str = (AssignStr_t)(base + 0x4C5CF0);
    PlayerRefresh_t refresh_player = (PlayerRefresh_t)(base + OFF_PLAYER_REFRESH);

    /* Activate slot as a real human player with their actual lobby name */
    StormHook_WriteU32Safe(player + 616u, 0u); /* MAP_CONTROL_USER */
    StormHook_WriteU32Safe(player + 624u, 1u); /* PLAYER_SLOT_STATE_PLAYING */
    if (name && name[0] != '\0') {
        assign_str(player + 36u, name);
    }

    uint32_t cur_game_count = StormHook_ReadU32Safe(game_state + 68u);
    if (cur_game_count < slot + 1u) {
        StormHook_WriteU32Safe(game_state + 68u, slot + 1u);
    }
    uint32_t cur_global_count = StormHook_ReadU32Safe(base + OFF_PLAYER_COUNT);
    if (cur_global_count < slot + 1u) {
        StormHook_WriteU32Safe(base + OFF_PLAYER_COUNT, slot + 1u);
    }
    refresh_player(player);
}

static void StormHook_ScanSyncedJoinActions(const uint8_t* blocks,
                                            size_t blocks_len,
                                            DWORD turn_seen) {
    /* SyncStoredInteger (0x6B): [0x6B]["HotJoin\0"]["join\0"][<player_name>\0][uint32 slot] */
    static const uint8_t k_prefix[14] = {
        0x6B,
        'H','o','t','J','o','i','n',0,
        'j','o','i','n',0
    };
    size_t pos = 0;

    while (pos + 3 <= blocks_len) {
        uint16_t alen = (uint16_t)(blocks[pos + 1] | ((uint16_t)blocks[pos + 2] << 8));
        pos += 3;
        if (pos + alen > blocks_len) break;

        if (alen >= 19 && memcmp(blocks + pos, k_prefix, sizeof(k_prefix)) == 0) {
            const uint8_t* name_ptr = blocks + pos + sizeof(k_prefix);
            size_t max_name = (size_t)alen - sizeof(k_prefix) - 4u;
            size_t name_len = 0;
            while (name_len < max_name && name_ptr[name_len] != 0) {
                name_len++;
            }
            if (name_len < max_name && name_ptr[name_len] == 0 &&
                sizeof(k_prefix) + name_len + 1u + 4u == (size_t)alen) {
                char player_name[64];
                size_t copy_len = name_len < sizeof(player_name) - 1 ? name_len : sizeof(player_name) - 1;
                memcpy(player_name, name_ptr, copy_len);
                player_name[copy_len] = '\0';

                uint32_t slot = 0;
                memcpy(&slot, name_ptr + name_len + 1u, 4);
                if (slot < 12u) {
                    StormHook_ActivateJoinedPlayerInGame(slot, player_name);
                    Inject_PushSyncedJoinedSlot((int)slot);
                    HotJoin_Log("HotJoin: synced join event unpacked turn=%lu slot=%lu name='%s' role=%d",
                                (unsigned long)turn_seen,
                                (unsigned long)slot,
                                player_name,
                                HotJoin_GetRuntimeRoleValue());
                }
            }
        }
        pos += alen;
    }
}

static int __thiscall Hooked_CNetDataUnpackTurns(void* cnetdata,
                                                 void* data_store,
                                                 int session) {
    uintptr_t data = 0;
    uintptr_t session_base = 0;
    uintptr_t registry = 0;
    uint32_t data_len = 0;
    uint32_t data_pos = 0;
    uint32_t session_state = 0;
    uint32_t ready_count = 0;
    uint32_t ready_target = 0;
    uint32_t registry_slots = 0;
    uint32_t registry_players = 0;
    uint32_t local_session = 0xFFFFFFFFu;
    uint16_t interval = 0;
    uint8_t first_pid = 0;
    uint16_t first_action_len = 0;
    uint8_t first_action = 0;
    uint8_t active_player = 0xFFu;
    uint8_t map_before = 0xFFu;
    uint8_t map_after = 0xFFu;
    uint8_t added = 0xFFu;
    uint8_t assigned = 0xFFu;
    uint8_t wait_before = 0xFFu;
    uint8_t wait_after = 0xFFu;
    DWORD seen = ++g_seen_cnetdata_unpack;
    BOOL should_log;
    int result = 0;

    StormHook_ReadCNetDataStore(data_store, &data, &data_len, &data_pos,
                                &interval, &first_pid, &first_action_len,
                                &first_action);

    if (cnetdata && StormHook_IsReadablePtr((uintptr_t)cnetdata, 1556)) {
        local_session = StormHook_ReadU32Safe((uintptr_t)cnetdata + 1552);
    }
    if (cnetdata && session >= 0 && session <= 1) {
        session_base = (uintptr_t)cnetdata + 772u * (uint32_t)session;
        registry = session_base + 656;
        session_state = StormHook_ReadU32Safe(session_base + 632);
        ready_count = StormHook_ReadU32Safe(session_base + 648);
        ready_target = StormHook_ReadU32Safe(session_base + 652);
        active_player = StormHook_ReadU8Safe(session_base + 732);
        registry_slots = StormHook_ReadU32Safe(registry + 60);
        registry_players = StormHook_ReadU32Safe(registry + 72);
    }

    if (first_pid != 0) {
        StormHook_EnsureCNetDataPlayer(cnetdata, session, first_pid,
                                       &map_before, &map_after,
                                       &added, &assigned,
                                       &wait_before, &wait_after);
    }

    if (data && data_len > 2 && StormHook_IsReadablePtr(data + 2, data_len - 2)) {
        StormHook_ScanSyncedJoinActions((const uint8_t*)(data + 2),
                                        (size_t)(data_len - 2),
                                        seen);
    }

    // On-demand .w3z checkpoint capture on host (at clean turn boundary BEFORE
    // Real_CNetDataUnpackTurns) and post-.w3z PRNG restore on joiner (before first turn).
    if (HotJoin_GetRuntimeRoleValue() == 1) {
        if (interval >= 20 || data_len > 2) {
            uint32_t cur_seq = ++g_host_unpacked_seq;
            if (InterlockedCompareExchange(&g_w3z_checkpoint_requested, 0, 1) == 1) {
                /* Capture 368-byte PRNG BEFORE turn cur_seq executes, then save .w3z */
                uintptr_t pool_base = StormHook_ResolveSimRngPool();
                uintptr_t jass_ptr = g_gamedll ? StormHook_ReadU32Safe((uintptr_t)g_gamedll + OFF_PRNG_STATE_PTR) : 0;
                memset(g_w3z_checkpoint_pool, 0, sizeof(g_w3z_checkpoint_pool));
                memset(g_w3z_checkpoint_jass, 0, sizeof(g_w3z_checkpoint_jass));
                if (pool_base && StormHook_IsReadablePtr(pool_base + SIM_RNG_POOL_OFFSET, SIM_RNG_POOL_BYTES)) {
                    memcpy(g_w3z_checkpoint_pool, (const void*)(pool_base + SIM_RNG_POOL_OFFSET), SIM_RNG_POOL_BYTES);
                }
                if (jass_ptr && StormHook_IsReadablePtr(jass_ptr, 8)) {
                    memcpy(g_w3z_checkpoint_jass, (const void*)jass_ptr, 8);
                }
                int saved = GameNet_SaveCheckpointW3Z(HOTJOIN_W3Z_HOST_PATH);
                if (saved) {
                    char full_path[MAX_PATH];
                    DWORD exe_len = GetModuleFileNameA(NULL, full_path, MAX_PATH);
                    char* slash = (exe_len > 0) ? strrchr(full_path, '\\') : NULL;
                    if (slash) {
                        snprintf(slash + 1, sizeof(full_path) - (size_t)(slash + 1 - full_path),
                                 "%s", HOTJOIN_W3Z_HOST_PATH);
                    } else {
                        snprintf(full_path, sizeof(full_path), "%s", HOTJOIN_W3Z_HOST_PATH);
                    }
                    WIN32_FILE_ATTRIBUTE_DATA fad;
                    g_w3z_checkpoint_size = GetFileAttributesExA(full_path, GetFileExInfoStandard, &fad)
                        ? fad.nFileSizeLow : 0;
                    g_w3z_checkpoint_seq = cur_seq;
                    MemoryBarrier();
                    g_w3z_checkpoint_ready = (g_w3z_checkpoint_size > 0);
                    HotJoin_Log("W3Z-CP: host captured checkpoint seq=%lu size=%lu pool_ok=%d jass_ok=%d",
                                (unsigned long)cur_seq, (unsigned long)g_w3z_checkpoint_size,
                                pool_base ? 1 : 0, jass_ptr ? 1 : 0);
                } else {
                    HotJoin_Log("W3Z-CP: host SaveCheckpointW3Z FAILED at seq=%lu", (unsigned long)cur_seq);
                }
            }
        }
    } else if (g_join_w3z_prng_pending) {
        uintptr_t pool_base = StormHook_ResolveSimRngPool();
        uintptr_t jass_ptr = g_gamedll ? StormHook_ReadU32Safe((uintptr_t)g_gamedll + OFF_PRNG_STATE_PTR) : 0;
        if (pool_base && StormHook_IsReadablePtr(pool_base + SIM_RNG_POOL_OFFSET, SIM_RNG_POOL_BYTES)) {
            memcpy((void*)(pool_base + SIM_RNG_POOL_OFFSET), g_join_w3z_pool, SIM_RNG_POOL_BYTES);
        }
        if (jass_ptr && StormHook_IsReadablePtr(jass_ptr, 8)) {
            memcpy((void*)jass_ptr, g_join_w3z_jass, 8);
        }
        g_join_w3z_prng_pending = FALSE;
        HotJoin_Log("W3Z-CP: joiner restored 368-byte PRNG on first post-.w3z turn (seen=%lu pool_ok=%d jass_ok=%d)",
                    (unsigned long)seen, pool_base ? 1 : 0, jass_ptr ? 1 : 0);
    }

    should_log = seen <= 32 || first_pid == 2 || data_len > 2;
    if (should_log) {
        HotJoin_Log("StormHook: CNetDataUnpackTurns enter cnet=0x%08X session=%d local=%lu state=%lu ready=%lu/%lu active=0x%02X wait=0x%02X->0x%02X registry_slots=%lu players=%lu data=0x%08X len=%lu pos=%lu interval=%u first_pid=%u first_action_len=%u first_action=0x%02X map=0x%02X->0x%02X add=0x%02X assign=0x%02X seen=%lu",
                    (uintptr_t)cnetdata,
                    session,
                    (unsigned long)local_session,
                    (unsigned long)session_state,
                    (unsigned long)ready_count,
                    (unsigned long)ready_target,
                    (unsigned)active_player,
                    (unsigned)wait_before,
                    (unsigned)wait_after,
                    (unsigned long)registry_slots,
                    (unsigned long)registry_players,
                    (uintptr_t)data,
                    (unsigned long)data_len,
                    (unsigned long)data_pos,
                    interval,
                    first_pid,
                    first_action_len,
                    first_action,
                    (unsigned)map_before,
                    (unsigned)map_after,
                    (unsigned)added,
                    (unsigned)assigned,
                    (unsigned long)seen);
        if (data && data_len > 2 && StormHook_IsReadablePtr(data + 2, data_len - 2)) {
            StormHook_LogActionBlocks("CNetDataUnpackTurns",
                                      -1,
                                      (const void*)(data + 2),
                                      data_len - 2);
        }
    }

    // Lightweight per-16-turn PRNG + pace diagnostics (heavy POOL-DUMP / UNIT-DIAG disabled)
    if (seen <= 4 || (seen % 16u) == 0u) {
        uint32_t jacc = 0, jidx = 0, ph = 0, th = 0;
        uintptr_t pbase = 0;
        if (StormHook_PrngProbe(&jacc, &jidx, &ph, &pbase, &th)) {
            int role = HotJoin_GetRuntimeRoleValue();
            HotJoin_Log("PRNG-DIAG: role=%d turn=%lu pool=0x%08lX jass=0x%08lX/0x%08lX table=0x%08lX pbase=0x%08lX first_pid=%u interval=%u",
                        role, (unsigned long)seen,
                        (unsigned long)ph,
                        (unsigned long)jacc, (unsigned long)jidx,
                        (unsigned long)th, (unsigned long)pbase,
                        first_pid, interval);
            if (cnetdata &&
                StormHook_IsReadablePtr((uintptr_t)cnetdata + 8880, 8)) {
                uint32_t gt   = StormHook_ReadU32Safe((uintptr_t)cnetdata + 7272);
                uint32_t simc = StormHook_ReadU32Safe((uintptr_t)cnetdata + 7280);
                uint32_t cred = StormHook_ReadU32Safe((uintptr_t)cnetdata + 644);
                uint32_t budg = StormHook_ReadU32Safe((uintptr_t)cnetdata + 8784);
                uint32_t sfx  = StormHook_ReadU32Safe((uintptr_t)cnetdata + 8880);
                HotJoin_Log("PACE-DIAG: role=%d gt=%lu simc=%lu gtick=%lu cred=%lu budg=%lu sf=0x%08lX",
                            role, (unsigned long)gt, (unsigned long)simc,
                            (unsigned long)(simc / 5u),
                            (unsigned long)cred, (unsigned long)budg,
                            (unsigned long)sfx);
            }
        }
    }

    if (Real_CNetDataUnpackTurns) {
        result = Real_CNetDataUnpackTurns(cnetdata, data_store, session);
    }

    /* Joiner pacing (Phase 2.0): the engine banks one turn-interval of credit
     * per received turn into the slot-0 field CNetData+644 (feed sub_6F5516E0
     * @1470082: +644 += interval, with NO cap), and the tick pump sub_6F553470
     * drains it 25/tick (@1471519) while the backlog speedfactor flt_6F9595F8[]
     * (@1471475) lifts the wall-clock brake. So a joiner fed turns faster than
     * real-time banks a multi-turn surplus and SPRINTS its sim AHEAD of host
     * phase — the proven constant ~4-turn lead that grows under combat load.
     * Capping the credit every unpack bounds how far the pump can sprint in one
     * go, pinning the phase offset near 0 instead of letting it grow. JOINER
     * ONLY (role 2): never touch the authoritative host clock. The parent feed
     * adds one more interval AFTER we return, so the effective post-feed ceiling
     * is cap + interval (~2 turns at the auto default of cap = one interval). */
    if (Diag_EnableCreditClamp() &&
        HotJoin_GetRuntimeRoleValue() == 2 &&
        cnetdata &&
        StormHook_IsReadablePtr((uintptr_t)cnetdata + 644, 4)) {
        uint32_t interval = g_inject.turn_interval_ms ? g_inject.turn_interval_ms : 100;
        int cfg = Diag_CreditClampMs();
        uint32_t cap = cfg > 0 ? (uint32_t)cfg : interval;
        uint32_t credit = StormHook_ReadU32Safe((uintptr_t)cnetdata + 644);
        if (credit > cap) {
            StormHook_WriteU32Safe((uintptr_t)cnetdata + 644, cap);
            if (g_credit_clamp_logged < 24u || (seen % 64u) == 0u) {
                g_credit_clamp_logged++;
                HotJoin_Log("CREDIT-CLAMP: role=2 turn=%lu credit=%lu->%lu cap=%lu interval=%u",
                            (unsigned long)seen,
                            (unsigned long)credit,
                            (unsigned long)cap,
                            (unsigned long)cap,
                            interval);
            }
        } else if ((seen % 128u) == 0u) {
            HotJoin_Log("CREDIT-OBS: role=2 turn=%lu credit=%lu cap=%lu interval=%u",
                        (unsigned long)seen,
                        (unsigned long)credit,
                        (unsigned long)cap,
                        interval);
        }
    }

    if (should_log && first_pid != 0 && registry) {
        uint8_t map_post = StormHook_MapCNetDataPlayer(registry, first_pid);
        uint8_t wait_post = session_base ?
            StormHook_ReadU8Safe(session_base + 733) : 0xFFu;
        HotJoin_Log("StormHook: CNetDataUnpackTurns leave session=%d first_pid=%u map_post=0x%02X wait_post=0x%02X result=%d seen=%lu",
                    session,
                    first_pid,
                    (unsigned)map_post,
                    (unsigned)wait_post,
                    result,
                    (unsigned long)seen);
    }

    return result;
}

static int __thiscall Hooked_NetCommandUnitSelect(void* command) {
    uintptr_t cmd = (uintptr_t)command;
    uint8_t player = StormHook_ReadU8Field(cmd, 21);
    uint8_t mode = StormHook_ReadU8Field(cmd, 24);
    uint32_t count = StormHook_ReadU32Field(cmd, 32);
    uintptr_t tags = StormHook_ReadU32Field(cmd, 36);
    uint32_t first_tag_a = StormHook_ReadU32Field(tags, 0);
    uint32_t first_tag_b = StormHook_ReadU32Field(tags, 4);
    DWORD seen = ++g_seen_unit_select_action;
    int result = 0;

    HotJoin_Log("StormHook: NetCommandSelect enter cmd=0x%08X player=%u mode=%u count=%lu tags=0x%08X first_tag=%08lX/%08lX seen=%lu",
                (uintptr_t)command,
                player,
                mode,
                (unsigned long)count,
                (uintptr_t)tags,
                (unsigned long)first_tag_a,
                (unsigned long)first_tag_b,
                (unsigned long)seen);

    if (Real_NetCommandUnitSelect) {
        result = Real_NetCommandUnitSelect(command);
    }

    HotJoin_Log("StormHook: NetCommandSelect leave player=%u result=%d seen=%lu",
                player, result, (unsigned long)seen);
    return result;
}

static int __thiscall Hooked_NetCommandUnitOrder(void* command) {
    uintptr_t cmd = (uintptr_t)command;
    uint8_t player = StormHook_ReadU8Field(cmd, 21);
    uint16_t flags = StormHook_ReadU16Field(cmd, 24);
    uint32_t order_id = StormHook_ReadU32Field(cmd, 28);
    uint32_t target_tag_a = StormHook_ReadU32Field(cmd, 32);
    uint32_t target_tag_b = StormHook_ReadU32Field(cmd, 36);
    int32_t x = StormHook_ReadI32Field(cmd, 40);
    int32_t y = StormHook_ReadI32Field(cmd, 44);
    uint32_t source_tag_a = StormHook_ReadU32Field(cmd, 48);
    uint32_t source_tag_b = StormHook_ReadU32Field(cmd, 52);
    DWORD seen = ++g_seen_unit_order_action;
    int result = 0;

    HotJoin_Log("StormHook: NetCommandOrder enter cmd=0x%08X player=%u flags=0x%04X order=0x%08lX target=%08lX/%08lX point=%ld/%ld source=%08lX/%08lX seen=%lu",
                (uintptr_t)command,
                player,
                flags,
                (unsigned long)order_id,
                (unsigned long)target_tag_a,
                (unsigned long)target_tag_b,
                (long)x,
                (long)y,
                (unsigned long)source_tag_a,
                (unsigned long)source_tag_b,
                (unsigned long)seen);

    if (Real_NetCommandUnitOrder) {
        result = Real_NetCommandUnitOrder(command);
    }

    HotJoin_Log("StormHook: NetCommandOrder leave player=%u order=0x%08lX result=%d seen=%lu",
                player,
                (unsigned long)order_id,
                result,
                (unsigned long)seen);
    return result;
}

static BOOL WINAPI Hooked_ReceiveMessage(int* senderplayerid,
                                         void** data,
                                         DWORD* databytes) {
    BOOL ok;
    int sender = -999;
    void* msg = NULL;
    DWORD len = 0;

    g_seen_receivemessage++;
    ok = Real_ReceiveMessage ?
        Real_ReceiveMessage(senderplayerid, data, databytes) :
        FALSE;

    if (senderplayerid) sender = *senderplayerid;
    if (data) msg = *data;
    if (databytes) len = *databytes;

    if (ok || len > 0) {
        StormHook_LogMessage("SNetReceiveMessage", sender, msg, len,
                             ok, g_seen_receivemessage);
    } else if (g_seen_receivemessage <= 8) {
        StormHook_LogMessage("SNetReceiveMessage-empty", sender, msg, len,
                             ok, g_seen_receivemessage);
    }

    return ok;
}

static BOOL WINAPI Hooked_ReceiveTurns(int a1,
                                       int arraysize,
                                       void** arraydata,
                                       DWORD* arraydatabytes,
                                       DWORD* arrayplayerstatus) {
    BOOL ok;
    int injected = 0;
    int marked = 0;

    g_seen_receiveturns++;
    ok = Real_ReceiveTurns ?
        Real_ReceiveTurns(a1, arraysize, arraydata, arraydatabytes, arrayplayerstatus) :
        FALSE;

    if (arraysize > 0 && arraysize <= 16 &&
        arraydata && arraydatabytes && arrayplayerstatus) {
        uint8_t player_id = 0;
        uint16_t action_len = 0;
        uint8_t temp[HOTJOIN_CLIENT_TURN_MAX_BYTES];

        while (injected < 4 &&
               Inject_DequeueClientTurn(&player_id, temp,
                                        (uint16_t)sizeof(temp), &action_len)) {
            int index = (int)player_id - 1;

            if (index < 0 || index >= arraysize) {
                HotJoin_Log("StormHook: cannot inject client turn pid=%u action_len=%u arraysize=%d index=%d",
                            player_id, action_len, arraysize, index);
                continue;
            }

            memcpy(g_receive_buffers[index], temp, action_len);
            arraydata[index] = g_receive_buffers[index];
            arraydatabytes[index] = action_len;
            arrayplayerstatus[index] = SNET_PS_CONNECTED |
                                       SNET_PS_ACTIVE |
                                       SNET_PS_TURN_ARRIVED;
            injected++;
            HotJoin_Log("StormHook: injected client turn pid=%u index=%d action_len=%u status=0x%08lX",
                        player_id, index, action_len,
                        (unsigned long)arrayplayerstatus[index]);
        }

        marked = StormHook_MarkActiveHotjoinPlayers(arraysize, arraydata,
                                                    arraydatabytes,
                                                    arrayplayerstatus);
    }

    StormHook_LogReceiveSummary(a1, arraysize, arraydatabytes,
                                arrayplayerstatus, ok, injected, marked);
    return ok || injected > 0 || marked > 0;
}

/* Permanent WC3 1.26a .w3z loader bugfix #1:
 * sub_6F309A00 (Game.dll+0x309A00) uses a hardcoded 2048-byte stack buffer for
 * reading CQuest/object strings, which triggers EOF corruption on Russian ORPG
 * maps with long F9 quest descriptions. Replace with a 64 KB buffer. */
static int __fastcall Hooked_W3zReadString(int stream, int str_obj) {
    static char buf[65536];
    uintptr_t base = (uintptr_t)g_gamedll;
    typedef int (__thiscall *ReadStr_t)(int stream, char* dst, uint32_t max_len);
    typedef int (__thiscall *AssignStr_t)(int str_obj, const char* src);
    ReadStr_t read_str = (ReadStr_t)(base + OFF_W3Z_STREAM_READ_STR);
    AssignStr_t assign_str = (AssignStr_t)(base + 0x4C5CF0);

    buf[0] = '\0';
    read_str(stream, buf, (uint32_t)sizeof(buf));
    if (buf[0] != '\0') {
        assign_str(str_obj, buf);
    }
    return stream;
}

/* Permanent WC3 1.26a .w3z loader bugfix #2:
 * sub_6F4C2E10 (Game.dll+0x4C2E10) corrupts stream->pos to size+1 (EOF) whenever
 * any saved string exceeds the caller's fixed buffer. Always consume the full
 * NUL-terminated string up to 64 KB and safely truncate into caller's dst. */
static int __thiscall Hooked_W3zStreamReadStr(int stream, char* dst, uint32_t max_len) {
    static char tmp[65536];

    if (!Real_W3zStreamReadStr) {
        return stream;
    }
    if (!dst || max_len == 0 || max_len >= (uint32_t)sizeof(tmp)) {
        return Real_W3zStreamReadStr(stream, dst, max_len);
    }

    tmp[0] = '\0';
    int res = Real_W3zStreamReadStr(stream, tmp, (uint32_t)sizeof(tmp));
    size_t len = strlen(tmp);
    if (len < (size_t)max_len) {
        memcpy(dst, tmp, len + 1);
    } else {
        memcpy(dst, tmp, (size_t)max_len - 1u);
        dst[max_len - 1u] = '\0';
    }
    return res;
}

static void StormHook_BuildW3zFullPath(char* out, size_t out_cap, const char* rel_path) {
    DWORD exe_len = GetModuleFileNameA(NULL, out, (DWORD)out_cap);
    char* slash = (exe_len > 0) ? strrchr(out, '\\') : NULL;
    if (slash) {
        snprintf(slash + 1, out_cap - (size_t)(slash + 1 - out), "%s", rel_path);
    } else {
        snprintf(out, out_cap, "%s", rel_path);
    }
}

static void StormHook_EnsureW3zDir(void) {
    char dir[MAX_PATH];
    DWORD exe_len = GetModuleFileNameA(NULL, dir, sizeof(dir));
    char* slash = (exe_len > 0) ? strrchr(dir, '\\') : NULL;
    if (!slash) return;
    snprintf(slash + 1, sizeof(dir) - (size_t)(slash + 1 - dir), "Save");
    CreateDirectoryA(dir, NULL);
    snprintf(slash + 1, sizeof(dir) - (size_t)(slash + 1 - dir), "Save\\Multiplayer");
    CreateDirectoryA(dir, NULL);
}

static BOOL StormHook_SendAllSock(SOCKET sock, const void* buf, size_t len) {
    const uint8_t* p = (const uint8_t*)buf;
    size_t sent = 0;
    while (sent < len) {
        int n = send(sock, (const char*)(p + sent), (int)(len - sent), 0);
        if (n <= 0) return FALSE;
        sent += (size_t)n;
    }
    return TRUE;
}

static BOOL StormHook_RecvAllSock(SOCKET sock, void* buf, size_t len) {
    uint8_t* p = (uint8_t*)buf;
    size_t got = 0;
    while (got < len) {
        int n = recv(sock, (char*)(p + got), (int)(len - got), 0);
        if (n <= 0) return FALSE;
        got += (size_t)n;
    }
    return TRUE;
}

void StormHook_RequestW3zCheckpoint(void) {
    g_w3z_checkpoint_ready = FALSE;
    g_w3z_checkpoint_seq = 0;
    g_w3z_checkpoint_size = 0;
    InterlockedExchange(&g_w3z_checkpoint_requested, 1);
}

BOOL StormHook_IsW3zCheckpointReady(uint32_t* out_seq) {
    if (!g_w3z_checkpoint_ready) {
        return FALSE;
    }
    if (out_seq) {
        *out_seq = g_w3z_checkpoint_seq;
    }
    return TRUE;
}

BOOL StormHook_ServeW3zCheckpoint(SOCKET sock) {
    HotJoinW3zHeader hdr;
    char full_path[MAX_PATH];
    uint8_t chunk[65536];
    FILE* f;
    DWORD t0 = GetTickCount();

    if (!g_w3z_checkpoint_ready || g_w3z_checkpoint_size == 0) {
        HotJoin_Log("W3Z-CP: serve rejected (ready=%d size=%lu)",
                    (int)g_w3z_checkpoint_ready, (unsigned long)g_w3z_checkpoint_size);
        return FALSE;
    }

    StormHook_BuildW3zFullPath(full_path, sizeof(full_path), HOTJOIN_W3Z_HOST_PATH);
    f = fopen(full_path, "rb");
    if (!f) {
        HotJoin_Log("W3Z-CP: serve fopen failed path='%s'", full_path);
        return FALSE;
    }

    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = HOTJOIN_W3Z_MAGIC;
    hdr.save_seq = g_w3z_checkpoint_seq;
    hdr.w3z_size = g_w3z_checkpoint_size;
    memcpy(hdr.prng_pool, g_w3z_checkpoint_pool, SIM_RNG_POOL_BYTES);
    memcpy(hdr.prng_jass, g_w3z_checkpoint_jass, 8);

    BOOL ok = StormHook_SendAllSock(sock, &hdr, sizeof(hdr));
    uint32_t remaining = hdr.w3z_size;
    while (ok && remaining > 0) {
        size_t to_read = remaining > sizeof(chunk) ? sizeof(chunk) : (size_t)remaining;
        size_t rd = fread(chunk, 1, to_read, f);
        if (rd != to_read) {
            ok = FALSE;
            break;
        }
        ok = StormHook_SendAllSock(sock, chunk, rd);
        remaining -= (uint32_t)rd;
    }
    fclose(f);
    HotJoin_Log("W3Z-CP: served seq=%lu size=%lu ok=%d elapsed_ms=%lu",
                (unsigned long)hdr.save_seq, (unsigned long)hdr.w3z_size,
                ok ? 1 : 0, (unsigned long)(GetTickCount() - t0));
    return ok;
}

void StormHook_SetJoinHostIp(uint32_t ip_net_order) {
    g_join_host_ip = ip_net_order;
    if (ip_net_order != 0) {
        struct in_addr a;
        a.s_addr = ip_net_order;
        HotJoin_Log("W3Z-CP: joiner recorded HotJoin host ip=%s", inet_ntoa(a));
    }
}

uint32_t StormHook_GetJoinHostIp(void) {
    return g_join_host_ip;
}

static BOOL StormHook_DownloadW3zCheckpoint(uint32_t host_ip) {
    SOCKET s;
    struct sockaddr_in addr;
    HotJoinW3zHeader hdr;
    char full_path[MAX_PATH];
    uint8_t chunk[65536];
    FILE* f;
    DWORD t0 = GetTickCount();
    DWORD timeout_ms = 15000;

    s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        return FALSE;
    }
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout_ms, sizeof(timeout_ms));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeout_ms, sizeof(timeout_ms));

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = host_ip;
    addr.sin_port = htons(6120);

    if (connect(s, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
        HotJoin_Log("W3Z-CP: joiner connect(%s:6120) failed err=%d",
                    inet_ntoa(addr.sin_addr), WSAGetLastError());
        closesocket(s);
        return FALSE;
    }

    if (!StormHook_SendAllSock(s, HOTJOIN_W3Z_REQ, 6) ||
        !StormHook_RecvAllSock(s, &hdr, sizeof(hdr)) ||
        hdr.magic != HOTJOIN_W3Z_MAGIC ||
        hdr.w3z_size == 0 ||
        hdr.w3z_size > 128u * 1024u * 1024u) {
        HotJoin_Log("W3Z-CP: joiner bad header magic=0x%08lX size=%lu",
                    (unsigned long)hdr.magic, (unsigned long)hdr.w3z_size);
        closesocket(s);
        return FALSE;
    }

    StormHook_EnsureW3zDir();
    StormHook_BuildW3zFullPath(full_path, sizeof(full_path), HOTJOIN_W3Z_JOIN_PATH);
    f = fopen(full_path, "wb");
    if (!f) {
        HotJoin_Log("W3Z-CP: joiner fopen wb failed path='%s'", full_path);
        closesocket(s);
        return FALSE;
    }

    BOOL ok = TRUE;
    uint32_t remaining = hdr.w3z_size;
    while (ok && remaining > 0) {
        size_t to_recv = remaining > sizeof(chunk) ? sizeof(chunk) : (size_t)remaining;
        if (!StormHook_RecvAllSock(s, chunk, to_recv) ||
            fwrite(chunk, 1, to_recv, f) != to_recv) {
            ok = FALSE;
            break;
        }
        remaining -= (uint32_t)to_recv;
    }
    fclose(f);
    closesocket(s);

    if (ok) {
        memcpy(g_join_w3z_pool, hdr.prng_pool, SIM_RNG_POOL_BYTES);
        memcpy(g_join_w3z_jass, hdr.prng_jass, 8);
        g_join_w3z_prng_pending = TRUE;
        HotJoin_Log("W3Z-CP: joiner downloaded seq=%lu size=%lu elapsed_ms=%lu path='%s'",
                    (unsigned long)hdr.save_seq, (unsigned long)hdr.w3z_size,
                    (unsigned long)(GetTickCount() - t0), full_path);
    }
    return ok;
}

static void __thiscall Hooked_LoadNewMap(void* game_state) {
    uint32_t host_ip = g_join_host_ip;
    if (host_ip != 0 && g_gamedll) {
        uintptr_t base = (uintptr_t)g_gamedll;
        typedef int (__thiscall *OpenW3z_t)(const char* rel_path);
        typedef int (__fastcall *LoadGameCore_t)(uintptr_t reader, const char* save_name, int flags);
        typedef int (*CloseW3z_t)(void);

        g_join_host_ip = 0; /* consume once */
        HotJoin_Log("W3Z-CP: intercepting LoadNewMap(game=0x%08lX) for .w3z HotJoin!",
                    (unsigned long)(uintptr_t)game_state);
        if (StormHook_DownloadW3zCheckpoint(host_ip)) {
            OpenW3z_t open_w3z = (OpenW3z_t)(base + OFF_NETGLUE_OPEN_W3Z);
            LoadGameCore_t load_core = (LoadGameCore_t)(base + OFF_LOAD_GAME_CORE);
            CloseW3z_t close_w3z = (CloseW3z_t)(base + OFF_NETGLUE_CLOSE_W3Z);

            int opened = open_w3z(HOTJOIN_W3Z_JOIN_PATH);
            uintptr_t reader = *(uintptr_t*)(base + OFF_W3Z_READER_GLOBAL);
            HotJoin_Log("W3Z-CP: open_w3z('%s')=%d reader=0x%08lX",
                        HOTJOIN_W3Z_JOIN_PATH, opened, (unsigned long)reader);
            if (opened && reader) {
                DWORD t0 = GetTickCount();
                int loaded = load_core(reader, "", 0);
                HotJoin_Log("W3Z-CP: LoadGameCore(sub_6F3AFE90) result=%d elapsed_ms=%lu",
                            loaded, (unsigned long)(GetTickCount() - t0));
                if (loaded) {
                    typedef uint8_t (__fastcall *GetNetLocalSlot_t)(int session);
                    GetNetLocalSlot_t get_local_slot = (GetNetLocalSlot_t)(base + 0x53EDD0);
                    uintptr_t gstate = StormHook_ReadPtrSafe(base + OFF_GAME_STATE);
                    uint8_t local_slot = get_local_slot(0);
                    close_w3z();
                    if (gstate && local_slot < 12) {
                        *(uint16_t*)(gstate + 40) = (uint16_t)local_slot;
                    }
                    uintptr_t pool_base = StormHook_ResolveSimRngPool();
                    uintptr_t jass_ptr = StormHook_ReadU32Safe(base + OFF_PRNG_STATE_PTR);
                    if (pool_base && StormHook_IsReadablePtr(pool_base + SIM_RNG_POOL_OFFSET, SIM_RNG_POOL_BYTES)) {
                        memcpy((void*)(pool_base + SIM_RNG_POOL_OFFSET), g_join_w3z_pool, SIM_RNG_POOL_BYTES);
                    }
                    if (jass_ptr && StormHook_IsReadablePtr(jass_ptr, 8)) {
                        memcpy((void*)jass_ptr, g_join_w3z_jass, 8);
                    }
                    HotJoin_SetRuntimeRoleValue(2);
                    HotJoin_Log("W3Z-CP: .w3z HotJoin load SUCCESS local_slot=%u gstate=0x%08lX (PRNG restored, armed for turn 1)",
                                (unsigned)local_slot, (unsigned long)gstate);
                    return;
                }
                close_w3z();
            }
            HotJoin_Log("W3Z-CP: .w3z load failed; falling back to normal map start");
        }
    }
    if (Real_LoadNewMap) {
        Real_LoadNewMap(game_state);
    }
}

BOOL StormHook_Install(void) {
    HMODULE storm = GetModuleHandleA("Storm.dll");
    void* send_export;
    void* receive_export;
    void* send_message_export;
    void* receive_message_export;
    HANDLE snap;
    MODULEENTRY32 me;
    int tried = 0;
    int found_send = 0;
    int found_receive = 0;

    if (g_hook_count > 0) {
        return TRUE;
    }

    StormHook_InitLocks();

    if (!storm) {
        storm = LoadLibraryA("Storm.dll");
    }
    if (!storm) {
        HotJoin_Log("StormHook: no Storm.dll");
        StormHook_DeleteLocks();
        return FALSE;
    }

    send_export = (void*)GetProcAddress(storm, (LPCSTR)STORM_SNET_SENDTURN);
    receive_export = (void*)GetProcAddress(storm, (LPCSTR)STORM_SNET_RECEIVETURNS);
    send_message_export = (void*)GetProcAddress(storm, (LPCSTR)STORM_SNET_SENDMESSAGE);
    receive_message_export = (void*)GetProcAddress(storm, (LPCSTR)STORM_SNET_RECEIVEMESSAGE);
    Real_SendTurn = (SNetSendTurn_t)send_export;
    Real_ReceiveTurns = (SNetReceiveTurns_t)receive_export;
    Real_SendMessage = (SNetSendMessage_t)send_message_export;
    Real_ReceiveMessage = (SNetReceiveMessage_t)receive_message_export;
    if (!send_export) {
        HotJoin_Log("StormHook: SNetSendTurn ordinal not found");
        StormHook_DeleteLocks();
        return FALSE;
    }
    if (!receive_export) {
        HotJoin_Log("StormHook: SNetReceiveTurns ordinal not found");
        StormHook_DeleteLocks();
        return FALSE;
    }

    HotJoin_Log("StormHook: SNetSendTurn=0x%08X SNetReceiveTurns=0x%08X SNetSendMessage=0x%08X SNetReceiveMessage=0x%08X",
                (uintptr_t)Real_SendTurn, (uintptr_t)Real_ReceiveTurns,
                (uintptr_t)Real_SendMessage, (uintptr_t)Real_ReceiveMessage);

    if (StormHook_InstallInline(&g_send_inline, send_export,
                                Hooked_SendTurn, 6, "SNetSendTurn")) {
        Real_SendTurn = (SNetSendTurn_t)g_send_inline.trampoline;
        found_send++;
    }
    if (StormHook_InstallInline(&g_receive_inline, receive_export,
                                Hooked_ReceiveTurns, 8, "SNetReceiveTurns")) {
        Real_ReceiveTurns = (SNetReceiveTurns_t)g_receive_inline.trampoline;
        found_receive++;
    }
    if (send_message_export &&
        StormHook_InstallInline(&g_send_message_inline, send_message_export,
                                Hooked_SendMessage, 5, "SNetSendMessage")) {
        Real_SendMessage = (SNetSendMessage_t)g_send_message_inline.trampoline;
    }
    if (receive_message_export &&
        StormHook_InstallInline(&g_receive_message_inline, receive_message_export,
                                Hooked_ReceiveMessage, 7, "SNetReceiveMessage")) {
        Real_ReceiveMessage = (SNetReceiveMessage_t)g_receive_message_inline.trampoline;
    }

    if (g_gamedll) {
        if (StormHook_InstallInline(&g_osnet_tcp_send_inline,
                                    (uint8_t*)g_gamedll + OFF_OSNET_TCP_SEND,
                                    Hooked_OsNetTcpSend, 5,
                                    "OsNetTcpSend")) {
            Real_OsNetTcpSend =
                (OsNetTcpSend_t)g_osnet_tcp_send_inline.trampoline;
        }

        if (StormHook_InstallInline(&g_net_provider_add_game_inline,
                                    (uint8_t*)g_gamedll + OFF_NET_PROVIDER_ADD_GAME,
                                    Hooked_NetProviderAddGame, 7,
                                    "NetProviderAddGame")) {
            Real_NetProviderAddGame =
                (NetProviderAddGame_t)g_net_provider_add_game_inline.trampoline;
        }

        if (StormHook_InstallInline(&g_net_provider_leave_inline,
                                    (uint8_t*)g_gamedll + OFF_NET_PROVIDER_LEAVE,
                                    Hooked_NetProviderLeave, 7,
                                    "NetProviderLeave")) {
            Real_NetProviderLeave =
                (NetProviderLeave_t)g_net_provider_leave_inline.trampoline;
        }

        if (StormHook_InstallInline(&g_net_provider_leave_request_inline,
                                    (uint8_t*)g_gamedll + OFF_NET_PROVIDER_LEAVE_REQUEST,
                                    Hooked_NetProviderLeaveRequest, 9,
                                    "NetProviderLeaveRequest")) {
            Real_NetProviderLeaveRequest =
                (NetProviderLeaveRequest_t)g_net_provider_leave_request_inline.trampoline;
        }

        if (StormHook_InstallInline(&g_cnetdata_leave_request_inline,
                                    (uint8_t*)g_gamedll + OFF_CNETDATA_LEAVE_REQUEST,
                                    Hooked_CNetDataLeaveRequest, 8,
                                    "CNetDataLeaveRequest")) {
            Real_CNetDataLeaveRequest =
                (CNetDataLeaveRequest_t)g_cnetdata_leave_request_inline.trampoline;
        }

        if (StormHook_InstallInline(&g_cnetglue_build_setup_for_start_inline,
                                    (uint8_t*)g_gamedll + OFF_CNETGLUE_BUILD_SETUP_FOR_START,
                                    Hooked_CNetGlueBuildSetupForStart, 7,
                                    "CNetGlueBuildSetupForStart")) {
            Real_CNetGlueBuildSetupForStart =
                (CNetGlueBuildSetupForStart_t)g_cnetglue_build_setup_for_start_inline.trampoline;
        }

#if HOTJOIN_ENABLE_APPLY_START_TRACE
        if (StormHook_InstallInline(&g_cnetglue_apply_start_setup_inline,
                                    (uint8_t*)g_gamedll + OFF_CNETGLUE_APPLY_START_SETUP,
                                    Hooked_CNetGlueApplyStartSetup, 6,
                                    "CNetGlueApplyStartSetup")) {
            Real_CNetGlueApplyStartSetup =
                (CNetGlueApplyStartSetup_t)g_cnetglue_apply_start_setup_inline.trampoline;
        }
#endif

#if HOTJOIN_ENABLE_SETUP_TRACE
        if (StormHook_InstallInline(&g_cnetdata_copy_session_setup_inline,
                                    (uint8_t*)g_gamedll + OFF_CNETDATA_COPY_SESSION_SETUP,
                                    Hooked_CNetDataCopySessionSetup, 9,
                                    "CNetDataCopySessionSetup")) {
            Real_CNetDataCopySessionSetup =
                (CNetDataCopySessionSetup_t)g_cnetdata_copy_session_setup_inline.trampoline;
        }

        if (StormHook_InstallInline(&g_cnetdata_copy_current_setup_inline,
                                    (uint8_t*)g_gamedll + OFF_CNETDATA_COPY_CURRENT_SETUP,
                                    Hooked_CNetDataCopyCurrentSetup, 9,
                                    "CNetDataCopyCurrentSetup")) {
            Real_CNetDataCopyCurrentSetup =
                (CNetDataCopyCurrentSetup_t)g_cnetdata_copy_current_setup_inline.trampoline;
        }

        if (StormHook_InstallInline(&g_cnetglue_copy_validate_setup_inline,
                                    (uint8_t*)g_gamedll + OFF_CNETGLUE_COPY_VALIDATE_SETUP,
                                    Hooked_CNetGlueCopyValidateSetup, 8,
                                    "CNetGlueCopyValidateSetup")) {
            Real_CNetGlueCopyValidateSetup =
                (CNetGlueCopyValidateSetup_t)g_cnetglue_copy_validate_setup_inline.trampoline;
        }

        if (StormHook_InstallInline(&g_cnetglue_final_setup_check_inline,
                                    (uint8_t*)g_gamedll + OFF_CNETGLUE_FINAL_SETUP_CHECK,
                                    Hooked_CNetGlueFinalSetupCheck, 11,
                                    "CNetGlueFinalSetupCheck")) {
            Real_CNetGlueFinalSetupCheck =
                (CNetGlueSetupThiscall_t)g_cnetglue_final_setup_check_inline.trampoline;
        }

        if (StormHook_InstallInline(&g_cnetglue_apply_setup_to_game_inline,
                                    (uint8_t*)g_gamedll + OFF_CNETGLUE_APPLY_SETUP_TO_GAME,
                                    Hooked_CNetGlueApplySetupToGame, 9,
                                    "CNetGlueApplySetupToGame")) {
            Real_CNetGlueApplySetupToGame =
                (CNetGlueSetupThiscall_t)g_cnetglue_apply_setup_to_game_inline.trampoline;
        }

        if (StormHook_InstallInline(&g_cnetglue_init_setup_from_game_inline,
                                    (uint8_t*)g_gamedll + OFF_CNETGLUE_INIT_SETUP_FROM_GAME,
                                    Hooked_CNetGlueInitSetupFromGame, 11,
                                    "CNetGlueInitSetupFromGame")) {
            Real_CNetGlueInitSetupFromGame =
                (CNetGlueSetupThiscall_t)g_cnetglue_init_setup_from_game_inline.trampoline;
        }
#endif

        if (StormHook_InstallInline(&g_cnetdata_post_player_leave_inline,
                                    (uint8_t*)g_gamedll + OFF_CNETDATA_POST_PLAYER_LEAVE,
                                    Hooked_CNetDataPostPlayerLeave, 7,
                                    "CNetDataPostPlayerLeave")) {
            Real_CNetDataPostPlayerLeave =
                (CNetDataPostPlayerLeave_t)g_cnetdata_post_player_leave_inline.trampoline;
        }

        if (StormHook_InstallInline(&g_net_send_leave_req_inline,
                                    (uint8_t*)g_gamedll + OFF_NET_SEND_LEAVEREQ,
                                    Hooked_NetSendLeaveReq, 7,
                                    "NetSendLeaveReq")) {
            Real_NetSendLeaveReq =
                (NetSendLeaveReq_t)g_net_send_leave_req_inline.trampoline;
        }

        if (StormHook_InstallInline(&g_net_client_leave_inline,
                                    (uint8_t*)g_gamedll + OFF_NET_CLIENT_LEAVE,
                                    Hooked_NetClientLeave, 7,
                                    "NetClientLeave")) {
            Real_NetClientLeave =
                (NetClientLeave_t)g_net_client_leave_inline.trampoline;
        }

        void* net_send_body = (uint8_t*)g_gamedll + OFF_NET_CONNECTION_SEND + 17;
        if (StormHook_InstallInline(&g_net_connection_send_inline, net_send_body,
                                    Hooked_NetConnectionSend, 7,
                                    "NetConnectionSend")) {
            Real_NetConnectionSend =
                (NetConnectionSend_t)g_net_connection_send_inline.trampoline;
        }

        if (StormHook_InstallInline(&g_netclient_incoming_inline,
                                    (uint8_t*)g_gamedll + OFF_NET_CLIENT_INCOMING_ACTION,
                                    Hooked_NetClientIncomingAction, 7,
                                    "NetClientIncomingAction")) {
            Real_NetClientIncomingAction =
                (NetClientIncomingAction_t)g_netclient_incoming_inline.trampoline;
        }
        if (StormHook_InstallInline(&g_engine_action_inline,
                                    (uint8_t*)g_gamedll + OFF_ENGINE_NET_ACTION,
                                    Hooked_EngineNetAction, 7,
                                    "EngineNetAction")) {
            Real_EngineNetAction =
                (EngineNetAction_t)g_engine_action_inline.trampoline;
        }
        if (StormHook_InstallInline(&g_cnetdata_unpack_inline,
                                    (uint8_t*)g_gamedll + OFF_CNETDATA_UNPACK_TURNS,
                                    Hooked_CNetDataUnpackTurns, 7,
                                    "CNetDataUnpackTurns")) {
            Real_CNetDataUnpackTurns =
                (CNetDataUnpackTurns_t)g_cnetdata_unpack_inline.trampoline;
        }
        if (StormHook_InstallInline(&g_unit_select_inline,
                                    (uint8_t*)g_gamedll + OFF_NETCMD_UNIT_SELECT,
                                    Hooked_NetCommandUnitSelect, 7,
                                    "NetCommandUnitSelect")) {
            Real_NetCommandUnitSelect =
                (NetCommandThiscall_t)g_unit_select_inline.trampoline;
        }
        if (StormHook_InstallInline(&g_unit_order_inline,
                                    (uint8_t*)g_gamedll + OFF_NETCMD_UNIT_ORDER,
                                    Hooked_NetCommandUnitOrder, 7,
                                    "NetCommandUnitOrder")) {
            Real_NetCommandUnitOrder =
                (NetCommandThiscall_t)g_unit_order_inline.trampoline;
        }
        StormHook_InstallInline(&g_w3z_read_string_inline,
                                (uint8_t*)g_gamedll + OFF_W3Z_READ_STRING,
                                Hooked_W3zReadString, 6,
                                "W3zReadString64K");
        if (StormHook_InstallInline(&g_w3z_stream_read_str_inline,
                                    (uint8_t*)g_gamedll + OFF_W3Z_STREAM_READ_STR,
                                    Hooked_W3zStreamReadStr, 5,
                                    "W3zStreamReadStr64K")) {
            Real_W3zStreamReadStr =
                (W3zStreamReadStr_t)g_w3z_stream_read_str_inline.trampoline;
        }
        if (StormHook_InstallInline(&g_load_new_map_inline,
                                    (uint8_t*)g_gamedll + OFF_LOAD_NEW_MAP,
                                    Hooked_LoadNewMap, 7,
                                    "LoadNewMap")) {
            Real_LoadNewMap =
                (LoadNewMap_t)g_load_new_map_inline.trampoline;
        }
        {
            /* Permanent WC3 1.26a .w3z loader bugfix #3:
             * sub_6F45C170 (Game.dll+0x45C1D6) clamps >= 0x2000 to 0x1FFF (8191),
             * causing sub_6F42A3C0 to fail on 8192-element JASS arrays. */
            uint8_t* p = (uint8_t*)g_gamedll + OFF_W3Z_JASS_ARR_CLAMP;
            if (!g_w3z_jass_array_8192_patched &&
                p[0] == 0x72 && p[1] == 0x09 && p[2] == 0xB8 && p[3] == 0xFF && p[4] == 0x1F) {
                DWORD old_prot = 0;
                if (VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old_prot)) {
                    memcpy(g_w3z_jass_array_8192_original, p, 5);
                    p[0] = 0x76; /* jbe */
                    p[3] = 0x00;
                    p[4] = 0x20; /* 0x2000 */
                    VirtualProtect(p, 5, old_prot, &old_prot);
                    FlushInstructionCache(GetCurrentProcess(), p, 5);
                    g_w3z_jass_array_8192_patched = TRUE;
                    HotJoin_Log("StormHook: patched Game.dll+0x45C1D6 JASS array 8192-element .w3z bug");
                }
            }
        }
    }

    snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) {
        HotJoin_Log("StormHook: CreateToolhelp32Snapshot failed");
        return found_send > 0 || found_receive > 0;
    }

    me.dwSize = sizeof(me);
    if (Module32First(snap, &me)) {
        do {
            tried++;
            if (_stricmp(me.szModule, "Game.dll") != 0) {
                continue;
            }

            {
                int patched_send = PatchIATByValue(me.hModule, send_export, Hooked_SendTurn);
                int patched_receive = PatchIATByValue(me.hModule, receive_export, Hooked_ReceiveTurns);

                if (patched_send > 0) {
                    StormHook_Record(me.hModule, send_export, Hooked_SendTurn, "SNetSendTurn");
                    found_send += patched_send;
                    HotJoin_Log("StormHook: hooked SNetSendTurn in Game.dll entries=%d",
                                patched_send);
                }
                if (patched_receive > 0) {
                    StormHook_Record(me.hModule, receive_export, Hooked_ReceiveTurns, "SNetReceiveTurns");
                    found_receive += patched_receive;
                    HotJoin_Log("StormHook: hooked SNetReceiveTurns in Game.dll entries=%d",
                                patched_receive);
                }
            }
        } while (Module32Next(snap, &me));
    }
    CloseHandle(snap);

    HotJoin_Log("StormHook: scanned %d modules, hooked send=%d receive=%d",
                tried, found_send, found_receive);
    return found_send > 0 || found_receive > 0;
}

void StormHook_Remove(void) {
    StormHook_RestoreSetupJoinFailContinue();
    if (g_w3z_jass_array_8192_patched && g_gamedll) {
        uint8_t* p = (uint8_t*)g_gamedll + 0x45C1D6;
        DWORD old_prot = 0;
        if (VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old_prot)) {
            memcpy(p, g_w3z_jass_array_8192_original, 5);
            VirtualProtect(p, 5, old_prot, &old_prot);
            FlushInstructionCache(GetCurrentProcess(), p, 5);
        }
        g_w3z_jass_array_8192_patched = FALSE;
    }

    for (int i = 0; i < g_hook_count; i++) {
        if (g_hooks[i].module && g_hooks[i].original && g_hooks[i].hook) {
            int restored = PatchIATByValue(g_hooks[i].module,
                                           g_hooks[i].hook,
                                           g_hooks[i].original);
            HotJoin_Log("StormHook: removed %s entries=%d",
                        g_hooks[i].name ? g_hooks[i].name : "?",
                        restored);
        }
    }

    memset(g_hooks, 0, sizeof(g_hooks));
    g_hook_count = 0;
    StormHook_RemoveInline(&g_receive_inline);
    StormHook_RemoveInline(&g_send_inline);
    StormHook_RemoveInline(&g_receive_message_inline);
    StormHook_RemoveInline(&g_send_message_inline);
    StormHook_RemoveInline(&g_osnet_tcp_send_inline);
    StormHook_RemoveInline(&g_net_provider_add_game_inline);
    StormHook_RemoveInline(&g_net_provider_leave_inline);
    StormHook_RemoveInline(&g_net_provider_leave_request_inline);
    StormHook_RemoveInline(&g_cnetdata_leave_request_inline);
    StormHook_RemoveInline(&g_cnetglue_build_setup_for_start_inline);
    StormHook_RemoveInline(&g_cnetdata_copy_session_setup_inline);
    StormHook_RemoveInline(&g_cnetdata_copy_current_setup_inline);
    StormHook_RemoveInline(&g_cnetglue_copy_validate_setup_inline);
    StormHook_RemoveInline(&g_cnetglue_validate_slot_layout_inline);
    StormHook_RemoveInline(&g_cnetglue_final_setup_check_inline);
    StormHook_RemoveInline(&g_cnetglue_apply_setup_to_game_inline);
    StormHook_RemoveInline(&g_cnetglue_init_setup_from_game_inline);
    StormHook_RemoveInline(&g_cnetglue_apply_start_setup_inline);
    StormHook_RemoveInline(&g_cnetdata_post_player_leave_inline);
    StormHook_RemoveInline(&g_net_send_leave_req_inline);
    StormHook_RemoveInline(&g_net_client_leave_inline);
    StormHook_RemoveInline(&g_net_connection_send_inline);
    StormHook_RemoveInline(&g_netclient_incoming_inline);
    StormHook_RemoveInline(&g_engine_action_inline);
    StormHook_RemoveInline(&g_cnetdata_unpack_inline);
    StormHook_RemoveInline(&g_unit_select_inline);
    StormHook_RemoveInline(&g_unit_order_inline);
    StormHook_RemoveInline(&g_w3z_read_string_inline);
    StormHook_RemoveInline(&g_w3z_stream_read_str_inline);
    StormHook_RemoveInline(&g_load_new_map_inline);
    Real_NetConnectionSend = NULL;
    Real_NetProviderAddGame = NULL;
    Real_NetProviderLeave = NULL;
    Real_NetProviderLeaveRequest = NULL;
    Real_CNetDataLeaveRequest = NULL;
    Real_CNetGlueBuildSetupForStart = NULL;
    Real_CNetDataCopySessionSetup = NULL;
    Real_CNetDataCopyCurrentSetup = NULL;
    Real_CNetGlueCopyValidateSetup = NULL;
    Real_CNetGlueValidateSlotLayout = NULL;
    Real_CNetGlueFinalSetupCheck = NULL;
    Real_CNetGlueApplySetupToGame = NULL;
    Real_CNetGlueInitSetupFromGame = NULL;
    Real_CNetGlueApplyStartSetup = NULL;
    Real_CNetDataPostPlayerLeave = NULL;
    Real_NetSendLeaveReq = NULL;
    Real_NetClientLeave = NULL;
    Real_OsNetTcpSend = NULL;
    Real_NetClientIncomingAction = NULL;
    Real_EngineNetAction = NULL;
    Real_CNetDataUnpackTurns = NULL;
    Real_NetCommandUnitSelect = NULL;
    Real_NetCommandUnitOrder = NULL;
    Real_W3zStreamReadStr = NULL;
    Real_LoadNewMap = NULL;
    g_suppressed_setup_validation_tick = 0;
    StormHook_SetLastNetConnection(0);
    StormHook_DeleteLocks();
}
