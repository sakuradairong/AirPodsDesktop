#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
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

struct ReceiveScript {
    bool pending{false};
    DWORD startError{ERROR_IO_PENDING};
    DWORD immediateBytes{4};
    bool immediateSuccess{true};
    DWORD waitResult{WAIT_OBJECT_0};
    bool overlappedSuccess{true};
    DWORD overlappedError{ERROR_OPERATION_ABORTED};
    DWORD overlappedBytes{4};
    std::vector<uint8_t> payload{0x01, 0x02, 0x03, 0x04};
};

class ScriptIoPort
{
public:
    std::deque<ReceiveScript> receiveScripts;
    std::vector<std::string> callLog;
    std::atomic<int> deviceIoReceiveCount{0};
    std::atomic<int> cancelIoExCount{0};
    std::atomic<int> getOverlappedResultCount{0};
    std::atomic<int> closeHandleCount{0};
    std::atomic<bool> asyncHandleClosedBeforeFinalize{false};
    std::atomic<bool> waitEntered{false};

    std::mutex waitMutex;
    std::condition_variable waitCv;
    bool releaseWait{false};
    bool blockWait{false};

    DWORD injectedLastError{0};
    void *lastReceiveBuffer{nullptr};
    ReceiveScript activeScript{};

    ApdAacpBridge::Io::Port port{};

    ScriptIoPort()
    {
        port.createFileW = [](LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE) {
            return reinterpret_cast<HANDLE>(1);
        };
        port.closeHandle = [this](HANDLE handle) {
            callLog.push_back("CloseHandle");
            ++closeHandleCount;
            if (handle == reinterpret_cast<HANDLE>(1)) {
                if (getOverlappedResultCount.load() == 0) {
                    asyncHandleClosedBeforeFinalize.store(true);
                }
            }
            return TRUE;
        };
        port.createEventW = [](LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCWSTR) {
            return reinterpret_cast<HANDLE>(2);
        };
        port.resetEvent = [](HANDLE) { return TRUE; };
        port.sleep = [](DWORD) {};
        port.getLastError = [this]() { return injectedLastError; };
        port.cancelIoEx = [this](HANDLE, LPOVERLAPPED) {
            callLog.push_back("CancelIoEx");
            ++cancelIoExCount;
            {
                std::lock_guard lock{waitMutex};
                releaseWait = true;
            }
            waitCv.notify_all();
            return TRUE;
        };
        port.waitForSingleObject = [this](HANDLE, DWORD) -> DWORD {
            callLog.push_back("WaitForSingleObject");
            waitEntered.store(true);
            std::unique_lock lock{waitMutex};
            if (blockWait) {
                waitCv.wait(lock, [this]() { return releaseWait; });
            }
            return activeScript.waitResult;
        };
        port.getOverlappedResult = [this](HANDLE, LPOVERLAPPED, LPDWORD bytesTransferred, BOOL) {
            callLog.push_back("GetOverlappedResult");
            ++getOverlappedResultCount;
            if (activeScript.overlappedSuccess) {
                *bytesTransferred = activeScript.overlappedBytes;
                if (lastReceiveBuffer != nullptr && activeScript.overlappedBytes > 0) {
                    auto *out = static_cast<uint8_t *>(lastReceiveBuffer);
                    for (DWORD i = 0; i < activeScript.overlappedBytes && i < activeScript.payload.size();
                         ++i)
                    {
                        out[i] = activeScript.payload[i];
                    }
                }
                return TRUE;
            }
            injectedLastError = activeScript.overlappedError;
            return FALSE;
        };
        port.deviceIoControl = [this](
                                  HANDLE, DWORD ioControlCode, LPVOID, DWORD, LPVOID outBuffer,
                                  DWORD outBufferSize, LPDWORD bytesReturned, LPOVERLAPPED overlapped) {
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
                ++deviceIoReceiveCount;
                activeScript = ReceiveScript{};
                if (!receiveScripts.empty()) {
                    activeScript = receiveScripts.front();
                    receiveScripts.pop_front();
                }
                lastReceiveBuffer = outBuffer;
                if (activeScript.immediateSuccess && !activeScript.pending) {
                    if (outBuffer != nullptr && outBufferSize >= activeScript.immediateBytes) {
                        for (DWORD i = 0; i < activeScript.immediateBytes && i < activeScript.payload.size();
                             ++i)
                        {
                            static_cast<uint8_t *>(outBuffer)[i] = activeScript.payload[i];
                        }
                        *bytesReturned = activeScript.immediateBytes;
                    }
                    else {
                        *bytesReturned = 0;
                    }
                    return TRUE;
                }
                if (activeScript.pending) {
                    injectedLastError = activeScript.startError;
                    return FALSE;
                }
                injectedLastError = activeScript.startError;
                return FALSE;
            }
            return FALSE;
        };
        ApdAacpBridge::Io::SetPortForTesting(&port);
    }

    ~ScriptIoPort()
    {
        ApdAacpBridge::Io::ResetPortForTesting();
    }

    void ConnectBridge(uint64_t address = 0x1234)
    {
        const wchar_t *path = L"\\\\.\\ApdAacpTest0";
        ApdAacp_SetInterfacePathsForTesting(&path, 1);
        QVERIFY(ApdAacp_Connect(address));
    }

    int Receive(std::vector<uint8_t> &buffer, uint32_t timeoutMs)
    {
        std::size_t length = buffer.size();
        return ApdAacp_Receive(buffer.data(), &length, timeoutMs);
    }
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

} // namespace

class AacpBridgeIoTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void ImmediateReceiveCompletion();
    void PendingReceiveCompletes();
    void TimeoutCancelsAndDrains();
    void ExternalCancelReturnsCancelled();
    void DisconnectReturnsRemoteDisconnect();
    void ImmediateDeviceNotConnected();
    void ImmediateGenericIoError();
    void WaitFailedCancelsAndDrains();
    void OverlappedResultOperationAborted();
    void OverlappedResultGenericError();
    void CompletionWinsTimeoutRace();
    void ConcurrentReceiveIsRejected();
    void DisconnectThenReconnectRejectsOldEpoch();
    void BufferLivesUntilFinalDrain();
    void HandleIsNotClosedBeforeDrain();
    void ExactlyOneFinalizePerOperation();
    void NoPendingOperationAfterReceiveReturns();
};

void AacpBridgeIoTests::ImmediateReceiveCompletion()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    ReceiveScript plan;
    plan.pending = false;
    plan.immediateBytes = 4;
    script.receiveScripts.push_back(plan);
    script.ConnectBridge();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(script.Receive(buffer, 100), 4);
    QCOMPARE(script.deviceIoReceiveCount.load(), 1);
    QCOMPARE(script.getOverlappedResultCount.load(), 0);
    ApdAacp_Disconnect();
}

void AacpBridgeIoTests::PendingReceiveCompletes()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    plan.overlappedSuccess = true;
    plan.overlappedBytes = 4;
    script.receiveScripts.push_back(plan);
    script.ConnectBridge();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(script.Receive(buffer, 100), 4);
    QCOMPARE(script.getOverlappedResultCount.load(), 1);
    QCOMPARE(script.cancelIoExCount.load(), 0);
    ApdAacp_Disconnect();
}

void AacpBridgeIoTests::TimeoutCancelsAndDrains()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_TIMEOUT;
    plan.overlappedSuccess = false;
    plan.overlappedError = ERROR_OPERATION_ABORTED;
    script.receiveScripts.push_back(plan);
    script.ConnectBridge();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(script.Receive(buffer, 20), 0);
    QCOMPARE(script.cancelIoExCount.load(), 1);
    QCOMPARE(script.getOverlappedResultCount.load(), 1);
    ApdAacp_Disconnect();
}

