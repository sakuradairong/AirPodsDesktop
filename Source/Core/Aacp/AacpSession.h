//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>
#include <vector>

#include "../Aap/AapNotificationParser.h"
#include "../Aap/ListeningMode.h"
#include "AacpTransport_abstract.h"

namespace Core::Aacp {

struct SessionState {
    bool connected{false};
    bool handshakeComplete{false};
    std::optional<Aap::ListeningMode> listeningMode;
    std::optional<bool> conversationalAwareness;
};

class Session
{
public:
    using StateCallback = std::function<void(const SessionState &)>;
    using BatteryCallback = std::function<void(const Aap::ParsedNotification &)>;

    explicit Session(std::unique_ptr<Transport> transport = CreatePlatformTransport());
    ~Session();

    bool IsAvailable() const;
    bool Connect(uint64_t bluetoothAddress);
    void Disconnect();

    bool SetListeningMode(Aap::ListeningMode mode);
    bool SetConversationalAwareness(bool enabled);

    SessionState GetState() const;
    void SetOnStateChanged(StateCallback callback);

    void PumpOnce();
    void ReceiveLoop(std::stop_token stopToken);

private:
    std::unique_ptr<Transport> _transport;
    mutable std::mutex _mutex;
    SessionState _state;
    StateCallback _onStateChanged;
    std::jthread _receiveThread;
    std::atomic<bool> _running{false};
    enum class HandshakeStep { None, AwaitingFeaturesAck, Complete } _handshakeStep{HandshakeStep::None};

    void UpdateState(const SessionState &state);
    void HandleNotification(const Aap::ParsedNotification &notification);
    void SendHandshake();
    bool WritePacket(const std::vector<uint8_t> &packet);
};

} // namespace Core::Aacp
