//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// User-mode bridge for the AACP KMDF driver.
//

#define APD_AACP_BRIDGE_EXPORTS
#include "apd_aacp_bridge.h"

#ifdef APD_AACP_BRIDGE_TEST_HOOKS
#    include "apd_aacp_bridge_test_support.h"
#endif

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#ifndef NOMINMAX
#    define NOMINMAX
#endif
#include <windows.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <setupapi.h>

#include "../shared/apd_aacp_public.h"
#include "apd_aacp_bridge_io.h"

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "cfgmgr32.lib")

namespace {

using ApdAacpBridge::Io::GetPort;

struct ReceiveContext {
    std::mutex mutex;
    uint8_t buffer[APD_AACP_MAX_PACKET_SIZE]{};
    OVERLAPPED overlapped{};
    HANDLE event{nullptr};
    bool pending{false};
    bool completed{false};
    DWORD completedBytes{0};
};

struct BridgeState {
    std::mutex stateMutex;
    ReceiveContext receive;
    HANDLE syncHandle{INVALID_HANDLE_VALUE};
    HANDLE asyncHandle{INVALID_HANDLE_VALUE};
    bool loopbackMode{false};
    bool testLoopbackEnabled{false};
    uint64_t connectedAddress{0};
    uint32_t connectionGeneration{0};
    std::vector<uint8_t> loopbackBuffer;
    std::wstring devicePath;
    std::vector<std::wstring> testInterfacePaths;
    bool useTestInterfacePaths{false};
    uint32_t loopbackReceiveDelayMs{0};
    bool loopbackCancelRequested{false};
    bool loopbackRemoteDisconnect{false};
};

BridgeState g_state;

std::vector<std::wstring> EnumerateDeviceInterfacePaths()
{
    if (g_state.useTestInterfacePaths) {
        return g_state.testInterfacePaths;
    }

    ULONG bufferLength = 0;
    const CONFIGRET configResult = CM_Get_Device_Interface_List_SizeW(
        &bufferLength, (LPGUID)&GUID_DEVINTERFACE_APD_AACP, nullptr,
        CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if (configResult != CR_SUCCESS || bufferLength <= 1) {
        return {};
    }

    std::vector<wchar_t> buffer(bufferLength, L'\0');
    const CONFIGRET listResult = CM_Get_Device_Interface_ListW(
        (LPGUID)&GUID_DEVINTERFACE_APD_AACP, nullptr, buffer.data(), bufferLength,
        CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if (listResult != CR_SUCCESS || buffer.front() == L'\0') {
        return {};
    }

    std::vector<std::wstring> paths;
    for (wchar_t *cursor = buffer.data(); *cursor != L'\0'; cursor += std::wcslen(cursor) + 1) {
        paths.emplace_back(cursor);
    }
    return paths;
}

void ResetReceiveFieldsLocked(ReceiveContext &receive)
{
    receive.pending = false;
    receive.completed = false;
    receive.completedBytes = 0;
}

bool EnsureReceiveEventLocked(ReceiveContext &receive)
{
    if (receive.event != nullptr) {
        return true;
    }

    receive.event = GetPort().createEventW(nullptr, TRUE, FALSE, nullptr);
    if (receive.event == nullptr) {
        return false;
    }

    std::memset(&receive.overlapped, 0, sizeof(receive.overlapped));
    receive.overlapped.hEvent = receive.event;
    return true;
}

bool CopyCompletedReceiveBufferLocked(
    ReceiveContext &receive, uint8_t *buffer, std::size_t *inOutLength)
{
    if (!receive.completed || receive.completedBytes == 0) {
        return false;
    }

    const auto copyLength =
        std::min<std::size_t>(*inOutLength, static_cast<std::size_t>(receive.completedBytes));
    std::memcpy(buffer, receive.buffer, copyLength);
    *inOutLength = copyLength;
    receive.completed = false;
    receive.completedBytes = 0;
    return true;
}

bool DrainReceiveContextLocked(HANDLE asyncHandle, ReceiveContext &receive)
{
    if (asyncHandle == INVALID_HANDLE_VALUE) {
        ResetReceiveFieldsLocked(receive);
        return true;
    }

    if (!EnsureReceiveEventLocked(receive)) {
        return false;
    }

    if (receive.pending) {
        GetPort().cancelIoEx(asyncHandle, &receive.overlapped);
        DWORD bytesTransferred = 0;
        GetPort().getOverlappedResult(asyncHandle, &receive.overlapped, &bytesTransferred, TRUE);
        receive.pending = false;
    }

    ResetReceiveFieldsLocked(receive);
    return true;
}

void CloseReceiveEventLocked(ReceiveContext &receive)
{
    if (receive.event != nullptr) {
        GetPort().closeHandle(receive.event);
        receive.event = nullptr;
    }
    std::memset(&receive.overlapped, 0, sizeof(receive.overlapped));
    ResetReceiveFieldsLocked(receive);
}

void CloseHandlesLocked()
{
    DrainReceiveContextLocked(g_state.asyncHandle, g_state.receive);

    if (g_state.syncHandle != INVALID_HANDLE_VALUE) {
        GetPort().closeHandle(g_state.syncHandle);
        g_state.syncHandle = INVALID_HANDLE_VALUE;
    }

    if (g_state.asyncHandle != INVALID_HANDLE_VALUE) {
        GetPort().closeHandle(g_state.asyncHandle);
        g_state.asyncHandle = INVALID_HANDLE_VALUE;
    }

    CloseReceiveEventLocked(g_state.receive);
    g_state.devicePath.clear();
    g_state.loopbackMode = false;
}

bool QueryDriverStatusLocked(APD_AACP_STATUS &status)
{
    DWORD bytesReturned = 0;
    if (!GetPort().deviceIoControl(
            g_state.syncHandle, IOCTL_APD_AACP_GET_STATUS, nullptr, 0, &status, sizeof(status),
            &bytesReturned, nullptr))
    {
        return false;
    }

    return bytesReturned == sizeof(status) && status.AbiVersion == APD_AACP_ABI_VERSION &&
           status.StructureSize == sizeof(status);
}

bool OpenDriverDeviceLocked()
{
    if (g_state.syncHandle != INVALID_HANDLE_VALUE && g_state.asyncHandle != INVALID_HANDLE_VALUE) {
        APD_AACP_STATUS status{};
        return QueryDriverStatusLocked(status);
    }

    CloseHandlesLocked();

    const auto paths = EnumerateDeviceInterfacePaths();
    if (paths.empty() || paths.size() != 1) {
        return false;
    }

    g_state.devicePath = paths.front();

    g_state.syncHandle = GetPort().createFileW(
        g_state.devicePath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_state.syncHandle == INVALID_HANDLE_VALUE) {
        g_state.devicePath.clear();
        return false;
    }

    g_state.asyncHandle = GetPort().createFileW(
        g_state.devicePath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (g_state.asyncHandle == INVALID_HANDLE_VALUE) {
        CloseHandlesLocked();
        return false;
    }

    if (!EnsureReceiveEventLocked(g_state.receive)) {
        CloseHandlesLocked();
        return false;
    }

    APD_AACP_STATUS status{};
    if (!QueryDriverStatusLocked(status)) {
        CloseHandlesLocked();
        return false;
    }

    g_state.loopbackMode = false;
    return true;
}

bool SendViaDriverLocked(const uint8_t *data, std::size_t length)
{
    DWORD bytesReturned = 0;
    return GetPort().deviceIoControl(
               g_state.syncHandle, IOCTL_APD_AACP_SEND, const_cast<uint8_t *>(data),
               static_cast<DWORD>(length), nullptr, 0, &bytesReturned, nullptr) != FALSE;
}

bool BeginReceiveLocked(HANDLE asyncHandle, ReceiveContext &receive)
{
    if (!EnsureReceiveEventLocked(receive)) {
        return false;
    }

    GetPort().resetEvent(receive.event);
    std::memset(&receive.overlapped, 0, sizeof(receive.overlapped));
    receive.overlapped.hEvent = receive.event;
    receive.completed = false;
    receive.completedBytes = 0;

    DWORD bytesReturned = 0;
    const BOOL started = GetPort().deviceIoControl(
        asyncHandle, IOCTL_APD_AACP_RECEIVE, nullptr, 0, receive.buffer,
        static_cast<DWORD>(sizeof(receive.buffer)), &bytesReturned, &receive.overlapped);
    if (started) {
        receive.completedBytes = bytesReturned;
        receive.completed = bytesReturned > 0;
        receive.pending = false;
        return true;
    }

    const DWORD error = GetLastError();
    if (error == ERROR_IO_PENDING) {
        receive.pending = true;
        return true;
    }

    return error == ERROR_DEVICE_NOT_CONNECTED;
}

enum class ReceiveFinalizeResult { Completed, Timeout, Cancelled, RemoteDisconnect, Error };

ReceiveFinalizeResult FinalizePendingReceiveLocked(
    HANDLE asyncHandle, ReceiveContext &receive, DWORD waitResult)
{
    if (!receive.pending) {
        return receive.completed ? ReceiveFinalizeResult::Completed : ReceiveFinalizeResult::Error;
    }

    if (waitResult == WAIT_TIMEOUT) {
        return ReceiveFinalizeResult::Timeout;
    }

    if (waitResult != WAIT_OBJECT_0) {
        if (waitResult == WAIT_FAILED) {
            GetPort().cancelIoEx(asyncHandle, &receive.overlapped);
            DWORD bytesTransferred = 0;
            GetPort().getOverlappedResult(asyncHandle, &receive.overlapped, &bytesTransferred, TRUE);
        }
        receive.pending = false;
        return ReceiveFinalizeResult::Error;
    }

    DWORD bytesTransferred = 0;
    if (!GetPort().getOverlappedResult(asyncHandle, &receive.overlapped, &bytesTransferred, FALSE)) {
        receive.pending = false;
        const DWORD error = GetLastError();
        if (error == ERROR_OPERATION_ABORTED) {
            return ReceiveFinalizeResult::Cancelled;
        }
        if (error == ERROR_DEVICE_NOT_CONNECTED) {
            return ReceiveFinalizeResult::RemoteDisconnect;
        }
        return ReceiveFinalizeResult::Error;
    }

    receive.pending = false;
    receive.completed = bytesTransferred > 0;
    receive.completedBytes = bytesTransferred;
    return receive.completed ? ReceiveFinalizeResult::Completed : ReceiveFinalizeResult::Error;
}

int ReceiveViaDriver(uint8_t *buffer, std::size_t *inOutLength, uint32_t timeoutMs)
{
    HANDLE asyncHandle = INVALID_HANDLE_VALUE;
    HANDLE waitEvent = nullptr;

    {
        std::lock_guard stateLock{g_state.stateMutex};
        if (g_state.connectedAddress == 0) {
            return -1;
        }
        asyncHandle = g_state.asyncHandle;
    }

    {
        std::lock_guard receiveLock{g_state.receive.mutex};
        if (CopyCompletedReceiveBufferLocked(g_state.receive, buffer, inOutLength)) {
            return static_cast<int>(*inOutLength);
        }

        if (!g_state.receive.pending) {
            if (!BeginReceiveLocked(asyncHandle, g_state.receive)) {
                return -2;
            }
            if (CopyCompletedReceiveBufferLocked(g_state.receive, buffer, inOutLength)) {
                return static_cast<int>(*inOutLength);
            }
        }

        waitEvent = g_state.receive.event;
    }

    const DWORD waitResult = GetPort().waitForSingleObject(waitEvent, timeoutMs);

    {
        std::lock_guard stateLock{g_state.stateMutex};
        if (g_state.connectedAddress == 0) {
            std::lock_guard receiveLock{g_state.receive.mutex};
            return -2;
        }
    }

    std::lock_guard receiveLock{g_state.receive.mutex};
    const auto finalizeResult =
        FinalizePendingReceiveLocked(asyncHandle, g_state.receive, waitResult);
    switch (finalizeResult) {
    case ReceiveFinalizeResult::Completed:
        if (CopyCompletedReceiveBufferLocked(g_state.receive, buffer, inOutLength)) {
            return static_cast<int>(*inOutLength);
        }
        return -1;
    case ReceiveFinalizeResult::Timeout:
        return 0;
    case ReceiveFinalizeResult::Cancelled:
        return -3;
    case ReceiveFinalizeResult::RemoteDisconnect:
        return -2;
    case ReceiveFinalizeResult::Error:
    default:
        return -1;
    }
}

void ResetLoopbackSessionLocked()
{
    g_state.loopbackCancelRequested = false;
    g_state.loopbackRemoteDisconnect = false;
    g_state.loopbackBuffer.clear();
    ++g_state.connectionGeneration;
}

int ReceiveViaLoopback(uint8_t *buffer, std::size_t *inOutLength, uint32_t timeoutMs)
{
    const auto start = std::chrono::steady_clock::now();
    const auto deadline = start + std::chrono::milliseconds(timeoutMs);

    while (std::chrono::steady_clock::now() < deadline) {
        {
            std::lock_guard stateLock{g_state.stateMutex};
            if (g_state.connectedAddress == 0) {
                return -2;
            }
            if (g_state.loopbackRemoteDisconnect) {
                g_state.loopbackRemoteDisconnect = false;
                return -2;
            }
            if (g_state.loopbackCancelRequested) {
                g_state.loopbackCancelRequested = false;
                return -3;
            }
            if (!g_state.loopbackBuffer.empty()) {
                const auto copyLength =
                    std::min<std::size_t>(*inOutLength, g_state.loopbackBuffer.size());
                std::memcpy(buffer, g_state.loopbackBuffer.data(), copyLength);
                *inOutLength = copyLength;
                g_state.loopbackBuffer.clear();
                return static_cast<int>(copyLength);
            }
        }

        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0) {
            break;
        }

        uint32_t waitSlice = static_cast<uint32_t>(std::min<std::int64_t>(remaining.count(), 10));
        const uint32_t configuredDelay = [&]() {
            std::lock_guard stateLock{g_state.stateMutex};
            return g_state.loopbackReceiveDelayMs;
        }();
        if (configuredDelay > 0) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start);
            if (elapsed.count() >= static_cast<std::int64_t>(configuredDelay)) {
                continue;
            }
            waitSlice = static_cast<uint32_t>(std::min<std::int64_t>(
                waitSlice, configuredDelay - elapsed.count()));
        }

        GetPort().sleep(waitSlice);
    }

    return 0;
}

} // namespace