void AacpBridgeIoTests::ExternalCancelReturnsCancelled()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    plan.overlappedSuccess = false;
    plan.overlappedError = ERROR_OPERATION_ABORTED;
    script.blockWait = true;
    script.receiveScripts.push_back(plan);
    script.ConnectBridge();

    auto receiveFuture = std::async(std::launch::async, [&script]() {
        std::vector<uint8_t> buffer(16, 0);
        return script.Receive(buffer, 1000);
    });
    WaitUntil([&script]() { return script.waitEntered.load(); }, std::chrono::milliseconds(500));
    ApdAacp_CancelReceive();
    {
        std::lock_guard lock{script.waitMutex};
        script.releaseWait = true;
    }
    script.waitCv.notify_all();
    QVERIFY(receiveFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    QCOMPARE(receiveFuture.get(), -3);
    QCOMPARE(script.getOverlappedResultCount.load(), 1);
    ApdAacp_Disconnect();
}

void AacpBridgeIoTests::DisconnectReturnsRemoteDisconnect()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    plan.overlappedSuccess = false;
    plan.overlappedError = ERROR_OPERATION_ABORTED;
    script.blockWait = true;
    script.receiveScripts.push_back(plan);
    script.ConnectBridge();

    auto receiveFuture = std::async(std::launch::async, [&script]() {
        std::vector<uint8_t> buffer(16, 0);
        return script.Receive(buffer, 2000);
    });
    WaitUntil([&script]() { return script.waitEntered.load(); }, std::chrono::milliseconds(500));
    ApdAacp_Disconnect();
    {
        std::lock_guard lock{script.waitMutex};
        script.releaseWait = true;
    }
    script.waitCv.notify_all();
    QVERIFY(receiveFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    QCOMPARE(receiveFuture.get(), -2);
    QCOMPARE(script.cancelIoExCount.load(), 1);
    ApdAacp_Disconnect();
}

void AacpBridgeIoTests::ImmediateDeviceNotConnected()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    ReceiveScript plan;
    plan.immediateSuccess = false;
    plan.pending = false;
    plan.startError = ERROR_DEVICE_NOT_CONNECTED;
    script.injectedLastError = ERROR_DEVICE_NOT_CONNECTED;
    script.receiveScripts.push_back(plan);
    script.ConnectBridge();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(script.Receive(buffer, 100), -2);
    QCOMPARE(script.getOverlappedResultCount.load(), 0);
    ApdAacp_Disconnect();
}

void AacpBridgeIoTests::ImmediateGenericIoError()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    ReceiveScript plan;
    plan.immediateSuccess = false;
    plan.pending = false;
    plan.startError = ERROR_GEN_FAILURE;
    script.injectedLastError = ERROR_GEN_FAILURE;
    script.receiveScripts.push_back(plan);
    script.ConnectBridge();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(script.Receive(buffer, 100), -1);
    ApdAacp_Disconnect();
}

void AacpBridgeIoTests::WaitFailedCancelsAndDrains()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_FAILED;
    plan.overlappedSuccess = false;
    plan.overlappedError = ERROR_OPERATION_ABORTED;
    script.receiveScripts.push_back(plan);
    script.ConnectBridge();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(script.Receive(buffer, 100), -1);
    QCOMPARE(script.cancelIoExCount.load(), 1);
    QCOMPARE(script.getOverlappedResultCount.load(), 1);
    ApdAacp_Disconnect();
}

void AacpBridgeIoTests::OverlappedResultOperationAborted()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    plan.overlappedSuccess = false;
    plan.overlappedError = ERROR_OPERATION_ABORTED;
    script.blockWait = true;
    script.receiveScripts.push_back(plan);
    script.ConnectBridge();

    auto receiveFuture = std::async(std::launch::async, [&script]() {
        std::vector<uint8_t> buffer(16, 0);
        return script.Receive(buffer, 1000);
    });
    WaitUntil([&script]() { return script.waitEntered.load(); }, std::chrono::milliseconds(500));
    ApdAacp_CancelReceive();
    {
        std::lock_guard lock{script.waitMutex};
        script.releaseWait = true;
    }
    script.waitCv.notify_all();
    QVERIFY(receiveFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    QCOMPARE(receiveFuture.get(), -3);
    ApdAacp_Disconnect();
}

void AacpBridgeIoTests::OverlappedResultGenericError()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    plan.overlappedSuccess = false;
    plan.overlappedError = ERROR_GEN_FAILURE;
    script.receiveScripts.push_back(plan);
    script.ConnectBridge();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(script.Receive(buffer, 100), -1);
    ApdAacp_Disconnect();
}

