#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>

#include "FakeAacpTransport.h"

class BlockingFakeAacpTransport : public FakeAacpTransport
{
public:
    uint64_t blockedConnectAddress{0x1111};
    std::function<void()> onConnectBlocked;

    bool Connect(uint64_t bluetoothAddress) override
    {
        TransportCallScope scope{this};
        _connectAttempts.fetch_add(1, std::memory_order_relaxed);
        if (!connectResult) {
            return false;
        }

        if (bluetoothAddress == blockedConnectAddress) {
            std::unique_lock lock{_connectMutex};
            if (!_connectGateOpen && !_connectAborted) {
                _connectInProgress = true;
                if (onConnectBlocked) {
                    onConnectBlocked();
                }
                _connectCv.wait(lock, [this]() {
                    return _connectGateOpen || !connectResult || _connectAborted;
                });
                _connectInProgress = false;
            }

            if (_connectAborted || !connectResult) {
                _connectAborted = false;
                return false;
            }
        }

        return FakeAacpTransport::Connect(bluetoothAddress);
    }

    void Disconnect() override
    {
        TransportCallScope scope{this};
        _disconnectAttempts.fetch_add(1, std::memory_order_relaxed);
        {
            std::lock_guard lock{_connectMutex};
            if (_connectInProgress) {
                _connectAborted = true;
            }
        }
        _connectCv.notify_all();
        FakeAacpTransport::Disconnect();
    }

    bool Send(std::span<const uint8_t> data) override
    {
        TransportCallScope scope{this};
        bool shouldBlock = false;
        {
            std::lock_guard lock{_sendMutex};
            shouldBlock = _blockNextSend;
            _blockNextSend = false;
            if (shouldBlock) {
                _sendBlocked = true;
                _releaseSend = false;
            }
        }
        if (shouldBlock) {
            _sendCv.notify_all();
            std::unique_lock lock{_sendMutex};
            _sendCv.wait(lock, [this]() { return _releaseSend; });
            _blockedSendAddress.store(ConnectedAddress(), std::memory_order_release);
            _sendBlocked = false;
            _sendCv.notify_all();
        }
        return FakeAacpTransport::Send(data);
    }

    void CancelReceive() override
    {
        _cancelReceiveAttempts.fetch_add(1, std::memory_order_relaxed);
        FakeAacpTransport::CancelReceive();
    }

    void OpenConnectGate()
    {
        {
            std::lock_guard lock{_connectMutex};
            _connectGateOpen = true;
        }
        _connectCv.notify_all();
    }

    void CloseConnectGate()
    {
        std::lock_guard lock{_connectMutex};
        _connectGateOpen = false;
        _connectAborted = false;
    }

    void BlockNextSend()
    {
        std::lock_guard lock{_sendMutex};
        _blockNextSend = true;
        _sendBlocked = false;
        _releaseSend = false;
        _blockedSendAddress.store(0, std::memory_order_release);
    }

    bool WaitForBlockedSend(std::chrono::milliseconds timeout)
    {
        std::unique_lock lock{_sendMutex};
        return _sendCv.wait_for(lock, timeout, [this]() { return _sendBlocked; });
    }

    void ReleaseBlockedSend()
    {
        {
            std::lock_guard lock{_sendMutex};
            _releaseSend = true;
        }
        _sendCv.notify_all();
    }

    uint64_t BlockedSendAddress() const
    {
        return _blockedSendAddress.load(std::memory_order_acquire);
    }

    bool ConnectInProgress() const
    {
        std::lock_guard lock{_connectMutex};
        return _connectInProgress;
    }

    int ConnectAttempts() const
    {
        return _connectAttempts.load(std::memory_order_relaxed);
    }

    int DisconnectAttempts() const
    {
        return _disconnectAttempts.load(std::memory_order_relaxed);
    }

    int ActiveTransportCalls() const
    {
        return _activeTransportCalls.load(std::memory_order_relaxed);
    }

    int MaxConcurrentTransportCalls() const
    {
        return _maxConcurrentTransportCalls.load(std::memory_order_relaxed);
    }

    int CancelReceiveAttempts() const
    {
        return _cancelReceiveAttempts.load(std::memory_order_relaxed);
    }

private:
    struct TransportCallScope {
        BlockingFakeAacpTransport *self{nullptr};

        explicit TransportCallScope(BlockingFakeAacpTransport *owner) : self{owner}
        {
            const int active = self->_activeTransportCalls.fetch_add(1) + 1;
            int observed = self->_maxConcurrentTransportCalls.load();
            while (active > observed &&
                   !self->_maxConcurrentTransportCalls.compare_exchange_weak(observed, active))
            {
            }
        }

        ~TransportCallScope()
        {
            self->_activeTransportCalls.fetch_sub(1);
        }
    };

    mutable std::mutex _connectMutex;
    std::condition_variable _connectCv;
    bool _connectGateOpen{false};
    bool _connectInProgress{false};
    bool _connectAborted{false};
    std::atomic<int> _connectAttempts{0};
    std::atomic<int> _disconnectAttempts{0};
    std::atomic<int> _activeTransportCalls{0};
    std::atomic<int> _maxConcurrentTransportCalls{0};
    std::atomic<int> _cancelReceiveAttempts{0};
    std::mutex _sendMutex;
    std::condition_variable _sendCv;
    bool _blockNextSend{false};
    bool _sendBlocked{false};
    bool _releaseSend{false};
    std::atomic<uint64_t> _blockedSendAddress{0};
};
