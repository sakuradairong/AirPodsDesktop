//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
//

#include "Driver.h"

static NTSTATUS ApdAacpCreateQueues(_In_ WDFDEVICE Device, _In_ PAPD_AACP_DEVICE_CONTEXT Context);
static NTSTATUS ApdAacpQueryRemoteAddress(_In_ PAPD_AACP_DEVICE_CONTEXT Context);

_Use_decl_annotations_
NTSTATUS
ApdAacpEvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDFDEVICE device;
    PAPD_AACP_DEVICE_CONTEXT context;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = ApdAacpEvtDevicePrepareHardware;
    pnp.EvtDeviceReleaseHardware = ApdAacpEvtDeviceReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, APD_AACP_DEVICE_CONTEXT);

    status = WdfDeviceCreate(&DeviceInit, &attributes, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    context = ApdAacpGetDeviceContext(device);
    RtlZeroMemory(context, sizeof(*context));
    context->Device = device;
    context->IoTarget = WdfDeviceGetIoTarget(device);

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;
    status = WdfWaitLockCreate(&attributes, &context->ConnectionLock);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = ApdAacpCreateQueues(device, context);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    return WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_APD_AACP, NULL);
}

static NTSTATUS
ApdAacpCreateQueues(_In_ WDFDEVICE Device, _In_ PAPD_AACP_DEVICE_CONTEXT Context)
{
    WDF_IO_QUEUE_CONFIG queueConfig;
    NTSTATUS status;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
    queueConfig.EvtIoDeviceControl = ApdAacpEvtIoDeviceControl;

    status = WdfIoQueueCreate(Device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_IO_QUEUE_CONFIG_INIT(&queueConfig, WdfIoQueueDispatchManual);
    return WdfIoQueueCreate(Device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, &Context->ReceiveQueue);
}

_Use_decl_annotations_
NTSTATUS
ApdAacpEvtDevicePrepareHardware(
    WDFDEVICE Device, WDFCMRESLIST ResourcesRaw, WDFCMRESLIST ResourcesTranslated)
{
    PAPD_AACP_DEVICE_CONTEXT context = ApdAacpGetDeviceContext(Device);
    NTSTATUS status;

    UNREFERENCED_PARAMETER(ResourcesRaw);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    status = WdfFdoQueryForInterface(
        Device,
        &GUID_BTHDDI_PROFILE_DRIVER_INTERFACE,
        (PINTERFACE)&context->ProfileInterface,
        sizeof(context->ProfileInterface),
        BTHDDI_PROFILE_DRIVER_INTERFACE_VERSION_FOR_QI,
        NULL);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = ApdAacpQueryRemoteAddress(context);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    context->HardwareReady = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS
ApdAacpQueryRemoteAddress(_In_ PAPD_AACP_DEVICE_CONTEXT Context)
{
    BTH_DEVICE_INFO deviceInfo;
    WDF_MEMORY_DESCRIPTOR outputDesc;
    NTSTATUS status;

    RtlZeroMemory(&deviceInfo, sizeof(deviceInfo));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&outputDesc, &deviceInfo, sizeof(deviceInfo));

    status = WdfIoTargetSendInternalIoctlSynchronously(
        Context->IoTarget,
        NULL,
        IOCTL_INTERNAL_BTHENUM_GET_DEVINFO,
        NULL,
        &outputDesc,
        NULL,
        NULL);
    if (NT_SUCCESS(status)) {
        Context->RemoteAddress = deviceInfo.address;
    }
    return status;
}

_Use_decl_annotations_
NTSTATUS
ApdAacpEvtDeviceReleaseHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesTranslated)
{
    PAPD_AACP_DEVICE_CONTEXT context = ApdAacpGetDeviceContext(Device);

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    ApdAacpDisconnectChannel(context);
    context->HardwareReady = FALSE;
    return STATUS_SUCCESS;
}
