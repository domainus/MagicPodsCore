// MagicPodsCore: https://github.com/steam3d/MagicPodsCore
// Copyright: 2020-2026 Aleksandr Maslov <https://magicpods.app> & Andrei Litvintsev <a.a.litvintsev@gmail.com>
// License: GPL-3.0

#pragma once

#include "Event.h"

#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <sdbus-c++/sdbus-c++.h>

namespace MagicPodsCore
{
    class MediaController
    {
    private:
        std::unique_ptr<sdbus::IConnection> _sessionBus{};
        std::unique_ptr<sdbus::IProxy> _dbusProxy{};
        std::unique_ptr<sdbus::IConnection> _watchBus{};
        sdbus::Slot _mprisMatchSlot{};
        std::vector<std::string> _pausedPlayers{};
        std::mutex _mutex{};
        Event<bool> _onPlaybackStartedEvent{};
        Event<bool> _onPlaybackStoppedEvent{};

        bool Connect();
        void StartMprisWatcher();
        std::vector<std::string> GetPlayerNames();
        bool WasPaused(const std::string& playerName) const;

    public:
        MediaController();
        ~MediaController();

        void Pause();
        void Play();
        bool IsAnyPlayerPlaying();

        Event<bool>& GetPlaybackStartedEvent() { return _onPlaybackStartedEvent; }
        Event<bool>& GetPlaybackStoppedEvent() { return _onPlaybackStoppedEvent; }
    };
}
