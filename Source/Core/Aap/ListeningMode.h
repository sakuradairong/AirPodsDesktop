//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//
// Protocol definitions derived from LibrePods (GPLv3).
// Copyright (C) 2025 LibrePods contributors
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//

#pragma once

#include <cstdint>

#include <QObject>

#include "../Base.h"
#include "../../Helper.h"

namespace Core::Aap {

enum class ListeningMode : uint8_t {
    Off = 0,
    NoiseCancellation = 1,
    Transparency = 2,
    Adaptive = 3,
};

inline bool SupportsListeningMode(Core::AirPods::Model model)
{
    switch (model) {
    case Core::AirPods::Model::AirPods_Pro:
    case Core::AirPods::Model::AirPods_Pro_2:
    case Core::AirPods::Model::AirPods_Pro_2_USB_C:
    case Core::AirPods::Model::AirPods_Pro_3:
    case Core::AirPods::Model::AirPods_4_ANC:
    case Core::AirPods::Model::AirPods_Max:
        return true;
    default:
        return false;
    }
}

} // namespace Core::Aap

template <>
inline QString Helper::ToString<Core::Aap::ListeningMode>(const Core::Aap::ListeningMode &value)
{
    switch (value) {
    case Core::Aap::ListeningMode::Off:
        return QObject::tr("Off");
    case Core::Aap::ListeningMode::NoiseCancellation:
        return QObject::tr("Noise Cancellation");
    case Core::Aap::ListeningMode::Transparency:
        return QObject::tr("Transparency");
    case Core::Aap::ListeningMode::Adaptive:
        return QObject::tr("Adaptive");
    default:
        return QObject::tr("Unknown");
    }
}
