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
        bool screenLocked{false};
        std::optional<uint32_t> idleSeconds{};
        bool remoteMediaActive{false};
        bool remoteCallActive{false};
        bool inCaseFresh{false};
    };

    struct TakeoverPolicyDecision
    {
        bool allowed{false};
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
        static constexpr uint32_t REMOTE_MEDIA_ACTIVE_USER_MAX_IDLE_SECONDS = 15;
        static constexpr uint32_t LOW_INTENT_ACTIVE_USER_MAX_IDLE_SECONDS = 20;

        static constexpr std::chrono::milliseconds FAST_DEBOUNCE{250};
        static constexpr std::chrono::milliseconds REMOTE_MEDIA_NORMAL_DEBOUNCE{900};
        static constexpr std::chrono::milliseconds LOW_INTENT_DEBOUNCE{1200};

        static StreamIntent ClassifyStreamIntent(const SinkInputInfo& info);
        static const char* StreamIntentToString(StreamIntent intent);
        static TakeoverPolicyDecision Evaluate(const TakeoverPolicyContext& ctx);

        static std::string SerializePeerSyncPacket(const PeerSyncPacket& pkt);
        static std::optional<PeerSyncPacket> ParsePeerSyncPacket(const std::string& raw);
    };
}
