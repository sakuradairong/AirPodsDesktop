//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//

#pragma once

#include "AacpTransport_abstract.h"

namespace Core::Aacp {

class WinTransport final : public Transport
{
public:
    bool IsAvailable() const override;
    bool Connect(uint64_t bluetoothAddress) override;
    void Disconnect() override;
    bool Send(std::span<const uint8_t> data) override;
    ReceiveResult Receive(std::vector<uint8_t> &buffer, uint32_t timeoutMs) override;
    void CancelReceive() override;
};

} // namespace Core::Aacp
