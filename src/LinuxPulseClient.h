/**
 * @file LinuxPulseClient.h
 * @brief The connection to the sound server: objects, changes and peak meters.
 * @ingroup internal_linux
 */

#pragma once

/* ==== Application Includes =============================================== */
#include "LinuxPulseApi.h"
#include "PulseMeterBuffer.h"
#include "PulseObjectTracker.h"

/* ==== Standard Library Includes ========================================== */
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace vmx::pulse
{

/** @brief A peak: device ID, session key (empty for the device's own level) and level. @ingroup internal_linux */
struct PeakReading
{
    std::string deviceId;
    std::string sessionKey;
    float peak = 0.0f;
};

/**
 * @brief Talks to PulseAudio, or to PipeWire through `pipewire-pulse`.
 * @ingroup internal_linux
 *
 * libpulse runs its callbacks on a thread of its own, holding the main loop's lock. That
 * lock guards every member here. Lock order: the main loop's lock comes before any vmx
 * lock, so the public methods must be called without one.
 *
 * Reconnects by itself, forever, with a delay that grows to `kMaxRetryDelay`. Devices and
 * sessions share ownership, since a caller may keep one longer than the mixer; after
 * close() all requests return false.
 */
class LinuxPulseClient
{
public: /* Types */
    /** @brief Gets the new state of everything, on libpulse's thread with the main loop's lock held. */
    using ViewFn = std::function<void(const MixerView &view)>;

public: /* Methods */
    /**
     * @brief Starts libpulse's thread, without connecting yet.
     * @param onView Called after every change, from start() on.
     * @throws std::runtime_error if libpulse is missing or can't start its thread.
     */
    explicit LinuxPulseClient(ViewFn onView);
    ~LinuxPulseClient();

    LinuxPulseClient(const LinuxPulseClient &) = delete;
    LinuxPulseClient &operator=(const LinuxPulseClient &) = delete;

    /** @brief Connects. May call `ViewFn` before it returns, on this thread, if there is no server. */
    void start();

    /** @brief Waits until the first list of objects arrived, or the first attempt to connect failed. */
    void waitForFirstAttempt(std::chrono::milliseconds timeout);

    /** @brief Disconnects for good. `ViewFn` isn't called after it returns. */
    void close();

    /** @brief Asks the server for a new device volume, keeping its balance. */
    bool setDeviceVolume(const std::string &deviceId, float volume);
    /** @brief Asks the server to mute or unmute a device. */
    bool setDeviceMute(const std::string &deviceId, bool bMuted);
    /** @brief Asks the server to scale an app's streams so that the loudest gets @p volume. */
    bool setSessionVolume(const std::string &deviceId, const std::string &sessionKey, float volume);
    /** @brief Asks the server to mute or unmute an app's streams. */
    bool setSessionMute(const std::string &deviceId, const std::string &sessionKey, bool bMuted);

    /**
     * @brief The peaks of the last @p period for every device and session.
     *
     * Attaches the meters it needs. They stay for `kMeterGrace` after the last call.
     */
    std::vector<PeakReading> samplePeaks(std::chrono::milliseconds period);

private: /* Types */
    class Lock;

    /** @brief Whether a meter listens to a sink (first is 0) or a sink input (first is 1), and its index. */
    using MeterKey = std::pair<int, uint32_t>;

    struct Meter
    {
        LinuxPulseClient *pClient = nullptr;
        pa_stream *pStream = nullptr;
        uint32_t monitorSource = 0;
        PulseMeterBuffer buffer;
    };

private: /* Methods */
    // All need the main loop's lock.
    void connect();
    void dropConnection();
    void scheduleRetry();
    void onContextState();
    void onSubscribed(pa_subscription_event_type_t event, uint32_t index);
    void requestServerInfo();
    void requestStreams();
    void scheduleStreamCheck();
    void finishAttempt();
    void publish();
    bool accepted(pa_operation *pOperation, const char *what);
    const SessionView *findSession(const std::string &deviceId, const std::string &sessionKey) const;
    void syncMeters();
    std::unique_ptr<Meter> attachMeter(uint32_t monitorSource, uint32_t streamIndex);
    void detachMeter(Meter &meter);
    void detachAllMeters();
    void armTimer(pa_time_event *&pTimer, std::chrono::milliseconds delay, pa_time_event_cb_t callback);
    void disarmTimer(pa_time_event *&pTimer);

private: /* Members */
    static constexpr std::chrono::milliseconds kFirstRetryDelay{250};
    static constexpr std::chrono::milliseconds kMaxRetryDelay{5000};
    static constexpr std::chrono::milliseconds kMeterGrace{1000};
    /**
     * PipeWire doesn't announce that an app moved to another device while a meter listens to it,
     * ours or another program's. So the streams are also asked for this often while one plays.
     */
    static constexpr std::chrono::milliseconds kStreamCheckPeriod{1000};

    const LinuxPulseApi &m_api;
    ViewFn m_onView;
    pa_threaded_mainloop *m_pLoop = nullptr;
    pa_context *m_pContext = nullptr;
    pa_time_event *m_pRetryTimer = nullptr;
    pa_time_event *m_pMeterTimer = nullptr;
    pa_time_event *m_pStreamCheckTimer = nullptr;
    bool m_bPipeWire = false; ///< The server is PipeWire, by its own account
    std::chrono::milliseconds m_retryDelay = kFirstRetryDelay;
    int m_pendingLists = 0; ///< Answers still missing from the first round after connecting
    bool m_bClosed = false;
    bool m_bLoggedOutage = false;
    PulseObjectTracker m_tracker;
    MixerView m_view;
    std::map<MeterKey, std::unique_ptr<Meter>> m_meters;

    std::mutex m_attemptMutex;
    std::condition_variable m_attemptDone;
    bool m_bAttemptDone = false;
};

} // namespace vmx::pulse
