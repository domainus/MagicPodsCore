// MagicPodsCore: https://github.com/steam3d/MagicPodsCore
// Copyright: 2020-2026 Aleksandr Maslov <https://magicpods.app> & Andrei Litvintsev <a.a.litvintsev@gmail.com>
// License: GPL-3.0

#pragma once

#include "pulseaudio/PulseAudioClient.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace MagicPodsCore
{
    enum class StreamIntent
    {
        Low,
        Normal,
        High,
    };

    struct TakeoverPolicyContext
    {
        StreamIntent intent{StreamIntent::Normal};
        bool isConnected{false};
        bool isMprisPlay{false};
        bool hasFocusTracking{false};
        bool isFocusedWindow{false};
        bool isSteamGame{false};
        bool isLocalCall{false};
        bool screenLocked{false};
        std::optional<uint32_t> idleSeconds{};
        std::optional<uint32_t> remoteIdleSeconds{};
        bool remoteConnected{false};
        bool remoteMediaActive{false};
        bool remoteCallActive{false};
        bool inCaseFresh{false};
    };

    struct TakeoverPolicyDecision
    {
        bool allowed{false};
        int localScore{0};
        int remoteScore{0};
        std::chrono::milliseconds requiredDebounce{250};
        const char* reason{""};
    };

    struct PeerSyncPacket
    {
        std::string op{};
        std::string airpodsMac{};
        std::string fromMac{};
        std::string host{};
    };

    class AutoSwitchPolicy
    {
    public:
        static constexpr uint32_t AWAY_IDLE_SECONDS = 45;
        static constexpr uint32_t ACTIVE_INPUT_MAX_IDLE_SECONDS = 15;

        static constexpr int SCORE_REMOTE_CALL = 100;
        static constexpr int SCORE_REMOTE_MEDIA = 70;
        static constexpr int SCORE_REMOTE_IDLE = 20;
        static constexpr int SCORE_REMOTE_DEEP_IDLE = 10;
        static constexpr uint32_t REMOTE_DEEP_IDLE_SECONDS = 60;

        static constexpr int SCORE_LOCAL_HIGH = 85;
        static constexpr int SCORE_LOCAL_FOCUSED = 75;
        static constexpr int SCORE_LOCAL_UNFOCUSED = 35;

        static constexpr std::chrono::milliseconds FAST_DEBOUNCE{250};
        static constexpr std::chrono::milliseconds FOCUSED_OVER_MEDIA_DEBOUNCE{800};
        static constexpr std::chrono::milliseconds REMOTE_MEDIA_NORMAL_DEBOUNCE{900};
        static constexpr std::chrono::milliseconds LOW_INTENT_DEBOUNCE{1200};
        static constexpr std::chrono::milliseconds UNFOCUSED_DEBOUNCE{1500};

        static StreamIntent ClassifyStreamIntent(const SinkInputInfo& info);
        static bool IsLocalCallStream(const SinkInputInfo& info);
        static bool IsRemoteVoipApp(const std::string& printableTiPiText);
        static std::optional<uint32_t> ParseTipiPeerIdleSeconds(const std::string& printableTiPiText);
        static const char* StreamIntentToString(StreamIntent intent);
        static TakeoverPolicyDecision Evaluate(const TakeoverPolicyContext& ctx);

        static std::string SerializePeerSyncPacket(const PeerSyncPacket& pkt);
        static std::optional<PeerSyncPacket> ParsePeerSyncPacket(const std::string& raw);
    };
}
