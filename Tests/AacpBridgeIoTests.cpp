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
    ApdAacpBridge::Io::Port port{};

    std::atomic<int> deviceIoReceiveCount{0};
    std::atomic<int> cancelIoExCount{0};
    std::atomic<int> getOverlappedResultCount{0};
    std::atomic<int> getOverlappedResultWaitTrueCount{0};
    std::atomic<int> closeHandleCount{0};
    std::atomic<int> pendingOperationCount{0};
    std::atomic<bool> bufferAliveDuringDrain{false};
    std::atomic<bool> waitEntered{false};
    std::atomic<bool> receiveStartBlocked{false};

    ScriptIoPort()
    {
        port.createFileW = [](LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE) {
            return reinterpret_cast<HANDLE>(1);
        };
        port.closeHandle = [this](HANDLE handle) {
            AppendCallLog(handle == reinterpret_cast<HANDLE>(2) ? "CloseEvent" : "CloseHandle");
            ++closeHandleCount;
            return TRUE;
        };
        port.createEventW = [](LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCWSTR) {
            return reinterpret_cast<HANDLE>(2);
        };
        port.resetEvent = [](HANDLE) { return TRUE; };
        port.sleep = [](DWORD) {};
        port.getLastError = [this]() {
            std::lock_guard lock{stateMutex_};
            return injectedLastError_;
        };
        port.cancelIoEx = [this](HANDLE, LPOVERLAPPED) {
            AppendCallLog("CancelIoEx");
            ++cancelIoExCount;
            {
                std::lock_guard lock{waitMutex_};
                releaseWait_ = true;
            }
            waitCv_.notify_all();
            return TRUE;
        };
        port.waitForSingleObject = [this](HANDLE, DWORD) -> DWORD {
            AppendCallLog("WaitForSingleObject");
            waitEntered.store(true);
            std::unique_lock lock{waitMutex_};
            if (blockWait_) {
                waitCv_.wait(lock, [this]() { return releaseWait_; });
            }
            ReceiveScript script;
            {
                std::lock_guard stateLock{stateMutex_};
                script = activeScript_;
            }
            return script.waitResult;
        };
        port.getOverlappedResult =
            [this](HANDLE, LPOVERLAPPED, LPDWORD bytesTransferred, BOOL wait) {
            AppendCallLog("GetOverlappedResult");
            ++getOverlappedResultCount;
            if (wait) {
                ++getOverlappedResultWaitTrueCount;
            }
            bufferAliveDuringDrain.store(true);

            ReceiveScript script;
            void *receiveBuffer = nullptr;
            {
                std::lock_guard lock{stateMutex_};
                script = activeScript_;
                receiveBuffer = lastReceiveBuffer_;
            }

            if (script.overlappedSuccess) {
                *bytesTransferred = script.overlappedBytes;
                if (receiveBuffer != nullptr && script.overlappedBytes > 0) {
                    auto *out = static_cast<uint8_t *>(receiveBuffer);
                    for (DWORD i = 0; i < script.overlappedBytes && i < script.payload.size();
                         ++i)
                    {
                        out[i] = script.payload[i];
                    }
                }
                if (pendingOperationCount.load() > 0) {
                    --pendingOperationCount;
                }
                return TRUE;
            }

            {
                std::lock_guard lock{stateMutex_};
                injectedLastError_ = script.overlappedError;
            }
            if (pendingOperationCount.load() > 0) {
                --pendingOperationCount;
            }
            return FALSE;
        };
        port.deviceIoControl = [this](
                                  HANDLE, DWORD ioControlCode, LPVOID, DWORD, LPVOID outBuffer,
                                  DWORD outBufferSize, LPDWORD bytesReturned, LPOVERLAPPED) {
            if (ioControlCode == IOCTL_APD_AACP_GET_STATUS) {
                AppendCallLog("DeviceIoControl:Status");
                auto *status = static_cast<APD_AACP_STATUS *>(outBuffer);
                status->AbiVersion = APD_AACP_ABI_VERSION;
                status->StructureSize = sizeof(APD_AACP_STATUS);
                status->ConnectionState = ApdAacpConnectionDisconnected;
                status->SessionGeneration = 1;
                *bytesReturned = sizeof(APD_AACP_STATUS);
                return TRUE;
            }
            if (ioControlCode == IOCTL_APD_AACP_CONNECT) {
                AppendCallLog("DeviceIoControl:Connect");
                return TRUE;
            }
            if (ioControlCode == IOCTL_APD_AACP_DISCONNECT) {
                AppendCallLog("DeviceIoControl:Disconnect");
                return TRUE;
            }
            if (ioControlCode == IOCTL_APD_AACP_SEND) {
                AppendCallLog("DeviceIoControl:Send");
                return TRUE;
            }
            if (ioControlCode == IOCTL_APD_AACP_RECEIVE) {
                AppendCallLog("DeviceIoControl:Receive");
                ++deviceIoReceiveCount;

                {
                    std::unique_lock startLock{receiveStartMutex_};
                    if (blockReceiveStart_) {
                        receiveStartBlocked.store(true);
                    }
                    receiveStartCv_.wait(startLock, [this]() { return !blockReceiveStart_; });
                    receiveStartBlocked.store(false);
                    receiveStartCv_.notify_all();
                }

                {
                    std::lock_guard lock{stateMutex_};
                    activeScript_ = ReceiveScript{};
                    if (!receiveScripts_.empty()) {
                        activeScript_ = receiveScripts_.front();
                        receiveScripts_.pop_front();
                    }
                    lastReceiveBuffer_ = outBuffer;
                }

                ReceiveScript script;
                {
                    std::lock_guard lock{stateMutex_};
                    script = activeScript_;
                }

                if (script.immediateSuccess && !script.pending) {
                    if (outBuffer != nullptr && outBufferSize >= script.immediateBytes) {
                        for (DWORD i = 0; i < script.immediateBytes && i < script.payload.size();
                             ++i)
                        {
                            static_cast<uint8_t *>(outBuffer)[i] = script.payload[i];
                        }
                        *bytesReturned = script.immediateBytes;
                    }
                    else {
                        *bytesReturned = 0;
                    }
                    return TRUE;
                }
                if (script.pending) {
                    {
                        std::lock_guard lock{stateMutex_};
                        injectedLastError_ = script.startError;
                    }
                    ++pendingOperationCount;
                    return FALSE;
                }
                {
                    std::lock_guard lock{stateMutex_};
                    injectedLastError_ = script.startError;
                }
                return FALSE;
            }
            return FALSE;
        };
    }

    void PushReceiveScript(ReceiveScript script)
    {
        std::lock_guard lock{stateMutex_};
        receiveScripts_.push_back(std::move(script));
    }

    void SetInjectedLastError(DWORD error)
    {
        std::lock_guard lock{stateMutex_};
        injectedLastError_ = error;
    }

    void SetBlockWait(bool block)
    {
        std::lock_guard lock{waitMutex_};
        blockWait_ = block;
        releaseWait_ = false;
    }

    void ReleaseWait()
    {
        {
            std::lock_guard lock{waitMutex_};
            releaseWait_ = true;
        }
        waitCv_.notify_all();
    }

    void SetBlockReceiveStart(bool block)
    {
        std::lock_guard lock{receiveStartMutex_};
        blockReceiveStart_ = block;
    }

    void ReleaseReceiveStart()
    {
        {
            std::lock_guard lock{receiveStartMutex_};
            blockReceiveStart_ = false;
        }
        receiveStartCv_.notify_all();
    }

    bool IsReceiveStartBlocked() const
    {
        return receiveStartBlocked.load();
    }

    std::vector<std::string> CallLogSnapshot() const
    {
        std::lock_guard lock{logMutex_};
        return callLog_;
    }

    bool CallLogContainsSubsequence(const std::vector<std::string> &entries) const
    {
        const auto log = CallLogSnapshot();
        std::size_t index = 0;
        for (const auto &entry : log) {
            if (entry == entries[index]) {
                ++index;
                if (index == entries.size()) {
                    return true;
                }
            }
        }
        return entries.empty();
    }

