#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <thread>
#include <vector>

#include <QtTest>

#ifdef APD_OS_WIN
    #include "../Driver/bridge/apd_aacp_bridge.h"
    #include "../Driver/bridge/apd_aacp_bridge_test_support.h"
#endif

#include "BlockingFakeAacpTransport.h"
#include "FakeAacpTransport.h"
#include "Source/Core/Aacp/AacpSession.h"
#include "Source/Core/Aap/AapPackets.h"

class AacpSessionTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void CompletesHandshakeInOrder();
    void RejectsOutOfOrderFeaturesAck();
    void RejectsControlBeforeHandshakeComplete();
    void DisconnectReturnsWhileReceivePending();
    void HandshakeFailureBackoffRetriesCorrectPackets();
    void FailsWhenHandshakeSendFails();
    void ConnectFailureWithoutCallback();
    void ConnectFailureWithCallback();
    void DiscardsQueuedAckAcrossDisconnect();
    void PendingReceiveReturnsRemoteDisconnect();
    void InterfaceDiscoveryRequiresSingleDevice();
    void SerialConnectBWaitsForBlockedConnectA();
    void DisconnectWhileConnectBlocked();
    void ControlSendRejectedWhileConnectBlocked();
    void SendCompletesBeforeDisconnectReconnect();
    void ConnectReportsCallbackDisconnect();
    void NestedConnectCallbackDisconnectsOuterSession();
    void ReceiveThreadCallbackDisconnectDoesNotDeadlock();
    void CallbackDisconnectVsConcurrentConnectDoesNotDeadlock();
    void ReceiveThreadCallbackConnectIsRejected();
    void DiscardsStaleGenerationAckAfterReconnect();
    void BatteryNotificationUpdatesSessionState();
    void HeadsetBatteryUpdatesBothChannels();
    void EarDetectionNotificationUpdatesSessionState();
    void BatteryPacketWithoutUsableComponentDoesNotNotify();
};

namespace {

void WaitForHandshake(Core::Aacp::Session &session)
{
    for (int i = 0; i < 200 && !session.GetState().handshakeComplete; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

// Left 0x55 discharging, right 0x44 charging, case 0x33 discharging.
std::vector<uint8_t> MakeBatteryPacket()
{
    return {0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x03, 0x04, 0x01, 0x55, 0x02, 0x01,
            0x02, 0x01, 0x44, 0x01, 0x01, 0x08, 0x01, 0x33, 0x02, 0x01};
}

void AssertConnectFailedState(Core::Aacp::Session &session, FakeAacpTransport *transport)
{
    QVERIFY(!session.Connect(0x1234));
    const auto state = session.GetState();
    QCOMPARE(state.failureReason, Core::Aacp::SessionFailureReason::ConnectFailed);
    QVERIFY(!state.connected);
    QCOMPARE(transport->SentPacketCount(), 0U);
    QVERIFY(!transport->IsConnected());
}

} // namespace

void AacpSessionTests::CompletesHandshakeInOrder()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->autoRespond = true;
    Core::Aacp::Session session{std::move(transport)};

    std::atomic<bool> notified{false};
    session.SetOnStateChanged([&](const Core::Aacp::SessionState &state, uint64_t) {
        if (state.handshakeComplete) {
            notified.store(true);
        }
    });

    QVERIFY(session.Connect(0x1234));

    for (int i = 0; i < 200 && !session.GetState().handshakeComplete; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    QVERIFY(session.GetState().handshakeComplete);
    QVERIFY(notified.load());
    session.Disconnect();
}

void AacpSessionTests::RejectsOutOfOrderFeaturesAck()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    auto *transportPtr = transport.get();
    transportPtr->autoRespond = false;
    transportPtr->onSend = [transportPtr](const std::vector<uint8_t> &packet) {
        using namespace Core::Aap::Packets;
        if (StartsWith(packet, Connection::kHandshake)) {
            transportPtr->EnqueueResponse(
                std::vector<uint8_t>(Parse::kFeaturesAck.begin(), Parse::kFeaturesAck.end()));
        }
    };

    Core::Aacp::Session session{std::move(transport)};
    QVERIFY(session.Connect(0x1234));

    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 2000) {
        if (!session.GetState().connected) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    QVERIFY2(!session.GetState().connected, "session should fail quickly on out-of-order ACK");
    QCOMPARE(
        session.GetState().failureReason, Core::Aacp::SessionFailureReason::HandshakeOutOfOrder);
    session.Disconnect();
}

void AacpSessionTests::RejectsControlBeforeHandshakeComplete()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->autoRespond = false;
    transport->onSend = [](const std::vector<uint8_t> &) {};

