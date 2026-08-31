#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>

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

        if (bluetoothAddress == blockedConnectAddress && !_connectGateOpen && !_connectAborted) {
            std::unique_lock lock{_connectMutex};
            if (bluetoothAddress == blockedConnectAddress && !_connectGateOpen &&
                !_connectAborted)
            {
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

    bool ConnectInProgress() const
    {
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
};
