#pragma once
#include <winsock2.h>
#include <windows.h>

BOOL UdpSniff_Install(void);
void UdpSniff_Remove(void);
SOCKET UdpSniff_GetWC3Socket(void);
void UdpSniff_BlockDecreategame(int block);

// Original sendto (use this to bypass our own hook)
typedef int (WSAAPI *sendto_func_t)(SOCKET, const char*, int, int,
                                     const struct sockaddr*, int);
extern sendto_func_t UdpSniff_Real_sendto;
