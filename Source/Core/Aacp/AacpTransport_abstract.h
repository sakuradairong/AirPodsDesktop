//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace Core::Aacp {

class Transport
{
public:
    virtual ~Transport() = default;

    virtual bool IsAvailable() const = 0;
    virtual bool Connect(uint64_t bluetoothAddress) = 0;
    virtual void Disconnect() = 0;
    virtual bool Send(std::span<const uint8_t> data) = 0;
    virtual bool Receive(std::vector<uint8_t> &buffer, uint32_t timeoutMs) = 0;
};

std::unique_ptr<Transport> CreatePlatformTransport();

} // namespace Core::Aacp
