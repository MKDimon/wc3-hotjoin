#include "diagnostics.h"
#include "packets.h"
#include "hotjoin.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#define DIAG_RING_COUNT 64
#define DIAG_LINE_MAX 768

static HotJoinDiagConfig g_diag;
static FILE* g_diag_log = NULL;
static CRITICAL_SECTION g_diag_lock;
static int g_diag_lock_init = 0;
static char g_diag_phase[64] = "INIT";
static char g_diag_ring[DIAG_RING_COUNT][DIAG_LINE_MAX];
static unsigned long g_diag_ring_next = 0;
static unsigned long g_diag_packet_seq = 0;
static LPTOP_LEVEL_EXCEPTION_FILTER g_prev_filter = NULL;

static void Diag_Lock(void) {
    if (g_diag_lock_init) {
        EnterCriticalSection(&g_diag_lock);
    }
}

static void Diag_Unlock(void) {
    if (g_diag_lock_init) {
        LeaveCriticalSection(&g_diag_lock);
    }
}

static void Diag_CopyString(char* dst, size_t dst_size, const char* src) {
    if (!dst || dst_size == 0) return;
    if (!src) src = "";
    snprintf(dst, dst_size, "%s", src);
}

static void Diag_GetExeDir(char* out, size_t out_size) {
    DWORD len;
    char* slash;

    if (!out || out_size == 0) return;
    out[0] = 0;
    len = GetModuleFileNameA(NULL, out, (DWORD)out_size);
    if (len == 0 || len >= out_size) {
        Diag_CopyString(out, out_size, ".");
        return;
    }
    slash = strrchr(out, '\\');
    if (!slash) slash = strrchr(out, '/');
    if (slash) {
        slash[1] = 0;
    }
}

static int Diag_ReadBool(const char* key, int def_value) {
    return GetPrivateProfileIntA("hotjoin", key, def_value,
                                 g_diag.config_path) ? 1 : 0;
}

static int Diag_ReadInt(const char* key, int def_value) {
    return GetPrivateProfileIntA("hotjoin", key, def_value,
                                 g_diag.config_path);
}

static HotJoinDiagMode Diag_ParseMode(const char* mode) {
    if (!mode || !mode[0]) return HOTJOIN_MODE_ACTIVE_SYNC;
    if (_stricmp(mode, "discover_only") == 0) return HOTJOIN_MODE_DISCOVER_ONLY;
    if (_stricmp(mode, "lobby_join") == 0) return HOTJOIN_MODE_LOBBY_JOIN;
    if (_stricmp(mode, "hotstart_loading") == 0) return HOTJOIN_MODE_HOTSTART_LOADING;
    if (_stricmp(mode, "active_sync") == 0) return HOTJOIN_MODE_ACTIVE_SYNC;
    return HOTJOIN_MODE_ACTIVE_SYNC;
}

static const char* Diag_ModeNameOf(HotJoinDiagMode mode) {
    switch (mode) {
    case HOTJOIN_MODE_DISCOVER_ONLY:    return "discover_only";
    case HOTJOIN_MODE_LOBBY_JOIN:       return "lobby_join";
    case HOTJOIN_MODE_HOTSTART_LOADING: return "hotstart_loading";
    case HOTJOIN_MODE_ACTIVE_SYNC:      return "active_sync";
    default:                            return "unknown";
    }
}

