//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//

#include "AacpSession.h"

#include <chrono>
#include <condition_variable>
#include <utility>

#include "../Aap/AapPackets.h"
#include "../../Logger.h"

namespace Core::Aacp {

namespace {

struct ReceiveStartGate {
    std::mutex mutex;
    std::condition_variable_any cv;
    bool open{false};
};

struct ConnectCallbackContext;
thread_local ConnectCallbackContext *activeConnectCallback = nullptr;

struct ConnectCallbackContext {
    explicit ConnectCallbackContext(Session *currentSession)
        : session{currentSession}, previous{activeConnectCallback}
    {
        activeConnectCallback = this;
    }

    ~ConnectCallbackContext()
    {
        activeConnectCallback = previous;
    }

    Session *session;
    ConnectCallbackContext *previous;
    bool disconnected{false};
};

void MarkConnectCallbackDisconnected(Session *session)
{
    for (auto *context = activeConnectCallback; context != nullptr; context = context->previous) {
        if (context->session == session) {
            context->disconnected = true;
        }
    }
}

bool ApplyBatteryComponents(
    SessionState &state, const std::vector<Aap::BatteryComponent> &batteries)
{
    bool applied = false;

    for (const auto &battery : batteries) {
        const BatteryLevel level{
            battery.level, battery.status == Aap::BatteryComponent::Status::Charging};

        switch (battery.component) {
        case Aap::BatteryComponent::Component::Left:
            state.leftBattery = level;
            applied = true;
            break;
        case Aap::BatteryComponent::Component::Right:
            state.rightBattery = level;
            applied = true;
            break;
        case Aap::BatteryComponent::Component::Case:
            state.caseBattery = level;
            applied = true;
            break;
        case Aap::BatteryComponent::Component::Headset:
            // Single-headset models such as AirPods Max report one combined level.
            state.leftBattery = level;
            state.rightBattery = level;
            applied = true;
            break;
        }
    }

    return applied;
}

} // namespace

thread_local Session *Session::_receiveThreadSession = nullptr;

Session::Session(std::unique_ptr<Transport> transport) : _transport{std::move(transport)} {}

Session::~Session()
{
    SetOnStateChanged({});
    Disconnect();
}

bool Session::IsAvailable() const
{
    return _transport && _transport->IsAvailable();
}

void Session::StopReceiveThread()
{
    _running = false;
    if (_transport) {
        _transport->CancelReceive();
    }

    _receiveThread.request_stop();
    if (_receiveThread.joinable() && _receiveThread.get_id() != std::this_thread::get_id()) {
        _receiveThread.join();
    }
}

void Session::ResetSessionFieldsLocked()
{
    _handshakeStep = HandshakeStep::None;
    _handshakeRetries = 0;
}

bool Session::Connect(uint64_t bluetoothAddress)
{
    if (_receiveThreadSession == this) {
        LOG(Warn, "AACP Connect rejected from the receive-thread callback");
        return false;
    }

    SessionState notifyState;
    uint64_t deviceGeneration = 0;
    bool success = false;
    bool result = false;
    std::shared_ptr<ReceiveStartGate> receiveStartGate;

    {
        std::lock_guard lifecycleLock{_lifecycleMutex};
        {
            std::lock_guard commandLock{_transportCommandMutex};
            _disconnectRequested = false;
            deviceGeneration = ++_deviceGeneration;
            std::lock_guard lock{_mutex};
            ResetSessionFieldsLocked();
            _state = SessionState{};
            _state.deviceGeneration = deviceGeneration;
            _running = false;
        }

        StopReceiveThread();

        {
            std::lock_guard commandLock{_transportCommandMutex};
            if (_transport) {
                _transport->Disconnect();
            }

            if (_disconnectRequested.exchange(false)) {
                notifyState = GetState();
            }
            else {
                const bool transportConnected =
                    _transport != nullptr && _transport->Connect(bluetoothAddress);

                if (!transportConnected) {
                    LOG(Warn, "AACP transport connect failed for address {:#x}", bluetoothAddress);
                    std::lock_guard lock{_mutex};
                    _state = SessionState{};
                    _state.failureReason = SessionFailureReason::ConnectFailed;
                    _state.deviceGeneration = deviceGeneration;
                    notifyState = _state;
                }
                else if (_disconnectRequested.exchange(false)) {
                    _transport->Disconnect();
                    notifyState = GetState();
                }
                else {
                    {
                        std::lock_guard lock{_mutex};
                        _handshakeStep = HandshakeStep::None;
                        _handshakeRetries = 0;
                        _handshakeDeadline =
                            std::chrono::steady_clock::now() + _handshakeDeadlineDuration;
                        _state = SessionState{};
                        _state.connected = true;
                        _state.deviceGeneration = deviceGeneration;
                        _running = true;
                    }

                    if (!SendCurrentHandshakePacket(deviceGeneration, true)) {
                        _transport->Disconnect();
                        std::lock_guard lock{_mutex};
                        _state.connected = false;
                        _state.failureReason = SessionFailureReason::HandshakeSendFailed;
                        _running = false;
                        notifyState = _state;
                    }
                    else {
                        notifyState = GetState();
                        success = true;
                    }
                }
            }
        }

        if (success) {
            receiveStartGate = std::make_shared<ReceiveStartGate>();
            _receiveThread = std::jthread{
                [this, deviceGeneration, receiveStartGate](std::stop_token stopToken) mutable {
                    std::unique_lock gateLock{receiveStartGate->mutex};
                    if (!receiveStartGate->cv.wait(gateLock, stopToken, [&receiveStartGate]() {
                            return receiveStartGate->open;
                        }))
                    {
                        return;
                    }
                    gateLock.unlock();
                    ReceiveLoopForGeneration(stopToken, deviceGeneration);
                }};
        }

        // Decide the outcome while the lifecycle lock is still held. Reading the generation and
        // the state after unlocking races the Disconnect waiting on the same mutex, which bumps
        // the generation and clears the state, and reports failure for a connect that completed.
        {
            std::lock_guard lock{_mutex};
            result = success && _deviceGeneration.load() == deviceGeneration && _state.connected;
        }
    }

    {
        // A Disconnect from this callback stack still has to make Connect report failure; one
        // another thread issues concurrently must not, because it supersedes a completed connect.
        ConnectCallbackContext callbackContext{this};

        InvokeCallback(notifyState, deviceGeneration);

        if (callbackContext.disconnected) {
            result = false;
        }
    }

    if (receiveStartGate) {
        {
            std::lock_guard gateLock{receiveStartGate->mutex};
            receiveStartGate->open = true;
        }
        receiveStartGate->cv.notify_all();
    }
    return result;
}

void Session::Disconnect()
{
    // Thread-local contexts distinguish callback-stack reentrancy from another thread's race.
    MarkConnectCallbackDisconnected(this);

    if (_receiveThreadSession == this) {
        DisconnectFromReceiveThread();
        return;
    }

    SessionState cleared;
    uint64_t generation = 0;
    bool shouldNotify = false;

    {
        std::lock_guard lifecycleLock{_lifecycleMutex};
        {
            std::lock_guard commandLock{_transportCommandMutex};
            _disconnectRequested = false;
            generation = ++_deviceGeneration;
            std::lock_guard lock{_mutex};
            shouldNotify = _state.connected || _state.handshakeComplete ||
                           _state.failureReason != SessionFailureReason::None;
            ResetSessionFieldsLocked();
            cleared.deviceGeneration = generation;
            _state = cleared;
            _running = false;
        }

        StopReceiveThread();
        {
            std::lock_guard commandLock{_transportCommandMutex};
            if (_transport) {
                _transport->Disconnect();
            }
            _disconnectRequested = false;
        }
    }

    if (shouldNotify) {
        InvokeCallback(cleared, generation);
    }
}

void Session::DisconnectFromReceiveThread()
{
    std::unique_lock lifecycleLock{_lifecycleMutex, std::try_to_lock};
    if (!lifecycleLock.owns_lock()) {
        _disconnectRequested = true;
        _running = false;
        return;
    }

    uint64_t generation = 0;
    SessionState cleared;
    bool shouldNotify = false;
    {
        std::lock_guard commandLock{_transportCommandMutex};
        generation = ++_deviceGeneration;
        {
            std::lock_guard lock{_mutex};
            shouldNotify = _state.connected || _state.handshakeComplete ||
                           _state.failureReason != SessionFailureReason::None;
            ResetSessionFieldsLocked();
            cleared.deviceGeneration = generation;
            _state = cleared;
            _running = false;
        }

        StopReceiveThread();
        if (_transport) {
            _transport->Disconnect();
        }
        _disconnectRequested = false;
    }

    lifecycleLock.unlock();

    if (shouldNotify) {
        InvokeCallback(cleared, generation);
    }
}

bool Session::SetListeningMode(Aap::ListeningMode mode)
{
    return WritePacket(Aap::Packets::NoiseControl::ForMode(mode));
}

bool Session::SetConversationalAwareness(bool enabled)
{
    return WritePacket(
        enabled ? Aap::Packets::ConversationalAwareness::Enabled()
                : Aap::Packets::ConversationalAwareness::Disabled());
}

SessionState Session::GetState() const
{
    std::lock_guard lock{_mutex};
    return _state;
}

uint64_t Session::GetDeviceGeneration() const
{
    return _deviceGeneration.load();
}

void Session::SetOnStateChanged(StateCallback callback)
{
    std::lock_guard lock{_mutex};
    _onStateChanged = std::move(callback);
}

void Session::ReceiveLoopForGeneration(std::stop_token stopToken, uint64_t generation)
{
    struct ReceiveThreadMarker {
        Session *&slot;
        Session *previous{nullptr};

        ReceiveThreadMarker(Session *&current, Session *session) : slot{current}, previous{current}
        {
            slot = session;
        }

        ~ReceiveThreadMarker()
        {
            slot = previous;
        }
    } receiveThreadMarker{_receiveThreadSession, this};

    while (!stopToken.stop_requested() && _running.load() && _deviceGeneration.load() == generation)
    {
        if (HandleHandshakeExpiry(generation)) {
            return;
        }

        std::vector<uint8_t> buffer;
        buffer.resize(Aap::kMaxPacketSize);

        const auto result =
            _transport->Receive(buffer, static_cast<uint32_t>(kReceivePollInterval.count()));
        switch (result) {
        case ReceiveResult::Ok:
            break;
        case ReceiveResult::Timeout:
            if (HandleHandshakeExpiry(generation)) {
                return;
            }
            continue;
        case ReceiveResult::Cancelled:
            return;
        case ReceiveResult::RemoteDisconnect:
            FailSession(SessionFailureReason::TransportError, generation);
            return;
        case ReceiveResult::Error:
            FailSession(SessionFailureReason::TransportError, generation);
            return;
        }

        const auto notification = Aap::NotificationParser::Parse(buffer);
        if (!notification.has_value()) {
            LOG(Trace, "AACP received unhandled packet ({} bytes)", buffer.size());
            continue;
        }

        HandleNotification(*notification, generation);
    }
}

void Session::InvokeCallback(const SessionState &state, uint64_t generation)
{
    StateCallback callback;
    {
        std::lock_guard lock{_mutex};
        callback = _onStateChanged;
    }

    if (callback) {
        callback(state, generation);
    }
}

Session::NotificationPlan
Session::PlanNotification(const Aap::ParsedNotification &notification, uint64_t generation)
{
    NotificationPlan plan;
    std::lock_guard lock{_mutex};
    if (!_state.connected || _state.deviceGeneration != generation) {
        return plan;
    }
    plan.notifyState = _state;

    switch (notification.kind) {
    case Aap::NotificationKind::HandshakeAck:
        if (_handshakeStep != HandshakeStep::None) {
            LOG(Warn, "AACP handshake ACK received out of order");
            return plan;
        }
        plan.outboundPacket.assign(
            Aap::Packets::Connection::kSetSpecificFeatures.begin(),
            Aap::Packets::Connection::kSetSpecificFeatures.end());
        _handshakeStep = HandshakeStep::AwaitingFeaturesAck;
        break;
    case Aap::NotificationKind::FeaturesAck:
        if (_handshakeStep != HandshakeStep::AwaitingFeaturesAck) {
            LOG(Warn, "AACP features ACK received out of order");
            plan.failure = SessionFailureReason::HandshakeOutOfOrder;
            return plan;
        }
        plan.outboundPacket.assign(
            Aap::Packets::Connection::kRequestNotifications.begin(),
            Aap::Packets::Connection::kRequestNotifications.end());
        _handshakeStep = HandshakeStep::Complete;
        plan.notifyState->handshakeComplete = true;
        plan.shouldNotify = true;
        break;
    case Aap::NotificationKind::ListeningModeChanged:
        if (notification.listeningMode.has_value()) {
            plan.notifyState->listeningMode = notification.listeningMode;
            plan.shouldNotify = true;
        }
        break;
    case Aap::NotificationKind::ConversationalAwarenessChanged:
        if (notification.conversationalAwareness.has_value()) {
            plan.notifyState->conversationalAwareness = notification.conversationalAwareness;
            plan.shouldNotify = true;
        }
        break;
    case Aap::NotificationKind::BatteryStatus:
        if (ApplyBatteryComponents(*plan.notifyState, notification.batteries)) {
            plan.shouldNotify = true;
        }
        else {
            plan.notifyState.reset();
            plan.shouldNotify = false;
        }
        break;
    case Aap::NotificationKind::EarDetection:
        if (notification.earDetection.has_value()) {
            plan.notifyState->earDetection = notification.earDetection;
            plan.shouldNotify = true;
        }
        else {
            plan.notifyState.reset();
            plan.shouldNotify = false;
        }
        break;
    case Aap::NotificationKind::Metadata:
        // Windows already supplies the paired device name. Keep unverified AACP identity metadata
        // out of SessionState until a real packet confirms its layout and fallback priority.
        [[fallthrough]];
    case Aap::NotificationKind::Unknown:
        plan.notifyState.reset();
        plan.shouldNotify = false;
        break;
    }

    if (plan.notifyState.has_value()) {
        _state = *plan.notifyState;
    }

    return plan;
}

void Session::HandleNotification(const Aap::ParsedNotification &notification, uint64_t generation)
{
    auto plan = PlanNotification(notification, generation);

    if (plan.failure.has_value()) {
        FailSession(*plan.failure, generation);
        return;
    }

    if (!plan.outboundPacket.empty()) {
        if (!WritePacket(plan.outboundPacket, true, generation)) {
            FailSession(SessionFailureReason::HandshakeSendFailed, generation);
            return;
        }
    }

    if (plan.shouldNotify && plan.notifyState.has_value()) {
        InvokeCallback(*plan.notifyState, generation);
    }
}

bool Session::SendCurrentHandshakePacket(uint64_t generation, bool commandLockHeld)
{
    HandshakeStep step;
    {
        std::lock_guard lock{_mutex};
        if (!_state.connected || _state.deviceGeneration != generation) {
            return false;
        }
        step = _handshakeStep;
    }

    std::vector<uint8_t> packet;
    switch (step) {
    case HandshakeStep::None:
        packet.assign(
            Aap::Packets::Connection::kHandshake.begin(),
            Aap::Packets::Connection::kHandshake.end());
        break;
    case HandshakeStep::AwaitingFeaturesAck:
        packet.assign(
            Aap::Packets::Connection::kSetSpecificFeatures.begin(),
            Aap::Packets::Connection::kSetSpecificFeatures.end());
        break;
    case HandshakeStep::Complete:
        return true;
    }

    if (commandLockHeld) {
        return SendPacketWhileCommandLocked(packet);
    }
    return WritePacket(packet, true, generation);
}

bool Session::WritePacket(
    const std::vector<uint8_t> &packet, bool allowBeforeHandshakeComplete,
    std::optional<uint64_t> expectedGeneration)
{
    std::unique_lock commandLock{_transportCommandMutex, std::try_to_lock};
    if (!commandLock.owns_lock()) {
        return false;
    }

    {
        std::lock_guard lock{_mutex};
        if (!_state.connected) {
            return false;
        }
        if (expectedGeneration.has_value() && _state.deviceGeneration != *expectedGeneration) {
            return false;
        }
        if (!allowBeforeHandshakeComplete && !_state.handshakeComplete) {
            LOG(Warn, "AACP control command rejected before handshake completion");
            return false;
        }
    }

    return SendPacketWhileCommandLocked(packet);
}

bool Session::SendPacketWhileCommandLocked(const std::vector<uint8_t> &packet)
{
    if (!_transport) {
        return false;
    }
    if (!_transport->Send(packet)) {
        LOG(Warn, "AACP send failed ({} bytes)", packet.size());
        return false;
    }
    return true;
}

void Session::FailSession(SessionFailureReason reason, uint64_t generation)
{
    std::unique_lock lifecycleLock{_lifecycleMutex, std::defer_lock};
    if (_receiveThreadSession == this) {
        if (!lifecycleLock.try_lock()) {
            return;
        }
    }
    else {
        lifecycleLock.lock();
    }

    SessionState failed;
    {
        std::lock_guard commandLock{_transportCommandMutex};
        {
            std::lock_guard lock{_mutex};
            if (!_state.connected || _state.deviceGeneration != generation) {
                return;
            }
            _running = false;
            failed = _state;
            failed.connected = false;
            failed.handshakeComplete = false;
            failed.failureReason = reason;
            failed.listeningMode.reset();
            failed.conversationalAwareness.reset();
            _state = failed;
            _handshakeStep = HandshakeStep::None;
        }

        if (_transport) {
            _transport->Disconnect();
        }
    }
    lifecycleLock.unlock();
    InvokeCallback(failed, failed.deviceGeneration);
}

void Session::SetHandshakeDeadlineForTesting(std::chrono::milliseconds deadline)
{
    std::lock_guard lock{_mutex};
    _handshakeDeadlineDuration = deadline;
}

bool Session::IsHandshakeExpired(uint64_t generation) const
{
    std::lock_guard lock{_mutex};
    if (!_state.connected || _state.deviceGeneration != generation) {
        return false;
    }
    if (_handshakeStep == HandshakeStep::Complete) {
        return false;
    }
    return std::chrono::steady_clock::now() >= _handshakeDeadline;
}

bool Session::HandleHandshakeExpiry(uint64_t generation)
{
    if (!IsHandshakeExpired(generation)) {
        return false;
    }

    int retries = 0;
    {
        std::lock_guard lock{_mutex};
        if (!_state.connected || _state.deviceGeneration != generation ||
            _handshakeStep == HandshakeStep::Complete)
        {
            return false;
        }
        retries = _handshakeRetries;
    }

    if (retries < kHandshakeMaxRetries) {
        {
            std::lock_guard lock{_mutex};
            if (!_state.connected || _state.deviceGeneration != generation ||
                _handshakeStep == HandshakeStep::Complete)
            {
                return false;
            }
            ++_handshakeRetries;
            _handshakeDeadline = std::chrono::steady_clock::now() + _handshakeDeadlineDuration;
        }
        if (!SendCurrentHandshakePacket(generation, false)) {
            FailSession(SessionFailureReason::HandshakeSendFailed, generation);
            return true;
        }
        return false;
    }

    FailSession(SessionFailureReason::HandshakeTimeout, generation);
    return true;
}

} // namespace Core::Aacp
