#include <chrono>
#include <future>
#include <memory>
#include <thread>

#include <QtTest>

#ifdef APD_OS_WIN
#    include "../Driver/bridge/apd_aacp_bridge.h"
#endif

#include "FakeAacpTransport.h"
#include "Source/Core/Aacp/AacpSession.h"

class AacpSessionTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void CompletesHandshakeInOrder();
    void RejectsOutOfOrderFeaturesAck();
    void RejectsControlBeforeHandshakeComplete();
    void DisconnectReturnsWhileReceivePending();
    void IgnoresStaleGenerationCallbacks();
    void RetriesHandshakeOnTimeout();
    void FailsWhenHandshakeSendFails();
    void DriverMissingMeansUnavailable();
};

void AacpSessionTests::CompletesHandshakeInOrder()
{
    auto transport = std::make_unique<FakeAacpTransport>();
  Core::Aacp::Session session{std::move(transport)};

    bool notified = false;
    session.SetOnStateChanged([&](const Core::Aacp::SessionState &state, uint64_t) {
        if (state.handshakeComplete) {
            notified = true;
        }
    });

    QVERIFY(session.Connect(0x1234));

    for (int i = 0; i < 200 && !session.GetState().handshakeComplete; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    QVERIFY(session.GetState().handshakeComplete);
    QVERIFY(notified);
    session.Disconnect();
}

void AacpSessionTests::RejectsOutOfOrderFeaturesAck()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    auto *transportPtr = transport.get();
    transportPtr->onSend = [transportPtr](const std::vector<uint8_t> &packet) {
        using namespace Core::Aap::Packets;
        if (StartsWith(packet, Connection::kHandshake)) {
            transportPtr->EnqueueResponse(
                std::vector<uint8_t>(Parse::kFeaturesAck.begin(), Parse::kFeaturesAck.end()));
        }
    };

    Core::Aacp::Session session{std::move(transport)};
    QVERIFY(session.Connect(0x1234));

    for (int i = 0; i < 100; ++i) {
        if (!session.GetState().connected) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    QVERIFY(!session.GetState().connected);
    QCOMPARE(
        session.GetState().failureReason, Core::Aacp::SessionFailureReason::HandshakeOutOfOrder);
    session.Disconnect();
}

void AacpSessionTests::RejectsControlBeforeHandshakeComplete()
{
    auto transport = std::make_unique<FakeAacpTransport>();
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
    Core::Aacp::Session session{std::move(transport)};
    QVERIFY(session.Connect(0x1234));

    auto disconnectFuture = std::async(std::launch::async, [&session]() { session.Disconnect(); });
    QVERIFY(disconnectFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
}

void AacpSessionTests::IgnoresStaleGenerationCallbacks()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    Core::Aacp::Session session{std::move(transport)};

    uint64_t lastGeneration = 0;
    int callbackCount = 0;
    session.SetOnStateChanged([&](const Core::Aacp::SessionState &, uint64_t generation) {
        lastGeneration = generation;
        ++callbackCount;
    });

    QVERIFY(session.Connect(0x1234));
    const auto firstGeneration = session.GetDeviceGeneration();
    session.Disconnect();
    QVERIFY(session.Connect(0x5678));
    QVERIFY(session.GetDeviceGeneration() > firstGeneration);
    QVERIFY(lastGeneration > 0);
    QVERIFY(callbackCount >= 2);
    session.Disconnect();
}

void AacpSessionTests::RetriesHandshakeOnTimeout()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->onSend = [](const std::vector<uint8_t> &) {};

    Core::Aacp::Session session{std::move(transport)};
    session.SetHandshakeDeadlineForTesting(std::chrono::milliseconds{50});
    QVERIFY(session.Connect(0x1234));

    std::this_thread::sleep_for(std::chrono::milliseconds{400});
    QVERIFY(!session.GetState().connected);
    QCOMPARE(session.GetState().failureReason, Core::Aacp::SessionFailureReason::HandshakeTimeout);
    session.Disconnect();
}

void AacpSessionTests::FailsWhenHandshakeSendFails()
{
    auto transport = std::make_unique<FakeAacpTransport>();
    transport->sendResult = false;

    Core::Aacp::Session session{std::move(transport)};
    QVERIFY(!session.Connect(0x1234));
    QCOMPARE(session.GetState().failureReason, Core::Aacp::SessionFailureReason::HandshakeSendFailed);
}

void AacpSessionTests::DriverMissingMeansUnavailable()
{
#ifdef APD_OS_WIN
    ApdAacp_SetLoopbackModeForTesting(false);
    QVERIFY(!ApdAacp_IsAvailable());
#else
    QSKIP("Windows-only bridge availability test");
#endif
}

QTEST_GUILESS_MAIN(AacpSessionTests)

#include "AacpSessionTests.moc"
