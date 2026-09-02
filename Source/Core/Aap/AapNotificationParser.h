//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//
// Protocol definitions derived from LibrePods (GPLv3).
// Copyright (C) 2025 LibrePods contributors
//

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "ListeningMode.h"

namespace Core::Aap {

enum class NotificationKind {
    HandshakeAck,
    FeaturesAck,
    BatteryStatus,
    EarDetection,
    ListeningModeChanged,
    ConversationalAwarenessChanged,
    Metadata,
    Unknown,
};

struct BatteryComponent {
    enum class Component : uint8_t {
        Headset = 0x01,
        Right = 0x02,
        Left = 0x04,
        Case = 0x08,
    };

    enum class Status : uint8_t {
        Charging = 0x01,
        Discharging = 0x02,
        Disconnected = 0x04,
    };

    Component component{Component::Left};
    uint8_t level{0};
    Status status{Status::Disconnected};
};

enum class EarDetectionStatus : uint8_t {
    InEar = 0x00,
    OutOfEar = 0x01,
    InCase = 0x02,
};

// The wire format reports the primary and the secondary bud. It does not say which physical
// earphone is currently primary, so a caller cannot attribute a split state to left or right
// from this packet alone.
struct EarDetection {
    EarDetectionStatus primary{EarDetectionStatus::OutOfEar};
    EarDetectionStatus secondary{EarDetectionStatus::OutOfEar};

    bool operator==(const EarDetection &rhs) const = default;
};

struct ParsedNotification {
    NotificationKind kind{NotificationKind::Unknown};
    std::vector<BatteryComponent> batteries;
    std::optional<EarDetection> earDetection;
    std::optional<ListeningMode> listeningMode;
    std::optional<bool> conversationalAwareness;
    std::string deviceName;
    std::string modelNumber;
    std::string manufacturer;
};

class NotificationParser
{
public:
    static std::optional<ParsedNotification> Parse(std::span<const uint8_t> data);
};

} // namespace Core::Aap
