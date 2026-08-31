#include <QtTest>

#include "Source/Core/AirPodsAacpMerge.h"

class AacpStateMergeTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void IgnoresStaleGenerationWhenCurrentStateExists();
    void MergesActiveGenerationAndEmitsUpdatedState();
    void IgnoresWhenCurrentStateMissingEvenIfGenerationMatches();
};

namespace {

Core::AirPods::State MakeBaseState()
{
    Core::AirPods::State state;
    state.model = Core::AirPods::Model::AirPods_Pro_2;
    state.displayName = QStringLiteral("Test Pods");
    state.listeningMode = Core::Aap::ListeningMode::Off;
    state.conversationalAwareness = false;
    state.aacpConnected = false;
    state.aacpDeviceGeneration = 0;
    return state;
}

} // namespace

void AacpStateMergeTests::IgnoresStaleGenerationWhenCurrentStateExists()
{
    const auto currentState = MakeBaseState();
    Core::Aacp::SessionState sessionState;
    sessionState.connected = true;
    sessionState.handshakeComplete = true;
    sessionState.listeningMode = Core::Aap::ListeningMode::Adaptive;
    sessionState.conversationalAwareness = true;

    const auto decision =
        Core::AirPods::DecideAacpStateMerge(currentState, 5, 4, sessionState);
    QVERIFY(decision.ignored);
    QVERIFY(!decision.mergedState.has_value());
}

void AacpStateMergeTests::MergesActiveGenerationAndEmitsUpdatedState()
{
    const auto currentState = MakeBaseState();
    Core::Aacp::SessionState sessionState;
    sessionState.connected = true;
    sessionState.handshakeComplete = true;
    sessionState.listeningMode = Core::Aap::ListeningMode::Transparency;
    sessionState.conversationalAwareness = true;

    const auto decision =
        Core::AirPods::DecideAacpStateMerge(currentState, 7, 7, sessionState);
    QVERIFY(!decision.ignored);
    QVERIFY(decision.mergedState.has_value());
    QCOMPARE(decision.mergedState->listeningMode, Core::Aap::ListeningMode::Transparency);
    QCOMPARE(decision.mergedState->conversationalAwareness, true);
    QVERIFY(decision.mergedState->aacpConnected);
    QCOMPARE(decision.mergedState->aacpDeviceGeneration, 7ULL);
}

void AacpStateMergeTests::IgnoresWhenCurrentStateMissingEvenIfGenerationMatches()
{
    Core::Aacp::SessionState sessionState;
    sessionState.connected = true;
    sessionState.handshakeComplete = true;
    sessionState.listeningMode = Core::Aap::ListeningMode::Adaptive;

    const auto decision = Core::AirPods::DecideAacpStateMerge(
        std::nullopt, 3, 3, sessionState);
    QVERIFY(decision.ignored);
    QVERIFY(!decision.mergedState.has_value());
}

QTEST_GUILESS_MAIN(AacpStateMergeTests)

#include "AacpStateMergeTests.moc"
