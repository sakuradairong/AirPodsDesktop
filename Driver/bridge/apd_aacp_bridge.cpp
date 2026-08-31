//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// User-mode bridge for the AACP KMDF driver.
//

#define APD_AACP_BRIDGE_EXPORTS
#include "apd_aacp_bridge.h"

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

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "cfgmgr32.lib")

namespace {

struct ReceiveContext {
    uint8_t buffer[APD_AACP_MAX_PACKET_SIZE]{};
    OVERLAPPED overlapped{};
    HANDLE event{nullptr};
    bool pending{false};
    bool completed{false};
    DWORD completedBytes{0};
};

struct BridgeState {
    std::mutex mutex;
    HANDLE syncHandle{INVALID_HANDLE_VALUE};
    HANDLE asyncHandle{INVALID_HANDLE_VALUE};
    ReceiveContext receive;
    bool loopbackMode{false};
    bool testLoopbackEnabled{false};
    uint64_t connectedAddress{0};
    std::vector<uint8_t> loopbackBuffer;
    std::wstring devicePath;
    std::vector<std::wstring> testInterfacePaths;
    bool useTestInterfacePaths{false};
    uint32_t loopbackReceiveDelayMs{0};
    bool loopbackCancelRequested{false};
};

BridgeState g_state;

std::vector<std::wstring> EnumerateDeviceInterfacePaths()
{
    if (g_state.useTestInterfacePaths) {
        return g_state.testInterfacePaths;
    }

    ULONG bufferLength = 0;
    CONFIGRET configResult = CM_Get_Device_Interface_List_SizeW(
        &bufferLength, (LPGUID)&GUID_DEVINTERFACE_APD_AACP, nullptr,
        CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if (configResult != CR_SUCCESS || bufferLength <= 1) {
        return {};
    }

    std::vector<wchar_t> buffer(bufferLength, L'\0');
    configResult = CM_Get_Device_Interface_ListW(
        (LPGUID)&GUID_DEVINTERFACE_APD_AACP, nullptr, buffer.data(), bufferLength,
        CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if (configResult != CR_SUCCESS || buffer.front() == L'\0') {
        return {};
    }

    std::vector<std::wstring> paths;
    for (wchar_t *cursor = buffer.data(); *cursor != L'\0'; cursor += std::wcslen(cursor) + 1) {
        paths.emplace_back(cursor);
    }
    return paths;
}

bool EnsureReceiveEventLocked()
{
    if (g_state.receive.event != nullptr) {
        return true;
    }

    g_state.receive.event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g_state.receive.event == nullptr) {
        return false;
    }

    std::memset(&g_state.receive.overlapped, 0, sizeof(g_state.receive.overlapped));
    g_state.receive.overlapped.hEvent = g_state.receive.event;
    return true;
}

void ResetReceiveContextLocked()
{
    g_state.receive.pending = false;
    g_state.receive.completed = false;
    g_state.receive.completedBytes = 0;
}

bool DrainReceiveLocked()
{
    if (g_state.asyncHandle == INVALID_HANDLE_VALUE) {
        ResetReceiveContextLocked();
        return true;
    }

    if (!EnsureReceiveEventLocked()) {
        return false;
    }

    if (g_state.receive.pending) {
        CancelIoEx(g_state.asyncHandle, &g_state.receive.overlapped);
        DWORD bytesTransferred = 0;
        GetOverlappedResult(
            g_state.asyncHandle, &g_state.receive.overlapped, &bytesTransferred, TRUE);
        g_state.receive.pending = false;
    }

    ResetReceiveContextLocked();
    return true;
}

void CloseHandlesLocked()
{
    DrainReceiveLocked();

    if (g_state.syncHandle != INVALID_HANDLE_VALUE) {
        CloseHandle(g_state.syncHandle);
        g_state.syncHandle = INVALID_HANDLE_VALUE;
    }

    if (g_state.asyncHandle != INVALID_HANDLE_VALUE) {
        CloseHandle(g_state.asyncHandle);
        g_state.asyncHandle = INVALID_HANDLE_VALUE;
    }

    if (g_state.receive.event != nullptr) {
        CloseHandle(g_state.receive.event);
        g_state.receive.event = nullptr;
    }

    std::memset(&g_state.receive.overlapped, 0, sizeof(g_state.receive.overlapped));
    g_state.devicePath.clear();
    g_state.loopbackMode = false;
}

bool QueryDriverStatusLocked(APD_AACP_STATUS &status)
{
    DWORD bytesReturned = 0;
    if (!DeviceIoControl(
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

    g_state.syncHandle = CreateFileW(
        g_state.devicePath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_state.syncHandle == INVALID_HANDLE_VALUE) {
        g_state.devicePath.clear();
        return false;
    }

    g_state.asyncHandle = CreateFileW(
        g_state.devicePath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (g_state.asyncHandle == INVALID_HANDLE_VALUE) {
        CloseHandlesLocked();
        return false;
    }

    if (!EnsureReceiveEventLocked()) {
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
    return DeviceIoControl(
               g_state.syncHandle, IOCTL_APD_AACP_SEND, const_cast<uint8_t *>(data),
               static_cast<DWORD>(length), nullptr, 0, &bytesReturned, nullptr) != FALSE;
}

bool BeginReceiveLocked()
{
    if (!EnsureReceiveEventLocked()) {
        return false;
    }

    ResetEvent(g_state.receive.event);
    std::memset(&g_state.receive.overlapped, 0, sizeof(g_state.receive.overlapped));
    g_state.receive.overlapped.hEvent = g_state.receive.event;
    g_state.receive.completed = false;
    g_state.receive.completedBytes = 0;

    DWORD bytesReturned = 0;
    const BOOL started = DeviceIoControl(
        g_state.asyncHandle, IOCTL_APD_AACP_RECEIVE, nullptr, 0, g_state.receive.buffer,
        static_cast<DWORD>(sizeof(g_state.receive.buffer)), &bytesReturned, &g_state.receive.overlapped);
    if (started) {
        g_state.receive.completedBytes = bytesReturned;
        g_state.receive.completed = bytesReturned > 0;
        g_state.receive.pending = false;
        return true;
    }

    const DWORD error = GetLastError();
    if (error == ERROR_IO_PENDING) {
        g_state.receive.pending = true;
        return true;
    }

    if (error == ERROR_DEVICE_NOT_CONNECTED) {
        return false;
    }

    return false;
}

bool FinalizePendingReceiveLocked(DWORD waitResult)
{
    if (!g_state.receive.pending) {
        return g_state.receive.completed;
    }

    if (waitResult == WAIT_TIMEOUT) {
        return false;
    }

    if (waitResult != WAIT_OBJECT_0) {
        g_state.receive.pending = false;
        return false;
    }

    DWORD bytesTransferred = 0;
    if (!GetOverlappedResult(
            g_state.asyncHandle, &g_state.receive.overlapped, &bytesTransferred, FALSE))
    {
        g_state.receive.pending = false;
        const DWORD error = GetLastError();
        if (error == ERROR_OPERATION_ABORTED) {
            return false;
        }
        return false;
    }

    g_state.receive.pending = false;
    g_state.receive.completed = bytesTransferred > 0;
    g_state.receive.completedBytes = bytesTransferred;
    return g_state.receive.completed;
}

int ReceiveViaDriverLocked(uint8_t *buffer, std::size_t *inOutLength, uint32_t timeoutMs)
{
    if (g_state.receive.completed) {
        const auto copyLength =
            std::min<std::size_t>(*inOutLength, static_cast<std::size_t>(g_state.receive.completedBytes));
        std::memcpy(buffer, g_state.receive.buffer, copyLength);
        *inOutLength = copyLength;
        g_state.receive.completed = false;
        g_state.receive.completedBytes = 0;
        return static_cast<int>(copyLength);
    }

    if (!g_state.receive.pending) {
        if (!BeginReceiveLocked()) {
            return -2;
        }
        if (g_state.receive.completed) {
            const auto copyLength = std::min<std::size_t>(
                *inOutLength, static_cast<std::size_t>(g_state.receive.completedBytes));
            std::memcpy(buffer, g_state.receive.buffer, copyLength);
            *inOutLength = copyLength;
            g_state.receive.completed = false;
            g_state.receive.completedBytes = 0;
            return static_cast<int>(copyLength);
        }
    }

    const DWORD waitResult = WaitForSingleObject(g_state.receive.event, timeoutMs);
    if (!FinalizePendingReceiveLocked(waitResult)) {
        if (waitResult == WAIT_TIMEOUT) {
            return 0;
        }
        if (waitResult == WAIT_OBJECT_0 && !g_state.receive.completed) {
            return -3;
        }
        return -1;
    }

    const auto copyLength =
        std::min<std::size_t>(*inOutLength, static_cast<std::size_t>(g_state.receive.completedBytes));
    std::memcpy(buffer, g_state.receive.buffer, copyLength);
    *inOutLength = copyLength;
    g_state.receive.completed = false;
    g_state.receive.completedBytes = 0;
    return static_cast<int>(copyLength);
}

} // namespace

extern "C" void ApdAacp_SetLoopbackModeForTesting(bool enabled)
{
    std::lock_guard lock{g_state.mutex};
    g_state.testLoopbackEnabled = enabled;
    if (!enabled) {
        g_state.loopbackBuffer.clear();
        g_state.loopbackMode = false;
        g_state.loopbackReceiveDelayMs = 0;
    }
}

extern "C" void ApdAacp_SetInterfacePathsForTesting(const wchar_t *const *paths, std::size_t count)
{
    std::lock_guard lock{g_state.mutex};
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

extern "C" void ApdAacp_SetLoopbackReceiveDelayForTesting(uint32_t delayMs)
{
    std::lock_guard lock{g_state.mutex};
    g_state.loopbackReceiveDelayMs = delayMs;
}

extern "C" bool ApdAacp_IsAvailable()
{
    std::lock_guard lock{g_state.mutex};
    if (g_state.testLoopbackEnabled) {
        return true;
    }
    return OpenDriverDeviceLocked();
}

extern "C" bool ApdAacp_Connect(uint64_t bluetoothAddress)
{
    std::lock_guard lock{g_state.mutex};

    if (g_state.testLoopbackEnabled) {
        g_state.loopbackMode = true;
        g_state.connectedAddress = bluetoothAddress;
        g_state.loopbackBuffer.clear();
        return true;
    }

    if (!OpenDriverDeviceLocked()) {
        return false;
    }

    DWORD bytesReturned = 0;
    if (!DeviceIoControl(
            g_state.syncHandle, IOCTL_APD_AACP_CONNECT, nullptr, 0, nullptr, 0, &bytesReturned,
            nullptr))
    {
        return false;
    }

    g_state.connectedAddress = bluetoothAddress;
    g_state.loopbackBuffer.clear();
    ResetReceiveContextLocked();
    return true;
}

extern "C" void ApdAacp_Disconnect()
{
    std::lock_guard lock{g_state.mutex};

    if (!g_state.loopbackMode) {
        DrainReceiveLocked();

        if (g_state.syncHandle != INVALID_HANDLE_VALUE) {
            DWORD bytesReturned = 0;
            DeviceIoControl(
                g_state.syncHandle, IOCTL_APD_AACP_DISCONNECT, nullptr, 0, nullptr, 0, &bytesReturned,
                nullptr);
        }
    }

    g_state.connectedAddress = 0;
    g_state.loopbackBuffer.clear();
    ResetReceiveContextLocked();
}

extern "C" bool ApdAacp_Send(const uint8_t *data, std::size_t length)
{
    std::lock_guard lock{g_state.mutex};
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

    std::unique_lock lock{g_state.mutex};
    if (g_state.connectedAddress == 0) {
        return -1;
    }

    if (g_state.loopbackMode) {
        if (g_state.loopbackBuffer.empty()) {
            const auto delay = g_state.loopbackReceiveDelayMs;
            lock.unlock();

            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(
                                      delay > 0 ? delay : timeoutMs);
            while (std::chrono::steady_clock::now() < deadline) {
                {
                    std::lock_guard wakeLock{g_state.mutex};
                    if (g_state.loopbackCancelRequested) {
                        g_state.loopbackCancelRequested = false;
                        return -3;
                    }
                    if (!g_state.loopbackBuffer.empty()) {
                        const auto copyLength = std::min<std::size_t>(
                            *inOutLength, g_state.loopbackBuffer.size());
                        std::memcpy(buffer, g_state.loopbackBuffer.data(), copyLength);
                        *inOutLength = copyLength;
                        g_state.loopbackBuffer.clear();
                        return static_cast<int>(copyLength);
                    }
                }
                Sleep(10);
            }
            return 0;
        }

        const auto copyLength =
            std::min<std::size_t>(*inOutLength, g_state.loopbackBuffer.size());
        std::memcpy(buffer, g_state.loopbackBuffer.data(), copyLength);
        *inOutLength = copyLength;
        g_state.loopbackBuffer.clear();
        return static_cast<int>(copyLength);
    }

    return ReceiveViaDriverLocked(buffer, inOutLength, timeoutMs);
}

extern "C" void ApdAacp_CancelReceive()
{
    std::lock_guard lock{g_state.mutex};

    if (g_state.loopbackMode) {
        g_state.loopbackCancelRequested = true;
        return;
    }

    if (g_state.asyncHandle == INVALID_HANDLE_VALUE) {
        return;
    }

    if (g_state.receive.pending) {
        CancelIoEx(g_state.asyncHandle, &g_state.receive.overlapped);
        DWORD bytesTransferred = 0;
        GetOverlappedResult(
            g_state.asyncHandle, &g_state.receive.overlapped, &bytesTransferred, TRUE);
        g_state.receive.pending = false;
        g_state.receive.completed = false;
        g_state.receive.completedBytes = 0;
    }
}