extern "C" void ApdAacp_SetLoopbackModeForTesting(bool enabled)
{
    std::lock_guard lock{g_state.stateMutex};
    g_state.testLoopbackEnabled = enabled;
    if (!enabled) {
        g_state.loopbackBuffer.clear();
        g_state.loopbackMode = false;
        g_state.loopbackReceiveDelayMs = 0;
        g_state.loopbackCancelRequested = false;
        g_state.loopbackRemoteDisconnect = false;
    }
}

extern "C" void ApdAacp_SetInterfacePathsForTesting(const wchar_t *const *paths, std::size_t count)
{
    std::lock_guard lock{g_state.stateMutex};
    g_state.testInterfacePaths.clear();
    if (paths != nullptr) {
        for (std::size_t i = 0; i < count; ++i) {
            if (paths[i] != nullptr) {
                g_state.testInterfacePaths.emplace_back(paths[i]);
            }
        }
    }
    g_state.useTestInterfacePaths = true;
}

#ifdef APD_AACP_BRIDGE_TEST_HOOKS
extern "C" APD_AACP_API void ApdAacp_ClearInterfacePathsForTesting()
{
    std::lock_guard lock{g_state.stateMutex};
    g_state.testInterfacePaths.clear();
    g_state.useTestInterfacePaths = false;
}

