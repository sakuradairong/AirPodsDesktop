//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//

#pragma once

#include <cstdint>
#include <optional>

#include "Aacp/AacpSession.h"
#include "AirPods.h"

namespace Core::AirPods {

struct AacpStateMergeDecision {
    bool ignored{false};
    std::optional<State> mergedState;
};

AacpStateMergeDecision DecideAacpStateMerge(
    const std::optional<State> &currentState, uint64_t activeGeneration,
    uint64_t callbackGeneration, const Aacp::SessionState &sessionState);

} // namespace Core::AirPods
