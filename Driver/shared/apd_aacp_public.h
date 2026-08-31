//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Shared IOCTL contract between the KMDF driver and user-mode bridge.
//

#pragma once

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

// {A1B2C3D4-E5F6-7890-ABCD-EF1234567890}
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

#define IOCTL_APD_AACP_CONNECT CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_APD_AACP_DISCONNECT CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_APD_AACP_SEND CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_APD_AACP_RECEIVE CTL_CODE(FILE_DEVICE_UNKNOWN, 0x804, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define APD_AACP_MAX_PACKET_SIZE 512

typedef struct _APD_AACP_CONNECT_INPUT {
    ULONGLONG BluetoothAddress;
    USHORT L2capPsm;
} APD_AACP_CONNECT_INPUT, *PAPD_AACP_CONNECT_INPUT;

typedef struct _APD_AACP_RECEIVE_OUTPUT {
    ULONG BytesReturned;
    UCHAR Data[APD_AACP_MAX_PACKET_SIZE];
} APD_AACP_RECEIVE_OUTPUT, *PAPD_AACP_RECEIVE_OUTPUT;

#ifdef __cplusplus
}
#endif