extern "C" APD_AACP_API void ApdAacp_ResetBridgeTestStateForTesting()
{
    {
        std::lock_guard stateLock{g_state.stateMutex};
        g_state.testLoopbackEnabled = false;
        g_state.loopbackMode = false;
        g_state.connectedAddress = 0;
        g_state.loopbackBuffer.clear();
        g_state.loopbackReceiveDelayMs = 0;
        g_state.loopbackCancelRequested = false;
        g_state.loopbackRemoteDisconnect = false;
        g_state.testInterfacePaths.clear();
        g_state.useTestInterfacePaths = false;
        g_state.connectionGeneration = 0;
    }
    ApdAacpBridge::Io::ResetPortForTesting();
}
#endif

extern "C" void ApdAacp_SetLoopbackReceiveDelayForTesting(uint32_t delayMs)
{
    std::lock_guard lock{g_state.stateMutex};
    g_state.loopbackReceiveDelayMs = delayMs;
}

extern "C" bool ApdAacp_IsAvailable()
{
    std::lock_guard lock{g_state.stateMutex};
    if (g_state.testLoopbackEnabled) {
        return true;
    }
    return OpenDriverDeviceLocked();
}

extern "C" bool ApdAacp_Connect(uint64_t bluetoothAddress)
{
    std::lock_guard lock{g_state.stateMutex};

    if (g_state.testLoopbackEnabled) {
        ResetLoopbackSessionLocked();
        g_state.loopbackMode = true;
        g_state.connectedAddress = bluetoothAddress;
        return true;
    }

    if (!OpenDriverDeviceLocked()) {
        return false;
    }

    DWORD bytesReturned = 0;
    if (!GetPort().deviceIoControl(
            g_state.syncHandle, IOCTL_APD_AACP_CONNECT, nullptr, 0, nullptr, 0, &bytesReturned,
            nullptr))
    {
        return false;
    }

    g_state.connectedAddress = bluetoothAddress;
    g_state.loopbackBuffer.clear();
    ResetReceiveFieldsLocked(g_state.receive);
    ++g_state.connectionGeneration;
    return true;
}

