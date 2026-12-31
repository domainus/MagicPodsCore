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
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string_view>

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

        constexpr auto KWIN_SERVICE = "org.kde.KWin";
        constexpr auto KWIN_SCRIPTING_PATH = "/Scripting";
        constexpr auto KWIN_SCRIPTING_INTERFACE = "org.kde.kwin.Scripting";
        constexpr auto KWIN_SCRIPT_NAME = "magicpods_focus_watcher";
        constexpr auto FOCUS_OBJECT_PATH = "/Focus";
        constexpr auto FOCUS_INTERFACE = "app.magicpods.AutoSwitchFocus";

        std::string ToLowerCopy(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return s;
        }

        std::string BasenameLower(const std::string& pathOrName)
        {
            const size_t slash = pathOrName.find_last_of("/\\");
            std::string base = (slash == std::string::npos) ? pathOrName : pathOrName.substr(slash + 1);
            return ToLowerCopy(std::move(base));
        }

        std::string ReadProcComm(int pid)
        {
            if (pid <= 1)
                return {};
            std::ifstream f("/proc/" + std::to_string(pid) + "/comm");
            std::string line;
            if (!std::getline(f, line))
                return {};
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
                line.pop_back();
            return line;
        }

        int ReadProcPpid(int pid)
        {
            if (pid <= 1)
                return 0;
            std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
            std::string content;
            if (!std::getline(f, content))
                return 0;
            const size_t closeParen = content.rfind(')');
            if (closeParen == std::string::npos || closeParen + 2 >= content.size())
                return 0;
            std::istringstream iss(content.substr(closeParen + 2));
            char state = 0;
            int ppid = 0;
            if (!(iss >> state >> ppid))
                return 0;
            return ppid;
        }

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

        void AppendWaylandString(std::vector<uint32_t>& words, std::string_view s)
        {
            const uint32_t lenWithNull = static_cast<uint32_t>(s.size() + 1);
            words.push_back(lenWithNull);
            const size_t wordCount = (lenWithNull + 3u) / 4u;
            std::vector<uint8_t> bytes(wordCount * 4u, 0);
            if (!s.empty())
                std::memcpy(bytes.data(), s.data(), s.size());
            for (size_t i = 0; i < wordCount; ++i)
            {
                uint32_t w = 0;
                std::memcpy(&w, bytes.data() + i * 4u, sizeof(uint32_t));
                words.push_back(w);
            }
        }

        bool SendWaylandMessage(int fd, uint32_t objId, uint16_t opcode, const std::vector<uint32_t>& payloadWords)
        {
            const uint32_t totalBytes = static_cast<uint32_t>(8u + payloadWords.size() * 4u);
            std::vector<uint32_t> frame;
            frame.reserve(2u + payloadWords.size());
            frame.push_back(objId);
            frame.push_back((totalBytes << 16) | static_cast<uint32_t>(opcode));
            frame.insert(frame.end(), payloadWords.begin(), payloadWords.end());

            const auto* ptr = reinterpret_cast<const uint8_t*>(frame.data());
            size_t remaining = frame.size() * sizeof(uint32_t);
            while (remaining > 0)
            {
                const ssize_t sent = ::send(fd, ptr, remaining, MSG_NOSIGNAL);
                if (sent <= 0)
                    return false;
                ptr += sent;
                remaining -= static_cast<size_t>(sent);
            }
            return true;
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
        _steamOsGameMode = (std::getenv("GAMESCOPE_WAYLAND_DISPLAY") != nullptr) ||
                           (std::getenv("SteamGamepadUI") != nullptr);
        StartSessionWatchers();
        StartKwinFocusWatcher();
        StartWaylandIdleWatcher();
        StartUdpPeerSync();
    }

    AutoSwitchEnvironment::~AutoSwitchEnvironment()
    {
        StopUdpPeerSync();
        StopWaylandIdleWatcher();
        StopKwinFocusWatcher();
        if (_watchBus)
        {
            _watchBus->leaveEventLoop();
            _focusObject.reset();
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
                        if (prev && !locked && _callbacks.onUserActivity)
                            _callbacks.onUserActivity();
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

            _focusObject = sdbus::createObject(*_watchBus, FOCUS_OBJECT_PATH);
            _focusObject->registerMethod("SetActiveWindow")
                .onInterface(FOCUS_INTERFACE)
                .implementedAs([this](int32_t pid, const std::string& resourceClass, const std::string& resourceName)
                {
                    std::lock_guard<std::mutex> lock(_focusMutex);
                    _focusedPid = static_cast<int>(pid);
                    _focusedClass = ToLowerCopy(resourceClass);
                    _focusedName = ToLowerCopy(resourceName);
                });
            _focusObject->finishRegistration();

            _watchBus->enterEventLoopAsync();
        }
        catch (const sdbus::Error& e)
        {
            Logger::Debug("AutoSwitch: session bus watchers unavailable: %s", e.getMessage().c_str());
            _focusObject.reset();
            _screenSaverSlot.reset();
            _notificationActionSlot.reset();
            _watchBus.reset();
        }
    }

    void AutoSwitchEnvironment::StartKwinFocusWatcher()
    {
        if (!_watchBus || !_focusObject)
            return;

        const std::string uniqueName = _watchBus->getUniqueName();
        if (uniqueName.empty())
            return;

        std::lock_guard<std::mutex> lock(_callBusMutex);
        if (!EnsureCallBusLocked())
            return;

        try
        {
            auto scriptingProxy = sdbus::createProxy(*_callBus, KWIN_SERVICE, KWIN_SCRIPTING_PATH);
            // Probe KWin Scripting availability (silently exits on non-KDE / SteamOS Game Mode).
            bool alreadyLoaded = false;
            scriptingProxy->callMethod("isScriptLoaded")
                .onInterface(KWIN_SCRIPTING_INTERFACE)
                .withArguments(std::string(KWIN_SCRIPT_NAME))
                .storeResultsTo(alreadyLoaded);

            if (alreadyLoaded)
            {
                bool unloaded = false;
                scriptingProxy->callMethod("unloadScript")
                    .onInterface(KWIN_SCRIPTING_INTERFACE)
                    .withArguments(std::string(KWIN_SCRIPT_NAME))
                    .storeResultsTo(unloaded);
            }

            const char* runtimeDir = std::getenv("XDG_RUNTIME_DIR");
            const std::string dir = (runtimeDir && runtimeDir[0] != '\0') ? std::string(runtimeDir) : std::string("/tmp");
            _kwinScriptPath = dir + "/magicpods-kwin-focus-" + std::to_string(::getpid()) + ".js";

            {
                std::ofstream js(_kwinScriptPath, std::ios::trunc);
                if (!js)
                {
                    _kwinScriptPath.clear();
                    return;
                }
                js << "function mpNotify(w) {\n"
                   << "    var pid = (w && w.pid) ? w.pid : 0;\n"
                   << "    var cls = (w && w.resourceClass) ? String(w.resourceClass) : \"\";\n"
                   << "    var name = (w && w.resourceName) ? String(w.resourceName) : \"\";\n"
                   << "    callDBus(\"" << uniqueName << "\", \"" << FOCUS_OBJECT_PATH << "\", \""
                   << FOCUS_INTERFACE << "\", \"SetActiveWindow\", pid, cls, name);\n"
                   << "}\n"
                   << "workspace.windowActivated.connect(mpNotify);\n"
                   << "mpNotify(workspace.activeWindow);\n";
            }

            int32_t scriptId = -1;
            scriptingProxy->callMethod("loadScript")
                .onInterface(KWIN_SCRIPTING_INTERFACE)
                .withArguments(_kwinScriptPath, std::string(KWIN_SCRIPT_NAME))
                .storeResultsTo(scriptId);

            if (scriptId >= 0)
            {
                try
                {
                    auto scriptProxy = sdbus::createProxy(
                        *_callBus, KWIN_SERVICE, "/Scripting/Script" + std::to_string(scriptId));
                    scriptProxy->callMethod("run").onInterface("org.kde.kwin.Script");
                }
                catch (const sdbus::Error&)
                {
                    scriptingProxy->callMethod("start").onInterface(KWIN_SCRIPTING_INTERFACE);
                }
                _kwinFocusActive.store(true);
                Logger::Info("AutoSwitch: KWin focused-window watcher ready (scriptId=%d)", scriptId);
            }
        }
        catch (const sdbus::Error&)
        {
            _kwinFocusActive.store(false);
            if (!_kwinScriptPath.empty())
            {
                ::unlink(_kwinScriptPath.c_str());
                _kwinScriptPath.clear();
            }
            Logger::Debug("AutoSwitch: org.kde.KWin Scripting unavailable (focus tracking disabled)");
        }
    }

    void AutoSwitchEnvironment::StopKwinFocusWatcher()
    {
        if (_kwinFocusActive.exchange(false))
        {
            std::lock_guard<std::mutex> lock(_callBusMutex);
            if (EnsureCallBusLocked())
            {
                try
                {
                    auto scriptingProxy = sdbus::createProxy(*_callBus, KWIN_SERVICE, KWIN_SCRIPTING_PATH);
                    bool unloaded = false;
                    scriptingProxy->callMethod("unloadScript")
                        .onInterface(KWIN_SCRIPTING_INTERFACE)
                        .withArguments(std::string(KWIN_SCRIPT_NAME))
                        .storeResultsTo(unloaded);
                }
                catch (const sdbus::Error&)
                {
                }
            }
        }
        if (!_kwinScriptPath.empty())
        {
            ::unlink(_kwinScriptPath.c_str());
            _kwinScriptPath.clear();
        }
    }

    bool AutoSwitchEnvironment::IsSteamGameProcess(int pid)
    {
        int cur = pid;
        for (int depth = 0; depth < 16 && cur > 1; ++depth)
        {
            const std::string comm = ToLowerCopy(ReadProcComm(cur));
            if (comm == "reaper" || comm == "gamescope" ||
                comm == "pressure-vessel" || comm == "pv-bwrap" ||
                comm == "wine" || comm == "wine64" ||
                comm == "wine-preloader" || comm == "wine64-preloader" ||
                comm == "wineserver")
            {
                return true;
            }
            const int parent = ReadProcPpid(cur);
            if (parent <= 1 || parent == cur)
                break;
            cur = parent;
        }
        return false;
    }

    bool AutoSwitchEnvironment::IsStreamInFocusedWindow(const SinkInputInfo& info) const
    {
        int focusedPid = 0;
        std::string focusedClass;
        std::string focusedName;
        {
            std::lock_guard<std::mutex> lock(_focusMutex);
            focusedPid = _focusedPid;
            focusedClass = _focusedClass;
            focusedName = _focusedName;
        }

        if (focusedPid <= 0 && focusedClass.empty() && focusedName.empty())
            return false;

        // 1. Direct PID or ancestor PID match (handles Chromium/Firefox/Wine child audio processes).
        if (focusedPid > 0 && info.processId > 1)
        {
            int cur = info.processId;
            for (int depth = 0; depth < 16 && cur > 1; ++depth)
            {
                if (cur == focusedPid)
                    return true;
                const int parent = ReadProcPpid(cur);
                if (parent <= 1 || parent == cur)
                    break;
                cur = parent;
            }
        }

        // 2. Window class/name match against stream binary, app name, or ancestor process comm
        //    (handles Chromium/Ardia/Electron audio service helpers and Flatpak/Wine sandboxes).
        auto normalize = [](const std::string& s) -> std::string {
            std::string out;
            out.reserve(s.size());
            for (unsigned char c : s)
            {
                if (std::isalnum(c))
                    out.push_back(static_cast<char>(std::tolower(c)));
            }
            return out;
        };

        std::vector<std::string> streamTokens;
        auto addToken = [&](const std::string& raw) {
            const std::string norm = normalize(raw);
            if (norm.size() >= 3)
                streamTokens.push_back(norm);
        };
        addToken(BasenameLower(info.processBinary));
        addToken(info.applicationName);
        if (info.processId > 1)
        {
            int cur = info.processId;
            for (int depth = 0; depth < 6 && cur > 1; ++depth)
            {
                addToken(ReadProcComm(cur));
                const int parent = ReadProcPpid(cur);
                if (parent <= 1 || parent == cur)
                    break;
                cur = parent;
            }
        }

        auto matchesToken = [&](const std::string& rawTarget) -> bool {
            const std::string target = normalize(rawTarget);
            if (target.size() < 3)
                return false;
            for (const auto& tok : streamTokens)
            {
                if (tok == target || tok.find(target) != std::string::npos || target.find(tok) != std::string::npos)
                    return true;
            }
            return false;
        };

        return matchesToken(focusedClass) || matchesToken(focusedName);
    }

    std::optional<uint32_t> AutoSwitchEnvironment::GetSessionIdleSeconds()
    {
        if (_waylandIdleReady.load())
        {
            std::lock_guard<std::mutex> lock(_waylandIdleMutex);
            if (!_waylandIsIdle)
                return 0u;
            const auto elapsed = std::chrono::steady_clock::now() - _waylandIdleSince;
            const auto secs = std::chrono::duration_cast<std::chrono::seconds>(elapsed).count();
            return static_cast<uint32_t>(secs < 0 ? 0 : secs);
        }

        if (!_screenSaverAvailable.load() || !_screenSaverIdleSupported.load())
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
            _screenSaverIdleSupported.store(false);
            return std::nullopt;
        }
    }

    void AutoSwitchEnvironment::StartWaylandIdleWatcher()
    {
        const char* runtimeDir = std::getenv("XDG_RUNTIME_DIR");
        const char* waylandDisplay = std::getenv("WAYLAND_DISPLAY");
        if (!runtimeDir || !waylandDisplay || runtimeDir[0] == '\0' || waylandDisplay[0] == '\0')
            return;

        _waylandStop.store(false);
        _waylandThread = std::thread(&AutoSwitchEnvironment::WaylandIdleLoop, this);
    }

    void AutoSwitchEnvironment::StopWaylandIdleWatcher()
    {
        _waylandStop.store(true);
        if (_waylandThread.joinable())
            _waylandThread.join();
        _waylandIdleReady.store(false);
    }

    void AutoSwitchEnvironment::WaylandIdleLoop()
    {
        constexpr uint32_t IDLE_THRESHOLD_MS = 5000;
        constexpr uint32_t OBJ_DISPLAY = 1;
        constexpr uint32_t OBJ_REGISTRY = 2;
        constexpr uint32_t OBJ_SYNC_CB = 3;
        constexpr uint32_t OBJ_SEAT = 4;
        constexpr uint32_t OBJ_IDLE_NOTIFIER = 5;
        constexpr uint32_t OBJ_IDLE_NOTIFICATION = 6;

        const char* runtimeDir = std::getenv("XDG_RUNTIME_DIR");
        const char* waylandDisplay = std::getenv("WAYLAND_DISPLAY");
        if (!runtimeDir || !waylandDisplay)
            return;

        const std::string sockPath = (waylandDisplay[0] == '/')
            ? std::string(waylandDisplay)
            : (std::string(runtimeDir) + "/" + waylandDisplay);

        const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0)
            return;

        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        if (sockPath.size() >= sizeof(addr.sun_path))
        {
            ::close(fd);
            return;
        }
        std::strncpy(addr.sun_path, sockPath.c_str(), sizeof(addr.sun_path) - 1);

        if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) < 0)
        {
            ::close(fd);
            return;
        }

        // Request global registry + sync callback to discover wl_seat and ext_idle_notifier_v1.
        if (!SendWaylandMessage(fd, OBJ_DISPLAY, 1, {OBJ_REGISTRY}) ||
            !SendWaylandMessage(fd, OBJ_DISPLAY, 0, {OBJ_SYNC_CB}))
        {
            ::close(fd);
            return;
        }

        uint32_t seatName = 0;
        uint32_t idleNotifierName = 0;
        bool registeredNotification = false;
        std::vector<uint8_t> rxBuf;
        rxBuf.reserve(4096);
        uint8_t chunk[2048]{};

        while (!_waylandStop.load())
        {
            pollfd pfd{};
            pfd.fd = fd;
            pfd.events = POLLIN;
            const int ready = ::poll(&pfd, 1, 250);
            if (ready < 0)
                break;
            if (ready == 0)
                continue;
            if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0)
                break;

            const ssize_t n = ::recv(fd, chunk, sizeof(chunk), 0);
            if (n <= 0)
                break;
            rxBuf.insert(rxBuf.end(), chunk, chunk + n);

            size_t pos = 0;
            bool fatalError = false;
            while (pos + 8u <= rxBuf.size())
            {
                uint32_t objId = 0;
                uint32_t sizeOp = 0;
                std::memcpy(&objId, rxBuf.data() + pos, 4);
                std::memcpy(&sizeOp, rxBuf.data() + pos + 4, 4);

                const uint16_t size = static_cast<uint16_t>(sizeOp >> 16);
                const uint16_t opcode = static_cast<uint16_t>(sizeOp & 0xFFFFu);
                if (size < 8u)
                {
                    fatalError = true;
                    break;
                }
                if (pos + size > rxBuf.size())
                    break;

                const uint8_t* payload = rxBuf.data() + pos + 8u;
                const size_t payloadLen = size - 8u;

                if (objId == OBJ_DISPLAY && opcode == 0)
                {
                    Logger::Debug("AutoSwitch: Wayland display protocol error, disabling Wayland idle watcher");
                    fatalError = true;
                    break;
                }
                else if (objId == OBJ_REGISTRY && opcode == 0 && payloadLen >= 12u)
                {
                    // wl_registry.global(uint name, string interface, uint version)
                    uint32_t name = 0;
                    uint32_t strLen = 0;
                    std::memcpy(&name, payload, 4);
                    std::memcpy(&strLen, payload + 4, 4);
                    if (strLen > 0 && strLen <= 256u && 8u + strLen <= payloadLen)
                    {
                        const std::string iface(reinterpret_cast<const char*>(payload + 8u), strLen - 1u);
                        if (iface == "wl_seat" && seatName == 0)
                            seatName = name;
                        else if (iface == "ext_idle_notifier_v1" && idleNotifierName == 0)
                            idleNotifierName = name;
                    }
                }
                else if (objId == OBJ_SYNC_CB && opcode == 0 && !registeredNotification)
                {
                    if (seatName == 0 || idleNotifierName == 0)
                    {
                        Logger::Debug("AutoSwitch: Wayland compositor lacks ext_idle_notifier_v1");
                        fatalError = true;
                        break;
                    }

                    std::vector<uint32_t> bindSeat{seatName};
                    AppendWaylandString(bindSeat, "wl_seat");
                    bindSeat.push_back(1u);
                    bindSeat.push_back(OBJ_SEAT);

                    std::vector<uint32_t> bindIdle{idleNotifierName};
                    AppendWaylandString(bindIdle, "ext_idle_notifier_v1");
                    bindIdle.push_back(1u);
                    bindIdle.push_back(OBJ_IDLE_NOTIFIER);

                    if (!SendWaylandMessage(fd, OBJ_REGISTRY, 0, bindSeat) ||
                        !SendWaylandMessage(fd, OBJ_REGISTRY, 0, bindIdle) ||
                        !SendWaylandMessage(fd, OBJ_IDLE_NOTIFIER, 1, {OBJ_IDLE_NOTIFICATION, IDLE_THRESHOLD_MS, OBJ_SEAT}))
                    {
                        fatalError = true;
                        break;
                    }

                    registeredNotification = true;
                    _waylandIdleReady.store(true);
                    Logger::Info("AutoSwitch: Wayland ext_idle_notifier_v1 watcher ready (5s threshold)");
                }
                else if (objId == OBJ_IDLE_NOTIFICATION && opcode == 0)
                {
                    // ext_idle_notification_v1.idled()
                    std::lock_guard<std::mutex> lock(_waylandIdleMutex);
                    _waylandIsIdle = true;
                    _waylandIdleSince = std::chrono::steady_clock::now() - std::chrono::milliseconds(IDLE_THRESHOLD_MS);
                }
                else if (objId == OBJ_IDLE_NOTIFICATION && opcode == 1)
                {
                    // ext_idle_notification_v1.resumed()
                    bool wasIdle = false;
                    {
                        std::lock_guard<std::mutex> lock(_waylandIdleMutex);
                        wasIdle = _waylandIsIdle;
                        _waylandIsIdle = false;
                    }
                    if (wasIdle && _callbacks.onUserActivity)
                        _callbacks.onUserActivity();
                }

                pos += size;
            }

            if (pos > 0)
                rxBuf.erase(rxBuf.begin(), rxBuf.begin() + static_cast<std::ptrdiff_t>(pos));
            if (fatalError)
                break;
        }

        _waylandIdleReady.store(false);
        ::close(fd);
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
            const std::vector<std::string> actions = {"undo", "Switch Back (10m)"};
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
            bool newlyKnownIp = false;
            if (::inet_ntop(AF_INET, &sender.sin_addr, ipStr, sizeof(ipStr)) != nullptr)
            {
                std::lock_guard<std::mutex> lock(_peersMutex);
                if (_knownPeerIps.size() < 16)
                    newlyKnownIp = _knownPeerIps.insert(ipStr).second;
            }

            if (_callbacks.onPeerDiscovered)
                _callbacks.onPeerDiscovered(pkt->fromMac, pkt->host);

            if (pkt->op == "takeover")
            {
                bool duplicate = false;
                {
                    const auto now = std::chrono::steady_clock::now();
                    std::lock_guard<std::mutex> lock(_peersMutex);
                    auto it = _recentTakeovers.find(pkt->fromMac);
                    if (it != _recentTakeovers.end() && (now - it->second) < std::chrono::milliseconds(1500))
                        duplicate = true;
                    else
                        _recentTakeovers[pkt->fromMac] = now;
                }
                if (duplicate)
                    continue;
                Logger::Info("AutoSwitch: received UDP peer takeover from %s (%s) for %s",
                             pkt->host.c_str(), pkt->fromMac.c_str(), pkt->airpodsMac.c_str());
                if (_callbacks.onPeerTakeover)
                    _callbacks.onPeerTakeover(pkt->fromMac, pkt->host);
            }
            else if (pkt->op == "hello")
            {
                Logger::Info("AutoSwitch: discovered Linux peer %s (%s) at %s",
                             pkt->host.c_str(), pkt->fromMac.c_str(), ipStr);
                if (newlyKnownIp && ipStr[0] != '\0' && _airpodsMac.size() == 17 && _selfAdapterMac.size() == 17)
                {
                    const std::string reply = AutoSwitchPolicy::SerializePeerSyncPacket(
                        {"hello", _airpodsMac, _selfAdapterMac, _hostName});
                    SendUdpUnicast(reply, ipStr);
                }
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
            SendUdpUnicast(payload, target);
    }

    void AutoSwitchEnvironment::SendUdpUnicast(const std::string& payload, const std::string& target)
    {
        if (_udpSock < 0 || payload.empty() || target.empty())
            return;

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
                return;
            }
        }

        ::sendto(_udpSock, payload.data(), payload.size(), MSG_DONTWAIT,
                 reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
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
