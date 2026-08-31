//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// User-mode bridge for the AACP KMDF driver (loopback mode supported for testing).
//

#define APD_AACP_BRIDGE_EXPORTS
#include "apd_aacp_bridge.h"

#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

#include "../shared/apd_aacp_public.h"

namespace {

HANDLE g_deviceHandle = INVALID_HANDLE_VALUE;
std::mutex g_mutex;
std::vector<uint8_t> g_loopbackBuffer;
bool g_loopbackMode = true;
uint64_t g_connectedAddress = 0;

bool OpenDriverDevice()
{
    if (g_deviceHandle != INVALID_HANDLE_VALUE) {
        return true;
    }

    const wchar_t *devicePath =
        L"\\\\.\\ApdAacpLoopback"; // Development loopback device interface name.

    g_deviceHandle = CreateFileW(
        devicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

    if (g_deviceHandle != INVALID_HANDLE_VALUE) {
        g_loopbackMode = false;
        return true;
    }

    // Driver not installed: fall back to in-process loopback for protocol testing.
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

    APD_AACP_RECEIVE_OUTPUT output{};
    DWORD bytesReturned = 0;
    if (!DeviceIoControl(
            g_deviceHandle, IOCTL_APD_AACP_RECEIVE, nullptr, 0, &output, sizeof(output),
            &bytesReturned, nullptr))
    {
        return false;
    }

    const auto copyLength = std::min<std::size_t>(*inOutLength, output.BytesReturned);
    std::memcpy(buffer, output.Data, copyLength);
    *inOutLength = copyLength;
    return copyLength > 0;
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
        APD_AACP_CONNECT_INPUT input{};
        input.BluetoothAddress = bluetoothAddress;
        input.L2capPsm = 0x1001;

        DWORD bytesReturned = 0;
        if (!DeviceIoControl(
                g_deviceHandle, IOCTL_APD_AACP_CONNECT, &input, sizeof(input), nullptr, 0,
                &bytesReturned, nullptr))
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