extern "C" void ApdAacp_Disconnect()
{
    std::lock_guard stateLock{g_state.stateMutex};

    if (g_state.loopbackMode) {
        g_state.loopbackRemoteDisconnect = true;
        g_state.loopbackCancelRequested = true;
        g_state.connectedAddress = 0;
        g_state.loopbackBuffer.clear();
        return;
    }

    DrainReceiveContextLocked(g_state.asyncHandle, g_state.receive);

    if (g_state.syncHandle != INVALID_HANDLE_VALUE) {
        DWORD bytesReturned = 0;
        GetPort().deviceIoControl(
            g_state.syncHandle, IOCTL_APD_AACP_DISCONNECT, nullptr, 0, nullptr, 0, &bytesReturned,
            nullptr);
    }

    g_state.connectedAddress = 0;
    g_state.loopbackBuffer.clear();
    ResetReceiveFieldsLocked(g_state.receive);
}

extern "C" bool ApdAacp_Send(const uint8_t *data, std::size_t length)
{
    std::lock_guard lock{g_state.stateMutex};
    if (g_state.connectedAddress == 0 || data == nullptr || length == 0) {
        return false;
    }

    if (g_state.loopbackMode) {
        g_state.loopbackBuffer.assign(data, data + length);
        return true;
    }

    return SendViaDriverLocked(data, length);
}

