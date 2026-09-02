//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//
// Protocol definitions derived from LibrePods (GPLv3).
// Copyright (C) 2025 LibrePods contributors
//

#include "AapNotificationParser.h"

#include "AapPackets.h"

namespace Core::Aap {

namespace {

std::string ExtractCString(std::span<const uint8_t> data, std::size_t &pos)
{
    const auto start = pos;
    while (pos < data.size() && data[pos] != 0) {
        ++pos;
    }
    const auto result = std::string(reinterpret_cast<const char *>(data.data() + start), pos - start);
    if (pos < data.size()) {
        ++pos;
    }
    return result;
}

std::optional<EarDetectionStatus> ToEarDetectionStatus(uint8_t value)
{
    switch (value) {
    case 0x00:
        return EarDetectionStatus::InEar;
    case 0x01:
        return EarDetectionStatus::OutOfEar;
    case 0x02:
        return EarDetectionStatus::InCase;
    default:
        return std::nullopt;
    }
}

std::optional<ParsedNotification> ParseBattery(std::span<const uint8_t> data)
{
    if (!Packets::StartsWith(data, Packets::Parse::kBatteryStatus) || data.size() < 7) {
        return std::nullopt;
    }

    const auto batteryCount = data[6];
    if (batteryCount > 3 || data.size() != 7 + 5 * batteryCount) {
        return std::nullopt;
    }

    ParsedNotification notification;
    notification.kind = NotificationKind::BatteryStatus;

    for (uint8_t i = 0; i < batteryCount; ++i) {
        const auto offset = 7 + 5 * i;
        BatteryComponent component;
        component.component = static_cast<BatteryComponent::Component>(data[offset]);
        if (data[offset + 1] != 0x01 || data[offset + 4] != 0x01) {
            return std::nullopt;
        }
        component.level = data[offset + 2];
        if (component.level > 100) {
            return std::nullopt;
        }
        component.status = static_cast<BatteryComponent::Status>(data[offset + 3]);
        if (component.status != BatteryComponent::Status::Disconnected) {
            notification.batteries.push_back(component);
        }
    }

    return notification;
}

std::optional<ParsedNotification> ParseMetadata(std::span<const uint8_t> data)
{
    if (!Packets::StartsWith(data, Packets::Parse::kMetadata) || data.size() < 13) {
        return std::nullopt;
    }

    ParsedNotification notification;
    notification.kind = NotificationKind::Metadata;

    std::size_t pos = Packets::Parse::kMetadata.size() + 6;
    notification.deviceName = ExtractCString(data, pos);
    notification.modelNumber = ExtractCString(data, pos);
    notification.manufacturer = ExtractCString(data, pos);
    return notification;
}

} // namespace

std::optional<ParsedNotification> NotificationParser::Parse(std::span<const uint8_t> data)
{
    if (Packets::StartsWith(data, Packets::Parse::kHandshakeAck)) {
        ParsedNotification notification;
        notification.kind = NotificationKind::HandshakeAck;
        return notification;
    }

    if (Packets::StartsWith(data, Packets::Parse::kFeaturesAck)) {
        ParsedNotification notification;
        notification.kind = NotificationKind::FeaturesAck;
        return notification;
    }

    if (auto battery = ParseBattery(data)) {
        return battery;
    }

    if (Packets::StartsWith(data, Packets::Parse::kEarDetection) && data.size() == 8) {
        const auto primary = ToEarDetectionStatus(data[6]);
        const auto secondary = ToEarDetectionStatus(data[7]);
        if (!primary.has_value() || !secondary.has_value()) {
            return std::nullopt;
        }

        ParsedNotification notification;
        notification.kind = NotificationKind::EarDetection;
        notification.earDetection = EarDetection{*primary, *secondary};
        return notification;
    }

    if (auto metadata = ParseMetadata(data)) {
        return metadata;
    }

    if (auto mode = Packets::NoiseControl::ParseMode(data)) {
        ParsedNotification notification;
        notification.kind = NotificationKind::ListeningModeChanged;
        notification.listeningMode = mode;
        return notification;
    }

    if (auto enabled = Packets::ConversationalAwareness::ParseState(data)) {
        ParsedNotification notification;
        notification.kind = NotificationKind::ConversationalAwarenessChanged;
        notification.conversationalAwareness = enabled;
        return notification;
    }

    return std::nullopt;
}

} // namespace Core::Aap
