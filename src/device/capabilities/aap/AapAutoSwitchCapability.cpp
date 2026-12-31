// MagicPodsCore: https://github.com/steam3d/MagicPodsCore
// Copyright: 2020-2026 Aleksandr Maslov <https://magicpods.app> & Andrei Litvintsev <a.a.litvintsev@gmail.com>
// License: GPL-3.0

#include "AapAutoSwitchCapability.h"
#include "Logger.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <thread>

namespace MagicPodsCore
{
    namespace
    {
        constexpr unsigned char OPCODE_CONTROL_COMMAND = 0x09;
        constexpr unsigned char OPCODE_AUDIO_SOURCE = 0x0E;
        constexpr unsigned char OPCODE_SMART_ROUTING = 0x10;
        constexpr unsigned char OPCODE_SMART_ROUTING_RESP = 0x11;
        constexpr unsigned char OPCODE_CONNECTED_DEVICES = 0x2E;
        constexpr unsigned char OPCODE_SET_FEATURE_FLAGS = 0x4D;
        constexpr unsigned char CTRL_OWNS_CONNECTION = 0x06;
        constexpr uint32_t MPRIS_SYNTHETIC_STREAM = 0xFFFFFFFFu;
        constexpr uint32_t PEAK_AUDIBLE_SYNTHETIC_STREAM = 0xFFFFFFFEu;
        constexpr std::chrono::seconds REMOTE_CALL_LATCH_DURATION{10};
        constexpr std::chrono::seconds BLE_CALL_LATCH_DURATION{8};
        constexpr std::chrono::seconds BLE_POST_CALL_GRACE{3};
        constexpr std::chrono::seconds UNDO_HOLD_COOLDOWN{600};

        std::string ToUpperMac(std::string mac)
        {
            std::transform(mac.begin(), mac.end(), mac.begin(), [](unsigned char c) {
                return static_cast<char>(std::toupper(c));
            });
            return mac;
        }

