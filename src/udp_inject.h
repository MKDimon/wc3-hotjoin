#pragma once
#include <winsock2.h>
#include <windows.h>

// Hook recvfrom to inject fake GAMEINFO into WC3's receive buffer
BOOL UdpInject_Install(void);
void UdpInject_Remove(void);

// Set GAMEINFO to inject (call from connector via TCP control channel)
void UdpInject_SetGameInfo(const unsigned char* data, int len);
