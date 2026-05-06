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

// Active players are tracked through a linked list or array
// accessed via the GlobalClass. The exact layout needs runtime probing.

// Injection context for a single player being added
typedef struct {
    PendingPlayer*  pending;           // from hotjoin context
    uint8_t         assigned_pid;      // W3GS player ID (1-based, 1-15)
    uint8_t         assigned_slot;     // slot index (0-based, 0-23)
    uint8_t         team;
    uint8_t         color;
    uint8_t         race;
    SOCKET          game_socket;       // socket bridged into game network
    BOOL            is_loading;        // player is in "loading" state
    BOOL            is_active;         // player is fully in-game
    DWORD           inject_tick;       // when injection started
    uint32_t        join_counter;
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
    uint8_t         slot_layout;
    uint8_t         num_player_slots;

    // Game loop hook
    uint8_t         original_bytes[16]; // saved bytes from hook point
    void*           hook_address;       // where we patched
    BOOL            hook_installed;

    // Turn counter for lockstep sync
    uint32_t        current_turn;
    uint16_t        turn_interval_ms;   // typically 100-250ms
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

// Send W3GS packets to existing players announcing the new player
BOOL Inject_AnnounceNewPlayer(InjectContext* ctx);

// Send current game slot state to all players
BOOL Inject_BroadcastSlotUpdate(void);

// Read current slot state from game memory
BOOL Inject_ReadSlotState(void);

// Probe game memory to discover player structure layout
void Inject_ProbePlayerStructures(void);
