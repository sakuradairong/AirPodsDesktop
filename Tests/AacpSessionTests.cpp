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
#    include "../Driver/bridge/apd_aacp_bridge.h"
#    include "../Driver/bridge/apd_aacp_bridge_test_support.h"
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
    void SerialConnectBwaitsForBlockedConnectA();
    void DisconnectWhileConnectBlocked();
    void ReceiveThreadCallbackDisconnectDoesNotDeadlock();
    void DiscardsStaleGenerationAckAfterReconnect();
};

namespace {

void WaitUntil(const std::function<bool()> &predicate, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

bool WaitUntilChecked(
    const std::function<bool()> &predicate, std::chrono::milliseconds timeout, const char *message)
{
    WaitUntil(predicate, timeout);
    return QTest::qVerify(predicate(), message, "", __FILE__, __LINE__);
}

void AssertConnectFailedState(
    Core::Aacp::Session &session, FakeAacpTransport *transport, bool expectCallback)
{
    QVERIFY(!session.Connect(0x1234));
    const auto state = session.GetState();
    QCOMPARE(state.failureReason, Core::Aacp::SessionFailureReason::ConnectFailed);
    QVERIFY(!state.connected);
    QCOMPARE(transport->SentPacketCount(), 0U);
    QVERIFY(!transport->IsConnected());
    Q_UNUSED(expectCallback);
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
    QCOMPARE(session.GetState().failureReason, Core::Aacp::SessionFailureReason::HandshakeSendFailed);
}

void AacpSessionTests::ConnectFailureWithoutCallback()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->connectResult = false;
    auto *transportPtr = transport.get();
    Core::Aacp::Session session{std::move(transport)};
    AssertConnectFailedState(session, transportPtr, false);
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

void AacpSessionTests::SerialConnectBwaitsForBlockedConnectA()
{
    auto transport = std::make_unique<BlockingFakeAacpTransport>();
    auto *transportPtr = transport.get();
    transportPtr->CloseConnectGate();

    Core::Aacp::Session session{std::move(transport)};

    std::promise<void> connectBlocked;
    transportPtr->onConnectBlocked = [&connectBlocked]() { connectBlocked.set_value(); };

    auto connectAFuture = std::async(std::launch::async, [&session]() {
        return session.Connect(0x1111);
    });
    QVERIFY2(
        connectBlocked.get_future().wait_for(std::chrono::seconds(2)) == std::future_status::ready,
        "Connect A must reach transport gate");

    std::atomic<bool> connectBEnteredTransport{false};
    auto connectBFuture = std::async(std::launch::async, [&session, transportPtr, &connectBEnteredTransport]() {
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

    auto connectFuture = std::async(std::launch::async, [&session]() {
        return session.Connect(0x1111);
    });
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

void AacpSessionTests::CallbackDisconnectDoesNotDeadlock()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->connectResult = false;
    Core::Aacp::Session session{std::move(transport)};

    std::atomic<bool> callbackEntered{false};
    session.SetOnStateChanged([&](const Core::Aacp::SessionState &, uint64_t) {
        callbackEntered.store(true);
        session.Disconnect();
    });

    QVERIFY(!session.Connect(0x1234));
    QVERIFY(callbackEntered.load());
    QVERIFY(!session.GetState().connected);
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
                1,
                std::vector<uint8_t>(Parse::kHandshakeAck.begin(), Parse::kHandshakeAck.end()));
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

QTEST_GUILESS_MAIN(AacpSessionTests)

#include "AacpSessionTests.moc"
