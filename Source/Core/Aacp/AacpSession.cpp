//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//

#include "AacpSession.h"

#include <chrono>
#include <utility>

#include "../Aap/AapPackets.h"
#include "../../Logger.h"

namespace Core::Aacp {

Session::Session(std::unique_ptr<Transport> transport) : _transport{std::move(transport)} {}

Session::~Session()
{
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
    if (_receiveThread.joinable()) {
        _receiveThread.join();
    }
}

void Session::DisconnectTransportIfOwner(uint64_t lifecycleGeneration)
{
    if (_transport && lifecycleGeneration == _lifecycleGeneration.load()) {
        _transport->Disconnect();
    }
}

void Session::ResetSessionFieldsLocked()
{
    _handshakeStep = HandshakeStep::None;
    _handshakeRetries = 0;
    _connectedAddress = 0;
}

bool Session::Connect(uint64_t bluetoothAddress)
{
    uint64_t lifecycleGeneration = 0;

    {
        std::lock_guard lifecycleLock{_lifecycleMutex};
        lifecycleGeneration = ++_lifecycleGeneration;

        StopReceiveThread();
        DisconnectTransportIfOwner(lifecycleGeneration);

        std::lock_guard lock{_mutex};
        ResetSessionFieldsLocked();
        _running = false;
    }

    const bool transportConnected =
        _transport != nullptr && _transport->Connect(bluetoothAddress);

    const auto deviceGeneration = ++_deviceGeneration;

    SessionState notifyState;
    StateCallback callback;
    bool connectFailed = false;
    bool superseded = false;
    bool startReceiveThread = false;

    {
        std::lock_guard lifecycleLock{_lifecycleMutex};
        std::lock_guard lock{_mutex};
        if (lifecycleGeneration != _lifecycleGeneration.load()) {
            superseded = true;
            connectFailed = true;
        }
        else if (!transportConnected) {
            LOG(Warn, "AACP transport connect failed for address {:#x}", bluetoothAddress);
            connectFailed = true;
            _state = SessionState{};
            _state.failureReason = SessionFailureReason::ConnectFailed;
            _state.deviceGeneration = deviceGeneration;
            notifyState = _state;
            callback = _onStateChanged;
        }
        else {
            _connectedAddress = bluetoothAddress;
            _handshakeStep = HandshakeStep::None;
            _handshakeRetries = 0;
            _handshakeDeadline = std::chrono::steady_clock::now() + _handshakeDeadlineDuration;
            _state = SessionState{};
            _state.connected = true;
            _state.deviceGeneration = deviceGeneration;
            _running = true;
            startReceiveThread = true;
        }
    }

    if (superseded || connectFailed) {
        if (transportConnected) {
            DisconnectTransportIfOwner(lifecycleGeneration);
        }
        if (callback) {
            InvokeCallback(notifyState, deviceGeneration);
        }
        return false;
    }

    UpdateState(GetState());

    if (!SendCurrentHandshakePacket()) {
        CloseTransport();
        FailSession(SessionFailureReason::HandshakeSendFailed);
        return false;
    }

    if (startReceiveThread) {
        _receiveThread = std::jthread{[this](std::stop_token stopToken) { ReceiveLoop(stopToken); }};
    }
    return true;
}

void Session::Disconnect()
{
    SessionState cleared;
    StateCallback callback;
    uint64_t generation = 0;

    {
        std::lock_guard lifecycleLock{_lifecycleMutex};
        ++_lifecycleGeneration;

        StopReceiveThread();
        if (_transport) {
            _transport->Disconnect();
        }

        generation = ++_deviceGeneration;
        bool hadActiveSession = false;
        {
            std::lock_guard lock{_mutex};
            hadActiveSession = _state.connected || _state.handshakeComplete ||
                _state.failureReason != SessionFailureReason::None;
            ResetSessionFieldsLocked();
            cleared.deviceGeneration = generation;
            _state = cleared;
            _running = false;
            if (hadActiveSession) {
                callback = _onStateChanged;
            }
        }
    }

    if (callback) {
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

void Session::ReceiveLoop(std::stop_token stopToken)
{
    while (!stopToken.stop_requested() && _running.load()) {
        if (HandleHandshakeExpiry()) {
            return;
        }

        std::vector<uint8_t> buffer;
        buffer.resize(Aap::kMaxPacketSize);

        const auto result = _transport->Receive(
            buffer, static_cast<uint32_t>(kReceivePollInterval.count()));
        switch (result) {
        case ReceiveResult::Ok:
            break;
        case ReceiveResult::Timeout:
            if (HandleHandshakeExpiry()) {
                return;
            }
            continue;
        case ReceiveResult::Cancelled:
            return;
        case ReceiveResult::RemoteDisconnect:
            FailSession(SessionFailureReason::TransportError);
            return;
        case ReceiveResult::Error:
            FailSession(SessionFailureReason::TransportError);
            return;
        }

        const auto notification = Aap::NotificationParser::Parse(buffer);
        if (!notification.has_value()) {
            LOG(Trace, "AACP received unhandled packet ({} bytes)", buffer.size());
            continue;
        }

        HandleNotification(*notification);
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

void Session::UpdateState(const SessionState &state)
{
    {
        std::lock_guard lock{_mutex};
        _state = state;
    }
    InvokeCallback(state, state.deviceGeneration);
}

Session::NotificationPlan Session::PlanNotification(const Aap::ParsedNotification &notification)
{
    NotificationPlan plan;
    std::lock_guard lock{_mutex};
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
    case Aap::NotificationKind::EarDetection:
    case Aap::NotificationKind::Metadata:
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

void Session::HandleNotification(const Aap::ParsedNotification &notification)
{
    auto plan = PlanNotification(notification);

    if (plan.failure.has_value()) {
        CloseTransport();
        FailSession(*plan.failure);
        return;
    }

    if (!plan.outboundPacket.empty()) {
        if (!WritePacket(plan.outboundPacket, true)) {
            CloseTransport();
            FailSession(SessionFailureReason::HandshakeSendFailed);
            return;
        }
    }

    if (plan.shouldNotify && plan.notifyState.has_value()) {
        UpdateState(*plan.notifyState);
    }
}

bool Session::SendCurrentHandshakePacket()
{
    HandshakeStep step;
    {
        std::lock_guard lock{_mutex};
        step = _handshakeStep;
    }

    switch (step) {
    case HandshakeStep::None:
        return WritePacket(
            std::vector<uint8_t>(
                Aap::Packets::Connection::kHandshake.begin(),
                Aap::Packets::Connection::kHandshake.end()),
            true);
    case HandshakeStep::AwaitingFeaturesAck:
        return WritePacket(
            std::vector<uint8_t>(
                Aap::Packets::Connection::kSetSpecificFeatures.begin(),
                Aap::Packets::Connection::kSetSpecificFeatures.end()),
            true);
    case HandshakeStep::Complete:
        return true;
    }

    return false;
}

bool Session::WritePacket(const std::vector<uint8_t> &packet, bool allowBeforeHandshakeComplete)
{
    {
        std::lock_guard lock{_mutex};
        if (!_state.connected) {
            return false;
        }
        if (!allowBeforeHandshakeComplete && !_state.handshakeComplete) {
            LOG(Warn, "AACP control command rejected before handshake completion");
            return false;
        }
    }

    if (!_transport->Send(packet)) {
        LOG(Warn, "AACP send failed ({} bytes)", packet.size());
        return false;
    }
    return true;
}

void Session::FailSession(SessionFailureReason reason)
{
    _running = false;
    if (_transport) {
        _transport->CancelReceive();
    }

    SessionState failed;
    StateCallback callback;
    {
        std::lock_guard lock{_mutex};
        failed = _state;
        failed.connected = false;
        failed.handshakeComplete = false;
        failed.failureReason = reason;
        failed.listeningMode.reset();
        failed.conversationalAwareness.reset();
        _state = failed;
        _handshakeStep = HandshakeStep::None;
        callback = _onStateChanged;
    }

    if (callback) {
        InvokeCallback(failed, failed.deviceGeneration);
    }
}

void Session::CloseTransport()
{
    if (_transport) {
        _transport->Disconnect();
    }
}

void Session::SetHandshakeDeadlineForTesting(std::chrono::milliseconds deadline)
{
    std::lock_guard lock{_mutex};
    _handshakeDeadlineDuration = deadline;
}

bool Session::IsHandshakeExpired() const
{
    std::lock_guard lock{_mutex};
    if (_handshakeStep == HandshakeStep::Complete) {
        return false;
    }
    return std::chrono::steady_clock::now() >= _handshakeDeadline;
}

bool Session::HandleHandshakeExpiry()
{
    if (!IsHandshakeExpired()) {
        return false;
    }

    int retries = 0;
    {
        std::lock_guard lock{_mutex};
        if (_handshakeStep == HandshakeStep::Complete) {
            return false;
        }
        retries = _handshakeRetries;
    }

    if (retries < kHandshakeMaxRetries) {
        {
            std::lock_guard lock{_mutex};
            ++_handshakeRetries;
            _handshakeDeadline = std::chrono::steady_clock::now() + _handshakeDeadlineDuration;
        }
        if (!SendCurrentHandshakePacket()) {
            CloseTransport();
            FailSession(SessionFailureReason::HandshakeSendFailed);
            return true;
        }
        return false;
    }

    CloseTransport();
    FailSession(SessionFailureReason::HandshakeTimeout);
    return true;
}

} // namespace Core::Aacp
