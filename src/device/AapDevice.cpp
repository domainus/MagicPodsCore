// MagicPodsCore: https://github.com/steam3d/MagicPodsCore
// Copyright: 2020-2026 Aleksandr Maslov <https://magicpods.app> & Andrei Litvintsev <a.a.litvintsev@gmail.com>
// License: GPL-3.0

#include "AapDevice.h"
#include "capabilities/aap/AapAncCapability.h"
#include "capabilities/aap/AapAncOffModeCapability.h"
#include "capabilities/aap/AapDigitalCrownCapability.h"
#include "capabilities/aap/AapConversationAwarenessCapability.h"
#include "capabilities/aap/AapConversationAwarenessStateCapability.h"
//#include "capabilities/aap/AapRawConversationAwarenessStateCapability.h"
#include "capabilities/aap/AapStemControlCapability.h"
#include "capabilities/aap/AapStemControlStateCapability.h"
#include "capabilities/aap/AapNoiseCancellationOneAirPodModeCapability.h"
#include "capabilities/aap/AapPressAndHoldAirPodModeCapability.h"
#include "capabilities/aap/AapPressAndHoldAirPodModeAncCapability.h"
#include "capabilities/aap/AapPressAndHoldDurationCapability.h"
#include "capabilities/aap/AapPressSpeedCapability.h"
#include "capabilities/aap/AapVolumeSwipeCapability.h"
#include "capabilities/aap/AapVolumeSwipeLengthCapability.h"
#include "capabilities/aap/AapPersonalizedVolumeCapability.h"
#include "capabilities/aap/AapToneVolumeCapability.h"
#include "capabilities/aap/AapMuteMicrophoneEndCallCapability.h"
#include "capabilities/aap/AapAdaptiveAudioNoiseCapability.h"
#include "capabilities/aap/AapBatteryCapability.h"
#include "capabilities/aap/AppAnimationCapability.h"
#include "capabilities/aap/AapEarDetectionCapability.h"
#include "capabilities/aap/AapEarDetectionStateCapability.h"
#include "capabilities/aap/AapHighResolutionMicrophoneCapability.h"
#include "capabilities/aap/AapHeadTrackingCapability.h"
#include "capabilities/aap/AapCustomEqCapability.h"
#include "capabilities/aap/AapFwInfoCapability.h"
#include "capabilities/aap/AapHearingProtectionCapability.h"
#include "capabilities/aap/AapHearingProtectionStrengthCapability.h"
#include "capabilities/aap/AapOptimizedChargeCapability.h"
#include "capabilities/aap/AapSleepDetectionCapability.h"
#include "capabilities/aap/AapAutoSwitchCapability.h"
#include "sdk/aap/setters/AapInit.h"
#include "sdk/aap/setters/AapInitExt.h"
#include "sdk/aap/setters/AapEnableNotifications.h"
#include "sdk/aap/setters/AapPrivateKeys.h"
#include "capabilities/cmn/CmnBluetoothCodecCapability.h"

#include <future>
#include <thread>

namespace MagicPodsCore
{
    namespace
    {
        constexpr const char* A2DP_SINK_UUID = "0000110b-0000-1000-8000-00805f9b34fb";
    }

    void AapDevice::OnResponseDataReceived(const std::vector<unsigned char> &data)
    {
        _hasEstablishedSession.store(true);
        _suppressClientRestart.store(false);
        _onResponseDataRecived.FireEvent(data);
    }

    bool AapDevice::ShouldRestartClientAfterConnectionLost() const
    {
        // Do not fight an external Apple takeover or hammer a closed charging case with L2CAP retries.
        if (_suppressClientRestart.load() || IsBleInCaseFresh(std::chrono::seconds(15)))
            return false;
        if (_autoSwitchYieldEnabled.load() && _hasEstablishedSession.load())
            return false;
        return true;
    }

