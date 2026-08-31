//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//

#pragma once

#include <atomic>
#include <chrono>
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

enum class SessionFailureReason {
    None,
    ConnectFailed,
    HandshakeSendFailed,
    HandshakeTimeout,
    HandshakeOutOfOrder,
    TransportError,
};

struct SessionState {
    bool connected{false};
    bool handshakeComplete{false};
    SessionFailureReason failureReason{SessionFailureReason::None};
    std::optional<Aap::ListeningMode> listeningMode;
    std::optional<bool> conversationalAwareness;
    uint64_t deviceGeneration{0};
};

class Session
{
public:
    using StateCallback = std::function<void(const SessionState &, uint64_t generation)>;

    static constexpr std::chrono::milliseconds kHandshakeDeadline{15000};
    static constexpr std::chrono::milliseconds kReceivePollInterval{100};
    static constexpr int kHandshakeMaxRetries = 3;

    explicit Session(std::unique_ptr<Transport> transport = CreatePlatformTransport());
    ~Session();

    bool IsAvailable() const;
    bool Connect(uint64_t bluetoothAddress);
    void Disconnect();

    bool SetListeningMode(Aap::ListeningMode mode);
    bool SetConversationalAwareness(bool enabled);

    SessionState GetState() const;
    uint64_t GetDeviceGeneration() const;
    void SetOnStateChanged(StateCallback callback);

    void SetHandshakeDeadlineForTesting(std::chrono::milliseconds deadline);

    void ReceiveLoop(std::stop_token stopToken);

private:
    enum class HandshakeStep { None, AwaitingFeaturesAck, Complete };

    struct NotificationPlan {
        std::optional<SessionFailureReason> failure;
        std::vector<uint8_t> outboundPacket;
        std::optional<SessionState> notifyState;
        bool shouldNotify{false};
    };

    std::unique_ptr<Transport> _transport;
    mutable std::mutex _mutex;
    std::mutex _lifecycleMutex;
    SessionState _state;
    StateCallback _onStateChanged;
    std::jthread _receiveThread;
    std::atomic<bool> _running{false};
    std::atomic<uint64_t> _deviceGeneration{0};
    std::atomic<uint64_t> _lifecycleGeneration{0};
    HandshakeStep _handshakeStep{HandshakeStep::None};
    int _handshakeRetries{0};
    std::chrono::steady_clock::time_point _handshakeDeadline{};
    std::chrono::milliseconds _handshakeDeadlineDuration{kHandshakeDeadline};
    uint64_t _connectedAddress{0};

    void InvokeCallback(const SessionState &state, uint64_t generation);
    void UpdateState(const SessionState &state);
    NotificationPlan PlanNotification(const Aap::ParsedNotification &notification);
    void HandleNotification(const Aap::ParsedNotification &notification);
    bool SendCurrentHandshakePacket();
    bool WritePacket(const std::vector<uint8_t> &packet, bool allowBeforeHandshakeComplete = false);
    void FailSession(SessionFailureReason reason);
    void CloseTransport();
    bool IsHandshakeExpired() const;
    bool HandleHandshakeExpiry();
    void StopReceiveThread();
    void DisconnectTransportIfOwner(uint64_t lifecycleGeneration);
    void ResetSessionFieldsLocked();
};

} // namespace Core::Aacp