    Core::Aacp::Session session{std::move(transport)};
    QVERIFY(session.Connect(0x1234));
    QVERIFY(!session.GetState().handshakeComplete);
    QVERIFY(!session.SetListeningMode(Core::Aap::ListeningMode::Transparency));
    session.Disconnect();
}

void AacpSessionTests::DisconnectReturnsWhileReceivePending()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->autoRespond = false;
    Core::Aacp::Session session{std::move(transport)};
    QVERIFY(session.Connect(0x1234));

    auto disconnectFuture = std::async(std::launch::async, [&session]() { session.Disconnect(); });
    QVERIFY(disconnectFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
}

void AacpSessionTests::HandshakeFailureBackoffRetriesCorrectPackets()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->autoRespond = false;
    transport->onSend = [](const std::vector<uint8_t> &) {};
    const auto *transportPtr = transport.get();

    Core::Aacp::Session session{std::move(transport)};
    session.SetHandshakeDeadlineForTesting(std::chrono::milliseconds{30});
    QVERIFY(session.Connect(0x1234));

    std::this_thread::sleep_for(std::chrono::seconds{5});
    QVERIFY(!session.GetState().connected);
    QCOMPARE(session.GetState().failureReason, Core::Aacp::SessionFailureReason::HandshakeTimeout);
    QCOMPARE(transportPtr->SentPacketCount(), 4U);
    session.Disconnect();
}

void AacpSessionTests::FailsWhenHandshakeSendFails()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->autoRespond = false;
    transport->sendResult = false;

    Core::Aacp::Session session{std::move(transport)};
    QVERIFY(!session.Connect(0x1234));
    QCOMPARE(
        session.GetState().failureReason, Core::Aacp::SessionFailureReason::HandshakeSendFailed);
}

void AacpSessionTests::ConnectFailureWithoutCallback()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->connectResult = false;
    auto *transportPtr = transport.get();
    Core::Aacp::Session session{std::move(transport)};
    AssertConnectFailedState(session, transportPtr);
}

void AacpSessionTests::ConnectFailureWithCallback()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->connectResult = false;
    auto *transportPtr = transport.get();
    Core::Aacp::Session session{std::move(transport)};

    std::atomic<int> callbackCount{0};
    session.SetOnStateChanged([&](const Core::Aacp::SessionState &state, uint64_t) {
        ++callbackCount;
        QVERIFY(!state.connected);
    });

    QVERIFY(!session.Connect(0x1234));
    QCOMPARE(session.GetState().failureReason, Core::Aacp::SessionFailureReason::ConnectFailed);
    QVERIFY(!session.GetState().connected);
    QCOMPARE(transportPtr->SentPacketCount(), 0U);
    QVERIFY(!transportPtr->IsConnected());
    QCOMPARE(callbackCount.load(), 1);
}

void AacpSessionTests::DiscardsQueuedAckAcrossDisconnect()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->autoRespond = false;
    auto *transportPtr = transport.get();
    Core::Aacp::Session session{std::move(transport)};

    QVERIFY(session.Connect(0x1234));
    transportPtr->EnqueueResponse(std::vector<uint8_t>(
        Core::Aap::Packets::Parse::kHandshakeAck.begin(),
        Core::Aap::Packets::Parse::kHandshakeAck.end()));
    session.Disconnect();

    transportPtr->autoRespond = true;
    QVERIFY(session.Connect(0x5678));
    for (int i = 0; i < 200 && !session.GetState().handshakeComplete; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    QVERIFY(session.GetState().handshakeComplete);
    session.Disconnect();
}

