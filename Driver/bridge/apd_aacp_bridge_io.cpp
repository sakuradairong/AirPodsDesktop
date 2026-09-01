//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
//

#include "apd_aacp_bridge_io.h"

namespace ApdAacpBridge::Io {

namespace {

Port g_defaultPort{};
Port *g_activePort{&g_defaultPort};

} // namespace

Port &GetPort()
{
    return *g_activePort;
}

#ifdef APD_AACP_BRIDGE_TEST_HOOKS
void SetPortForTesting(Port *port)
{
    g_activePort = port != nullptr ? port : &g_defaultPort;
}

void ResetPortForTesting()
{
    g_activePort = &g_defaultPort;
}
#endif

} // namespace ApdAacpBridge::Io
