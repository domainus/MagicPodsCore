// MagicPodsCore: https://github.com/steam3d/MagicPodsCore
// Copyright: 2020-2026 Aleksandr Maslov <https://magicpods.app> & Andrei Litvintsev <a.a.litvintsev@gmail.com>
// License: GPL-3.0

#pragma once

#include "AapCapability.h"
#include "AutoSwitchEnvironment.h"
#include "AutoSwitchPolicy.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace MagicPodsCore
{
    struct AapAutoSwitchSettings
    {
        bool enabled{false};
        bool requireInEarBle{false};
        bool pauseOnExternalTakeover{true};
        int releaseOnIdleSeconds{0};

        bool operator==(const AapAutoSwitchSettings& other) const = default;
    };

    // Pure state machine for seamless Apple-ecosystem audio switching decisions.
    // Driven by per-stream playback start/uncork edges so permanently open idle streams
    // in background apps never block or false-trigger switching.
    class AapAutoSwitchStateMachine
    {
    public:
        using Clock = std::chrono::steady_clock;

        static constexpr std::chrono::milliseconds PLAYBACK_DEBOUNCE{250};
        static constexpr std::chrono::seconds EXTERNAL_TAKEOVER_COOLDOWN{5};
        static constexpr std::chrono::seconds FAILED_TAKEOVER_BACKOFF{15};
        static constexpr std::chrono::seconds BLE_IN_EAR_MAX_AGE{15};

    private:
        uint32_t _pendingStreamIndex{0};
        bool _hasPendingStream{false};
        Clock::time_point _pendingStartedAt{};
        bool _hasCooldown{false};
        Clock::time_point _cooldownUntil{};
        bool _hasExternalTakeover{false};
        Clock::time_point _externalTakeoverAt{};
        bool _takeoverInFlight{false};

    public:
        void OnStreamStarted(uint32_t streamIndex, Clock::time_point now);
        void OnExternalTakeover(Clock::time_point now);
        void ApplyCooldown(std::chrono::seconds duration, Clock::time_point now);
        void OnTakeoverStarted();
        void OnTakeoverAttemptFinished(bool succeeded, Clock::time_point now);
        void OnConnected();

        bool ShouldTriggerTakeover(
            const AapAutoSwitchSettings& settings,
            bool alreadyActiveOnThisHost,
            bool streamStillActive,
            bool bleInEarFresh,
            Clock::time_point now,
            std::chrono::milliseconds requiredDebounce = PLAYBACK_DEBOUNCE) const;
    };

    class AapAutoSwitchCapability : public AapCapability
    {
    private:
        mutable std::mutex _mutex{};
        AapAutoSwitchStateMachine _stateMachine{};
        std::set<std::string> _connectedPeers{};
        std::set<std::string> _linuxPeers{};
        std::atomic<bool> _ownsConnection{false};
        std::atomic<uint8_t> _remoteAudioSourceType{0};
        std::atomic<bool> _remotePeerStreaming{false};
        std::chrono::steady_clock::time_point _remoteCallLatchUntil{};
        std::chrono::steady_clock::time_point _lastTakeoverFinishedAt{};
        std::chrono::steady_clock::time_point _lastPreWarmAt{};
        std::optional<uint32_t> _remotePeerIdleSeconds{};
        std::chrono::steady_clock::time_point _remotePeerIdleSeenAt{};
        std::atomic<bool> _systemPowerTransition{false};
        std::unique_ptr<sdbus::IConnection> _systemBus{};
        sdbus::Slot _prepareForSleepSlot{};
        sdbus::Slot _prepareForShutdownSlot{};
        std::unique_ptr<AutoSwitchEnvironment> _env{};
        std::atomic<uint64_t> _debounceGeneration{0};
        std::atomic<uint64_t> _latchRetryGeneration{0};
        std::atomic<uint64_t> _idleGeneration{0};
        std::atomic<uint64_t> _ownershipIdleGeneration{0};
        std::atomic<uint64_t> _tipiInitGeneration{0};
        size_t _streamStartedEventId{0};
        size_t _playbackActiveEventId{0};
        size_t _outputAudibleEventId{0};
        size_t _mprisStartedEventId{0};
        size_t _mprisStoppedEventId{0};
        size_t _externalTakeoverEventId{0};
        size_t _connectedEventId{0};
        size_t _headTrackingEventId{0};

        AapAutoSwitchSettings LoadSettings() const;
        std::string LoadExtraPeersCsv() const;
        void SaveSettings(const AapAutoSwitchSettings& settings);
        void LatchRemoteCall(const char* source);
        void SetOwnsConnection(bool owns);
        bool IsRemoteCallLatchActive() const;
        std::chrono::milliseconds GetRemoteCallLatchRemaining() const;
        void ScheduleLatchRetry(uint32_t streamIndex, std::chrono::milliseconds delay);
        void TryPreWarmOnUserActivity();
        StreamIntent ResolveStreamIntent(uint32_t streamIndex) const;
        TakeoverPolicyDecision EvaluateStreamPolicy(uint32_t streamIndex, bool isConnected) const;
        void TriggerStreamEvaluation(uint32_t streamIndex);
        void ScheduleEvaluationAfterDebounce(
            uint64_t generation,
            uint32_t streamIndex,
            std::chrono::milliseconds debounce);
        void EvaluateTakeover(uint32_t streamIndex);
        void ScheduleIdleReleaseIfNeeded();
        void CancelIdleRelease();
        void ScheduleIdleOwnershipRelease(bool fromMprisPause = false);
        void CancelIdleOwnershipRelease();
        void ScheduleTipiFeatureFlags();
        void NotifyPeersStreamingState(bool streaming);
        void SendTipiShowUiToPeers();
        void SendTipiHijackToPeers();
        void HandleRemoteOwnershipYield(const char* reason, bool vacateSlot = false, bool immediateVacate = false);
        void StartSystemPowerWatcher();
        void OnSystemPowerTransition(bool entering, const char* kind);
        void OnScreenLockChanged(bool locked);
        void OnUndoTakeoverRequested();
        void OnUdpPeerTakeover(const std::string& fromMac, const std::string& host);
        void OnOutputAudibleChanged(bool audible);

    protected:
        nlohmann::json CreateJsonBody() override;
        void OnReceivedData(const std::vector<unsigned char>& data) override;
        // Auto-switch stays available while disconnected so users can toggle it anytime.
        void Reset() override {}

    public:
        explicit AapAutoSwitchCapability(AapDevice& device);
        ~AapAutoSwitchCapability() override;
        void SetFromJson(const nlohmann::json& json) override;

        // Apple TiPi Smart Routing packet helpers (exposed for unit tests).
        static std::vector<unsigned char> BuildOwnsConnectionPacket(bool owns);
        static std::vector<unsigned char> BuildTipiFeatureFlagsPacket();
        static std::vector<unsigned char> BuildTipiNewDevicePacket(const std::string& selfMac, const std::string& targetMac);
        static std::vector<unsigned char> BuildTipiAddDevicePacket(const std::string& selfMac, const std::string& targetMac);
        static std::vector<unsigned char> BuildTipiMediaInfoPacket(const std::string& selfMac, const std::string& targetMac, bool streaming);
        static std::vector<unsigned char> BuildTipiShowUiPacket(const std::string& targetMac);
        static std::vector<unsigned char> BuildTipiHijackPacket(const std::string& targetMac);
        static std::vector<std::string> ParseConnectedDevicesPacket(const std::vector<unsigned char>& data);
        static std::optional<std::pair<std::string, uint8_t>> ParseAudioSourcePacket(const std::vector<unsigned char>& data);
        static std::optional<std::string> ParseSmartRoutingSenderMac(const std::vector<unsigned char>& data);
        static bool IsSmartRoutingOwnershipRelease(const std::vector<unsigned char>& data);
        static std::optional<bool> ParseOwnsConnectionControl(const std::vector<unsigned char>& data);
    };
}
