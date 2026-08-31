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

bool Session::Connect(uint64_t bluetoothAddress)
{
    Disconnect();

    const auto generation = ++_deviceGeneration;

    {
        std::lock_guard lock{_mutex};
        if (!_transport->Connect(bluetoothAddress)) {
            LOG(Warn, "AACP transport connect failed for address {:#x}", bluetoothAddress);
            SessionState failed;
            failed.failureReason = SessionFailureReason::ConnectFailed;
            failed.deviceGeneration = generation;
            NotifyStateUnlocked(failed);
            return false;
        }

        _connectedAddress = bluetoothAddress;
        _handshakeStep = HandshakeStep::None;
        _handshakeRetries = 0;
        _handshakeDeadline = std::chrono::steady_clock::now() + _handshakeDeadlineDuration;
        _state = SessionState{};
        _state.connected = true;
        _state.deviceGeneration = generation;
        _running = true;
    }

    UpdateState(GetState());

    if (!SendHandshake()) {
        FailSession(SessionFailureReason::HandshakeSendFailed);
        return false;
    }

    _receiveThread = std::jthread{[this](std::stop_token stopToken) { ReceiveLoop(stopToken); }};
    return true;
}

void Session::Disconnect()
{
    _running = false;
    if (_transport) {
        _transport->CancelReceive();
    }

    _receiveThread.request_stop();
    if (_receiveThread.joinable()) {
        _receiveThread.join();
    }

    SessionState cleared;
    StateCallback callback;
    const auto generation = ++_deviceGeneration;
    {
        std::lock_guard lock{_mutex};
        if (_transport) {
            _transport->Disconnect();
        }
        _handshakeStep = HandshakeStep::None;
        _handshakeRetries = 0;
        _connectedAddress = 0;
        cleared.deviceGeneration = generation;
        _state = cleared;
        callback = _onStateChanged;
    }

    if (callback) {
        callback(cleared, generation);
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
    using namespace std::chrono_literals;

    while (!stopToken.stop_requested() && _running.load()) {
        if (IsHandshakeExpired()) {
            if (_handshakeRetries < kHandshakeMaxRetries) {
                ++_handshakeRetries;
                _handshakeDeadline = std::chrono::steady_clock::now() + _handshakeDeadlineDuration;
                if (!SendHandshake()) {
                    FailSession(SessionFailureReason::HandshakeSendFailed);
                    return;
                }
            }
            else {
                FailSession(SessionFailureReason::HandshakeTimeout);
                return;
            }
        }

        std::vector<uint8_t> buffer;
        buffer.resize(Aap::kMaxPacketSize);

        const auto result = _transport->Receive(buffer, 1000);
        switch (result) {
        case ReceiveResult::Ok:
            break;
        case ReceiveResult::Timeout:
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

void Session::NotifyStateUnlocked(const SessionState &state)
{
    _state = state;
    if (_onStateChanged) {
        _onStateChanged(state, state.deviceGeneration);
    }
}

void Session::UpdateState(const SessionState &state)
{
    StateCallback callback;
    uint64_t generation = 0;
    {
        std::lock_guard lock{_mutex};
        _state = state;
        generation = _state.deviceGeneration;
        callback = _onStateChanged;
    }

    if (callback) {
        callback(state, generation);
    }
}

void Session::HandleNotification(const Aap::ParsedNotification &notification)
{
    std::vector<uint8_t> outboundPacket;
    SessionState nextState;
    bool shouldNotify = false;

    {
        std::lock_guard lock{_mutex};
        nextState = _state;

        switch (notification.kind) {
        case Aap::NotificationKind::HandshakeAck:
            if (_handshakeStep != HandshakeStep::None) {
                LOG(Warn, "AACP handshake ACK received out of order");
                return;
            }
            outboundPacket.assign(
                Aap::Packets::Connection::kSetSpecificFeatures.begin(),
                Aap::Packets::Connection::kSetSpecificFeatures.end());
            _handshakeStep = HandshakeStep::AwaitingFeaturesAck;
            break;
        case Aap::NotificationKind::FeaturesAck:
            if (_handshakeStep != HandshakeStep::AwaitingFeaturesAck) {
                LOG(Warn, "AACP features ACK received out of order");
                FailSession(SessionFailureReason::HandshakeOutOfOrder);
                return;
            }
            outboundPacket.assign(
                Aap::Packets::Connection::kRequestNotifications.begin(),
                Aap::Packets::Connection::kRequestNotifications.end());
            _handshakeStep = HandshakeStep::Complete;
            nextState.handshakeComplete = true;
            shouldNotify = true;
            break;
        case Aap::NotificationKind::ListeningModeChanged:
            if (notification.listeningMode.has_value()) {
                nextState.listeningMode = notification.listeningMode;
                shouldNotify = true;
            }
            break;
        case Aap::NotificationKind::ConversationalAwarenessChanged:
            if (notification.conversationalAwareness.has_value()) {
                nextState.conversationalAwareness = notification.conversationalAwareness;
                shouldNotify = true;
            }
            break;
        case Aap::NotificationKind::BatteryStatus:
        case Aap::NotificationKind::EarDetection:
        case Aap::NotificationKind::Metadata:
        case Aap::NotificationKind::Unknown:
            break;
        }

        if (shouldNotify) {
            _state = nextState;
        }
    }

    if (!outboundPacket.empty()) {
        if (!WritePacket(outboundPacket, true)) {
            FailSession(SessionFailureReason::HandshakeSendFailed);
            return;
        }
    }

    if (shouldNotify) {
        UpdateState(nextState);
    }
}

bool Session::SendHandshake()
{
    return WritePacket(
        std::vector<uint8_t>(
            Aap::Packets::Connection::kHandshake.begin(),
            Aap::Packets::Connection::kHandshake.end()),
        true);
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
        callback(failed, failed.deviceGeneration);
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

} // namespace Core::Aacp