private:
    void AppendCallLog(const std::string &entry)
    {
        std::lock_guard lock{logMutex_};
        callLog_.push_back(entry);
    }

    mutable std::mutex logMutex_;
    std::vector<std::string> callLog_;

    mutable std::mutex stateMutex_;
    std::deque<ReceiveScript> receiveScripts_;
    ReceiveScript activeScript_{};
    DWORD injectedLastError_{0};
    void *lastReceiveBuffer_{nullptr};
    std::mutex receiveStartMutex_;
    bool blockReceiveStart_{false};
    std::condition_variable receiveStartCv_;

    std::mutex waitMutex_;
    std::condition_variable waitCv_;
    bool blockWait_{false};
    bool releaseWait_{false};
};

class ScopedBridgeIoEnvironment
{
public:
    ScopedBridgeIoEnvironment()
    {
        ApdAacpBridge::Io::SetPortForTesting(&script_.port);
        ApdAacp_ResetBridgeTestStateForTesting();
        const wchar_t *path = L"\\\\.\\ApdAacpTest0";
        ApdAacp_SetInterfacePathsForTesting(&path, 1);
    }

    ~ScopedBridgeIoEnvironment()
    {
        ApdAacp_Disconnect();
        ApdAacp_ResetBridgeTestStateForTesting();
        ApdAacpBridge::Io::ResetPortForTesting();
    }

