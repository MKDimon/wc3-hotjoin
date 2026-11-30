#include "tcp_sniff.h"
#include "addresses.h"
#include "hotjoin.h"
#include "inject.h"
#include "storm_hook.h"
#include "diagnostics.h"
#include <winsock2.h>
#include <windows.h>
#include <tlhelp32.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(__GNUC__)
#define HOTJOIN_RETURN_ADDRESS() __builtin_return_address(0)
#elif defined(_MSC_VER)
#include <intrin.h>
#define HOTJOIN_RETURN_ADDRESS() _ReturnAddress()
#else
#define HOTJOIN_RETURN_ADDRESS() NULL
#endif

typedef int (WSAAPI *recv_func_t)(SOCKET s, char* buf, int len, int flags);
typedef int (WSAAPI *send_func_t)(SOCKET s, const char* buf, int len, int flags);
typedef int (WSAAPI *wsarecv_func_t)(SOCKET s, LPWSABUF buffers, DWORD buffer_count,
                                     LPDWORD bytes_received, LPDWORD flags,
                                     LPWSAOVERLAPPED overlapped,
                                     LPWSAOVERLAPPED_COMPLETION_ROUTINE completion);

typedef struct {
    ULONG_PTR* thunk;
    ULONG_PTR original;
    char module_name[64];
    char dll_name[32];
    char func_name[16];
} TcpHookRecord;

#define TCP_SNIFF_MAX_HOOKS 256

static recv_func_t Real_recv_wsock32 = NULL;
static send_func_t Real_send_wsock32 = NULL;
static recv_func_t Real_recv_ws2 = NULL;
static send_func_t Real_send_ws2 = NULL;
static wsarecv_func_t Real_WSARecv_ws2 = NULL;
static TcpHookRecord g_hooks[TCP_SNIFF_MAX_HOOKS];
static int g_hook_count = 0;
static volatile LONG g_logging = 0;

static DWORD g_last_empty_action_recv_log = 0;
static DWORD g_last_empty_action_send_log = 0;
static DWORD g_last_keepalive_log = 0;
static uint32_t g_empty_action_recv_suppressed = 0;
static uint32_t g_empty_action_send_suppressed = 0;
static uint32_t g_keepalive_suppressed = 0;

static const char* BaseName(const char* path) {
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

static void FormatCaller(void* caller, char* out, size_t out_size) {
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
                     BaseName(path),
                     (unsigned long)((uintptr_t)caller - (uintptr_t)module));
            return;
        }
    }

    snprintf(out, out_size, "0x%08lX", (unsigned long)(uintptr_t)caller);
}

static int IsTrackedCodeModule(const char* caller_text) {
    if (!caller_text) return 0;
    return strstr(caller_text, "Game.dll+") != NULL ||
           strstr(caller_text, "Storm.dll+") != NULL ||
           strstr(caller_text, "war3.exe+") != NULL ||
           strstr(caller_text, "War3.exe+") != NULL ||
           strstr(caller_text, "hotjoin.mix+") != NULL;
}

static int IsExecutableAddress(void* ptr, char* out, size_t out_size) {
    MEMORY_BASIC_INFORMATION mbi;
    DWORD protect;

    if (!ptr) return 0;
    if (VirtualQuery(ptr, &mbi, sizeof(mbi)) == 0) return 0;
    if (mbi.State != MEM_COMMIT) return 0;
    if ((mbi.Protect & PAGE_GUARD) || (mbi.Protect & PAGE_NOACCESS)) return 0;

    protect = mbi.Protect & 0xFF;
    if (protect != PAGE_EXECUTE &&
        protect != PAGE_EXECUTE_READ &&
        protect != PAGE_EXECUTE_READWRITE &&
        protect != PAGE_EXECUTE_WRITECOPY) {
        return 0;
    }

    FormatCaller(ptr, out, out_size);
    return IsTrackedCodeModule(out);
}

