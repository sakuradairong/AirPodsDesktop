//
// AirPodsDesktop - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.
//

#include "AirPods.h"

#include <algorithm>
#include <utility>

#include "AirPodsAacpMerge.h"
#include "GlobalMedia.h"
#include "../Error.h"
#include "../Helper.h"
#include "../Logger.h"

namespace Core::AirPods {

namespace {

void ApplyAacpBattery(
    Details::BasicState &target, const std::optional<Aacp::BatteryLevel> &source)
{
    if (!source.has_value()) {
        return;
    }

    target.battery = Battery{source->level};
    target.isCharging = source->charging;
}

void ApplyAacpEarDetection(State &state, const std::optional<Aap::EarDetection> &source)
{
    if (!source.has_value()) {
        return;
    }

    const bool primaryInEar = source->primary == Aap::EarDetectionStatus::InEar;
    const bool secondaryInEar = source->secondary == Aap::EarDetectionStatus::InEar;

    // The packet names the primary and the secondary bud, not the left and the right one, and it
    // does not say which pod is currently primary. Only a matching pair can therefore be
    // attributed to both physical pods. A split reading keeps the BLE attribution, which knows the
    // broadcasting pod from the advertisement.
    if (primaryInEar == secondaryInEar) {
        state.pods.left.isInEar = primaryInEar;
        state.pods.right.isInEar = primaryInEar;
    }
}

} // namespace

void MergeAacpSessionState(State &state, const Aacp::SessionState &sessionState, uint64_t deviceGeneration)
{
    state.aacpDeviceGeneration = deviceGeneration;
    state.aacpCapabilities = Aap::GetDeviceCapabilities(state.model);
    state.aacpConnected = sessionState.connected && sessionState.handshakeComplete;

    if (!sessionState.connected) {
        state.listeningMode.reset();
        state.conversationalAwareness.reset();
        // Battery and in-ear state keep whatever the BLE advertisement path last observed; unlike
        // listening mode and conversational awareness, they have a working fallback source.
        return;
    }

    if (sessionState.listeningMode.has_value()) {
        state.listeningMode = sessionState.listeningMode;
    }
    if (sessionState.conversationalAwareness.has_value()) {
        state.conversationalAwareness = sessionState.conversationalAwareness;
    }

    ApplyAacpBattery(state.pods.left, sessionState.leftBattery);
    ApplyAacpBattery(state.pods.right, sessionState.rightBattery);
    ApplyAacpBattery(state.caseBox, sessionState.caseBattery);
    ApplyAacpEarDetection(state, sessionState.earDetection);
}

Manager::Manager(QObject *parent) : QObject{parent}
{
    _stateMgr.SetOnDiscardState([this] {
        QMetaObject::invokeMethod(this, [this] { emit Disconnected(); }, Qt::QueuedConnection);
    });

    _aacpSession.SetOnStateChanged([this](const Aacp::SessionState &sessionState, uint64_t generation) {
        QMetaObject::invokeMethod(
            this,
            [this, sessionState, generation] { OnAacpStateChanged(sessionState, generation); },
            Qt::QueuedConnection);
    });

    _adWatcher.CbReceived() += [this](auto &&...args) {
        std::lock_guard<std::mutex> lock{_mutex};
        OnAdvertisementReceived(std::forward<decltype(args)>(args)...);
    };

    _adWatcher.CbStateChanged() += [this](auto &&...args) {
        std::lock_guard<std::mutex> lock{_mutex};
        OnAdvWatcherStateChanged(std::forward<decltype(args)>(args)...);
    };
}

Manager::~Manager()
{
    StopScanner();

    _deviceLookupThread.request_stop();
    if (_deviceLookupThread.joinable()) {
        _deviceLookupThread.join();
    }
}

void Manager::StartScanner()
{
    if (!_adWatcher.Start()) {
        LOG(Warn, "Bluetooth AdvWatcher start failed.");
    }
    else {
        LOG(Info, "Bluetooth AdvWatcher start succeeded.");
    }
}

void Manager::StopScanner()
{
    if (!_adWatcher.Stop()) {
        LOG(Warn, "AsyncScanner::Stop() failed.");
    }
    else {
        LOG(Info, "AsyncScanner::Stop() succeeded.");
    }
}

void Manager::OnRssiMinChanged(int16_t rssiMin)
{
    std::lock_guard<std::mutex> lock{_mutex};
    _stateMgr.OnRssiMinChanged(rssiMin);
}

void Manager::OnAutomaticEarDetectionChanged(bool enable)
{
    std::lock_guard<std::mutex> lock{_mutex};
    _automaticEarDetection = enable;
}

void Manager::OnBoundDeviceAddressChanged(uint64_t address)
{
    _deviceLookupThread.request_stop();
    if (_deviceLookupThread.joinable()) {
        _deviceLookupThread.join();
    }

    std::lock_guard<std::mutex> lock{_mutex};

    _requestedDeviceAddress = address;
    _boundDevice.reset();
    _boundModel = Model::Unknown;
    _deviceConnected = false;
    _stateMgr.Disconnect();

    if (address == 0) {
        LOG(Info, "Unbind device.");
        return;
    }

    LOG(Info, "Bind a new device.");

    _deviceLookupThread = std::jthread{[this, address](std::stop_token stopToken) {
        OS::Windows::Winrt::Initialize();
        auto device = Bluetooth::DeviceManager::FindDevice(address);
        if (stopToken.stop_requested()) {
            return;
        }

        QMetaObject::invokeMethod(
            this,
            [this, address, device = std::move(device)]() mutable {
                CompleteBoundDeviceLookup(address, std::move(device));
            },
            Qt::QueuedConnection);
    }};
}

void Manager::CompleteBoundDeviceLookup(uint64_t address, std::optional<Bluetooth::Device> device)
{
    std::lock_guard<std::mutex> lock{_mutex};

    if (address != _requestedDeviceAddress) {
        LOG(Info, "Ignore a stale bound-device lookup result.");
        return;
    }

    if (!device.has_value()) {
        LOG(Warn, "The bound device address is no longer available.");
        emit BoundDeviceUnavailable();
        return;
    }

    _boundDevice = std::move(device);
    _boundModel = AppleCP::AirPods::GetModel(_boundDevice->GetProductId());

    _deviceName = QString::fromStdString([&] {
        auto name = _boundDevice->GetName();
        return name.find("Bluetooth") != std::string::npos ? std::string{} : name;
    }());

    _boundDevice->CbConnectionStatusChanged() += [this](auto &&...args) {
        std::lock_guard<std::mutex> lock{_mutex};
        OnBoundDeviceConnectionStateChanged(std::forward<decltype(args)>(args)...);
    };

    OnBoundDeviceConnectionStateChanged(_boundDevice->GetConnectionState());
}

void Manager::OnBoundDeviceConnectionStateChanged(Bluetooth::DeviceState state)
{
    bool newDeviceConnected = state == Bluetooth::DeviceState::Connected;
    bool doDisconnect = _deviceConnected && !newDeviceConnected;
    _deviceConnected = newDeviceConnected;

    if (doDisconnect) {
        StopAacpSession();
        _stateMgr.Disconnect();
    }
    else if (newDeviceConnected) {
        StartAacpSession();
    }

    LOG(Info, "The device we bound is updated. current: {}, new: {}", _deviceConnected,
        newDeviceConnected);
}

void Manager::OnStateChanged(Details::StateManager::UpdateEvent updateEvent)
{
    const auto &oldState = updateEvent.oldState;
    auto &newState = updateEvent.newState;

    newState.displayName =
        _deviceName.isEmpty() ? Helper::ToString(newState.model) : _deviceName.remove(" - Find My");

    const auto aacpState = _aacpSession.GetState();
    MergeAacpSessionState(newState, aacpState, _activeAacpGeneration);

    emit StateUpdated(newState);

    bool newLidOpened = newState.caseBox.isLidOpened && newState.caseBox.isBothPodsInCase;
    bool lidStateSwitched;
    if (!oldState.has_value()) {
        lidStateSwitched = newLidOpened;
    }
    else {
        bool oldLidOpened = oldState->caseBox.isLidOpened && oldState->caseBox.isBothPodsInCase;
        lidStateSwitched = oldLidOpened != newLidOpened;
    }
    if (lidStateSwitched) {
        OnLidOpened(newLidOpened);
    }

    if (oldState.has_value()) {
        bool oldBothInEar = oldState->pods.left.isInEar && oldState->pods.right.isInEar;
        bool newBothInEar = newState.pods.left.isInEar && newState.pods.right.isInEar;
        if (oldBothInEar != newBothInEar) {
            OnBothInEar(newBothInEar);
        }
    }
}

void Manager::OnLidOpened(bool opened)
{
    emit LidToggled(opened);
}

void Manager::OnBothInEar(bool isBothInEar)
{
    if (!_automaticEarDetection) {
        LOG(Info, "automatic_ear_detection: Do nothing because it is disabled. ({})", isBothInEar);
        return;
    }

    if (isBothInEar) {
        GlobalMedia::Play();
    }
    else {
        GlobalMedia::Pause();
    }
}

bool Manager::OnAdvertisementReceived(const Bluetooth::AdvertisementWatcher::ReceivedData &data)
{
    if (!Details::Advertisement::IsDesiredAdv(data)) {
        return false;
    }

    Details::Advertisement adv{data};

    LOG(Trace, "AirPods advertisement received. Data: {}, Address Hash: {}, RSSI: {}",
        Helper::ToString(adv.GetDesensitizedData()), Helper::Hash(data.address), data.rssi);

    if (!_deviceConnected) {
        LOG(Info, "AirPods advertisement received, but device disconnected.");
        return false;
    }

    if (_boundModel != Model::Unknown && adv.GetAdvState().model != _boundModel) {
        LOG(Trace, "Ignore advertisement for a model other than the bound device.");
        return false;
    }

    auto optUpdateEvent = _stateMgr.OnAdvReceived(std::move(adv));
    if (optUpdateEvent.has_value()) {
        OnStateChanged(std::move(optUpdateEvent.value()));
    }
    return true;
}

void Manager::OnAdvWatcherStateChanged(
    Bluetooth::AdvertisementWatcher::State state, const std::optional<std::string> &optError)
{
    switch (state) {
    case Bluetooth::AdvertisementWatcher::State::Started:
        emit ScannerAvailabilityChanged(true);
        LOG(Info, "Bluetooth AdvWatcher started.");
        break;

    case Bluetooth::AdvertisementWatcher::State::Stopped:
        emit ScannerAvailabilityChanged(false);
        LOG(Warn, "Bluetooth AdvWatcher stopped. Error: '{}'.", optError.value_or("nullopt"));
        break;

    default:
        FatalError("Unhandled adv watcher state: '{}'", Helper::ToUnderlying(state));
    }
}

void Manager::OnAacpEnabledChanged(bool enabled)
{
    std::lock_guard<std::mutex> lock{_mutex};
    _aacpEnabled = enabled;
    if (!_aacpEnabled) {
        StopAacpSession();
    }
    else if (_deviceConnected) {
        StartAacpSession();
    }
}

bool Manager::SetListeningMode(Aap::ListeningMode mode)
{
    return _aacpSession.SetListeningMode(mode);
}

bool Manager::SetConversationalAwareness(bool enabled)
{
    return _aacpSession.SetConversationalAwareness(enabled);
}

void Manager::OnAacpStateChanged(const Aacp::SessionState &sessionState, uint64_t generation)
{
    std::optional<State> currentState;
    uint64_t activeGeneration = 0;
    {
        std::lock_guard<std::mutex> lock{_mutex};
        activeGeneration = _activeAacpGeneration;
        currentState = _stateMgr.GetCurrentState();
    }

    const auto decision =
        DecideAacpStateMerge(currentState, activeGeneration, generation, sessionState);
    if (decision.ignored || !decision.mergedState.has_value()) {
        if (decision.ignored && generation != activeGeneration) {
            LOG(Info, "Ignore stale AACP callback for generation {}", generation);
        }
        return;
    }

    Details::StateManager::UpdateEvent updateEvent;
    updateEvent.oldState = currentState;
    updateEvent.newState = *decision.mergedState;
    OnStateChanged(std::move(updateEvent));
}

void Manager::StartAacpSession()
{
    if (!_aacpEnabled || !_boundDevice.has_value()) {
        return;
    }

    StopAacpSession();

    if (!_aacpSession.IsAvailable()) {
        LOG(Info, "AACP transport unavailable; continuing with BLE-only mode.");
        return;
    }

    if (_aacpSession.Connect(_boundDevice->GetAddress())) {
        _activeAacpGeneration = _aacpSession.GetState().deviceGeneration;
        LOG(Info, "AACP session started.");
    }
}

void Manager::StopAacpSession()
{
    _aacpSession.Disconnect();
    _activeAacpGeneration = 0;
}

std::vector<Bluetooth::Device> GetDevices()
{
    std::vector<Bluetooth::Device> devices =
        Bluetooth::DeviceManager::GetDevicesByState(Bluetooth::DeviceState::Paired);

    LOG(Info, "Paired devices count: {}", devices.size());

    devices.erase(
        std::remove_if(
            devices.begin(), devices.end(),
            [](const auto &device) {
                const auto vendorId = device.GetVendorId();
                const auto productId = device.GetProductId();
                const auto doErase = vendorId != AppleCP::VendorId ||
                                     AppleCP::AirPods::GetModel(productId) == Model::Unknown;

                LOG(Trace, "Device VendorId: '{}', ProductId: '{}', doErase: {}", vendorId,
                    productId, doErase);
                return doErase;
            }),
        devices.end());

    LOG(Info, "AirPods devices count: {} (filtered)", devices.size());
    return devices;
}

} // namespace Core::AirPods
