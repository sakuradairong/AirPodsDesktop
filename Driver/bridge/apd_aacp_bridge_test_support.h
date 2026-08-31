//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Test-only helpers for the AACP bridge. Not part of the stable DLL ABI.
//

#pragma once

#ifdef APD_AACP_BRIDGE_TEST_HOOKS

#    include "apd_aacp_bridge.h"
#    include "apd_aacp_bridge_io.h"

extern "C" {

APD_AACP_API void ApdAacp_SetLoopbackModeForTesting(bool enabled);
APD_AACP_API void ApdAacp_SetInterfacePathsForTesting(
    const wchar_t *const *paths, std::size_t count);
APD_AACP_API void ApdAacp_SetLoopbackReceiveDelayForTesting(uint32_t delayMs);
APD_AACP_API void ApdAacp_ClearInterfacePathsForTesting();
APD_AACP_API void ApdAacp_ResetBridgeTestStateForTesting();
APD_AACP_API uint32_t ApdAacp_GetConnectionEpochForTesting();

} // extern "C"

#endif
