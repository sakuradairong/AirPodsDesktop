#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

#include "Source/Core/Aacp/AacpTransport_abstract.h"
#include "Source/Core/Aap/AapPackets.h"

class FakeAacpTransport : public Core::Aacp::Transport
{
public:
    bool connectResult{true};
    bool sendResult{true};
    bool available{true};
    bool autoRespond{false};
    std::function<void(const std::vector<uint8_t> &)> onSend;

    bool IsAvailable() const override
    {
        return available;
    }

    bool Connect(uint64_t bluetoothAddress) override
    {
        if (!connectResult) {
            return false;
        }
        std::lock_guard lock{_mutex};
        ++_connectionGeneration;
        _cancelRequested = false;
        _remoteDisconnected = false;
        _responses.clear();
        _connected = true;
        _address = bluetoothAddress;
        return true;
    }

    void Disconnect() override
    {
        CancelReceive();
        std::lock_guard lock{_mutex};
        _connected = false;
        _address = 0;
        _responses.clear();
    }

    bool Send(std::span<const uint8_t> data) override
    {
        if (!sendResult) {
            return false;
        }

        std::vector<uint8_t> packet(data.begin(), data.end());
        {
            std::lock_guard lock{_mutex};
            _sentPackets.push_back(packet);
        }

        if (onSend) {
            onSend(packet);
        }

        if (autoRespond) {
            MaybeAutoRespond(packet);
        }
        return true;
    }

    Core::Aacp::ReceiveResult Receive(std::vector<uint8_t> &buffer, uint32_t timeoutMs) override
    {
        std::unique_lock lock{_mutex};
        if (_remoteDisconnected) {
            _remoteDisconnected = false;
            return Core::Aacp::ReceiveResult::RemoteDisconnect;
        }
        if (!_connected) {
            return Core::Aacp::ReceiveResult::Error;
        }

        if (auto response = TryDequeueCurrentResponseLocked()) {
            buffer.assign(response->begin(), response->end());
            return Core::Aacp::ReceiveResult::Ok;
        }

        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (_connected && !_remoteDisconnected) {
            if (auto response = TryDequeueCurrentResponseLocked()) {
                buffer.assign(response->begin(), response->end());
                return Core::Aacp::ReceiveResult::Ok;
            }
            if (_cancelRequested) {
                _cancelRequested = false;
                return Core::Aacp::ReceiveResult::Cancelled;
            }
            if (_cv.wait_until(lock, deadline) == std::cv_status::timeout) {
                if (_remoteDisconnected) {
                    _remoteDisconnected = false;
                    return Core::Aacp::ReceiveResult::RemoteDisconnect;
                }
                if (_cancelRequested) {
                    _cancelRequested = false;
                    return Core::Aacp::ReceiveResult::Cancelled;
                }
                return Core::Aacp::ReceiveResult::Timeout;
            }
        }

        if (_remoteDisconnected) {
            _remoteDisconnected = false;
            return Core::Aacp::ReceiveResult::RemoteDisconnect;
        }
        if (_cancelRequested) {
            _cancelRequested = false;
            return Core::Aacp::ReceiveResult::Cancelled;
        }
        return Core::Aacp::ReceiveResult::Error;
    }

    void CancelReceive() override
    {
        std::lock_guard lock{_mutex};
        _cancelRequested = true;
        _cv.notify_all();
    }

    void EnqueueResponse(std::vector<uint8_t> packet)
    {
        std::lock_guard lock{_mutex};
        _responses.push_back(QueuedResponse{_connectionGeneration, std::move(packet)});
        _cv.notify_all();
    }

    void EnqueueResponseForGeneration(uint64_t generation, std::vector<uint8_t> packet)
    {
        std::lock_guard lock{_mutex};
        _responses.push_back(QueuedResponse{generation, std::move(packet)});
        _cv.notify_all();
    }

    void SimulateRemoteDisconnect()
    {
        std::lock_guard lock{_mutex};
        _connected = false;
        _remoteDisconnected = true;
        _cv.notify_all();
    }

    uint64_t ConnectionGeneration() const
    {
        std::lock_guard lock{_mutex};
        return _connectionGeneration;
    }

    bool IsConnected() const
    {
        std::lock_guard lock{_mutex};
        return _connected;
    }

    uint64_t ConnectedAddress() const
    {
        std::lock_guard lock{_mutex};
        return _address;
    }

    std::size_t SentPacketCount() const
    {
        std::lock_guard lock{_mutex};
        return _sentPackets.size();
    }

    std::vector<std::vector<uint8_t>> SentPacketSnapshot() const
    {
        std::lock_guard lock{_mutex};
        return _sentPackets;
    }

    void ClearSentPackets()
    {
        std::lock_guard lock{_mutex};
        _sentPackets.clear();
    }

private:
    struct QueuedResponse {
        uint64_t generation{0};
        std::vector<uint8_t> packet;
    };

    mutable std::mutex _mutex;
    std::condition_variable _cv;
    bool _connected{false};
    bool _cancelRequested{false};
    bool _remoteDisconnected{false};
    uint64_t _address{0};
    uint64_t _connectionGeneration{0};
    std::deque<QueuedResponse> _responses;
    std::vector<std::vector<uint8_t>> _sentPackets;

    std::optional<std::vector<uint8_t>> TryDequeueCurrentResponseLocked()
    {
        while (!_responses.empty()) {
            auto queued = std::move(_responses.front());
            _responses.pop_front();
            if (queued.generation != _connectionGeneration) {
                continue;
            }
            return std::move(queued.packet);
        }
        return std::nullopt;
    }

    void MaybeAutoRespond(const std::vector<uint8_t> &packet)
    {
        using namespace Core::Aap::Packets;

        if (StartsWith(packet, Connection::kHandshake)) {
            EnqueueResponse(
                std::vector<uint8_t>(Parse::kHandshakeAck.begin(), Parse::kHandshakeAck.end()));
            return;
        }

        if (StartsWith(packet, Connection::kSetSpecificFeatures)) {
            EnqueueResponse(
                std::vector<uint8_t>(Parse::kFeaturesAck.begin(), Parse::kFeaturesAck.end()));
        }
    }
};