static void LogStackScan(const char* label) {
    MEMORY_BASIC_INFORMATION mbi;
    uintptr_t local_marker = 0;
    uintptr_t cursor;
    uintptr_t region_end;
    uintptr_t scan_end;
    int logged = 0;
    int total = 0;

    if (VirtualQuery(&local_marker, &mbi, sizeof(mbi)) == 0 ||
        mbi.State != MEM_COMMIT ||
        (mbi.Protect & PAGE_GUARD) ||
        (mbi.Protect & PAGE_NOACCESS)) {
        HotJoin_Log("TcpSniff: %s stackscan unavailable",
                    label ? label : "stackscan");
        return;
    }

    cursor = (uintptr_t)&local_marker;
    cursor &= ~(uintptr_t)(sizeof(uintptr_t) - 1);
    region_end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
    scan_end = cursor + 0x5000;
    if (scan_end < cursor || scan_end > region_end) {
        scan_end = region_end;
    }

    HotJoin_Log("TcpSniff: %s stackscan sp=0x%08lX region=0x%08lX..0x%08lX bytes=%lu",
                label ? label : "stackscan",
                (unsigned long)cursor,
                (unsigned long)(uintptr_t)mbi.BaseAddress,
                (unsigned long)region_end,
                (unsigned long)(scan_end - cursor));

    for (; cursor + sizeof(uintptr_t) <= scan_end; cursor += sizeof(uintptr_t)) {
        uintptr_t value = *(uintptr_t*)cursor;
        char frame_text[MAX_PATH + 32];

        if (!IsExecutableAddress((void*)value, frame_text, sizeof(frame_text))) {
            continue;
        }

        total++;
        if (logged < 64) {
            HotJoin_Log("TcpSniff: %s stackscan[%d] sp+0x%04lX value=%s",
                        label ? label : "stackscan",
                        logged,
                        (unsigned long)(cursor - ((uintptr_t)&local_marker &
                                                   ~(uintptr_t)(sizeof(uintptr_t) - 1))),
                        frame_text);
            logged++;
        }
    }

    HotJoin_Log("TcpSniff: %s stackscan total_candidates=%d logged=%d",
                label ? label : "stackscan", total, logged);
}

typedef USHORT (WINAPI *RtlCaptureStackBackTrace_t)(ULONG frames_to_skip,
                                                    ULONG frames_to_capture,
                                                    PVOID* backtrace,
                                                    PULONG backtrace_hash);

static void LogCallStack(const char* label, int frames_to_skip) {
    static RtlCaptureStackBackTrace_t capture = NULL;
    void* frames[16];
    USHORT count;

    if (!capture) {
        HMODULE ntdll = GetModuleHandleA("ntdll.dll");
        if (ntdll) {
            capture = (RtlCaptureStackBackTrace_t)GetProcAddress(
                ntdll, "RtlCaptureStackBackTrace");
        }
    }
    if (!capture) {
        HotJoin_Log("TcpSniff: %s stack unavailable", label ? label : "?");
        return;
    }

    count = capture((ULONG)frames_to_skip, (ULONG)(sizeof(frames) / sizeof(frames[0])),
                    frames, NULL);
    HotJoin_Log("TcpSniff: %s stack_count=%u skip=%d",
                label ? label : "stack", (unsigned)count, frames_to_skip);
    for (USHORT i = 0; i < count; i++) {
        char frame_text[MAX_PATH + 32];
        FormatCaller(frames[i], frame_text, sizeof(frame_text));
        HotJoin_Log("TcpSniff: %s stack[%u]=%s",
                    label ? label : "stack", (unsigned)i, frame_text);
    }
}

