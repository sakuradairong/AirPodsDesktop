#include <atomic>
#include <chrono>
#include <deque>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <QtTest>

#ifdef APD_OS_WIN
#    include "../Driver/bridge/apd_aacp_bridge.h"
#    include "../Driver/bridge/apd_aacp_bridge_io.h"
#    include "../Driver/bridge/apd_aacp_bridge_test_support.h"
#    include "../Driver/shared/apd_aacp_public.h"

namespace {

class ScriptIoPort
{
public:
    struct DeviceIoCall {
        DWORD ioctl{0};
        bool started{false};
        DWORD lastError{0};
        DWORD bytesReturned{0};
    };

    std::deque<DeviceIoCall> receivePlan;
    std::vector<std::string> callLog;
    std::atomic<bool> cancelRequested{false};
    std::atomic<bool> overlappedInUse{false};
    std::atomic<int> waitCalls{0};

    ApdAacpBridge::Io::Port port{};
    ApdAacpBridge::Io::Port previous{};

    ScriptIoPort()
    {
        previous = ApdAacpBridge::Io::GetPort();
        port.createFileW = [](LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE) {
            return reinterpret_cast<HANDLE>(1);
        };
        port.closeHandle = [](HANDLE) { return TRUE; };
        port.createEventW = [](LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCWSTR) {
            return reinterpret_cast<HANDLE>(2);
        };
        port.resetEvent = [](HANDLE) { return TRUE; };
        port.sleep = [](DWORD) {};
        port.cancelIoEx = [this](HANDLE, LPOVERLAPPED) {
            cancelRequested.store(true);
            return TRUE;
        };
        port.waitForSingleObject = [this](HANDLE, DWORD timeoutMs) -> DWORD {
            const auto deadline = std::chrono::steady_clock::now() +
                                  std::chrono::milliseconds(timeoutMs);
            while (std::chrono::steady_clock::now() < deadline) {
                if (cancelRequested.load()) {
                    return WAIT_OBJECT_0;
                }
                Sleep(5);
            }
            const int call = ++waitCalls;
            if (call == 1) {
                return WAIT_TIMEOUT;
            }
            return WAIT_OBJECT_0;
        };
        port.getOverlappedResult = [this](HANDLE, LPOVERLAPPED, LPDWORD bytesTransferred, BOOL) {
            if (cancelRequested.load()) {
                SetLastError(ERROR_OPERATION_ABORTED);
                overlappedInUse.store(false);
                return FALSE;
            }
            *bytesTransferred = 4;
            overlappedInUse.store(false);
            return TRUE;
        };
        port.deviceIoControl = [this](
                                  HANDLE, DWORD ioControlCode, LPVOID, DWORD, LPVOID outBuffer,
                                  DWORD outBufferSize, LPDWORD bytesReturned, LPOVERLAPPED overlapped) {
            std::lock_guard lock{mutex};
            callLog.push_back("DeviceIoControl");
            if (ioControlCode == IOCTL_APD_AACP_GET_STATUS) {
                auto *status = static_cast<APD_AACP_STATUS *>(outBuffer);
                status->AbiVersion = APD_AACP_ABI_VERSION;
                status->StructureSize = sizeof(APD_AACP_STATUS);
                status->ConnectionState = ApdAacpConnectionDisconnected;
                status->SessionGeneration = 1;
                *bytesReturned = sizeof(APD_AACP_STATUS);
                return TRUE;
            }
            if (ioControlCode == IOCTL_APD_AACP_CONNECT || ioControlCode == IOCTL_APD_AACP_DISCONNECT ||
                ioControlCode == IOCTL_APD_AACP_SEND)
            {
                return TRUE;
            }
            if (ioControlCode == IOCTL_APD_AACP_RECEIVE) {
                DeviceIoCall plan;
                if (!receivePlan.empty()) {
                    plan = receivePlan.front();
                    receivePlan.pop_front();
                }
                if (plan.started) {
                    overlappedInUse.store(true);
                    SetLastError(plan.lastError != 0 ? plan.lastError : ERROR_IO_PENDING);
                    return FALSE;
                }
                if (outBuffer != nullptr && outBufferSize >= 4) {
                    static_cast<uint8_t *>(outBuffer)[0] = 0x01;
                    static_cast<uint8_t *>(outBuffer)[1] = 0x02;
                    static_cast<uint8_t *>(outBuffer)[2] = 0x03;
                    static_cast<uint8_t *>(outBuffer)[3] = 0x04;
                    *bytesReturned = 4;
                }
                return TRUE;
            }
            return FALSE;
        };
        ApdAacpBridge::Io::SetPortForTesting(&port);
    }

