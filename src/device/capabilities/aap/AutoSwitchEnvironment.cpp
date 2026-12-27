// MagicPodsCore: https://github.com/steam3d/MagicPodsCore
// Copyright: 2020-2026 Aleksandr Maslov <https://magicpods.app> & Andrei Litvintsev <a.a.litvintsev@gmail.com>
// License: GPL-3.0

#include "AutoSwitchEnvironment.h"
#include "Logger.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <sstream>

namespace MagicPodsCore
{
    namespace
    {
        constexpr auto SCREENSAVER_SERVICE = "org.freedesktop.ScreenSaver";
        constexpr auto SCREENSAVER_PATH = "/ScreenSaver";
        constexpr auto SCREENSAVER_INTERFACE = "org.freedesktop.ScreenSaver";

        constexpr auto NOTIFICATIONS_SERVICE = "org.freedesktop.Notifications";
        constexpr auto NOTIFICATIONS_PATH = "/org/freedesktop/Notifications";
        constexpr auto NOTIFICATIONS_INTERFACE = "org.freedesktop.Notifications";

        std::string ToUpperMac(std::string mac)
        {
            std::transform(mac.begin(), mac.end(), mac.begin(), [](unsigned char c) {
                return static_cast<char>(std::toupper(c));
            });
            return mac;
        }

        std::string Trim(std::string s)
        {
            auto notSpace = [](unsigned char c) { return !std::isspace(c); };
            s.erase(s.begin(), std::find_if(s.begin(), s.end(), notSpace));
            s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
            return s;
        }
    }

    std::string AutoSwitchEnvironment::GetLocalHostName()
    {
        char buf[256]{};
        if (::gethostname(buf, sizeof(buf) - 1) != 0 || buf[0] == '\0')
            return "Linux";
        buf[sizeof(buf) - 1] = '\0';
        std::string host{buf};
        const size_t dot = host.find('.');
        if (dot != std::string::npos && dot > 0)
            host.resize(dot);
        return host;
    }

    AutoSwitchEnvironment::AutoSwitchEnvironment(
        std::string airpodsMac,
        std::string selfAdapterMac,
        Callbacks callbacks)
        : _airpodsMac(ToUpperMac(std::move(airpodsMac))),
          _selfAdapterMac(ToUpperMac(std::move(selfAdapterMac))),
          _hostName(GetLocalHostName()),
          _callbacks(std::move(callbacks))
    {
        StartSessionWatchers();
        StartUdpPeerSync();
    }

    AutoSwitchEnvironment::~AutoSwitchEnvironment()
    {
        StopUdpPeerSync();
        if (_watchBus)
        {
            _watchBus->leaveEventLoop();
            _screenSaverSlot.reset();
            _notificationActionSlot.reset();
            _watchBus.reset();
        }
        std::lock_guard<std::mutex> lock(_callBusMutex);
        _callBus.reset();
    }

    bool AutoSwitchEnvironment::EnsureCallBusLocked()
    {
        if (_callBus)
            return true;
        try
        {
            _callBus = sdbus::createSessionBusConnection();
            return true;
        }
        catch (const sdbus::Error&)
        {
            _callBus.reset();
            return false;
        }
    }

    void AutoSwitchEnvironment::StartSessionWatchers()
    {
        // Query initial ScreenSaver active state silently.
        {
            std::lock_guard<std::mutex> lock(_callBusMutex);
            if (EnsureCallBusLocked())
            {
                try
                {
                    auto proxy = sdbus::createProxy(*_callBus, SCREENSAVER_SERVICE, SCREENSAVER_PATH);
                    bool active = false;
                    proxy->callMethod("GetActive")
                        .onInterface(SCREENSAVER_INTERFACE)
                        .storeResultsTo(active);
                    _screenLocked.store(active);
                    Logger::Info("AutoSwitch: ScreenSaver watcher ready (locked=%s)", active ? "true" : "false");
                }
                catch (const sdbus::Error&)
                {
                    _screenSaverAvailable.store(false);
                    Logger::Debug("AutoSwitch: org.freedesktop.ScreenSaver unavailable (running without lock/idle guard)");
                }
            }
        }

        try
        {
            _watchBus = sdbus::createSessionBusConnection();
            _screenSaverSlot = _watchBus->addMatch(
                "type='signal',interface='org.freedesktop.ScreenSaver',member='ActiveChanged',path='/ScreenSaver'",
                [this](sdbus::Message& msg)
                {
                    try
                    {
                        bool locked = false;
                        msg >> locked;
                        _screenSaverAvailable.store(true);
                        const bool prev = _screenLocked.exchange(locked);
                        if (prev != locked && _callbacks.onScreenLockChanged)
                            _callbacks.onScreenLockChanged(locked);
                    }
                    catch (const sdbus::Error&)
                    {
                    }
                });

            _notificationActionSlot = _watchBus->addMatch(
                "type='signal',interface='org.freedesktop.Notifications',member='ActionInvoked',path='/org/freedesktop/Notifications'",
                [this](sdbus::Message& msg)
                {
                    try
                    {
                        uint32_t id = 0;
                        std::string action;
                        msg >> id >> action;
                        if (id != 0 && id == _lastNotificationId.load() && action == "undo")
                        {
                            _lastNotificationId.store(0);
                            if (_callbacks.onUndoRequested)
                                _callbacks.onUndoRequested();
                        }
                    }
                    catch (const sdbus::Error&)
                    {
                    }
                });

            _watchBus->enterEventLoopAsync();
        }
        catch (const sdbus::Error& e)
        {
            Logger::Debug("AutoSwitch: session bus watchers unavailable: %s", e.getMessage().c_str());
            _screenSaverSlot.reset();
            _notificationActionSlot.reset();
            _watchBus.reset();
        }
    }