        bool ParseMacBytes(const std::string& mac, std::array<unsigned char, 6>& out, bool reverse)
        {
            if (mac.size() != 17)
                return false;
            unsigned int b[6]{};
            if (std::sscanf(mac.c_str(), "%2x:%2x:%2x:%2x:%2x:%2x",
                            &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6)
                return false;
            for (int i = 0; i < 6; ++i)
            {
                if (i < 5 && mac[static_cast<size_t>(i * 3 + 2)] != ':')
                    return false;
                out[static_cast<size_t>(reverse ? (5 - i) : i)] = static_cast<unsigned char>(b[i]);
            }
            return true;
        }

        std::string FormatMacBytes(const unsigned char* bytes, bool reverse)
        {
            char buf[18]{};
            if (reverse)
            {
                std::snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
                              bytes[5], bytes[4], bytes[3], bytes[2], bytes[1], bytes[0]);
            }
            else
            {
                std::snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
                              bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5]);
            }
            return std::string{buf};
        }

        void AppendOpackString(std::vector<unsigned char>& out, std::string_view s)
        {
            out.push_back(static_cast<unsigned char>(0x40u + s.size()));
            out.insert(out.end(), s.begin(), s.end());
        }

        std::vector<unsigned char> WrapSmartRoutingPacket(
            const std::string& targetMac,
            const std::vector<unsigned char>& payload)
        {
            std::array<unsigned char, 6> revMac{};
            if (!ParseMacBytes(targetMac, revMac, true))
                return {};

            std::vector<unsigned char> pkt;
            pkt.reserve(14 + payload.size());
            pkt.insert(pkt.end(), {0x04, 0x00, 0x04, 0x00, OPCODE_SMART_ROUTING, 0x00});
            pkt.insert(pkt.end(), revMac.begin(), revMac.end());
            const uint16_t len = static_cast<uint16_t>(payload.size());
            pkt.push_back(static_cast<unsigned char>(len & 0xFFu));
            pkt.push_back(static_cast<unsigned char>((len >> 8) & 0xFFu));
            pkt.insert(pkt.end(), payload.begin(), payload.end());
            return pkt;
        }

        bool HasAapHeader(const std::vector<unsigned char>& data)
        {
            return data.size() >= 6 &&
                   data[0] == 0x04 && data[1] == 0x00 &&
                   data[2] == 0x04 && data[3] == 0x00 &&
                   data[5] == 0x00;
        }
    }

    void AapAutoSwitchStateMachine::OnStreamStarted(uint32_t streamIndex, Clock::time_point now)
    {
        _pendingStreamIndex = streamIndex;
        _hasPendingStream = true;
        _pendingStartedAt = now;
    }

    void AapAutoSwitchStateMachine::OnExternalTakeover(Clock::time_point now)
    {
        ApplyCooldown(EXTERNAL_TAKEOVER_COOLDOWN, now);
    }

    void AapAutoSwitchStateMachine::ApplyCooldown(std::chrono::seconds duration, Clock::time_point now)
    {
        const auto until = now + duration;
        if (!_hasCooldown || until > _cooldownUntil)
        {
            _cooldownUntil = until;
            _hasCooldown = true;
        }
        _externalTakeoverAt = now;
        _hasExternalTakeover = true;
        _hasPendingStream = false;
        _takeoverInFlight = false;
    }

    void AapAutoSwitchStateMachine::OnTakeoverStarted()
    {
        _takeoverInFlight = true;
        _hasPendingStream = false;
    }

    void AapAutoSwitchStateMachine::OnTakeoverAttemptFinished(bool succeeded, Clock::time_point now)
    {
        _takeoverInFlight = false;
        if (!succeeded)
        {
            const auto until = now + FAILED_TAKEOVER_BACKOFF;
            if (!_hasCooldown || until > _cooldownUntil)
            {
                _cooldownUntil = until;
                _hasCooldown = true;
            }
            _hasPendingStream = false;
        }
    }

    void AapAutoSwitchStateMachine::OnConnected()
    {
        _takeoverInFlight = false;
        _hasPendingStream = false;
    }

    bool AapAutoSwitchStateMachine::ShouldTriggerTakeover(
        const AapAutoSwitchSettings& settings,
        bool alreadyActiveOnThisHost,
        bool streamStillActive,
        bool bleInEarFresh,
        Clock::time_point now,
        std::chrono::milliseconds requiredDebounce) const
    {
        if (!settings.enabled || alreadyActiveOnThisHost || _takeoverInFlight)
            return false;

        if (!_hasPendingStream || !streamStillActive)
            return false;

        if (now - _pendingStartedAt < requiredDebounce)
            return false;

        if (_hasExternalTakeover && _pendingStartedAt < _externalTakeoverAt)
            return false;

        if (_hasCooldown && now < _cooldownUntil)
            return false;

        if (settings.requireInEarBle && !bleInEarFresh)
            return false;

        return true;
    }

    std::vector<unsigned char> AapAutoSwitchCapability::BuildOwnsConnectionPacket(bool owns)
    {
        return {
            0x04, 0x00, 0x04, 0x00, OPCODE_CONTROL_COMMAND, 0x00,
            CTRL_OWNS_CONNECTION, static_cast<unsigned char>(owns ? 0x01 : 0x00),
            0x00, 0x00, 0x00
        };
    }

    std::vector<unsigned char> AapAutoSwitchCapability::BuildTipiFeatureFlagsPacket()
    {
        // Full Apple TiPi / Smart Routing feature flags (0xFF, matching LibrePods linux/rust).
        return {
            0x04, 0x00, 0x04, 0x00, OPCODE_SET_FEATURE_FLAGS, 0x00,
            0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
        };
    }

    std::vector<unsigned char> AapAutoSwitchCapability::BuildTipiNewDevicePacket(
        const std::string& selfMac, const std::string& targetMac)
    {
        std::array<unsigned char, 6> check{};
        if (!ParseMacBytes(selfMac, check, false))
            return {};
        const std::string upperSelf = ToUpperMac(selfMac);

        std::vector<unsigned char> payload{0x01, 0xE5};
        AppendOpackString(payload, "playingApp");
        AppendOpackString(payload, "NA");
        AppendOpackString(payload, "hostStreamingState");
        AppendOpackString(payload, "NO");
        AppendOpackString(payload, "btAddress");
        AppendOpackString(payload, upperSelf);
        AppendOpackString(payload, "btName");
        AppendOpackString(payload, "LinuxPC");
        AppendOpackString(payload, "otherDeviceAudioCategory");
        payload.push_back(0x30);
        payload.push_back(0x64);
        return WrapSmartRoutingPacket(targetMac, payload);
    }

    std::vector<unsigned char> AapAutoSwitchCapability::BuildTipiAddDevicePacket(
        const std::string& selfMac, const std::string& targetMac)
    {
        std::array<unsigned char, 6> check{};
        if (!ParseMacBytes(selfMac, check, false))
            return {};
        const std::string upperSelf = ToUpperMac(selfMac);

        std::vector<unsigned char> payload{0x01, 0xE5};
        AppendOpackString(payload, "idleTime");
        payload.push_back(0x08);
        AppendOpackString(payload, "newTipi");
        payload.push_back(0x01);
        AppendOpackString(payload, "btAddress");
        AppendOpackString(payload, upperSelf);
        AppendOpackString(payload, "btName");
        AppendOpackString(payload, "LinuxPC");
        AppendOpackString(payload, "nearbyAudioScore");
        payload.push_back(0x0E);
        return WrapSmartRoutingPacket(targetMac, payload);
    }

    std::vector<unsigned char> AapAutoSwitchCapability::BuildTipiMediaInfoPacket(
        const std::string& selfMac, const std::string& targetMac, bool streaming)
    {
        std::array<unsigned char, 6> check{};
        if (!ParseMacBytes(selfMac, check, false))
            return {};
        const std::string upperSelf = ToUpperMac(selfMac);

        std::vector<unsigned char> payload{0x01, 0xE5};
        AppendOpackString(payload, "playingApp");
        AppendOpackString(payload, streaming ? "com.google.ios.youtube" : "NA");
        AppendOpackString(payload, "hostStreamingState");
        AppendOpackString(payload, streaming ? "YES" : "NO");
        AppendOpackString(payload, "btAddress");
        AppendOpackString(payload, upperSelf);
        AppendOpackString(payload, "btName");
        AppendOpackString(payload, "LinuxPC");
        AppendOpackString(payload, "otherDeviceAudioCategory");
        if (streaming)
        {
            payload.push_back(0x31);
            payload.push_back(0x2D);
            payload.push_back(0x01);
        }
        else
        {
            payload.push_back(0x30);
            payload.push_back(0x64);
        }
        return WrapSmartRoutingPacket(targetMac, payload);
    }

    std::vector<unsigned char> AapAutoSwitchCapability::BuildTipiShowUiPacket(const std::string& targetMac)
    {
        std::vector<unsigned char> payload{0x01, 0xE1};
        AppendOpackString(payload, "SmartRoutingKeyShowNearbyUI");
        payload.push_back(0x01);
        return WrapSmartRoutingPacket(targetMac, payload);
    }

    std::vector<unsigned char> AapAutoSwitchCapability::BuildTipiHijackPacket(const std::string& targetMac)
    {
        std::vector<unsigned char> payload{0x01, 0xE5};
        AppendOpackString(payload, "localscore");
        payload.push_back(0x30);
        payload.push_back(0x64);
        AppendOpackString(payload, "reason");
        AppendOpackString(payload, "Hijackv2");
        AppendOpackString(payload, "audioRoutingScore");
        payload.push_back(0x31);
        payload.push_back(0x2D);
        payload.push_back(0x01);
        AppendOpackString(payload, "audioRoutingSetOwnershipToFalse");
        payload.push_back(0x01);
        AppendOpackString(payload, "remotescore");
        payload.push_back(0xA5);
        return WrapSmartRoutingPacket(targetMac, payload);
    }

    std::vector<std::string> AapAutoSwitchCapability::ParseConnectedDevicesPacket(const std::vector<unsigned char>& data)
    {
        if (!HasAapHeader(data) || data[4] != OPCODE_CONNECTED_DEVICES || data.size() < 9)
            return {};

        const size_t count = static_cast<size_t>(data[8]);
        std::vector<std::string> macs;
        size_t offset = 9;
        for (size_t i = 0; i < count && offset + 8 <= data.size(); ++i, offset += 8)
        {
            macs.push_back(FormatMacBytes(data.data() + offset, false));
        }
        return macs;
    }

    std::optional<std::pair<std::string, uint8_t>> AapAutoSwitchCapability::ParseAudioSourcePacket(
        const std::vector<unsigned char>& data)
    {
        if (!HasAapHeader(data) || data[4] != OPCODE_AUDIO_SOURCE || data.size() < 13)
            return std::nullopt;
        return std::make_pair(FormatMacBytes(data.data() + 6, true), static_cast<uint8_t>(data[12]));
    }

    std::optional<std::string> AapAutoSwitchCapability::ParseSmartRoutingSenderMac(
        const std::vector<unsigned char>& data)
    {
        if (!HasAapHeader(data) || data[4] != OPCODE_SMART_ROUTING_RESP || data.size() < 14)
            return std::nullopt;
        return FormatMacBytes(data.data() + 6, true);
    }

    bool AapAutoSwitchCapability::IsSmartRoutingOwnershipRelease(const std::vector<unsigned char>& data)
    {
        if (!HasAapHeader(data) || data[4] != OPCODE_SMART_ROUTING_RESP || data.size() <= 14)
            return false;
        const std::string_view text(reinterpret_cast<const char*>(data.data() + 12), data.size() - 12);
        return text.find("SetOwnershipToFalse") != std::string_view::npos;
    }

    std::optional<bool> AapAutoSwitchCapability::ParseOwnsConnectionControl(const std::vector<unsigned char>& data)
    {
        if (!HasAapHeader(data) || data[4] != OPCODE_CONTROL_COMMAND || data.size() < 8)
            return std::nullopt;
        if (data[6] != CTRL_OWNS_CONNECTION)
            return std::nullopt;
        return data[7] == 0x01;
    }

    AapAutoSwitchSettings AapAutoSwitchCapability::LoadSettings() const
    {
        AapAutoSwitchSettings settings{};
        settings.enabled = device.LoadSettingBool("auto_switch").value_or(false);
        settings.requireInEarBle = device.LoadSettingBool("auto_switch_require_in_ear").value_or(false);
        settings.pauseOnExternalTakeover = device.LoadSettingBool("auto_switch_pause_on_takeover").value_or(true);
        const int64_t idleSecs = device.LoadSettingInt("auto_switch_release_on_idle").value_or(0);
        settings.releaseOnIdleSeconds = static_cast<int>(std::clamp<int64_t>(idleSecs, 0, 3600));
        return settings;
    }

    std::string AapAutoSwitchCapability::LoadExtraPeersCsv() const
    {
        return device.LoadSettingString("auto_switch_peers").value_or("");
    }

    void AapAutoSwitchCapability::SaveSettings(const AapAutoSwitchSettings& settings)
    {
        device.SaveSettingBool("auto_switch", settings.enabled);
        device.SaveSettingBool("auto_switch_require_in_ear", settings.requireInEarBle);
        device.SaveSettingBool("auto_switch_pause_on_takeover", settings.pauseOnExternalTakeover);
        device.SaveSettingInt("auto_switch_release_on_idle", settings.releaseOnIdleSeconds);
        device.SetAutoSwitchYieldEnabled(settings.enabled);
    }

    void AapAutoSwitchCapability::LatchRemoteCall(const char* source)
    {
        const auto until = std::chrono::steady_clock::now() + REMOTE_CALL_LATCH_DURATION;
        bool newlyLatched = false;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            newlyLatched = (std::chrono::steady_clock::now() >= _remoteCallLatchUntil);
            if (until > _remoteCallLatchUntil)
                _remoteCallLatchUntil = until;
        }
        if (newlyLatched)
        {
            Logger::Info("%s: latched %llds remote call/VoIP protection (%s)",
                         device.GetName().c_str(),
                         static_cast<long long>(REMOTE_CALL_LATCH_DURATION.count()),
                         source);
        }
    }

    std::chrono::milliseconds AapAutoSwitchCapability::GetRemoteCallLatchRemaining() const
    {
        auto remaining = device.GetBleCallLatchRemaining(BLE_CALL_LATCH_DURATION, BLE_POST_CALL_GRACE);

        // If fresh BLE explicitly reports Idle (audioState == 0), allow the TiPi VoIP latch
        // to expire after the short post-call grace window instead of blocking local playback.
        const auto bleState = device.GetFreshBleConnectionState(std::chrono::seconds{10});
        const bool bleExplicitlyIdle = bleState.has_value() && bleState->second == 0;

        std::lock_guard<std::mutex> lock(_mutex);
        const auto now = std::chrono::steady_clock::now();
        if (now < _remoteCallLatchUntil)
        {
            auto tipiRem = std::chrono::duration_cast<std::chrono::milliseconds>(_remoteCallLatchUntil - now);
            if (bleExplicitlyIdle)
            {
                const auto grace = std::chrono::duration_cast<std::chrono::milliseconds>(BLE_POST_CALL_GRACE);
                tipiRem = std::min(tipiRem, grace);
            }
            if (tipiRem > remaining)
                remaining = tipiRem;
        }
        return remaining;
    }

    void AapAutoSwitchCapability::SetOwnsConnection(bool owns)
    {
        if (_ownsConnection.exchange(owns) != owns)
            _onChanged.FireEvent(*this);
    }

    bool AapAutoSwitchCapability::IsRemoteCallLatchActive() const
    {
        return GetRemoteCallLatchRemaining().count() > 0;
    }

    nlohmann::json AapAutoSwitchCapability::CreateJsonBody()
    {
        const auto settings = LoadSettings();
        auto bodyJson = nlohmann::json::object();
        bodyJson["ownsConnection"] = _ownsConnection.load();
        bodyJson["remoteCallActive"] = IsRemoteCallLatchActive();
        bodyJson["selected"] = nlohmann::json::object();
        bodyJson["selected"]["enabled"] = settings.enabled;
        bodyJson["selected"]["requireInEarBle"] = settings.requireInEarBle;
        bodyJson["selected"]["pauseOnExternalTakeover"] = settings.pauseOnExternalTakeover;
        bodyJson["selected"]["releaseOnIdleSeconds"] = settings.releaseOnIdleSeconds;
        return bodyJson;
    }

    void AapAutoSwitchCapability::ScheduleTipiFeatureFlags()
    {
        if (!LoadSettings().enabled || !device.GetConnected())
            return;

        const uint64_t gen = ++_tipiInitGeneration;
        std::weak_ptr<Device> weakDevice = device.weak_from_this();
        std::thread([this, weakDevice, gen]() {
            // Wait until the L2CAP 0x1001 AAP session is actually receiving data so our
            // packets are never dropped during connect or overwritten by _clientStartData.
            for (int i = 0; i < 30; ++i)
            {
                auto locked = weakDevice.lock();
                if (!locked || _tipiInitGeneration.load() != gen || !device.GetConnected() || !LoadSettings().enabled)
                    return;
                if (device.HasEstablishedSession())
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            auto locked = weakDevice.lock();
            if (!locked || _tipiInitGeneration.load() != gen || !device.GetConnected() || !LoadSettings().enabled)
                return;

            device.SendRawData(BuildTipiFeatureFlagsPacket());
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (_tipiInitGeneration.load() != gen || !device.GetConnected() || !LoadSettings().enabled)
                return;

            // Re-request all AAP notifications AFTER 0x4D=0xFF so AirPods immediately emit
            // fresh 0x2E (ConnectedDevices), 0x0E (AudioSource), and 0x09 (OwnsConnection).
            device.SendRawData({0x04, 0x00, 0x04, 0x00, 0x0F, 0x00, 0xFF, 0xFF, 0xFF, 0xFF});
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (_tipiInitGeneration.load() != gen || !device.GetConnected() || !LoadSettings().enabled)
                return;

            // Do not keep ownership locked on initial connect when nothing is playing locally;
            // releasing OwnsConnection=0 lets iPhone/Mac play immediately without disconnecting ACL.
            auto audioClient = device.GetAudioClient();
            const bool localActive = audioClient && audioClient->HasActivePlayback();
            bool micActive = false;
            if (audioClient && !localActive)
            {
                const std::string cardName = audioClient->GetNameFromMac(device.GetAddress());
                micActive = audioClient->HasActiveCaptureForCard(cardName);
            }
            if (!localActive && !micActive && !device.IsTakeoverInProgress())
            {
                _ownsConnection.store(false);
                Logger::Info("%s: connected while idle, releasing AAP OwnsConnection=0 for Apple ecosystem",
                             device.GetName().c_str());
                device.SendRawData(BuildOwnsConnectionPacket(false));
            }
        }).detach();
    }

    void AapAutoSwitchCapability::CancelIdleOwnershipRelease()
    {
        ++_ownershipIdleGeneration;
    }

    void AapAutoSwitchCapability::ScheduleIdleOwnershipRelease(bool fromMprisPause)
    {
        const auto settings = LoadSettings();
        if (!settings.enabled || !device.GetConnected())
            return;

        auto audioClient = device.GetAudioClient();
        if (!fromMprisPause && audioClient && audioClient->HasActivePlayback())
            return;

        const uint64_t gen = ++_ownershipIdleGeneration;
        std::weak_ptr<Device> weakDevice = device.weak_from_this();
        std::thread([this, weakDevice, gen, fromMprisPause]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            auto locked = weakDevice.lock();
            if (!locked)
                return;
            if (_ownershipIdleGeneration.load() != gen)
                return;
            if (!LoadSettings().enabled || !device.GetConnected() || device.IsTakeoverInProgress())
                return;

            auto mediaController = device.GetMediaController();
            if (mediaController && mediaController->IsAnyPlayerPlaying())
                return;

            auto client = device.GetAudioClient();
            if (client)
            {
                if (!fromMprisPause && client->HasActivePlayback())
                    return;
                const std::string cardName = client->GetNameFromMac(device.GetAddress());
                if (client->HasActiveCaptureForCard(cardName))
                    return;
            }

            if (_ownsConnection.exchange(false))
            {
                Logger::Info("%s: playback idle%s, releasing AAP OwnsConnection=0 (keeping Bluetooth + A2DP warm)",
                             device.GetName().c_str(), fromMprisPause ? " (MPRIS paused)" : "");
                device.SendRawData(BuildOwnsConnectionPacket(false));
            }
        }).detach();
    }

    void AapAutoSwitchCapability::NotifyPeersStreamingState(bool streaming)
    {
        if (!LoadSettings().enabled || !device.GetConnected())
            return;
        const std::string selfMac = ToUpperMac(device.GetAdapterAddress());
        if (selfMac.size() != 17)
            return;

        std::vector<std::string> peers;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            peers.assign(_connectedPeers.begin(), _connectedPeers.end());
        }
        for (const auto& peer : peers)
        {
            Logger::Info("%s: sending TiPi hostStreamingState=%s to peer %s",
                         device.GetName().c_str(), streaming ? "YES" : "NO", peer.c_str());
            auto pkt = BuildTipiMediaInfoPacket(selfMac, peer, streaming);
            if (!pkt.empty())
                device.SendRawData(pkt);
            if (!streaming)
            {
                // Reset our nearbyAudioScore back to idle (6) so Apple peers know they can
                // auto-switch back immediately when playback starts on iPhone/Mac.
                auto idleScore = BuildTipiAddDevicePacket(selfMac, peer);
                if (!idleScore.empty())
                    device.SendRawData(idleScore);
            }
        }
    }

    void AapAutoSwitchCapability::SendTipiShowUiToPeers()
    {
        std::vector<std::string> peers;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            peers.assign(_connectedPeers.begin(), _connectedPeers.end());
        }
        for (const auto& peer : peers)
        {
            auto pkt = BuildTipiShowUiPacket(peer);
            if (!pkt.empty())
                device.SendRawData(pkt);
        }
    }

    void AapAutoSwitchCapability::SendTipiHijackToPeers()
    {
        std::vector<std::string> peers;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            peers.assign(_connectedPeers.begin(), _connectedPeers.end());
        }
        for (const auto& peer : peers)
        {
            Logger::Info("%s: sending Apple TiPi Hijackv2 to peer %s", device.GetName().c_str(), peer.c_str());
            auto pkt = BuildTipiHijackPacket(peer);
            if (!pkt.empty())
                device.SendRawData(pkt);
        }
    }

    void AapAutoSwitchCapability::StartSystemPowerWatcher()
    {
        try
        {
            _systemBus = sdbus::createSystemBusConnection();
            _prepareForSleepSlot = _systemBus->addMatch(
                "type='signal',interface='org.freedesktop.login1.Manager',member='PrepareForSleep',path='/org/freedesktop/login1'",
                [this](sdbus::Message& msg)
                {
                    try
                    {
                        bool goingToSleep = false;
                        msg >> goingToSleep;
                        OnSystemPowerTransition(goingToSleep, "sleep");
                    }
                    catch (const sdbus::Error&)
                    {
                    }
                });
            _prepareForShutdownSlot = _systemBus->addMatch(
                "type='signal',interface='org.freedesktop.login1.Manager',member='PrepareForShutdown',path='/org/freedesktop/login1'",
                [this](sdbus::Message& msg)
                {
                    try
                    {
                        bool goingDown = false;
                        msg >> goingDown;
                        OnSystemPowerTransition(goingDown, "shutdown");
                    }
                    catch (const sdbus::Error&)
                    {
                    }
                });
            _systemBus->enterEventLoopAsync();
        }
        catch (const sdbus::Error& error)
        {
            Logger::Warn("Failed to start systemd-logind power watcher: %s", error.getMessage().c_str());
            _prepareForSleepSlot.reset();
            _prepareForShutdownSlot.reset();
            _systemBus.reset();
        }
    }

    void AapAutoSwitchCapability::OnSystemPowerTransition(bool entering, const char* kind)
    {
        if (entering)
        {
            _systemPowerTransition.store(true);
            ++_debounceGeneration;
            ++_tipiInitGeneration;
            CancelIdleRelease();
            CancelIdleOwnershipRelease();
            Logger::Info("%s: system entering %s, suppressing autoSwitch and releasing AAP ownership",
                         device.GetName().c_str(), kind);
            if (device.GetConnected() && _ownsConnection.exchange(false))
            {
                _onChanged.FireEvent(*this);
                device.SendRawData(BuildOwnsConnectionPacket(false));
            }
        }
        else
        {
            _systemPowerTransition.store(false);
            {
                std::lock_guard<std::mutex> lock(_mutex);
                _stateMachine.OnExternalTakeover(AapAutoSwitchStateMachine::Clock::now());
                ++_debounceGeneration;
            }
            Logger::Info("%s: system resumed from %s (5s autoSwitch wake cooldown)",
                         device.GetName().c_str(), kind);
        }
    }

    void AapAutoSwitchCapability::HandleRemoteOwnershipYield(const char* reason, bool vacateSlot, bool immediateVacate)
    {
        const auto settings = LoadSettings();
        if (!settings.enabled || _systemPowerTransition.load())
            return;

        const bool previouslyOwned = _ownsConnection.exchange(false);
        if (previouslyOwned)
            _onChanged.FireEvent(*this);
        CancelIdleRelease();
        CancelIdleOwnershipRelease();
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _stateMachine.OnExternalTakeover(AapAutoSwitchStateMachine::Clock::now());
            ++_debounceGeneration;
        }

        device.SendRawData(BuildOwnsConnectionPacket(false));

        if (previouslyOwned && settings.pauseOnExternalTakeover)
        {
            Logger::Info("%s: pausing local media after peer takeover", device.GetName().c_str());
            device.PauseMedia();
        }

        if (vacateSlot)
        {
            // Another Linux MagicPods host took ownership: vacate this AirPods multipoint ACL slot
            // so iPhone/Mac keeps the 2nd H2 multipoint slot.
            Logger::Info("%s: another Linux MagicPods host took over (%s), vacating multipoint slot%s",
                         device.GetName().c_str(), reason, immediateVacate ? " immediately" : " for Apple devices");
            if (immediateVacate)
            {
                if (device.GetConnected())
                {
                    try {
                        device.DisconnectAsync([](const sdbus::Error*) {});
                    } catch (const sdbus::Error& e) {
                        Logger::Debug("%s: immediate vacate DisconnectAsync failed: %s", device.GetName().c_str(), e.what());
                    }
                }
                return;
            }
            std::weak_ptr<Device> weakDevice = device.weak_from_this();
            std::thread([this, weakDevice]() {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                auto locked = weakDevice.lock();
                if (!locked)
                    return;
                if (_ownsConnection.load() || !device.GetConnected())
                    return;
                try {
                    device.DisconnectAsync([](const sdbus::Error*) {});
                } catch (const sdbus::Error& e) {
                    Logger::Debug("%s: vacate DisconnectAsync failed: %s", device.GetName().c_str(), e.what());
                }
            }).detach();
            return;
        }

        Logger::Info("%s: yielding audio to Apple peer (%s), keeping multipoint ACL + A2DP idle",
                     device.GetName().c_str(), reason);
        if (auto audioClient = device.GetAudioClient())
        {
            if (!audioClient->GetSinkInfoByName("spatialpods_virtual_71").has_value())
            {
                const std::string cardName = audioClient->GetNameFromMac(device.GetAddress());
                if (auto card = audioClient->GetCardInfoByName(cardName); card.has_value())
                    audioClient->SwitchCardToSpeakers(card.value());
            }
        }
    }

    void AapAutoSwitchCapability::OnReceivedData(const std::vector<unsigned char>& data)
    {
        if (!HasAapHeader(data) || !LoadSettings().enabled)
            return;

        const unsigned char opcode = data[4];
        const std::string selfMac = ToUpperMac(device.GetAdapterAddress());

        if (opcode == OPCODE_CONNECTED_DEVICES)
        {
            const auto macs = ParseConnectedDevicesPacket(data);
            bool activeLinuxPeerOwns = false;
            if (data.size() >= 9)
            {
                const size_t count = static_cast<size_t>(data[8]);
                std::string summary;
                size_t offset = 9;
                for (size_t i = 0; i < count && offset + 8 <= data.size(); ++i, offset += 8)
                {
                    if (!summary.empty())
                        summary += ", ";
                    const std::string peerMac = FormatMacBytes(data.data() + offset, false);
                    const unsigned info1 = static_cast<unsigned>(data[offset + 6]);
                    const unsigned info2 = static_cast<unsigned>(data[offset + 7]);
                    char entry[32]{};
                    std::snprintf(entry, sizeof(entry), "%s(%02X/%02X)",
                                  peerMac.c_str(), info1, info2);
                    summary += entry;
                    if (!selfMac.empty() && peerMac != selfMac && (info2 & 0x02u) != 0)
                    {
                        std::lock_guard<std::mutex> lock(_mutex);
                        if (_linuxPeers.find(peerMac) != _linuxPeers.end())
                            activeLinuxPeerOwns = true;
                    }
                }
                Logger::Info("%s: TiPi ConnectedDevices (count=%zu): %s",
                             device.GetName().c_str(), count, summary.c_str());
            }
            if (activeLinuxPeerOwns && !_ownsConnection.load() && !device.IsTakeoverInProgress())
            {
                const bool localActive =
                    (device.GetAudioClient() && device.GetAudioClient()->HasActivePlayback()) ||
                    (device.GetMediaController() && device.GetMediaController()->IsAnyPlayerPlaying());
                if (!localActive)
                {
                    HandleRemoteOwnershipYield("TiPi Linux peer owns connection", true, true);
                    return;
                }
            }
            std::vector<std::string> newlyAdded;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                std::set<std::string> nextPeers;
                for (const auto& mac : macs)
                {
                    if (!selfMac.empty() && mac == selfMac)
                        continue;
                    nextPeers.insert(mac);
                    if (_connectedPeers.find(mac) == _connectedPeers.end())
                        newlyAdded.push_back(mac);
                }
                _connectedPeers = std::move(nextPeers);
            }
            for (const auto& peer : newlyAdded)
            {
                Logger::Info("%s: Apple TiPi multipoint peer connected: %s", device.GetName().c_str(), peer.c_str());
                if (selfMac.size() == 17)
                {
                    auto newDev = BuildTipiNewDevicePacket(selfMac, peer);
                    auto addTipi = BuildTipiAddDevicePacket(selfMac, peer);
                    if (!newDev.empty())
                        device.SendRawData(newDev);
                    if (!addTipi.empty())
                        device.SendRawData(addTipi);
                }
                const bool localActive =
                    (device.GetAudioClient() && device.GetAudioClient()->HasActivePlayback()) ||
                    (device.GetMediaController() && device.GetMediaController()->IsAnyPlayerPlaying()) ||
                    device.IsTakeoverInProgress();
                if (localActive)
                {
                    auto showUi = BuildTipiShowUiPacket(peer);
                    auto hijack = BuildTipiHijackPacket(peer);
                    if (!showUi.empty())
                        device.SendRawData(showUi);
                    if (!hijack.empty())
                        device.SendRawData(hijack);
                }
            }
            return;
        }

        if (opcode == OPCODE_AUDIO_SOURCE)
        {
            auto parsed = ParseAudioSourcePacket(data);
            if (!parsed.has_value())
                return;
            const auto& [mac, type] = parsed.value();
            if (type == 0 || mac == "00:00:00:00:00:00" || (!selfMac.empty() && mac == selfMac))
            {
                _remoteAudioSourceType.store(0);
                _remotePeerStreaming.store(false);
                return;
            }
            _remoteAudioSourceType.store(type);
            if (type == 1)
                LatchRemoteCall("TiPi AudioSource type=1");
            if (!selfMac.empty() && mac != selfMac)
            {
                bool inPostTakeoverGrace = false;
                {
                    std::lock_guard<std::mutex> lock(_mutex);
                    if (_lastTakeoverFinishedAt.time_since_epoch().count() != 0)
                    {
                        inPostTakeoverGrace =
                            (std::chrono::steady_clock::now() - _lastTakeoverFinishedAt) < std::chrono::seconds{4};
                    }
                }
                if ((device.IsTakeoverInProgress() || inPostTakeoverGrace) && type != 1)
                {
                    Logger::Info("%s: ignoring initial/stale AudioSource from %s (type=%u) during/after local takeover",
                                 device.GetName().c_str(), mac.c_str(), static_cast<unsigned>(type));
                    return;
                }
                bool isLinuxPeer = false;
                {
                    std::lock_guard<std::mutex> lock(_mutex);
                    isLinuxPeer = _linuxPeers.find(mac) != _linuxPeers.end();
                }
                Logger::Info("%s: peer %s became active audio source (type=%u, linuxPeer=%s)",
                             device.GetName().c_str(), mac.c_str(), static_cast<unsigned>(type),
                             isLinuxPeer ? "true" : "false");
                HandleRemoteOwnershipYield("TiPi AudioSource", isLinuxPeer, isLinuxPeer);
            }
            return;
        }

        if (opcode == OPCODE_SMART_ROUTING_RESP)
        {
            const auto senderOpt = ParseSmartRoutingSenderMac(data);
            const std::string senderMac = senderOpt.value_or("");

            std::string printable;
            if (data.size() > 14)
            {
                for (size_t i = 14; i < data.size(); ++i)
                {
                    const unsigned char c = data[i];
                    if (c >= 0x20 && c <= 0x7E)
                        printable.push_back(static_cast<char>(c));
                    else if (!printable.empty() && printable.back() != ' ')
                        printable.push_back(' ');
                }
            }
            Logger::Info("%s: TiPi SmartRoutingResp from %s: %s",
                         device.GetName().c_str(), senderMac.c_str(), printable.c_str());

            bool isLinuxPeer = false;
            if (!senderMac.empty())
            {
                std::lock_guard<std::mutex> lock(_mutex);
                if (printable.find("LinuxPC") != std::string::npos)
                    _linuxPeers.insert(senderMac);
                isLinuxPeer = _linuxPeers.find(senderMac) != _linuxPeers.end();
            }

            const bool peerExplicitlyNotStreaming =
                (printable.find("hostStreamingState") != std::string::npos) &&
                (printable.find("NO") != std::string::npos) &&
                (printable.find("YES") == std::string::npos);

            if (!peerExplicitlyNotStreaming && AutoSwitchPolicy::IsRemoteVoipApp(printable))
            {
                LatchRemoteCall("TiPi remote VoIP app");
            }
            if (auto peerIdle = AutoSwitchPolicy::ParseTipiPeerIdleSeconds(printable); peerIdle.has_value())
            {
                std::lock_guard<std::mutex> lock(_mutex);
                _remotePeerIdleSeconds = peerIdle;
                _remotePeerIdleSeenAt = std::chrono::steady_clock::now();
            }
            if (printable.find("hostStreamingState") != std::string::npos)
            {
                if (printable.find("YES") != std::string::npos &&
                    printable.find("Unknown") == std::string::npos &&
                    printable.find("NA") == std::string::npos)
                {
                    _remotePeerStreaming.store(true);
                }
                else if (printable.find("NO") != std::string::npos)
                {
                    _remotePeerStreaming.store(false);
                }
            }

            if (device.IsTakeoverInProgress())
            {
                Logger::Debug("%s: ignoring TiPi SmartRoutingResp from %s while local takeover is in progress",
                              device.GetName().c_str(), senderMac.c_str());
                return;
            }

            if (IsSmartRoutingOwnershipRelease(data))
            {
                HandleRemoteOwnershipYield("TiPi SetOwnershipToFalse", isLinuxPeer);
            }
            else if (printable.find("YES") != std::string::npos &&
                     printable.find("Unknown") == std::string::npos &&
                     printable.find("NA") == std::string::npos &&
                     (!device.GetAudioClient() || !device.GetAudioClient()->HasActivePlayback()))
            {
                HandleRemoteOwnershipYield("TiPi peer streaming while local idle", isLinuxPeer);
            }
            return;
        }

        if (opcode == OPCODE_CONTROL_COMMAND)
        {
            if (auto owns = ParseOwnsConnectionControl(data); owns.has_value())
            {
                if (*owns)
                {
                    Logger::Info("%s: AAP OwnsConnection=true confirmed by AirPods", device.GetName().c_str());
                    _ownsConnection.store(true);
                }
                else
                {
                    // Only treat OwnsConnection=false as a remote takeover when we actually owned
                    // the connection (1 -> 0). Our own idle release sets _ownsConnection=false first,
                    // so its ACK must not trigger cooldown or switch the desktop sink to speakers.
                    if (_ownsConnection.load())
                    {
                        HandleRemoteOwnershipYield("AAP OwnsConnection=false");
                    }
                    else
                    {
                        Logger::Info("%s: AAP OwnsConnection=false confirmed by AirPods (idle release)",
                                     device.GetName().c_str());
                    }
                }
            }
        }
    }

    void AapAutoSwitchCapability::CancelIdleRelease()
    {
        ++_idleGeneration;
    }

    void AapAutoSwitchCapability::ScheduleIdleReleaseIfNeeded()
    {
        const auto settings = LoadSettings();
        if (!settings.enabled || settings.releaseOnIdleSeconds <= 0)
            return;
        if (!device.GetConnected() || device.IsHeadTrackingActive())
            return;

        auto audioClient = device.GetAudioClient();
        if (audioClient && audioClient->HasActivePlayback())
            return;

        const uint64_t gen = ++_idleGeneration;
        const int delaySec = settings.releaseOnIdleSeconds;
        std::weak_ptr<Device> weakDevice = device.weak_from_this();

        std::thread([this, weakDevice, gen, delaySec]() {
            std::this_thread::sleep_for(std::chrono::seconds(delaySec));
            auto locked = weakDevice.lock();
            if (!locked)
                return;
            if (_idleGeneration.load() != gen)
                return;

            const auto currentSettings = LoadSettings();
            if (!currentSettings.enabled || currentSettings.releaseOnIdleSeconds <= 0)
                return;
            if (!device.GetConnected())
                return;
            if (device.IsHeadTrackingActive())
            {
                Logger::Debug("%s: skipping idle release while SpatialPods head tracking is active", device.GetName().c_str());
                return;
            }

            auto client = device.GetAudioClient();
            if (client)
            {
                if (client->HasActivePlayback())
                    return;
                if (client->GetSinkInfoByName("spatialpods_virtual_71").has_value())
                {
                    Logger::Debug("%s: skipping idle release while SpatialPods virtual sink is active", device.GetName().c_str());
                    return;
                }
                const std::string cardName = client->GetNameFromMac(device.GetAddress());
                if (client->HasActiveCaptureForCard(cardName))
                {
                    Logger::Debug("%s: skipping idle release while AirPods mic is in use", device.GetName().c_str());
                    return;
                }
            }

            Logger::Info("%s: idle for %ds, releasing AirPods to ecosystem", device.GetName().c_str(), delaySec);
            try {
                device.DisconnectAsync([](const sdbus::Error*) {});
            } catch (const sdbus::Error& e) {
                Logger::Warn("%s: idle release DisconnectAsync failed: %s", device.GetName().c_str(), e.what());
            }
        }).detach();
    }

    StreamIntent AapAutoSwitchCapability::ResolveStreamIntent(uint32_t streamIndex) const
    {
        if (streamIndex == MPRIS_SYNTHETIC_STREAM)
            return StreamIntent::High;

        auto audioClient = device.GetAudioClient();
        if (streamIndex == PEAK_AUDIBLE_SYNTHETIC_STREAM)
        {
            if (auto mc = device.GetMediaController(); mc && mc->IsAnyPlayerPlaying())
                return StreamIntent::High;
            if (!audioClient)
                return StreamIntent::Low;
            StreamIntent best = StreamIntent::Low;
            const auto streams = audioClient->GetActiveTriggerStreams();
            if (streams.empty())
                return StreamIntent::Low;
            for (const auto& s : streams)
            {
                const StreamIntent candidate = AutoSwitchPolicy::ClassifyStreamIntent(s);
                if (candidate == StreamIntent::High)
                    return StreamIntent::High;
                if (candidate == StreamIntent::Normal)
                    best = StreamIntent::Normal;
            }
            return best;
        }

        if (audioClient)
        {
            if (auto info = audioClient->GetSinkInputInfo(streamIndex); info.has_value())
                return AutoSwitchPolicy::ClassifyStreamIntent(*info);
        }
        return StreamIntent::Normal;
    }

    TakeoverPolicyDecision AapAutoSwitchCapability::EvaluateStreamPolicy(uint32_t streamIndex, bool isConnected) const
    {
        TakeoverPolicyContext ctx{};
        ctx.intent = ResolveStreamIntent(streamIndex);
        ctx.isConnected = isConnected;
        ctx.isMprisPlay = (streamIndex == MPRIS_SYNTHETIC_STREAM);
        ctx.screenLocked = _env && _env->IsScreenLocked();
        ctx.idleSeconds = _env ? _env->GetSessionIdleSeconds() : std::nullopt;
        ctx.inCaseFresh = device.IsBleInCaseFresh(AapAutoSwitchStateMachine::BLE_IN_EAR_MAX_AGE);

        auto audioClient = device.GetAudioClient();
        if (ctx.isMprisPlay)
        {
            ctx.hasFocusTracking = _env && _env->HasFocusTracking();
            ctx.isFocusedWindow = true;
        }
        else if (streamIndex == PEAK_AUDIBLE_SYNTHETIC_STREAM)
        {
            ctx.hasFocusTracking = _env && (_env->HasFocusTracking() || _env->IsSteamOsGameMode());
            if (auto mc = device.GetMediaController(); mc && mc->IsAnyPlayerPlaying())
            {
                ctx.isMprisPlay = true;
                ctx.isFocusedWindow = true;
            }
            else if (audioClient)
            {
                for (const auto& s : audioClient->GetActiveTriggerStreams())
                {
                    if (AutoSwitchPolicy::IsLocalCallStream(s))
                        ctx.isLocalCall = true;
                    if (AutoSwitchEnvironment::IsSteamGameProcess(s.processId))
                        ctx.isSteamGame = true;
                    if (_env && _env->HasFocusTracking() && _env->IsStreamInFocusedWindow(s))
                        ctx.isFocusedWindow = true;
                }
            }
        }
        else if (audioClient)
        {
            if (auto info = audioClient->GetSinkInputInfo(streamIndex); info.has_value())
            {
                ctx.isLocalCall = AutoSwitchPolicy::IsLocalCallStream(*info);
                ctx.isSteamGame = AutoSwitchEnvironment::IsSteamGameProcess(info->processId);
                if (_env && _env->HasFocusTracking())
                {
                    ctx.hasFocusTracking = true;
                    ctx.isFocusedWindow = _env->IsStreamInFocusedWindow(*info);
                }
                else if (_env && _env->IsSteamOsGameMode())
                {
                    // On SteamOS Game Mode, treat running Steam games as focused and other helpers as unfocused.
                    ctx.hasFocusTracking = true;
                    ctx.isFocusedWindow = ctx.isSteamGame || ctx.isLocalCall;
                }
            }
        }

        const auto bleState = device.GetFreshBleConnectionState(AapAutoSwitchStateMachine::BLE_IN_EAR_MAX_AGE);
        // On AirPods Pro 3 / H2, BLE byte 10 bits [1:0] == 2 is broadcast continuously during normal
        // connected/media states (not only HFP calls). Only treat state 3 (ringing/call) as a BLE call,
        // and treat states 1 and 2 as remote media so focused local video/games (local=85 > remote=70)
        // can seamlessly take over while unfocused background tabs stay blocked.
        const bool bleCall = bleState.has_value() && bleState->second >= 3;
        const bool bleMedia = bleState.has_value() && (bleState->second == 1 || bleState->second == 2);
        const bool callLatch = IsRemoteCallLatchActive();
        const bool notOwnedHere = !_ownsConnection.load();

        bool hasConnectedPeers = false;
        std::optional<uint32_t> remoteIdleSeconds{};
        {
            std::lock_guard<std::mutex> lock(_mutex);
            hasConnectedPeers = !_connectedPeers.empty();
            if (_remotePeerIdleSeconds.has_value() &&
                _remotePeerIdleSeenAt.time_since_epoch().count() != 0 &&
                (std::chrono::steady_clock::now() - _remotePeerIdleSeenAt) <= std::chrono::seconds{90})
            {
                remoteIdleSeconds = _remotePeerIdleSeconds;
            }
        }
        ctx.remoteIdleSeconds = remoteIdleSeconds;

        if (isConnected)
        {
            const uint8_t srcType = _remoteAudioSourceType.load();
            ctx.remoteConnected = hasConnectedPeers;
            ctx.remoteCallActive = (srcType == 1) || (notOwnedHere && (bleCall || callLatch));
            ctx.remoteMediaActive = (srcType == 2) || _remotePeerStreaming.load() || (notOwnedHere && bleMedia);
        }
        else
        {
            ctx.remoteConnected = bleState.has_value() && bleState->first > 0;
            ctx.remoteCallActive = bleCall || callLatch;
            ctx.remoteMediaActive = bleMedia;
        }

        return AutoSwitchPolicy::Evaluate(ctx);
    }

    void AapAutoSwitchCapability::TriggerStreamEvaluation(uint32_t streamIndex)
    {
        if (!LoadSettings().enabled || _systemPowerTransition.load())
            return;

        const bool isConnected = device.GetConnected();
        const auto decision = EvaluateStreamPolicy(streamIndex, isConnected);
        if (!decision.allowed)
        {
            Logger::Info("%s: autoSwitch blocked stream %u (local=%d, remote=%d, reason=%s)",
                         device.GetName().c_str(),
                         streamIndex,
                         decision.localScore,
                         decision.remoteScore,
                         decision.reason);
            if (decision.localScore > 0 &&
                std::string_view(decision.reason) == "remote call/VoIP latch active")
            {
                auto rem = GetRemoteCallLatchRemaining();
                auto retryDelay = std::clamp(
                    rem + std::chrono::milliseconds{400},
                    std::chrono::milliseconds{1000},
                    std::chrono::milliseconds{11000});
                ScheduleLatchRetry(streamIndex, retryDelay);
            }
            return;
        }

        _latchRetryGeneration.fetch_add(1);
        CancelIdleRelease();
        CancelIdleOwnershipRelease();
        uint64_t gen = 0;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _stateMachine.OnStreamStarted(streamIndex, AapAutoSwitchStateMachine::Clock::now());
            gen = ++_debounceGeneration;
        }
        ScheduleEvaluationAfterDebounce(gen, streamIndex, decision.requiredDebounce);
    }

    void AapAutoSwitchCapability::ScheduleLatchRetry(
        uint32_t streamIndex,
        std::chrono::milliseconds delay)
    {
        const uint64_t gen = ++_latchRetryGeneration;
        std::weak_ptr<Device> weakDevice = device.weak_from_this();
        std::thread([this, weakDevice, gen, streamIndex, delay]() {
            std::this_thread::sleep_for(delay);
            auto locked = weakDevice.lock();
            if (!locked)
                return;
            if (_latchRetryGeneration.load() != gen)
                return;
            if (!LoadSettings().enabled || _systemPowerTransition.load())
                return;

            auto audioClient = device.GetAudioClient();
            auto mediaController = device.GetMediaController();
            bool stillActive = false;
            if (streamIndex == MPRIS_SYNTHETIC_STREAM)
                stillActive = mediaController && mediaController->IsAnyPlayerPlaying();
            else if (streamIndex == PEAK_AUDIBLE_SYNTHETIC_STREAM)
                stillActive = audioClient && audioClient->IsOutputAudible();
            else
                stillActive = audioClient && audioClient->IsTriggerStreamActive(streamIndex);

            if (!stillActive)
                return;
            if (IsRemoteCallLatchActive())
                return;

            Logger::Info("%s: retrying stream %u after remote call/VoIP latch cleared",
                         device.GetName().c_str(), streamIndex);
            TriggerStreamEvaluation(streamIndex);
        }).detach();
    }

    void AapAutoSwitchCapability::TryPreWarmOnUserActivity()
    {
        const auto settings = LoadSettings();
        if (!settings.enabled || _systemPowerTransition.load())
            return;
        if (device.GetConnected() || device.IsTakeoverInProgress())
            return;
        if (_env && _env->IsScreenLocked())
            return;
        if (IsRemoteCallLatchActive())
            return;

        // Only pre-warm when AirPods are out of case, in-ear, and have a free multipoint slot (hosts < 2)
        // so we never evict another active host just because the user moved their mouse.
        if (device.IsBleInCaseFresh(AapAutoSwitchStateMachine::BLE_IN_EAR_MAX_AGE))
            return;
        if (!device.IsBleInEarFresh(AapAutoSwitchStateMachine::BLE_IN_EAR_MAX_AGE))
            return;
        const auto bleState = device.GetFreshBleConnectionState(AapAutoSwitchStateMachine::BLE_IN_EAR_MAX_AGE);
        if (!bleState.has_value() || bleState->first >= 2 || bleState->second >= 3)
            return;

        const auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (_lastPreWarmAt.time_since_epoch().count() != 0 &&
                (now - _lastPreWarmAt) < std::chrono::seconds{30})
            {
                return;
            }
            _lastPreWarmAt = now;
        }

        Logger::Info("%s: user activity detected with free multipoint slot (hosts=%u), pre-warming warm ACL+AAP link",
                     device.GetName().c_str(), static_cast<unsigned>(bleState->first));
        device.PreWarmMultipointAsync(false);
    }

    void AapAutoSwitchCapability::ScheduleEvaluationAfterDebounce(
        uint64_t generation,
        uint32_t streamIndex,
        std::chrono::milliseconds debounce)
    {
        std::weak_ptr<Device> weakDevice = device.weak_from_this();
        std::thread([this, weakDevice, generation, streamIndex, debounce]() {
            std::this_thread::sleep_for(debounce);
            auto locked = weakDevice.lock();
            if (!locked)
                return;
            if (_debounceGeneration.load() != generation)
                return;
            EvaluateTakeover(streamIndex);
        }).detach();
    }

    void AapAutoSwitchCapability::EvaluateTakeover(uint32_t streamIndex)
    {
        const auto settings = LoadSettings();
        if (!settings.enabled || _systemPowerTransition.load())
            return;

        auto audioClient = device.GetAudioClient();
        const bool isConnected = device.GetConnected();
        bool alreadyActiveOnThisHost = false;
        if (isConnected && _ownsConnection.load() && audioClient)
        {
            const std::string cardName = audioClient->GetNameFromMac(device.GetAddress());
            if (auto card = audioClient->GetCardInfoByName(cardName); card.has_value())
            {
                auto defaultSink = audioClient->GetDefaultSinkName();
                if (defaultSink.has_value())
                {
                    if (*defaultSink == "spatialpods_virtual_71")
                    {
                        alreadyActiveOnThisHost = true;
                    }
                    else if (auto sink = audioClient->GetSinkInfoByName(*defaultSink);
                             sink.has_value() && sink->IsOnCard(*card))
                    {
                        alreadyActiveOnThisHost = true;
                    }
                }
            }
        }
        if (alreadyActiveOnThisHost)
            return;

        const auto policyDecision = EvaluateStreamPolicy(streamIndex, isConnected);
        if (!policyDecision.allowed)
        {
            Logger::Info("%s: autoSwitch blocked stream %u after debounce (local=%d, remote=%d, reason=%s)",
                         device.GetName().c_str(),
                         streamIndex,
                         policyDecision.localScore,
                         policyDecision.remoteScore,
                         policyDecision.reason);
            return;
        }

        auto mediaController = device.GetMediaController();
        bool streamStillActive = false;
        if (streamIndex == MPRIS_SYNTHETIC_STREAM)
            streamStillActive = mediaController && mediaController->IsAnyPlayerPlaying();
        else if (streamIndex == PEAK_AUDIBLE_SYNTHETIC_STREAM)
            streamStillActive = audioClient && audioClient->IsOutputAudible();
        else
            streamStillActive = audioClient && audioClient->IsTriggerStreamActive(streamIndex);

        const bool bleInEarFresh = device.IsBleInEarFresh(AapAutoSwitchStateMachine::BLE_IN_EAR_MAX_AGE);
        const auto now = AapAutoSwitchStateMachine::Clock::now();

        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (!_stateMachine.ShouldTriggerTakeover(
                    settings, alreadyActiveOnThisHost, streamStillActive, bleInEarFresh, now,
                    policyDecision.requiredDebounce))
            {
                Logger::Info(
                    "%s: autoSwitch skipped stream %u (active=%s, bleInEarFresh=%s, requireInEarBle=%s)",
                    device.GetName().c_str(),
                    streamIndex,
                    streamStillActive ? "true" : "false",
                    bleInEarFresh ? "true" : "false",
                    settings.requireInEarBle ? "true" : "false");
                return;
            }
            _stateMachine.OnTakeoverStarted();
        }

        std::string streamDesc;
        if (streamIndex == MPRIS_SYNTHETIC_STREAM)
            streamDesc = "MPRIS";
        else if (streamIndex == PEAK_AUDIBLE_SYNTHETIC_STREAM)
            streamDesc = "PCM audible resume";
        else
            streamDesc = audioClient ? audioClient->DescribeSinkInput(streamIndex) : std::string("unknown");

        if (isConnected)
        {
            Logger::Info("%s: playback stream %u (%s, intent=%s) active, reclaiming audio via Apple TiPi Smart Routing",
                         device.GetName().c_str(), streamIndex, streamDesc.c_str(),
                         AutoSwitchPolicy::StreamIntentToString(ResolveStreamIntent(streamIndex)));
            CancelIdleOwnershipRelease();
            SetOwnsConnection(true);
            device.SendRawData(BuildOwnsConnectionPacket(true));
            NotifyPeersStreamingState(true);
            SendTipiShowUiToPeers();
            SendTipiHijackToPeers();
        }
        else
        {
            // Before cold-stealing AirPods from another device, verify the local default sink
            // is actually emitting non-zero PCM so silent background streams (e.g. Wine helpers)
            // cannot hijack active audio on another host.
            if (streamIndex != MPRIS_SYNTHETIC_STREAM && audioClient &&
                !audioClient->ProbeDefaultSinkAudible(std::chrono::milliseconds(200)))
            {
                Logger::Info("%s: skipping cold autoSwitch for stream %u (%s): default sink is digitally silent",
                             device.GetName().c_str(), streamIndex, streamDesc.c_str());
                std::lock_guard<std::mutex> lock(_mutex);
                _stateMachine.OnConnected();
                return;
            }
            Logger::Info("%s: playback stream %u (%s, intent=%s) active, pulling AirPods via AAP takeover",
                         device.GetName().c_str(), streamIndex, streamDesc.c_str(),
                         AutoSwitchPolicy::StreamIntentToString(ResolveStreamIntent(streamIndex)));
            CancelIdleOwnershipRelease();
            SetOwnsConnection(true);
            // Notify Linux LAN/NetBird peers immediately so any other Linux host vacates
            // multipoint slot 2 in <1 ms before BR/EDR paging begins.
            if (_env)
                _env->BroadcastPeerTakeover(LoadExtraPeersCsv());
        }

        std::weak_ptr<Device> weakDevice = device.weak_from_this();
        const bool started = device.TakeOverAsync([this, weakDevice](bool succeeded) {
            auto locked = weakDevice.lock();
            if (!locked)
                return;
            if (!succeeded && !device.GetConnected())
                SetOwnsConnection(false);
            {
                std::lock_guard<std::mutex> lock(_mutex);
                if (succeeded)
                    _lastTakeoverFinishedAt = std::chrono::steady_clock::now();
                _stateMachine.OnTakeoverAttemptFinished(succeeded, AapAutoSwitchStateMachine::Clock::now());
            }
            if (succeeded && _env)
                _env->ShowSwitchedNotification(device.GetName());
        });

        if (!started)
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _stateMachine.OnTakeoverAttemptFinished(false, AapAutoSwitchStateMachine::Clock::now());
        }
    }

    void AapAutoSwitchCapability::OnScreenLockChanged(bool locked)
    {
        if (locked)
        {
            ++_debounceGeneration;
            CancelIdleRelease();
            CancelIdleOwnershipRelease();
            if (device.GetConnected() && _ownsConnection.exchange(false))
            {
                Logger::Info("%s: screen locked, releasing AAP OwnsConnection=0 to ecosystem",
                             device.GetName().c_str());
                NotifyPeersStreamingState(false);
                device.SendRawData(BuildOwnsConnectionPacket(false));
            }
            return;
        }

        const auto settings = LoadSettings();
        if (!settings.enabled || _systemPowerTransition.load() ||
            device.GetConnected() || device.IsTakeoverInProgress())
        {
            return;
        }

        if (!device.IsBleInEarFresh(AapAutoSwitchStateMachine::BLE_IN_EAR_MAX_AGE) ||
            device.IsBleInCaseFresh(AapAutoSwitchStateMachine::BLE_IN_EAR_MAX_AGE))
        {
            return;
        }

        if (auto bleState = device.GetFreshBleConnectionState(AapAutoSwitchStateMachine::BLE_IN_EAR_MAX_AGE);
            bleState.has_value() && bleState->first == 1 && bleState->second < 2)
        {
            device.PreWarmMultipointAsync(bleState->second == 0);
        }
    }

    void AapAutoSwitchCapability::OnUndoTakeoverRequested()
    {
        Logger::Info("%s: user clicked Switch Back undo notification, holding off autoSwitch for 10m",
                     device.GetName().c_str());
        _ownsConnection.store(false);
        CancelIdleRelease();
        CancelIdleOwnershipRelease();
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _stateMachine.ApplyCooldown(UNDO_HOLD_COOLDOWN, AapAutoSwitchStateMachine::Clock::now());
            ++_debounceGeneration;
        }

        if (device.GetConnected())
        {
            NotifyPeersStreamingState(false);
            device.SendRawData(BuildOwnsConnectionPacket(false));
        }

        device.PauseMedia();

        if (auto audioClient = device.GetAudioClient())
        {
            if (!audioClient->GetSinkInfoByName("spatialpods_virtual_71").has_value())
            {
                const std::string cardName = audioClient->GetNameFromMac(device.GetAddress());
                if (auto card = audioClient->GetCardInfoByName(cardName); card.has_value())
                    audioClient->SwitchCardToSpeakers(card.value());
            }
        }
    }

    void AapAutoSwitchCapability::OnUdpPeerTakeover(const std::string&, const std::string&)
    {
        if (!LoadSettings().enabled || _systemPowerTransition.load())
            return;
        if (!device.GetConnected() && !device.IsTakeoverInProgress())
            return;
        HandleRemoteOwnershipYield("UDP peer takeover", true, true);
    }

    void AapAutoSwitchCapability::OnOutputAudibleChanged(bool audible)
    {
        if (!LoadSettings().enabled || _systemPowerTransition.load() || !device.GetConnected())
            return;

        if (!audible)
        {
            if (device.IsTakeoverInProgress() || device.IsHeadTrackingActive())
                return;
            if (auto mc = device.GetMediaController(); mc && mc->IsAnyPlayerPlaying())
                return;
            if (auto audioClient = device.GetAudioClient())
            {
                const std::string cardName = audioClient->GetNameFromMac(device.GetAddress());
                if (audioClient->HasActiveCaptureForCard(cardName))
                    return;
            }
            if (_ownsConnection.exchange(false))
            {
                Logger::Info("%s: output digitally silent for 12s, releasing AAP OwnsConnection=0 (keeping Bluetooth + A2DP warm)",
                             device.GetName().c_str());
                NotifyPeersStreamingState(false);
                device.SendRawData(BuildOwnsConnectionPacket(false));
            }
            return;
        }

        if (_ownsConnection.load() || device.IsTakeoverInProgress())
        {
            CancelIdleOwnershipRelease();
            return;
        }

        // If no remote peer took audio ownership while we were silent and this host is still
        // routed to AirPods, restore OwnsConnection=1 immediately without debounce or A2DP renegotiation.
        if (_remoteAudioSourceType.load() == 0 && !_remotePeerStreaming.load())
        {
            if (auto audioClient = device.GetAudioClient())
            {
                const auto defaultSink = audioClient->GetDefaultSinkName();
                bool routedHere = defaultSink.has_value() && (*defaultSink == "spatialpods_virtual_71");
                if (!routedHere && defaultSink.has_value())
                {
                    const std::string cardName = audioClient->GetNameFromMac(device.GetAddress());
                    if (auto card = audioClient->GetCardInfoByName(cardName); card.has_value())
                    {
                        if (auto sink = audioClient->GetSinkInfoByName(*defaultSink);
                            sink.has_value() && sink->IsOnCard(*card))
                        {
                            routedHere = true;
                        }
                    }
                }
                if (routedHere && !(_env && _env->IsScreenLocked()))
                {
                    CancelIdleRelease();
                    CancelIdleOwnershipRelease();
                    SetOwnsConnection(true);
                    Logger::Info("%s: output audible again after silence release, restoring AAP OwnsConnection=1 immediately",
                                 device.GetName().c_str());
                    device.SendRawData(BuildOwnsConnectionPacket(true));
                    NotifyPeersStreamingState(true);
                    return;
                }
            }
        }

        TriggerStreamEvaluation(PEAK_AUDIBLE_SYNTHETIC_STREAM);
    }

    AapAutoSwitchCapability::AapAutoSwitchCapability(AapDevice& device)
        : AapCapability("autoSwitch", false, device)
    {
        isAvailable = true;
        const auto initialSettings = LoadSettings();
        this->device.SetAutoSwitchYieldEnabled(initialSettings.enabled);

        if (auto audioClient = this->device.GetAudioClient())
        {
            _streamStartedEventId = audioClient->GetPlaybackStreamStartedEvent().Subscribe(
                [this](size_t, uint32_t streamIndex)
                {
                    TriggerStreamEvaluation(streamIndex);
                });

            _playbackActiveEventId = audioClient->GetPlaybackActiveChangedEvent().Subscribe(
                [this](size_t, bool active)
                {
                    if (!active)
                    {
                        if (auto mc = this->device.GetMediaController(); mc && mc->IsAnyPlayerPlaying())
                            return;
                    }
                    NotifyPeersStreamingState(active);
                    if (active)
                    {
                        CancelIdleRelease();
                        CancelIdleOwnershipRelease();
                    }
                    else
                    {
                        ScheduleIdleOwnershipRelease(false);
                        ScheduleIdleReleaseIfNeeded();
                    }
                });

            _outputAudibleEventId = audioClient->GetOutputAudibleChangedEvent().Subscribe(
                [this](size_t, bool audible)
                {
                    OnOutputAudibleChanged(audible);
                });
        }

        if (auto mediaController = this->device.GetMediaController())
        {
            _mprisStartedEventId = mediaController->GetPlaybackStartedEvent().Subscribe(
                [this](size_t, bool)
                {
                    TriggerStreamEvaluation(MPRIS_SYNTHETIC_STREAM);
                });

            _mprisStoppedEventId = mediaController->GetPlaybackStoppedEvent().Subscribe(
                [this](size_t, bool)
                {
                    NotifyPeersStreamingState(false);
                    ScheduleIdleOwnershipRelease(true);
                });
        }

        _externalTakeoverEventId = this->device.GetExternalTakeoverEvent().Subscribe(
            [this](size_t, bool)
            {
                SetOwnsConnection(false);
                CancelIdleRelease();
                CancelIdleOwnershipRelease();
                {
                    std::lock_guard<std::mutex> lock(_mutex);
                    _stateMachine.OnExternalTakeover(AapAutoSwitchStateMachine::Clock::now());
                    ++_debounceGeneration;
                }

                const auto settings = LoadSettings();
                if (settings.enabled && settings.pauseOnExternalTakeover)
                {
                    Logger::Info("%s: pausing local media after external Apple takeover", this->device.GetName().c_str());
                    this->device.PauseMedia();
                }
            });

        _connectedEventId = this->device.GetConnectedPropertyChangedEvent().Subscribe(
            [this](size_t, bool connected)
            {
                if (connected)
                {
                    auto audioClient = this->device.GetAudioClient();
                    const bool localActive = (audioClient && audioClient->HasActivePlayback()) ||
                                             this->device.IsTakeoverInProgress();
                    SetOwnsConnection(localActive);
                    {
                        std::lock_guard<std::mutex> lock(_mutex);
                        _stateMachine.OnConnected();
                    }
                    if (LoadSettings().enabled)
                    {
                        if (audioClient)
                            audioClient->StartOutputPeakMonitor(audioClient->GetNameFromMac(this->device.GetAddress()));
                        if (_env)
                            _env->BroadcastPeerHello(LoadExtraPeersCsv());
                    }
                    ScheduleTipiFeatureFlags();
                    ScheduleIdleReleaseIfNeeded();
                }
                else
                {
                    ++_tipiInitGeneration;
                    _ownsConnection.store(false);
                    _remoteAudioSourceType.store(0);
                    _remotePeerStreaming.store(false);
                    if (auto audioClient = this->device.GetAudioClient())
                        audioClient->StopOutputPeakMonitor();
                    {
                        std::lock_guard<std::mutex> lock(_mutex);
                        _connectedPeers.clear();
                    }
                    CancelIdleRelease();
                    CancelIdleOwnershipRelease();
                }
            });

        _headTrackingEventId = this->device.GetHeadTrackingActiveChangedEvent().Subscribe(
            [this](size_t, bool active)
            {
                if (active)
                    CancelIdleRelease();
                else
                    ScheduleIdleReleaseIfNeeded();
            });

        AutoSwitchEnvironment::Callbacks envCallbacks{};
        envCallbacks.onScreenLockChanged = [this](bool locked) { OnScreenLockChanged(locked); };
        envCallbacks.onUserActivity = [this]() { TryPreWarmOnUserActivity(); };
        envCallbacks.onUndoRequested = [this]() { OnUndoTakeoverRequested(); };
        envCallbacks.onPeerDiscovered = [this](const std::string& fromMac, const std::string&) {
            if (fromMac.size() == 17)
            {
                std::lock_guard<std::mutex> lock(_mutex);
                _linuxPeers.insert(ToUpperMac(fromMac));
            }
        };
        envCallbacks.onPeerTakeover = [this](const std::string& fromMac, const std::string& host) {
            OnUdpPeerTakeover(fromMac, host);
        };
        _env = std::make_unique<AutoSwitchEnvironment>(
            this->device.GetAddress(),
            this->device.GetAdapterAddress(),
            std::move(envCallbacks));
        if (initialSettings.enabled)
            _env->BroadcastPeerHello(LoadExtraPeersCsv());

        StartSystemPowerWatcher();

        // If the AirPods were already connected when magicpodscore started, the
        // ConnectedPropertyChanged event will not fire; initialize TiPi flags and
        // release idle ownership immediately so Apple devices are not locked out.
        if (this->device.GetConnected())
        {
            auto audioClient = this->device.GetAudioClient();
            const bool localActive = (audioClient && audioClient->HasActivePlayback()) ||
                                     this->device.IsTakeoverInProgress();
            _ownsConnection.store(localActive);
            if (initialSettings.enabled && audioClient)
                audioClient->StartOutputPeakMonitor(audioClient->GetNameFromMac(this->device.GetAddress()));
            ScheduleTipiFeatureFlags();
            ScheduleIdleReleaseIfNeeded();
        }
    }

    AapAutoSwitchCapability::~AapAutoSwitchCapability()
    {
        ++_tipiInitGeneration;
        ++_ownershipIdleGeneration;
        ++_idleGeneration;
        _env.reset();
        if (_systemBus)
        {
            _systemBus->leaveEventLoop();
            _prepareForSleepSlot.reset();
            _prepareForShutdownSlot.reset();
            _systemBus.reset();
        }
        if (auto audioClient = device.GetAudioClient())
        {
            audioClient->StopOutputPeakMonitor();
            if (_streamStartedEventId != 0)
                audioClient->GetPlaybackStreamStartedEvent().Unsubscribe(_streamStartedEventId);
            if (_playbackActiveEventId != 0)
                audioClient->GetPlaybackActiveChangedEvent().Unsubscribe(_playbackActiveEventId);
            if (_outputAudibleEventId != 0)
                audioClient->GetOutputAudibleChangedEvent().Unsubscribe(_outputAudibleEventId);
        }
        if (auto mediaController = device.GetMediaController())
        {
            if (_mprisStartedEventId != 0)
                mediaController->GetPlaybackStartedEvent().Unsubscribe(_mprisStartedEventId);
            if (_mprisStoppedEventId != 0)
                mediaController->GetPlaybackStoppedEvent().Unsubscribe(_mprisStoppedEventId);
        }
    }

    void AapAutoSwitchCapability::SetFromJson(const nlohmann::json& json)
    {
        if (!json.contains(name))
            return;

        const auto& capability = json.at(name);
        if (!capability.contains("selected") || !capability["selected"].is_object())
        {
            Logger::Error("Error: AapAutoSwitchCapability::SetFromJson got no selected object");
            return;
        }

        const auto& selected = capability.at("selected");
        AapAutoSwitchSettings settings = LoadSettings();

        if (selected.contains("enabled"))
        {
            if (!selected["enabled"].is_boolean())
            {
                Logger::Error("Error: AapAutoSwitchCapability::SetFromJson enabled must be bool");
                return;
            }
            settings.enabled = selected["enabled"].get<bool>();
        }

        if (selected.contains("requireInEarBle"))
        {
            if (!selected["requireInEarBle"].is_boolean())
            {
                Logger::Error("Error: AapAutoSwitchCapability::SetFromJson requireInEarBle must be bool");
                return;
            }
            settings.requireInEarBle = selected["requireInEarBle"].get<bool>();
        }

        if (selected.contains("pauseOnExternalTakeover"))
        {
            if (!selected["pauseOnExternalTakeover"].is_boolean())
            {
                Logger::Error("Error: AapAutoSwitchCapability::SetFromJson pauseOnExternalTakeover must be bool");
                return;
            }
            settings.pauseOnExternalTakeover = selected["pauseOnExternalTakeover"].get<bool>();
        }

        if (selected.contains("releaseOnIdleSeconds"))
        {
            if (!selected["releaseOnIdleSeconds"].is_number_integer())
            {
                Logger::Error("Error: AapAutoSwitchCapability::SetFromJson releaseOnIdleSeconds must be int");
                return;
            }
            const int64_t val = selected["releaseOnIdleSeconds"].get<int64_t>();
            if (val < 0 || val > 3600)
            {
                Logger::Error("Error: AapAutoSwitchCapability::SetFromJson releaseOnIdleSeconds out of range");
                return;
            }
            settings.releaseOnIdleSeconds = static_cast<int>(val);
        }

        SaveSettings(settings);
        if (settings.enabled)
        {
            ScheduleTipiFeatureFlags();
            if (_env)
                _env->BroadcastPeerHello(LoadExtraPeersCsv());
            if (device.GetConnected())
            {
                if (auto audioClient = device.GetAudioClient())
                    audioClient->StartOutputPeakMonitor(audioClient->GetNameFromMac(device.GetAddress()));
            }
        }
        else if (auto audioClient = device.GetAudioClient())
        {
            audioClient->StopOutputPeakMonitor();
        }
        if (settings.enabled && settings.releaseOnIdleSeconds > 0)
            ScheduleIdleReleaseIfNeeded();
        else
            CancelIdleRelease();

        _onChanged.FireEvent(*this);
        Logger::Info("%s: autoSwitch updated (enabled=%s, requireInEarBle=%s, pauseOnExternalTakeover=%s, releaseOnIdleSeconds=%d)",
                     device.GetName().c_str(),
                     settings.enabled ? "true" : "false",
                     settings.requireInEarBle ? "true" : "false",
                     settings.pauseOnExternalTakeover ? "true" : "false",
                     settings.releaseOnIdleSeconds);
    }
}
