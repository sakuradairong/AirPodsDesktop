//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//
// Protocol definitions derived from LibrePods (GPLv3).
// Copyright (C) 2025 LibrePods contributors
//

#include "AapPackets.h"

#include <algorithm>

namespace Core::Aap::Packets {

bool StartsWith(std::span<const uint8_t> data, std::span<const uint8_t> prefix)
{
    if (data.size() < prefix.size()) {
        return false;
    }
    return std::equal(prefix.begin(), prefix.end(), data.begin());
}

std::vector<uint8_t> CreateControlCommand(
    uint8_t identifier, uint8_t data1, uint8_t data2, uint8_t data3, uint8_t data4)
{
    std::vector<uint8_t> packet(kControlCommandHeader.begin(), kControlCommandHeader.end());
    packet.push_back(identifier);
    packet.push_back(data1);
    packet.push_back(data2);
    packet.push_back(data3);
    packet.push_back(data4);
    return packet;
}

std::optional<uint8_t> ParseControlCommandActiveByte(std::span<const uint8_t> data)
{
    if (!StartsWith(data, kControlCommandHeader) || data.size() < kControlCommandHeader.size() + 2) {
        return std::nullopt;
    }
    return data[kControlCommandHeader.size()];
}

namespace NoiseControl {

std::vector<uint8_t> ForMode(ListeningMode mode)
{
    const uint8_t value = static_cast<uint8_t>(mode) + 1;
    return CreateControlCommand(0x0D, value);
}

std::optional<ListeningMode> ParseMode(std::span<const uint8_t> data)
{
    const auto active = ParseControlCommandActiveByte(data);
    if (!active.has_value()) {
        return std::nullopt;
    }

    const int mode = static_cast<int>(*active) - 1;
    if (mode < static_cast<int>(ListeningMode::Off) ||
        mode > static_cast<int>(ListeningMode::Adaptive))
    {
        return std::nullopt;
    }
    return static_cast<ListeningMode>(mode);
}

} // namespace NoiseControl

namespace ConversationalAwareness {

std::vector<uint8_t> Enabled()
{
    return CreateControlCommand(0x28, 0x01);
}

std::vector<uint8_t> Disabled()
{
    return CreateControlCommand(0x28, 0x02);
}

std::optional<bool> ParseState(std::span<const uint8_t> data)
{
    const auto active = ParseControlCommandActiveByte(data);
    if (!active.has_value()) {
        return std::nullopt;
    }

    switch (*active) {
    case 0x01:
        return true;
    case 0x02:
        return false;
    default:
        return std::nullopt;
    }
}

} // namespace ConversationalAwareness

namespace Rename {

std::vector<uint8_t> ForName(const std::string &name)
{
    std::vector<uint8_t> packet = {0x04, 0x00, 0x04, 0x00, 0x1A, 0x00, 0x01};
    const auto size = static_cast<uint8_t>(std::min<std::size_t>(name.size(), 32));
    packet.push_back(size);
    packet.push_back(0x00);
    packet.insert(packet.end(), name.begin(), name.begin() + size);
    return packet;
}

} // namespace Rename

} // namespace Core::Aap::Packets