    std::optional<uint32_t> AutoSwitchEnvironment::GetSessionIdleSeconds()
    {
        if (!_screenSaverAvailable.load())
            return std::nullopt;

        std::lock_guard<std::mutex> lock(_callBusMutex);
        if (!EnsureCallBusLocked())
            return std::nullopt;

        try
        {
            auto proxy = sdbus::createProxy(*_callBus, SCREENSAVER_SERVICE, SCREENSAVER_PATH);
            uint32_t idleMs = 0;
            proxy->callMethod("GetSessionIdleTime")
                .onInterface(SCREENSAVER_INTERFACE)
                .storeResultsTo(idleMs);
            return idleMs / 1000u;
        }
        catch (const sdbus::Error&)
        {
            return std::nullopt;
        }
    }

    void AutoSwitchEnvironment::ShowSwitchedNotification(const std::string& deviceName)
    {
        if (!_notificationsAvailable.load())
            return;

        std::lock_guard<std::mutex> lock(_callBusMutex);
        if (!EnsureCallBusLocked())
            return;

        try
        {
            auto proxy = sdbus::createProxy(*_callBus, NOTIFICATIONS_SERVICE, NOTIFICATIONS_PATH);
            const std::string appName = "MagicPods";
            const uint32_t replacesId = _lastNotificationId.load();
            const std::string appIcon = "audio-headphones";
            const std::string summary = deviceName.empty() ? std::string("AirPods") : deviceName;
            const std::string body = "Audio moved to " + _hostName;
            const std::vector<std::string> actions = {"undo", "Switch Back"};
            const std::map<std::string, sdbus::Variant> hints = {
                {"transient", sdbus::Variant(true)},
                {"urgency", sdbus::Variant(static_cast<uint8_t>(0))},
            };
            const int32_t expireTimeoutMs = 5000;

            uint32_t notifId = 0;
            proxy->callMethod("Notify")
                .onInterface(NOTIFICATIONS_INTERFACE)
                .withArguments(appName, replacesId, appIcon, summary, body, actions, hints, expireTimeoutMs)
                .storeResultsTo(notifId);
            if (notifId != 0)
                _lastNotificationId.store(notifId);
        }
        catch (const sdbus::Error& e)
        {
            // Silently disable notifications on headless/Game Mode sessions where no daemon runs.
            _notificationsAvailable.store(false);
            Logger::Debug("AutoSwitch: org.freedesktop.Notifications unavailable: %s", e.getMessage().c_str());
        }
    }

