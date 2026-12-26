/**
 * @file PulseObjectTracker.h
 * @brief Turns what the sound server reports into devices and one session per app.
 * @ingroup internal_linux
 *
 * Free of libpulse and of Linux, so its tests and fuzz target run on every platform.
 */

#pragma once

/* ==== Application Includes =============================================== */
#include "PulseStreamPolicy.h"

/* ==== Standard Library Includes ========================================== */
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace vmx::pulse
{

/** @brief A sink (output device) as the server describes it. @ingroup internal_linux */
struct SinkInfo
{
    uint32_t index = 0;
    uint32_t monitorSource = 0; ///< The source that carries what the sink plays
    std::string name;           ///< Unique and stable over restarts
    std::string description;    ///< For people
    std::string iconName;
    std::vector<uint32_t> channels; ///< Volume of each channel
    bool bMuted = false;
};

/** @brief A sink input (playing stream) as the server describes it. @ingroup internal_linux */
struct StreamInfo
{
    uint32_t index = 0;
    uint32_t sinkIndex = 0;
    StreamProperties properties;
    std::vector<uint32_t> channels; ///< Volume of each channel; empty if the stream has none
    bool bVolumeWritable = true;
    bool bMuted = false;
    bool bCorked = false; ///< Paused
};

/** @brief One app on one device. @ingroup internal_linux */
struct SessionView
{
    AppIdentity app;
    std::vector<uint32_t> streams; ///< Indexes of its sink inputs, ascending; never empty
    float volume = 0.0f;           ///< The loudest stream's
    bool bMuted = false;           ///< All streams are
    bool bActive = false;          ///< Any stream plays
    bool bWritable = false;        ///< Any stream's volume can be set

    bool operator==(const SessionView &) const = default;
};

/** @brief One device and its sessions. @ingroup internal_linux */
struct DeviceView
{
    uint32_t sinkIndex = 0;
    std::string name;
    std::string iconName;
    float volume = 0.0f;
    bool bMuted = false;
    bool bDefault = false;
    std::map<std::string /*key*/, SessionView> sessions;

    bool operator==(const DeviceView &) const = default;
};

/** @brief Everything vmx shows, by device ID. @ingroup internal_linux */
using MixerView = std::map<std::string /*deviceId*/, DeviceView>;

/**
 * @brief Knows the server's sinks and streams, and builds the MixerView from them.
 * @ingroup internal_linux
 *
 * The server only says that object 42 changed; the details arrive later, in an answer.
 * An answer about an object that was removed meanwhile is dropped. Streams may arrive
 * before their sink: they show up once it is known. Not thread-safe.
 */
class PulseObjectTracker
{
public: /* Methods */
    /** @brief Forgets everything, as when the connection is lost. */
    void clear()
    {
        *this = PulseObjectTracker();
    }

    /** @brief The server announced a new sink, so its index is valid (again). */
    void sinkAnnounced(uint32_t index) { m_removedSinks.erase(index); }
    /** @brief The server announced a new stream, so its index is valid (again). */
    void streamAnnounced(uint32_t index) { m_removedStreams.erase(index); }

    /** @brief Details of a sink arrived. */
    void updateSink(SinkInfo sink)
    {
        if (!m_removedSinks.contains(sink.index))
        {
            const uint32_t index = sink.index;
            m_sinks[index] = std::move(sink);
        }
    }

    /** @brief Details of a stream arrived. */
    void updateStream(StreamInfo stream)
    {
        if (!m_removedStreams.contains(stream.index))
        {
            const uint32_t index = stream.index;
            m_streams[index] = std::move(stream);
        }
    }

    /** @brief A sink is gone. Its streams stay known: the server moves or removes them. */
    void removeSink(uint32_t index) { remove(m_sinks, m_removedSinks, index); }
    /** @brief A stream is gone. */
    void removeStream(uint32_t index) { remove(m_streams, m_removedStreams, index); }
    /** @brief The default sink's name; empty if there is none. */
    void setDefaultSink(std::string name) { m_defaultSink = std::move(name); }

    /** @brief The known sinks by index. */
    const std::map<uint32_t, SinkInfo> &sinks() const { return m_sinks; }
    /** @brief The known streams by index. */
    const std::map<uint32_t, StreamInfo> &streams() const { return m_streams; }

    /** @brief Builds what vmx shows. */
    MixerView view() const
    {
        MixerView result;
        std::map<uint32_t, DeviceView *> bySink;
        for (const auto &[index, sink] : m_sinks)
        {
            DeviceView device;
            device.sinkIndex = index;
            device.name = !sink.description.empty() ? sink.description : (!sink.name.empty() ? sink.name : "Unknown device");
            device.iconName = sink.iconName;
            device.volume = toVmxVolume(loudestChannel(sink.channels));
            device.bMuted = sink.bMuted;
            device.bDefault = !sink.name.empty() && sink.name == m_defaultSink;
            auto [it, bInserted] = result.try_emplace(sink.name, device);
            if (!bInserted) // PipeWire doesn't insist on unique names
            {
                device.bDefault = false;
                it = result.insert_or_assign(sink.name + "#" + std::to_string(index), device).first;
            }
            bySink[index] = &it->second;
        }
        for (const auto &[index, stream] : m_streams)
        {
            const auto device = bySink.find(stream.sinkIndex);
            if (device == bySink.end())
            {
                continue;
            }
            AppIdentity app = identifyApp(stream.properties);
            const std::string key = app.key;
            auto [it, bFirst] = device->second->sessions.try_emplace(key);
            SessionView &session = it->second;
            if (bFirst)
            {
                session.app = std::move(app);
                session.bMuted = true;
            }
            session.streams.push_back(index);
            session.volume = std::max(session.volume, toVmxVolume(loudestChannel(stream.channels)));
            session.bMuted = session.bMuted && stream.bMuted;
            session.bActive = session.bActive || !stream.bCorked;
            session.bWritable = session.bWritable || (stream.bVolumeWritable && !stream.channels.empty());
        }
        return result;
    }

private: /* Methods */
    template <typename MapT>
    static void remove(MapT &known, std::set<uint32_t> &removed, uint32_t index)
    {
        known.erase(index);
        removed.insert(index);
        if (removed.size() > kMaxRemoved) // Old answers are long through by then
        {
            removed.erase(removed.begin());
        }
    }

private: /* Members */
    static constexpr size_t kMaxRemoved = 256;

    std::map<uint32_t, SinkInfo> m_sinks;
    std::map<uint32_t, StreamInfo> m_streams;
    std::set<uint32_t> m_removedSinks;
    std::set<uint32_t> m_removedStreams;
    std::string m_defaultSink;
};

} // namespace vmx::pulse