extern "C" int ApdAacp_Receive(uint8_t *buffer, std::size_t *inOutLength, uint32_t timeoutMs)
{
    if (buffer == nullptr || inOutLength == nullptr) {
        return -1;
    }

    bool loopbackMode = false;
    {
        std::lock_guard stateLock{g_state.stateMutex};
        if (g_state.connectedAddress == 0) {
            return -1;
        }
        loopbackMode = g_state.loopbackMode;
    }

    if (loopbackMode) {
        return ReceiveViaLoopback(buffer, inOutLength, timeoutMs);
    }

    return ReceiveViaDriver(buffer, inOutLength, timeoutMs);
}

extern "C" void ApdAacp_CancelReceive()
{
    HANDLE asyncHandle = INVALID_HANDLE_VALUE;
    bool loopbackMode = false;

    {
        std::lock_guard stateLock{g_state.stateMutex};
        loopbackMode = g_state.loopbackMode;
        if (loopbackMode) {
            g_state.loopbackCancelRequested = true;
            return;
        }
        asyncHandle = g_state.asyncHandle;
    }

    if (asyncHandle == INVALID_HANDLE_VALUE) {
        return;
    }

    std::lock_guard receiveLock{g_state.receive.mutex};
    if (!g_state.receive.pending) {
        return;
    }

    GetPort().cancelIoEx(asyncHandle, &g_state.receive.overlapped);
    DWORD bytesTransferred = 0;
    GetPort().getOverlappedResult(asyncHandle, &g_state.receive.overlapped, &bytesTransferred, TRUE);
    g_state.receive.pending = false;
    g_state.receive.completed = false;
    g_state.receive.completedBytes = 0;
}
