#include "game_net.h"
#include "addresses.h"
#include "hotjoin.h"
#include <windows.h>
#include <stdint.h>
#include <string.h>

typedef int (WINAPI *NetClientTurnProc)(uintptr_t net_player,
                                        uintptr_t payload,
                                        int payload_len);
typedef int (__fastcall *NetRouterFlushProc)(uintptr_t router, void* edx);
typedef void (__stdcall *NetClientIncomingActionProc)(int net_player,
                                                      void* payload,
                                                      size_t payload_len,
                                                      int in_game_stream,
                                                      char packet_id);
typedef void* (__thiscall *EngineNetActionProc)(void* engine_net,
                                                int is_incoming_action,
                                                int interval_ms,
                                                void* action_blocks,
                                                size_t action_blocks_len);
typedef void* (__thiscall *EngineNetLatePlayerProc)(void* engine_net,
                                                    char player_id,
                                                    int official_player,
                                                    int game_id);
typedef void* (__stdcall *StormAllocProc)(uint32_t size,
                                          const char* tag,
                                          int line,
                                          uint32_t flags);
typedef int (__thiscall *NetPlayerCtorProc)(uintptr_t net_player);
typedef int (__thiscall *NetPlayerTableAddProc)(void* table,
                                                uintptr_t net_player);
typedef int (__thiscall *NetClientEventCreateProc)(void* event_queue,
                                                   int event_type,
                                                   int a3,
                                                   int a4);
typedef void (__thiscall *NetLockEnterProc)(void* lock, int write);
typedef unsigned int (__thiscall *NetLockLeaveProc)(void* lock, int write);
typedef int* (__thiscall *GameAssignTeamProc)(uintptr_t game_state,
                                              int team,
                                              int player_index);
typedef int (__thiscall *PlayerRefreshProc)(uintptr_t player);
typedef uintptr_t (__fastcall *GetTlsSlotProc)(int index);
typedef char (__thiscall *CNetDataMapPlayerProc)(void* registry,
                                                 unsigned char player_id);
typedef int (__thiscall *CNetDataAddPlayerProc)(void* registry,
                                                unsigned char player_id,
                                                int official_player);
typedef int (__thiscall *CNetDataSetPlayerIdProc)(void* registry,
                                                  char pending_player,
                                                  unsigned char command_player);

static uint32_t g_fake_turn_index = 0;
static uint32_t g_netclient_log_count = 0;
static uint32_t g_engine_player_registered_mask = 0;

static int RegisterLateNetClientPlayer(uint8_t player_id, const char* name);

static int IsReadablePtr(uintptr_t addr, size_t size) {
    MEMORY_BASIC_INFORMATION mbi;
    DWORD protect;

    if (!addr || size == 0) return 0;
    if (VirtualQuery((const void*)addr, &mbi, sizeof(mbi)) == 0) return 0;
    if (mbi.State != MEM_COMMIT) return 0;
    if ((uintptr_t)mbi.BaseAddress + mbi.RegionSize < addr + size) return 0;

    protect = mbi.Protect & 0xFF;
    if (protect == PAGE_NOACCESS || protect == PAGE_EXECUTE) return 0;
    if (mbi.Protect & PAGE_GUARD) return 0;
    return 1;
}

static uintptr_t ReadPtrSafe(uintptr_t addr) {
    if (!IsReadablePtr(addr, sizeof(uintptr_t))) return 0;
    return *(uintptr_t*)addr;
}

static uint32_t ReadU32Safe(uintptr_t addr) {
    if (!IsReadablePtr(addr, sizeof(uint32_t))) return 0;
    return *(uint32_t*)addr;
}

static uint16_t ReadU16Safe(uintptr_t addr) {
    if (!IsReadablePtr(addr, sizeof(uint16_t))) return 0;
    return *(uint16_t*)addr;
}

static uint8_t ReadU8Safe(uintptr_t addr) {
    if (!IsReadablePtr(addr, sizeof(uint8_t))) return 0;
    return *(uint8_t*)addr;
}

