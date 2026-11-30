#pragma once
#include <winsock2.h>
#include <windows.h>
#include <stdint.h>

typedef enum {
    HOTJOIN_MODE_DISCOVER_ONLY = 0,
    HOTJOIN_MODE_LOBBY_JOIN,
    HOTJOIN_MODE_HOTSTART_LOADING,
    HOTJOIN_MODE_ACTIVE_SYNC
} HotJoinDiagMode;

typedef struct {
    HotJoinDiagMode mode;
    int trace_packets;
    int trace_setup;
    int trace_memory;
    int crash_recorder;
    int packet_dump_limit;
    int auto_hotstart;
    int enable_storm_probe;
    int enable_memory_probe;
    int enable_synthetic_setup;
    int enable_turn_bridge;
    int enable_replay_catchup;
    int enable_replay_realtime;
    int enable_wait_barrier;
    // World-sync diagnostic: 1 = late client applies the world snapshot,
    // 0 = measure-only (client reports its natural world hash without mutating
    // units, so host tag=10 and client tag=21 hashes compare directly).
    int enable_world_sync_apply;
    // Credit clamp (joiner pacing): 1 = on the late joiner, cap the engine
    // per-turn credit (CNetData slot-0 +644) every unpack so the tick pump can
    // never bank a multi-turn surplus and sprint its sim AHEAD of host phase.
    // This is the fix for the proven constant ~4-turn (growing under load)
    // catchup phase lead — joiner-only, never touches the authoritative host.
    int enable_credit_clamp;
    // Clamp ceiling in ms; 0 => auto = turn_interval (one turn). Smaller pushes
    // the phase offset toward 0 but risks under-run on slow frames; larger is
    // safer but leaves a small residual lead.
    int credit_clamp_ms;
    char config_path[MAX_PATH * 2];
    char trace_dir[MAX_PATH * 2];
    char run_id[64];
} HotJoinDiagConfig;

void Diag_Init(void);
void Diag_Shutdown(void);
const HotJoinDiagConfig* Diag_Config(void);
const char* Diag_ModeName(void);
void Diag_LogFullLine(const char* line);
void Diag_RecordEvent(const char* phase, const char* fmt, ...);
void Diag_SetPhase(const char* phase);
void Diag_DumpPacket(const char* phase,
                     const char* direction,
                     const char* label,
                     const uint8_t* data,
                     int len);

int Diag_AllowLobbyJoin(void);
int Diag_AllowHotstart(void);
int Diag_AllowActiveSync(void);
int Diag_AutoHotstartEnabled(void);
int Diag_EnableStormProbe(void);
int Diag_EnableMemoryProbe(void);
int Diag_EnableSyntheticSetup(void);
int Diag_EnableTurnBridge(void);
int Diag_EnableReplayCatchup(void);
int Diag_EnableReplayRealtime(void);
int Diag_EnableWaitBarrier(void);
int Diag_EnableWorldSyncApply(void);
int Diag_EnableCreditClamp(void);
int Diag_CreditClampMs(void);