void AacpBridgeIoTests::CompletionWinsTimeoutRace()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    plan.overlappedSuccess = true;
    plan.overlappedBytes = 4;
    script.receiveScripts.push_back(plan);
    script.ConnectBridge();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(script.Receive(buffer, 5), 4);
    QCOMPARE(script.cancelIoExCount.load(), 0);
    ApdAacp_Disconnect();
}

void AacpBridgeIoTests::ConcurrentReceiveIsRejected()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    script.blockWait = true;
    script.receiveScripts.push_back(plan);
    script.ConnectBridge();

    auto receiveFuture = std::async(std::launch::async, [&script]() {
        std::vector<uint8_t> buffer(16, 0);
        return script.Receive(buffer, 2000);
    });
    WaitUntil([&script]() { return script.waitEntered.load(); }, std::chrono::milliseconds(500));

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(script.Receive(buffer, 100), -1);

    {
        std::lock_guard lock{script.waitMutex};
        script.releaseWait = true;
    }
    script.waitCv.notify_all();
    receiveFuture.wait();
    ApdAacp_Disconnect();
}

void AacpBridgeIoTests::DisconnectThenReconnectRejectsOldEpoch()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    plan.overlappedSuccess = true;
    plan.overlappedBytes = 4;
    script.blockWait = true;
    script.receiveScripts.push_back(plan);
    script.ConnectBridge();

    auto receiveFuture = std::async(std::launch::async, [&script]() {
        std::vector<uint8_t> buffer(16, 0);
        return script.Receive(buffer, 5000);
    });
    WaitUntil([&script]() { return script.waitEntered.load(); }, std::chrono::milliseconds(500));
    ApdAacp_Disconnect();
    {
        std::lock_guard lock{script.waitMutex};
        script.releaseWait = true;
    }
    script.waitCv.notify_all();
    QVERIFY(receiveFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    QCOMPARE(receiveFuture.get(), -2);
    script.ConnectBridge(0x5678);
    ApdAacp_Disconnect();
}

void AacpBridgeIoTests::BufferLivesUntilFinalDrain()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    plan.overlappedSuccess = true;
    plan.overlappedBytes = 4;
    script.receiveScripts.push_back(plan);
    script.ConnectBridge();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(script.Receive(buffer, 100), 4);
    QVERIFY(script.lastReceiveBuffer != nullptr);
    ApdAacp_Disconnect();
}

void AacpBridgeIoTests::HandleIsNotClosedBeforeDrain()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    plan.overlappedSuccess = true;
    script.receiveScripts.push_back(plan);
    script.ConnectBridge();

    std::vector<uint8_t> buffer(16, 0);
    script.Receive(buffer, 100);
    QVERIFY(!script.asyncHandleClosedBeforeFinalize.load());
    ApdAacp_Disconnect();
}

void AacpBridgeIoTests::ExactlyOneFinalizePerOperation()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_TIMEOUT;
    plan.overlappedSuccess = false;
    plan.overlappedError = ERROR_OPERATION_ABORTED;
    script.receiveScripts.push_back(plan);
    script.ConnectBridge();

    std::vector<uint8_t> buffer(16, 0);
    script.Receive(buffer, 20);
    QCOMPARE(script.getOverlappedResultCount.load(), 1);
    ApdAacp_Disconnect();
}

void AacpBridgeIoTests::NoPendingOperationAfterReceiveReturns()
{
    BridgeIoTestStateGuard guard;
    ScriptIoPort script;
    ReceiveScript first;
    first.pending = true;
    first.waitResult = WAIT_TIMEOUT;
    first.overlappedSuccess = false;
    first.overlappedError = ERROR_OPERATION_ABORTED;
    ReceiveScript second;
    second.pending = false;
    second.immediateBytes = 2;
    second.payload = {0xAA, 0xBB};
    script.receiveScripts.push_back(first);
    script.receiveScripts.push_back(second);
    script.ConnectBridge();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(script.Receive(buffer, 20), 0);
    QCOMPARE(script.Receive(buffer, 100), 2);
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
