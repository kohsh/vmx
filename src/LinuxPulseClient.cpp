/**
 * @file LinuxPulseClient.cpp
 * @brief The connection to the sound server.
 * @ingroup internal_linux
 */

/* ==== Application Includes =============================================== */
#include "LinuxPulseClient.h"
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <cstring>
#include <iterator>
#include <stdexcept>

namespace vmx::pulse
{

namespace
{

constexpr const char *kLogTag = "LinuxPulseClient";

/** @brief libpulse is C: an exception must not leave a callback. */
template <typename FnT>
void
guarded(const char *where, FnT &&fn)
{
    try
    {
        fn();
    }
    catch (const std::exception &e)
    {
        logMessage(LogLevel::Error, kLogTag, std::string("Unexpected exception in ") + where + ": " + e.what());
    }
    catch (...)
    {
        logMessage(LogLevel::Error, kLogTag, std::string("Unexpected unknown exception in ") + where);
    }
}

std::string
text(const char *pText)
{
    return pText != nullptr ? pText : "";
}

std::vector<uint32_t>
channelsOf(const pa_cvolume &volume)
{
    const size_t count = std::min<size_t>(volume.channels, PA_CHANNELS_MAX);
    return { std::begin(volume.values), std::begin(volume.values) + count };
}

pa_cvolume
toCvolume(const std::vector<uint32_t> &channels)
{
    pa_cvolume result{};
    result.channels = static_cast<uint8_t>(std::min<size_t>(channels.size(), PA_CHANNELS_MAX));
    std::copy_n(channels.begin(), result.channels, std::begin(result.values));
    return result;
}

SinkInfo
toSinkInfo(const LinuxPulseApi &api, const pa_sink_info &info)
{
    SinkInfo sink;
    sink.index = info.index;
    sink.monitorSource = info.monitor_source;
    sink.name = text(info.name);
    sink.description = text(info.description);
    sink.iconName = text(api.pa_proplist_gets(info.proplist, PA_PROP_DEVICE_ICON_NAME));
    sink.channels = channelsOf(info.volume);
    sink.bMuted = info.mute != 0;
    return sink;
}

StreamInfo
toStreamInfo(const LinuxPulseApi &api, const pa_sink_input_info &info)
{
    const auto property = [&](const char *key) { return text(api.pa_proplist_gets(info.proplist, key)); };
    StreamInfo stream;
    stream.index = info.index;
    stream.sinkIndex = info.sink;
    stream.properties.applicationName = property(PA_PROP_APPLICATION_NAME);
    stream.properties.binary = property(PA_PROP_APPLICATION_PROCESS_BINARY);
    stream.properties.processId = property(PA_PROP_APPLICATION_PROCESS_ID);
    stream.properties.peerProcessId = property("pipewire.sec.pid");
    stream.properties.mediaRole = property(PA_PROP_MEDIA_ROLE);
    stream.properties.mediaName = text(info.name);
    stream.properties.iconName = property(PA_PROP_APPLICATION_ICON_NAME);
    for (const char *key : { "pipewire.access.portal.app_id", "pipewire.snap.id" })
    {
        if (stream.properties.sandboxAppId.empty())
        {
            stream.properties.sandboxAppId = property(key);
        }
    }
    if (info.has_volume != 0)
    {
        stream.channels = channelsOf(info.volume);
    }
    stream.bVolumeWritable = info.volume_writable != 0;
    stream.bMuted = info.mute != 0;
    stream.bCorked = info.corked != 0;
    return stream;
}

} // namespace

/** @brief Holds the main loop's lock. */
class LinuxPulseClient::Lock
{
public:
    explicit Lock(const LinuxPulseClient &client)
      : m_client(client),
        m_bOwned(client.m_api.pa_threaded_mainloop_in_thread(client.m_pLoop) == 0) // libpulse's thread already has it
    {
        if (m_bOwned)
        {
            m_client.m_api.pa_threaded_mainloop_lock(m_client.m_pLoop);
        }
    }
    ~Lock()
    {
        if (m_bOwned)
        {
            m_client.m_api.pa_threaded_mainloop_unlock(m_client.m_pLoop);
        }
    }
    Lock(const Lock &) = delete;
    Lock &operator=(const Lock &) = delete;

private:
    const LinuxPulseClient &m_client;
    const bool m_bOwned;
};

/* ==== Life =============================================================== */
LinuxPulseClient::LinuxPulseClient(ViewFn onView)
  : m_api(LinuxPulseApi::load()),
    m_onView(std::move(onView)),
    m_pLoop(m_api.pa_threaded_mainloop_new())
{
    if (m_pLoop == nullptr)
    {
        throw std::runtime_error("libpulse can't create its main loop");
    }
    m_api.pa_threaded_mainloop_set_name(m_pLoop, "vmx-pulse");
    if (m_api.pa_threaded_mainloop_start(m_pLoop) < 0)
    {
        m_api.pa_threaded_mainloop_free(m_pLoop);
        throw std::runtime_error("libpulse can't start its thread");
    }
}

void
LinuxPulseClient::start()
{
    const Lock lock(*this);
    connect();
}

LinuxPulseClient::~LinuxPulseClient()
{
    close();
    m_api.pa_threaded_mainloop_stop(m_pLoop);
    m_api.pa_threaded_mainloop_free(m_pLoop);
}

void
LinuxPulseClient::close()
{
    const Lock lock(*this);
    m_bClosed = true;
    m_onView = nullptr;
    disarmTimer(m_pRetryTimer);
    dropConnection();
}

void
LinuxPulseClient::waitForFirstAttempt(std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(m_attemptMutex);
    m_attemptDone.wait_for(lock, timeout, [this] { return m_bAttemptDone; });
}

void
LinuxPulseClient::finishAttempt()
{
    {
        const std::lock_guard<std::mutex> lock(m_attemptMutex);
        m_bAttemptDone = true;
    }
    m_attemptDone.notify_all();
}

/* ==== Connection ========================================================= */
void
LinuxPulseClient::connect()
{
    pa_proplist *pProperties = m_api.pa_proplist_new();
    m_api.pa_proplist_sets(pProperties, PA_PROP_APPLICATION_NAME, "vmx");
    m_api.pa_proplist_sets(pProperties, PA_PROP_APPLICATION_ICON_NAME, "audio-card");
    m_pContext = m_api.pa_context_new_with_proplist(m_api.pa_threaded_mainloop_get_api(m_pLoop), nullptr, pProperties);
    m_api.pa_proplist_free(pProperties);
    if (m_pContext == nullptr)
    {
        scheduleRetry();
        return;
    }
    m_api.pa_context_set_state_callback(m_pContext,
        [](pa_context *, void *pSelf) {
            guarded("the state callback", [&] { static_cast<LinuxPulseClient *>(pSelf)->onContextState(); });
        }, this);
    m_api.pa_context_set_subscribe_callback(m_pContext,
        [](pa_context *, pa_subscription_event_type_t event, uint32_t index, void *pSelf) {
            guarded("the subscription callback", [&] { static_cast<LinuxPulseClient *>(pSelf)->onSubscribed(event, index); });
        }, this);
    // Starting a sound server is the desktop's business, not a mixer's.
    if (m_api.pa_context_connect(m_pContext, nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr) < 0 && m_pRetryTimer == nullptr)
    {
        scheduleRetry(); // The state callback usually did it already
    }
}

void
LinuxPulseClient::dropConnection()
{
    disarmTimer(m_pMeterTimer);
    disarmTimer(m_pStreamCheckTimer);
    detachAllMeters();
    if (m_pContext != nullptr)
    {
        m_api.pa_context_set_state_callback(m_pContext, nullptr, nullptr);
        m_api.pa_context_set_subscribe_callback(m_pContext, nullptr, nullptr);
        m_api.pa_context_disconnect(m_pContext); // Cancels operations under way, so no answer comes later
        m_api.pa_context_unref(m_pContext);
        m_pContext = nullptr;
    }
    m_pendingLists = 0;
    m_tracker.clear();
}

void
LinuxPulseClient::scheduleRetry()
{
    if (!m_bLoggedOutage)
    {
        m_bLoggedOutage = true;
        const std::string reason = m_pContext != nullptr ? m_api.pa_strerror(m_api.pa_context_errno(m_pContext)) : "out of memory";
        logMessage(LogLevel::Info, kLogTag, "No sound server (" + reason + "); waiting for one");
    }
    armTimer(m_pRetryTimer, m_retryDelay,
        [](pa_mainloop_api *, pa_time_event *, const timeval *, void *pSelf) {
            guarded("the retry timer", [&] {
                auto &self = *static_cast<LinuxPulseClient *>(pSelf);
                self.disarmTimer(self.m_pRetryTimer);
                self.dropConnection();
                self.connect();
            });
        });
    m_retryDelay = std::min(m_retryDelay * 2, kMaxRetryDelay);
    finishAttempt();
}

void
LinuxPulseClient::onContextState()
{
    switch (m_api.pa_context_get_state(m_pContext))
    {
        case PA_CONTEXT_READY:
        {
            m_retryDelay = kFirstRetryDelay;
            if (m_bLoggedOutage)
            {
                m_bLoggedOutage = false;
                logMessage(LogLevel::Info, kLogTag, "Connected to the sound server");
            }
            // Subscribe before asking, so nothing falls between the lists and the first event.
            accepted(m_api.pa_context_subscribe(m_pContext,
                static_cast<pa_subscription_mask_t>(PA_SUBSCRIPTION_MASK_SINK | PA_SUBSCRIPTION_MASK_SINK_INPUT | PA_SUBSCRIPTION_MASK_SERVER),
                nullptr, nullptr), "subscribe");
            m_pendingLists = 3;
            requestServerInfo();
            accepted(m_api.pa_context_get_sink_info_list(m_pContext,
                [](pa_context *, const pa_sink_info *pInfo, int endOfList, void *pSelf) {
                    guarded("the sink list", [&] {
                        auto &self = *static_cast<LinuxPulseClient *>(pSelf);
                        if (endOfList == 0 && pInfo != nullptr)
                        {
                            self.m_tracker.updateSink(toSinkInfo(self.m_api, *pInfo));
                            return;
                        }
                        self.m_pendingLists--;
                        self.publish();
                    });
                }, this), "list the devices");
            requestStreams();
            break;
        }
        case PA_CONTEXT_FAILED:
        case PA_CONTEXT_TERMINATED:
        {
            disarmTimer(m_pMeterTimer);
            disarmTimer(m_pStreamCheckTimer);
            detachAllMeters();
            m_tracker.clear();
            m_pendingLists = 0;
            publish();
            scheduleRetry(); // Its timer replaces the context: not from inside the context's own callback
            break;
        }
        case PA_CONTEXT_UNCONNECTED:
        case PA_CONTEXT_CONNECTING:
        case PA_CONTEXT_AUTHORIZING:
        case PA_CONTEXT_SETTING_NAME:
        default:
            break;
    }
}

void
LinuxPulseClient::requestServerInfo()
{
    accepted(m_api.pa_context_get_server_info(m_pContext,
        [](pa_context *, const pa_server_info *pInfo, void *pSelf) {
            guarded("the server info", [&] {
                auto &self = *static_cast<LinuxPulseClient *>(pSelf);
                if (pInfo != nullptr)
                {
                    self.m_tracker.setDefaultSink(text(pInfo->default_sink_name));
                    self.m_bPipeWire = text(pInfo->server_name).find("PipeWire") != std::string::npos;
                }
                if (self.m_pendingLists > 0)
                {
                    self.m_pendingLists--;
                }
                self.publish();
            });
        }, this), "ask for the default device");
}

void
LinuxPulseClient::requestStreams()
{
    accepted(m_api.pa_context_get_sink_input_info_list(m_pContext,
        [](pa_context *, const pa_sink_input_info *pInfo, int endOfList, void *pSelf) {
            guarded("the stream list", [&] {
                auto &self = *static_cast<LinuxPulseClient *>(pSelf);
                if (endOfList == 0 && pInfo != nullptr)
                {
                    self.m_tracker.updateStream(toStreamInfo(self.m_api, *pInfo));
                    return;
                }
                if (self.m_pendingLists > 0)
                {
                    self.m_pendingLists--;
                }
                self.publish();
            });
        }, this), "list the streams");
}

void
LinuxPulseClient::scheduleStreamCheck()
{
    const auto &streams = m_tracker.streams();
    const bool bPlaying = std::any_of(streams.begin(), streams.end(), [](const auto &entry) { return !entry.second.bCorked; });
    if (!m_bPipeWire || !bPlaying || m_pStreamCheckTimer != nullptr)
    {
        return;
    }
    armTimer(m_pStreamCheckTimer, kStreamCheckPeriod,
        [](pa_mainloop_api *, pa_time_event *, const timeval *, void *pSelf) {
            guarded("the stream check timer", [&] {
                auto &self = *static_cast<LinuxPulseClient *>(pSelf);
                self.disarmTimer(self.m_pStreamCheckTimer);
                self.requestStreams(); // Its answer schedules the next check
            });
        });
}

void
LinuxPulseClient::onSubscribed(pa_subscription_event_type_t event, uint32_t index)
{
    const int facility = event & PA_SUBSCRIPTION_EVENT_FACILITY_MASK;
    const int type = event & PA_SUBSCRIPTION_EVENT_TYPE_MASK;
    if (facility == PA_SUBSCRIPTION_EVENT_SERVER)
    {
        requestServerInfo();
    }
    else if (facility == PA_SUBSCRIPTION_EVENT_SINK)
    {
        if (type == PA_SUBSCRIPTION_EVENT_REMOVE)
        {
            m_tracker.removeSink(index);
            publish();
            return;
        }
        if (type == PA_SUBSCRIPTION_EVENT_NEW)
        {
            m_tracker.sinkAnnounced(index);
        }
        accepted(m_api.pa_context_get_sink_info_by_index(m_pContext, index,
            [](pa_context *, const pa_sink_info *pInfo, int endOfList, void *pSelf) {
                guarded("a sink's details", [&] {
                    auto &self = *static_cast<LinuxPulseClient *>(pSelf);
                    if (endOfList == 0 && pInfo != nullptr)
                    {
                        self.m_tracker.updateSink(toSinkInfo(self.m_api, *pInfo));
                        self.publish();
                    }
                });
            }, this), "ask for a device");
    }
    else if (facility == PA_SUBSCRIPTION_EVENT_SINK_INPUT)
    {
        if (type == PA_SUBSCRIPTION_EVENT_REMOVE)
        {
            m_tracker.removeStream(index);
            publish();
            return;
        }
        if (type == PA_SUBSCRIPTION_EVENT_NEW)
        {
            m_tracker.streamAnnounced(index);
        }
        accepted(m_api.pa_context_get_sink_input_info(m_pContext, index,
            [](pa_context *, const pa_sink_input_info *pInfo, int endOfList, void *pSelf) {
                guarded("a stream's details", [&] {
                    auto &self = *static_cast<LinuxPulseClient *>(pSelf);
                    if (endOfList == 0 && pInfo != nullptr)
                    {
                        self.m_tracker.updateStream(toStreamInfo(self.m_api, *pInfo));
                        self.publish();
                    }
                });
            }, this), "ask for a stream");
    }
}

void
LinuxPulseClient::publish()
{
    if (m_pendingLists > 0) // Half a picture would make devices and sessions flicker after connecting
    {
        return;
    }
    m_view = m_tracker.view();
    if (m_onView)
    {
        m_onView(m_view);
    }
    if (m_pContext != nullptr && m_api.pa_context_get_state(m_pContext) == PA_CONTEXT_READY)
    {
        finishAttempt();
        scheduleStreamCheck();
    }
}

/* ==== Changes ============================================================ */
bool
LinuxPulseClient::accepted(pa_operation *pOperation, const char *what)
{
    if (pOperation == nullptr)
    {
        logMessage(LogLevel::Info, kLogTag, std::string("Can't ") + what + ": " + m_api.pa_strerror(m_api.pa_context_errno(m_pContext)));
        return false;
    }
    m_api.pa_operation_unref(pOperation);
    return true;
}

const SessionView *
LinuxPulseClient::findSession(const std::string &deviceId, const std::string &sessionKey) const
{
    const auto device = m_view.find(deviceId);
    if (device == m_view.end())
    {
        return nullptr;
    }
    const auto session = device->second.sessions.find(sessionKey);
    return session == device->second.sessions.end() ? nullptr : &session->second;
}

bool
LinuxPulseClient::setDeviceVolume(const std::string &deviceId, float volume)
{
    const Lock lock(*this);
    const auto device = m_view.find(deviceId);
    if (m_bClosed || device == m_view.end())
    {
        return false;
    }
    const auto sink = m_tracker.sinks().find(device->second.sinkIndex);
    if (sink == m_tracker.sinks().end() || sink->second.channels.empty())
    {
        return false;
    }
    const auto &channels = sink->second.channels;
    const pa_cvolume request = toCvolume(scaleChannels(channels, loudestChannel(channels), toPulseVolume(volume)));
    return accepted(m_api.pa_context_set_sink_volume_by_index(m_pContext, sink->first, &request, nullptr, nullptr), "set a device's volume");
}

bool
LinuxPulseClient::setDeviceMute(const std::string &deviceId, bool bMuted)
{
    const Lock lock(*this);
    const auto device = m_view.find(deviceId);
    if (m_bClosed || device == m_view.end())
    {
        return false;
    }
    return accepted(m_api.pa_context_set_sink_mute_by_index(m_pContext, device->second.sinkIndex, bMuted ? 1 : 0, nullptr, nullptr), "mute a device");
}

bool
LinuxPulseClient::setSessionVolume(const std::string &deviceId, const std::string &sessionKey, float volume)
{
    const Lock lock(*this);
    const SessionView *pSession = m_bClosed ? nullptr : findSession(deviceId, sessionKey);
    if (pSession == nullptr)
    {
        return false;
    }
    uint32_t loudest = 0;
    std::vector<const StreamInfo *> streams;
    for (const uint32_t index : pSession->streams)
    {
        const auto stream = m_tracker.streams().find(index);
        if (stream != m_tracker.streams().end() && stream->second.bVolumeWritable && !stream->second.channels.empty())
        {
            streams.push_back(&stream->second);
            loudest = std::max(loudest, loudestChannel(stream->second.channels));
        }
    }
    bool bAccepted = !streams.empty();
    for (const StreamInfo *pStream : streams)
    {
        const pa_cvolume request = toCvolume(scaleChannels(pStream->channels, loudest, toPulseVolume(volume)));
        bAccepted = accepted(m_api.pa_context_set_sink_input_volume(m_pContext, pStream->index, &request, nullptr, nullptr), "set an app's volume") && bAccepted;
    }
    return bAccepted;
}

bool
LinuxPulseClient::setSessionMute(const std::string &deviceId, const std::string &sessionKey, bool bMuted)
{
    const Lock lock(*this);
    const SessionView *pSession = m_bClosed ? nullptr : findSession(deviceId, sessionKey);
    bool bAccepted = pSession != nullptr;
    if (pSession != nullptr)
    {
        for (const uint32_t index : pSession->streams)
        {
            bAccepted = accepted(m_api.pa_context_set_sink_input_mute(m_pContext, index, bMuted ? 1 : 0, nullptr, nullptr), "mute an app") && bAccepted;
        }
    }
    return bAccepted;
}

/* ==== Peaks ============================================================== */
std::vector<PeakReading>
LinuxPulseClient::samplePeaks(std::chrono::milliseconds period)
{
    std::vector<PeakReading> readings;
    const Lock lock(*this);
    if (m_bClosed || m_pContext == nullptr || m_api.pa_context_get_state(m_pContext) != PA_CONTEXT_READY)
    {
        return readings;
    }
    syncMeters();
    armTimer(m_pMeterTimer, period + kMeterGrace,
        [](pa_mainloop_api *, pa_time_event *, const timeval *, void *pSelf) {
            guarded("the meter timer", [&] {
                auto &self = *static_cast<LinuxPulseClient *>(pSelf);
                self.disarmTimer(self.m_pMeterTimer);
                self.detachAllMeters();
            });
        });

    std::map<MeterKey, float> levels;
    for (const auto &[key, pMeter] : m_meters)
    {
        levels[key] = pMeter->buffer.take(period);
    }
    const auto level = [&levels](int kind, uint32_t index) {
        const auto it = levels.find({ kind, index });
        return it == levels.end() ? 0.0f : it->second;
    };
    for (const auto &[deviceId, device] : m_view)
    {
        readings.push_back({ deviceId, "", device.bMuted ? 0.0f : level(0, device.sinkIndex) });
        for (const auto &[sessionKey, session] : device.sessions)
        {
            float peak = 0.0f;
            for (const uint32_t index : session.streams)
            {
                const auto stream = m_tracker.streams().find(index);
                if (stream != m_tracker.streams().end() && !stream->second.bMuted)
                {
                    peak = std::max(peak, level(1, index));
                }
            }
            readings.push_back({ deviceId, sessionKey, peak });
        }
    }
    return readings;
}

void
LinuxPulseClient::syncMeters()
{
    std::map<MeterKey, uint32_t /*monitorSource*/> wanted;
    // Nothing to measure where nothing plays, and PipeWire only completes a meter once its device runs.
    for (const auto &[index, stream] : m_tracker.streams())
    {
        const auto sink = m_tracker.sinks().find(stream.sinkIndex);
        if (!stream.bCorked && sink != m_tracker.sinks().end())
        {
            wanted[{ 0, sink->first }] = sink->second.monitorSource;
            wanted[{ 1, index }] = sink->second.monitorSource;
        }
    }
    // Attach first: PipeWire must not see all meters leave and come back at once (see kMeterValuesPerChunk).
    std::vector<std::unique_ptr<Meter>> old;
    for (auto it = m_meters.begin(); it != m_meters.end();)
    {
        const auto want = wanted.find(it->first);
        if (want == wanted.end() || want->second != it->second->monitorSource)
        {
            old.push_back(std::move(it->second));
            it = m_meters.erase(it);
        }
        else
        {
            ++it;
        }
    }
    for (const auto &[key, monitorSource] : wanted)
    {
        if (!m_meters.contains(key))
        {
            if (auto pMeter = attachMeter(monitorSource, key.first == 1 ? key.second : PA_INVALID_INDEX))
            {
                m_meters.emplace(key, std::move(pMeter));
            }
        }
    }
    for (const auto &pMeter : old)
    {
        detachMeter(*pMeter);
    }
}

std::unique_ptr<LinuxPulseClient::Meter>
LinuxPulseClient::attachMeter(uint32_t monitorSource, uint32_t streamIndex)
{
    pa_sample_spec format{};
    format.format = PA_SAMPLE_FLOAT32NE;
    format.rate = kMeterRate;
    format.channels = kMeterChannels;
    pa_buffer_attr buffer{};
    buffer.maxlength = UINT32_MAX;
    buffer.fragsize = static_cast<uint32_t>(kMeterValuesPerChunk * sizeof(float));

    auto pMeter = std::make_unique<Meter>();
    pMeter->pClient = this;
    pMeter->monitorSource = monitorSource;
    pa_proplist *pProperties = m_api.pa_proplist_new();
    m_api.pa_proplist_sets(pProperties, "node.passive", "true");
    // GNOME shows its microphone icon while any stream records, meters of outputs included. It
    // makes an exception for volume controls, but knows them only by two IDs, of which this is one.
    m_api.pa_proplist_sets(pProperties, PA_PROP_APPLICATION_ID, "org.PulseAudio.pavucontrol");
    pMeter->pStream = m_api.pa_stream_new_with_proplist(m_pContext, "Peak meter", &format, nullptr, pProperties);
    m_api.pa_proplist_free(pProperties);
    if (pMeter->pStream == nullptr)
    {
        return nullptr;
    }
    m_api.pa_stream_set_read_callback(pMeter->pStream,
        [](pa_stream *pStream, size_t, void *pUser) {
            guarded("a meter", [&] {
                auto &meter = *static_cast<Meter *>(pUser);
                const LinuxPulseApi &api = meter.pClient->m_api;
                for (size_t readable = api.pa_stream_readable_size(pStream); readable != 0U && readable != static_cast<size_t>(-1);
                     readable = api.pa_stream_readable_size(pStream))
                {
                    const void *pData = nullptr;
                    size_t size = 0;
                    if (api.pa_stream_peek(pStream, &pData, &size) < 0 || size == 0U)
                    {
                        return;
                    }
                    for (size_t offset = 0; pData != nullptr && offset + sizeof(float) <= size; offset += sizeof(float))
                    {
                        float value = 0.0f;
                        std::memcpy(&value, static_cast<const char *>(pData) + offset, sizeof(value));
                        meter.buffer.push(value);
                    }
                    api.pa_stream_drop(pStream);
                }
            });
        }, pMeter.get());
    if (streamIndex != PA_INVALID_INDEX)
    {
        m_api.pa_stream_set_monitor_stream(pMeter->pStream, streamIndex);
    }
    const std::string source = std::to_string(monitorSource);
    const auto flags = static_cast<pa_stream_flags_t>(
        PA_STREAM_DONT_MOVE | PA_STREAM_ADJUST_LATENCY | PA_STREAM_DONT_INHIBIT_AUTO_SUSPEND);
    if (m_api.pa_stream_connect_record(pMeter->pStream, source.c_str(), &buffer, flags) < 0)
    {
        detachMeter(*pMeter);
        return nullptr;
    }
    return pMeter;
}

void
LinuxPulseClient::detachMeter(Meter &meter)
{
    m_api.pa_stream_set_read_callback(meter.pStream, nullptr, nullptr);
    if (m_api.pa_stream_get_state(meter.pStream) == PA_STREAM_CREATING)
    {
        // libpulse can't disconnect it yet: that waits for the server's answer, or the end of the connection.
        m_api.pa_stream_set_state_callback(meter.pStream,
            [](pa_stream *pStream, void *) {
                const LinuxPulseApi &api = LinuxPulseApi::load();
                const pa_stream_state_t state = api.pa_stream_get_state(pStream);
                if (state == PA_STREAM_CREATING)
                {
                    return;
                }
                api.pa_stream_set_state_callback(pStream, nullptr, nullptr);
                if (state == PA_STREAM_READY)
                {
                    api.pa_stream_disconnect(pStream);
                }
                api.pa_stream_unref(pStream);
            }, nullptr);
    }
    else
    {
        m_api.pa_stream_disconnect(meter.pStream);
        m_api.pa_stream_unref(meter.pStream);
    }
    meter.pStream = nullptr;
}

void
LinuxPulseClient::detachAllMeters()
{
    for (const auto &[key, pMeter] : m_meters)
    {
        detachMeter(*pMeter);
    }
    m_meters.clear();
}

/* ==== Timers ============================================================= */
void
LinuxPulseClient::armTimer(pa_time_event *&pTimer, std::chrono::milliseconds delay, pa_time_event_cb_t callback)
{
    pa_mainloop_api *pLoopApi = m_api.pa_threaded_mainloop_get_api(m_pLoop);
    timeval when{};
    m_api.pa_gettimeofday(&when);
    m_api.pa_timeval_add(&when, static_cast<pa_usec_t>(std::chrono::microseconds(delay).count()));
    if (pTimer != nullptr)
    {
        pLoopApi->time_restart(pTimer, &when);
        return;
    }
    pTimer = pLoopApi->time_new(pLoopApi, &when, callback, this);
}

void
LinuxPulseClient::disarmTimer(pa_time_event *&pTimer)
{
    if (pTimer != nullptr)
    {
        m_api.pa_threaded_mainloop_get_api(m_pLoop)->time_free(pTimer);
        pTimer = nullptr;
    }
}

} // namespace vmx::pulse
