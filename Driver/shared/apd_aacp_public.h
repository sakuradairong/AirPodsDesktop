//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Shared IOCTL contract between the KMDF driver and user-mode bridge.
//

#pragma once

#include <stdint.h>

//
// {A1B2C3D4-E5F6-7890-ABCD-EF1234567890}
//
#ifdef INITGUID
#    include <initguid.h>
#endif

DEFINE_GUID(
    GUID_DEVINTERFACE_APD_AACP,
    0xa1b2c3d4,
    0xe5f6,
    0x7890,
    0xab,
    0xcd,
    0xef,
    0x12,
    0x34,
    0x56,
    0x78,
    0x90);

//
// Apple AAP L2CAP service UUID advertised by AirPods.
// INF binds to BTHENUM\{74EC2172-0BAD-4D01-8F77-997B2BE0722A}
//
// {74EC2172-0BAD-4D01-8F77-997B2BE0722A}
//
DEFINE_GUID(
    GUID_APD_AACP_SERVICE,
    0x74ec2172,
    0x0bad,
    0x4d01,
    0x8f,
    0x77,
    0x99,
    0x7b,
    0x2b,
    0xe0,
    0x72,
    0x2a);

#define APD_AACP_ABI_VERSION 2
#define APD_AACP_PSM ((USHORT)0x1001)
#define APD_AACP_MAX_PACKET_SIZE 512

#define IOCTL_APD_AACP_CONNECT \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_READ_DATA | FILE_WRITE_DATA)
#define IOCTL_APD_AACP_SEND CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_WRITE_DATA)
#define IOCTL_APD_AACP_RECEIVE CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_READ_DATA)
#define IOCTL_APD_AACP_DISCONNECT \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_READ_DATA | FILE_WRITE_DATA)
#define IOCTL_APD_AACP_GET_STATUS \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x804, METHOD_BUFFERED, FILE_READ_DATA)

#ifdef __cplusplus
extern "C" {
#endif

typedef enum _APD_AACP_CONNECTION_STATE {
    ApdAacpConnectionDisconnected = 0,
    ApdAacpConnectionConnecting = 1,
    ApdAacpConnectionConnected = 2,
    ApdAacpConnectionDisconnecting = 3,
} APD_AACP_CONNECTION_STATE;

typedef struct _APD_AACP_STATUS {
    ULONG AbiVersion;
    ULONG StructureSize;
    ULONGLONG RemoteAddress;
    ULONG ConnectionState;
    // Monotonic counter incremented on each successful connect. Wraps at ULONG_MAX;
    // compare for equality only within the same connection epoch.
    ULONG SessionGeneration;
} APD_AACP_STATUS, *PAPD_AACP_STATUS;

#ifdef __cplusplus
}
#endif