static const char* Diag_PacketName(uint8_t id) {
    switch (id) {
    case W3GS_PING_FROM_HOST:       return "PING_FROM_HOST";
    case W3GS_SLOTINFOJOIN:         return "SLOTINFOJOIN";
    case W3GS_PLAYERINFO:           return "PLAYERINFO";
    case W3GS_PLAYERLEFT:           return "PLAYERLEFT";
    case W3GS_PLAYERLOADED:         return "PLAYERLOADED";
    case W3GS_SLOTINFO:             return "SLOTINFO";
    case W3GS_COUNTDOWN_START:      return "COUNTDOWN_START";
    case W3GS_COUNTDOWN_END:        return "COUNTDOWN_END";
    case W3GS_INCOMING_ACTION:      return "INCOMING_ACTION";
    case W3GS_CHAT_FROM_HOST:       return "CHAT_FROM_HOST";
    case W3GS_SEARCHGAME:           return "SEARCHGAME";
    case W3GS_GAMEINFO:             return "GAMEINFO";
    case W3GS_CREATEGAME:           return "CREATEGAME";
    case W3GS_REFRESHGAME:          return "REFRESHGAME";
    case W3GS_REQJOIN:              return "REQJOIN";
    case W3GS_LEAVEREQ:             return "LEAVEREQ";
    case W3GS_GAMELOADED_SELF:      return "GAMELOADED_SELF";
    case W3GS_OUTGOING_ACTION:      return "OUTGOING_ACTION";
    case W3GS_OUTGOING_KEEPALIVE:   return "OUTGOING_KEEPALIVE";
    case W3GS_CHAT_TO_HOST:         return "CHAT_TO_HOST";
    case W3GS_PONG_TO_HOST:         return "PONG_TO_HOST";
    case W3GS_MAPCHECK:             return "MAPCHECK";
    case W3GS_MAPSIZE:              return "MAPSIZE";
    case W3GS_MAPPARTOK:            return "MAPPARTOK";
    case W3GS_MAPPARTNOTOK:         return "MAPPARTNOTOK";
    case W3GS_STARTDOWNLOAD:        return "STARTDOWNLOAD";
    case W3GS_MAPPART:              return "MAPPART";
    default:                        return "UNKNOWN";
    }
}

static void Diag_Sanitize(char* text) {
    if (!text) return;
    for (char* p = text; *p; p++) {
        char c = *p;
        if (!((c >= '0' && c <= '9') ||
              (c >= 'A' && c <= 'Z') ||
              (c >= 'a' && c <= 'z') ||
              c == '_' || c == '-' || c == '.')) {
            *p = '_';
        }
    }
}

static void Diag_AppendRingLocked(const char* line) {
    if (!line) return;
    snprintf(g_diag_ring[g_diag_ring_next % DIAG_RING_COUNT],
             DIAG_LINE_MAX, "%s", line);
    g_diag_ring_next++;
}

static uintptr_t Diag_ModuleBaseFromAddress(uintptr_t addr, char* name, size_t name_size) {
    MEMORY_BASIC_INFORMATION mbi;
    HMODULE module;
    char path[MAX_PATH];
    char* slash;

    if (name && name_size) name[0] = 0;
    if (!addr || VirtualQuery((const void*)addr, &mbi, sizeof(mbi)) == 0) {
        return 0;
    }
    module = (HMODULE)mbi.AllocationBase;
    if (name && name_size &&
        GetModuleFileNameA(module, path, sizeof(path)) > 0) {
        slash = strrchr(path, '\\');
        snprintf(name, name_size, "%s", slash ? slash + 1 : path);
    }
    return (uintptr_t)module;
}

