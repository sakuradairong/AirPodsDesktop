//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// User-mode bridge for the AACP KMDF driver.
//

#define APD_AACP_BRIDGE_EXPORTS
#include "apd_aacp_bridge.h"

#include <algorithm>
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

constexpr DWORD kReceiveIoctl = IOCTL_APD_AACP_RECEIVE;

struct BridgeState {
    std::mutex mutex;
    HANDLE deviceHandle{INVALID_HANDLE_VALUE};
    HANDLE receiveEvent{nullptr};
    OVERLAPPED receiveOverlapped{};
    bool receivePending{false};
    bool loopbackMode{false};
    bool testLoopbackEnabled{false};
    uint64_t connectedAddress{0};
    std::vector<uint8_t> loopbackBuffer;
    std::wstring devicePath;
};

BridgeState g_state;

std::vector<std::wstring> EnumerateDeviceInterfacePaths()
{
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
    for (wchar_t *cursor = buffer.data(); *cursor != L'\0';
         cursor += std::wcslen(cursor) + 1)
    {
        paths.emplace_back(cursor);
    }
    return paths;
}

bool EnsureReceiveEvent()
{
    if (g_state.receiveEvent != nullptr) {
        return true;
    }

    g_state.receiveEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g_state.receiveEvent == nullptr) {
        return false;
    }

    std::memset(&g_state.receiveOverlapped, 0, sizeof(g_state.receiveOverlapped));
    g_state.receiveOverlapped.hEvent = g_state.receiveEvent;
    return true;
}

void CloseDeviceHandleLocked()
{
    if (g_state.receivePending && g_state.deviceHandle != INVALID_HANDLE_VALUE) {
        CancelIoEx(g_state.deviceHandle, &g_state.receiveOverlapped);
        DWORD bytesReturned = 0;
        DeviceIoControl(
            g_state.deviceHandle, kReceiveIoctl, nullptr, 0, nullptr, 0, &bytesReturned,
            &g_state.receiveOverlapped);
        g_state.receivePending = false;
    }

    if (g_state.deviceHandle != INVALID_HANDLE_VALUE) {
        CloseHandle(g_state.deviceHandle);
        g_state.deviceHandle = INVALID_HANDLE_VALUE;
    }

    if (g_state.receiveEvent != nullptr) {
        CloseHandle(g_state.receiveEvent);
        g_state.receiveEvent = nullptr;
    }

    g_state.devicePath.clear();
    g_state.loopbackMode = false;
}

