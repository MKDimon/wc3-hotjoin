#pragma once
#include "hotjoin.h"
#include "storm.h"
#include "packets.h"

// game.dll internal offsets for player/game structures
// Discovered via GlobalClass pointer chain

// GlobalClass at game.dll + 0xAB4F80 -> pointer to main game object
#define OFF_GLOBAL_CLASS      0xAB4F80

// From GlobalClass pointer, these sub-offsets access player data:
// GlobalClass -> +0x58 -> player data manager
// Player manager -> +0x1E0 -> player array base
// Each player entry is a pointer (4 bytes) indexed by player_id
#define OFF_GC_PLAYER_MGR     0x58
#define OFF_PM_PLAYER_ARRAY   0x1E0
#define OFF_PM_SLOT_ARRAY     0x2E0

// Slot flags in the game's internal slot structure
#define SLOT_EMPTY    0
#define SLOT_CLOSED   1
#define SLOT_OCCUPIED 2

// CPlayerWar3 approximate size (needs verification via IDA)
// Based on class hierarchy: CAgent(0x20) + extensions
#define CPLAYER_SIZE_ESTIMATE 0x400

#define HOTJOIN_ACTION_QUEUE_SIZE 3072
#define HOTJOIN_CLIENT_TURN_QUEUE_SIZE 256
#define HOTJOIN_CLIENT_TURN_MAX_BYTES 512
#define HOTJOIN_REPLAY_MAX_TURNS 16384
#define HOTJOIN_REPLAY_BLOCK_MAX_BYTES 1024
#define HOTJOIN_REPLAY_SEND_BURST 24
#define HOTJOIN_REPLAY_POST_LOAD_SETTLE_MS 0
#define HOTJOIN_POST_LOAD_WARMUP_INTERVAL_MS 150
#define HOTJOIN_ACTIVE_WARMUP_EMPTY_DELAY_MS 750
#define HOTJOIN_REPLAY_SEND_INTERVAL_MS 50
#define HOTJOIN_REPLAY_ACTIVATE_LAG_TURNS 0
#define HOTJOIN_HOLD_FOR_SNAPSHOT_BARRIER 0
#define HOTJOIN_USE_CNETDATA_WAIT_PLAYER 0
#define HOTJOIN_SYNC_BARRIER_RELEASE_MS 10000
#define HOTJOIN_DIRECT_FORWARD_TURNS 1
#define HOTJOIN_PREREGISTER_RESERVED_PLAYER 0

typedef struct {
    uint8_t  player_id;
    uint16_t action_len;
    uint8_t  action_data[HOTJOIN_CLIENT_TURN_MAX_BYTES];
} HotJoinClientTurnAction;

typedef struct {
    uint32_t seq;
    uint16_t interval_ms;
    uint16_t action_blocks_len;
    uint8_t  action_blocks[HOTJOIN_REPLAY_BLOCK_MAX_BYTES];
} HotJoinReplayTurn;

// Active players are tracked through a linked list or array
// accessed via the GlobalClass. The exact layout needs runtime probing.