    void AapDevice::OnClientConnectionLost()
    {
        if (IsLocalDisconnectRequested())
        {
            _hasEstablishedSession.store(false);
            _suppressClientRestart.store(true);
            return;
        }
        if (IsBleInCaseFresh(std::chrono::seconds(15)))
        {
            _hasEstablishedSession.store(false);
            _suppressClientRestart.store(true);
            Logger::Info("%s: AirPods placed in charging case (suppressing L2CAP retries)", GetName().c_str());
            return;
        }
        if (_autoSwitchYieldEnabled.load() && _hasEstablishedSession.exchange(false))
        {
            _suppressClientRestart.store(true);
            Logger::Info("%s: AAP session dropped by remote peer (yielding to external host)", GetName().c_str());
            _onExternalTakeoverEvent.FireEvent(true);
        }
    }

    void AapDevice::OnDeviceDisconnected(bool wasLocalDisconnect)
    {
        const bool hadSession = _hasEstablishedSession.exchange(false);
        _suppressClientRestart.store(false);
        if (wasLocalDisconnect || !hadSession)
            return;
        if (IsBleInCaseFresh(std::chrono::seconds(15)))
        {
            Logger::Info("%s: Bluetooth link closed after AirPods entered charging case", GetName().c_str());
            return;
        }
        Logger::Info("%s: Bluetooth link dropped externally (Apple device takeover)", GetName().c_str());
        _onExternalTakeoverEvent.FireEvent(true);
    }

    void AapDevice::UpdateBleInEar(bool inEar)
    {
        bool changed = false;
        {
            std::lock_guard<std::mutex> lock(_blePresenceMutex);
            changed = (_bleLastSeen.time_since_epoch().count() == 0) || (_bleInEar != inEar);
            _bleInEar = inEar;
            _bleLastSeen = std::chrono::steady_clock::now();
        }
        if (changed)
            Logger::Info("%s: BLE in-ear presence updated: %s", GetName().c_str(), inEar ? "in-ear" : "not-worn");
    }

    bool AapDevice::IsBleInEarFresh(std::chrono::seconds maxAge) const
    {
        std::lock_guard<std::mutex> lock(_blePresenceMutex);
        if (!_bleInEar || _bleLastSeen.time_since_epoch().count() == 0)
            return false;
        return (std::chrono::steady_clock::now() - _bleLastSeen) <= maxAge;
    }

    void AapDevice::UpdateBleInCase(bool inCase)
    {
        bool changed = false;
        {
            std::lock_guard<std::mutex> lock(_blePresenceMutex);
            changed = (_bleInCaseLastSeen.time_since_epoch().count() == 0) || (_bleInCase != inCase);
            _bleInCase = inCase;
            _bleInCaseLastSeen = std::chrono::steady_clock::now();
        }
        if (changed)
            Logger::Info("%s: BLE case presence updated: %s", GetName().c_str(), inCase ? "in-case" : "out-of-case");
    }

    bool AapDevice::IsBleInCaseFresh(std::chrono::seconds maxAge) const
    {
        std::lock_guard<std::mutex> lock(_blePresenceMutex);
        if (!_bleInCase || _bleInCaseLastSeen.time_since_epoch().count() == 0)
            return false;
        return (std::chrono::steady_clock::now() - _bleInCaseLastSeen) <= maxAge;
    }

    void AapDevice::UpdateBleConnectionState(uint8_t hostCount, uint8_t audioState)
    {
        bool changed = false;
        {
            std::lock_guard<std::mutex> lock(_blePresenceMutex);
            const auto now = std::chrono::steady_clock::now();
            changed = (_bleConnStateLastSeen.time_since_epoch().count() == 0) ||
                      (_bleHostCount != hostCount) || (_bleAudioState != audioState);
            _bleHostCount = hostCount;
            _bleAudioState = audioState;
            _bleConnStateLastSeen = now;
            if (audioState >= 3)
                _bleLastCallAt = now;
        }
        if (changed)
            Logger::Info("%s: BLE connection state updated: hosts=%u audioState=%u",
                         GetName().c_str(), static_cast<unsigned>(hostCount), static_cast<unsigned>(audioState));
    }

