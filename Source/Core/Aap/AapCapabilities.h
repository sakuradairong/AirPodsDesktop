//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//
// Protocol definitions derived from LibrePods (GPLv3).
// Copyright (C) 2025 LibrePods contributors
//

#pragma once

#include "../Base.h"

namespace Core::Aap {

struct AacpCapabilities {
    bool supportsNoiseControl{false};
    bool supportsAdaptive{false};
    bool supportsConversationalAwareness{false};
    bool supportsOffMode{false};
    bool supportsOneBudAnc{false};

    bool operator==(const AacpCapabilities &rhs) const = default;
};

inline AacpCapabilities GetDeviceCapabilities(Core::AirPods::Model model)
{
    AacpCapabilities caps;

    switch (model) {
    case Core::AirPods::Model::AirPods_Pro:
        caps.supportsNoiseControl = true;
        caps.supportsAdaptive = false;
        caps.supportsConversationalAwareness = false;
        caps.supportsOffMode = true;
        caps.supportsOneBudAnc = true;
        break;
    case Core::AirPods::Model::AirPods_Pro_2:
    case Core::AirPods::Model::AirPods_Pro_2_USB_C:
    case Core::AirPods::Model::AirPods_Pro_3:
        caps.supportsNoiseControl = true;
        caps.supportsAdaptive = true;
        caps.supportsConversationalAwareness = true;
        caps.supportsOffMode = true;
        caps.supportsOneBudAnc = true;
        break;
    case Core::AirPods::Model::AirPods_4_ANC:
        caps.supportsNoiseControl = true;
        caps.supportsAdaptive = true;
        caps.supportsConversationalAwareness = true;
        caps.supportsOffMode = true;
        caps.supportsOneBudAnc = false;
        break;
    case Core::AirPods::Model::AirPods_Max:
        caps.supportsNoiseControl = true;
        caps.supportsAdaptive = false;
        caps.supportsConversationalAwareness = false;
        caps.supportsOffMode = true;
        caps.supportsOneBudAnc = false;
        break;
    default:
        break;
    }

    return caps;
}

} // namespace Core::Aap
