//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//

#include "AirPodsAacpMerge.h"

namespace Core::AirPods {

AacpStateMergeDecision DecideAacpStateMerge(
    const std::optional<State> &currentState, uint64_t activeGeneration,
    uint64_t callbackGeneration, const Aacp::SessionState &sessionState)
{
    AacpStateMergeDecision decision;

    if (callbackGeneration != activeGeneration) {
        decision.ignored = true;
        return decision;
    }

    if (!currentState.has_value()) {
        decision.ignored = true;
        return decision;
    }

    decision.mergedState = currentState.value();
    MergeAacpSessionState(*decision.mergedState, sessionState, callbackGeneration);
    return decision;
}

} // namespace Core::AirPods
