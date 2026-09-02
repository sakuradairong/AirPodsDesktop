//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//
// Protocol definitions derived from LibrePods (GPLv3).
// Copyright (C) 2025 LibrePods contributors
//

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "ListeningMode.h"

namespace Core::Aap {

inline constexpr wchar_t kAapServiceUuid[] = L"74EC2172-0BAD-4D01-8F77-997B2BE0722A";
inline constexpr uint16_t kAapL2capPsm = 0x1001;
inline constexpr std::size_t kMaxPacketSize = 512;

namespace Packets {

inline constexpr std::array<uint8_t, 6> kControlCommandHeader = {0x04, 0x00, 0x04, 0x00, 0x09, 0x00};
inline constexpr std::size_t kControlCommandPacketSize = kControlCommandHeader.size() + 5;

namespace ControlIdentifier {
inline constexpr uint8_t kListeningMode = 0x0D;
inline constexpr uint8_t kConversationalAwareness = 0x28;
} // namespace ControlIdentifier

std::vector<uint8_t> CreateControlCommand(
    uint8_t identifier, uint8_t data1 = 0x00, uint8_t data2 = 0x00, uint8_t data3 = 0x00,
    uint8_t data4 = 0x00);

std::optional<uint8_t> ParseControlCommandValueByte(
    std::span<const uint8_t> data, uint8_t expectedIdentifier);

namespace Connection {
inline constexpr std::array<uint8_t, 16> kHandshake = {
    0x00, 0x00, 0x04, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
// LibrePods Linux/Android use a 14-byte SET_SPECIFIC_FEATURES packet.
inline constexpr std::array<uint8_t, 14> kSetSpecificFeatures = {
    0x04, 0x00, 0x04, 0x00, 0x4d, 0x00, 0xd7, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
// Linux uses 11 bytes; Android uses 10 bytes. Keep the Linux variant until real-device A/B
// validation confirms the shorter Android packet on Windows.
inline constexpr std::array<uint8_t, 11> kRequestNotifications = {
    0x04, 0x00, 0x04, 0x00, 0x0f, 0x00, 0xff, 0xff, 0xff, 0xff, 0xff};
} // namespace Connection

namespace Parse {
inline constexpr std::array<uint8_t, 4> kHandshakeAck = {0x01, 0x00, 0x04, 0x00};
inline constexpr std::array<uint8_t, 6> kFeaturesAck = {0x04, 0x00, 0x04, 0x00, 0x2b, 0x00};
inline constexpr std::array<uint8_t, 6> kBatteryStatus = {0x04, 0x00, 0x04, 0x00, 0x04, 0x00};
inline constexpr std::array<uint8_t, 6> kEarDetection = {0x04, 0x00, 0x04, 0x00, 0x06, 0x00};
inline constexpr std::array<uint8_t, 6> kMetadata = {0x04, 0x00, 0x04, 0x00, 0x1d, 0x00};
} // namespace Parse

namespace NoiseControl {
std::vector<uint8_t> ForMode(ListeningMode mode);
std::optional<ListeningMode> ParseMode(std::span<const uint8_t> data);
} // namespace NoiseControl

namespace ConversationalAwareness {
std::vector<uint8_t> Enabled();
std::vector<uint8_t> Disabled();
std::optional<bool> ParseState(std::span<const uint8_t> data);
} // namespace ConversationalAwareness

namespace Rename {
std::vector<uint8_t> ForName(const std::string &name);
}

bool StartsWith(std::span<const uint8_t> data, std::span<const uint8_t> prefix);

} // namespace Packets

} // namespace Core::Aap
