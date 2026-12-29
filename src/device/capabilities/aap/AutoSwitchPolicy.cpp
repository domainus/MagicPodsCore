// MagicPodsCore: https://github.com/steam3d/MagicPodsCore
// Copyright: 2020-2026 Aleksandr Maslov <https://magicpods.app> & Andrei Litvintsev <a.a.litvintsev@gmail.com>
// License: GPL-3.0

#include "AutoSwitchPolicy.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <string_view>

namespace MagicPodsCore
{
    namespace
    {
        std::string ToLowerCopy(std::string value)
        {
            std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return value;
        }

        std::string BasenameLower(const std::string& pathOrName)
        {
            const size_t slash = pathOrName.find_last_of("/\\");
            std::string base = (slash == std::string::npos) ? pathOrName : pathOrName.substr(slash + 1);
            return ToLowerCopy(std::move(base));
        }

        bool ContainsAny(std::string_view haystack, std::initializer_list<std::string_view> needles)
        {
            for (const auto needle : needles)
            {
                if (haystack.find(needle) != std::string_view::npos)
                    return true;
            }
            return false;
        }

        bool EqualsAny(std::string_view value, std::initializer_list<std::string_view> candidates)
        {
            for (const auto candidate : candidates)
            {
                if (value == candidate)
                    return true;
            }
            return false;
        }

        std::string NormalizeMac(std::string mac)
        {
            std::transform(mac.begin(), mac.end(), mac.begin(), [](unsigned char c) {
                return static_cast<char>(std::toupper(c));
            });
            return mac;
        }
    }

    StreamIntent AutoSwitchPolicy::ClassifyStreamIntent(const SinkInputInfo& info)
    {
        const std::string role = ToLowerCopy(info.mediaRole);
        if (EqualsAny(role, {"game", "video", "music", "phone", "communication"}))
            return StreamIntent::High;

        const std::string bin = BasenameLower(info.processBinary);
        const std::string app = ToLowerCopy(info.applicationName);

        // Explicit high-intent binaries: games, emulators, media players, DAWs.
        // Note: Discord/Vesktop/chat apps emit frequent short notification pings under media=Playback,
        // so they are classified Low unless they set media.role=phone|communication (handled above).
        if (EqualsAny(bin, {
                "wine", "wine64", "wine-preloader", "wine64-preloader", "wineserver", "proton",
                "gamescope", "retroarch", "dolphin-emu", "pcsx2", "pcsx2-qt", "rpcs3", "ryujinx",
                "yuzu", "cemu", "snes9x", "mgba", "citra", "duckstation", "ppsspp", "xemu", "shadps4",
                "mpv", "vlc", "celluloid", "haruna", "spotify", "elisa", "rhythmbox", "clementine",
                "strawberry", "amberol", "kodi", "plex", "plexamp", "jellyfinmediaplayer",
                "reaper", "ardour", "audacity", "obs"}))
        {
            return StreamIntent::High;
        }

        if (ContainsAny(app, {"spotify", "mpv", "vlc", "wine", "proton", "kodi", "plex"}))
            return StreamIntent::High;

        // Low-intent desktop/Electron/chat/IDE/terminal apps that frequently emit brief pings or UI sounds.
        if (EqualsAny(bin, {
                "t3code", "t3-code", "electron", "code", "code-insiders", "codium", "cursor", "zed",
                "discord", "vesktop", "vesktop.bin", "armcord", "slack", "telegram-desktop",
                "signal-desktop", "element-desktop", "thunderbird",
                "konsole", "kitty", "alacritty", "ghostty", "wezterm-gui", "foot",
                "gnome-terminal-server", "plasmashell", "kwin_wayland", "ksmserver", "kded6"}))
        {
            return StreamIntent::Low;
        }

        if (ContainsAny(app, {
                "t3 code", "t3code", "vscode", "visual studio code", "discord", "vesktop", "armcord",
                "slack", "telegram", "signal", "element", "thunderbird"}))
        {
            return StreamIntent::Low;
        }

        return StreamIntent::Normal;
    }