    std::optional<std::pair<uint8_t, uint8_t>> AapDevice::GetFreshBleConnectionState(std::chrono::seconds maxAge) const
    {
        std::lock_guard<std::mutex> lock(_blePresenceMutex);
        if (_bleConnStateLastSeen.time_since_epoch().count() == 0)
            return std::nullopt;
        if ((std::chrono::steady_clock::now() - _bleConnStateLastSeen) > maxAge)
            return std::nullopt;
        return std::make_pair(_bleHostCount, _bleAudioState);
    }

    bool AapDevice::IsBleCallLatchActive(std::chrono::seconds latchDuration) const
    {
        return GetBleCallLatchRemaining(latchDuration, std::chrono::seconds{3}).count() > 0;
    }

    std::chrono::milliseconds AapDevice::GetBleCallLatchRemaining(
        std::chrono::seconds activeDuration,
        std::chrono::seconds postCallGrace) const
    {
        std::lock_guard<std::mutex> lock(_blePresenceMutex);
        if (_bleLastCallAt.time_since_epoch().count() == 0)
            return std::chrono::milliseconds{0};

        const auto now = std::chrono::steady_clock::now();
        // If a fresh BLE advertisement explicitly reports Idle (0) or Music (1),
        // don't keep blocking for the full call latch — shrink to a short post-call grace window.
        const bool freshNonCall =
            (_bleConnStateLastSeen.time_since_epoch().count() != 0) &&
            (_bleConnStateLastSeen >= _bleLastCallAt) &&
            (_bleAudioState < 3) &&
            ((now - _bleConnStateLastSeen) <= std::chrono::seconds{15});

        const auto effectiveDuration = freshNonCall
            ? std::min(activeDuration, postCallGrace)
            : activeDuration;
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - _bleLastCallAt);
        const auto limit = std::chrono::duration_cast<std::chrono::milliseconds>(effectiveDuration);
        if (elapsed >= limit)
            return std::chrono::milliseconds{0};
        return limit - elapsed;
    }

    void AapDevice::SetAutoSwitchYieldEnabled(bool enabled)
    {
        _autoSwitchYieldEnabled.store(enabled);
    }

    void AapDevice::SetHeadTrackingActive(bool active)
    {
        if (_headTrackingActive.exchange(active) != active)
            _onHeadTrackingActiveChangedEvent.FireEvent(active);
    }

    void AapDevice::ReleaseAudioProfileAsync()
    {
        try {
            DisconnectProfileAsync(A2DP_SINK_UUID, [name = GetName()](const sdbus::Error* err) {
                if (err)
                    Logger::Debug("%s: DisconnectProfile(A2DP) finished: %s", name.c_str(), err->what());
                else
                    Logger::Info("%s: released A2DP audio profile while keeping AAP multipoint link", name.c_str());
            });
        } catch (const sdbus::Error& e) {
            Logger::Debug("%s: DisconnectProfile(A2DP) threw: %s", GetName().c_str(), e.what());
        }
    }

    bool AapDevice::TakeOverAsync(std::function<void(bool)> onComplete)
    {
        if (_takeoverInProgress.exchange(true))
            return false;

        std::weak_ptr<Device> weakBase = weak_from_this();
        std::thread([weakBase, onComplete = std::move(onComplete)]() mutable {
            auto finish = [&](bool ok) {
                if (auto dev = std::dynamic_pointer_cast<AapDevice>(weakBase.lock()))
                    dev->_takeoverInProgress.store(false);
                if (onComplete)
                    onComplete(ok);
            };

            auto self = std::dynamic_pointer_cast<AapDevice>(weakBase.lock());
            if (!self) {
                finish(false);
                return;
            }

            const bool warmMultipoint = self->_client->IsStarted();
            if (warmMultipoint) {
                Logger::Info("%s: starting warm TiPi multipoint A2DP reclaim", self->GetName().c_str());
            } else {
                // If AirPods just came out of their case (BLE reports 0 connected hosts), wait briefly
                // so iPhone/Mac can claim multipoint slot 1 first; otherwise Linux takes slot 1 alone
                // and iPhone never auto-joins for incoming calls or handoff.
                if (auto bleState = self->GetFreshBleConnectionState(std::chrono::seconds(15));
                    bleState.has_value() && bleState->first == 0)
                {
                    Logger::Info("%s: AirPods report 0 hosts over BLE (fresh from case); waiting up to 5s for Apple host to claim slot 1",
                                 self->GetName().c_str());
                    const auto waitDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                    while (std::chrono::steady_clock::now() < waitDeadline)
                    {
                        std::this_thread::sleep_for(std::chrono::milliseconds(200));
                        auto cur = self->GetFreshBleConnectionState(std::chrono::seconds(15));
                        if (!cur.has_value())
                            break;
                        if (cur->second >= 2)
                        {
                            Logger::Info("%s: aborting cold takeover because Apple host is in a call/ringing (audioState=%u)",
                                         self->GetName().c_str(), static_cast<unsigned>(cur->second));
                            finish(false);
                            return;
                        }
                        if (cur->first >= 1)
                        {
                            Logger::Info("%s: Apple host claimed slot 1 (BLE hosts=%u); proceeding to join slot 2",
                                         self->GetName().c_str(), static_cast<unsigned>(cur->first));
                            break;
                        }
                    }
                }

                // Cold takeover: open L2CAP PSM 0x1001 first (no BR/EDR paging race against BlueZ),
                // then immediately enable TiPi notifications + claim AAP ownership before bringing up A2DP
                // so AirPods emit 0x2E immediately and accept A2DP without stalling.
                Logger::Info("%s: starting fast AAP 0x1001 + ownership + A2DP takeover", self->GetName().c_str());
                self->_hasEstablishedSession.store(false);
                if (self->TryStartClient()) {
                    self->SendRawData(AapAutoSwitchCapability::BuildTipiFeatureFlagsPacket());
                    self->SendRawData({0x04, 0x00, 0x04, 0x00, 0x0F, 0x00, 0xFF, 0xFF, 0xFF, 0xFF});
                    self->SendRawData(AapAutoSwitchCapability::BuildOwnsConnectionPacket(true));
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                } else {
                    Logger::Debug("%s: cold L2CAP 0x1001 connect failed, falling back to BlueZ ConnectProfile(A2DP)", self->GetName().c_str());
                }
            }

            auto tryConnectA2dp = [&]() -> bool {
                auto profilePromise = std::make_shared<std::promise<bool>>();
                auto profileFuture = profilePromise->get_future();
                auto profileDone = std::make_shared<std::atomic<bool>>(false);
                try {
                    self->ConnectProfileAsync(A2DP_SINK_UUID, [profilePromise, profileDone](const sdbus::Error* err) {
                        const bool ok = (err == nullptr) || (err->getName() == "org.bluez.Error.AlreadyConnected");
                        if (!profileDone->exchange(true))
                            profilePromise->set_value(ok);
                    });
                } catch (const sdbus::Error& e) {
                    Logger::Warn("%s: ConnectProfile(A2DP) threw: %s", self->GetName().c_str(), e.what());
                    if (!profileDone->exchange(true))
                        profilePromise->set_value(false);
                }

                return (profileFuture.wait_for(std::chrono::seconds(5)) == std::future_status::ready) &&
                       profileFuture.get();
            };

            bool a2dpOk = tryConnectA2dp();

            // Retry ConnectProfile(A2DP) briefly if ACL is connected but the first A2DP call raced
            // with OwnsConnection=1 or the previous host releasing A2DP.
            for (int retry = 0; !a2dpOk && self->GetConnected() && retry < 2; ++retry) {
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
                a2dpOk = tryConnectA2dp();
            }

            if (!a2dpOk && !self->GetConnected()) {
                Logger::Debug("%s: ConnectProfile(A2DP) failed, falling back to Device1.Connect()", self->GetName().c_str());
                auto connectPromise = std::make_shared<std::promise<bool>>();
                auto connectFuture = connectPromise->get_future();
                auto connectDone = std::make_shared<std::atomic<bool>>(false);

                try {
                    self->ConnectAsync([connectPromise, connectDone](const sdbus::Error* err) {
                        if (!connectDone->exchange(true))
                            connectPromise->set_value(err == nullptr);
                    });
                } catch (const sdbus::Error& e) {
                    Logger::Warn("%s: Device1.Connect() threw: %s", self->GetName().c_str(), e.what());
                    if (!connectDone->exchange(true))
                        connectPromise->set_value(false);
                }

                a2dpOk = (connectFuture.wait_for(std::chrono::seconds(5)) == std::future_status::ready) &&
                         connectFuture.get();
            }

            // Ensure L2CAP client is up if we had to fall back to BlueZ Connect.
            if (self->GetConnected() && !self->_client->IsStarted()) {
                if (self->TryStartClient()) {
                    self->SendRawData(AapAutoSwitchCapability::BuildTipiFeatureFlagsPacket());
                    self->SendRawData(AapAutoSwitchCapability::BuildOwnsConnectionPacket(true));
                }
            }

            // Route audio as soon as PipeWire exposes the Bluetooth card (25ms poll),
            // preserving SpatialPods' virtual 7.1 sink if it is active.
            auto audioClient = self->GetAudioClient();
            const std::string cardName = audioClient->GetNameFromMac(self->GetAddress());
            bool routed = false;
            const auto cardDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (std::chrono::steady_clock::now() < cardDeadline) {
                if (audioClient->GetSinkInfoByName("spatialpods_virtual_71").has_value())
                {
                    Logger::Info("%s: SpatialPods virtual sink active, leaving PipeWire routing to SpatialPods", self->GetName().c_str());
                    routed = true;
                    break;
                }
                if (auto card = audioClient->GetCardInfoByName(cardName); card.has_value()) {
                    routed = audioClient->SwitchToCard(card.value());
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }

            Logger::Info("%s: AAP takeover finished (a2dp=%s, routed=%s)",
                         self->GetName().c_str(),
                         a2dpOk ? "ok" : "err",
                         routed ? "ok" : "err");
            finish(a2dpOk || routed);
        }).detach();

        return true;
    }

    bool AapDevice::PreWarmMultipointAsync(bool connectA2dp)
    {
        if (GetConnected() || _takeoverInProgress.load() || _client->IsStarted())
            return false;
        if (_preWarmInProgress.exchange(true))
            return false;

        std::weak_ptr<Device> weakBase = weak_from_this();
        std::thread([weakBase, connectA2dp]() {
            auto self = std::dynamic_pointer_cast<AapDevice>(weakBase.lock());
            if (!self)
                return;

            struct Guard {
                std::shared_ptr<AapDevice> dev;
                ~Guard() { dev->_preWarmInProgress.store(false); }
            } guard{self};

            if (self->GetConnected() || self->_takeoverInProgress.load())
                return;
            if (self->IsBleInCaseFresh(std::chrono::seconds(15)))
                return;

            auto bleState = self->GetFreshBleConnectionState(std::chrono::seconds(15));
            if (!bleState.has_value() || bleState->first != 1 || bleState->second >= 2)
                return;

            Logger::Info("%s: pre-warming multipoint slot 2 silently (BLE hosts=1, audioState=%u, connectA2dp=%s)",
                         self->GetName().c_str(),
                         static_cast<unsigned>(bleState->second),
                         connectA2dp ? "true" : "false");

            self->_hasEstablishedSession.store(false);
            if (!self->TryStartClient())
            {
                Logger::Debug("%s: slot-2 pre-warm L2CAP 0x1001 connect failed", self->GetName().c_str());
                return;
            }

            self->SendRawData(AapAutoSwitchCapability::BuildTipiFeatureFlagsPacket());
            self->SendRawData({0x04, 0x00, 0x04, 0x00, 0x0F, 0x00, 0xFF, 0xFF, 0xFF, 0xFF});
            self->SendRawData(AapAutoSwitchCapability::BuildOwnsConnectionPacket(false));

            if (connectA2dp && !self->_takeoverInProgress.load())
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                if (self->_takeoverInProgress.load())
                    return;
                try {
                    self->ConnectProfileAsync(A2DP_SINK_UUID, [name = self->GetName()](const sdbus::Error* err) {
                        if (err && err->getName() != "org.bluez.Error.AlreadyConnected")
                            Logger::Debug("%s: pre-warm ConnectProfile(A2DP) finished: %s", name.c_str(), err->what());
                        else
                            Logger::Info("%s: multipoint slot 2 pre-warmed (L2CAP + idle A2DP)", name.c_str());
                    });
                } catch (const sdbus::Error& e) {
                    Logger::Debug("%s: pre-warm ConnectProfile(A2DP) threw: %s", self->GetName().c_str(), e.what());
                }
            }
            else
            {
                Logger::Info("%s: multipoint slot 2 pre-warmed (L2CAP warm, deferring A2DP while peer plays)",
                             self->GetName().c_str());
            }
        }).detach();

        return true;
    }

    AapDevice::AapDevice(std::shared_ptr<DBusDeviceInfo> deviceInfo,
        std::shared_ptr<PulseAudioClient> audioClient,
        std::shared_ptr<SettingsService> settingsService,
        std::shared_ptr<MediaController> mediaController,
        std::shared_ptr<DBusBasedBleAdvertisingService> bleService) : Device(deviceInfo, audioClient, settingsService, mediaController), _bleService{bleService}
    {
        _getOnAdReceivedEventId = _bleService->GetOnAdReceivedEvent().Subscribe([this](size_t id,  const MagicPodsCore::BleAdertisingData& adData){
            _onLeDataReceived.FireEvent(adData);
        });
    }

    AapDevice::~AapDevice()
    {
        if (_bleService && _getOnAdReceivedEventId != 0)
            _bleService->GetOnAdReceivedEvent().Unsubscribe(_getOnAdReceivedEventId);
    }

    void AapDevice::SendData(const AapRequest &setter) //TODO: MAKE COMMON CLASS FOR SETTERS
    {
        _client->SendData(setter.Request());
    }

    void AapDevice::FireAnimation(const nlohmann::json &json)
    {
        _onAnimationTriggered.FireEvent(json);
    }

    void AapDevice::StartVolumeReduction(AapVolumeReductionReason reason, int percent)
    {
        if (percent <= 0)
            return;
        if (percent > 100)
            percent = 100;

        bool& reasonActive = reason == AapVolumeReductionReason::EarDetection
            ? _earDetectionVolumeReductionActive
            : _conversationAwarenessVolumeReductionActive;

        if (reasonActive)
            return;

        reasonActive = true;
        if (_volumeReduced)
            return;

        auto audioClient = GetAudioClient();
        auto card = audioClient->GetCardInfoByName(audioClient->GetNameFromMac(GetAddress()));
        if (!card.has_value())
            return;

        auto defaultSinkName = audioClient->GetDefaultSinkName();
        if (!defaultSinkName.has_value())
            return;

        auto sink = audioClient->GetSinkInfoByName(defaultSinkName.value());
        if (!sink.has_value() || !sink->IsOnCard(card.value()))
            return;

        pa_cvolume targetVolume = sink->volume;
        for (uint8_t channel = 0; channel < targetVolume.channels; channel++)
        {
            targetVolume.values[channel] = static_cast<pa_volume_t>(
                static_cast<uint64_t>(targetVolume.values[channel]) * (100 - percent) / 100);
        }

        if (!audioClient->FadeSinkVolume(sink->index, sink->volume, targetVolume))
        {
            Logger::Warn("Failed to reduce headphones volume");
            return;
        }

        _savedVolume = sink->volume;
        _reducedVolume = targetVolume;
        _volumeSinkName = sink->name;
        _volumeReduced = true;
        Logger::Info("Headphones volume reduced by %d percent", percent);
    }

    void AapDevice::StopVolumeReduction(AapVolumeReductionReason reason)
    {
        bool& reasonActive = reason == AapVolumeReductionReason::EarDetection
            ? _earDetectionVolumeReductionActive
            : _conversationAwarenessVolumeReductionActive;

        if (!reasonActive)
            return;

        reasonActive = false;
        if (_earDetectionVolumeReductionActive || _conversationAwarenessVolumeReductionActive || !_volumeReduced)
            return;

        auto audioClient = GetAudioClient();
        auto sink = audioClient->GetSinkInfoByName(_volumeSinkName);
        if (sink.has_value() && pa_cvolume_equal(&sink->volume, &_reducedVolume))
        {
            if (!audioClient->FadeSinkVolume(sink->index, sink->volume, _savedVolume))
                Logger::Warn("Failed to restore headphones volume");
            else
                Logger::Info("Headphones volume restored");
        }

        _volumeReduced = false;
        _volumeSinkName.clear();
    }

    std::shared_ptr<AapDevice> AapDevice::Create(std::shared_ptr<DBusDeviceInfo> deviceInfo, std::shared_ptr<PulseAudioClient> audioClient, std::shared_ptr<SettingsService> settingsService, std::shared_ptr<MediaController> mediaController, std::shared_ptr<DBusBasedBleAdvertisingService> bleService)
    {
        // Shared from the start, so Init() can already hand a weak reference to the deferred client restart.
        auto device = std::make_shared<AapDevice>(deviceInfo, audioClient, settingsService, mediaController, bleService);

        device->capabilities.push_back(std::make_unique<CmnBluetoothCodecCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapBatteryCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapFwInfoCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapAncCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapConversationAwarenessCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapConversationAwarenessStateCapability>(*device));
        //device->capabilities.push_back(std::make_unique<AapRawConversationAwarenessStateCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapNoiseCancellationOneAirPodModeCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapPressAndHoldDurationCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapPressSpeedCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapVolumeSwipeCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapVolumeSwipeLengthCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapPersonalizedVolumeCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapToneVolumeCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapMuteMicrophoneEndCallCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapAdaptiveAudioNoiseCapability>(*device));
        device->capabilities.push_back(std::make_unique<AppAnimationCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapEarDetectionCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapEarDetectionStateCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapCustomEqCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapHearingProtectionCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapHearingProtectionStrengthCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapOptimizedChargeCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapSleepDetectionCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapPressAndHoldAirPodModeCapability>(*device));
        device->capabilities.push_back(std::make_unique<AapAutoSwitchCapability>(*device));

        //setting related
        if (AapStemControlCapability::IsSupported(deviceInfo->GetProductId()))
        {
            device->capabilities.push_back(std::make_unique<AapStemControlCapability>(*device));
            device->capabilities.push_back(std::make_unique<AapStemControlStateCapability>(*device));
        }

        if (AapPressAndHoldAirPodModeAncCapability::IsSupported(deviceInfo->GetProductId()))
            device->capabilities.push_back(std::make_unique<AapPressAndHoldAirPodModeAncCapability>(*device));

        if (AapHighResolutionMicrophoneCapability::IsSupported(deviceInfo->GetProductId()))
            device->capabilities.push_back(std::make_unique<AapHighResolutionMicrophoneCapability>(*device));

        if (AapHeadTrackingCapability::IsSupported(deviceInfo->GetProductId()))
            device->capabilities.push_back(std::make_unique<AapHeadTrackingCapability>(*device));
        
        if (AapAncOffModeCapability::IsSupported(deviceInfo->GetProductId()))
            device->capabilities.push_back(std::make_unique<AapAncOffModeCapability>(*device));

        if (AapDigitalCrownCapability::IsSupported(deviceInfo->GetProductId()))
            device->capabilities.push_back(std::make_unique<AapDigitalCrownCapability>(*device));

        device->_clientStartData.push_back(AapInit{}.Request());
        device->_clientStartData.push_back(AapEnableNotifications{AapNotificationsMode::Unknown2}.Request());
        device->_clientStartData.push_back(AapEnableNotifications{AapNotificationsMode::Unknown1}.Request());
        if (AapInitExt::IsSupported(deviceInfo->GetProductId()))
            device->_clientStartData.push_back(AapInitExt{}.Request());

        if (!device->LoadSettingString("irk").has_value() || !device->LoadSettingString("enc").has_value()) //TODO: irk and enc must be renamed to aap_irk and aap_enc
            device->_clientStartData.push_back(AapPrivateKeys{}.Request());

        //TODO: Add initData to client
        device->_client = Client::CreateL2CAP(deviceInfo->GetAddress(), 0x1001);

        device->Init();
        return device;
    }
}
