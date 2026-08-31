//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Test-only helpers for the AACP bridge. Not part of the stable DLL ABI.
//

#pragma once

#ifdef APD_AACP_BRIDGE_TEST_HOOKS

#    include "apd_aacp_bridge.h"
#    include "apd_aacp_bridge_io.h"

extern "C" {

APD_AACP_API void ApdAacp_ClearInterfacePathsForTesting();
APD_AACP_API void ApdAacp_ResetBridgeTestStateForTesting();

} // extern "C"

#endif
