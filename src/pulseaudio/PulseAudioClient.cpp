// MagicPodsCore: https://github.com/steam3d/MagicPodsCore
// Copyright: 2020-2026 Aleksandr Maslov <https://magicpods.app> & Andrei Litvintsev <a.a.litvintsev@gmail.com>
// License: GPL-3.0

#include "PulseAudioClient.h"
#include "Logger.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <pulse/proplist.h>
#include <thread>

namespace
{
    bool IsSpeaker(const MagicPodsCore::SinkInfo& sink)
    {
        if (sink.activePortType == PA_DEVICE_PORT_TYPE_SPEAKER)
            return true;
        if (sink.activePortType != PA_DEVICE_PORT_TYPE_UNKNOWN)
            return false;

        std::string name = sink.activePort + " " + sink.name;
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char value) {
            return static_cast<char>(std::tolower(value));
        });
        return name.find("speaker") != std::string::npos;
    }

    struct TemporaryPulseConnection
    {
        pa_mainloop* MainLoop{};
        pa_context* Context{};

        ~TemporaryPulseConnection()
        {
            if (Context)
            {
                pa_context_disconnect(Context);
                pa_context_unref(Context);
            }
            if (MainLoop)
                pa_mainloop_free(MainLoop);
        }

        bool Connect(const char* name)
        {
            MainLoop = pa_mainloop_new();
            if (!MainLoop)
                return false;

            Context = pa_context_new(pa_mainloop_get_api(MainLoop), name);
            if (!Context || pa_context_connect(Context, nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr) < 0)
                return false;

            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (std::chrono::steady_clock::now() < deadline)
            {
                if (pa_mainloop_iterate(MainLoop, 0, nullptr) < 0)
                    return false;

                const auto state = pa_context_get_state(Context);
                if (state == PA_CONTEXT_READY)
                    return true;
                if (state == PA_CONTEXT_FAILED || state == PA_CONTEXT_TERMINATED)
                    return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return false;
        }

        bool Wait(pa_operation* operation)
        {
            if (!operation)
                return false;

            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (pa_operation_get_state(operation) == PA_OPERATION_RUNNING &&
                   std::chrono::steady_clock::now() < deadline)
            {
                if (pa_mainloop_iterate(MainLoop, 0, nullptr) < 0)
                {
                    pa_operation_unref(operation);
                    return false;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }

            const bool completed = pa_operation_get_state(operation) == PA_OPERATION_DONE;
            pa_operation_unref(operation);
            return completed;
        }
    };
}

namespace MagicPodsCore
{

    PulseAudioClient::PulseAudioClient()
    {
        ml = pa_mainloop_new();
        ctx = pa_context_new(pa_mainloop_get_api(ml), "MagicPodsCore");
        pa_context_connect(ctx, nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr);
        if (!WaitReady())
        {
            Free();
            return;
        }
        ready.store(true);

        pa_context_set_subscribe_callback(ctx, [](pa_context *c, pa_subscription_event_type_t t, uint32_t idx, void *userdata) {
            auto* self = static_cast<PulseAudioClient*>(userdata);
            auto facility = t & PA_SUBSCRIPTION_EVENT_FACILITY_MASK;
            auto type     = t & PA_SUBSCRIPTION_EVENT_TYPE_MASK;
            if (facility == PA_SUBSCRIPTION_EVENT_CARD) {

                pa_context_get_card_info_by_index(
                c,
                idx,
                [](pa_context*, const pa_card_info* info, int eol, void* userdata)
                {
                    auto* self = static_cast<PulseAudioClient*>(userdata);
                    CardInfo out;
                    if (eol || !info) return;

                    out.index = info->index;
                    if (info->name) out.name = info->name;
                    if (info->active_profile && info->active_profile->name) {
                        out.activeProfile = info->active_profile->name;
                    }

                    for (uint32_t i = 0; i < info->n_profiles; ++i) {
                        const auto& p = info->profiles[i];
                        if (p.name) {
                            out.profiles.emplace_back(
                                p.name,
                                p.description ? p.description : ""
                            );
                        }
                    }
                
                    self->_onAudioCardPropertyChangedEvent.FireEvent(out);            
                },
                self);

            }
            else if (facility == PA_SUBSCRIPTION_EVENT_SINK_INPUT) {
                if (type == PA_SUBSCRIPTION_EVENT_REMOVE) {
                    self->RemoveSinkInput(idx);
                } else if (type == PA_SUBSCRIPTION_EVENT_NEW || type == PA_SUBSCRIPTION_EVENT_CHANGE) {
                    pa_operation* op = pa_context_get_sink_input_info(
                        c,
                        idx,
                        [](pa_context*, const pa_sink_input_info* info, int eol, void* userdata) {
                            if (eol || !info) return;
                            static_cast<PulseAudioClient*>(userdata)->UpdateSinkInput(info);
                        },
                        self);
                    if (op)
                        pa_operation_unref(op);
                }
            }
        }, this);
        pa_context_subscribe(
            ctx,
            static_cast<pa_subscription_mask_t>(PA_SUBSCRIPTION_MASK_CARD | PA_SUBSCRIPTION_MASK_SINK_INPUT),
            nullptr,
            nullptr);

        // Seed currently active sink inputs silently so pre-existing idle streams
        // (e.g. background ALSA apps) do not emit a false playback-start event.
        if (pa_operation* listOp = pa_context_get_sink_input_info_list(
                ctx,
                [](pa_context*, const pa_sink_input_info* info, int eol, void* userdata) {
                    if (eol || !info) return;
                    static_cast<PulseAudioClient*>(userdata)->UpdateSinkInput(info, true);
                },
                this))
        {
            pa_operation_unref(listOp);
        }

        th = std::thread(&PulseAudioClient::MainLoop, this);
    }

    PulseAudioClient::~PulseAudioClient()
    {
        StopOutputPeakMonitor();
        StopLoop();
    }

    bool PulseAudioClient::SetCardProfile(const std::string &name, const std::string &profile)
    {
        if (!ready.load() || !ctx || !ml) return false;

        bool ok = false;
        pa_operation* op = pa_context_set_card_profile_by_name(
            ctx,
            name.c_str(),
            profile.c_str(),
            [](pa_context*, int success, void* userdata) {
                *static_cast<bool*>(userdata) = success;
            },
            &ok
        );

        if (!op) return false;
        while (pa_operation_get_state(op) == PA_OPERATION_RUNNING)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));

        pa_operation_unref(op);

        return ok;
    }

    std::optional<CardInfo> PulseAudioClient::GetCardInfoByName(const std::string &name)
    {
        TemporaryPulseConnection connection{};
        if (!connection.Connect("MagicPodsCore-CardInfo"))
            return std::nullopt;

        std::pair<bool, CardInfo> card {false, {}};
            auto operation = pa_context_get_card_info_by_name(
                connection.Context,
                name.c_str(),
                [](pa_context*, const pa_card_info* info, int eol, void* userdata)
                {
                    auto* out = static_cast<std::pair<bool, CardInfo>*>(userdata);
                    if (eol || !info) return;

                    out->second.index = info->index;
                    if (info->name) out->second.name = info->name;
                    if (info->active_profile && info->active_profile->name) {
                        out->second.activeProfile = info->active_profile->name;
                    }

                    for (uint32_t i = 0; i < info->n_profiles; ++i) {
                        const auto& p = info->profiles[i];
                        if (p.name) {
                            out->second.profiles.emplace_back(
                                p.name,
                                p.description ? p.description : ""
                            );
                        }
                    }

                    out->first = true;
                },
                &card
            );

            if (!connection.Wait(operation))
                return std::nullopt;

            return card.first ? std::optional<CardInfo>(card.second) : std::nullopt;
    }

    std::optional<CardInfo> PulseAudioClient::GetCardInfoByIndex(uint32_t index)
    {
        TemporaryPulseConnection connection{};
        if (!connection.Connect("MagicPodsCore-CardInfo"))
            return std::nullopt;

        std::pair<bool, CardInfo> card {false, {}};
            auto operation = pa_context_get_card_info_by_index(
                connection.Context,
                index,
                [](pa_context*, const pa_card_info* info, int eol, void* userdata)
                {
                    auto* out = static_cast<std::pair<bool, CardInfo>*>(userdata);
                    if (eol || !info) return;

                    out->second.index = info->index;
                    if (info->name) out->second.name = info->name;
                    if (info->active_profile && info->active_profile->name) {
                        out->second.activeProfile = info->active_profile->name;
                    }

                    for (uint32_t i = 0; i < info->n_profiles; ++i) {
                        const auto& p = info->profiles[i];
                        if (p.name) {
                            out->second.profiles.emplace_back(
                                p.name,
                                p.description ? p.description : ""
                            );
                        }
                    }

                    out->first = true;
                },
                &card
            );

            if (!connection.Wait(operation))
                return std::nullopt;

            return card.first ? std::optional<CardInfo>(card.second) : std::nullopt;
    }

    std::optional<uint32_t> PulseAudioClient::LoadModule(const std::string& name, const std::string& arguments)
    {
        TemporaryPulseConnection connection{};
        if (!connection.Connect("MagicPodsCore-ModuleLoader"))
            return std::nullopt;

        uint32_t index = PA_INVALID_INDEX;
        auto operation = pa_context_load_module(
            connection.Context,
            name.c_str(),
            arguments.c_str(),
            [](pa_context*, uint32_t moduleIndex, void* userdata)
            {
                *static_cast<uint32_t*>(userdata) = moduleIndex;
            },
            &index);

        if (!connection.Wait(operation) || index == PA_INVALID_INDEX)
            return std::nullopt;
        return index;
    }

    bool PulseAudioClient::UnloadModule(uint32_t index)
    {
        TemporaryPulseConnection connection{};
        if (!connection.Connect("MagicPodsCore-ModuleLoader"))
            return false;

        bool success = false;
        auto operation = pa_context_unload_module(
            connection.Context,
            index,
            [](pa_context*, int result, void* userdata)
            {
                *static_cast<bool*>(userdata) = result != 0;
            },
            &success);

        return connection.Wait(operation) && success;
    }

    bool PulseAudioClient::SetDefaultSource(const std::string& sourceName)
    {
        TemporaryPulseConnection connection{};
        if (!connection.Connect("MagicPodsCore-DefaultSource"))
            return false;

        bool success = false;
        auto operation = pa_context_set_default_source(
            connection.Context,
            sourceName.c_str(),
            [](pa_context*, int result, void* userdata)
            {
                *static_cast<bool*>(userdata) = result != 0;
            },
            &success);

        return connection.Wait(operation) && success;
    }

    std::optional<std::string> PulseAudioClient::GetDefaultSinkName()
    {
        TemporaryPulseConnection connection{};
        if (!connection.Connect("MagicPodsCore-DefaultSink"))
            return std::nullopt;

        std::optional<std::string> sinkName{};
        auto operation = pa_context_get_server_info(
            connection.Context,
            [](pa_context*, const pa_server_info* info, void* userdata)
            {
                if (info && info->default_sink_name)
                    *static_cast<std::optional<std::string>*>(userdata) = info->default_sink_name;
            },
            &sinkName);

        if (!connection.Wait(operation))
            return std::nullopt;
        return sinkName;
    }

    std::optional<SinkInfo> PulseAudioClient::GetSinkInfoByName(const std::string& name)
    {
        TemporaryPulseConnection connection{};
        if (!connection.Connect("MagicPodsCore-SinkInfo"))
            return std::nullopt;

        std::optional<SinkInfo> sink{};
        auto operation = pa_context_get_sink_info_by_name(
            connection.Context,
            name.c_str(),
            [](pa_context*, const pa_sink_info* info, int eol, void* userdata)
            {
                if (eol || !info)
                    return;

                SinkInfo out{};
                out.index = info->index;
                out.card = info->card;
                out.muted = info->mute != 0;
                out.volume = info->volume;
                if (info->name)
                    out.name = info->name;
                if (const char* cardName = info->proplist ? pa_proplist_gets(info->proplist, "device.name") : nullptr)
                    out.cardName = cardName;
                if (info->active_port && info->active_port->name)
                    out.activePort = info->active_port->name;
                if (info->active_port)
                    out.activePortType = info->active_port->type;
                *static_cast<std::optional<SinkInfo>*>(userdata) = std::move(out);
            },
            &sink);

        if (!connection.Wait(operation))
            return std::nullopt;
        return sink;
    }

    std::vector<SinkInfo> PulseAudioClient::GetSinks()
    {
        TemporaryPulseConnection connection{};
        if (!connection.Connect("MagicPodsCore-SinkList"))
            return {};

        std::vector<SinkInfo> sinks{};
        auto operation = pa_context_get_sink_info_list(
            connection.Context,
            [](pa_context*, const pa_sink_info* info, int eol, void* userdata)
            {
                if (eol || !info)
                    return;

                SinkInfo out{};
                out.index = info->index;
                out.card = info->card;
                out.muted = info->mute != 0;
                out.volume = info->volume;
                if (info->name)
                    out.name = info->name;
                if (const char* cardName = info->proplist ? pa_proplist_gets(info->proplist, "device.name") : nullptr)
                    out.cardName = cardName;
                if (info->active_port && info->active_port->name)
                    out.activePort = info->active_port->name;
                if (info->active_port)
                    out.activePortType = info->active_port->type;
                static_cast<std::vector<SinkInfo>*>(userdata)->push_back(std::move(out));
            },
            &sinks);

        if (!connection.Wait(operation))
            return {};
        return sinks;
    }

    bool PulseAudioClient::SetDefaultSink(const std::string& sinkName)
    {
        TemporaryPulseConnection connection{};
        if (!connection.Connect("MagicPodsCore-DefaultSink"))
            return false;

        bool success = false;
        auto operation = pa_context_set_default_sink(
            connection.Context,
            sinkName.c_str(),
            [](pa_context*, int result, void* userdata)
            {
                *static_cast<bool*>(userdata) = result != 0;
            },
            &success);

        return connection.Wait(operation) && success;
    }

    bool PulseAudioClient::MoveSinkInputs(uint32_t sourceSinkIndex, uint32_t destinationSinkIndex)
    {
        return MoveSinkInputsInternal(sourceSinkIndex, destinationSinkIndex, false);
    }

    bool PulseAudioClient::MoveSinkInputsInternal(uint32_t sourceSinkIndex, uint32_t destinationSinkIndex, bool destinationIsBluetooth)
    {
        TemporaryPulseConnection connection{};
        if (!connection.Connect("MagicPodsCore-SinkInputMover"))
            return false;

        struct CallbackData
        {
            uint32_t SourceSinkIndex;
            bool DestinationIsBluetooth;
            std::vector<uint32_t> SinkInputIndexes{};
        } callbackData{sourceSinkIndex, destinationIsBluetooth};

        auto listOperation = pa_context_get_sink_input_info_list(
            connection.Context,
            [](pa_context*, const pa_sink_input_info* info, int eol, void* userdata)
            {
                if (eol || !info)
                    return;

                auto& data = *static_cast<CallbackData*>(userdata);
                if (info->sink != data.SourceSinkIndex)
                    return;

                // Never drag internal PipeWire filter-chain outputs (no PA client) or SpatialPods' output.
                if (info->client == PA_INVALID_INDEX)
                    return;
                if (info->proplist)
                {
                    const char* node = pa_proplist_gets(info->proplist, "node.name");
                    const char* app = pa_proplist_gets(info->proplist, PA_PROP_APPLICATION_NAME);
                    if (node && (std::string_view{node} == "spatialpods_output" ||
                                 std::string_view{node}.rfind("effect_output.", 0) == 0 ||
                                 std::string_view{node} == "pods_a2dp_keepalive"))
                        return;
                    if (data.DestinationIsBluetooth)
                    {
                        // Do not drag Blip's permanently-uncorked ALSA streams onto Bluetooth,
                        // but DO allow moving them off Bluetooth back to desktop audio.
                        if (node && std::string_view{node} == "alsa_playback.blip")
                            return;
                        if (app && std::string_view{app}.find("[blip]") != std::string_view::npos)
                            return;
                    }
                }

                data.SinkInputIndexes.push_back(info->index);
            },
            &callbackData);

        if (!connection.Wait(listOperation))
            return false;

        bool allMoved = true;
        for (uint32_t sinkInputIndex : callbackData.SinkInputIndexes)
        {
            bool success = false;
            auto moveOperation = pa_context_move_sink_input_by_index(
                connection.Context,
                sinkInputIndex,
                destinationSinkIndex,
                [](pa_context*, int result, void* userdata)
                {
                    *static_cast<bool*>(userdata) = result != 0;
                },
                &success);

            if (!connection.Wait(moveOperation) || !success)
                allMoved = false;
        }

        return allMoved;
    }

    bool PulseAudioClient::SwitchOutput(const SinkInfo& source, const SinkInfo& destination)
    {
        if (source.name == destination.name)
            return true;

        if (!SetDefaultSink(destination.name))
        {
            Logger::Warn("Failed to set default audio output: %s", destination.name.c_str());
            return false;
        }

        const bool destIsBt = destination.name.rfind("bluez_output.", 0) == 0;
        if (!MoveSinkInputsInternal(source.index, destination.index, destIsBt))
            Logger::Warn("Failed to move some audio streams to: %s", destination.name.c_str());

        Logger::Info("Audio output switched to: %s", destination.name.c_str());
        return true;
    }

    bool PulseAudioClient::SwitchCardToSpeakers(const CardInfo& card)
    {
        auto defaultSinkName = GetDefaultSinkName();
        if (!defaultSinkName.has_value())
            return false;

        auto currentSink = GetSinkInfoByName(defaultSinkName.value());
        if (!currentSink.has_value())
            return false;

        if (!currentSink->IsOnCard(card))
            return true;

        const auto sinks = GetSinks();
        for (const auto& sink : sinks)
        {
            if (!sink.IsOnCard(card) && IsSpeaker(sink))
                return SwitchOutput(currentSink.value(), sink);
        }

        // Desktop PCs often use SPDIF (iec958), USB DACs, or HDMI instead of a "speaker" port.
        // Prefer non-HDMI ALSA sinks first, then any ALSA sink, never another Bluetooth/virtual sink.
        const SinkInfo* fallbackAlsa = nullptr;
        for (const auto& sink : sinks)
        {
            if (sink.IsOnCard(card))
                continue;
            if (sink.name.rfind("alsa_output.", 0) != 0)
                continue;
            if (sink.name.find("hdmi") == std::string::npos)
                return SwitchOutput(currentSink.value(), sink);
            if (!fallbackAlsa)
                fallbackAlsa = &sink;
        }
        if (fallbackAlsa)
            return SwitchOutput(currentSink.value(), *fallbackAlsa);

        Logger::Warn("Failed to find speakers audio output");
        return false;
    }

    bool PulseAudioClient::SwitchToCard(const CardInfo& card)
    {
        if (GetSinkInfoByName("spatialpods_virtual_71").has_value())
        {
            Logger::Info("SpatialPods virtual sink active, skipping direct switch to %s", card.name.c_str());
            return true;
        }

        auto defaultSinkName = GetDefaultSinkName();
        if (!defaultSinkName.has_value())
            return false;

        auto currentSink = GetSinkInfoByName(defaultSinkName.value());
        if (!currentSink.has_value())
            return false;

        for (const auto& sink : GetSinks())
        {
            if (sink.IsOnCard(card))
                return SwitchOutput(currentSink.value(), sink);
        }

        Logger::Warn("Failed to find card audio output: %s", card.name.c_str());
        return false;
    }

    bool PulseAudioClient::FadeSinkVolume(uint32_t sinkIndex, const pa_cvolume& from, const pa_cvolume& to)
    {
        if (!pa_cvolume_valid(&from) || !pa_cvolume_valid(&to) || from.channels != to.channels)
            return false;

        TemporaryPulseConnection connection{};
        if (!connection.Connect("MagicPodsCore-SinkVolume"))
            return false;

        constexpr int steps = 10;
        constexpr auto delay = std::chrono::milliseconds(25);

        for (int step = 1; step <= steps; step++)
        {
            pa_cvolume volume = from;
            for (uint8_t channel = 0; channel < volume.channels; channel++)
            {
                int64_t difference = static_cast<int64_t>(to.values[channel]) - from.values[channel];
                volume.values[channel] = static_cast<pa_volume_t>(from.values[channel] + difference * step / steps);
            }

            bool success = false;
            auto operation = pa_context_set_sink_volume_by_index(
                connection.Context,
                sinkIndex,
                &volume,
                [](pa_context*, int result, void* userdata)
                {
                    *static_cast<bool*>(userdata) = result != 0;
                },
                &success);

            if (!connection.Wait(operation) || !success)
                return false;

            if (step != steps)
                std::this_thread::sleep_for(delay);
        }

        return true;
    }

    std::vector<uint32_t> PulseAudioClient::GetModuleIndexesByArgument(const std::string& value)
    {
        TemporaryPulseConnection connection{};
        if (!connection.Connect("MagicPodsCore-ModuleLoader"))
            return {};

        struct CallbackData
        {
            const std::string& Value;
            std::vector<uint32_t> Indexes{};
        } callbackData{value};

        auto operation = pa_context_get_module_info_list(
            connection.Context,
            [](pa_context*, const pa_module_info* info, int eol, void* userdata)
            {
                if (eol || !info || !info->argument)
                    return;

                auto& data = *static_cast<CallbackData*>(userdata);
                if (std::string_view{info->argument}.find(data.Value) != std::string_view::npos)
                    data.Indexes.push_back(info->index);
            },
            &callbackData);

        if (!connection.Wait(operation))
            return {};
        return callbackData.Indexes;
    }

    std::optional<std::string> PulseAudioClient::GetSourceConsumer(const std::string& sourceName)
    {
        TemporaryPulseConnection connection{};
        if (!connection.Connect("MagicPodsCore-SourceMonitor"))
            return std::nullopt;

        uint32_t sourceIndex = PA_INVALID_INDEX;
        auto sourceOperation = pa_context_get_source_info_by_name(
            connection.Context,
            sourceName.c_str(),
            [](pa_context*, const pa_source_info* info, int eol, void* userdata)
            {
                if (!eol && info)
                    *static_cast<uint32_t*>(userdata) = info->index;
            },
            &sourceIndex);

        if (!connection.Wait(sourceOperation) || sourceIndex == PA_INVALID_INDEX)
            return std::nullopt;

        struct CallbackData
        {
            uint32_t SourceIndex;
            std::optional<std::string> Application{};
        } callbackData{sourceIndex};

        auto outputOperation = pa_context_get_source_output_info_list(
            connection.Context,
            [](pa_context*, const pa_source_output_info* info, int eol, void* userdata)
            {
                if (eol || !info)
                    return;

                auto& data = *static_cast<CallbackData*>(userdata);
                if (info->source != data.SourceIndex || data.Application.has_value())
                    return;

                const char* application = info->proplist ? pa_proplist_gets(info->proplist, PA_PROP_APPLICATION_NAME) : nullptr;
                if (application)
                    data.Application = application;
                else if (info->name)
                    data.Application = info->name;
                else
                    data.Application = "Unknown application";
            },
            &callbackData);

        if (!connection.Wait(outputOperation))
            return std::nullopt;
        return callbackData.Application;
    }

    bool PulseAudioClient::IsAutoSwitchTriggerStream(const SinkInputInfo& info)
    {
        if (!info.hasClient || info.corked || info.muted)
            return false;

        auto toLower = [](std::string value) {
            std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return value;
        };

        const std::string role = toLower(info.mediaRole);
        if (role == "event" || role == "notification")
            return false;

        const std::string binary = toLower(info.processBinary);
        // Ignore Steam client / Gamepad UI sound effects (menu clicks, notifications,
        // boot animations, Decky reload sounds, and sleep/shutdown chimes played via steamwebhelper).
        // Actual games run under their own binaries (wine/proton/native).
        if (binary == "steam" || binary == "steamui" || binary == "steamwebhelper")
            return false;

        const std::string app = toLower(info.applicationName);
        if (app == "libcanberra" || app == "notification" || app == "speech-dispatcher-dummy" ||
            app == "pods" ||
            app.find("spatialpods") != std::string::npos ||
            app.find("[blip]") != std::string::npos)
            return false;

        const std::string node = toLower(info.nodeName);
        if (node == "spatialpods_output" || node == "pods_a2dp_keepalive" ||
            node == "alsa_playback.blip" ||
            node.rfind("effect_output.", 0) == 0 ||
            node.find("spatializer") != std::string::npos ||
            node.find("spatialpods") != std::string::npos)
            return false;

        const std::string media = toLower(info.mediaName);
        if (media == "pods_a2dp_keepalive" || media.find("spatialpods") != std::string::npos)
            return false;

        return true;
    }

    bool PulseAudioClient::HasActivePlayback() const
    {
        std::lock_guard<std::mutex> lock(_sinkInputsMutex);
        return _playbackActive;
    }

    bool PulseAudioClient::IsTriggerStreamActive(uint32_t index) const
    {
        std::lock_guard<std::mutex> lock(_sinkInputsMutex);
        auto it = _sinkInputs.find(index);
        return it != _sinkInputs.end() && IsAutoSwitchTriggerStream(it->second);
    }

    std::optional<SinkInputInfo> PulseAudioClient::GetSinkInputInfo(uint32_t index) const
    {
        std::lock_guard<std::mutex> lock(_sinkInputsMutex);
        auto it = _sinkInputs.find(index);
        if (it == _sinkInputs.end())
            return std::nullopt;
        return it->second;
    }

    std::vector<SinkInputInfo> PulseAudioClient::GetActiveTriggerStreams() const
    {
        std::lock_guard<std::mutex> lock(_sinkInputsMutex);
        std::vector<SinkInputInfo> active;
        for (const auto& [idx, info] : _sinkInputs)
        {
            if (IsAutoSwitchTriggerStream(info))
                active.push_back(info);
        }
        return active;
    }

    void PulseAudioClient::StartOutputPeakMonitor(const std::string& cardName)
    {
        if (cardName.empty())
            return;

        std::lock_guard<std::mutex> lock(_peakMutex);
        if (!_peakStop.load() && _peakCardName == cardName)
            return;

        _peakStop.store(true);
        if (_peakThread.joinable())
            _peakThread.join();

        _peakCardName = cardName;
        _peakStop.store(false);
        _peakThread = std::thread(&PulseAudioClient::PeakMonitorLoop, this, cardName);
    }

    void PulseAudioClient::StopOutputPeakMonitor()
    {
        std::lock_guard<std::mutex> lock(_peakMutex);
        _peakStop.store(true);
        if (_peakThread.joinable())
            _peakThread.join();
        _peakCardName.clear();
        _outputAudible.store(false);
    }

    bool PulseAudioClient::ProbeDefaultSinkAudible(std::chrono::milliseconds window)
    {
        constexpr float AUDIBLE_PEAK_THRESHOLD = 0.0005f; // ~ -66 dBFS

        const auto defaultSinkName = GetDefaultSinkName();
        if (!defaultSinkName.has_value() || defaultSinkName->empty())
            return true;

        // If the user explicitly muted their speakers, the monitor emits zeros;
        // fail open so intentional playback still switches to AirPods.
        if (auto sink = GetSinkInfoByName(*defaultSinkName); sink.has_value() && sink->muted)
            return true;

        TemporaryPulseConnection connection{};
        if (!connection.Connect("MagicPodsCore-AudibleProbe"))
            return true;

        pa_sample_spec spec{};
        spec.format = PA_SAMPLE_FLOAT32NE;
        spec.rate = 20; // 20 Hz peak samples -> first sample in ~50 ms
        spec.channels = 1;

        pa_proplist* props = pa_proplist_new();
        pa_proplist_sets(props, PA_PROP_APPLICATION_NAME, "MagicPodsCore Audible Probe");
        pa_proplist_sets(props, PA_PROP_MEDIA_ROLE, "abstract");

        pa_stream* stream = pa_stream_new_with_proplist(connection.Context, "Audible Probe", &spec, nullptr, props);
        pa_proplist_free(props);
        if (!stream)
            return true;

        struct ProbeState
        {
            bool sawSample{false};
            bool audible{false};
        } probe{};

        pa_stream_set_read_callback(
            stream,
            [](pa_stream* s, size_t, void* userdata)
            {
                auto* st = static_cast<ProbeState*>(userdata);
                const void* data = nullptr;
                size_t nbytes = 0;
                while (pa_stream_peek(s, &data, &nbytes) == 0 && nbytes > 0)
                {
                    st->sawSample = true;
                    if (data)
                    {
                        const auto* samples = static_cast<const float*>(data);
                        const size_t count = nbytes / sizeof(float);
                        for (size_t i = 0; i < count; ++i)
                        {
                            if (std::fabs(samples[i]) > AUDIBLE_PEAK_THRESHOLD)
                                st->audible = true;
                        }
                    }
                    pa_stream_drop(s);
                }
            },
            &probe);

        pa_buffer_attr attr{};
        attr.maxlength = static_cast<uint32_t>(-1);
        attr.fragsize = sizeof(float);

        const auto flags = static_cast<pa_stream_flags_t>(
            PA_STREAM_PEAK_DETECT |
            PA_STREAM_DONT_INHIBIT_AUTO_SUSPEND |
            PA_STREAM_ADJUST_LATENCY |
            PA_STREAM_DONT_MOVE);

        const std::string monitorSource = *defaultSinkName + ".monitor";
        bool connected = (pa_stream_connect_record(stream, monitorSource.c_str(), &attr, flags) == 0);
        if (connected)
        {
            const auto deadline = std::chrono::steady_clock::now() + window;
            while (std::chrono::steady_clock::now() < deadline && !probe.audible)
            {
                if (pa_mainloop_iterate(connection.MainLoop, 0, nullptr) < 0)
                    break;
                const auto stState = pa_stream_get_state(stream);
                if (stState == PA_STREAM_FAILED || stState == PA_STREAM_TERMINATED)
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }

        pa_stream_set_read_callback(stream, nullptr, nullptr);
        pa_stream_disconnect(stream);
        pa_stream_unref(stream);

        if (!connected)
            return true;
        return probe.audible;
    }

    void PulseAudioClient::PeakMonitorLoop(std::string cardName)
    {
        constexpr float AUDIBLE_PEAK_THRESHOLD = 0.0005f; // ~ -66 dBFS
        constexpr auto SILENCE_HOLD = std::chrono::milliseconds(12000);

        struct PeakState
        {
            PulseAudioClient* client{nullptr};
            bool audible{false};
            std::chrono::steady_clock::time_point lastAudibleAt{};
        };

        PeakState state{};
        state.client = this;
        state.audible = HasActivePlayback();
        state.lastAudibleAt = std::chrono::steady_clock::now();
        _outputAudible.store(state.audible);

        while (!_peakStop.load())
        {
            // Find the Bluetooth card's active sink so we attach to its exact .monitor source.
            std::string monitorSource;
            if (auto card = GetCardInfoByName(cardName); card.has_value())
            {
                for (const auto& sink : GetSinks())
                {
                    if (sink.IsOnCard(*card))
                    {
                        monitorSource = sink.name + ".monitor";
                        break;
                    }
                }
            }

            if (monitorSource.empty())
            {
                for (int i = 0; i < 10 && !_peakStop.load(); ++i)
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }

            pa_mainloop* peakMl = pa_mainloop_new();
            if (!peakMl)
                break;

            pa_context* peakCtx = pa_context_new(pa_mainloop_get_api(peakMl), "MagicPodsCore-PeakMonitor");
            if (!peakCtx || pa_context_connect(peakCtx, nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr) < 0)
            {
                if (peakCtx)
                    pa_context_unref(peakCtx);
                pa_mainloop_free(peakMl);
                for (int i = 0; i < 10 && !_peakStop.load(); ++i)
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }

            bool ctxReady = false;
            const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!_peakStop.load() && std::chrono::steady_clock::now() < readyDeadline)
            {
                if (pa_mainloop_iterate(peakMl, 0, nullptr) < 0)
                    break;
                const auto st = pa_context_get_state(peakCtx);
                if (st == PA_CONTEXT_READY)
                {
                    ctxReady = true;
                    break;
                }
                if (st == PA_CONTEXT_FAILED || st == PA_CONTEXT_TERMINATED)
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }

            pa_stream* stream = nullptr;
            if (ctxReady && !_peakStop.load())
            {
                pa_sample_spec spec{};
                spec.format = PA_SAMPLE_FLOAT32NE;
                spec.rate = 10; // 10 Hz peak samples
                spec.channels = 1;

                pa_proplist* props = pa_proplist_new();
                pa_proplist_sets(props, PA_PROP_APPLICATION_NAME, "MagicPodsCore Peak Monitor");
                pa_proplist_sets(props, PA_PROP_MEDIA_ROLE, "abstract");

                stream = pa_stream_new_with_proplist(peakCtx, "Output Silence Monitor", &spec, nullptr, props);
                pa_proplist_free(props);

                if (stream)
                {
                    pa_stream_set_read_callback(
                        stream,
                        [](pa_stream* s, size_t, void* userdata)
                        {
                            auto* st = static_cast<PeakState*>(userdata);
                            const void* data = nullptr;
                            size_t nbytes = 0;
                            while (pa_stream_peek(s, &data, &nbytes) == 0 && nbytes > 0)
                            {
                                float maxPeak = 0.0f;
                                if (data)
                                {
                                    const auto* samples = static_cast<const float*>(data);
                                    const size_t count = nbytes / sizeof(float);
                                    for (size_t i = 0; i < count; ++i)
                                    {
                                        const float v = std::fabs(samples[i]);
                                        if (v > maxPeak)
                                            maxPeak = v;
                                    }
                                }
                                pa_stream_drop(s);

                                if (maxPeak > AUDIBLE_PEAK_THRESHOLD)
                                {
                                    st->lastAudibleAt = std::chrono::steady_clock::now();
                                    if (!st->audible)
                                    {
                                        st->audible = true;
                                        st->client->_outputAudible.store(true);
                                        st->client->_onOutputAudibleChangedEvent.FireEvent(true);
                                    }
                                }
                            }
                        },
                        &state);

                    pa_buffer_attr attr{};
                    attr.maxlength = static_cast<uint32_t>(-1);
                    attr.fragsize = sizeof(float);

                    const auto flags = static_cast<pa_stream_flags_t>(
                        PA_STREAM_PEAK_DETECT |
                        PA_STREAM_DONT_INHIBIT_AUTO_SUSPEND |
                        PA_STREAM_ADJUST_LATENCY |
                        PA_STREAM_DONT_MOVE);

                    if (pa_stream_connect_record(stream, monitorSource.c_str(), &attr, flags) == 0)
                    {
                        Logger::Info("PulseAudioClient: output digital-silence monitor attached to %s",
                                     monitorSource.c_str());
                        while (!_peakStop.load())
                        {
                            int dispatched = 0;
                            while (!_peakStop.load())
                            {
                                dispatched = pa_mainloop_iterate(peakMl, 0, nullptr);
                                if (dispatched <= 0)
                                    break;
                            }
                            if (dispatched < 0)
                                break;

                            const auto ctxState = pa_context_get_state(peakCtx);
                            const auto stState = pa_stream_get_state(stream);
                            if (ctxState == PA_CONTEXT_FAILED || ctxState == PA_CONTEXT_TERMINATED ||
                                stState == PA_STREAM_FAILED || stState == PA_STREAM_TERMINATED)
                            {
                                break;
                            }

                            if (state.audible &&
                                (std::chrono::steady_clock::now() - state.lastAudibleAt) >= SILENCE_HOLD)
                            {
                                state.audible = false;
                                _outputAudible.store(false);
                                _onOutputAudibleChangedEvent.FireEvent(false);
                            }

                            std::this_thread::sleep_for(std::chrono::milliseconds(50));
                        }
                    }
                    else
                    {
                        Logger::Debug("PulseAudioClient: failed to attach peak monitor to %s",
                                      monitorSource.c_str());
                    }

                    pa_stream_set_read_callback(stream, nullptr, nullptr);
                    pa_stream_disconnect(stream);
                    pa_stream_unref(stream);
                }
            }

            pa_context_disconnect(peakCtx);
            pa_context_unref(peakCtx);
            pa_mainloop_free(peakMl);

            // Brief pause before retrying if the sink was recreated (e.g. profile change).
            for (int i = 0; i < 10 && !_peakStop.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }

    std::string PulseAudioClient::DescribeSinkInput(uint32_t index) const
    {
        std::lock_guard<std::mutex> lock(_sinkInputsMutex);
        auto it = _sinkInputs.find(index);
        if (it == _sinkInputs.end())
            return "unknown";
        const auto& s = it->second;
        return "app=" + s.applicationName + ", bin=" + s.processBinary + ", media=" + s.mediaName;
    }

    bool PulseAudioClient::HasActiveCaptureForCard(const std::string& cardName)
    {
        TemporaryPulseConnection connection{};
        if (!connection.Connect("MagicPodsCore-CaptureCheck"))
            return false;

        struct SourceData
        {
            const std::string& CardName;
            std::vector<uint32_t> SourceIndexes{};
        } sourceData{cardName};

        auto srcOp = pa_context_get_source_info_list(
            connection.Context,
            [](pa_context*, const pa_source_info* info, int eol, void* userdata)
            {
                if (eol || !info)
                    return;
                auto& data = *static_cast<SourceData*>(userdata);
                const char* devName = info->proplist ? pa_proplist_gets(info->proplist, "device.name") : nullptr;
                const std::string_view name = info->name ? std::string_view{info->name} : std::string_view{};
                const bool matchesCard = (devName && data.CardName == devName) ||
                                         name.find("magicpods") != std::string_view::npos;
                if (matchesCard && info->monitor_of_sink == PA_INVALID_INDEX)
                    data.SourceIndexes.push_back(info->index);
            },
            &sourceData);

        if (!connection.Wait(srcOp) || sourceData.SourceIndexes.empty())
            return false;

        struct OutputData
        {
            const std::vector<uint32_t>& Sources;
            bool Active{false};
        } outputData{sourceData.SourceIndexes, false};

        auto outOp = pa_context_get_source_output_info_list(
            connection.Context,
            [](pa_context*, const pa_source_output_info* info, int eol, void* userdata)
            {
                if (eol || !info || info->corked || info->mute)
                    return;
                auto& data = *static_cast<OutputData*>(userdata);
                if (std::find(data.Sources.begin(), data.Sources.end(), info->source) != data.Sources.end())
                    data.Active = true;
            },
            &outputData);

        if (!connection.Wait(outOp))
            return false;
        return outputData.Active;
    }

    void PulseAudioClient::UpdateSinkInput(const pa_sink_input_info* info, bool fromSeed)
    {
        if (!info)
            return;

        SinkInputInfo entry{};
        entry.index = info->index;
        entry.sink = info->sink;
        entry.hasClient = info->client != PA_INVALID_INDEX;
        entry.corked = info->corked != 0;
        entry.muted = info->mute != 0;
        if (info->proplist)
        {
            if (const char* pidStr = pa_proplist_gets(info->proplist, PA_PROP_APPLICATION_PROCESS_ID))
            {
                try { entry.processId = std::stoi(pidStr); } catch (const std::exception&) { entry.processId = 0; }
            }
            if (const char* app = pa_proplist_gets(info->proplist, PA_PROP_APPLICATION_NAME))
                entry.applicationName = app;
            if (const char* role = pa_proplist_gets(info->proplist, PA_PROP_MEDIA_ROLE))
                entry.mediaRole = role;
            if (const char* bin = pa_proplist_gets(info->proplist, PA_PROP_APPLICATION_PROCESS_BINARY))
                entry.processBinary = bin;
            if (const char* media = pa_proplist_gets(info->proplist, PA_PROP_MEDIA_NAME))
                entry.mediaName = media;
            if (const char* node = pa_proplist_gets(info->proplist, "node.name"))
                entry.nodeName = node;
        }

        const uint32_t streamIndex = entry.index;
        const bool nowTrigger = IsAutoSwitchTriggerStream(entry);
        bool streamJustStarted = false;
        bool changed = false;
        bool nowActive = false;
        {
            std::lock_guard<std::mutex> lock(_sinkInputsMutex);
            auto it = _sinkInputs.find(streamIndex);
            const bool wasTrigger = (it != _sinkInputs.end()) && IsAutoSwitchTriggerStream(it->second);
            streamJustStarted = !fromSeed && !wasTrigger && nowTrigger;

            _sinkInputs[streamIndex] = std::move(entry);
            nowActive = std::any_of(_sinkInputs.begin(), _sinkInputs.end(), [](const auto& kv) {
                return IsAutoSwitchTriggerStream(kv.second);
            });
            if (nowActive != _playbackActive)
            {
                _playbackActive = nowActive;
                changed = true;
            }
        }

        if (changed)
            _onPlaybackActiveChangedEvent.FireEvent(nowActive);
        if (streamJustStarted)
            _onPlaybackStreamStartedEvent.FireEvent(streamIndex);
    }

    void PulseAudioClient::RemoveSinkInput(uint32_t index)
    {
        bool changed = false;
        bool nowActive = false;
        {
            std::lock_guard<std::mutex> lock(_sinkInputsMutex);
            if (_sinkInputs.erase(index) == 0)
                return;
            nowActive = std::any_of(_sinkInputs.begin(), _sinkInputs.end(), [](const auto& kv) {
                return IsAutoSwitchTriggerStream(kv.second);
            });
            if (nowActive != _playbackActive)
            {
                _playbackActive = nowActive;
                changed = true;
            }
        }

        if (changed)
            _onPlaybackActiveChangedEvent.FireEvent(nowActive);
    }

    std::string PulseAudioClient::GetNameFromMac(const std::string &mac)
    {
        std::string name = mac;
        std::replace(name.begin(), name.end(), ':', '_');
        std::transform(name.begin(), name.end(), name.begin(),
               [](unsigned char c){ return std::toupper(c); });

        return "bluez_card." + name;
    }

    void PulseAudioClient::MainLoop()
    {
        while(!stop){
            int retval = 0;
            pa_mainloop_iterate(ml, 1, &retval);
        }
    }

    bool PulseAudioClient::WaitReady(std::chrono::milliseconds timeout)
    {
        const auto start = std::chrono::steady_clock::now();
        while (true) {
            pa_mainloop_iterate(ml, 1, nullptr);
            const auto st = pa_context_get_state(ctx);
            if (st == PA_CONTEXT_READY) return true;
            if (st == PA_CONTEXT_FAILED || st == PA_CONTEXT_TERMINATED) return false;
            if (std::chrono::steady_clock::now() - start > timeout) return false;
        }
    }
    void PulseAudioClient::StopLoop()
    {
        if (!ready.load() || !ctx || !ml) return;
        stop.store(true);
        pa_mainloop_wakeup(ml);
        if (th.joinable()) th.join();
        Free();
    }

    void PulseAudioClient::Free()
    {
        if (ctx)
        {
            //pa_context_set_subscribe_callback(ctx, nullptr, nullptr);
            //pa_context_subscribe(ctx, PA_SUBSCRIPTION_MASK_NULL, nullptr, nullptr);
            
            pa_context_disconnect(ctx);
            pa_context_unref(ctx);
            ctx = nullptr;
        }
        if (ml)
        {
            pa_mainloop_free(ml);
            ml = nullptr;
        }
        ready.store(false);
    }
}