static uint32_t Crc32Update(uint32_t crc, const uint8_t* data, size_t len) {
    crc = ~crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            uint32_t mask = (uint32_t)-(int)(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static int WriteU32Safe(uintptr_t addr, uint32_t value) {
    DWORD old_protect;

    if (!IsReadablePtr(addr, sizeof(uint32_t))) return 0;
    if (!VirtualProtect((void*)addr, sizeof(uint32_t),
                        PAGE_EXECUTE_READWRITE, &old_protect)) {
        return 0;
    }
    *(uint32_t*)addr = value;
    VirtualProtect((void*)addr, sizeof(uint32_t), old_protect, &old_protect);
    return 1;
}

static int WriteU8Safe(uintptr_t addr, uint8_t value) {
    DWORD old_protect;

    if (!IsReadablePtr(addr, sizeof(uint8_t))) return 0;
    if (!VirtualProtect((void*)addr, sizeof(uint8_t),
                        PAGE_EXECUTE_READWRITE, &old_protect)) {
        return 0;
    }
    *(uint8_t*)addr = value;
    VirtualProtect((void*)addr, sizeof(uint8_t), old_protect, &old_protect);
    return 1;
}

static float ReadFloatSafe(uintptr_t addr) {
    float value = 0.0f;
    if (IsReadablePtr(addr, sizeof(value))) {
        memcpy(&value, (void*)addr, sizeof(value));
    }
    return value;
}

static void LogOneGamePlayer(uint32_t i, uintptr_t player) {
    if (!player) {
        HotJoin_Log("GameNet: player[%lu] ptr=NULL", (unsigned long)i);
        return;
    }

    HotJoin_Log("GameNet: player[%lu] ptr=0x%08lX race=0x%08lX color=%ld controller=%ld comp_type=%ld slot_state=%ld start=%ld team=%ld flags=0x%08lX handicap=%.2f",
                (unsigned long)i,
                (unsigned long)player,
                (unsigned long)ReadU32Safe(player + 604),
                (long)ReadU32Safe(player + 612),
                (long)ReadU32Safe(player + 616),
                (long)ReadU32Safe(player + 620),
                (long)ReadU32Safe(player + 624),
                (long)ReadU32Safe(player + 628),
                (long)ReadU32Safe(player + 632),
                (unsigned long)ReadU32Safe(player + 640),
                (double)ReadFloatSafe(player + 668));
}

static void LogGamePlayers(void) {
    uintptr_t base = (uintptr_t)g_gamedll;
    uintptr_t game_state = ReadPtrSafe(base + OFF_GAME_STATE);
    uint32_t global_count = ReadU32Safe(base + OFF_PLAYER_COUNT);
    uint32_t local_player = 0;

    if (!game_state) {
        HotJoin_Log("GameNet: CGameWar3 state is NULL, global_count=%lu",
                    (unsigned long)global_count);
        return;
    }

    local_player = ReadU32Safe(game_state + 40) & 0xFFFFu;
    HotJoin_Log("GameNet: CGameWar3=0x%08lX global_count=%lu local_player=%lu game_count68=%lu array_count84=%lu",
                (unsigned long)game_state,
                (unsigned long)global_count,
                (unsigned long)local_player,
                (unsigned long)ReadU32Safe(game_state + 68),
                (unsigned long)ReadU32Safe(game_state + 84));

    for (uint32_t i = 0; i < 12; i++) {
        uintptr_t player = ReadPtrSafe(game_state + 88 + i * 4);
        LogOneGamePlayer(i, player);
    }
}

int GameNet_GetLocalPlayerSlot(void) {
    uintptr_t base;
    uintptr_t game_state;
    uint32_t local_player;

    if (!g_gamedll) return -1;
    base = (uintptr_t)g_gamedll;
    game_state = ReadPtrSafe(base + OFF_GAME_STATE);
    if (!game_state) return -1;

    local_player = ReadU32Safe(game_state + 40) & 0xFFFFu;
    if (local_player >= 12u) return -1;
    return (int)local_player;
}

int GameNet_SetPlayerSlotState(int player_slot, uint32_t slot_state) {
    uintptr_t base;
    uintptr_t game_state;
    uintptr_t player;
    uint32_t old_state;

    if (!g_gamedll || player_slot < 0 || player_slot >= 12) return 0;
    base = (uintptr_t)g_gamedll;
    game_state = ReadPtrSafe(base + OFF_GAME_STATE);
    if (!game_state) return 0;

    player = ReadPtrSafe(game_state + 88 + (uint32_t)player_slot * 4u);
    if (!player) return 0;

    old_state = ReadU32Safe(player + 624);
    if (!WriteU32Safe(player + 624, slot_state)) return 0;

    HotJoin_Log("GameNet: set player[%d] slot_state %lu -> %lu",
                player_slot,
                (unsigned long)old_state,
                (unsigned long)slot_state);
    return 1;
}

typedef void (__fastcall *SaveGameCore_t)(const char* filename, int show_ui);

int GameNet_SaveCheckpointW3Z(const char* rel_path) {
    SaveGameCore_t fn;
    DWORD t0, elapsed;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    uint32_t size = 0;
    int exists = 0;

    if (!g_gamedll || !rel_path || !rel_path[0]) return 0;

    CreateDirectoryA("Save", NULL);
    CreateDirectoryA("Save\\Multiplayer", NULL);
    DeleteFileA(rel_path);

    fn = (SaveGameCore_t)((uintptr_t)g_gamedll + OFF_SAVE_GAME_CORE);
    HotJoin_Log("GameNet: SaveCheckpointW3Z enter path='%s' fn=0x%08lX",
                rel_path, (unsigned long)(uintptr_t)fn);
    t0 = GetTickCount();
    fn(rel_path, 0);
    elapsed = GetTickCount() - t0;

    if (GetFileAttributesExA(rel_path, GetFileExInfoStandard, &fad) &&
        !(fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        exists = 1;
        size = fad.nFileSizeLow;
    }

    HotJoin_Log("GameNet: SaveCheckpointW3Z done path='%s' ok=%d size=%lu elapsed_ms=%lu",
                rel_path, exists, (unsigned long)size, (unsigned long)elapsed);
    return exists && size > 0 ? 1 : 0;
}

int GameNet_RegisterLatePlayer(uint8_t player_id,
                               uint8_t team,
                               uint8_t color,
                               uint8_t race,
                               const char* name) {
    uintptr_t base = (uintptr_t)g_gamedll;
    uintptr_t game_state;
    uintptr_t player;
    uint32_t player_index;
    uint32_t old_global_count;
    uint32_t old_game_count;
    GameAssignTeamProc assign_team;
    PlayerRefreshProc refresh_player;

    if (!g_gamedll || player_id == 0) {
        return 0;
    }

    player_index = (uint32_t)player_id - 1u;
    if (player_index >= 12) {
        HotJoin_Log("GameNet: cannot register pid=%u, player_index=%lu out of range",
                    player_id, (unsigned long)player_index);
        return 0;
    }

    game_state = ReadPtrSafe(base + OFF_GAME_STATE);
    if (!game_state) {
        HotJoin_Log("GameNet: cannot register pid=%u, CGameWar3 is NULL", player_id);
        return 0;
    }

    player = ReadPtrSafe(game_state + 88 + player_index * 4);
    if (!player) {
        HotJoin_Log("GameNet: cannot register pid=%u, CPlayerWar3 is NULL", player_id);
        return 0;
    }

    old_global_count = ReadU32Safe(base + OFF_PLAYER_COUNT);
    old_game_count = ReadU32Safe(game_state + 68);

    HotJoin_Log("GameNet: registering late player pid=%u index=%lu name='%s' team=%u color=%u race=0x%02X",
                player_id, (unsigned long)player_index, name ? name : "",
                team, color, race);
    LogOneGamePlayer(player_index, player);

    if (old_global_count < player_id) {
        WriteU32Safe(base + OFF_PLAYER_COUNT, player_id);
    }
    if (old_game_count < player_id) {
        WriteU32Safe(game_state + 68, player_id);
    }

    if (color < 12) {
        WriteU32Safe(player + 612, color);
    }
    WriteU32Safe(player + 616, 0);  // MAP_CONTROL_USER
    WriteU32Safe(player + 620, 0);  // no AI difficulty
    WriteU32Safe(player + 624, 1);  // PLAYER_SLOT_STATE_PLAYING
    if (ReadU32Safe(player + 604) == 0 || ReadU32Safe(player + 604) == 0x60) {
        WriteU32Safe(player + 604, race ? race : 0x20);
    }

    assign_team = (GameAssignTeamProc)(base + OFF_GAME_ASSIGN_TEAM);
    assign_team(game_state, team, (int)player_index);

    refresh_player = (PlayerRefreshProc)(base + OFF_PLAYER_REFRESH);
    refresh_player(player);

    HotJoin_Log("GameNet: late player registered pid=%u global_count %lu->%lu game_count68 %lu->%lu",
                player_id,
                (unsigned long)old_global_count,
                (unsigned long)ReadU32Safe(base + OFF_PLAYER_COUNT),
                (unsigned long)old_game_count,
                (unsigned long)ReadU32Safe(game_state + 68));
    LogOneGamePlayer(player_index, player);
    RegisterLateNetClientPlayer(player_id, name);
    return 1;
}

static void LogRouterPlayers(uintptr_t router) {
    uint32_t link_offset;
    uintptr_t player;

    if (!router) {
        return;
    }

    link_offset = ReadU32Safe(router + 204);
    player = ReadPtrSafe(router + 212);

    for (int i = 0; i < 16 && player; i++) {
        uintptr_t next = ReadPtrSafe(player + link_offset + 4);

        if ((int32_t)(uint32_t)player <= 0 ||
            !IsReadablePtr(player, 184)) {
            HotJoin_Log("GameNet: router_player[%d] end/sentinel=0x%08lX",
                        i, (unsigned long)player);
            break;
        }

        HotJoin_Log("GameNet: router_player[%d]=0x%08lX pid=%lu conn=0x%08lX router_id=%lu turn=%lu queue=0x%08lX bytes=%lu flags=0x%08lX latency=%lu last=%lu/%lu/%lu link_next=0x%08lX",
                    i,
                    (unsigned long)player,
                    (unsigned long)ReadU8Safe(player + 180),
                    (unsigned long)ReadPtrSafe(player + 60),
                    (unsigned long)ReadU32Safe(player + 64),
                    (unsigned long)ReadU32Safe(player + 96),
                    (unsigned long)ReadPtrSafe(player + 100),
                    (unsigned long)ReadU16Safe(player + 112),
                    (unsigned long)ReadU32Safe(player + 128),
                    (unsigned long)ReadU32Safe(player + 136),
                    (unsigned long)ReadU32Safe(player + 76),
                    (unsigned long)ReadU32Safe(player + 92),
                    (unsigned long)ReadU32Safe(player + 116),
                    (unsigned long)next);

        if (next == player) {
            break;
        }
        player = next;
    }
}

static void LogNetClientPlayers(uintptr_t client) {
    uint32_t link_offset;
    uintptr_t player;

    if (!client) {
        return;
    }

    link_offset = ReadU32Safe(client + 276);
    player = ReadPtrSafe(client + 284);

    for (int i = 0; i < 16 && player; i++) {
        uintptr_t next = ReadPtrSafe(player + link_offset + 4);

        if ((int32_t)(uint32_t)player <= 0 ||
            !IsReadablePtr(player, 224)) {
            HotJoin_Log("GameNet: netclient_player[%d] end/sentinel=0x%08lX",
                        i, (unsigned long)player);
            break;
        }

        HotJoin_Log("GameNet: netclient_player[%d]=0x%08lX pid=%lu conn=0x%08lX game_id=%lu turn=%lu queue=0x%08lX bytes=%lu flags=0x%08lX latency=%lu link_next=0x%08lX",
                    i,
                    (unsigned long)player,
                    (unsigned long)ReadU8Safe(player + 180),
                    (unsigned long)ReadPtrSafe(player + 60),
                    (unsigned long)ReadU32Safe(player + 64),
                    (unsigned long)ReadU32Safe(player + 96),
                    (unsigned long)ReadPtrSafe(player + 100),
                    (unsigned long)ReadU16Safe(player + 112),
                    (unsigned long)ReadU32Safe(player + 128),
                    (unsigned long)ReadU32Safe(player + 136),
                    (unsigned long)next);

        if (next == player) {
            break;
        }
        player = next;
    }
}

static uintptr_t FindActiveNetClient(uint32_t game_id) {
    uintptr_t base = (uintptr_t)g_gamedll;
    uintptr_t client = ReadPtrSafe(base + OFF_NET_CLIENT_LIST);
    int should_log = g_netclient_log_count < 8;

    if (should_log) {
        g_netclient_log_count++;
    }

    for (int i = 0; i < 16 && client; i++) {
        uint32_t id = ReadU32Safe(client + 12);
        uint32_t state = ReadU32Safe(client + 304);
        uintptr_t engine_net = ReadPtrSafe(client + 88);
        uintptr_t main_player = ReadPtrSafe(client + 328);
        uintptr_t player_list = ReadPtrSafe(client + 284);
        uintptr_t next = ReadPtrSafe(client + 8);

        if (should_log) {
            HotJoin_Log("GameNet: netclient[%d]=0x%08lX id=%lu state=%lu max_players=%lu player_count=%lu recv_avg=%lu action_seq=%lu/%lu/%lu engine=0x%08lX main_player=0x%08lX main_pid=%lu player_list=0x%08lX link_offset=%lu next=0x%08lX",
                        i,
                        (unsigned long)client,
                        (unsigned long)id,
                        (unsigned long)state,
                        (unsigned long)ReadU32Safe(client + 268),
                        (unsigned long)ReadU32Safe(client + 300),
                        (unsigned long)ReadU32Safe(client + 316),
                        (unsigned long)ReadU32Safe(client + 412),
                        (unsigned long)ReadU32Safe(client + 416),
                        (unsigned long)ReadU32Safe(client + 420),
                        (unsigned long)engine_net,
                        (unsigned long)main_player,
                        (unsigned long)ReadU8Safe(main_player + 180),
                        (unsigned long)player_list,
                        (unsigned long)ReadU32Safe(client + 276),
                        (unsigned long)next);
            LogNetClientPlayers(client);
        }

        if (engine_net && (game_id == 0 || id == game_id)) {
            return client;
        }

        if (next == client) {
            break;
        }
        client = next;
    }

    return 0;
}

static uintptr_t FindNetClientPlayer(uintptr_t client, uint8_t player_id) {
    uint32_t link_offset;
    uintptr_t player;

    if (!client || !player_id) {
        return 0;
    }

    link_offset = ReadU32Safe(client + 276);
    player = ReadPtrSafe(client + 284);

    for (int i = 0; i < 16 && player; i++) {
        uintptr_t next;

        if ((int32_t)(uint32_t)player <= 0 ||
            !IsReadablePtr(player, 224)) {
            break;
        }
        if (ReadU8Safe(player + 180) == player_id) {
            return player;
        }

        next = ReadPtrSafe(player + link_offset + 4);
        if (next == player) {
            break;
        }
        player = next;
    }

    return 0;
}

static void BuildOfficialPlayer(uintptr_t main_player,
                                uint8_t* official_player,
                                size_t official_player_len,
                                const char* name) {
    size_t name_len;

    memset(official_player, 0, official_player_len);
    if (main_player && official_player_len >= 64 &&
        IsReadablePtr(main_player + 181, 64)) {
        memcpy(official_player, (const void*)(main_player + 181), 64);
    }

    if (!name) {
        name = "";
    }
    name_len = strlen(name);
    if (name_len > 15) {
        name_len = 15;
    }
    if (official_player_len > 17) {
        official_player[16] = (uint8_t)name_len;
        memcpy(official_player + 17, name, name_len);
        if (17 + name_len < official_player_len) {
            official_player[17 + name_len] = 0;
        }
    }
}

static void CopyOfficialPlayer(uintptr_t dst, const uint8_t* official_player) {
    uint8_t name_len;

    if (!dst || !official_player) {
        return;
    }

    memcpy((void*)dst, official_player, 16);
    name_len = official_player[16];
    if (name_len > 15) {
        name_len = 15;
    }
    *(uint8_t*)(dst + 16) = name_len;
    memcpy((void*)(dst + 17), official_player + 17, name_len);
    *(uint8_t*)(dst + 17 + name_len) = 0;
}

static uintptr_t GetCNetData(void) {
    uintptr_t base = (uintptr_t)g_gamedll;
    uintptr_t net_tls;
    uintptr_t net_table;
    GetTlsSlotProc get_tls_slot;

    if (!g_gamedll) {
        return 0;
    }

    get_tls_slot = (GetTlsSlotProc)(base + OFF_GET_TLS_SLOT);
    net_tls = (uintptr_t)get_tls_slot(13);
    if (!net_tls) {
        return 0;
    }

    net_table = ReadPtrSafe(net_tls + 16);
    if (!net_table) {
        return 0;
    }
    return ReadPtrSafe(net_table + 8);
}

int GameNet_SetWaitingPlayer(uint8_t player_id,
                             int enable,
                             const char* name,
                             const char* reason) {
    uintptr_t base = (uintptr_t)g_gamedll;
    uintptr_t cnetdata;
    uintptr_t session_base;
    uintptr_t registry;
    uintptr_t client;
    uintptr_t main_player;
    uint32_t local_session;
    uint32_t session_state;
    uint32_t ready_count;
    uint32_t ready_target;
    uint8_t active_player;
    uint8_t wait_before;
    uint8_t wait_after;
    uint8_t wait_value;
    uint8_t mapped = 0xFFu;
    uint8_t added = 0xFFu;
    uint8_t assigned = 0xFFu;
    uint8_t official_player[64];
    uint8_t command_player;
    CNetDataMapPlayerProc map_player;
    CNetDataAddPlayerProc add_player;
    CNetDataSetPlayerIdProc set_player_id;

    if (!g_gamedll || player_id == 0 || player_id > 12) {
        HotJoin_Log("GameNet: wait_player skipped pid=%u enable=%d reason=%s no game/player",
                    (unsigned)player_id,
                    enable ? 1 : 0,
                    reason ? reason : "-");
        return 0;
    }

    cnetdata = GetCNetData();
    if (!cnetdata || !IsReadablePtr(cnetdata, 1556)) {
        HotJoin_Log("GameNet: wait_player skipped pid=%u enable=%d reason=%s cnetdata=0x%08lX",
                    (unsigned)player_id,
                    enable ? 1 : 0,
                    reason ? reason : "-",
                    (unsigned long)cnetdata);
        return 0;
    }

    local_session = ReadU32Safe(cnetdata + 1552);
    if (local_session > 1) {
        local_session = 0;
    }

    session_base = cnetdata + 772u * local_session;
    registry = session_base + 656;
    command_player = (uint8_t)(player_id - 1u);
    if (IsReadablePtr(registry, 76)) {
        map_player = (CNetDataMapPlayerProc)(base + OFF_CNETDATA_MAP_PLAYER);
        mapped = (uint8_t)map_player((void*)registry, player_id);
        if (enable && mapped == 0xFFu) {
            client = FindActiveNetClient(0);
            main_player = client ? ReadPtrSafe(client + 328) : 0;
            BuildOfficialPlayer(main_player, official_player,
                                sizeof(official_player), name);

            add_player = (CNetDataAddPlayerProc)(base + OFF_CNETDATA_ADD_PLAYER);
            set_player_id =
                (CNetDataSetPlayerIdProc)(base + OFF_CNETDATA_SET_PLAYER_ID);
            added = (uint8_t)add_player((void*)registry, player_id,
                                        (int)official_player);
            mapped = (uint8_t)map_player((void*)registry, player_id);
            if ((mapped & 0x80u) != 0 && command_player < 12) {
                assigned = (uint8_t)set_player_id((void*)registry,
                                                  (char)mapped,
                                                  command_player);
                mapped = (uint8_t)map_player((void*)registry, player_id);
            }
        }
    }

    session_state = ReadU32Safe(session_base + 632);
    ready_count = ReadU32Safe(session_base + 648);
    ready_target = ReadU32Safe(session_base + 652);
    active_player = ReadU8Safe(session_base + 732);
    wait_before = ReadU8Safe(session_base + 733);
    wait_value = enable ? command_player : 0xFFu;

    if (!WriteU8Safe(session_base + 733, wait_value)) {
        HotJoin_Log("GameNet: wait_player write failed pid=%u enable=%d reason=%s session=%lu addr=0x%08lX",
                    (unsigned)player_id,
                    enable ? 1 : 0,
                    reason ? reason : "-",
                    (unsigned long)local_session,
                    (unsigned long)(session_base + 733));
        return 0;
    }

    wait_after = ReadU8Safe(session_base + 733);
    HotJoin_Log("GameNet: wait_player pid=%u enable=%d reason=%s session=%lu state=%lu ready=%lu/%lu active=0x%02X mapped=0x%02X add=0x%02X assign=0x%02X registry_slots=%lu players=%lu wait=0x%02X->0x%02X value=0x%02X",
                (unsigned)player_id,
                enable ? 1 : 0,
                reason ? reason : "-",
                (unsigned long)local_session,
                (unsigned long)session_state,
                (unsigned long)ready_count,
                (unsigned long)ready_target,
                (unsigned)active_player,
                (unsigned)mapped,
                (unsigned)added,
                (unsigned)assigned,
                (unsigned long)(IsReadablePtr(registry, 76) ?
                    ReadU32Safe(registry + 60) : 0),
                (unsigned long)(IsReadablePtr(registry, 76) ?
                    ReadU32Safe(registry + 72) : 0),
                (unsigned)wait_before,
                (unsigned)wait_after,
                (unsigned)wait_value);
    return wait_after == wait_value;
}

static int RegisterLateCNetDataPlayer(uint8_t player_id,
                                      const uint8_t* official_player) {
    uintptr_t base = (uintptr_t)g_gamedll;
    uintptr_t cnetdata;
    uint32_t local_session;
    CNetDataMapPlayerProc map_player;
    CNetDataAddPlayerProc add_player;
    CNetDataSetPlayerIdProc set_player_id;
    int registered = 0;

    if (!g_gamedll || player_id == 0 || !official_player) {
        return 0;
    }

    cnetdata = GetCNetData();
    if (!cnetdata || !IsReadablePtr(cnetdata, 1556)) {
        HotJoin_Log("GameNet: cannot register pid=%u in CNetData, cnetdata=0x%08lX",
                    player_id, (unsigned long)cnetdata);
        return 0;
    }

    local_session = ReadU32Safe(cnetdata + 1552);
    map_player = (CNetDataMapPlayerProc)(base + OFF_CNETDATA_MAP_PLAYER);
    add_player = (CNetDataAddPlayerProc)(base + OFF_CNETDATA_ADD_PLAYER);
    set_player_id = (CNetDataSetPlayerIdProc)(base + OFF_CNETDATA_SET_PLAYER_ID);

    HotJoin_Log("GameNet: CNetData=0x%08lX local_session=%lu session0_state=%lu session1_state=%lu",
                (unsigned long)cnetdata,
                (unsigned long)local_session,
                (unsigned long)ReadU32Safe(cnetdata + 632),
                (unsigned long)ReadU32Safe(cnetdata + 772 + 632));

    for (uint32_t session = 0; session < 2; session++) {
        uintptr_t session_base = cnetdata + 772u * session;
        uintptr_t registry = session_base + 656;
        uint8_t before;
        uint8_t added = 0xFFu;
        uint8_t assigned = 0xFFu;
        uint8_t after;
        uint8_t wait_before;
        uint8_t wait_after;
        uint32_t session_state;
        uint8_t command_player = (uint8_t)(player_id - 1u);

        if (!IsReadablePtr(registry, 76)) {
            HotJoin_Log("GameNet: CNetData session[%lu] registry unreadable pid=%u registry=0x%08lX",
                        (unsigned long)session, player_id,
                        (unsigned long)registry);
            continue;
        }

        before = (uint8_t)map_player((void*)registry, player_id);
        if (before == 0xFFu) {
            added = (uint8_t)add_player((void*)registry, player_id,
                                        (int)official_player);
        }
        after = (uint8_t)map_player((void*)registry, player_id);
        if ((after & 0x80u) != 0 && command_player < 12) {
            assigned = (uint8_t)set_player_id((void*)registry, (char)after,
                                              command_player);
            after = (uint8_t)map_player((void*)registry, player_id);
        }

        session_state = ReadU32Safe(session_base + 632);
        wait_before = ReadU8Safe(session_base + 733);
        if (session_state >= 4 && wait_before != 0xFFu) {
            WriteU8Safe(session_base + 733, 0xFFu);
        }
        wait_after = ReadU8Safe(session_base + 733);

        if (after != 0xFFu) {
            registered = 1;
        }

        HotJoin_Log("GameNet: CNetData session[%lu] pid=%u map 0x%02X -> 0x%02X add=0x%02X assign=0x%02X cmd_player=%u state=%lu ready=%lu/%lu active_player=0x%02X wait_player 0x%02X->0x%02X registry_slots=%lu players=%lu",
                    (unsigned long)session,
                    player_id,
                    (unsigned)before,
                    (unsigned)after,
                    (unsigned)added,
                    (unsigned)assigned,
                    (unsigned)command_player,
                    (unsigned long)session_state,
                    (unsigned long)ReadU32Safe(session_base + 648),
                    (unsigned long)ReadU32Safe(session_base + 652),
                    (unsigned)ReadU8Safe(session_base + 732),
                    (unsigned)wait_before,
                    (unsigned)wait_after,
                    (unsigned long)ReadU32Safe(registry + 60),
                    (unsigned long)ReadU32Safe(registry + 72));
    }

    return registered;
}

static void LinkNetClientPlayer(uintptr_t client, uintptr_t net_player) {
    uint32_t link_offset = ReadU32Safe(client + 276);
    uintptr_t link = net_player + link_offset;
    uintptr_t old_link = ReadPtrSafe(link);
    uintptr_t tail_link;

    if (old_link) {
        uintptr_t prev_or_sentinel = ReadPtrSafe(link + 4);
        uintptr_t patch;

        if ((int32_t)(uint32_t)prev_or_sentinel > 0) {
            patch = link - ReadU32Safe(old_link + 4) + prev_or_sentinel;
        } else {
            patch = (uintptr_t)(uint32_t)(~(uint32_t)prev_or_sentinel);
        }
        WriteU32Safe(patch, (uint32_t)old_link);
        WriteU32Safe(ReadPtrSafe(link) + 4, (uint32_t)prev_or_sentinel);
        WriteU32Safe(link, 0);
        WriteU32Safe(link + 4, 0);
    }

    tail_link = ReadPtrSafe(client + 280);
    WriteU32Safe(link, (uint32_t)tail_link);
    WriteU32Safe(link + 4, ReadU32Safe(tail_link + 4));
    WriteU32Safe(tail_link + 4, (uint32_t)net_player);
    WriteU32Safe(client + 280, (uint32_t)link);
    WriteU32Safe(client + 300, ReadU32Safe(client + 300) + 1u);
}

static int RegisterLateNetClientPlayer(uint8_t player_id, const char* name) {
    uint8_t official_player[64];
    uintptr_t client;
    uintptr_t engine_net;
    uintptr_t main_player;
    uintptr_t net_player;
    uint32_t game_id;
    uint32_t bit;
    uint32_t player_count;
    uint32_t link_offset;
    uintptr_t event;
    uintptr_t base = (uintptr_t)g_gamedll;
    StormAllocProc storm_alloc;
    NetPlayerCtorProc netplayer_ctor;
    NetPlayerTableAddProc table_add;
    NetClientEventCreateProc event_create;
    EngineNetLatePlayerProc late_player;
    NetLockEnterProc lock_enter;
    NetLockLeaveProc lock_leave;
    int locked = 0;

    if (!g_gamedll || player_id == 0 || player_id > 12) {
        return 0;
    }

    bit = 1u << (player_id - 1u);
    if (g_engine_player_registered_mask & bit) {
        HotJoin_Log("GameNet: late NetClient player pid=%u already registered",
                    player_id);
        return 1;
    }

    client = FindActiveNetClient(0);
    if (!client) {
        HotJoin_Log("GameNet: cannot announce pid=%u to EngineNet, no NetClient::Game",
                    player_id);
        return 0;
    }

    engine_net = ReadPtrSafe(client + 88);
    main_player = ReadPtrSafe(client + 328);
    game_id = ReadU32Safe(client + 12);
    if (!engine_net || !IsReadablePtr(client + 92, 0xB8)) {
        HotJoin_Log("GameNet: cannot register pid=%u in NetClient, engine=0x%08lX game_info_ok=%d",
                    player_id,
                    (unsigned long)engine_net,
                    IsReadablePtr(client + 92, 0xB8) ? 1 : 0);
        return 0;
    }
    if (!main_player || !IsReadablePtr(main_player, 224)) {
        HotJoin_Log("GameNet: cannot register pid=%u in NetClient, main_player=0x%08lX unreadable",
                    player_id, (unsigned long)main_player);
        return 0;
    }

    BuildOfficialPlayer(main_player, official_player, sizeof(official_player), name);
    RegisterLateCNetDataPlayer(player_id, official_player);

    lock_enter = (NetLockEnterProc)(base + OFF_NET_LOCK_ENTER);
    lock_leave = (NetLockLeaveProc)(base + OFF_NET_LOCK_LEAVE);
    lock_enter((void*)(base + OFF_NET_LOCK), 1);
    locked = 1;

    net_player = FindNetClientPlayer(client, player_id);
    if (net_player) {
        g_engine_player_registered_mask |= bit;
        HotJoin_Log("GameNet: late NetClient player pid=%u already exists player=0x%08lX client=0x%08lX count=%lu",
                    player_id,
                    (unsigned long)net_player,
                    (unsigned long)client,
                    (unsigned long)ReadU32Safe(client + 300));
        lock_leave((void*)(base + OFF_NET_LOCK), 1);
        return 1;
    }

    player_count = ReadU32Safe(client + 300);
    if (player_count >= 16) {
        HotJoin_Log("GameNet: cannot register pid=%u in NetClient, player_count=%lu full",
                    player_id, (unsigned long)player_count);
        lock_leave((void*)(base + OFF_NET_LOCK), 1);
        return 0;
    }

    storm_alloc = (StormAllocProc)(base + OFF_STORM_ALLOC);
    netplayer_ctor = (NetPlayerCtorProc)(base + OFF_NET_PLAYER_CTOR);

    net_player = (uintptr_t)storm_alloc(224, ".\\NetClient.cpp", 2482, 8);
    if (!net_player) {
        HotJoin_Log("GameNet: Storm_401 failed allocating late NetPlayer pid=%u",
                    player_id);
        lock_leave((void*)(base + OFF_NET_LOCK), 1);
        return 0;
    }
    netplayer_ctor(net_player);

    InterlockedIncrement((volatile LONG*)(net_player + 16));
    WriteU32Safe(net_player + 80, GetTickCount());
    WriteU32Safe(net_player + 64, game_id);
    WriteU32Safe(net_player + 68, 1);
    if (IsReadablePtr(main_player + 144, 28)) {
        memcpy((void*)(net_player + 144), (const void*)(main_player + 144), 28);
    }
    WriteU32Safe(net_player + 176, ReadU32Safe(main_player + 176));
    *(uint8_t*)(net_player + 180) = player_id;
    CopyOfficialPlayer(net_player + 181, official_player);
    *(uint8_t*)(net_player + 93) = 0xFFu;

    link_offset = ReadU32Safe(client + 276);
    LinkNetClientPlayer(client, net_player);

    table_add = (NetPlayerTableAddProc)(base + OFF_NET_PLAYER_TABLE_ADD);
    table_add((void*)(base + OFF_NET_PLAYER_TABLE), net_player);

    event_create = (NetClientEventCreateProc)(base + OFF_NET_CLIENT_EVENT_CREATE);
    event = (uintptr_t)event_create((void*)(client + 288), 2, 0, 0);
    if (event && IsReadablePtr(event + 9, 32)) {
        *(uint8_t*)(event + 8) = player_id;
        CopyOfficialPlayer(event + 9, official_player);
    }

    late_player = (EngineNetLatePlayerProc)(base + OFF_ENGINE_NET_LATE_PLAYER);
    late_player((void*)engine_net, (char)player_id,
                (int)official_player, (int)game_id);

    locked = 0;
    lock_leave((void*)(base + OFF_NET_LOCK), 1);

    g_engine_player_registered_mask |= bit;
    HotJoin_Log("GameNet: late NetClient player registered pid=%u name='%s' player=0x%08lX client=0x%08lX state=%lu id=%lu engine=0x%08lX main_player=0x%08lX main_pid=%lu count %lu->%lu link_offset=%lu game_info=0x%08lX",
                player_id,
                name ? name : "",
                (unsigned long)net_player,
                (unsigned long)client,
                (unsigned long)ReadU32Safe(client + 304),
                (unsigned long)game_id,
                (unsigned long)engine_net,
                (unsigned long)main_player,
                (unsigned long)ReadU8Safe(main_player + 180),
                (unsigned long)player_count,
                (unsigned long)ReadU32Safe(client + 300),
                (unsigned long)link_offset,
                (unsigned long)(client + 92));
    LogNetClientPlayers(client);
    if (locked) {
        lock_leave((void*)(base + OFF_NET_LOCK), 1);
    }
    return 1;
}

static int FeedLocalNetClientIncomingTurn(uint8_t player_id,
                                          const uint8_t* outgoing_payload,
                                          uint16_t outgoing_payload_len,
                                          uint32_t game_id,
                                          uint16_t interval_ms) {
    uint8_t action_block[3 + 0x400];
    uint8_t incoming_payload[4 + 3 + 0x400];
    uint16_t action_len;
    uint16_t block_len;
    uint32_t crc;
    uintptr_t client;
    uintptr_t main_player;
    uint32_t state;
    int in_game_stream;
    NetClientIncomingActionProc handler;

    if (!g_gamedll || !outgoing_payload || outgoing_payload_len <= 4) {
        return 0;
    }

    action_len = (uint16_t)(outgoing_payload_len - 4);
    if (action_len > 0x400) {
        HotJoin_Log("GameNet: local NetClient feed rejected pid=%u action_len=%u too large",
                    player_id, action_len);
        return 0;
    }

    client = FindActiveNetClient(game_id);
    if (!client) {
        HotJoin_Log("GameNet: local NetClient feed skipped pid=%u, no NetClient::Game for id=%lu",
                    player_id, (unsigned long)game_id);
        return 0;
    }

    main_player = ReadPtrSafe(client + 328);
    state = ReadU32Safe(client + 304);
    if (!main_player) {
        HotJoin_Log("GameNet: local NetClient feed skipped pid=%u client=0x%08lX, main_player is NULL",
                    player_id, (unsigned long)client);
        return 0;
    }
    if (state != 7 && state != 10) {
        HotJoin_Log("GameNet: local NetClient feed skipped pid=%u client=0x%08lX unexpected state=%lu",
                    player_id, (unsigned long)client, (unsigned long)state);
        return 0;
    }

    if (interval_ms < 20 || interval_ms > 250) {
        interval_ms = 110;
    }

    action_block[0] = player_id;
    action_block[1] = (uint8_t)(action_len & 0xFFu);
    action_block[2] = (uint8_t)((action_len >> 8) & 0xFFu);
    memcpy(action_block + 3, outgoing_payload + 4, action_len);
    block_len = (uint16_t)(action_len + 3u);

    *(uint16_t*)(incoming_payload + 0) = interval_ms;
    crc = Crc32Update(0, action_block, block_len);
    *(uint16_t*)(incoming_payload + 2) = (uint16_t)(crc & 0xFFFFu);
    memcpy(incoming_payload + 4, action_block, block_len);

    in_game_stream = (state == 10) ? 1 : 0;
    handler = (NetClientIncomingActionProc)((uintptr_t)g_gamedll +
                                            OFF_NET_CLIENT_INCOMING_ACTION);
    handler((int)main_player, incoming_payload, (size_t)block_len + 4u,
            in_game_stream, W3GS_INCOMING_ACTION);

    HotJoin_Log("GameNet: local NetClient feed pid=%u client=0x%08lX state=%lu main_player=0x%08lX main_pid=%lu stream=%d interval=%u crc=0x%04X action_len=%u block_len=%u seq=%lu/%lu/%lu",
                player_id,
                (unsigned long)client,
                (unsigned long)state,
                (unsigned long)main_player,
                (unsigned long)ReadU8Safe(main_player + 180),
                in_game_stream,
                interval_ms,
                (unsigned)(crc & 0xFFFFu),
                action_len,
                block_len,
                (unsigned long)ReadU32Safe(client + 412),
                (unsigned long)ReadU32Safe(client + 416),
                (unsigned long)ReadU32Safe(client + 420));
    return 1;
}

static int FeedLocalEngineTurn(uint8_t player_id,
                               const uint8_t* outgoing_payload,
                               uint16_t outgoing_payload_len,
                               uint32_t game_id) {
    uint8_t action_block[3 + 0x400];
    uint16_t action_len;
    uintptr_t client;
    uintptr_t engine_net;
    EngineNetActionProc feed_fn;

    if (!g_gamedll || !outgoing_payload || outgoing_payload_len <= 4) {
        return 0;
    }

    action_len = (uint16_t)(outgoing_payload_len - 4);
    if (action_len > 0x400) {
        HotJoin_Log("GameNet: local EngineNet feed rejected pid=%u action_len=%u too large",
                    player_id, action_len);
        return 0;
    }

    client = FindActiveNetClient(game_id);
    if (!client) {
        HotJoin_Log("GameNet: local EngineNet feed skipped pid=%u, no NetClient::Game for id=%lu",
                    player_id, (unsigned long)game_id);
        return 0;
    }

    engine_net = ReadPtrSafe(client + 88);
    if (!engine_net) {
        HotJoin_Log("GameNet: local EngineNet feed skipped pid=%u client=0x%08lX, engine is NULL",
                    player_id, (unsigned long)client);
        return 0;
    }

    action_block[0] = player_id;
    action_block[1] = (uint8_t)(action_len & 0xFFu);
    action_block[2] = (uint8_t)((action_len >> 8) & 0xFFu);
    memcpy(action_block + 3, outgoing_payload + 4, action_len);

    feed_fn = (EngineNetActionProc)((uintptr_t)g_gamedll + OFF_ENGINE_NET_ACTION);
    feed_fn((void*)engine_net, 1, 0, action_block, (size_t)action_len + 3u);

    HotJoin_Log("GameNet: local EngineNet feed pid=%u client=0x%08lX id=%lu engine=0x%08lX interval=0 action_len=%u block_len=%u",
                player_id,
                (unsigned long)client,
                (unsigned long)ReadU32Safe(client + 12),
                (unsigned long)engine_net,
                action_len,
                (unsigned int)action_len + 3u);
    return 1;
}

static uintptr_t GetFirstRouterPlayer(uintptr_t router) {
    if (!router) {
        return 0;
    }
    return ReadPtrSafe(router + 212);
}

static uint32_t GetRouterTurnBaseline(uintptr_t router) {
    uintptr_t player = GetFirstRouterPlayer(router);
    uint32_t player_turn = 0;
    uint32_t router_turn = 0;

    if (player) {
        player_turn = ReadU32Safe(player + 96);
    }
    router_turn = ReadU32Safe(router + 424);

    // The router counter advances across all local players. The first player's
    // counter can lag it by one or more slots, which puts a synthetic late
    // player's command into an older lockstep turn and causes gradual drift.
    if (router_turn != 0) {
        return router_turn;
    }
    if (player_turn != 0) {
        return player_turn;
    }
    return ++g_fake_turn_index;
}

static uintptr_t FindActiveRouter(uint32_t* out_router_id) {
    uintptr_t base = (uintptr_t)g_gamedll;
    uintptr_t router = ReadPtrSafe(base + OFF_NET_ROUTER_LIST);

    for (int i = 0; i < 16 && router; i++) {
        uint32_t router_id = ReadU32Safe(router + 12);
        uint32_t state = ReadU32Safe(router + 228);
        uint32_t players_left = ReadU32Safe(router + 216);
        uintptr_t player_list = ReadPtrSafe(router + 212);
        uintptr_t turn_list = ReadPtrSafe(router + 436);
        uint32_t queued_bytes = ReadU32Safe(router + 456);

        HotJoin_Log("GameNet: router[%d]=0x%08lX id=%lu state=%lu players_left=%lu player_list=0x%08lX turn_list=0x%08lX queued=%lu",
                    i, (unsigned long)router, (unsigned long)router_id,
                    (unsigned long)state, (unsigned long)players_left,
                    (unsigned long)player_list, (unsigned long)turn_list,
                    (unsigned long)queued_bytes);
        LogRouterPlayers(router);

        if (state == 6 && router_id != 0) {
            if (out_router_id) *out_router_id = router_id;
            return router;
        }

        router = ReadPtrSafe(router + 8);
    }

    return 0;
}

int GameNet_InjectClientTurn(uint8_t player_id,
                             const uint8_t* outgoing_payload,
                             uint16_t outgoing_payload_len,
                             uint16_t interval_ms) {
    uint8_t fake_player[184];
    uint32_t router_id = 0;
    uint32_t turn_baseline;
    const char* baseline_source;
    uintptr_t first_player;
    uintptr_t router;
    NetClientTurnProc fn;
    NetRouterFlushProc flush_fn;
    int result;
    int flush_result = -1;
    int local_feed = 0;

    if (!g_gamedll || !outgoing_payload || outgoing_payload_len <= 4) {
        return 0;
    }

    router = FindActiveRouter(&router_id);
    if (!router) {
        HotJoin_Log("GameNet: no active NetRouter::Game found for pid=%u payload_len=%u",
                    player_id, outgoing_payload_len);
        return 0;
    }

    LogGamePlayers();
    first_player = GetFirstRouterPlayer(router);
    turn_baseline = GetRouterTurnBaseline(router);
    baseline_source = ReadU32Safe(router + 424) != 0 ? "router" :
        (first_player && ReadU32Safe(first_player + 96) != 0 ? "player" : "synthetic");
    g_fake_turn_index = turn_baseline;

    memset(fake_player, 0, sizeof(fake_player));
    *(uint32_t*)(fake_player + 64) = router_id;
    if (first_player) {
        *(uint32_t*)(fake_player + 68) = ReadU32Safe(first_player + 68);
        *(uint32_t*)(fake_player + 72) = ReadU32Safe(first_player + 72);
        *(uint32_t*)(fake_player + 128) = ReadU32Safe(first_player + 128) & ~0x80000u;
    }
    *(uint32_t*)(fake_player + 96) = turn_baseline;
    fake_player[180] = player_id;

    fn = (NetClientTurnProc)((uintptr_t)g_gamedll + OFF_NET_CLIENT_TURN);
    result = fn((uintptr_t)fake_player,
                (uintptr_t)outgoing_payload,
                outgoing_payload_len);

    if (result == 2) {
        uintptr_t client;

        flush_fn = (NetRouterFlushProc)((uintptr_t)g_gamedll + OFF_NET_ROUTER_FLUSH);
        flush_result = flush_fn(router, NULL);
        client = FindActiveNetClient(router_id);
        if (FindNetClientPlayer(client, player_id)) {
            HotJoin_Log("GameNet: local NetClient feed disabled pid=%u client=0x%08lX; relying on NetRouter delivery",
                        player_id, (unsigned long)client);
        } else {
            HotJoin_Log("GameNet: local NetClient feed skipped pid=%u, player is not registered in NetClient",
                        player_id);
        }
    }

    HotJoin_Log("GameNet: injected OUTGOING_ACTION pid=%u router=0x%08lX id=%lu fake_turn=%lu baseline_source=%s first_player=0x%08lX first_turn=%lu router_turn=%lu interval=%u payload_len=%u result=%d flush=%d local_feed=%d turn_list=0x%08lX queued=%lu",
                player_id, (unsigned long)router, (unsigned long)router_id,
                (unsigned long)turn_baseline,
                baseline_source,
                (unsigned long)first_player,
                (unsigned long)(first_player ? ReadU32Safe(first_player + 96) : 0),
                (unsigned long)ReadU32Safe(router + 424),
                interval_ms,
                outgoing_payload_len, result,
                flush_result, local_feed,
                (unsigned long)ReadPtrSafe(router + 436),
                (unsigned long)ReadU32Safe(router + 456));
    return result == 2;
}
