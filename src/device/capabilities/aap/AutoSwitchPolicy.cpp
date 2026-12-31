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

    bool AutoSwitchPolicy::IsLocalCallStream(const SinkInputInfo& info)
    {
        const std::string role = ToLowerCopy(info.mediaRole);
        return EqualsAny(role, {"phone", "communication"});
    }

    bool AutoSwitchPolicy::IsRemoteVoipApp(const std::string& printableTiPiText)
    {
        const std::string lower = ToLowerCopy(printableTiPiText);
        // Note: otherDeviceAudioCategory=1 is macOS/iOS normal playback category (e.g. browsers/media),
        // NOT exclusively calls/VoIP, so match actual call/VoIP bundle identifiers only.
        return ContainsAny(lower, {
            "microsoft.teams", "us.zoom.", "facetime", "callservicesd",
            "incallservice", "webex", "google.meet", "com.skype", "huddle", "ringcentral"
        });
    }

    std::optional<uint32_t> AutoSwitchPolicy::ParseTipiPeerIdleSeconds(const std::string& printableTiPiText)
    {
        const std::size_t pos = printableTiPiText.find("idleTime");
        if (pos == std::string::npos)
            return std::nullopt;
        std::size_t i = pos + 8;
        while (i < printableTiPiText.size() && !std::isdigit(static_cast<unsigned char>(printableTiPiText[i])))
        {
            // Stop scanning if we hit the next alphabetic key name before finding digits.
            if (std::isalpha(static_cast<unsigned char>(printableTiPiText[i])))
                return std::nullopt;
            ++i;
        }
        if (i >= printableTiPiText.size())
            return std::nullopt;
        uint64_t value = 0;
        while (i < printableTiPiText.size() && std::isdigit(static_cast<unsigned char>(printableTiPiText[i])))
        {
            value = value * 10 + static_cast<uint64_t>(printableTiPiText[i] - '0');
            if (value > 86400)
                return 86400u;
            ++i;
        }
        return static_cast<uint32_t>(value);
    }

    StreamIntent AutoSwitchPolicy::ClassifyStreamIntent(const SinkInputInfo& info)
    {
        const std::string role = ToLowerCopy(info.mediaRole);
        if (EqualsAny(role, {"game", "video", "music", "phone", "communication"}))
            return StreamIntent::High;

        const std::string bin = BasenameLower(info.processBinary);
        const std::string app = ToLowerCopy(info.applicationName);

        // Explicit high-intent binaries: games, emulators, media players, DAWs.
        // Discord/Vesktop/chat apps emit frequent short notification pings under media=Playback,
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
            return {false, 0, SCORE_REMOTE_CALL, std::chrono::milliseconds{0}, "screen locked"};

        if (!ctx.isConnected && ctx.inCaseFresh)
            return {false, 0, SCORE_REMOTE_CALL, std::chrono::milliseconds{0}, "in charging case"};

        if (ctx.idleSeconds.has_value() && *ctx.idleSeconds >= AWAY_IDLE_SECONDS)
            return {false, 0, SCORE_REMOTE_CALL, std::chrono::milliseconds{0}, "user away"};

        int remoteScore = 0;
        if (ctx.remoteCallActive)
            remoteScore = SCORE_REMOTE_CALL;
        else if (ctx.remoteMediaActive)
            remoteScore = SCORE_REMOTE_MEDIA;
        else if (ctx.remoteConnected)
        {
            remoteScore = (ctx.remoteIdleSeconds.has_value() && *ctx.remoteIdleSeconds >= REMOTE_DEEP_IDLE_SECONDS)
                              ? SCORE_REMOTE_DEEP_IDLE
                              : SCORE_REMOTE_IDLE;
        }

        const bool userActive = !ctx.idleSeconds.has_value() ||
                                (*ctx.idleSeconds < ACTIVE_INPUT_MAX_IDLE_SECONDS);

        int localScore = 0;
        std::chrono::milliseconds debounce = FAST_DEBOUNCE;
        const char* reason = "blocked";

        if (ctx.isMprisPlay)
        {
            if (userActive)
            {
                localScore = SCORE_LOCAL_HIGH;
                debounce = FAST_DEBOUNCE;
                reason = "explicit MPRIS play";
            }
            else
            {
                localScore = SCORE_LOCAL_UNFOCUSED;
                debounce = REMOTE_MEDIA_NORMAL_DEBOUNCE;
                reason = "MPRIS play while idle";
            }
        }
        else if (ctx.isLocalCall)
        {
            localScore = userActive ? SCORE_LOCAL_HIGH : SCORE_LOCAL_UNFOCUSED;
            debounce = userActive ? FAST_DEBOUNCE : REMOTE_MEDIA_NORMAL_DEBOUNCE;
            reason = userActive ? "local call/voice" : "local call while idle";
        }
        else if (ctx.isSteamGame)
        {
            if (ctx.hasFocusTracking && !ctx.isFocusedWindow)
            {
                localScore = (ctx.isConnected && userActive) ? SCORE_LOCAL_UNFOCUSED : 0;
                debounce = LOW_INTENT_DEBOUNCE;
                reason = "unfocused game";
            }
            else if (userActive)
            {
                localScore = SCORE_LOCAL_HIGH;
                debounce = FAST_DEBOUNCE;
                reason = "active Steam game";
            }
            else
            {
                localScore = SCORE_LOCAL_UNFOCUSED;
                debounce = LOW_INTENT_DEBOUNCE;
                reason = "Steam game while idle";
            }
        }
        else if (ctx.intent == StreamIntent::Low)
        {
            if (ctx.isConnected && userActive && (!ctx.hasFocusTracking || ctx.isFocusedWindow))
            {
                localScore = SCORE_LOCAL_UNFOCUSED;
                debounce = LOW_INTENT_DEBOUNCE;
                reason = "focused low-intent sustained";
            }
            else
            {
                localScore = 0;
                debounce = std::chrono::milliseconds{0};
                reason = "low-intent background ping";
            }
        }
        else if (ctx.hasFocusTracking)
        {
            if (ctx.isFocusedWindow)
            {
                if (userActive)
                {
                    localScore = (ctx.intent == StreamIntent::High) ? SCORE_LOCAL_HIGH : SCORE_LOCAL_FOCUSED;
                    debounce = (ctx.intent == StreamIntent::High || remoteScore < SCORE_REMOTE_MEDIA)
                                   ? FAST_DEBOUNCE
                                   : FOCUSED_OVER_MEDIA_DEBOUNCE;
                    reason = (ctx.intent == StreamIntent::High) ? "focused high-intent media" : "focused foreground audio";
                }
                else
                {
                    localScore = ctx.isConnected ? SCORE_LOCAL_UNFOCUSED : 0;
                    debounce = LOW_INTENT_DEBOUNCE;
                    reason = "focused audio while idle";
                }
            }
            else
            {
                // Unfocused desktop apps NEVER cold-steal AirPods from another device;
                // when already warm-connected they can only take over if remote is idle.
                if (ctx.isConnected && userActive)
                {
                    localScore = SCORE_LOCAL_UNFOCUSED;
                    debounce = UNFOCUSED_DEBOUNCE;
                    reason = "unfocused audio while remote idle";
                }
                else
                {
                    localScore = 0;
                    debounce = std::chrono::milliseconds{0};
                    reason = "unfocused background window";
                }
            }
        }
        else
        {
            // No desktop focus tracking (e.g. SteamOS Game Mode or non-KWin Linux)
            if (ctx.intent == StreamIntent::High && userActive)
            {
                localScore = SCORE_LOCAL_HIGH;
                debounce = FAST_DEBOUNCE;
                reason = "high-intent media";
            }
            else if (ctx.intent == StreamIntent::Normal && userActive)
            {
                localScore = SCORE_LOCAL_FOCUSED;
                debounce = (remoteScore >= SCORE_REMOTE_MEDIA) ? REMOTE_MEDIA_NORMAL_DEBOUNCE : FAST_DEBOUNCE;
                reason = (remoteScore >= SCORE_REMOTE_MEDIA) ? "normal stream over remote media" : "normal stream";
            }
            else
            {
                localScore = 0;
                debounce = std::chrono::milliseconds{0};
                reason = "idle or low-confidence stream";
            }
        }

        const bool allowed = (localScore > remoteScore);
        if (!allowed && ctx.remoteCallActive)
            reason = "remote call/VoIP latch active";
        else if (!allowed && remoteScore >= SCORE_REMOTE_MEDIA && localScore > 0)
            reason = "remote media outscores local stream";

        return {allowed, localScore, remoteScore, debounce, reason};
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
