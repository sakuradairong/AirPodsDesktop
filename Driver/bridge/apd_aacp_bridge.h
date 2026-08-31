//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// User-mode bridge for the AACP KMDF driver.
//

#pragma once

#include <cstddef>
#include <cstdint>

#ifdef _WIN32
#    ifdef APD_AACP_BRIDGE_EXPORTS
#        define APD_AACP_API __declspec(dllexport)
#    else
#        define APD_AACP_API __declspec(dllimport)
#    endif
#else
#    define APD_AACP_API
#endif

extern "C" {

APD_AACP_API bool ApdAacp_IsAvailable();
APD_AACP_API bool ApdAacp_Connect(uint64_t bluetoothAddress);
APD_AACP_API void ApdAacp_Disconnect();
APD_AACP_API bool ApdAacp_Send(const uint8_t *data, std::size_t length);
APD_AACP_API int ApdAacp_Receive(uint8_t *buffer, std::size_t *inOutLength, uint32_t timeoutMs);
APD_AACP_API void ApdAacp_CancelReceive();
APD_AACP_API void ApdAacp_SetLoopbackModeForTesting(bool enabled);
APD_AACP_API void ApdAacp_SetInterfacePathsForTesting(const wchar_t *const *paths, std::size_t count);
APD_AACP_API void ApdAacp_SetLoopbackReceiveDelayForTesting(uint32_t delayMs);

} // extern "C"
