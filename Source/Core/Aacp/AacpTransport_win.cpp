//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//

#include "AacpTransport_win.h"

#ifdef APD_OS_WIN
#    include "../../../Driver/bridge/apd_aacp_bridge.h"
#endif

#include "../Aap/AapPackets.h"

namespace Core::Aacp {

bool WinTransport::IsAvailable() const
{
#ifdef APD_OS_WIN
    return ApdAacp_IsAvailable();
#else
    return false;
#endif
}

bool WinTransport::Connect(uint64_t bluetoothAddress)
{
#ifdef APD_OS_WIN
    return ApdAacp_Connect(bluetoothAddress);
#else
    (void)bluetoothAddress;
    return false;
#endif
}

void WinTransport::Disconnect()
{
#ifdef APD_OS_WIN
    ApdAacp_Disconnect();
#endif
}

bool WinTransport::Send(std::span<const uint8_t> data)
{
#ifdef APD_OS_WIN
    return ApdAacp_Send(data.data(), data.size());
#else
    (void)data;
    return false;
#endif
}

ReceiveResult WinTransport::Receive(std::vector<uint8_t> &buffer, uint32_t timeoutMs)
{
#ifdef APD_OS_WIN
    if (buffer.size() < Aap::kMaxPacketSize) {
        buffer.resize(Aap::kMaxPacketSize);
    }

    std::size_t length = buffer.size();
    const int result = ApdAacp_Receive(buffer.data(), &length, timeoutMs);
    switch (result) {
    case 0:
        return ReceiveResult::Timeout;
    case -2:
        return ReceiveResult::RemoteDisconnect;
    case -3:
        return ReceiveResult::Cancelled;
    default:
        if (result < 0) {
            return ReceiveResult::Error;
        }
        buffer.resize(static_cast<std::size_t>(result));
        return ReceiveResult::Ok;
    }
#else
    (void)buffer;
    (void)timeoutMs;
    return ReceiveResult::Error;
#endif
}

void WinTransport::CancelReceive()
{
#ifdef APD_OS_WIN
    ApdAacp_CancelReceive();
#endif
}

std::unique_ptr<Transport> CreatePlatformTransport()
{
#ifdef APD_OS_WIN
    return std::make_unique<WinTransport>();
#else
    struct NullTransport final : Transport {
        bool IsAvailable() const override
        {
            return false;
        }
        bool Connect(uint64_t) override
        {
            return false;
        }
        void Disconnect() override {}
        bool Send(std::span<const uint8_t>) override
        {
            return false;
        }
        ReceiveResult Receive(std::vector<uint8_t> &, uint32_t) override
        {
            return ReceiveResult::Error;
        }
        void CancelReceive() override {}
    };
    return std::make_unique<NullTransport>();
#endif
}

} // namespace Core::Aacp
