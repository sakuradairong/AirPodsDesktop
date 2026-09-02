//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
//

#include "Driver.h"

static VOID ApdAacpHandleSend(_In_ PAPD_AACP_DEVICE_CONTEXT Context, _In_ WDFREQUEST Request);
static VOID ApdAacpHandleReceive(_In_ PAPD_AACP_DEVICE_CONTEXT Context, _In_ WDFREQUEST Request);

_Use_decl_annotations_
VOID
ApdAacpEvtIoDeviceControl(
    WDFQUEUE Queue,
    WDFREQUEST Request,
    size_t OutputBufferLength,
    size_t InputBufferLength,
    ULONG IoControlCode)
{
    PAPD_AACP_DEVICE_CONTEXT context = ApdAacpGetDeviceContext(WdfIoQueueGetDevice(Queue));

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    switch (IoControlCode) {
    case IOCTL_APD_AACP_CONNECT:
        WdfRequestComplete(Request, ApdAacpConnectChannel(context));
        break;
    case IOCTL_APD_AACP_DISCONNECT:
        ApdAacpDisconnectChannel(context);
        WdfRequestComplete(Request, STATUS_SUCCESS);
        break;
    case IOCTL_APD_AACP_SEND:
        ApdAacpHandleSend(context, Request);
        break;
    case IOCTL_APD_AACP_RECEIVE:
        ApdAacpHandleReceive(context, Request);
        break;
    case IOCTL_APD_AACP_GET_STATUS:
    {
        APD_AACP_STATUS status;
        PVOID outputBuffer;
        size_t outputLength;
        NTSTATUS getStatus;

        RtlZeroMemory(&status, sizeof(status));
        status.AbiVersion = APD_AACP_ABI_VERSION;
        status.StructureSize = sizeof(status);
        status.RemoteAddress = context->RemoteAddress;

        WdfWaitLockAcquire(context->ConnectionLock, NULL);
        status.ConnectionState =
            context->Connected ? ApdAacpConnectionConnected : ApdAacpConnectionDisconnected;
        status.SessionGeneration = context->SessionGeneration;
        WdfWaitLockRelease(context->ConnectionLock);

        getStatus = WdfRequestRetrieveOutputBuffer(Request, sizeof(status), &outputBuffer, &outputLength);
        if (!NT_SUCCESS(getStatus)) {
            WdfRequestComplete(Request, getStatus);
            break;
        }
        if (outputLength < sizeof(status)) {
            WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
            break;
        }

        RtlCopyMemory(outputBuffer, &status, sizeof(status));
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(status));
        break;
    }
    default:
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
        break;
    }
}

static VOID
ApdAacpHandleSend(_In_ PAPD_AACP_DEVICE_CONTEXT Context, _In_ WDFREQUEST Request)
{
    PVOID buffer;
    size_t length;
    NTSTATUS status;

    status = WdfRequestRetrieveInputBuffer(Request, 1, &buffer, &length);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }
    if (length > APD_AACP_MAX_PACKET_SIZE) {
        WdfRequestComplete(Request, STATUS_INVALID_BUFFER_SIZE);
        return;
    }

    status = ApdAacpSendFrame(Context, buffer, (ULONG)length);
    WdfRequestCompleteWithInformation(Request, status, NT_SUCCESS(status) ? length : 0);
}

static VOID
ApdAacpHandleReceive(_In_ PAPD_AACP_DEVICE_CONTEXT Context, _In_ WDFREQUEST Request)
{
    NTSTATUS status;

    WdfWaitLockAcquire(Context->ConnectionLock, NULL);
    status = Context->Connected ? STATUS_SUCCESS : STATUS_INVALID_DEVICE_STATE;
    WdfWaitLockRelease(Context->ConnectionLock);

    if (NT_SUCCESS(status)) {
        status = WdfRequestForwardToIoQueue(Request, Context->ReceiveQueue);
        if (NT_SUCCESS(status)) {
            return;
        }
    }
    WdfRequestComplete(Request, status);
}

_Use_decl_annotations_
VOID
ApdAacpDeliverInboundFrame(
    PAPD_AACP_DEVICE_CONTEXT DeviceContext, PVOID Frame, ULONG FrameLength)
{
    WDFREQUEST request;
    PVOID buffer;
    size_t bufferLength;
    NTSTATUS status;
    ULONG toCopy;

    status = WdfIoQueueRetrieveNextRequest(DeviceContext->ReceiveQueue, &request);
    if (!NT_SUCCESS(status)) {
        return;
    }

    status = WdfRequestRetrieveOutputBuffer(request, 1, &buffer, &bufferLength);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(request, status);
        return;
    }

    toCopy = (FrameLength < bufferLength) ? FrameLength : (ULONG)bufferLength;
    RtlCopyMemory(buffer, Frame, toCopy);
    WdfRequestCompleteWithInformation(request, STATUS_SUCCESS, toCopy);
}
