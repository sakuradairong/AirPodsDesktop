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

// Battery level reported over AACP, already expressed as a percentage.
struct BatteryLevel {
    uint8_t level{0};
    bool charging{false};

    bool operator==(const BatteryLevel &rhs) const = default;
};

struct SessionState {
    bool connected{false};
    bool handshakeComplete{false};
    SessionFailureReason failureReason{SessionFailureReason::None};
    std::optional<Aap::ListeningMode> listeningMode;
    std::optional<bool> conversationalAwareness;
    std::optional<BatteryLevel> leftBattery;
    std::optional<BatteryLevel> rightBattery;
    std::optional<BatteryLevel> caseBattery;
    std::optional<Aap::EarDetection> earDetection;
    uint64_t deviceGeneration{0};

    bool operator==(const SessionState &rhs) const = default;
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
    // State callbacks may run on the receive thread. A synchronous Connect from that callback is
    // rejected to avoid replacing and joining the current std::jthread from itself.
    bool Connect(uint64_t bluetoothAddress);
    void Disconnect();

    bool SetListeningMode(Aap::ListeningMode mode);
    bool SetConversationalAwareness(bool enabled);

    SessionState GetState() const;
    uint64_t GetDeviceGeneration() const;
    void SetOnStateChanged(StateCallback callback);

    void SetHandshakeDeadlineForTesting(std::chrono::milliseconds deadline);

private:
    enum class HandshakeStep { None, AwaitingFeaturesAck, Complete };

    struct NotificationPlan {
        std::optional<SessionFailureReason> failure;
        std::vector<uint8_t> outboundPacket;
        std::optional<SessionState> notifyState;
        bool shouldNotify{false};
    };

    std::unique_ptr<Transport> _transport;
    // Lock order is lifecycle -> transport command -> state. Never hold the transport-command
    // mutex while joining another thread: a receive callback may be finishing a handshake send.
    mutable std::mutex _mutex;
    std::mutex _lifecycleMutex;
    std::mutex _transportCommandMutex;
    SessionState _state;
    StateCallback _onStateChanged;
    std::jthread _receiveThread;
    std::atomic<bool> _running{false};
    // Set only when a receive-thread callback cannot enter a lifecycle operation because another
    // thread owns it. The owner observes the request after joining the receive thread.
    std::atomic<bool> _disconnectRequested{false};
    std::atomic<uint64_t> _deviceGeneration{0};
    HandshakeStep _handshakeStep{HandshakeStep::None};
    int _handshakeRetries{0};
    std::chrono::steady_clock::time_point _handshakeDeadline{};
    std::chrono::milliseconds _handshakeDeadlineDuration{kHandshakeDeadline};

    static thread_local Session *_receiveThreadSession;

    // Set while Connect runs its state callback, so that a Disconnect the callback issues on this
    // thread can be told apart from one another thread issues concurrently. Only the former makes
    // Connect report failure.
    static thread_local Session *_connectCallbackSession;
    static thread_local bool _connectCallbackDisconnected;

    void InvokeCallback(const SessionState &state, uint64_t generation);
    NotificationPlan
    PlanNotification(const Aap::ParsedNotification &notification, uint64_t generation);
    void HandleNotification(const Aap::ParsedNotification &notification, uint64_t generation);
    bool SendCurrentHandshakePacket(uint64_t generation, bool commandLockHeld);
    bool WritePacket(
        const std::vector<uint8_t> &packet, bool allowBeforeHandshakeComplete = false,
        std::optional<uint64_t> expectedGeneration = std::nullopt);
    bool SendPacketWhileCommandLocked(const std::vector<uint8_t> &packet);
    void FailSession(SessionFailureReason reason, uint64_t generation);
    bool IsHandshakeExpired(uint64_t generation) const;
    bool HandleHandshakeExpiry(uint64_t generation);
    void StopReceiveThread();
    void ReceiveLoopForGeneration(std::stop_token stopToken, uint64_t generation);
    void DisconnectFromReceiveThread();
    void ResetSessionFieldsLocked();
};

} // namespace Core::Aacp
