// MagicPodsCore: https://github.com/steam3d/MagicPodsCore
// Copyright: 2020-2026 Aleksandr Maslov <https://magicpods.app> & Andrei Litvintsev <a.a.litvintsev@gmail.com>
// License: GPL-3.0

#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>

#include "Event.h"
#include "Device.h"
#include "sdk/aap/setters/AapRequest.h"
#include "ble_ads/DBusBasedBleAdvertisingService.h"
#include "settings/SettingsService.h"

namespace MagicPodsCore
{
    enum class AapVolumeReductionReason
    {
        EarDetection,
        ConversationAwareness,
    };

    class AapDevice : public Device
    {
    private:
        std::shared_ptr<DBusBasedBleAdvertisingService> _bleService{};
        size_t _getOnAdReceivedEventId = 0;
        Event<const std::vector<unsigned char>> _onResponseDataRecived{};
        Event<const BleAdertisingData> _onLeDataReceived{};        
        Event<const nlohmann::json> _onAnimationTriggered{};
        Event<bool> _onExternalTakeoverEvent{};
        Event<bool> _onHeadTrackingActiveChangedEvent{};
        bool _earDetectionVolumeReductionActive{false};
        bool _conversationAwarenessVolumeReductionActive{false};
        bool _volumeReduced{false};
        std::string _volumeSinkName{};
        pa_cvolume _savedVolume{};
        pa_cvolume _reducedVolume{};
        mutable std::mutex _blePresenceMutex{};
        bool _bleInEar{false};
        std::chrono::steady_clock::time_point _bleLastSeen{};
        bool _bleInCase{false};
        std::chrono::steady_clock::time_point _bleInCaseLastSeen{};
        uint8_t _bleHostCount{0};
        uint8_t _bleAudioState{0};
        std::chrono::steady_clock::time_point _bleConnStateLastSeen{};
        std::chrono::steady_clock::time_point _bleLastCallAt{};
        std::atomic<bool> _hasEstablishedSession{false};
        std::atomic<bool> _suppressClientRestart{false};
        std::atomic<bool> _autoSwitchYieldEnabled{false};
        std::atomic<bool> _takeoverInProgress{false};
        std::atomic<bool> _preWarmInProgress{false};
        std::atomic<bool> _headTrackingActive{false};
        void OnResponseDataReceived(const std::vector<unsigned char> &data) override;
        bool ShouldRestartClientAfterConnectionLost() const override;
        void OnClientConnectionLost() override;
        void OnDeviceDisconnected(bool wasLocalDisconnect) override;

    public:
        explicit AapDevice(std::shared_ptr<DBusDeviceInfo> deviceInfo, std::shared_ptr<PulseAudioClient> audioClient, std::shared_ptr<SettingsService> settingsService, std::shared_ptr<MediaController> mediaController, std::shared_ptr<DBusBasedBleAdvertisingService> bleService);
        ~AapDevice() override;
        Event<const std::vector<unsigned char>> &GetResponseDataRecived()
        {
            return _onResponseDataRecived;
        }

        Event<const BleAdertisingData> &GetLeDataReceived()
        {
            return _onLeDataReceived;
        }

        Event<const nlohmann::json> &GetAnimationTriggered()
        {
            return _onAnimationTriggered;
        }

        Event<bool> &GetExternalTakeoverEvent()
        {
            return _onExternalTakeoverEvent;
        }

        Event<bool> &GetHeadTrackingActiveChangedEvent()
        {
            return _onHeadTrackingActiveChangedEvent;
        }

        void UpdateBleInEar(bool inEar);
        bool IsBleInEarFresh(std::chrono::seconds maxAge) const;
        void UpdateBleInCase(bool inCase);
        bool IsBleInCaseFresh(std::chrono::seconds maxAge) const;
        void UpdateBleConnectionState(uint8_t hostCount, uint8_t audioState);
        std::optional<std::pair<uint8_t, uint8_t>> GetFreshBleConnectionState(std::chrono::seconds maxAge) const;
        bool IsBleCallLatchActive(std::chrono::seconds latchDuration) const;
        std::chrono::milliseconds GetBleCallLatchRemaining(
            std::chrono::seconds activeDuration,
            std::chrono::seconds postCallGrace) const;
        void SetAutoSwitchYieldEnabled(bool enabled);
        void SetHeadTrackingActive(bool active);
        bool IsHeadTrackingActive() const { return _headTrackingActive.load(); }
        bool HasEstablishedSession() const { return _hasEstablishedSession.load(); }
        bool IsTakeoverInProgress() const override { return _takeoverInProgress.load(); }
        bool TakeOverAsync(std::function<void(bool)> onComplete = {});
        bool PreWarmMultipointAsync(bool connectA2dp);
        void ReleaseAudioProfileAsync();

        void SendData(const AapRequest &setter);
        void FireAnimation(const nlohmann::json &json);
        void StartVolumeReduction(AapVolumeReductionReason reason, int percent);
        void StopVolumeReduction(AapVolumeReductionReason reason);
        static std::shared_ptr<AapDevice> Create(std::shared_ptr<DBusDeviceInfo> deviceInfo, std::shared_ptr<PulseAudioClient> audioClient, std::shared_ptr<SettingsService> settingsService, std::shared_ptr<MediaController> mediaController, std::shared_ptr<DBusBasedBleAdvertisingService> bleService);
    };
}