static uint16_t ReadLe16(const uint8_t* p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t ReadLe32(const uint8_t* p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static int IsRecvDirection(const char* direction) {
    return direction &&
           (strncmp(direction, "recv", 4) == 0 ||
            strncmp(direction, "WSARecv", 7) == 0);
}

static const char* PacketName(uint8_t id) {
    switch (id) {
    case W3GS_PING_FROM_HOST:     return "PING_FROM_HOST";
    case W3GS_SLOTINFOJOIN:       return "SLOTINFOJOIN";
    case W3GS_REJECTJOIN:         return "REJECTJOIN";
    case W3GS_PLAYERINFO:         return "PLAYERINFO";
    case W3GS_PLAYERLEFT:         return "PLAYERLEFT";
    case W3GS_PLAYERLOADED:       return "PLAYERLOADED";
    case W3GS_SLOTINFO:           return "SLOTINFO";
    case W3GS_COUNTDOWN_START:    return "COUNTDOWN_START";
    case W3GS_COUNTDOWN_END:      return "COUNTDOWN_END";
    case W3GS_INCOMING_ACTION:    return "INCOMING_ACTION";
    case W3GS_CHAT_FROM_HOST:     return "CHAT_FROM_HOST";
    case W3GS_REQJOIN:            return "REQJOIN";
    case W3GS_LEAVEREQ:           return "LEAVEREQ";
    case W3GS_GAMELOADED_SELF:    return "GAMELOADED_SELF";
    case W3GS_OUTGOING_ACTION:    return "OUTGOING_ACTION";
    case W3GS_OUTGOING_KEEPALIVE: return "OUTGOING_KEEPALIVE";
    case W3GS_CHAT_TO_HOST:       return "CHAT_TO_HOST";
    case W3GS_MAPCHECK:           return "MAPCHECK";
    case W3GS_STARTDOWNLOAD:      return "STARTDOWNLOAD";
    case W3GS_MAPSIZE:            return "MAPSIZE";
    case W3GS_MAPPART:            return "MAPPART";
    case W3GS_MAPPARTOK:          return "MAPPARTOK";
    case W3GS_MAPPARTNOTOK:       return "MAPPARTNOTOK";
    case W3GS_PONG_TO_HOST:       return "PONG_TO_HOST";
    case W3GS_INCOMING_ACTION2:   return "INCOMING_ACTION2";
    default:                      return "?";
    }
}

static void AppendPacketExtra(char* extra, size_t extra_size,
                              const uint8_t* pkt, uint16_t pkt_len) {
    uint8_t id = pkt[1];

    if (!extra || extra_size == 0) return;
    extra[0] = '\0';

    switch (id) {
    case W3GS_SLOTINFOJOIN:
    case W3GS_SLOTINFO:
        if (pkt_len >= 13) {
            uint8_t num_slots = pkt[6];
            int seed_pos = 7 + (int)num_slots * 9;
            if (num_slots > 0 && num_slots <= MAX_TOTAL_SLOTS &&
                seed_pos + 6 <= pkt_len) {
                uint32_t seed = ReadLe32(pkt + seed_pos);
                uint8_t layout = pkt[seed_pos + 4];
                uint8_t players = pkt[seed_pos + 5];
                int random_races = 0;
                for (int i = 0; i < (int)num_slots; i++) {
                    int slot_pos = 7 + i * 9;
                    if (slot_pos + 9 <= pkt_len && (pkt[slot_pos + 6] & 0x20) != 0) {
                        random_races++;
                    }
                }
                if (id == W3GS_SLOTINFOJOIN && pkt_len >= 21) {
                    uint8_t assigned_pid = pkt[pkt_len - 17];
                    snprintf(extra, extra_size,
                             " assigned_pid=%u slots=%u seed=0x%08X layout=%u players=%u random_races=%d",
                             assigned_pid, (unsigned)num_slots, (unsigned)seed,
                             (unsigned)layout, (unsigned)players,
                             random_races);
                } else {
                    snprintf(extra, extra_size,
                             " slots=%u seed=0x%08X layout=%u players=%u random_races=%d",
                             (unsigned)num_slots, (unsigned)seed,
                             (unsigned)layout, (unsigned)players,
                             random_races);
                }
            }
        } else if (id == W3GS_SLOTINFOJOIN && pkt_len >= 21) {
            uint8_t assigned_pid = pkt[pkt_len - 17];
            snprintf(extra, extra_size, " assigned_pid=%u", assigned_pid);
        }
        break;

    case W3GS_PLAYERLOADED:
        if (pkt_len >= 5) {
            snprintf(extra, extra_size, " loaded_pid=%u", pkt[4]);
        }
        break;

    case W3GS_PLAYERLEFT:
        if (pkt_len >= 9) {
            snprintf(extra, extra_size, " left_pid=%u reason=%u",
                     pkt[4], (unsigned)ReadLe32(pkt + 5));
        }
        break;

    case W3GS_INCOMING_ACTION:
        if (pkt_len >= 6) {
            uint16_t interval = ReadLe16(pkt + 4);
            int block_bytes = (pkt_len > 8) ? (int)pkt_len - 8 : 0;
            // ReadLe16(pkt+6) touches pkt[6] AND pkt[7], so the packet must be
            // at least 8 bytes; the old `> 6` guard let a 7-byte packet over-read
            // one byte past its end.
            if (pkt_len >= 8) {
                uint16_t crc = ReadLe16(pkt + 6);
                snprintf(extra, extra_size,
                         " interval=%u crc=0x%04X block_bytes=%d",
                         interval, crc, block_bytes);
            } else {
                snprintf(extra, extra_size,
                         " interval=%u empty=1", interval);
            }
        }
        break;

    case W3GS_OUTGOING_ACTION:
        if (pkt_len >= 8) {
            uint32_t crc = ReadLe32(pkt + 4);
            snprintf(extra, extra_size,
                     " crc=0x%08X action_bytes=%u",
                     crc, (unsigned)(pkt_len - 8));
        }
        break;

    case W3GS_OUTGOING_KEEPALIVE:
        if (pkt_len >= 8) {
            snprintf(extra, extra_size, " checksum=0x%08X",
                     (unsigned)ReadLe32(pkt + 4));
        }
        break;

    case W3GS_LEAVEREQ:
        if (pkt_len >= 8) {
            snprintf(extra, extra_size, " reason=%u",
                     (unsigned)ReadLe32(pkt + 4));
        }
        break;

    case W3GS_MAPSIZE:
        if (pkt_len >= 13) {
            snprintf(extra, extra_size, " flag=%u size=%u",
                     pkt[8], (unsigned)ReadLe32(pkt + 9));
        }
        break;

    case W3GS_MAPPARTOK:
    case W3GS_MAPPARTNOTOK:
        if (pkt_len >= 14) {
            snprintf(extra, extra_size, " ack=%u",
                     (unsigned)ReadLe32(pkt + 10));
        }
        break;

    default:
        break;
    }
}

static int ShouldRateLimit(const char* direction, uint8_t id, uint16_t pkt_len) {
    DWORD now = GetTickCount();
    DWORD* last_log = NULL;
    uint32_t* suppressed = NULL;

    if (id == W3GS_INCOMING_ACTION && pkt_len <= 6) {
        if (IsRecvDirection(direction)) {
            last_log = &g_last_empty_action_recv_log;
            suppressed = &g_empty_action_recv_suppressed;
        } else {
            last_log = &g_last_empty_action_send_log;
            suppressed = &g_empty_action_send_suppressed;
        }
    } else if (id == W3GS_OUTGOING_KEEPALIVE) {
        last_log = &g_last_keepalive_log;
        suppressed = &g_keepalive_suppressed;
    }

    if (!last_log || !suppressed) return 0;

    if (*last_log != 0 && now - *last_log < 5000) {
        (*suppressed)++;
        return 1;
    }

    *last_log = now;
    return 0;
}

static uint32_t ConsumeSuppressed(const char* direction, uint8_t id, uint16_t pkt_len) {
    uint32_t value = 0;

    if (id == W3GS_INCOMING_ACTION && pkt_len <= 6) {
        if (IsRecvDirection(direction)) {
            value = g_empty_action_recv_suppressed;
            g_empty_action_recv_suppressed = 0;
        } else {
            value = g_empty_action_send_suppressed;
            g_empty_action_send_suppressed = 0;
        }
    } else if (id == W3GS_OUTGOING_KEEPALIVE) {
        value = g_keepalive_suppressed;
        g_keepalive_suppressed = 0;
    }

    return value;
}

static void LogOnePacket(const char* direction, SOCKET s, void* caller,
                         const uint8_t* pkt, uint16_t pkt_len, int buf_len) {
    uint8_t id = pkt[1];
    char extra[160];
    char caller_text[MAX_PATH + 32];
    uint32_t suppressed;

    if (ShouldRateLimit(direction, id, pkt_len)) {
        return;
    }

    AppendPacketExtra(extra, sizeof(extra), pkt, pkt_len);
    FormatCaller(caller, caller_text, sizeof(caller_text));

    if (id == W3GS_SLOTINFO || id == W3GS_SLOTINFOJOIN) {
        Inject_ObserveSlotInfoPacket(pkt, pkt_len, caller_text);
    }
    if (id == W3GS_MAPCHECK) {
        StormHook_ObserveMapCheck(pkt, pkt_len);
    }

    suppressed = ConsumeSuppressed(direction, id, pkt_len);

    if (suppressed) {
        HotJoin_Log("TcpSniff: %s caller=%s socket=0x%08lX id=%s/0x%02X pkt_len=%u buf_len=%d%s suppressed=%lu",
                    direction, caller_text, (unsigned long)(uintptr_t)s,
                    PacketName(id), id, pkt_len, buf_len, extra,
                    (unsigned long)suppressed);
    } else {
        HotJoin_Log("TcpSniff: %s caller=%s socket=0x%08lX id=%s/0x%02X pkt_len=%u buf_len=%d%s",
                    direction, caller_text, (unsigned long)(uintptr_t)s,
                    PacketName(id), id, pkt_len, buf_len, extra);
    }

    if (id == W3GS_LEAVEREQ && !IsRecvDirection(direction)) {
        // LogStackScan walks ~20 KB of stack with a VirtualQuery per word (up to
        // thousands of syscalls) plus dozens of file writes, and this runs on the
        // WC3 network thread BEFORE Real_send transmits the LEAVEREQ — a heavy
        // stall on a latency-critical disconnect packet. Gate the deep scan behind
        // the explicit trace_memory diagnostic flag; keep the cheap call stack.
        LogCallStack("LEAVEREQ send", 0);
        if (Diag_Config()->trace_memory) {
            LogStackScan("LEAVEREQ send");
        }
    }
}

static void LogW3GSBuffer(const char* direction, SOCKET s,
                          const uint8_t* data, int len, void* caller) {
    int pos = 0;
    int packets = 0;
    char caller_text[MAX_PATH + 32];

    if (!data || len < 4) return;
    if (InterlockedCompareExchange(&g_logging, 1, 0) != 0) return;
    FormatCaller(caller, caller_text, sizeof(caller_text));

    while (pos + 4 <= len) {
        uint16_t pkt_len;

        if (data[pos] != W3GS_HEADER) {
            if (pos == 0 && len >= 4) {
                HotJoin_Log("TcpSniff: %s caller=%s socket=0x%08lX non-W3GS first=%02X %02X len=%d",
                            direction, caller_text, (unsigned long)(uintptr_t)s,
                            data[0], data[1], len);
            }
            break;
        }

        pkt_len = ReadLe16(data + pos + 2);
        if (pkt_len < 4) {
            HotJoin_Log("TcpSniff: %s caller=%s socket=0x%08lX invalid W3GS len=%u buf_len=%d pos=%d",
                        direction, caller_text, (unsigned long)(uintptr_t)s,
                        pkt_len, len, pos);
            break;
        }
        if (pos + pkt_len > len) {
            HotJoin_Log("TcpSniff: %s caller=%s socket=0x%08lX partial id=%s/0x%02X pkt_len=%u buf_len=%d pos=%d",
                        direction, caller_text, (unsigned long)(uintptr_t)s,
                        PacketName(data[pos + 1]), data[pos + 1],
                        pkt_len, len, pos);
            break;
        }

        LogOnePacket(direction, s, caller, data + pos, pkt_len, len);
        pos += pkt_len;
        packets++;
    }

    (void)packets;
    InterlockedExchange(&g_logging, 0);
}

static int WSAAPI Hooked_recv_wsock32(SOCKET s, char* buf, int len, int flags) {
    void* caller = HOTJOIN_RETURN_ADDRESS();
    int ret = Real_recv_wsock32(s, buf, len, flags);
    if (ret > 0) {
        LogW3GSBuffer("recv/wsock32", s, (const uint8_t*)buf, ret, caller);
    }
    return ret;
}

static void TrackHotJoinTargetOnSend(SOCKET s, const char* buf, int len) {
    if (len >= 4 && (uint8_t)buf[0] == W3GS_HEADER && (uint8_t)buf[1] == W3GS_REQJOIN) {
        struct sockaddr_in peer;
        int peer_len = sizeof(peer);
        if (getpeername(s, (struct sockaddr*)&peer, &peer_len) == 0 &&
            ntohs(peer.sin_port) == 6120) {
            StormHook_SetJoinHostIp(peer.sin_addr.s_addr);
        } else {
            StormHook_SetJoinHostIp(0);
        }
    }
}

static int WSAAPI Hooked_send_wsock32(SOCKET s, const char* buf, int len, int flags) {
    void* caller = HOTJOIN_RETURN_ADDRESS();
    if (len > 0) {
        TrackHotJoinTargetOnSend(s, buf, len);
        LogW3GSBuffer("send/wsock32", s, (const uint8_t*)buf, len, caller);
    }
    return Real_send_wsock32(s, buf, len, flags);
}

static int WSAAPI Hooked_recv_ws2(SOCKET s, char* buf, int len, int flags) {
    void* caller = HOTJOIN_RETURN_ADDRESS();
    int ret = Real_recv_ws2(s, buf, len, flags);
    if (ret > 0) {
        LogW3GSBuffer("recv/ws2", s, (const uint8_t*)buf, ret, caller);
    }
    return ret;
}

static int WSAAPI Hooked_send_ws2(SOCKET s, const char* buf, int len, int flags) {
    void* caller = HOTJOIN_RETURN_ADDRESS();
    if (len > 0) {
        TrackHotJoinTargetOnSend(s, buf, len);
        LogW3GSBuffer("send/ws2", s, (const uint8_t*)buf, len, caller);
    }
    return Real_send_ws2(s, buf, len, flags);
}

static int WSAAPI Hooked_WSARecv_ws2(SOCKET s, LPWSABUF buffers, DWORD buffer_count,
                                     LPDWORD bytes_received, LPDWORD flags,
                                     LPWSAOVERLAPPED overlapped,
                                     LPWSAOVERLAPPED_COMPLETION_ROUTINE completion) {
    void* caller = HOTJOIN_RETURN_ADDRESS();
    int ret = Real_WSARecv_ws2(s, buffers, buffer_count, bytes_received,
                               flags, overlapped, completion);

    if (ret == 0 && bytes_received && *bytes_received > 0 && buffers) {
        DWORD remaining = *bytes_received;
        for (DWORD i = 0; i < buffer_count && remaining > 0; i++) {
            DWORD take = buffers[i].len;
            if (take > remaining) take = remaining;
            if (buffers[i].buf && take > 0) {
                LogW3GSBuffer("WSARecv/ws2", s, (const uint8_t*)buffers[i].buf,
                              (int)take, caller);
            }
            remaining -= take;
        }
    }

    return ret;
}

static int PatchIAT(HMODULE mod,
                    const char* module_name,
                    const char* dll_name,
                    const char* func_name,
                    void* old_func,
                    void* new_func) {
    unsigned char* base;
    IMAGE_DOS_HEADER* dos;
    IMAGE_NT_HEADERS* nt;
    DWORD import_rva;
    IMAGE_IMPORT_DESCRIPTOR* imports;
    int patched = 0;

    if (!mod || !old_func || !new_func || !dll_name) return 0;

    base = (unsigned char*)mod;
    dos = (IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;

    import_rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (!import_rva) return 0;

    imports = (IMAGE_IMPORT_DESCRIPTOR*)(base + import_rva);
    for (; imports->Name; imports++) {
        const char* name = (const char*)(base + imports->Name);
        IMAGE_THUNK_DATA* thunk;

        if (_stricmp(name, dll_name) != 0) continue;

        thunk = (IMAGE_THUNK_DATA*)(base + imports->FirstThunk);
        for (; thunk->u1.Function; thunk++) {
            if ((void*)(uintptr_t)thunk->u1.Function == old_func) {
                DWORD old_protect;

                if (g_hook_count >= TCP_SNIFF_MAX_HOOKS) {
                    HotJoin_Log("TcpSniff: hook table full, skipped %s %s!%s",
                                module_name, dll_name, func_name);
                    continue;
                }

                if (!VirtualProtect(&thunk->u1.Function, sizeof(void*),
                                    PAGE_EXECUTE_READWRITE, &old_protect)) {
                    HotJoin_Log("TcpSniff: VirtualProtect failed for %s %s!%s err=%lu",
                                module_name, dll_name, func_name, GetLastError());
                    continue;
                }

                g_hooks[g_hook_count].thunk = &thunk->u1.Function;
                g_hooks[g_hook_count].original = thunk->u1.Function;
                strncpy(g_hooks[g_hook_count].module_name, module_name,
                        sizeof(g_hooks[g_hook_count].module_name) - 1);
                strncpy(g_hooks[g_hook_count].dll_name, dll_name,
                        sizeof(g_hooks[g_hook_count].dll_name) - 1);
                strncpy(g_hooks[g_hook_count].func_name, func_name,
                        sizeof(g_hooks[g_hook_count].func_name) - 1);
                g_hook_count++;

                thunk->u1.Function = (ULONG_PTR)new_func;
                VirtualProtect(&thunk->u1.Function, sizeof(void*),
                               old_protect, &old_protect);
                patched++;
            }
        }
    }

    return patched;
}

BOOL TcpSniff_Install(void) {
    HMODULE wsock32;
    HMODULE ws2;
    HANDLE snap;
    MODULEENTRY32 me;
    int scanned = 0;
    int hooked = 0;

    if (g_hook_count > 0) return TRUE;

    wsock32 = GetModuleHandleA("wsock32.dll");
    if (!wsock32) wsock32 = LoadLibraryA("wsock32.dll");
    ws2 = GetModuleHandleA("ws2_32.dll");
    if (!ws2) ws2 = LoadLibraryA("ws2_32.dll");

    if (wsock32) {
        Real_recv_wsock32 = (recv_func_t)GetProcAddress(wsock32, "recv");
        Real_send_wsock32 = (send_func_t)GetProcAddress(wsock32, "send");
    }
    if (ws2) {
        Real_recv_ws2 = (recv_func_t)GetProcAddress(ws2, "recv");
        Real_send_ws2 = (send_func_t)GetProcAddress(ws2, "send");
        Real_WSARecv_ws2 = (wsarecv_func_t)GetProcAddress(ws2, "WSARecv");
    }

    HotJoin_Log("TcpSniff: wsock32 recv=0x%08lX send=0x%08lX; ws2 recv=0x%08lX send=0x%08lX WSARecv=0x%08lX",
                (unsigned long)(uintptr_t)Real_recv_wsock32,
                (unsigned long)(uintptr_t)Real_send_wsock32,
                (unsigned long)(uintptr_t)Real_recv_ws2,
                (unsigned long)(uintptr_t)Real_send_ws2,
                (unsigned long)(uintptr_t)Real_WSARecv_ws2);

    if ((!Real_recv_wsock32 || !Real_send_wsock32) &&
        (!Real_recv_ws2 || !Real_send_ws2 || !Real_WSARecv_ws2)) {
        HotJoin_Log("TcpSniff: no usable TCP recv/send APIs found");
        return FALSE;
    }

    snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) {
        HotJoin_Log("TcpSniff: CreateToolhelp32Snapshot failed err=%lu", GetLastError());
        return FALSE;
    }

    me.dwSize = sizeof(me);
    if (Module32First(snap, &me)) {
        do {
            scanned++;
            if (Real_recv_wsock32) {
                hooked += PatchIAT(me.hModule, me.szModule, "wsock32.dll",
                                   "recv", Real_recv_wsock32, Hooked_recv_wsock32);
            }
            if (Real_send_wsock32) {
                hooked += PatchIAT(me.hModule, me.szModule, "wsock32.dll",
                                   "send", Real_send_wsock32, Hooked_send_wsock32);
            }
            if (Real_recv_ws2) {
                hooked += PatchIAT(me.hModule, me.szModule, "ws2_32.dll",
                                   "recv", Real_recv_ws2, Hooked_recv_ws2);
            }
            if (Real_send_ws2) {
                hooked += PatchIAT(me.hModule, me.szModule, "ws2_32.dll",
                                   "send", Real_send_ws2, Hooked_send_ws2);
            }
            if (Real_WSARecv_ws2) {
                hooked += PatchIAT(me.hModule, me.szModule, "ws2_32.dll",
                                   "WSARecv", Real_WSARecv_ws2, Hooked_WSARecv_ws2);
            }
        } while (Module32Next(snap, &me));
    }

    CloseHandle(snap);

    HotJoin_Log("TcpSniff: scanned %d modules, hooked %d imports",
                scanned, hooked);
    return hooked > 0;
}

void TcpSniff_Remove(void) {
    for (int i = g_hook_count - 1; i >= 0; i--) {
        DWORD old_protect;
        if (!g_hooks[i].thunk) continue;

        if (VirtualProtect(g_hooks[i].thunk, sizeof(void*),
                           PAGE_EXECUTE_READWRITE, &old_protect)) {
            *g_hooks[i].thunk = g_hooks[i].original;
            VirtualProtect(g_hooks[i].thunk, sizeof(void*),
                           old_protect, &old_protect);
            HotJoin_Log("TcpSniff: removed %s %s!%s hook",
                        g_hooks[i].module_name,
                        g_hooks[i].dll_name,
                        g_hooks[i].func_name);
        }
    }

    memset(g_hooks, 0, sizeof(g_hooks));
    g_hook_count = 0;
}
