// MagicPodsCore: https://github.com/steam3d/MagicPodsCore
// Copyright: 2020-2026 Aleksandr Maslov <https://magicpods.app> & Andrei Litvintsev <a.a.litvintsev@gmail.com>
// License: GPL-3.0

#pragma once

#include "AutoSwitchPolicy.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <sdbus-c++/sdbus-c++.h>

namespace MagicPodsCore
{
    // Desktop & LAN environment integration for AapAutoSwitchCapability:
    //  - org.freedesktop.ScreenSaver lock state & idle time (gracefully degrades on SteamOS Game Mode)
    //  - org.freedesktop.Notifications "Moved to <host>" toast with 1-click "Switch Back" undo
    //  - Lightweight UDP peer handoff on port 20219 for sub-millisecond Linux <-> Linux slot release
    class AutoSwitchEnvironment
    {
    public:
        static constexpr uint16_t PEER_SYNC_PORT = 20219;

        struct Callbacks
        {
            std::function<void(bool locked)> onScreenLockChanged{};
            std::function<void()> onUserActivity{};
            std::function<void()> onUndoRequested{};
            std::function<void(const std::string& fromMac, const std::string& host)> onPeerDiscovered{};
            std::function<void(const std::string& fromMac, const std::string& host)> onPeerTakeover{};
        };

        AutoSwitchEnvironment(std::string airpodsMac, std::string selfAdapterMac, Callbacks callbacks);
        ~AutoSwitchEnvironment();

        AutoSwitchEnvironment(const AutoSwitchEnvironment&) = delete;
        AutoSwitchEnvironment& operator=(const AutoSwitchEnvironment&) = delete;

        bool IsScreenLocked() const { return _screenLocked.load(); }
        std::optional<uint32_t> GetSessionIdleSeconds();
        bool HasFocusTracking() const { return _kwinFocusActive.load(); }
        bool IsSteamOsGameMode() const { return _steamOsGameMode; }
        bool IsStreamInFocusedWindow(const SinkInputInfo& info) const;
        static bool IsSteamGameProcess(int pid);

        void ShowSwitchedNotification(const std::string& deviceName);
        void BroadcastPeerHello(const std::string& extraPeersCsv = {});
        void BroadcastPeerTakeover(const std::string& extraPeersCsv = {});

        static std::string GetLocalHostName();

    private:
        std::string _airpodsMac{};
        std::string _selfAdapterMac{};
        std::string _hostName{};
        Callbacks _callbacks{};

        std::atomic<bool> _screenLocked{false};
        std::atomic<uint32_t> _lastNotificationId{0};
        std::atomic<bool> _screenSaverAvailable{true};
        std::atomic<bool> _screenSaverIdleSupported{true};
        std::atomic<bool> _notificationsAvailable{true};
        std::atomic<bool> _kwinFocusActive{false};
        bool _steamOsGameMode{false};
        std::string _kwinScriptPath{};
        mutable std::mutex _focusMutex{};
        int _focusedPid{0};
        std::string _focusedClass{};
        std::string _focusedName{};

        // Zero-dependency Wayland ext_idle_notifier_v1 watcher (works on KDE Plasma 6 / GNOME / wlroots Wayland)
        std::atomic<bool> _waylandStop{false};
        std::atomic<bool> _waylandIdleReady{false};
        std::thread _waylandThread{};
        mutable std::mutex _waylandIdleMutex{};
        bool _waylandIsIdle{false};
        std::chrono::steady_clock::time_point _waylandIdleSince{};

        // Dedicated session bus for async signal watching (ActiveChanged + ActionInvoked + KWin Focus)
        std::unique_ptr<sdbus::IConnection> _watchBus{};
        std::unique_ptr<sdbus::IObject> _focusObject{};
        sdbus::Slot _screenSaverSlot{};
        sdbus::Slot _notificationActionSlot{};

        // Separate session bus guarded by mutex for synchronous calls (GetActive, GetSessionIdleTime, Notify)
        std::mutex _callBusMutex{};
        std::unique_ptr<sdbus::IConnection> _callBus{};

        // UDP peer sync
        std::atomic<bool> _udpStop{false};
        int _udpSock{-1};
        std::thread _udpThread{};
        mutable std::mutex _peersMutex{};
        std::set<std::string> _knownPeerIps{};
        std::map<std::string, std::chrono::steady_clock::time_point> _recentTakeovers{};

        bool EnsureCallBusLocked();
        void StartSessionWatchers();
        void StartKwinFocusWatcher();
        void StopKwinFocusWatcher();
        void StartWaylandIdleWatcher();
        void StopWaylandIdleWatcher();
        void WaylandIdleLoop();
        void StartUdpPeerSync();
        void StopUdpPeerSync();
        void UdpReceiveLoop();
        void SendUdpPacket(const std::string& payload, const std::string& extraPeersCsv);
        void SendUdpUnicast(const std::string& payload, const std::string& targetIp);
        std::vector<std::string> CollectBroadcastTargets() const;
    };
}