void AacpSessionTests::PendingReceiveReturnsRemoteDisconnect()
{
    FakeAacpTransport transport;
    QVERIFY(transport.Connect(0x1234));

    auto receiveFuture = std::async(std::launch::async, [&transport]() {
        std::vector<uint8_t> buffer(16, 0);
        return transport.Receive(buffer, 1000);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    transport.SimulateRemoteDisconnect();
    QVERIFY(receiveFuture.wait_for(std::chrono::seconds(1)) == std::future_status::ready);
    QCOMPARE(receiveFuture.get(), Core::Aacp::ReceiveResult::RemoteDisconnect);
}

void AacpSessionTests::InterfaceDiscoveryRequiresSingleDevice()
{
#ifdef APD_OS_WIN
    ApdAacp_ResetBridgeTestStateForTesting();
    ApdAacp_SetLoopbackModeForTesting(false);
    ApdAacp_ClearInterfacePathsForTesting();
    QVERIFY(!ApdAacp_IsAvailable());

    const wchar_t *manyPaths[] = {L"\\\\.\\ApdAacp0", L"\\\\.\\ApdAacp1"};
    ApdAacp_SetInterfacePathsForTesting(manyPaths, 2);
    QVERIFY(!ApdAacp_IsAvailable());

    ApdAacp_ClearInterfacePathsForTesting();
    ApdAacp_ResetBridgeTestStateForTesting();
#else
    QSKIP("Windows-only bridge availability test");
#endif
}

void AacpSessionTests::SerialConnectBWaitsForBlockedConnectA()
{
    auto transport = std::make_unique<BlockingFakeAacpTransport>();
    auto *transportPtr = transport.get();
    transportPtr->CloseConnectGate();

    Core::Aacp::Session session{std::move(transport)};

    std::promise<void> connectBlocked;
    transportPtr->onConnectBlocked = [&connectBlocked]() { connectBlocked.set_value(); };

    auto connectAFuture =
        std::async(std::launch::async, [&session]() { return session.Connect(0x1111); });
    QVERIFY2(
        connectBlocked.get_future().wait_for(std::chrono::seconds(2)) == std::future_status::ready,
        "Connect A must reach transport gate");

    std::atomic<bool> connectBEnteredTransport{false};
    auto connectBFuture =
        std::async(std::launch::async, [&session, transportPtr, &connectBEnteredTransport]() {
            transportPtr->onConnectBlocked = [&connectBEnteredTransport]() {
                connectBEnteredTransport.store(true);
            };
            return session.Connect(0x2222);
        });

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    QVERIFY2(!connectBEnteredTransport.load(), "Connect B must wait for Connect A lifecycle");
    QCOMPARE(transportPtr->ConnectAttempts(), 1);

    transportPtr->OpenConnectGate();
    QVERIFY(connectAFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    QVERIFY(connectAFuture.get());

    QVERIFY(connectBFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    QVERIFY(connectBFuture.get());
    QCOMPARE(transportPtr->ConnectAttempts(), 2);
    QCOMPARE(transportPtr->MaxConcurrentTransportCalls(), 1);
    session.Disconnect();
}

void AacpSessionTests::DisconnectWhileConnectBlocked()
{
    auto transport = std::make_unique<BlockingFakeAacpTransport>();
    auto *transportPtr = transport.get();
    transportPtr->CloseConnectGate();

    Core::Aacp::Session session{std::move(transport)};

    std::promise<void> connectBlocked;
    transportPtr->onConnectBlocked = [&connectBlocked]() { connectBlocked.set_value(); };

    auto connectFuture =
        std::async(std::launch::async, [&session]() { return session.Connect(0x1111); });
    QVERIFY2(
        connectBlocked.get_future().wait_for(std::chrono::seconds(2)) == std::future_status::ready,
        "Connect must reach transport gate");

    auto disconnectFuture = std::async(std::launch::async, [&session]() { session.Disconnect(); });

    transportPtr->OpenConnectGate();
    QVERIFY(connectFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    QVERIFY(connectFuture.get());
    QVERIFY(disconnectFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    QVERIFY(!session.GetState().connected);
    QCOMPARE(transportPtr->MaxConcurrentTransportCalls(), 1);
}

void AacpSessionTests::ControlSendRejectedWhileConnectBlocked()
{
    auto transport = std::make_unique<BlockingFakeAacpTransport>();
    auto *transportPtr = transport.get();
    transportPtr->autoRespond = true;
    transportPtr->blockedConnectAddress = 0x2222;
    transportPtr->CloseConnectGate();

    Core::Aacp::Session session{std::move(transport)};
    QVERIFY(session.Connect(0x1111));
    for (int i = 0; i < 200 && !session.GetState().handshakeComplete; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    QVERIFY(session.GetState().handshakeComplete);
    transportPtr->ClearSentPackets();

    std::promise<void> connectBlocked;
    transportPtr->onConnectBlocked = [&connectBlocked]() { connectBlocked.set_value(); };
    auto connectFuture =
        std::async(std::launch::async, [&session]() { return session.Connect(0x2222); });
    const bool connectReachedGate =
        connectBlocked.get_future().wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    if (!connectReachedGate) {
        transportPtr->OpenConnectGate();
        connectFuture.wait();
    }
    QVERIFY2(connectReachedGate, "Connect B must reach the transport gate");

    QVERIFY(!session.SetListeningMode(Core::Aap::ListeningMode::Transparency));
    QCOMPARE(transportPtr->SentPacketCount(), 0U);

    transportPtr->OpenConnectGate();
    QVERIFY(connectFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    QVERIFY(connectFuture.get());
    session.Disconnect();
}

void AacpSessionTests::SendCompletesBeforeDisconnectReconnect()
{
    auto transport = std::make_unique<BlockingFakeAacpTransport>();
    auto *transportPtr = transport.get();
    transportPtr->autoRespond = true;
    transportPtr->blockedConnectAddress = 0xFFFF;

    Core::Aacp::Session session{std::move(transport)};
    QVERIFY(session.Connect(0x1111));
    for (int i = 0; i < 200 && !session.GetState().handshakeComplete; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    QVERIFY(session.GetState().handshakeComplete);

    transportPtr->BlockNextSend();
    auto sendFuture = std::async(std::launch::async, [&session]() {
        return session.SetListeningMode(Core::Aap::ListeningMode::Transparency);
    });
    const bool sendReachedGate = transportPtr->WaitForBlockedSend(std::chrono::seconds(2));
    if (!sendReachedGate) {
        transportPtr->ReleaseBlockedSend();
        sendFuture.wait();
    }
    QVERIFY2(sendReachedGate, "control send did not reach the transport gate");

    auto reconnectFuture =
        std::async(std::launch::async, [&session]() { return session.Connect(0x2222); });
    const bool reconnectWaitedForSend =
        reconnectFuture.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout;

    transportPtr->ReleaseBlockedSend();
    QVERIFY2(reconnectWaitedForSend, "reconnect crossed a control send already in progress");
    QVERIFY(sendFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    QVERIFY(sendFuture.get());
    QVERIFY(reconnectFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    QVERIFY(reconnectFuture.get());
    QCOMPARE(transportPtr->BlockedSendAddress(), static_cast<uint64_t>(0x1111));
    QCOMPARE(transportPtr->MaxConcurrentTransportCalls(), 1);
    session.Disconnect();
}

void AacpSessionTests::ConnectReportsCallbackDisconnect()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->autoRespond = false;

    Core::Aacp::Session session{std::move(transport)};
    std::atomic<bool> disconnectReturned{false};
    session.SetOnStateChanged([&](const Core::Aacp::SessionState &state, uint64_t) {
        if (!state.connected || disconnectReturned.load()) {
            return;
        }
        session.Disconnect();
        disconnectReturned.store(true);
    });

    QVERIFY(!session.Connect(0x1234));
    QVERIFY(disconnectReturned.load());
    QVERIFY(!session.GetState().connected);
}

void AacpSessionTests::NestedConnectCallbackDisconnectsOuterSession()
{
    auto transportA = std::make_unique<FakeAacpTransport>();
    transportA->autoRespond = false;
    auto transportB = std::make_unique<FakeAacpTransport>();
    transportB->autoRespond = false;

    Core::Aacp::Session sessionA{std::move(transportA)};
    Core::Aacp::Session sessionB{std::move(transportB)};
    bool nestedConnectReturned = false;
    bool nestedConnectResult = false;
    bool nestedDisconnectCalled = false;

    sessionB.SetOnStateChanged([&](const Core::Aacp::SessionState &state, uint64_t) {
        if (!state.connected || nestedDisconnectCalled) {
            return;
        }
        nestedDisconnectCalled = true;
        sessionA.Disconnect();
    });
    sessionA.SetOnStateChanged([&](const Core::Aacp::SessionState &state, uint64_t) {
        if (!state.connected || nestedConnectReturned) {
            return;
        }
        nestedConnectResult = sessionB.Connect(0x5678);
        nestedConnectReturned = true;
    });

    const bool outerConnectResult = sessionA.Connect(0x1234);

    QVERIFY(nestedConnectReturned);
    QVERIFY(nestedConnectResult);
    QVERIFY(nestedDisconnectCalled);
    QVERIFY(!outerConnectResult);
    QVERIFY(!sessionA.GetState().connected);
    QVERIFY(sessionB.GetState().connected);
    sessionB.Disconnect();
}

void AacpSessionTests::ReceiveThreadCallbackDisconnectDoesNotDeadlock()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    auto *transportPtr = transport.get();
    transportPtr->autoRespond = true;

    Core::Aacp::Session session{std::move(transport)};
    std::atomic<bool> callbackFired{false};
    std::atomic<bool> disconnectCalled{false};

    session.SetOnStateChanged([&](const Core::Aacp::SessionState &state, uint64_t) {
        if (!state.handshakeComplete || callbackFired.exchange(true)) {
            return;
        }
        disconnectCalled.store(true);
        session.Disconnect();
    });

    QVERIFY(session.Connect(0x1234));
    for (int i = 0; i < 200 && !disconnectCalled.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    QVERIFY(disconnectCalled.load());
    QVERIFY(!session.GetState().connected);
}

void AacpSessionTests::CallbackDisconnectVsConcurrentConnectDoesNotDeadlock()
{
    auto transport = std::make_unique<BlockingFakeAacpTransport>();
    auto *transportPtr = transport.get();
    transportPtr->autoRespond = true;
    transportPtr->blockedConnectAddress = 0xFFFF;

    Core::Aacp::Session session{std::move(transport)};
    std::promise<void> callbackEntered;
    std::promise<void> callbackRelease;
    auto callbackReleaseFuture = callbackRelease.get_future().share();
    std::atomic<bool> callbackFired{false};
    std::atomic<bool> disconnectReturned{false};

    session.SetOnStateChanged([&](const Core::Aacp::SessionState &state, uint64_t) {
        if (!state.handshakeComplete || callbackFired.exchange(true)) {
            return;
        }
        callbackEntered.set_value();
        callbackReleaseFuture.wait();
        session.Disconnect();
        disconnectReturned.store(true);
    });

    QVERIFY(session.Connect(0x1111));
    const bool callbackStarted =
        callbackEntered.get_future().wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    if (!callbackStarted) {
        callbackRelease.set_value();
    }
    QVERIFY2(callbackStarted, "receive-thread callback did not start");
    const int cancelCountBeforeReconnect = transportPtr->CancelReceiveAttempts();

    auto reconnectFuture =
        std::async(std::launch::async, [&session]() { return session.Connect(0x2222); });
    for (int i = 0; i < 500 && transportPtr->CancelReceiveAttempts() == cancelCountBeforeReconnect;
         ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const bool reconnectStarted =
        transportPtr->CancelReceiveAttempts() > cancelCountBeforeReconnect;
    callbackRelease.set_value();

    QVERIFY2(reconnectStarted, "concurrent Connect did not begin stopping the receive thread");
    QVERIFY2(
        reconnectFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready,
        "Connect joined a callback that was waiting for the lifecycle mutex");
    QVERIFY(!reconnectFuture.get());
    QVERIFY(disconnectReturned.load());
    QVERIFY(!session.GetState().connected);
}

void AacpSessionTests::ReceiveThreadCallbackConnectIsRejected()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->autoRespond = true;

    Core::Aacp::Session session{std::move(transport)};
    std::atomic<bool> callbackFired{false};
    std::atomic<bool> connectReturned{false};
    std::atomic<bool> connectResult{true};

    session.SetOnStateChanged([&](const Core::Aacp::SessionState &state, uint64_t) {
        if (!state.handshakeComplete || callbackFired.exchange(true)) {
            return;
        }
        connectResult.store(session.Connect(0x5678));
        connectReturned.store(true);
    });

    QVERIFY(session.Connect(0x1234));
    for (int i = 0; i < 200 && !connectReturned.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    QVERIFY(connectReturned.load());
    QVERIFY(!connectResult.load());
    QVERIFY(session.GetState().connected);
    session.Disconnect();
}

void AacpSessionTests::DiscardsStaleGenerationAckAfterReconnect()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    auto *transportPtr = transport.get();
    transportPtr->autoRespond = false;

    Core::Aacp::Session session{std::move(transport)};
    QVERIFY(session.Connect(0x1234));
    session.Disconnect();

    transportPtr->onSend = [transportPtr](const std::vector<uint8_t> &packet) {
        using namespace Core::Aap::Packets;
        if (StartsWith(packet, Connection::kHandshake)) {
            transportPtr->EnqueueResponseForGeneration(
                1, std::vector<uint8_t>(Parse::kHandshakeAck.begin(), Parse::kHandshakeAck.end()));
        }
    };

    QVERIFY(session.Connect(0x5678));
    for (int i = 0; i < 50 && !session.GetState().handshakeComplete; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    QVERIFY(!session.GetState().handshakeComplete);

    transportPtr->EnqueueResponse(std::vector<uint8_t>(
        Core::Aap::Packets::Parse::kHandshakeAck.begin(),
        Core::Aap::Packets::Parse::kHandshakeAck.end()));
    transportPtr->EnqueueResponse(std::vector<uint8_t>(
        Core::Aap::Packets::Parse::kFeaturesAck.begin(),
        Core::Aap::Packets::Parse::kFeaturesAck.end()));

    for (int i = 0; i < 200 && !session.GetState().handshakeComplete; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    QVERIFY(session.GetState().handshakeComplete);
    session.Disconnect();
}

void AacpSessionTests::BatteryNotificationUpdatesSessionState()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->autoRespond = true;
    auto *transportPtr = transport.get();
    Core::Aacp::Session session{std::move(transport)};

    std::atomic<bool> sawBattery{false};
    session.SetOnStateChanged([&](const Core::Aacp::SessionState &state, uint64_t) {
        if (state.leftBattery.has_value()) {
            sawBattery.store(true);
        }
    });

    QVERIFY(session.Connect(0x1234));
    WaitForHandshake(session);
    QVERIFY(session.GetState().handshakeComplete);

    transportPtr->EnqueueResponse(MakeBatteryPacket());
    for (int i = 0; i < 200 && !session.GetState().leftBattery.has_value(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    const auto state = session.GetState();
    QVERIFY(state.leftBattery.has_value());
    QCOMPARE(state.leftBattery->level, static_cast<uint8_t>(0x55));
    QVERIFY(!state.leftBattery->charging);
    QVERIFY(state.rightBattery.has_value());
    QCOMPARE(state.rightBattery->level, static_cast<uint8_t>(0x44));
    QVERIFY(state.rightBattery->charging);
    QVERIFY(state.caseBattery.has_value());
    QCOMPARE(state.caseBattery->level, static_cast<uint8_t>(0x33));
    QVERIFY(sawBattery.load());

    session.Disconnect();
}

void AacpSessionTests::HeadsetBatteryUpdatesBothChannels()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->autoRespond = true;
    auto *transportPtr = transport.get();
    Core::Aacp::Session session{std::move(transport)};

    QVERIFY(session.Connect(0x1234));
    WaitForHandshake(session);
    QVERIFY(session.GetState().handshakeComplete);

    // Headset 100%, charging. Single-body models expose one component for both GUI channels.
    transportPtr->EnqueueResponse(
        {0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x01, 0x01, 0x01, 0x64, 0x01, 0x01});
    for (int i = 0; i < 200 && !session.GetState().leftBattery.has_value(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    const auto state = session.GetState();
    QVERIFY(state.leftBattery.has_value());
    QVERIFY(state.rightBattery.has_value());
    QCOMPARE(state.leftBattery->level, static_cast<uint8_t>(100));
    QCOMPARE(state.rightBattery->level, static_cast<uint8_t>(100));
    QVERIFY(state.leftBattery->charging);
    QVERIFY(state.rightBattery->charging);
    QVERIFY(!state.caseBattery.has_value());

    session.Disconnect();
}

void AacpSessionTests::EarDetectionNotificationUpdatesSessionState()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->autoRespond = true;
    auto *transportPtr = transport.get();
    Core::Aacp::Session session{std::move(transport)};

    std::atomic<bool> sawEarDetection{false};
    session.SetOnStateChanged([&](const Core::Aacp::SessionState &state, uint64_t) {
        if (state.earDetection.has_value()) {
            sawEarDetection.store(true);
        }
    });

    QVERIFY(session.Connect(0x1234));
    WaitForHandshake(session);
    QVERIFY(session.GetState().handshakeComplete);

    transportPtr->EnqueueResponse({0x04, 0x00, 0x04, 0x00, 0x06, 0x00, 0x00, 0x00});
    for (int i = 0; i < 200 && !session.GetState().earDetection.has_value(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    const auto state = session.GetState();
    QVERIFY(state.earDetection.has_value());
    QCOMPARE(state.earDetection->primary, Core::Aap::EarDetectionStatus::InEar);
    QCOMPARE(state.earDetection->secondary, Core::Aap::EarDetectionStatus::InEar);
    QVERIFY(sawEarDetection.load());

    session.Disconnect();
}

void AacpSessionTests::BatteryPacketWithoutUsableComponentDoesNotNotify()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->autoRespond = true;
    auto *transportPtr = transport.get();
    Core::Aacp::Session session{std::move(transport)};

    std::atomic<int> callbackCount{0};
    session.SetOnStateChanged(
        [&](const Core::Aacp::SessionState &, uint64_t) { callbackCount.fetch_add(1); });

    QVERIFY(session.Connect(0x1234));
    WaitForHandshake(session);
    QVERIFY(session.GetState().handshakeComplete);

    const int baseline = callbackCount.load();

    // Every component reports Disconnected, so the parser yields an empty battery list and the
    // session has nothing to apply.
    transportPtr->EnqueueResponse(
        {0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x01, 0x04, 0x01, 0x55, 0x04, 0x01});
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    QCOMPARE(callbackCount.load(), baseline);
    QVERIFY(!session.GetState().leftBattery.has_value());

    session.Disconnect();
}

QTEST_GUILESS_MAIN(AacpSessionTests)

#include "AacpSessionTests.moc"
