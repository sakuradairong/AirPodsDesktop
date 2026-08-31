#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <thread>
#include <vector>

#include <QtTest>
#include <QSignalSpy>

#ifdef APD_OS_WIN
#    include "../Driver/bridge/apd_aacp_bridge.h"
#endif

#include "FakeAacpTransport.h"
#include "Source/Core/Aacp/AacpSession.h"
#include "Source/Core/AirPods.h"

class AacpSessionTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void CompletesHandshakeInOrder();
    void RejectsOutOfOrderFeaturesAck();
    void RejectsControlBeforeHandshakeComplete();
    void DisconnectReturnsWhileReceivePending();
    void ManagerIgnoresStaleGenerationCallbacks();
    void HandshakeFailureBackoffRetriesCorrectPackets();
    void FailsWhenHandshakeSendFails();
    void InterfaceDiscoveryRequiresSingleDevice();
};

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

void AacpSessionTests::ManagerIgnoresStaleGenerationCallbacks()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->autoRespond = true;
    Core::Aacp::Session session{std::move(transport)};

    QVERIFY(session.Connect(0x1234));
    for (int i = 0; i < 200 && !session.GetState().handshakeComplete; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    QVERIFY(session.GetState().handshakeComplete);
    const auto staleGeneration = session.GetState().deviceGeneration;
    session.Disconnect();

    QVERIFY(session.Connect(0x5678));
    for (int i = 0; i < 200 && !session.GetState().handshakeComplete; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const auto activeGeneration = session.GetState().deviceGeneration;
    QVERIFY(activeGeneration != staleGeneration);
    session.Disconnect();

    Core::AirPods::Manager manager;
    manager.SetActiveAacpGenerationForTesting(activeGeneration);
    QSignalSpy stateSpy(&manager, &Core::AirPods::Manager::StateUpdated);

    Core::Aacp::SessionState staleState;
    staleState.connected = true;
    staleState.handshakeComplete = true;
    staleState.deviceGeneration = staleGeneration;
    staleState.listeningMode = Core::Aap::ListeningMode::Adaptive;

    manager.DeliverAacpStateForTesting(staleState, staleGeneration);
    QVERIFY(stateSpy.isEmpty());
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

void AacpSessionTests::InterfaceDiscoveryRequiresSingleDevice()
{
#ifdef APD_OS_WIN
    ApdAacp_SetLoopbackModeForTesting(false);
    ApdAacp_SetInterfacePathsForTesting(nullptr, 0);
    QVERIFY(!ApdAacp_IsAvailable());

    const wchar_t *manyPaths[] = {L"\\\\.\\ApdAacp0", L"\\\\.\\ApdAacp1"};
    ApdAacp_SetInterfacePathsForTesting(manyPaths, 2);
    QVERIFY(!ApdAacp_IsAvailable());

    ApdAacp_SetInterfacePathsForTesting(nullptr, 0);
#else
    QSKIP("Windows-only bridge availability test");
#endif
}

QTEST_GUILESS_MAIN(AacpSessionTests)

#include "AacpSessionTests.moc"