// Injection context for a single player being added
typedef struct {
    PendingPlayer*  pending;           // from hotjoin context
    char            player_name[32];
    uint8_t         assigned_pid;      // W3GS player ID (1-based, 1-15)
    uint8_t         assigned_player_slot; // WC3 player slot/color index (0-based)
    uint8_t         assigned_slot;     // SLOTINFO entry index (0-based, 0-23)
    uint8_t         team;
    uint8_t         color;
    uint8_t         template_color;
    uint8_t         race;
    SOCKET          game_socket;       // socket bridged into game network
    BOOL            is_loading;        // player is in "loading" state
    BOOL            is_active;         // player is fully in-game
    BOOL            late_player_registered; // host GameNet registration completed
    BOOL            is_downloading;    // player is downloading the map from us
    BOOL            map_verified;      // client confirmed the expected map size
    DWORD           inject_tick;       // when injection started
    DWORD           state_tick;        // when current join state started
    DWORD           last_action_tick;  // last keepalive/empty action sent
    BOOL            active_warmup_pending; // defer live turns until client speaks in ACTIVE
    DWORD           last_ping_tick;    // last lobby/loading ping sent
    int             join_state;        // InjectJoinState, kept int to avoid header churn
    uint32_t        join_counter;
    uint32_t        expected_map_size;
    uint32_t        expected_map_info;
    uint32_t        expected_map_crc;
    int             mapcheck_variant;
    char            map_path[260];
    uint8_t*        map_data;
    uint32_t        map_data_size;
    uint32_t        last_map_ack;
    uint32_t        last_map_sent;
    DWORD           last_map_part_tick;
    uint8_t         pending_action_blocks[HOTJOIN_ACTION_QUEUE_SIZE];
    uint16_t        pending_action_blocks_len;
    uint32_t        pending_action_count;
    uint32_t        dropped_action_count;
    uint32_t        replay_next_seq;
    uint32_t        replay_target_seq;
    uint32_t        replay_started_seq;
    uint32_t        replay_sent_turns;
    uint32_t        replay_sent_action_turns;
    DWORD           replay_tick;
    BOOL            wait_barrier_set;
    BOOL            w3z_checkpoint_requested;
    DWORD           w3z_checkpoint_req_tick;
    uint32_t        w3z_checkpoint_seq;
    W3GSSockAddr    external_addr;
    W3GSSockAddr    internal_addr;
} InjectContext;

// The injection pipeline
typedef struct {
    StormAPI        storm;             // Storm.dll function pointers
    InjectContext   players[HOTJOIN_MAX_PENDING];
    int             inject_count;
    BOOL            initialized;

    // Current game slot state (cached from last W3GS_SLOTINFO)
    SlotData        slots[MAX_TOTAL_SLOTS];
    int             num_slots;
    uint32_t        random_seed;
    BOOL            observed_slotinfo_seed;
    BOOL            lobby_template_configured;
    uint8_t         slot_layout;
    uint8_t         num_player_slots;

    // Game loop hook
    uint8_t         original_bytes[16]; // saved bytes from hook point
    void*           hook_address;       // where we patched
    BOOL            hook_installed;

    // Turn counter for lockstep sync
    uint32_t        current_turn;
    uint16_t        turn_interval_ms;   // typically 100-250ms
    HotJoinClientTurnAction client_turn_queue[HOTJOIN_CLIENT_TURN_QUEUE_SIZE];
    uint16_t        client_turn_head;
    uint16_t        client_turn_tail;
    uint16_t        client_turn_count;
    uint32_t        client_turn_dropped;
    HotJoinClientTurnAction cached_selection[16];
    DWORD           cached_selection_tick[16];
    HotJoinReplayTurn replay_turns[HOTJOIN_REPLAY_MAX_TURNS];
    uint32_t        replay_start_seq;
    uint32_t        replay_next_seq;
    uint32_t        replay_count;
    uint32_t        replay_dropped_turns;
    uint32_t        replay_dropped_large_turns;
    CRITICAL_SECTION replay_lock;
    CRITICAL_SECTION action_lock;
    CRITICAL_SECTION client_turn_lock;
    CRITICAL_SECTION selection_lock;
    CRITICAL_SECTION send_lock;
    CRITICAL_SECTION slot_lock;     // guards slots[]/num_slots/random_seed/layout
    BOOL            replay_lock_initialized;
    BOOL            action_lock_initialized;
    BOOL            client_turn_lock_initialized;
    BOOL            selection_lock_initialized;
    BOOL            send_lock_initialized;
    BOOL            slot_lock_initialized;
} InjectPipeline;

extern InjectPipeline g_inject;

// Initialize the injection system (called after game.dll and storm.dll are loaded)
BOOL Inject_Init(void);
void Inject_Shutdown(void);

// Hook the game's main loop to call our processing function
BOOL Inject_InstallGameLoopHook(void);
void Inject_RemoveGameLoopHook(void);