    const char* AutoSwitchPolicy::StreamIntentToString(StreamIntent intent)
    {
        switch (intent)
        {
        case StreamIntent::High:
            return "high";
        case StreamIntent::Normal:
            return "normal";
        case StreamIntent::Low:
            return "low";
        }
        return "normal";
    }

    TakeoverPolicyDecision AutoSwitchPolicy::Evaluate(const TakeoverPolicyContext& ctx)
    {
        if (ctx.screenLocked)
            return {false, std::chrono::milliseconds{0}, "screen locked"};

        if (ctx.remoteCallActive)
            return {false, std::chrono::milliseconds{0}, "remote call active"};

        if (!ctx.isConnected && ctx.inCaseFresh)
            return {false, std::chrono::milliseconds{0}, "in charging case"};

        if (ctx.idleSeconds.has_value() && *ctx.idleSeconds >= AWAY_IDLE_SECONDS)
            return {false, std::chrono::milliseconds{0}, "user away"};

        if (ctx.intent == StreamIntent::Low)
        {
            if (!ctx.isConnected)
                return {false, std::chrono::milliseconds{0}, "low-intent blocked for cold takeover"};
            if (ctx.remoteMediaActive)
                return {false, std::chrono::milliseconds{0}, "low-intent blocked during remote media"};
            if (ctx.idleSeconds.has_value() && *ctx.idleSeconds >= LOW_INTENT_ACTIVE_USER_MAX_IDLE_SECONDS)
                return {false, std::chrono::milliseconds{0}, "low-intent blocked while user idle"};
            return {true, LOW_INTENT_DEBOUNCE, "low-intent sustained"};
        }

        if (ctx.intent == StreamIntent::Normal)
        {
            if (ctx.remoteMediaActive)
            {
                if (ctx.idleSeconds.has_value() && *ctx.idleSeconds >= REMOTE_MEDIA_ACTIVE_USER_MAX_IDLE_SECONDS)
                    return {false, std::chrono::milliseconds{0}, "normal stream blocked while idle during remote media"};
                return {true, REMOTE_MEDIA_NORMAL_DEBOUNCE, "normal stream over remote media"};
            }
            return {true, FAST_DEBOUNCE, "normal stream"};
        }

        return {true, FAST_DEBOUNCE, "high-intent stream"};
    }

    std::string AutoSwitchPolicy::SerializePeerSyncPacket(const PeerSyncPacket& pkt)
    {
        nlohmann::json j = {
            {"v", 1},
            {"op", pkt.op},
            {"airpods", NormalizeMac(pkt.airpodsMac)},
            {"from", NormalizeMac(pkt.fromMac)},
            {"host", pkt.host},
        };
        return j.dump();
    }

    std::optional<PeerSyncPacket> AutoSwitchPolicy::ParsePeerSyncPacket(const std::string& raw)
    {
        try
        {
            const auto j = nlohmann::json::parse(raw);
            if (!j.is_object())
                return std::nullopt;
            if (!j.contains("v") || !j["v"].is_number_integer() || j["v"].get<int>() != 1)
                return std::nullopt;
            if (!j.contains("op") || !j["op"].is_string())
                return std::nullopt;
            if (!j.contains("airpods") || !j["airpods"].is_string())
                return std::nullopt;
            if (!j.contains("from") || !j["from"].is_string())
                return std::nullopt;

            PeerSyncPacket pkt{};
            pkt.op = j["op"].get<std::string>();
            pkt.airpodsMac = NormalizeMac(j["airpods"].get<std::string>());
            pkt.fromMac = NormalizeMac(j["from"].get<std::string>());
            if (j.contains("host") && j["host"].is_string())
                pkt.host = j["host"].get<std::string>();
            if (pkt.airpodsMac.size() != 17 || pkt.fromMac.size() != 17)
                return std::nullopt;
            return pkt;
        }
        catch (const std::exception&)
        {
            return std::nullopt;
        }
    }
}
