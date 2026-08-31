#include <chrono>
#include <future>
#include <thread>
#include <vector>

#include <QtTest>

#include "../Driver/bridge/apd_aacp_bridge.h"
#include "../Driver/bridge/apd_aacp_bridge_test_support.h"

class BridgeTestStateGuard
{
public:
    BridgeTestStateGuard()
    {
        ApdAacp_ResetBridgeTestStateForTesting();
    }

    ~BridgeTestStateGuard()
    {
        ApdAacp_Disconnect();
        ApdAacp_ResetBridgeTestStateForTesting();
    }
};

class AacpBridgeTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void LoopbackImmediateReceive();
    void LoopbackTimeoutWhenEmpty();
    void LoopbackCancelReceive();
    void DisconnectWhileReceivePending();
    void DelayedLoopbackReceiveAfterTimeout();
    void LoopbackTimeoutHonorsConfiguredDelay();
    void CancelThenReconnectDoesNotInheritCancel();
};

void AacpBridgeTests::LoopbackImmediateReceive()
{
    BridgeTestStateGuard guard;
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
}

void AacpBridgeTests::LoopbackTimeoutWhenEmpty()
{
    BridgeTestStateGuard guard;
    ApdAacp_SetLoopbackModeForTesting(true);
    ApdAacp_SetLoopbackReceiveDelayForTesting(0);
    QVERIFY(ApdAacp_Connect(0x1234));

    const auto start = std::chrono::steady_clock::now();
    std::vector<uint8_t> buffer(16, 0);
    std::size_t length = buffer.size();
    QCOMPARE(ApdAacp_Receive(buffer.data(), &length, 20), 0);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    QVERIFY(elapsed.count() < 80);

    ApdAacp_Disconnect();
}

void AacpBridgeTests::LoopbackCancelReceive()
{
    BridgeTestStateGuard guard;
    ApdAacp_SetLoopbackModeForTesting(true);
    ApdAacp_SetLoopbackReceiveDelayForTesting(500);
    QVERIFY(ApdAacp_Connect(0x1234));

    const auto start = std::chrono::steady_clock::now();
    auto receiveFuture = std::async(std::launch::async, []() {
        std::vector<uint8_t> buffer(16, 0);
        std::size_t length = buffer.size();
        return ApdAacp_Receive(buffer.data(), &length, 1000);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    ApdAacp_CancelReceive();
    QVERIFY(receiveFuture.wait_for(std::chrono::seconds(1)) == std::future_status::ready);
    QCOMPARE(receiveFuture.get(), -3);

    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    QVERIFY(elapsed.count() < 250);

    ApdAacp_Disconnect();
}

void AacpBridgeTests::DisconnectWhileReceivePending()
{
    BridgeTestStateGuard guard;
    ApdAacp_SetLoopbackModeForTesting(true);
    ApdAacp_SetLoopbackReceiveDelayForTesting(500);
    QVERIFY(ApdAacp_Connect(0x1234));

    const auto start = std::chrono::steady_clock::now();
    auto receiveFuture = std::async(std::launch::async, []() {
        std::vector<uint8_t> buffer(16, 0);
        std::size_t length = buffer.size();
        return ApdAacp_Receive(buffer.data(), &length, 2000);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    ApdAacp_Disconnect();
    QVERIFY(receiveFuture.wait_for(std::chrono::seconds(1)) == std::future_status::ready);
    QCOMPARE(receiveFuture.get(), -2);

    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    QVERIFY(elapsed.count() < 250);
}

void AacpBridgeTests::DelayedLoopbackReceiveAfterTimeout()
{
    BridgeTestStateGuard guard;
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
}

void AacpBridgeTests::LoopbackTimeoutHonorsConfiguredDelay()
{
    BridgeTestStateGuard guard;
    ApdAacp_SetLoopbackModeForTesting(true);
    ApdAacp_SetLoopbackReceiveDelayForTesting(200);
    QVERIFY(ApdAacp_Connect(0x1234));

    const auto start = std::chrono::steady_clock::now();
    std::vector<uint8_t> buffer(16, 0);
    std::size_t length = buffer.size();
    QCOMPARE(ApdAacp_Receive(buffer.data(), &length, 50), 0);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    QVERIFY(elapsed.count() <= 120);

    ApdAacp_Disconnect();
}

void AacpBridgeTests::CancelThenReconnectDoesNotInheritCancel()
{
    BridgeTestStateGuard guard;
    ApdAacp_SetLoopbackModeForTesting(true);
    ApdAacp_SetLoopbackReceiveDelayForTesting(500);
    QVERIFY(ApdAacp_Connect(0x1234));

    auto receiveFuture = std::async(std::launch::async, []() {
        std::vector<uint8_t> buffer(16, 0);
        std::size_t length = buffer.size();
        return ApdAacp_Receive(buffer.data(), &length, 1000);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    ApdAacp_CancelReceive();
    QVERIFY(receiveFuture.wait_for(std::chrono::seconds(1)) == std::future_status::ready);
    QCOMPARE(receiveFuture.get(), -3);
    ApdAacp_Disconnect();

    QVERIFY(ApdAacp_Connect(0x5678));
    const std::vector<uint8_t> payload = {0xAA, 0xBB};
    QVERIFY(ApdAacp_Send(payload.data(), payload.size()));

    std::vector<uint8_t> buffer(16, 0);
    std::size_t length = buffer.size();
    QCOMPARE(ApdAacp_Receive(buffer.data(), &length, 100), 2);
    ApdAacp_Disconnect();
}

QTEST_GUILESS_MAIN(AacpBridgeTests)

#include "AacpBridgeTests.moc"
