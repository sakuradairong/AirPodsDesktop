//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// User-mode bridge for the AACP KMDF driver.
//

#define APD_AACP_BRIDGE_EXPORTS
#include "apd_aacp_bridge.h"

#ifdef APD_AACP_BRIDGE_TEST_HOOKS
#    include "apd_aacp_bridge_test_support.h"
#endif

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#ifndef NOMINMAX
#    define NOMINMAX
#endif
#include <windows.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <setupapi.h>

#include "../shared/apd_aacp_public.h"
#include "apd_aacp_bridge_io.h"

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "cfgmgr32.lib")

namespace {

using ApdAacpBridge::Io::GetPort;

enum class ReceiveCancelReason { None, UserCancel, Disconnect, InternalTimeout };

enum class ReceiveOutcome { Data, Timeout, Cancelled, RemoteDisconnect, Busy, Error };

enum class ReceivePhase { Created, Starting, Pending, Finalizing, Finished };

struct ReceiveOperation {
    OVERLAPPED overlapped{};
    HANDLE event{nullptr};
    uint8_t buffer[APD_AACP_MAX_PACKET_SIZE]{};
    HANDLE asyncHandle{INVALID_HANDLE_VALUE};
    uint32_t connectionEpoch{0};
    std::atomic<ReceiveCancelReason> cancelReason{ReceiveCancelReason::None};
    std::atomic<bool> pending{false};
    std::atomic<ReceivePhase> phase{ReceivePhase::Created};
    std::atomic<bool> cancelIoSubmitted{false};
    ReceiveOutcome outcome{ReceiveOutcome::Error};
    DWORD completedBytes{0};
};

struct BridgeState {
    std::mutex stateMutex;
    std::shared_ptr<ReceiveOperation> activeReceive;
    std::condition_variable drainCv;
    HANDLE syncHandle{INVALID_HANDLE_VALUE};
    HANDLE asyncHandle{INVALID_HANDLE_VALUE};
    bool loopbackMode{false};
    bool testLoopbackEnabled{false};
    uint64_t connectedAddress{0};
    std::atomic<uint32_t> connectionEpoch{0};
    std::vector<uint8_t> loopbackBuffer;
    std::wstring devicePath;
    std::vector<std::wstring> testInterfacePaths;
    bool useTestInterfacePaths{false};
    uint32_t loopbackReceiveDelayMs{0};
    bool loopbackCancelRequested{false};
    bool loopbackRemoteDisconnect{false};
};

BridgeState g_state;

int MapReceiveOutcome(ReceiveOutcome outcome, std::size_t length)
{
    switch (outcome) {
    case ReceiveOutcome::Data:
        return static_cast<int>(length);
    case ReceiveOutcome::Timeout:
        return 0;
    case ReceiveOutcome::Cancelled:
        return -3;
    case ReceiveOutcome::RemoteDisconnect:
        return -2;
    case ReceiveOutcome::Busy:
    case ReceiveOutcome::Error:
    default:
        return -1;
    }
}

int CancelReasonPriority(ReceiveCancelReason reason)
{
    switch (reason) {
    case ReceiveCancelReason::Disconnect:
        return 3;
    case ReceiveCancelReason::UserCancel:
        return 2;
    case ReceiveCancelReason::InternalTimeout:
        return 1;
    case ReceiveCancelReason::None:
    default:
        return 0;
    }
}

void StoreCancelReason(ReceiveOperation &operation, ReceiveCancelReason reason)
{
    auto current = operation.cancelReason.load();
    while (CancelReasonPriority(reason) > CancelReasonPriority(current)) {
        if (operation.cancelReason.compare_exchange_weak(current, reason)) {
            return;
        }
    }
}

void SubmitCancelIo(ReceiveOperation &operation)
{
    if (operation.cancelIoSubmitted.exchange(true)) {
        return;
    }
    if (operation.asyncHandle != INVALID_HANDLE_VALUE) {
        GetPort().cancelIoEx(operation.asyncHandle, &operation.overlapped);
    }
}

void NotifyDrainWaiters()
{
    g_state.drainCv.notify_all();
}

void ReleaseReceiveOperation(const std::shared_ptr<ReceiveOperation> &operation)
{
    if (operation->event != nullptr) {
        GetPort().closeHandle(operation->event);
        operation->event = nullptr;
    }

    {
        std::lock_guard lock{g_state.stateMutex};
        if (g_state.activeReceive.get() == operation.get()) {
            g_state.activeReceive.reset();
        }
    }
    NotifyDrainWaiters();
}

void WaitForActiveReceiveDrain()
{
    std::unique_lock lock{g_state.stateMutex};
    g_state.drainCv.wait(lock, []() { return g_state.activeReceive == nullptr; });
}

ReceiveOutcome ClassifyAbort(const ReceiveOperation &operation)
{
    switch (operation.cancelReason.load()) {
    case ReceiveCancelReason::UserCancel:
        return ReceiveOutcome::Cancelled;
    case ReceiveCancelReason::Disconnect:
        return ReceiveOutcome::RemoteDisconnect;
    case ReceiveCancelReason::InternalTimeout:
        return ReceiveOutcome::Timeout;
    case ReceiveCancelReason::None:
    default:
        return ReceiveOutcome::Timeout;
    }
}

struct OwnerDrainResult {
    ReceiveOutcome outcome{ReceiveOutcome::Error};
    DWORD completedBytes{0};
};

OwnerDrainResult DrainReceiveOperationOwner(
    ReceiveOperation &operation, bool cancellationRequested, bool forceErrorAfterDrain)
{
    if (operation.phase.load() == ReceivePhase::Finished) {
        return {operation.outcome, operation.completedBytes};
    }

    operation.phase.store(ReceivePhase::Finalizing);
    const uint32_t currentEpoch = g_state.connectionEpoch.load(std::memory_order_acquire);
    const auto finalizeOutcome = [&](ReceiveOutcome outcome) -> ReceiveOutcome {
        if (forceErrorAfterDrain) {
            return ReceiveOutcome::Error;
        }
        if (operation.connectionEpoch != currentEpoch) {
            return ReceiveOutcome::RemoteDisconnect;
        }
        return outcome;
    };

    if (!operation.pending.load()) {
        ReceiveOutcome outcome = ReceiveOutcome::Error;
        if (operation.completedBytes > 0) {
            outcome = ReceiveOutcome::Data;
        }
        outcome = finalizeOutcome(outcome);
        operation.outcome = outcome;
        operation.phase.store(ReceivePhase::Finished);
        return {outcome, operation.completedBytes};
    }

    if (cancellationRequested && operation.asyncHandle != INVALID_HANDLE_VALUE) {
        SubmitCancelIo(operation);
    }

    DWORD bytesTransferred = 0;
    if (GetPort().getOverlappedResult(
            operation.asyncHandle, &operation.overlapped, &bytesTransferred, TRUE))
    {
        operation.pending.store(false);
        operation.completedBytes = bytesTransferred;
        ReceiveOutcome outcome = ReceiveOutcome::Error;
        if (bytesTransferred > 0) {
            outcome = ReceiveOutcome::Data;
        }
        outcome = finalizeOutcome(outcome);
        operation.outcome = outcome;
        operation.phase.store(ReceivePhase::Finished);
        return {outcome, bytesTransferred};
    }

    const DWORD error = GetPort().getLastError();
    operation.pending.store(false);
    ReceiveOutcome outcome = ReceiveOutcome::Error;
    if (error == ERROR_OPERATION_ABORTED) {
        outcome = ClassifyAbort(operation);
    }
    else if (error == ERROR_DEVICE_NOT_CONNECTED) {
        outcome = ReceiveOutcome::RemoteDisconnect;
    }
    outcome = finalizeOutcome(outcome);
    operation.outcome = outcome;
    operation.phase.store(ReceivePhase::Finished);
    return {outcome, 0};
}

enum class StartReceiveResult { ImmediateData, ImmediateError, ImmediateRemoteDisconnect, Pending };

StartReceiveResult BeginReceiveOperation(const std::shared_ptr<ReceiveOperation> &operation)
{
    operation->phase.store(ReceivePhase::Starting);
    operation->event = GetPort().createEventW(nullptr, TRUE, FALSE, nullptr);
    if (operation->event == nullptr) {
        return StartReceiveResult::ImmediateError;
    }

    std::memset(&operation->overlapped, 0, sizeof(operation->overlapped));
    operation->overlapped.hEvent = operation->event;
    GetPort().resetEvent(operation->event);

    DWORD bytesReturned = 0;
    const BOOL started = GetPort().deviceIoControl(
        operation->asyncHandle, IOCTL_APD_AACP_RECEIVE, nullptr, 0, operation->buffer,
        static_cast<DWORD>(sizeof(operation->buffer)), &bytesReturned, &operation->overlapped);
    if (started) {
        operation->pending.store(false);
        operation->completedBytes = bytesReturned;
        operation->phase.store(ReceivePhase::Pending);
        return bytesReturned > 0 ? StartReceiveResult::ImmediateData
                                 : StartReceiveResult::ImmediateError;
    }

    const DWORD error = GetPort().getLastError();
    if (error == ERROR_IO_PENDING) {
        operation->pending.store(true);
        operation->phase.store(ReceivePhase::Pending);
        return StartReceiveResult::Pending;
    }
    if (error == ERROR_DEVICE_NOT_CONNECTED) {
        return StartReceiveResult::ImmediateRemoteDisconnect;
    }
    return StartReceiveResult::ImmediateError;
}

void RequestCancelOnActiveReceive(ReceiveCancelReason reason)
{
    std::shared_ptr<ReceiveOperation> operation;
    {
        std::lock_guard lock{g_state.stateMutex};
        operation = g_state.activeReceive;
        if (!operation) {
            return;
        }
        StoreCancelReason(*operation, reason);
    }

    if (operation->pending.load()) {
        SubmitCancelIo(*operation);
    }
}

std::vector<std::wstring> EnumerateDeviceInterfacePaths()
{
    if (g_state.useTestInterfacePaths) {
        return g_state.testInterfacePaths;
    }

    ULONG bufferLength = 0;
    const CONFIGRET configResult = CM_Get_Device_Interface_List_SizeW(
        &bufferLength, (LPGUID)&GUID_DEVINTERFACE_APD_AACP, nullptr,
        CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if (configResult != CR_SUCCESS || bufferLength <= 1) {
        return {};
    }

    std::vector<wchar_t> buffer(bufferLength, L'\0');
    const CONFIGRET listResult = CM_Get_Device_Interface_ListW(
        (LPGUID)&GUID_DEVINTERFACE_APD_AACP, nullptr, buffer.data(), bufferLength,
        CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if (listResult != CR_SUCCESS || buffer.front() == L'\0') {
        return {};
    }

    std::vector<std::wstring> paths;
    for (wchar_t *cursor = buffer.data(); *cursor != L'\0'; cursor += std::wcslen(cursor) + 1) {
        paths.emplace_back(cursor);
    }
    return paths;
}

void CloseDriverHandlesLocked()
{
    if (g_state.syncHandle != INVALID_HANDLE_VALUE) {
        GetPort().closeHandle(g_state.syncHandle);
        g_state.syncHandle = INVALID_HANDLE_VALUE;
    }
    if (g_state.asyncHandle != INVALID_HANDLE_VALUE) {
        GetPort().closeHandle(g_state.asyncHandle);
        g_state.asyncHandle = INVALID_HANDLE_VALUE;
    }
    g_state.devicePath.clear();
    g_state.loopbackMode = false;
}

bool QueryDriverStatusLocked(APD_AACP_STATUS &status)
{
    DWORD bytesReturned = 0;
    if (!GetPort().deviceIoControl(
            g_state.syncHandle, IOCTL_APD_AACP_GET_STATUS, nullptr, 0, &status, sizeof(status),
            &bytesReturned, nullptr))
    {
        return false;
    }

    return bytesReturned == sizeof(status) && status.AbiVersion == APD_AACP_ABI_VERSION &&
           status.StructureSize == sizeof(status);
}

bool OpenDriverDeviceLocked()
{
    if (g_state.syncHandle != INVALID_HANDLE_VALUE && g_state.asyncHandle != INVALID_HANDLE_VALUE) {
        APD_AACP_STATUS status{};
        return QueryDriverStatusLocked(status);
    }

    CloseDriverHandlesLocked();

    const auto paths = EnumerateDeviceInterfacePaths();
    if (paths.empty() || paths.size() != 1) {
        return false;
    }

    g_state.devicePath = paths.front();
    g_state.syncHandle = GetPort().createFileW(
        g_state.devicePath.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (g_state.syncHandle == INVALID_HANDLE_VALUE) {
        g_state.devicePath.clear();
        return false;
    }

    g_state.asyncHandle = GetPort().createFileW(
        g_state.devicePath.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED,
        nullptr);
    if (g_state.asyncHandle == INVALID_HANDLE_VALUE) {
        CloseDriverHandlesLocked();
        return false;
    }

    APD_AACP_STATUS status{};
    if (!QueryDriverStatusLocked(status)) {
        CloseDriverHandlesLocked();
        return false;
    }

    g_state.loopbackMode = false;
    return true;
}

int ReceiveViaDriver(uint8_t *buffer, std::size_t *inOutLength, uint32_t timeoutMs)
{
    std::shared_ptr<ReceiveOperation> operation;

    {
        std::unique_lock lock{g_state.stateMutex};
        if (g_state.connectedAddress == 0 || g_state.asyncHandle == INVALID_HANDLE_VALUE) {
            return -1;
        }
        if (g_state.activeReceive) {
            return MapReceiveOutcome(ReceiveOutcome::Busy, 0);
        }

        operation = std::make_shared<ReceiveOperation>();
        operation->asyncHandle = g_state.asyncHandle;
        operation->connectionEpoch = g_state.connectionEpoch.load(std::memory_order_acquire);
        g_state.activeReceive = operation;
    }

    const auto finish = [&](OwnerDrainResult drain) -> int {
        int mapped = MapReceiveOutcome(drain.outcome, 0);
        if (drain.outcome == ReceiveOutcome::Data) {
            const auto copyLength = std::min<std::size_t>(
                *inOutLength, static_cast<std::size_t>(drain.completedBytes));
            std::memcpy(buffer, operation->buffer, copyLength);
            *inOutLength = copyLength;
            mapped = static_cast<int>(copyLength);
        }
        ReleaseReceiveOperation(operation);
        return mapped;
    };

    const auto startResult = BeginReceiveOperation(operation);
    if (startResult == StartReceiveResult::ImmediateRemoteDisconnect) {
        ReleaseReceiveOperation(operation);
        return -2;
    }
    if (startResult == StartReceiveResult::ImmediateError) {
        ReleaseReceiveOperation(operation);
        return -1;
    }
    if (startResult == StartReceiveResult::ImmediateData) {
        return finish(DrainReceiveOperationOwner(*operation, false, false));
    }

    if (operation->cancelReason.load() != ReceiveCancelReason::None) {
        return finish(DrainReceiveOperationOwner(*operation, true, false));
    }

    const auto cancelPollDeadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    while (operation->cancelReason.load() == ReceiveCancelReason::None &&
           std::chrono::steady_clock::now() < cancelPollDeadline)
    {
        GetPort().sleep(1);
    }
    if (operation->cancelReason.load() != ReceiveCancelReason::None) {
        return finish(DrainReceiveOperationOwner(*operation, true, false));
    }

    const DWORD waitResult = GetPort().waitForSingleObject(operation->event, timeoutMs);
    bool cancellationRequested =
        operation->cancelReason.load() != ReceiveCancelReason::None;
    bool forceErrorAfterDrain = false;
    if (waitResult == WAIT_TIMEOUT) {
        StoreCancelReason(*operation, ReceiveCancelReason::InternalTimeout);
        cancellationRequested = true;
    }
    else if (waitResult == WAIT_FAILED) {
        StoreCancelReason(*operation, ReceiveCancelReason::InternalTimeout);
        cancellationRequested = true;
        forceErrorAfterDrain = true;
    }

    return finish(DrainReceiveOperationOwner(
        *operation, cancellationRequested, forceErrorAfterDrain));
}

void ResetLoopbackSessionLocked()
{
    g_state.loopbackCancelRequested = false;
    g_state.loopbackRemoteDisconnect = false;
    g_state.loopbackBuffer.clear();
    g_state.connectionEpoch.fetch_add(1, std::memory_order_acq_rel);
}

int ReceiveViaLoopback(uint8_t *buffer, std::size_t *inOutLength, uint32_t timeoutMs)
{
    const auto start = std::chrono::steady_clock::now();
    const auto deadline = start + std::chrono::milliseconds(timeoutMs);
    const uint32_t epochAtStart = g_state.connectionEpoch.load(std::memory_order_acquire);

    while (std::chrono::steady_clock::now() < deadline) {
        {
            std::lock_guard lock{g_state.stateMutex};
            if (g_state.connectionEpoch.load(std::memory_order_acquire) != epochAtStart) {
                return -2;
            }
            if (g_state.connectedAddress == 0) {
                return -2;
            }
            if (g_state.loopbackRemoteDisconnect) {
                g_state.loopbackRemoteDisconnect = false;
                return -2;
            }
            if (g_state.loopbackCancelRequested) {
                g_state.loopbackCancelRequested = false;
                return -3;
            }
            if (!g_state.loopbackBuffer.empty()) {
                const auto copyLength =
                    std::min<std::size_t>(*inOutLength, g_state.loopbackBuffer.size());
                std::memcpy(buffer, g_state.loopbackBuffer.data(), copyLength);
                *inOutLength = copyLength;
                g_state.loopbackBuffer.clear();
                return static_cast<int>(copyLength);
            }
        }

        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0) {
            break;
        }

        GetPort().sleep(static_cast<DWORD>(std::min<std::int64_t>(remaining.count(), 10)));
    }

    return 0;
}

} // namespace

#ifdef APD_AACP_BRIDGE_TEST_HOOKS
extern "C" APD_AACP_API void ApdAacp_SetLoopbackModeForTesting(bool enabled)
{
    std::lock_guard lock{g_state.stateMutex};
    g_state.testLoopbackEnabled = enabled;
    if (!enabled) {
        g_state.loopbackBuffer.clear();
        g_state.loopbackMode = false;
        g_state.loopbackReceiveDelayMs = 0;
        g_state.loopbackCancelRequested = false;
        g_state.loopbackRemoteDisconnect = false;
    }
}

extern "C" APD_AACP_API void ApdAacp_SetInterfacePathsForTesting(
    const wchar_t *const *paths, std::size_t count)
{
    std::lock_guard lock{g_state.stateMutex};
    g_state.testInterfacePaths.clear();
    if (paths != nullptr) {
        for (std::size_t i = 0; i < count; ++i) {
            if (paths[i] != nullptr) {
                g_state.testInterfacePaths.emplace_back(paths[i]);
            }
        }
    }
    g_state.useTestInterfacePaths = true;
}

extern "C" APD_AACP_API void ApdAacp_SetLoopbackReceiveDelayForTesting(uint32_t delayMs)
{
    std::lock_guard lock{g_state.stateMutex};
    g_state.loopbackReceiveDelayMs = delayMs;
}

extern "C" APD_AACP_API void ApdAacp_ClearInterfacePathsForTesting()
{
    std::lock_guard lock{g_state.stateMutex};
    g_state.testInterfacePaths.clear();
    g_state.useTestInterfacePaths = false;
}

extern "C" APD_AACP_API void ApdAacp_ResetBridgeTestStateForTesting()
{
    RequestCancelOnActiveReceive(ReceiveCancelReason::Disconnect);
    WaitForActiveReceiveDrain();

    {
        std::lock_guard lock{g_state.stateMutex};
        g_state.testLoopbackEnabled = false;
        g_state.loopbackMode = false;
        g_state.connectedAddress = 0;
        g_state.loopbackBuffer.clear();
        g_state.loopbackReceiveDelayMs = 0;
        g_state.loopbackCancelRequested = false;
        g_state.loopbackRemoteDisconnect = false;
        g_state.testInterfacePaths.clear();
        g_state.useTestInterfacePaths = false;
        g_state.connectionEpoch.store(0, std::memory_order_release);
        g_state.activeReceive.reset();
        CloseDriverHandlesLocked();
    }
}

extern "C" APD_AACP_API uint32_t ApdAacp_GetConnectionEpochForTesting()
{
    return g_state.connectionEpoch.load(std::memory_order_acquire);
}
#endif

extern "C" bool ApdAacp_IsAvailable()
{
    std::lock_guard lock{g_state.stateMutex};
    if (g_state.testLoopbackEnabled) {
        return true;
    }
    return OpenDriverDeviceLocked();
}

extern "C" bool ApdAacp_Connect(uint64_t bluetoothAddress)
{
    WaitForActiveReceiveDrain();

    std::lock_guard lock{g_state.stateMutex};

    if (g_state.testLoopbackEnabled) {
        ResetLoopbackSessionLocked();
        g_state.loopbackMode = true;
        g_state.connectedAddress = bluetoothAddress;
        return true;
    }

    if (!OpenDriverDeviceLocked()) {
        return false;
    }

    DWORD bytesReturned = 0;
    if (!GetPort().deviceIoControl(
            g_state.syncHandle, IOCTL_APD_AACP_CONNECT, nullptr, 0, nullptr, 0, &bytesReturned,
            nullptr))
    {
        return false;
    }

    g_state.connectedAddress = bluetoothAddress;
    g_state.loopbackBuffer.clear();
    g_state.connectionEpoch.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

extern "C" void ApdAacp_Disconnect()
{
    g_state.connectionEpoch.fetch_add(1, std::memory_order_acq_rel);

    RequestCancelOnActiveReceive(ReceiveCancelReason::Disconnect);
    WaitForActiveReceiveDrain();

    std::lock_guard lock{g_state.stateMutex};

    if (g_state.loopbackMode) {
        g_state.loopbackRemoteDisconnect = true;
        g_state.connectedAddress = 0;
        g_state.loopbackBuffer.clear();
        return;
    }

    if (g_state.syncHandle != INVALID_HANDLE_VALUE) {
        DWORD bytesReturned = 0;
        GetPort().deviceIoControl(
            g_state.syncHandle, IOCTL_APD_AACP_DISCONNECT, nullptr, 0, nullptr, 0, &bytesReturned,
            nullptr);
    }

    g_state.connectedAddress = 0;
    g_state.loopbackBuffer.clear();
}

extern "C" bool ApdAacp_Send(const uint8_t *data, std::size_t length)
{
    std::lock_guard lock{g_state.stateMutex};
    if (g_state.connectedAddress == 0 || data == nullptr || length == 0) {
        return false;
    }

    if (g_state.loopbackMode) {
        g_state.loopbackBuffer.assign(data, data + length);
        return true;
    }

    DWORD bytesReturned = 0;
    return GetPort().deviceIoControl(
               g_state.syncHandle, IOCTL_APD_AACP_SEND, const_cast<uint8_t *>(data),
               static_cast<DWORD>(length), nullptr, 0, &bytesReturned, nullptr) != FALSE;
}

extern "C" int ApdAacp_Receive(uint8_t *buffer, std::size_t *inOutLength, uint32_t timeoutMs)
{
    if (buffer == nullptr || inOutLength == nullptr) {
        return -1;
    }

    bool loopbackMode = false;
    {
        std::lock_guard lock{g_state.stateMutex};
        if (g_state.connectedAddress == 0) {
            return -1;
        }
        loopbackMode = g_state.loopbackMode;
    }

    if (loopbackMode) {
        return ReceiveViaLoopback(buffer, inOutLength, timeoutMs);
    }

    return ReceiveViaDriver(buffer, inOutLength, timeoutMs);
}

extern "C" void ApdAacp_CancelReceive()
{
    bool loopbackMode = false;
    {
        std::lock_guard lock{g_state.stateMutex};
        loopbackMode = g_state.loopbackMode;
        if (loopbackMode) {
            g_state.loopbackCancelRequested = true;
            return;
        }
    }
    RequestCancelOnActiveReceive(ReceiveCancelReason::UserCancel);
}
