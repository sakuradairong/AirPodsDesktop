//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// User-mode bridge for the AACP KMDF driver (loopback mode supported for testing).
//

#define APD_AACP_BRIDGE_EXPORTS
#include "apd_aacp_bridge.h"

#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include <windows.h>
#include <cfgmgr32.h>
#include <setupapi.h>

#include "../shared/apd_aacp_public.h"

#pragma comment(lib, "setupapi.lib")

namespace {

HANDLE g_deviceHandle = INVALID_HANDLE_VALUE;
std::mutex g_mutex;
std::vector<uint8_t> g_loopbackBuffer;
bool g_loopbackMode = true;
uint64_t g_connectedAddress = 0;

std::wstring FindDeviceInterfacePath()
{
    ULONG bufferLength = 0;
    CONFIGRET configResult = CM_Get_Device_Interface_List_SizeW(
        &bufferLength, (LPGUID)&GUID_DEVINTERFACE_APD_AACP, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if (configResult != CR_SUCCESS || bufferLength <= 1) {
        return {};
    }

    std::vector<wchar_t> buffer(bufferLength, L'\0');
    configResult = CM_Get_Device_Interface_ListW(
        (LPGUID)&GUID_DEVINTERFACE_APD_AACP,
        nullptr,
        buffer.data(),
        bufferLength,
        CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if (configResult != CR_SUCCESS || buffer.front() == L'\0') {
        return {};
    }

    return std::wstring{buffer.data()};
}

bool OpenDriverDevice()
{
    if (g_deviceHandle != INVALID_HANDLE_VALUE) {
        return true;
    }

    const auto devicePath = FindDeviceInterfacePath();
    if (!devicePath.empty()) {
        g_deviceHandle = CreateFileW(
            devicePath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (g_deviceHandle != INVALID_HANDLE_VALUE) {
            g_loopbackMode = false;
            return true;
        }
    }

    g_loopbackMode = true;
    return true;
}

bool SendViaDriver(const uint8_t *data, std::size_t length)
{
    DWORD bytesReturned = 0;
    return DeviceIoControl(
               g_deviceHandle, IOCTL_APD_AACP_SEND, const_cast<uint8_t *>(data),
               static_cast<DWORD>(length), nullptr, 0, &bytesReturned, nullptr) != FALSE;
}

bool ReceiveViaDriver(uint8_t *buffer, std::size_t *inOutLength, uint32_t timeoutMs)
{
    (void)timeoutMs;

    DWORD bytesReturned = 0;
    if (!DeviceIoControl(
            g_deviceHandle, IOCTL_APD_AACP_RECEIVE, nullptr, 0, buffer,
            static_cast<DWORD>(*inOutLength), &bytesReturned, nullptr))
    {
        return false;
    }

    *inOutLength = bytesReturned;
    return bytesReturned > 0;
}

} // namespace

extern "C" bool ApdAacp_IsAvailable()
{
    std::lock_guard lock{g_mutex};
    return OpenDriverDevice();
}

extern "C" bool ApdAacp_Connect(uint64_t bluetoothAddress)
{
    std::lock_guard lock{g_mutex};
    if (!OpenDriverDevice()) {
        return false;
    }

    if (!g_loopbackMode) {
        DWORD bytesReturned = 0;
        if (!DeviceIoControl(
                g_deviceHandle, IOCTL_APD_AACP_CONNECT, nullptr, 0, nullptr, 0, &bytesReturned,
                nullptr))
        {
            return false;
        }
    }

    g_connectedAddress = bluetoothAddress;
    g_loopbackBuffer.clear();
    return true;
}

extern "C" void ApdAacp_Disconnect()
{
    std::lock_guard lock{g_mutex};

    if (!g_loopbackMode && g_deviceHandle != INVALID_HANDLE_VALUE) {
        DWORD bytesReturned = 0;
        DeviceIoControl(
            g_deviceHandle, IOCTL_APD_AACP_DISCONNECT, nullptr, 0, nullptr, 0, &bytesReturned,
            nullptr);
    }

    g_connectedAddress = 0;
    g_loopbackBuffer.clear();
}

extern "C" bool ApdAacp_Send(const uint8_t *data, std::size_t length)
{
    std::lock_guard lock{g_mutex};
    if (g_connectedAddress == 0 || data == nullptr || length == 0) {
        return false;
    }

    if (g_loopbackMode) {
        g_loopbackBuffer.assign(data, data + length);
        return true;
    }

    return SendViaDriver(data, length);
}

extern "C" bool ApdAacp_Receive(uint8_t *buffer, std::size_t *inOutLength, uint32_t timeoutMs)
{
    std::lock_guard lock{g_mutex};
    if (g_connectedAddress == 0 || buffer == nullptr || inOutLength == nullptr) {
        return false;
    }

    if (g_loopbackMode) {
        if (g_loopbackBuffer.empty()) {
            return false;
        }

        const auto copyLength = std::min<std::size_t>(*inOutLength, g_loopbackBuffer.size());
        std::memcpy(buffer, g_loopbackBuffer.data(), copyLength);
        *inOutLength = copyLength;
        g_loopbackBuffer.clear();
        return true;
    }

    return ReceiveViaDriver(buffer, inOutLength, timeoutMs);
}