// The main injection sequence for an accepted player
BOOL Inject_BeginPlayerInjection(PendingPlayer* player);

// Called each game tick from the hooked game loop
void Inject_OnGameTick(void);

// Manually move ready lobby clients into the loading path.
int Inject_StartReadyPlayers(void);

// Queue a local host turn action for active hotjoin clients.
int Inject_QueueHostAction(const uint8_t* action_data, uint16_t action_len);

// Queue an action block captured from WC3's internal NetRouter traffic.
int Inject_QueueRouterAction(uint8_t player_id,
                             const uint8_t* action_data,
                             uint16_t action_len);

// Record authoritative host/router turns for late-client catch-up replay.
void Inject_RecordReplayTurn(uint16_t interval_ms,
                             const uint8_t* action_blocks,
                             uint16_t action_blocks_len);

// Observe a real WC3 SLOTINFO/SLOTINFOJOIN packet and reuse its lobby seed.
int Inject_ObserveSlotInfoPacket(const uint8_t* pkt,
                                 uint16_t pkt_len,
                                 const char* source);
int Inject_ApplyObservedLobbyTemplate(const SlotData* slots,
                                      int num_slots,
                                      uint32_t seed,
                                      uint8_t layout,
                                      uint8_t num_player_slots,
                                      const char* source);

// Configure the lobby/setup template used for fake late-join SLOTINFO.
int Inject_ConfigureLobbySlots(int num_slots,
                               uint8_t layout,
                               uint8_t num_player_slots);
int Inject_SetLobbySlot(int index,
                        uint8_t player_id,
                        uint8_t slot_status,
                        uint8_t computer,
                        uint8_t team,
                        uint8_t color,
                        uint8_t race,
                        uint8_t computer_type,
                        uint8_t handicap);
int Inject_IsLobbyPlayerSlotOpen(int player_slot);
int Inject_GetLobbySlotCounts(int* total, int* used, int* open);

// Return the seed used for W3GS_SLOTINFO. Late clients can pick up the
// pending seed observed before their map script initializes the pipeline.
uint32_t Inject_GetRandomSeed(void);
// 1 if a real host seed has been observed (so HotJoin_GetSyncSeed is usable);
// 0 means the seed is not ready and SetRandomSeed must NOT be called yet.
int Inject_HasObservedSeed(void);
int Inject_RefreshBroadcastInfoFromStorm(const char* reason);

// Forward the exact authoritative W3GS_INCOMING_ACTION packet captured from
// the host's NetConnectionSend to active hotjoin clients.
int Inject_ForwardAuthoritativeTurn(const uint8_t* turn_pkt,
                                    uint16_t turn_len);

// Dequeue a hotjoin client's action so the Storm receive hook can expose it
// to the host simulation.
int Inject_DequeueClientTurn(uint8_t* player_id,
                             uint8_t* out_action,
                             uint16_t out_cap,
                             uint16_t* out_len);
uint16_t Inject_ClientTurnQueueCount(void);

// UI diagnostics for the map-side late-join progress banner. Returns -1 when
// there is no pending or active join, otherwise 0..100.
int Inject_GetJoinProgress(void);
int Inject_GetJoinPlayerId(void);

// Lockstep-synchronized join event queue: pushed from CNetDataUnpackTurns on
// both host and clients on the exact same game turn, popped by map JASS.
void Inject_PushSyncedJoinedSlot(int player_slot);
int  Inject_PopSyncedJoinedSlot(void);

// Open all currently empty human slots (status==0 && computer==0) from the
// observed/configured lobby slot template. Returns count opened.
int  Inject_OpenAllEmptyLobbySlots(void);

// Send W3GS packets to existing players announcing the new player
BOOL Inject_AnnounceNewPlayer(InjectContext* ctx);

// Send current game slot state to all players
BOOL Inject_BroadcastSlotUpdate(void);

// Read current slot state from game memory
BOOL Inject_ReadSlotState(void);

// Probe game memory to discover player structure layout
void Inject_ProbePlayerStructures(void);
