#include <QtTest>

#include "Source/Core/AirPodsAacpMerge.h"

class AacpStateMergeTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void IgnoresStaleGenerationWhenCurrentStateExists();
    void MergesActiveGenerationAndEmitsUpdatedState();
    void IgnoresWhenCurrentStateMissingEvenIfGenerationMatches();
    void AacpBatteryOverridesBleValues();
    void UnobservedBatteryComponentKeepsBleValue();
    void MatchingEarPairUpdatesBothPods();
    void SplitEarReadingKeepsBleAttribution();
    void DisconnectedSessionKeepsBatteryAndEarFallback();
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

void AacpStateMergeTests::AacpBatteryOverridesBleValues()
{
    auto state = MakeBaseState();
    state.pods.left.battery = Core::AirPods::Battery{50};
    state.pods.right.battery = Core::AirPods::Battery{50};
    state.caseBox.battery = Core::AirPods::Battery{50};

    Core::Aacp::SessionState sessionState;
    sessionState.connected = true;
    sessionState.handshakeComplete = true;
    sessionState.leftBattery = Core::Aacp::BatteryLevel{85, false};
    sessionState.rightBattery = Core::Aacp::BatteryLevel{68, true};
    sessionState.caseBattery = Core::Aacp::BatteryLevel{51, false};

    Core::AirPods::MergeAacpSessionState(state, sessionState, 7);

    QCOMPARE(state.pods.left.battery.Value(), 85U);
    QVERIFY(!state.pods.left.isCharging);
    QCOMPARE(state.pods.right.battery.Value(), 68U);
    QVERIFY(state.pods.right.isCharging);
    QCOMPARE(state.caseBox.battery.Value(), 51U);
    QVERIFY(state.aacpConnected);
}

void AacpStateMergeTests::UnobservedBatteryComponentKeepsBleValue()
{
    auto state = MakeBaseState();
    state.pods.left.battery = Core::AirPods::Battery{40};
    state.caseBox.battery = Core::AirPods::Battery{30};

    Core::Aacp::SessionState sessionState;
    sessionState.connected = true;
    sessionState.handshakeComplete = true;
    sessionState.leftBattery = Core::Aacp::BatteryLevel{90, false};

    Core::AirPods::MergeAacpSessionState(state, sessionState, 7);

    QCOMPARE(state.pods.left.battery.Value(), 90U);
    QCOMPARE(state.caseBox.battery.Value(), 30U);
    QVERIFY(!state.pods.right.battery.Available());
}

void AacpStateMergeTests::MatchingEarPairUpdatesBothPods()
{
    auto state = MakeBaseState();
    state.pods.left.isInEar = false;
    state.pods.right.isInEar = false;

    Core::Aacp::SessionState sessionState;
    sessionState.connected = true;
    sessionState.handshakeComplete = true;
    sessionState.earDetection = Core::Aap::EarDetection{
        Core::Aap::EarDetectionStatus::InEar, Core::Aap::EarDetectionStatus::InEar};

    Core::AirPods::MergeAacpSessionState(state, sessionState, 7);
    QVERIFY(state.pods.left.isInEar);
    QVERIFY(state.pods.right.isInEar);

    sessionState.earDetection = Core::Aap::EarDetection{
        Core::Aap::EarDetectionStatus::InCase, Core::Aap::EarDetectionStatus::InCase};

    Core::AirPods::MergeAacpSessionState(state, sessionState, 7);
    QVERIFY(!state.pods.left.isInEar);
    QVERIFY(!state.pods.right.isInEar);
}

void AacpStateMergeTests::SplitEarReadingKeepsBleAttribution()
{
    auto state = MakeBaseState();
    state.pods.left.isInEar = true;
    state.pods.right.isInEar = false;

    Core::Aacp::SessionState sessionState;
    sessionState.connected = true;
    sessionState.handshakeComplete = true;
    // The packet names the primary and the secondary bud, so a split reading cannot be attributed
    // to a physical pod without the BLE advertisement.
    sessionState.earDetection = Core::Aap::EarDetection{
        Core::Aap::EarDetectionStatus::InEar, Core::Aap::EarDetectionStatus::OutOfEar};

    Core::AirPods::MergeAacpSessionState(state, sessionState, 7);
    QVERIFY(state.pods.left.isInEar);
    QVERIFY(!state.pods.right.isInEar);
}

void AacpStateMergeTests::DisconnectedSessionKeepsBatteryAndEarFallback()
{
    auto state = MakeBaseState();
    state.pods.left.battery = Core::AirPods::Battery{44};
    state.pods.left.isInEar = true;
    state.listeningMode = Core::Aap::ListeningMode::NoiseCancellation;
    state.conversationalAwareness = true;

    Core::Aacp::SessionState sessionState;
    sessionState.connected = false;

    Core::AirPods::MergeAacpSessionState(state, sessionState, 7);

    QCOMPARE(state.pods.left.battery.Value(), 44U);
    QVERIFY(state.pods.left.isInEar);
    QVERIFY(!state.listeningMode.has_value());
    QVERIFY(!state.conversationalAwareness.has_value());
    QVERIFY(!state.aacpConnected);
}

QTEST_GUILESS_MAIN(AacpStateMergeTests)

#include "AacpStateMergeTests.moc"
