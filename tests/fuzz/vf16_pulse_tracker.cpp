#include "FuzzInput.h"
#include "PulseObjectTracker.h"

#include <cmath>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

// VF-16: a pretend server adds, changes, moves and removes objects. Its events and the answers to
// questions arrive in order, but late. Once everything has arrived, the tracker must agree with it.
namespace
{

using namespace vmx::pulse;

struct Server
{
    std::map<uint32_t, SinkInfo> sinks;
    std::map<uint32_t, StreamInfo> streams;
    std::string defaultSink;
};

/** Either an event or an answer on its way. */
struct Message
{
    enum class Kind { SinkNew, SinkGone, StreamNew, StreamGone, Sink, Stream, Default } kind;
    uint32_t index = 0;
    SinkInfo sink;
    StreamInfo stream;
    std::string name;
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    vmx::fuzz::FuzzInput in(data, size);
    Server server;
    PulseObjectTracker tracker;
    std::deque<Message> events;  // Events and answers share one connection
    std::deque<Message> answers; // but PipeWire may send an event before an older answer
    using Kind = Message::Kind;

    const auto say = [&events](Kind kind, uint32_t index) { events.push_back({ kind, index, {}, {}, {} }); };
    const auto deliver = [&](std::deque<Message> &queue) {
        if (queue.empty())
        {
            return;
        }
        Message m = std::move(queue.front());
        queue.pop_front();
        switch (m.kind)
        {
            case Kind::SinkNew:
                tracker.sinkAnnounced(m.index);
                break;
            case Kind::StreamNew:
                tracker.streamAnnounced(m.index);
                break;
            case Kind::SinkGone: tracker.removeSink(m.index); return;
            case Kind::StreamGone: tracker.removeStream(m.index); return;
            case Kind::Sink: tracker.updateSink(std::move(m.sink)); return;
            case Kind::Stream: tracker.updateStream(std::move(m.stream)); return;
            case Kind::Default: tracker.setDefaultSink(std::move(m.name)); return;
        }
        // The client asks for details; the server answers with its state of that moment
        if (m.kind == Kind::SinkNew && server.sinks.contains(m.index))
        {
            answers.push_back({ Kind::Sink, m.index, server.sinks[m.index], {}, {} });
        }
        if (m.kind == Kind::StreamNew && server.streams.contains(m.index))
        {
            answers.push_back({ Kind::Stream, m.index, {}, server.streams[m.index], {} });
        }
    };

    uint32_t nextIndex = 1;
    const auto pick = [&in](const auto &objects) -> std::optional<uint32_t> {
        if (objects.empty())
        {
            return std::nullopt;
        }
        auto it = objects.begin();
        std::advance(it, in.u8() % objects.size());
        return it->first;
    };
    const auto volumes = [&in] {
        std::vector<uint32_t> channels(in.u8() % 3U);
        for (uint32_t &channel : channels)
        {
            channel = in.u16() * 2U;
        }
        return channels;
    };