    ScriptIoPort &io()
    {
        return script_;
    }

    void Connect(uint64_t address = 0x1234)
    {
        QVERIFY(ApdAacp_Connect(address));
    }

    int Receive(std::vector<uint8_t> &buffer, uint32_t timeoutMs)
    {
        std::size_t length = buffer.size();
        return ApdAacp_Receive(buffer.data(), &length, timeoutMs);
    }

private:
    ScriptIoPort script_;
};

bool WaitUntil(const std::function<bool()> &predicate, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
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
    void StartCancelRace();
    void EpochRace();
};

void AacpBridgeIoTests::ImmediateReceiveCompletion()
{
    ScopedBridgeIoEnvironment env;
    auto &script = env.io();
    ReceiveScript plan;
    plan.pending = false;
    plan.immediateBytes = 4;
    script.PushReceiveScript(plan);
    env.Connect();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(env.Receive(buffer, 100), 4);
    QCOMPARE(script.deviceIoReceiveCount.load(), 1);
    QCOMPARE(script.getOverlappedResultCount.load(), 0);
    QCOMPARE(script.pendingOperationCount.load(), 0);
}

void AacpBridgeIoTests::PendingReceiveCompletes()
{
    ScopedBridgeIoEnvironment env;
    auto &script = env.io();
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    plan.overlappedSuccess = true;
    plan.overlappedBytes = 4;
    script.PushReceiveScript(plan);
    env.Connect();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(env.Receive(buffer, 100), 4);
    QCOMPARE(script.getOverlappedResultCount.load(), 1);
    QCOMPARE(script.getOverlappedResultWaitTrueCount.load(), 1);
    QCOMPARE(script.cancelIoExCount.load(), 0);
    QCOMPARE(script.pendingOperationCount.load(), 0);
}

void AacpBridgeIoTests::TimeoutCancelsAndDrains()
{
    ScopedBridgeIoEnvironment env;
    auto &script = env.io();
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_TIMEOUT;
    plan.overlappedSuccess = false;
    plan.overlappedError = ERROR_OPERATION_ABORTED;
    script.PushReceiveScript(plan);
    env.Connect();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(env.Receive(buffer, 20), 0);
    QCOMPARE(script.cancelIoExCount.load(), 1);
    QCOMPARE(script.getOverlappedResultCount.load(), 1);
    QCOMPARE(script.getOverlappedResultWaitTrueCount.load(), 1);
    QVERIFY(script.CallLogContainsSubsequence({"CancelIoEx", "GetOverlappedResult"}));
    QCOMPARE(script.pendingOperationCount.load(), 0);
}

