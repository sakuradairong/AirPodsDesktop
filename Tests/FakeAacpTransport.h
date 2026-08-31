#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <span>
#include <vector>

#include "Source/Core/Aacp/AacpTransport_abstract.h"
#include "Source/Core/Aap/AapPackets.h"

class FakeAacpTransport final : public Core::Aacp::Transport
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
        _cancelRequested = false;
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
        if (!_connected) {
            return Core::Aacp::ReceiveResult::Error;
        }

        if (!_responses.empty()) {
            const auto packet = std::move(_responses.front());
            _responses.pop_front();
            buffer.assign(packet.begin(), packet.end());
            return Core::Aacp::ReceiveResult::Ok;
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (_responses.empty() && !_cancelRequested) {
            if (_cv.wait_until(lock, deadline) == std::cv_status::timeout) {
                return Core::Aacp::ReceiveResult::Timeout;
            }
        }

        if (!_responses.empty()) {
            const auto packet = std::move(_responses.front());
            _responses.pop_front();
            buffer.assign(packet.begin(), packet.end());
            return Core::Aacp::ReceiveResult::Ok;
        }

        if (_cancelRequested) {
            _cancelRequested = false;
            return Core::Aacp::ReceiveResult::Cancelled;
        }

        return Core::Aacp::ReceiveResult::Timeout;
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
        _responses.push_back(std::move(packet));
        _cv.notify_all();
    }

    void SimulateRemoteDisconnect()
    {
        std::lock_guard lock{_mutex};
        _connected = false;
        _cv.notify_all();
    }

    std::size_t SentPacketCount() const
    {
        std::lock_guard lock{_mutex};
        return _sentPackets.size();
    }

    void ClearSentPackets()
    {
        std::lock_guard lock{_mutex};
        _sentPackets.clear();
    }

private:
    mutable std::mutex _mutex;
    std::condition_variable _cv;
    bool _connected{false};
    bool _cancelRequested{false};
    uint64_t _address{0};
    std::deque<std::vector<uint8_t>> _responses;
    std::vector<std::vector<uint8_t>> _sentPackets;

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
