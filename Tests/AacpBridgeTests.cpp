#include <chrono>
#include <future>
#include <thread>
#include <vector>

#include <QtTest>

#ifdef APD_OS_WIN
#    include "../Driver/bridge/apd_aacp_bridge.h"
#endif

class AacpBridgeTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void LoopbackImmediateReceive();
    void LoopbackTimeoutWhenEmpty();
    void LoopbackCancelReceive();
    void DisconnectWhileReceivePending();
    void DelayedLoopbackReceiveAfterTimeout();
};

void AacpBridgeTests::LoopbackImmediateReceive()
{
#ifdef APD_OS_WIN
    ApdAacp_SetLoopbackModeForTesting(true);
    ApdAacp_SetLoopbackReceiveDelayForTesting(0);
    QVERIFY(ApdAacp_Connect(0x1234));

  const std::vector<uint8_t> payload = {0x01, 0x02, 0x03};
    QVERIFY(ApdAacp_Send(payload.data(), payload.size()));

    std::vector<uint8_t> buffer(16, 0);
    std::size_t length = buffer.size();
    QCOMPARE(ApdAacp_Receive(buffer.data(), &length, 100), 3);
    QCOMPARE(length, 3U);

    ApdAacp_Disconnect();
    ApdAacp_SetLoopbackModeForTesting(false);
#else
    QSKIP("Windows-only bridge test");
#endif
}

void AacpBridgeTests::LoopbackTimeoutWhenEmpty()
{
#ifdef APD_OS_WIN
    ApdAacp_SetLoopbackModeForTesting(true);
    ApdAacp_SetLoopbackReceiveDelayForTesting(0);
    QVERIFY(ApdAacp_Connect(0x1234));

    std::vector<uint8_t> buffer(16, 0);
    std::size_t length = buffer.size();
    QCOMPARE(ApdAacp_Receive(buffer.data(), &length, 20), 0);

    ApdAacp_Disconnect();
    ApdAacp_SetLoopbackModeForTesting(false);
#else
    QSKIP("Windows-only bridge test");
#endif
}

void AacpBridgeTests::LoopbackCancelReceive()
{
#ifdef APD_OS_WIN
    ApdAacp_SetLoopbackModeForTesting(true);
    ApdAacp_SetLoopbackReceiveDelayForTesting(500);
    QVERIFY(ApdAacp_Connect(0x1234));

    auto receiveFuture = std::async(std::launch::async, []() {
        std::vector<uint8_t> buffer(16, 0);
        std::size_t length = buffer.size();
        return ApdAacp_Receive(buffer.data(), &length, 1000);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    ApdAacp_CancelReceive();
    ApdAacp_Disconnect();
    QVERIFY(receiveFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);

    ApdAacp_SetLoopbackModeForTesting(false);
#else
    QSKIP("Windows-only bridge test");
#endif
}

void AacpBridgeTests::DisconnectWhileReceivePending()
{
#ifdef APD_OS_WIN
    ApdAacp_SetLoopbackModeForTesting(true);
    ApdAacp_SetLoopbackReceiveDelayForTesting(500);
    QVERIFY(ApdAacp_Connect(0x1234));

    auto receiveFuture = std::async(std::launch::async, []() {
        std::vector<uint8_t> buffer(16, 0);
        std::size_t length = buffer.size();
        return ApdAacp_Receive(buffer.data(), &length, 2000);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    ApdAacp_Disconnect();
    QVERIFY(receiveFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);

    ApdAacp_SetLoopbackModeForTesting(false);
#else
    QSKIP("Windows-only bridge test");
#endif
}

void AacpBridgeTests::DelayedLoopbackReceiveAfterTimeout()
{
#ifdef APD_OS_WIN
    ApdAacp_SetLoopbackModeForTesting(true);
    ApdAacp_SetLoopbackReceiveDelayForTesting(0);
    QVERIFY(ApdAacp_Connect(0x1234));

    std::vector<uint8_t> buffer(16, 0);
    std::size_t length = buffer.size();
    QCOMPARE(ApdAacp_Receive(buffer.data(), &length, 20), 0);

    const std::vector<uint8_t> payload = {0x0A, 0x0B};
    QVERIFY(ApdAacp_Send(payload.data(), payload.size()));

    length = buffer.size();
    QCOMPARE(ApdAacp_Receive(buffer.data(), &length, 100), 2);

    ApdAacp_Disconnect();
    ApdAacp_SetLoopbackModeForTesting(false);
#else
    QSKIP("Windows-only bridge test");
#endif
}

QTEST_GUILESS_MAIN(AacpBridgeTests)

#include "AacpBridgeTests.moc"
