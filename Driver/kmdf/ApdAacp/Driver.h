//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// KMDF L2CAP bridge driver for AirPods AACP (PSM 0x1001).
//

#pragma once

#include <ntddk.h>
#include <wdf.h>

#include <bthdef.h>
#include <bthioctl.h>
#include <bthddi.h>
#include <bthguid.h>

#include "../../shared/apd_aacp_public.h"

#define APD_AACP_POOL_TAG 'cpaA'

#define APD_AACP_L2CAP_MIN_MTU ((USHORT)48)
#define APD_AACP_L2CAP_PREFERRED_MTU ((USHORT)672)
#define APD_AACP_L2CAP_MAX_MTU ((USHORT)0xFFFF)
#define APD_AACP_INCOMING_QUEUE_DEPTH ((UCHAR)10)

typedef struct _APD_AACP_DEVICE_CONTEXT {
    WDFDEVICE Device;
    WDFIOTARGET IoTarget;
    BTH_PROFILE_DRIVER_INTERFACE ProfileInterface;
    BTH_ADDR RemoteAddress;
    BOOLEAN HardwareReady;

    WDFWAITLOCK ConnectionLock;
    L2CAP_CHANNEL_HANDLE ChannelHandle;
    BOOLEAN Connected;
    ULONG SessionGeneration;

    WDFQUEUE ReceiveQueue;
    PKTHREAD ReceiveThread;
    volatile LONG StopRequested;
} APD_AACP_DEVICE_CONTEXT, *PAPD_AACP_DEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(APD_AACP_DEVICE_CONTEXT, ApdAacpGetDeviceContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD ApdAacpEvtDeviceAdd;

EVT_WDF_DEVICE_PREPARE_HARDWARE ApdAacpEvtDevicePrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE ApdAacpEvtDeviceReleaseHardware;

EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL ApdAacpEvtIoDeviceControl;

_IRQL_requires_max_(DISPATCH_LEVEL)
VOID
ApdAacpDeliverInboundFrame(
    _In_ PAPD_AACP_DEVICE_CONTEXT DeviceContext,
    _In_reads_bytes_(FrameLength) PVOID Frame,
    _In_ ULONG FrameLength);

_IRQL_requires_max_(PASSIVE_LEVEL)
NTSTATUS
ApdAacpConnectChannel(_In_ PAPD_AACP_DEVICE_CONTEXT DeviceContext);

_IRQL_requires_max_(PASSIVE_LEVEL)
VOID
ApdAacpDisconnectChannel(_In_ PAPD_AACP_DEVICE_CONTEXT DeviceContext);

_IRQL_requires_max_(PASSIVE_LEVEL)
NTSTATUS
ApdAacpSendFrame(
    _In_ PAPD_AACP_DEVICE_CONTEXT DeviceContext,
    _In_reads_bytes_(FrameLength) PVOID Frame,
    _In_ ULONG FrameLength);
