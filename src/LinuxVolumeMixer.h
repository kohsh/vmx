/**
 * @file LinuxVolumeMixer.h
 * @brief PulseAudio and PipeWire implementation of VolumeMixer.
 * @ingroup internal_linux
 */

#pragma once

/* ==== Application Includes =============================================== */
#include "LinuxAudioDevice.h"
#include "LinuxPulseClient.h"
#include "PeriodicWorkThread.h"
#include <vmx/VolumeMixer.h>

/* ==== Standard Library Includes ========================================== */
#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace vmx
{

/**
 * @brief Backend implementing `VolumeMixer` on Linux.
 * @ingroup internal_linux
 *
 * `pulse::LinuxPulseClient` keeps the connection and says how everything looks after each
 * change; this class makes the devices match. Without a sound server it is empty, and fills
 * up once there is one.
 *
 * @see @ref linux_architecture
 */
class LinuxVolumeMixer : public VolumeMixer
{
public: /* Methods */
    /** @brief Connects, and waits a moment for the first devices. @throws std::runtime_error without libpulse. */
    LinuxVolumeMixer();

public: /* Virtual Methods */
    /** @brief Stops peak sampling and disconnects. */
    ~LinuxVolumeMixer() override;

    /** @brief 1.5: Linux can amplify. */
    float maxVolume() const override { return pulse::kMaxVolume; }

protected: /* Virtual Methods */
    void setPeakSamplingPeriod(std::chrono::milliseconds period) override;

private: /* Methods */
    void onView(const pulse::MixerView &view);
    void peakSample();

private: /* Members */
    std::mutex m_mutex; ///< Guards the map: views and peaks come from different threads
    std::map<std::string /*deviceId*/, std::shared_ptr<LinuxAudioDevice>> m_audioDevicesMirror;
    std::atomic<std::chrono::milliseconds> m_peakPeriod{ std::chrono::milliseconds(0) };
    std::shared_ptr<pulse::LinuxPulseClient> m_pClient;
    PeriodicWorkThread m_peakSamplingThread;
};

} // namespace vmx
