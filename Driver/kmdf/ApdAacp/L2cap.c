//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
//

#include "Driver.h"

static KSTART_ROUTINE ApdAacpReceiveThreadRoutine;

static NTSTATUS
ApdAacpSubmitBrbSync(_In_ WDFIOTARGET IoTarget, _In_ PBRB Brb, _In_ size_t BrbSize)
{
    WDF_MEMORY_DESCRIPTOR descriptor;

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&descriptor, Brb, (ULONG)BrbSize);

    return WdfIoTargetSendInternalIoctlOthersSynchronously(
        IoTarget, NULL, IOCTL_INTERNAL_BTH_SUBMIT_BRB, &descriptor, NULL, NULL, NULL, NULL);
}

static void
ApdAacpIndicationCallback(
    _In_opt_ PVOID Context, _In_ INDICATION_CODE Indication, _In_ PINDICATION_PARAMETERS Parameters)
{
    PAPD_AACP_DEVICE_CONTEXT context = (PAPD_AACP_DEVICE_CONTEXT)Context;

    UNREFERENCED_PARAMETER(Parameters);

    if (context != NULL && Indication == IndicationRemoteDisconnect) {
        InterlockedExchange(&context->StopRequested, 1);
    }
}

static NTSTATUS
ApdAacpOpenChannel(_In_ PAPD_AACP_DEVICE_CONTEXT Context)
{
    struct _BRB_L2CA_OPEN_CHANNEL *brb;
    NTSTATUS status;

    brb = (struct _BRB_L2CA_OPEN_CHANNEL *)
        Context->ProfileInterface.BthAllocateBrb(BRB_L2CA_OPEN_CHANNEL, APD_AACP_POOL_TAG);
    if (brb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    brb->BtAddress = Context->RemoteAddress;
    brb->Psm = APD_AACP_PSM;
    brb->ChannelFlags = CF_ROLE_EITHER;

    brb->ConfigOut.Mtu.Min = APD_AACP_L2CAP_MIN_MTU;
    brb->ConfigOut.Mtu.Preferred = APD_AACP_L2CAP_PREFERRED_MTU;
    brb->ConfigOut.Mtu.Max = APD_AACP_L2CAP_MAX_MTU;
    brb->ConfigIn.Mtu.Min = APD_AACP_L2CAP_MIN_MTU;
    brb->ConfigIn.Mtu.Preferred = APD_AACP_L2CAP_PREFERRED_MTU;
    brb->ConfigIn.Mtu.Max = APD_AACP_L2CAP_MAX_MTU;

    brb->CallbackFlags = CALLBACK_DISCONNECT;
    brb->Callback = ApdAacpIndicationCallback;
    brb->CallbackContext = Context;
    brb->ReferenceObject = WdfDeviceWdmGetDeviceObject(Context->Device);
    brb->IncomingQueueDepth = APD_AACP_INCOMING_QUEUE_DEPTH;

    status = ApdAacpSubmitBrbSync(Context->IoTarget, (PBRB)brb, sizeof(*brb));
    if (NT_SUCCESS(status)) {
        Context->ChannelHandle = brb->ChannelHandle;
    }

    Context->ProfileInterface.BthFreeBrb((PBRB)brb);
    return status;
}

static VOID
ApdAacpCloseChannelLocked(_In_ PAPD_AACP_DEVICE_CONTEXT Context)
{
    struct _BRB_L2CA_CLOSE_CHANNEL *brb;

    if (Context->ChannelHandle == NULL) {
        return;
    }

    brb = (struct _BRB_L2CA_CLOSE_CHANNEL *)
        Context->ProfileInterface.BthAllocateBrb(BRB_L2CA_CLOSE_CHANNEL, APD_AACP_POOL_TAG);
    if (brb != NULL) {
        brb->BtAddress = Context->RemoteAddress;
        brb->ChannelHandle = Context->ChannelHandle;
        (VOID)ApdAacpSubmitBrbSync(Context->IoTarget, (PBRB)brb, sizeof(*brb));
        Context->ProfileInterface.BthFreeBrb((PBRB)brb);
    }
    Context->ChannelHandle = NULL;
}

static VOID
ApdAacpReceiveThreadRoutine(_In_ PVOID StartContext)
{
    PAPD_AACP_DEVICE_CONTEXT context = (PAPD_AACP_DEVICE_CONTEXT)StartContext;
    struct _BRB_L2CA_ACL_TRANSFER *brb;
    L2CAP_CHANNEL_HANDLE handle;
    PVOID buffer;
    NTSTATUS status;
    ULONG received;

    handle = context->ChannelHandle;

    buffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, APD_AACP_MAX_PACKET_SIZE, APD_AACP_POOL_TAG);
    brb = (struct _BRB_L2CA_ACL_TRANSFER *)
        context->ProfileInterface.BthAllocateBrb(BRB_L2CA_ACL_TRANSFER, APD_AACP_POOL_TAG);
    if (buffer == NULL || brb == NULL) {
        goto cleanup;
    }

    while (context->StopRequested == 0) {
        context->ProfileInterface.BthReuseBrb((PBRB)brb, BRB_L2CA_ACL_TRANSFER);
        brb->BtAddress = context->RemoteAddress;
        brb->ChannelHandle = handle;
        brb->TransferFlags = ACL_TRANSFER_DIRECTION_IN | ACL_SHORT_TRANSFER_OK;
        brb->BufferSize = APD_AACP_MAX_PACKET_SIZE;
        brb->Buffer = buffer;
        brb->BufferMDL = NULL;

        status = ApdAacpSubmitBrbSync(context->IoTarget, (PBRB)brb, sizeof(*brb));
        if (!NT_SUCCESS(status)) {
            break;
        }

        received = brb->BufferSize;
        if (received > APD_AACP_MAX_PACKET_SIZE) {
            received = APD_AACP_MAX_PACKET_SIZE;
        }
        if (received > 0) {
            ApdAacpDeliverInboundFrame(context, buffer, received);
        }
    }

cleanup:
    if (brb != NULL) {
        context->ProfileInterface.BthFreeBrb((PBRB)brb);
    }
    if (buffer != NULL) {
        ExFreePoolWithTag(buffer, APD_AACP_POOL_TAG);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NTSTATUS
ApdAacpStartReceiveThread(_In_ PAPD_AACP_DEVICE_CONTEXT Context)
{
    HANDLE threadHandle;
    NTSTATUS status;

    Context->StopRequested = 0;

    status = PsCreateSystemThread(
        &threadHandle, THREAD_ALL_ACCESS, NULL, NULL, NULL, ApdAacpReceiveThreadRoutine, Context);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = ObReferenceObjectByHandle(
        threadHandle, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&Context->ReceiveThread, NULL);
    ZwClose(threadHandle);

    if (!NT_SUCCESS(status)) {
        Context->ReceiveThread = NULL;
        InterlockedExchange(&Context->StopRequested, 1);
    }
    return status;
}

static VOID
ApdAacpStopReceiveThread(_In_ PAPD_AACP_DEVICE_CONTEXT Context)
{
    if (Context->ReceiveThread != NULL) {
        KeWaitForSingleObject(Context->ReceiveThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Context->ReceiveThread);
        Context->ReceiveThread = NULL;
    }
}

static VOID
ApdAacpFlushReceiveQueue(_In_ PAPD_AACP_DEVICE_CONTEXT Context)
{
    WDFREQUEST request;

    while (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(Context->ReceiveQueue, &request))) {
        WdfRequestComplete(request, STATUS_DEVICE_NOT_CONNECTED);
    }
}

_Use_decl_annotations_
NTSTATUS
ApdAacpConnectChannel(PAPD_AACP_DEVICE_CONTEXT DeviceContext)
{
    NTSTATUS status;

    if (!DeviceContext->HardwareReady) {
        return STATUS_DEVICE_NOT_READY;
    }

    WdfWaitLockAcquire(DeviceContext->ConnectionLock, NULL);
    if (DeviceContext->Connected) {
        WdfWaitLockRelease(DeviceContext->ConnectionLock);
        return STATUS_SUCCESS;
    }

    status = ApdAacpOpenChannel(DeviceContext);
    if (NT_SUCCESS(status)) {
        status = ApdAacpStartReceiveThread(DeviceContext);
        if (NT_SUCCESS(status)) {
            DeviceContext->Connected = TRUE;
            ++DeviceContext->SessionGeneration;
        }
        else {
            ApdAacpCloseChannelLocked(DeviceContext);
        }
    }
    WdfWaitLockRelease(DeviceContext->ConnectionLock);
    return status;
}

_Use_decl_annotations_
VOID
ApdAacpDisconnectChannel(PAPD_AACP_DEVICE_CONTEXT DeviceContext)
{
    WdfWaitLockAcquire(DeviceContext->ConnectionLock, NULL);
    if (DeviceContext->Connected) {
        InterlockedExchange(&DeviceContext->StopRequested, 1);
        ApdAacpCloseChannelLocked(DeviceContext);
        ApdAacpStopReceiveThread(DeviceContext);
        DeviceContext->Connected = FALSE;
    }
    WdfWaitLockRelease(DeviceContext->ConnectionLock);

    ApdAacpFlushReceiveQueue(DeviceContext);
}

_Use_decl_annotations_
NTSTATUS
ApdAacpSendFrame(PAPD_AACP_DEVICE_CONTEXT DeviceContext, PVOID Frame, ULONG FrameLength)
{
    struct _BRB_L2CA_ACL_TRANSFER *brb;
    L2CAP_CHANNEL_HANDLE handle;
    NTSTATUS status;

    WdfWaitLockAcquire(DeviceContext->ConnectionLock, NULL);
    handle = DeviceContext->Connected ? DeviceContext->ChannelHandle : NULL;
    WdfWaitLockRelease(DeviceContext->ConnectionLock);

    if (handle == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    brb = (struct _BRB_L2CA_ACL_TRANSFER *)
        DeviceContext->ProfileInterface.BthAllocateBrb(BRB_L2CA_ACL_TRANSFER, APD_AACP_POOL_TAG);
    if (brb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    brb->BtAddress = DeviceContext->RemoteAddress;
    brb->ChannelHandle = handle;
    brb->TransferFlags = ACL_TRANSFER_DIRECTION_OUT;
    brb->BufferSize = FrameLength;
    brb->Buffer = Frame;
    brb->BufferMDL = NULL;

    status = ApdAacpSubmitBrbSync(DeviceContext->IoTarget, (PBRB)brb, sizeof(*brb));
    DeviceContext->ProfileInterface.BthFreeBrb((PBRB)brb);
    return status;
}
