#pragma once
#include <windows.h>
#include <stdint.h>

BOOL StormHook_Install(void);
void StormHook_Remove(void);
void StormHook_ObserveMapCheck(const uint8_t* pkt, uint16_t pkt_len);
int StormHook_SendIncomingActionToHost(uint8_t player_id,
                                       const uint8_t* action_data,
                                       uint16_t action_len,
                                       uint16_t interval_ms);