void AacpBridgeIoTests::ExternalCancelReturnsCancelled()
{
    ScopedBridgeIoEnvironment env;
    auto &script = env.io();
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    plan.overlappedSuccess = false;
    plan.overlappedError = ERROR_OPERATION_ABORTED;
    script.SetBlockWait(true);
    script.PushReceiveScript(plan);
    env.Connect();

    auto receiveFuture = std::async(std::launch::async, [&env]() {
        std::vector<uint8_t> buffer(16, 0);
        return env.Receive(buffer, 1000);
    });
    QVERIFY2(
        WaitUntil([&script]() { return script.waitEntered.load(); },
                  std::chrono::milliseconds(500)),
        "receive did not enter wait");
    ApdAacp_CancelReceive();
    script.ReleaseWait();
    QVERIFY(receiveFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    QCOMPARE(receiveFuture.get(), -3);
    QCOMPARE(script.getOverlappedResultCount.load(), 1);
    QCOMPARE(script.pendingOperationCount.load(), 0);
}

void AacpBridgeIoTests::DisconnectReturnsRemoteDisconnect()
{
    ScopedBridgeIoEnvironment env;
    auto &script = env.io();
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    plan.overlappedSuccess = false;
    plan.overlappedError = ERROR_OPERATION_ABORTED;
    script.SetBlockWait(true);
    script.PushReceiveScript(plan);
    env.Connect();

    auto receiveFuture = std::async(std::launch::async, [&env]() {
        std::vector<uint8_t> buffer(16, 0);
        return env.Receive(buffer, 2000);
    });
    QVERIFY2(
        WaitUntil([&script]() { return script.waitEntered.load(); },
                  std::chrono::milliseconds(500)),
        "receive did not enter wait");
    ApdAacp_Disconnect();
    script.ReleaseWait();
    QVERIFY(receiveFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    QCOMPARE(receiveFuture.get(), -2);
    QCOMPARE(script.cancelIoExCount.load(), 1);
    QCOMPARE(script.getOverlappedResultCount.load(), 1);
    QCOMPARE(script.pendingOperationCount.load(), 0);
}

void AacpBridgeIoTests::ImmediateDeviceNotConnected()
{
    ScopedBridgeIoEnvironment env;
    auto &script = env.io();
    ReceiveScript plan;
    plan.immediateSuccess = false;
    plan.pending = false;
    plan.startError = ERROR_DEVICE_NOT_CONNECTED;
    script.SetInjectedLastError(ERROR_DEVICE_NOT_CONNECTED);
    script.PushReceiveScript(plan);
    env.Connect();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(env.Receive(buffer, 100), -2);
    QCOMPARE(script.getOverlappedResultCount.load(), 0);
    QCOMPARE(script.pendingOperationCount.load(), 0);
}

void AacpBridgeIoTests::ImmediateGenericIoError()
{
    ScopedBridgeIoEnvironment env;
    auto &script = env.io();
    ReceiveScript plan;
    plan.immediateSuccess = false;
    plan.pending = false;
    plan.startError = ERROR_GEN_FAILURE;
    script.SetInjectedLastError(ERROR_GEN_FAILURE);
    script.PushReceiveScript(plan);
    env.Connect();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(env.Receive(buffer, 100), -1);
    QCOMPARE(script.pendingOperationCount.load(), 0);
}

void AacpBridgeIoTests::WaitFailedCancelsAndDrains()
{
    ScopedBridgeIoEnvironment env;
    auto &script = env.io();
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_FAILED;
    plan.overlappedSuccess = false;
    plan.overlappedError = ERROR_OPERATION_ABORTED;
    script.PushReceiveScript(plan);
    env.Connect();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(env.Receive(buffer, 100), -1);
    QCOMPARE(script.cancelIoExCount.load(), 1);
    QCOMPARE(script.getOverlappedResultCount.load(), 1);
    QCOMPARE(script.getOverlappedResultWaitTrueCount.load(), 1);
    QCOMPARE(script.pendingOperationCount.load(), 0);
}

void AacpBridgeIoTests::OverlappedResultOperationAborted()
{
    ScopedBridgeIoEnvironment env;
    auto &script = env.io();
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    plan.overlappedSuccess = false;
    plan.overlappedError = ERROR_OPERATION_ABORTED;
    script.SetBlockWait(true);
    script.PushReceiveScript(plan);
    env.Connect();

    auto receiveFuture = std::async(std::launch::async, [&env]() {
        std::vector<uint8_t> buffer(16, 0);
        return env.Receive(buffer, 1000);
    });
    QVERIFY2(
        WaitUntil([&script]() { return script.waitEntered.load(); },
                  std::chrono::milliseconds(500)),
        "receive did not enter wait");
    ApdAacp_CancelReceive();
    script.ReleaseWait();
    QVERIFY(receiveFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    QCOMPARE(receiveFuture.get(), -3);
    QCOMPARE(script.pendingOperationCount.load(), 0);
}

void AacpBridgeIoTests::OverlappedResultGenericError()
{
    ScopedBridgeIoEnvironment env;
    auto &script = env.io();
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    plan.overlappedSuccess = false;
    plan.overlappedError = ERROR_GEN_FAILURE;
    script.PushReceiveScript(plan);
    env.Connect();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(env.Receive(buffer, 100), -1);
    QCOMPARE(script.pendingOperationCount.load(), 0);
}

void AacpBridgeIoTests::CompletionWinsTimeoutRace()
{
    ScopedBridgeIoEnvironment env;
    auto &script = env.io();
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_TIMEOUT;
    plan.overlappedSuccess = true;
    plan.overlappedBytes = 4;
    plan.payload = {0x0A, 0x0B, 0x0C, 0x0D};
    script.PushReceiveScript(plan);
    env.Connect();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(env.Receive(buffer, 5), 4);
    QCOMPARE(script.cancelIoExCount.load(), 1);
    QCOMPARE(script.getOverlappedResultCount.load(), 1);
    QCOMPARE(script.getOverlappedResultWaitTrueCount.load(), 1);
    QVERIFY(script.CallLogContainsSubsequence({"CancelIoEx", "GetOverlappedResult"}));
    QCOMPARE(buffer[0], static_cast<uint8_t>(0x0A));
    QCOMPARE(script.pendingOperationCount.load(), 0);
}

void AacpBridgeIoTests::ConcurrentReceiveIsRejected()
{
    ScopedBridgeIoEnvironment env;
    auto &script = env.io();
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    script.SetBlockWait(true);
    script.PushReceiveScript(plan);
    env.Connect();

    auto receiveFuture = std::async(std::launch::async, [&env]() {
        std::vector<uint8_t> buffer(16, 0);
        return env.Receive(buffer, 2000);
    });
    QVERIFY2(
        WaitUntil([&script]() { return script.waitEntered.load(); },
                  std::chrono::milliseconds(500)),
        "receive did not enter wait");

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(env.Receive(buffer, 100), -1);

    script.ReleaseWait();
    receiveFuture.wait();
    QCOMPARE(script.pendingOperationCount.load(), 0);
}

void AacpBridgeIoTests::DisconnectThenReconnectRejectsOldEpoch()
{
    ScopedBridgeIoEnvironment env;
    auto &script = env.io();
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    plan.overlappedSuccess = true;
    plan.overlappedBytes = 4;
    plan.payload = {0xDE, 0xAD, 0xBE, 0xEF};
    script.SetBlockWait(true);
    script.PushReceiveScript(plan);
    env.Connect();

    std::vector<uint8_t> buffer(16, 0xCC);
    auto receiveFuture = std::async(std::launch::async, [&env, &buffer]() {
        return env.Receive(buffer, 5000);
    });
    QVERIFY2(
        WaitUntil([&script]() { return script.waitEntered.load(); },
                  std::chrono::milliseconds(500)),
        "receive did not enter wait");
    ApdAacp_Disconnect();
    script.ReleaseWait();
    QVERIFY(receiveFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    QCOMPARE(receiveFuture.get(), -2);
    QCOMPARE(script.getOverlappedResultCount.load(), 1);
    QCOMPARE(script.getOverlappedResultWaitTrueCount.load(), 1);
    for (const auto byte : buffer) {
        QCOMPARE(byte, static_cast<uint8_t>(0xCC));
    }
    env.Connect(0x5678);
    QCOMPARE(script.pendingOperationCount.load(), 0);
}

void AacpBridgeIoTests::BufferLivesUntilFinalDrain()
{
    ScopedBridgeIoEnvironment env;
    auto &script = env.io();
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    plan.overlappedSuccess = true;
    plan.overlappedBytes = 4;
    script.PushReceiveScript(plan);
    env.Connect();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(env.Receive(buffer, 100), 4);
    QVERIFY(script.bufferAliveDuringDrain.load());
    QVERIFY(script.CallLogContainsSubsequence({"GetOverlappedResult", "CloseEvent"}));
    QCOMPARE(script.pendingOperationCount.load(), 0);
}

void AacpBridgeIoTests::HandleIsNotClosedBeforeDrain()
{
    ScopedBridgeIoEnvironment env;
    auto &script = env.io();
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_TIMEOUT;
    plan.overlappedSuccess = false;
    plan.overlappedError = ERROR_OPERATION_ABORTED;
    script.PushReceiveScript(plan);
    env.Connect();

    std::vector<uint8_t> buffer(16, 0);
    env.Receive(buffer, 20);
    QVERIFY(script.CallLogContainsSubsequence(
        {"CancelIoEx", "GetOverlappedResult", "CloseEvent"}));
    QCOMPARE(script.pendingOperationCount.load(), 0);
}

void AacpBridgeIoTests::ExactlyOneFinalizePerOperation()
{
    ScopedBridgeIoEnvironment env;
    auto &script = env.io();
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    plan.overlappedSuccess = false;
    plan.overlappedError = ERROR_OPERATION_ABORTED;
    script.SetBlockWait(true);
    script.PushReceiveScript(plan);
    env.Connect();

    auto receiveFuture = std::async(std::launch::async, [&env]() {
        std::vector<uint8_t> buffer(16, 0);
        return env.Receive(buffer, 2000);
    });
    QVERIFY2(
        WaitUntil([&script]() { return script.waitEntered.load(); },
                  std::chrono::milliseconds(500)),
        "receive did not enter wait");

    auto cancelFuture = std::async(std::launch::async, []() { ApdAacp_CancelReceive(); });
    auto disconnectFuture = std::async(std::launch::async, []() { ApdAacp_Disconnect(); });
    script.ReleaseWait();

    cancelFuture.wait();
    disconnectFuture.wait();
    receiveFuture.wait();
    QCOMPARE(script.getOverlappedResultCount.load(), 1);
    QCOMPARE(script.getOverlappedResultWaitTrueCount.load(), 1);
    QCOMPARE(script.pendingOperationCount.load(), 0);
}

void AacpBridgeIoTests::NoPendingOperationAfterReceiveReturns()
{
    ScopedBridgeIoEnvironment env;
    auto &script = env.io();
    ReceiveScript first;
    first.pending = true;
    first.waitResult = WAIT_TIMEOUT;
    first.overlappedSuccess = false;
    first.overlappedError = ERROR_OPERATION_ABORTED;
    ReceiveScript second;
    second.pending = false;
    second.immediateBytes = 2;
    second.payload = {0xAA, 0xBB};
    script.PushReceiveScript(first);
    script.PushReceiveScript(second);
    env.Connect();

    std::vector<uint8_t> buffer(16, 0);
    QCOMPARE(env.Receive(buffer, 20), 0);
    QCOMPARE(script.pendingOperationCount.load(), 0);
    QCOMPARE(env.Receive(buffer, 100), 2);
    QCOMPARE(script.pendingOperationCount.load(), 0);
}

void AacpBridgeIoTests::StartCancelRace()
{
    ScopedBridgeIoEnvironment env;
    auto &script = env.io();
    ReceiveScript plan;
    plan.pending = true;
    plan.waitResult = WAIT_OBJECT_0;
    plan.overlappedSuccess = false;
    plan.overlappedError = ERROR_OPERATION_ABORTED;
    script.PushReceiveScript(plan);
    script.SetBlockReceiveStart(true);
    env.Connect();
    const uint32_t epochAfterConnect = ApdAacp_GetConnectionEpochForTesting();

    std::atomic<bool> disconnectReturned{false};
    auto receiveFuture = std::async(std::launch::async, [&env]() {
        std::vector<uint8_t> buffer(16, 0);
        return env.Receive(buffer, 5000);
    });
    QVERIFY2(
        WaitUntil([&script]() { return script.IsReceiveStartBlocked(); },
                  std::chrono::milliseconds(500)),
        "DeviceIoControl did not block on RECEIVE");

    auto disconnectFuture = std::async(std::launch::async, [&disconnectReturned]() {
        ApdAacp_Disconnect();
        disconnectReturned.store(true);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    QVERIFY2(!disconnectReturned.load(), "Disconnect returned before RECEIVE unblocked");
    QVERIFY2(
        WaitUntil(
            [epochAfterConnect]() {
                return ApdAacp_GetConnectionEpochForTesting() > epochAfterConnect;
            },
            std::chrono::milliseconds(500)),
        "Disconnect must bump epoch before RECEIVE unblocks");

    script.ReleaseReceiveStart();
    QVERIFY2(
        WaitUntil([&disconnectReturned]() { return disconnectReturned.load(); },
                  std::chrono::seconds(2)),
        "Disconnect did not complete after RECEIVE unblocked");
    QVERIFY(receiveFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    QCOMPARE(receiveFuture.get(), -2);
    QCOMPARE(script.getOverlappedResultCount.load(), 1);
    QCOMPARE(script.getOverlappedResultWaitTrueCount.load(), 1);
    QCOMPARE(script.pendingOperationCount.load(), 0);
    disconnectFuture.wait();
}

void AacpBridgeIoTests::EpochRace()
{
    constexpr int kIterations = 1000;
    for (int iteration = 0; iteration < kIterations; ++iteration) {
        ScopedBridgeIoEnvironment env;
        auto &script = env.io();
        ReceiveScript plan;
        plan.pending = true;
        plan.waitResult = WAIT_OBJECT_0;
        plan.overlappedSuccess = true;
        plan.overlappedBytes = 4;
        plan.payload = {0xDE, 0xAD, static_cast<uint8_t>(iteration & 0xFF),
                        static_cast<uint8_t>((iteration >> 8) & 0xFF)};
        script.SetBlockWait(true);
        script.PushReceiveScript(plan);
        env.Connect();

        std::vector<uint8_t> buffer(16, 0x55);
        auto receiveFuture = std::async(std::launch::async, [&env, &buffer]() {
            return env.Receive(buffer, 2000);
        });
        QVERIFY2(WaitUntil([&script]() { return script.waitEntered.load(); },
                           std::chrono::milliseconds(500)),
            "Receive must enter wait before Disconnect");
        ApdAacp_Disconnect();
        script.ReleaseWait();
        QVERIFY(receiveFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
        QCOMPARE(receiveFuture.get(), -2);
        for (const auto byte : buffer) {
            QCOMPARE(byte, static_cast<uint8_t>(0x55));
        }
        QCOMPARE(script.getOverlappedResultCount.load(), 1);
        QCOMPARE(script.pendingOperationCount.load(), 0);

        env.Connect(0x1000 + static_cast<uint64_t>(iteration));
        QCOMPARE(script.pendingOperationCount.load(), 0);
    }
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
