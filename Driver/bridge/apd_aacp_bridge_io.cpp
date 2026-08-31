//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
//

#include "apd_aacp_bridge_io.h"

namespace ApdAacpBridge::Io {

namespace {

Port g_defaultPort{};
Port *g_activePort{&g_defaultPort};
Port *g_testPort{nullptr};

} // namespace

Port &GetPort()
{
    return *g_activePort;
}

void SetPortForTesting(Port *port)
{
    g_testPort = port;
    g_activePort = port != nullptr ? port : &g_defaultPort;
}

void ResetPortForTesting()
{
    g_testPort = nullptr;
    g_activePort = &g_defaultPort;
}

} // namespace ApdAacpBridge::Io