bool OpenDriverDeviceLocked()
{
    if (g_state.deviceHandle != INVALID_HANDLE_VALUE) {
        return true;
    }

    const auto paths = EnumerateDeviceInterfacePaths();
    if (paths.empty()) {
        return false;
    }
    if (paths.size() != 1) {
        return false;
    }

    g_state.devicePath = paths.front();
    g_state.deviceHandle = CreateFileW(
        g_state.devicePath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (g_state.deviceHandle == INVALID_HANDLE_VALUE) {
        g_state.devicePath.clear();
        return false;
    }

    if (!EnsureReceiveEvent()) {
        CloseDeviceHandleLocked();
        return false;
    }

    g_state.loopbackMode = false;
    return true;
}

bool SendViaDriverLocked(const uint8_t *data, std::size_t length)
{
    DWORD bytesReturned = 0;
    return DeviceIoControl(
               g_state.deviceHandle, IOCTL_APD_AACP_SEND, const_cast<uint8_t *>(data),
               static_cast<DWORD>(length), nullptr, 0, &bytesReturned, nullptr) != FALSE;
}

int ReceiveViaDriverLocked(uint8_t *buffer, std::size_t *inOutLength, uint32_t timeoutMs)
{
    if (!EnsureReceiveEvent()) {
        return -1;
    }

    if (!g_state.receivePending) {
        ResetEvent(g_state.receiveEvent);
        std::memset(&g_state.receiveOverlapped, 0, sizeof(g_state.receiveOverlapped));
        g_state.receiveOverlapped.hEvent = g_state.receiveEvent;

        DWORD bytesReturned = 0;
        const BOOL started = DeviceIoControl(
            g_state.deviceHandle, kReceiveIoctl, nullptr, 0, buffer, static_cast<DWORD>(*inOutLength),
            &bytesReturned, &g_state.receiveOverlapped);
        if (started) {
            *inOutLength = bytesReturned;
            return static_cast<int>(bytesReturned);
        }

        const DWORD error = GetLastError();
        if (error != ERROR_IO_PENDING) {
            if (error == ERROR_DEVICE_NOT_CONNECTED) {
                return -2;
            }
            return -1;
        }
        g_state.receivePending = true;
    }

    const DWORD waitResult = WaitForSingleObject(g_state.receiveEvent, timeoutMs);
    if (waitResult == WAIT_TIMEOUT) {
        return 0;
    }
    if (waitResult != WAIT_OBJECT_0) {
        return -1;
    }

    DWORD bytesTransferred = 0;
    if (!GetOverlappedResult(
            g_state.deviceHandle, &g_state.receiveOverlapped, &bytesTransferred, FALSE))
    {
        g_state.receivePending = false;
        const DWORD error = GetLastError();
        if (error == ERROR_OPERATION_ABORTED) {
            return -3;
        }
        if (error == ERROR_DEVICE_NOT_CONNECTED) {
            return -2;
        }
        return -1;
    }

    g_state.receivePending = false;
    *inOutLength = bytesTransferred;
    return static_cast<int>(bytesTransferred);
}

} // namespace

extern "C" void ApdAacp_SetLoopbackModeForTesting(bool enabled)
{
    std::lock_guard lock{g_state.mutex};
    g_state.testLoopbackEnabled = enabled;
    if (!enabled) {
        g_state.loopbackBuffer.clear();
        g_state.loopbackMode = false;
    }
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
            g_state.deviceHandle, IOCTL_APD_AACP_CONNECT, nullptr, 0, nullptr, 0, &bytesReturned,
            nullptr))
    {
        return false;
    }

    g_state.connectedAddress = bluetoothAddress;
    g_state.loopbackBuffer.clear();
    return true;
}

extern "C" void ApdAacp_Disconnect()
{
    std::lock_guard lock{g_state.mutex};

    if (!g_state.loopbackMode && g_state.deviceHandle != INVALID_HANDLE_VALUE) {
        if (g_state.receivePending) {
            CancelIoEx(g_state.deviceHandle, &g_state.receiveOverlapped);
            DWORD bytesReturned = 0;
            DeviceIoControl(
                g_state.deviceHandle, kReceiveIoctl, nullptr, 0, nullptr, 0, &bytesReturned,
                &g_state.receiveOverlapped);
            g_state.receivePending = false;
        }

        DWORD bytesReturned = 0;
        DeviceIoControl(
            g_state.deviceHandle, IOCTL_APD_AACP_DISCONNECT, nullptr, 0, nullptr, 0, &bytesReturned,
            nullptr);
    }

    g_state.connectedAddress = 0;
    g_state.loopbackBuffer.clear();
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
            lock.unlock();
            Sleep(timeoutMs);
            return 0;
        }

        const auto copyLength =
            std::min<std::size_t>(*inOutLength, g_state.loopbackBuffer.size());
        std::memcpy(buffer, g_state.loopbackBuffer.data(), copyLength);
        *inOutLength = copyLength;
        g_state.loopbackBuffer.clear();
        return static_cast<int>(copyLength);
    }

    lock.unlock();
    return ReceiveViaDriverLocked(buffer, inOutLength, timeoutMs);
}

extern "C" void ApdAacp_CancelReceive()
{
    std::lock_guard lock{g_state.mutex};
    if (g_state.loopbackMode || g_state.deviceHandle == INVALID_HANDLE_VALUE) {
        return;
    }

    if (g_state.receivePending) {
        CancelIoEx(g_state.deviceHandle, &g_state.receiveOverlapped);
    }
}