    void AutoSwitchEnvironment::StartUdpPeerSync()
    {
        const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (fd < 0)
        {
            Logger::Debug("AutoSwitch: UDP peer sync socket creation failed");
            return;
        }

        int enable = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &enable, sizeof(enable));
#ifdef SO_REUSEPORT
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &enable, sizeof(enable));
#endif
        ::setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &enable, sizeof(enable));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(PEER_SYNC_PORT);

        if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) < 0)
        {
            Logger::Debug("AutoSwitch: UDP peer sync bind on port %u failed", static_cast<unsigned>(PEER_SYNC_PORT));
            ::close(fd);
            return;
        }

        _udpSock = fd;
        _udpStop.store(false);
        _udpThread = std::thread(&AutoSwitchEnvironment::UdpReceiveLoop, this);
        Logger::Info("AutoSwitch: LAN/NetBird UDP peer sync listening on port %u", static_cast<unsigned>(PEER_SYNC_PORT));
    }

    void AutoSwitchEnvironment::StopUdpPeerSync()
    {
        _udpStop.store(true);
        if (_udpThread.joinable())
            _udpThread.join();
        if (_udpSock >= 0)
        {
            ::close(_udpSock);
            _udpSock = -1;
        }
    }

    void AutoSwitchEnvironment::UdpReceiveLoop()
    {
        char buf[1024]{};
        while (!_udpStop.load())
        {
            pollfd pfd{};
            pfd.fd = _udpSock;
            pfd.events = POLLIN;
            const int ready = ::poll(&pfd, 1, 250);
            if (ready <= 0)
                continue;

            sockaddr_in sender{};
            socklen_t senderLen = sizeof(sender);
            const ssize_t n = ::recvfrom(_udpSock, buf, sizeof(buf) - 1, 0,
                                         reinterpret_cast<sockaddr*>(&sender), &senderLen);
            if (n <= 0)
                continue;
            buf[n] = '\0';

            auto pkt = AutoSwitchPolicy::ParsePeerSyncPacket(std::string(buf, static_cast<size_t>(n)));
            if (!pkt.has_value())
                continue;

            if (pkt->airpodsMac != _airpodsMac)
                continue;
            if (!_selfAdapterMac.empty() && pkt->fromMac == _selfAdapterMac)
                continue;

            char ipStr[INET_ADDRSTRLEN]{};
            if (::inet_ntop(AF_INET, &sender.sin_addr, ipStr, sizeof(ipStr)) != nullptr)
            {
                std::lock_guard<std::mutex> lock(_peersMutex);
                if (_knownPeerIps.size() < 16)
                    _knownPeerIps.insert(ipStr);
            }

            if (pkt->op == "takeover")
            {
                Logger::Info("AutoSwitch: received UDP peer takeover from %s (%s) for %s",
                             pkt->host.c_str(), pkt->fromMac.c_str(), pkt->airpodsMac.c_str());
                if (_callbacks.onPeerTakeover)
                    _callbacks.onPeerTakeover(pkt->fromMac, pkt->host);
            }
            else if (pkt->op == "hello")
            {
                Logger::Debug("AutoSwitch: discovered Linux peer %s (%s) at %s",
                              pkt->host.c_str(), pkt->fromMac.c_str(), ipStr);
            }
        }
    }

    std::vector<std::string> AutoSwitchEnvironment::CollectBroadcastTargets() const
    {
        std::set<std::string> targets;
        targets.insert("255.255.255.255");

        ifaddrs* ifaddr = nullptr;
        if (::getifaddrs(&ifaddr) == 0 && ifaddr != nullptr)
        {
            for (ifaddrs* ifa = ifaddr; ifa != nullptr; ifa = ifa->ifa_next)
            {
                if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET)
                    continue;
                if ((ifa->ifa_flags & IFF_UP) == 0 || (ifa->ifa_flags & IFF_LOOPBACK) != 0)
                    continue;
                if ((ifa->ifa_flags & IFF_BROADCAST) != 0 && ifa->ifa_ifu.ifu_broadaddr)
                {
                    auto* bcast = reinterpret_cast<const sockaddr_in*>(ifa->ifa_ifu.ifu_broadaddr);
                    char ipStr[INET_ADDRSTRLEN]{};
                    if (::inet_ntop(AF_INET, &bcast->sin_addr, ipStr, sizeof(ipStr)) != nullptr)
                        targets.insert(ipStr);
                }
            }
            ::freeifaddrs(ifaddr);
        }

        {
            std::lock_guard<std::mutex> lock(_peersMutex);
            for (const auto& ip : _knownPeerIps)
                targets.insert(ip);
        }

        return std::vector<std::string>(targets.begin(), targets.end());
    }

    void AutoSwitchEnvironment::SendUdpPacket(const std::string& payload, const std::string& extraPeersCsv)
    {
        if (_udpSock < 0 || payload.empty())
            return;

        std::vector<std::string> targets = CollectBroadcastTargets();
        if (!extraPeersCsv.empty())
        {
            std::stringstream ss(extraPeersCsv);
            std::string item;
            while (std::getline(ss, item, ','))
            {
                item = Trim(std::move(item));
                if (!item.empty())
                    targets.push_back(std::move(item));
            }
        }

        for (const auto& target : targets)
        {
            sockaddr_in dst{};
            dst.sin_family = AF_INET;
            dst.sin_port = htons(PEER_SYNC_PORT);

            if (::inet_pton(AF_INET, target.c_str(), &dst.sin_addr) != 1)
            {
                addrinfo hints{};
                hints.ai_family = AF_INET;
                hints.ai_socktype = SOCK_DGRAM;
                addrinfo* res = nullptr;
                if (::getaddrinfo(target.c_str(), nullptr, &hints, &res) == 0 && res != nullptr)
                {
                    dst.sin_addr = reinterpret_cast<const sockaddr_in*>(res->ai_addr)->sin_addr;
                    ::freeaddrinfo(res);
                }
                else
                {
                    continue;
                }
            }

            ::sendto(_udpSock, payload.data(), payload.size(), MSG_DONTWAIT,
                     reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
        }
    }

    void AutoSwitchEnvironment::BroadcastPeerHello(const std::string& extraPeersCsv)
    {
        if (_airpodsMac.size() != 17 || _selfAdapterMac.size() != 17)
            return;
        const std::string payload = AutoSwitchPolicy::SerializePeerSyncPacket(
            {"hello", _airpodsMac, _selfAdapterMac, _hostName});
        SendUdpPacket(payload, extraPeersCsv);
    }

    void AutoSwitchEnvironment::BroadcastPeerTakeover(const std::string& extraPeersCsv)
    {
        if (_airpodsMac.size() != 17 || _selfAdapterMac.size() != 17)
            return;
        const std::string payload = AutoSwitchPolicy::SerializePeerSyncPacket(
            {"takeover", _airpodsMac, _selfAdapterMac, _hostName});
        SendUdpPacket(payload, extraPeersCsv);
    }
}