    for (int steps = 0; steps < 400 && !in.empty(); steps++)
    {
        switch (in.u8() % 10U)
        {
            case 0:
            {
                SinkInfo sink;
                sink.index = nextIndex++;
                sink.name = "sink" + std::to_string(in.u8() % 6U);
                sink.description = in.bit() ? "Speakers" : "";
                sink.channels = volumes();
                server.sinks[sink.index] = sink;
                say(Kind::SinkNew, sink.index);
                break;
            }
            case 1:
            case 2:
            {
                StreamInfo stream;
                stream.index = nextIndex++;
                stream.sinkIndex = pick(server.sinks).value_or(99999U);
                stream.properties.processId = std::to_string(in.u8() % 4U);
                stream.properties.mediaRole = in.u8() % 8U == 0U ? "event" : "";
                stream.channels = volumes();
                server.streams[stream.index] = stream;
                say(Kind::StreamNew, stream.index);
                break;
            }
            case 3:
                if (const auto index = pick(server.sinks))
                {
                    server.sinks.erase(*index);
                    say(Kind::SinkGone, *index);
                }
                break;
            case 4:
                if (const auto index = pick(server.streams))
                {
                    server.streams.erase(*index);
                    say(Kind::StreamGone, *index);
                }
                break;
            case 5:
                if (const auto index = pick(server.streams))
                {
                    StreamInfo &stream = server.streams[*index];
                    stream.sinkIndex = pick(server.sinks).value_or(stream.sinkIndex);
                    stream.bMuted = in.bit();
                    stream.bCorked = in.bit();
                    stream.channels = volumes();
                    say(Kind::StreamNew, *index); // A change asks the same question
                }
                break;
            case 6:
                if (const auto index = pick(server.sinks))
                {
                    server.sinks[*index].bMuted = in.bit();
                    server.sinks[*index].channels = volumes();
                    server.defaultSink = server.sinks[*index].name;
                    say(Kind::SinkNew, *index);
                    events.push_back({ Kind::Default, 0U, {}, {}, server.defaultSink });
                }
                break;
            case 7:
            case 8: deliver(events); break;
            case 9: deliver(answers); break;
        }

        // At any moment: each known stream is in exactly one session, on the device it belongs to
        std::set<uint32_t> seen;
        for (const auto &[id, device] : tracker.view())
        {
            FUZZ_CHECK(!device.name.empty());
            for (const auto &[key, session] : device.sessions)
            {
                FUZZ_CHECK(!session.streams.empty() && key == session.app.key);
                for (const uint32_t index : session.streams)
                {
                    FUZZ_CHECK(seen.insert(index).second);
                    FUZZ_CHECK(tracker.streams().at(index).sinkIndex == device.sinkIndex);
                }
            }
        }
        for (const auto &[index, stream] : tracker.streams())
        {
            FUZZ_CHECK(seen.contains(index) == tracker.sinks().contains(stream.sinkIndex));
        }
    }
    while (!events.empty() || !answers.empty())
    {
        deliver(events);
        deliver(answers);
    }

    // The same answer from the server's own objects, worked out separately
    const MixerView view = tracker.view();
    FUZZ_CHECK(view.size() == server.sinks.size());
    int defaults = 0;
    for (const auto &[id, device] : view)
    {
        FUZZ_CHECK(server.sinks.contains(device.sinkIndex));
        const SinkInfo &sink = server.sinks[device.sinkIndex];
        FUZZ_CHECK(id == sink.name || id == sink.name + "#" + std::to_string(sink.index));
        FUZZ_CHECK(device.bMuted == sink.bMuted);
        defaults += device.bDefault ? 1 : 0;
        FUZZ_CHECK(!device.bDefault || sink.name == server.defaultSink);

        std::map<std::string, std::vector<const StreamInfo *>> apps;
        for (const auto &[index, stream] : server.streams)
        {
            if (stream.sinkIndex == device.sinkIndex)
            {
                apps[identifyApp(stream.properties).key].push_back(&stream);
            }
        }
        FUZZ_CHECK(apps.size() == device.sessions.size());
        for (const auto &[key, streams] : apps)
        {
            FUZZ_CHECK(device.sessions.contains(key));
            const SessionView &session = device.sessions.at(key);
            FUZZ_CHECK(session.streams.size() == streams.size());
            bool bAllMuted = true;
            bool bAnyActive = false;
            float loudest = 0.0f;
            for (const StreamInfo *pStream : streams)
            {
                bAllMuted = bAllMuted && pStream->bMuted;
                bAnyActive = bAnyActive || !pStream->bCorked;
                for (const uint32_t channel : pStream->channels)
                {
                    loudest = std::max(loudest, static_cast<float>(channel) / 65536.0f);
                }
            }
            FUZZ_CHECK(session.bMuted == bAllMuted && session.bActive == bAnyActive);
            FUZZ_CHECK(std::fabs(session.volume - loudest) < 1e-4f);
        }
    }
    FUZZ_CHECK(defaults <= 1);
    return 0;
}