    ~ScriptIoPort()
    {
        ApdAacpBridge::Io::SetPortForTesting(&previous);
    }

private:
    std::mutex mutex;
};

class BridgeIoTestStateGuard
{
public:
    BridgeIoTestStateGuard()
    {
        ApdAacp_ResetBridgeTestStateForTesting();
    }

    ~BridgeIoTestStateGuard()
    {
        ApdAacp_ResetBridgeTestStateForTesting();
    }
};

} // namespace

class AacpBridgeIoTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void ImmediateReceiveCompletion();
    void PendingThenTimeoutThenComplete();
    void OverlappedNotReusedBeforeCompletion();
};

void AacpBridgeIoTests::ImmediateReceiveCompletion()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    const wchar_t *path = L"\\\\.\\ApdAacpTest0";
    ApdAacp_SetInterfacePathsForTesting(&path, 1);

    QVERIFY(ApdAacp_Connect(0x1234));
    std::vector<uint8_t> buffer(16, 0);
    std::size_t length = buffer.size();
    QCOMPARE(ApdAacp_Receive(buffer.data(), &length, 100), 4);
    QCOMPARE(length, 4U);
    ApdAacp_Disconnect();
}

void AacpBridgeIoTests::PendingThenTimeoutThenComplete()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    script.receivePlan.push_back({IOCTL_APD_AACP_RECEIVE, true, ERROR_IO_PENDING, 0});

    const wchar_t *path = L"\\\\.\\ApdAacpTest0";
    ApdAacp_SetInterfacePathsForTesting(&path, 1);
    QVERIFY(ApdAacp_Connect(0x1234));

    std::vector<uint8_t> buffer(16, 0);
    std::size_t length = buffer.size();
    QCOMPARE(ApdAacp_Receive(buffer.data(), &length, 20), 0);

    length = buffer.size();
    QCOMPARE(ApdAacp_Receive(buffer.data(), &length, 100), 4);
    ApdAacp_Disconnect();
}

void AacpBridgeIoTests::OverlappedNotReusedBeforeCompletion()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    script.receivePlan.push_back({IOCTL_APD_AACP_RECEIVE, true, ERROR_IO_PENDING, 0});

    const wchar_t *path = L"\\\\.\\ApdAacpTest0";
    ApdAacp_SetInterfacePathsForTesting(&path, 1);
    QVERIFY(ApdAacp_Connect(0x1234));

    auto receiveFuture = std::async(std::launch::async, []() {
        std::vector<uint8_t> buffer(16, 0);
        std::size_t length = buffer.size();
        return ApdAacp_Receive(buffer.data(), &length, 50);
    });
    QCOMPARE(receiveFuture.wait_for(std::chrono::milliseconds(200)), std::future_status::ready);
    QCOMPARE(receiveFuture.get(), 0);
    QVERIFY(script.overlappedInUse.load());

    script.waitCalls.store(0);
    script.cancelRequested.store(false);
    ApdAacp_CancelReceive();
    QVERIFY(!script.overlappedInUse.load());
    ApdAacp_Disconnect();
}

QTEST_GUILESS_MAIN(AacpBridgeIoTests)

#include "AacpBridgeIoTests.moc"

#else

class AacpBridgeIoTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void SkippedOnNonWindows();
};

void AacpBridgeIoTests::SkippedOnNonWindows()
{
    QSKIP("Windows-only bridge IO test");
}

QTEST_GUILESS_MAIN(AacpBridgeIoTests)

#include "AacpBridgeIoTests.moc"

#endif
