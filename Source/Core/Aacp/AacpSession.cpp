//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//

#include "AacpSession.h"

#include <chrono>
#include <thread>

#include "../Aap/AapNotificationParser.h"
#include "../Aap/AapPackets.h"
#include "../Logger.h"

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
    {
        std::lock_guard lock{_mutex};

        if (!_transport->Connect(bluetoothAddress)) {
            LOG(Warn, "AACP transport connect failed for address {:#x}", bluetoothAddress);
            return false;
        }

        _handshakeStep = HandshakeStep::None;
        SessionState state;
        state.connected = true;
        _state = state;
        _running = true;
    }

    UpdateState(GetState());
    SendHandshake();

    _receiveThread = std::jthread{[this](std::stop_token stopToken) { ReceiveLoop(stopToken); }};
    return true;
}

void Session::Disconnect()
{
    _running = false;
    _receiveThread.request_stop();
    if (_receiveThread.joinable()) {
        _receiveThread.join();
    }

    std::lock_guard lock{_mutex};
    _transport->Disconnect();
    _handshakeStep = HandshakeStep::None;
    SessionState state;
    UpdateState(state);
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

void Session::SetOnStateChanged(StateCallback callback)
{
    std::lock_guard lock{_mutex};
    _onStateChanged = std::move(callback);
}

void Session::PumpOnce()
{
    if (!_running.load()) {
        return;
    }

    std::vector<uint8_t> buffer;
    buffer.resize(Aap::kMaxPacketSize);

    if (!_transport->Receive(buffer, 5000)) {
        return;
    }

    const auto notification = Aap::NotificationParser::Parse(buffer);
    if (!notification.has_value()) {
        LOG(Trace, "AACP received unhandled packet ({} bytes)", buffer.size());
        return;
    }

    HandleNotification(*notification);
}

void Session::ReceiveLoop(std::stop_token stopToken)
{
    using namespace std::chrono_literals;

    while (!stopToken.stop_requested() && _running.load()) {
        PumpOnce();
        std::this_thread::sleep_for(10ms);
    }
}

void Session::UpdateState(const SessionState &state)
{
    StateCallback callback;
    {
        std::lock_guard lock{_mutex};
        _state = state;
        callback = _onStateChanged;
    }

    if (callback) {
        callback(state);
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
            outboundPacket.assign(
                Aap::Packets::Connection::kSetSpecificFeatures.begin(),
                Aap::Packets::Connection::kSetSpecificFeatures.end());
            _handshakeStep = HandshakeStep::AwaitingFeaturesAck;
            break;
        case Aap::NotificationKind::FeaturesAck:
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
        case Aap::NotificationKind::Metadata:
        case Aap::NotificationKind::Unknown:
            break;
        }

        if (shouldNotify) {
            _state = nextState;
        }
    }

    if (!outboundPacket.empty()) {
        WritePacket(outboundPacket);
    }

    if (shouldNotify) {
        UpdateState(nextState);
    }
}

void Session::SendHandshake()
{
    WritePacket(std::vector<uint8_t>(
        Aap::Packets::Connection::kHandshake.begin(), Aap::Packets::Connection::kHandshake.end()));
}

bool Session::WritePacket(const std::vector<uint8_t> &packet)
{
    if (!_transport->Send(packet)) {
        LOG(Warn, "AACP send failed ({} bytes)", packet.size());
        return false;
    }
    return true;
}

} // namespace Core::Aacp