static LONG WINAPI Diag_UnhandledException(EXCEPTION_POINTERS* ep) {
    char path[MAX_PATH * 2];
    FILE* f;
    uintptr_t ip = 0;
    uintptr_t base = 0;
    char module[MAX_PATH];
    unsigned long next;

#if defined(_M_IX86) || defined(__i386__)
    if (ep && ep->ContextRecord) {
        ip = (uintptr_t)ep->ContextRecord->Eip;
    }
#endif
    base = Diag_ModuleBaseFromAddress(ip, module, sizeof(module));

    snprintf(path, sizeof(path), "%s\\crash_%lu.txt",
             g_diag.trace_dir, (unsigned long)GetCurrentProcessId());
    f = fopen(path, "w");
    if (f) {
        fprintf(f, "HotJoin crash recorder\n");
        fprintf(f, "build=%s %s version=%s\n", __DATE__, __TIME__, HOTJOIN_VERSION);
        fprintf(f, "mode=%s phase=%s pid=%lu tid=%lu\n",
                Diag_ModeName(), g_diag_phase,
                (unsigned long)GetCurrentProcessId(),
                (unsigned long)GetCurrentThreadId());
        if (ep && ep->ExceptionRecord) {
            fprintf(f, "exception=0x%08lX address=0x%08lX module=%s+0x%08lX\n",
                    (unsigned long)ep->ExceptionRecord->ExceptionCode,
                    (unsigned long)ip,
                    module[0] ? module : "?",
                    (unsigned long)(base ? ip - base : 0));
        }
        fprintf(f, "\nlast_events:\n");
        Diag_Lock();
        next = g_diag_ring_next;
        for (unsigned long i = 0; i < DIAG_RING_COUNT; i++) {
            unsigned long idx = (next + i) % DIAG_RING_COUNT;
            if (g_diag_ring[idx][0]) {
                fprintf(f, "%s\n", g_diag_ring[idx]);
            }
        }
        Diag_Unlock();
        fclose(f);
    }

    if (g_prev_filter) {
        return g_prev_filter(ep);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static LONG WINAPI Diag_VectoredException(EXCEPTION_POINTERS* ep) {
    if (!ep || !ep->ExceptionRecord) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code < 0x80000000u || code == 0x406D1388u) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    static volatile LONG s_veh_logged = 0;
    if (InterlockedIncrement(&s_veh_logged) <= 8) {
        uintptr_t ip = 0, sp = 0;
        char module[MAX_PATH];
        uintptr_t base = 0;
#if defined(_M_IX86) || defined(__i386__)
        if (ep->ContextRecord) {
            ip = (uintptr_t)ep->ContextRecord->Eip;
            sp = (uintptr_t)ep->ContextRecord->Esp;
        }
#endif
        base = Diag_ModuleBaseFromAddress(ip, module, sizeof(module));
        if (g_diag_log) {
            fprintf(g_diag_log,
                    "CRASH-VEH: code=0x%08lX eip=0x%08lX module=%s+0x%06lX esp=0x%08lX addr=0x%08lX\n",
                    (unsigned long)code,
                    (unsigned long)ip,
                    module[0] ? module : "?",
                    (unsigned long)(base ? ip - base : 0),
                    (unsigned long)sp,
                    (unsigned long)(ep->ExceptionRecord->NumberParameters >= 2
                                    ? ep->ExceptionRecord->ExceptionInformation[1] : 0));
            if (sp) {
                uint32_t* st = (uint32_t*)sp;
                fprintf(g_diag_log, "CRASH-VEH-STACK:");
                for (int i = 0; i < 16; i++) {
                    fprintf(g_diag_log, " %08lX", (unsigned long)st[i]);
                }
                fprintf(g_diag_log, "\n");
            }
            fflush(g_diag_log);
        }
        Diag_UnhandledException(ep);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static void Diag_LoadConfig(void) {
    char exe_dir[MAX_PATH * 2];
    char mode[64];
    SYSTEMTIME st;

    memset(&g_diag, 0, sizeof(g_diag));
    Diag_GetExeDir(exe_dir, sizeof(exe_dir));
    snprintf(g_diag.config_path, sizeof(g_diag.config_path),
             "%shotjoin.ini", exe_dir);

    GetPrivateProfileStringA("hotjoin", "mode", "active_sync",
                             mode, sizeof(mode), g_diag.config_path);
    g_diag.mode = Diag_ParseMode(mode);
    g_diag.trace_packets = Diag_ReadBool("trace_packets", 1);
    g_diag.trace_setup = Diag_ReadBool("trace_setup", 1);
    g_diag.trace_memory = Diag_ReadBool("trace_memory", 1);
    g_diag.crash_recorder = Diag_ReadBool("crash_recorder", 1);
    g_diag.packet_dump_limit = Diag_ReadInt("packet_dump_limit", 512);
    g_diag.auto_hotstart = Diag_ReadBool("auto_hotstart",
        g_diag.mode >= HOTJOIN_MODE_HOTSTART_LOADING ? 1 : 0);
    g_diag.enable_storm_probe = Diag_ReadBool("enable_storm_probe", 0);
    g_diag.enable_memory_probe = Diag_ReadBool("enable_memory_probe", 0);
    g_diag.enable_synthetic_setup = Diag_ReadBool("enable_synthetic_setup",
        g_diag.mode >= HOTJOIN_MODE_HOTSTART_LOADING ? 1 : 0);
    g_diag.enable_turn_bridge = Diag_ReadBool("enable_turn_bridge",
        g_diag.mode >= HOTJOIN_MODE_ACTIVE_SYNC ? 1 : 0);
    g_diag.enable_replay_catchup = Diag_ReadBool("enable_replay_catchup", 0);
    g_diag.enable_replay_realtime = Diag_ReadBool("enable_replay_realtime", 0);
    g_diag.enable_wait_barrier = Diag_ReadBool("enable_wait_barrier", 0);
    g_diag.enable_world_sync_apply = Diag_ReadBool("enable_world_sync_apply", 0);
    g_diag.enable_credit_clamp = Diag_ReadBool("enable_credit_clamp", 1);
    g_diag.credit_clamp_ms = Diag_ReadInt("credit_clamp_ms", 0);

    GetLocalTime(&st);
    snprintf(g_diag.run_id, sizeof(g_diag.run_id),
             "%04u%02u%02u_%02u%02u%02u_%lu",
             st.wYear, st.wMonth, st.wDay,
             st.wHour, st.wMinute, st.wSecond,
             (unsigned long)GetCurrentProcessId());

    snprintf(g_diag.trace_dir, sizeof(g_diag.trace_dir),
             "%shotjoin_trace\\%s", exe_dir, g_diag.run_id);
}

void Diag_Init(void) {
    char packets_dir[MAX_PATH * 2];
    char log_path[MAX_PATH * 2];
    char root_dir[MAX_PATH * 2];
    char* slash;

    InitializeCriticalSection(&g_diag_lock);
    g_diag_lock_init = 1;
    Diag_LoadConfig();

    snprintf(root_dir, sizeof(root_dir), "%s", g_diag.trace_dir);
    slash = strrchr(root_dir, '\\');
    if (slash) {
        *slash = 0;
        CreateDirectoryA(root_dir, NULL);
    }
    CreateDirectoryA(g_diag.trace_dir, NULL);
    snprintf(packets_dir, sizeof(packets_dir), "%s\\packets", g_diag.trace_dir);
    CreateDirectoryA(packets_dir, NULL);

    snprintf(log_path, sizeof(log_path), "%s\\process_%lu.log",
             g_diag.trace_dir, (unsigned long)GetCurrentProcessId());
    g_diag_log = fopen(log_path, "a");
    if (g_diag_log) {
        fprintf(g_diag_log, "HotJoin diagnostics started\n");
        fprintf(g_diag_log, "build=%s %s version=%s\n",
                __DATE__, __TIME__, HOTJOIN_VERSION);
        fprintf(g_diag_log, "pid=%lu trace_dir=%s\n",
                (unsigned long)GetCurrentProcessId(), g_diag.trace_dir);
        fprintf(g_diag_log, "config=%s mode=%s trace_packets=%d trace_setup=%d trace_memory=%d crash_recorder=%d packet_dump_limit=%d auto_hotstart=%d storm_probe=%d memory_probe=%d synthetic_setup=%d turn_bridge=%d replay_catchup=%d replay_realtime=%d wait_barrier=%d world_sync_apply=%d credit_clamp=%d credit_clamp_ms=%d\n",
                g_diag.config_path, Diag_ModeName(), g_diag.trace_packets,
                g_diag.trace_setup, g_diag.trace_memory, g_diag.crash_recorder,
                g_diag.packet_dump_limit, g_diag.auto_hotstart,
                g_diag.enable_storm_probe, g_diag.enable_memory_probe,
                g_diag.enable_synthetic_setup, g_diag.enable_turn_bridge,
                g_diag.enable_replay_catchup, g_diag.enable_replay_realtime,
                g_diag.enable_wait_barrier, g_diag.enable_world_sync_apply,
                g_diag.enable_credit_clamp, g_diag.credit_clamp_ms);
        fflush(g_diag_log);
    }

    if (g_diag.crash_recorder) {
        g_prev_filter = SetUnhandledExceptionFilter(Diag_UnhandledException);
        AddVectoredExceptionHandler(1, Diag_VectoredException);
    }
}

void Diag_Shutdown(void) {
    if (g_diag_log) {
        fprintf(g_diag_log, "HotJoin diagnostics stopped\n");
        fflush(g_diag_log);
        fclose(g_diag_log);
        g_diag_log = NULL;
    }
    if (g_diag_lock_init) {
        DeleteCriticalSection(&g_diag_lock);
        g_diag_lock_init = 0;
    }
}

const HotJoinDiagConfig* Diag_Config(void) {
    return &g_diag;
}

const char* Diag_ModeName(void) {
    return Diag_ModeNameOf(g_diag.mode);
}

void Diag_LogFullLine(const char* line) {
    if (!line) return;
    Diag_Lock();
    Diag_AppendRingLocked(line);
    if (g_diag_log) {
        fputs(line, g_diag_log);
        fputc('\n', g_diag_log);
        fflush(g_diag_log);
    }
    Diag_Unlock();
}

void Diag_RecordEvent(const char* phase, const char* fmt, ...) {
    char msg[DIAG_LINE_MAX];
    char full[DIAG_LINE_MAX + 96];
    va_list args;

    if (!fmt) return;
    va_start(args, fmt);
    vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    snprintf(full, sizeof(full), "[TRACE phase=%s] %s",
             phase ? phase : g_diag_phase, msg);
    Diag_LogFullLine(full);
}

void Diag_SetPhase(const char* phase) {
    if (!phase || !phase[0]) return;
    Diag_Lock();
    snprintf(g_diag_phase, sizeof(g_diag_phase), "%s", phase);
    Diag_Unlock();
}

static void Diag_WriteHex(FILE* f, const uint8_t* data, int len) {
    for (int i = 0; i < len; i++) {
        if ((i % 16) == 0) fprintf(f, "\n%04X: ", i);
        fprintf(f, "%02X ", data[i]);
    }
    fprintf(f, "\n");
}

static void Diag_DecodePacketText(FILE* f, const uint8_t* data, int len) {
    uint8_t id;
    uint16_t pkt_len;

    if (!f || !data || len <= 0) return;
    if (len < 4 || data[0] != W3GS_HEADER) {
        fprintf(f, "non_w3gs len=%d first=%02X\n", len, data[0]);
        return;
    }
    id = data[1];
    pkt_len = *(const uint16_t*)(data + 2);
    fprintf(f, "id=%s/0x%02X pkt_len=%u buffer_len=%d\n",
            Diag_PacketName(id), id, pkt_len, len);

    switch (id) {
    case W3GS_REQJOIN:
        if (len >= 20) {
            const char* name = (const char*)(data + 19);
            // %.*s precision is an upper bound, not the buffer length: a name
            // with no NUL would scan up to `prec` bytes, reading past the packet.
            // Clamp precision to the bytes actually inside the captured packet.
            int name_max = len - 19;
            if (name_max > 31) name_max = 31;
            fprintf(f, "host_counter=0x%08lX entry_key=0x%08lX listen_port=%u name='%.*s'\n",
                    (unsigned long)*(const uint32_t*)(data + 4),
                    (unsigned long)*(const uint32_t*)(data + 8),
                    (unsigned)*(const uint16_t*)(data + 13),
                    name_max, name);
        }
        break;
    case W3GS_MAPSIZE:
        if (len >= 13) {
            fprintf(f, "map_flag=%u map_size=%lu\n",
                    (unsigned)data[8],
                    (unsigned long)*(const uint32_t*)(data + 9));
        }
        break;
    case W3GS_LEAVEREQ:
        if (len >= 8) {
            fprintf(f, "leave_reason=%lu\n",
                    (unsigned long)*(const uint32_t*)(data + 4));
        }
        break;
    case W3GS_SLOTINFO:
    case W3GS_SLOTINFOJOIN:
        if (len >= 13) {
            uint8_t slots = data[6];
            int seed_pos = 7 + slots * 9;
            fprintf(f, "slot_info_size=%u slots=%u\n",
                    (unsigned)*(const uint16_t*)(data + 4),
                    (unsigned)slots);
            if (seed_pos + 6 <= len) {
                fprintf(f, "seed=0x%08lX layout=%u players=%u\n",
                        (unsigned long)*(const uint32_t*)(data + seed_pos),
                        (unsigned)data[seed_pos + 4],
                        (unsigned)data[seed_pos + 5]);
            }
        }
        break;
    case W3GS_MAPCHECK:
        if (len >= 16) {
            int path_start = 8;
            int path_end = path_start;
            while (path_end < len && data[path_end] != 0) path_end++;
            fprintf(f, "map_path='%.*s'\n",
                    path_end - path_start, (const char*)(data + path_start));
            if (path_end + 13 <= len) {
                fprintf(f, "map_size=%lu file_crc=0x%08lX xoro=0x%08lX\n",
                        (unsigned long)*(const uint32_t*)(data + path_end + 1),
                        (unsigned long)*(const uint32_t*)(data + path_end + 5),
                        (unsigned long)*(const uint32_t*)(data + path_end + 9));
            }
        }
        break;
    case W3GS_GAMEINFO:
        if (len >= 24) {
            int name_start = 20;
            int name_end = name_start;
            while (name_end < len && data[name_end] != 0) name_end++;
            fprintf(f, "game_name='%.*s' host_counter=0x%08lX entry_key=0x%08lX\n",
                    name_end - name_start, (const char*)(data + name_start),
                    (unsigned long)*(const uint32_t*)(data + 12),
                    (unsigned long)*(const uint32_t*)(data + 16));
        }
        break;
    default:
        break;
    }
}

void Diag_DumpPacket(const char* phase,
                     const char* direction,
                     const char* label,
                     const uint8_t* data,
                     int len) {
    char safe_phase[64];
    char safe_dir[32];
    char safe_label[96];
    char bin_path[MAX_PATH * 2];
    char txt_path[MAX_PATH * 2];
    FILE* f;
    unsigned long seq;
    uint8_t id = 0;

    if (!g_diag.trace_packets || !data || len <= 0) {
        return;
    }

    Diag_Lock();
    if (g_diag.packet_dump_limit >= 0 &&
        (int)g_diag_packet_seq >= g_diag.packet_dump_limit) {
        Diag_Unlock();
        return;
    }
    seq = g_diag_packet_seq++;
    Diag_Unlock();

    if (len >= 2 && data[0] == W3GS_HEADER) {
        id = data[1];
    }

    snprintf(safe_phase, sizeof(safe_phase), "%s", phase ? phase : "packet");
    snprintf(safe_dir, sizeof(safe_dir), "%s", direction ? direction : "x");
    snprintf(safe_label, sizeof(safe_label), "%s", label ? label :
             (id ? Diag_PacketName(id) : "data"));
    Diag_Sanitize(safe_phase);
    Diag_Sanitize(safe_dir);
    Diag_Sanitize(safe_label);

    snprintf(bin_path, sizeof(bin_path), "%s\\packets\\%05lu_%s_%s_%s.bin",
             g_diag.trace_dir, seq, safe_phase, safe_dir, safe_label);
    snprintf(txt_path, sizeof(txt_path), "%s\\packets\\%05lu_%s_%s_%s.txt",
             g_diag.trace_dir, seq, safe_phase, safe_dir, safe_label);

    f = fopen(bin_path, "wb");
    if (f) {
        fwrite(data, 1, (size_t)len, f);
        fclose(f);
    }
    f = fopen(txt_path, "w");
    if (f) {
        fprintf(f, "seq=%lu phase=%s direction=%s label=%s len=%d\n",
                seq, phase ? phase : "-", direction ? direction : "-",
                label ? label : "-", len);
        Diag_DecodePacketText(f, data, len);
        Diag_WriteHex(f, data, len);
        fclose(f);
    }
}

int Diag_AllowLobbyJoin(void) {
    return g_diag.mode >= HOTJOIN_MODE_LOBBY_JOIN;
}

int Diag_AllowHotstart(void) {
    return g_diag.mode >= HOTJOIN_MODE_HOTSTART_LOADING;
}

int Diag_AllowActiveSync(void) {
    return g_diag.mode >= HOTJOIN_MODE_ACTIVE_SYNC;
}

int Diag_AutoHotstartEnabled(void) {
    return g_diag.auto_hotstart && Diag_AllowHotstart();
}

int Diag_EnableStormProbe(void) {
    return g_diag.enable_storm_probe;
}

int Diag_EnableMemoryProbe(void) {
    return g_diag.enable_memory_probe;
}

int Diag_EnableSyntheticSetup(void) {
    return g_diag.enable_synthetic_setup && Diag_AllowHotstart();
}

int Diag_EnableTurnBridge(void) {
    return g_diag.enable_turn_bridge && Diag_AllowActiveSync();
}

int Diag_EnableReplayCatchup(void) {
    return g_diag.enable_replay_catchup && Diag_AllowActiveSync();
}

int Diag_EnableReplayRealtime(void) {
    return g_diag.enable_replay_realtime && Diag_EnableReplayCatchup();
}

int Diag_EnableWaitBarrier(void) {
    return g_diag.enable_wait_barrier && Diag_AllowActiveSync();
}

int Diag_EnableWorldSyncApply(void) {
    return g_diag.enable_world_sync_apply;
}

int Diag_EnableCreditClamp(void) {
    return g_diag.enable_credit_clamp && Diag_AllowActiveSync();
}

int Diag_CreditClampMs(void) {
    return g_diag.credit_clamp_ms;
}
