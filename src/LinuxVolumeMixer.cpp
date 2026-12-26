/**
 * @file LinuxVolumeMixer.cpp
 * @brief PulseAudio and PipeWire implementation of VolumeMixer.
 * @ingroup internal_linux
 */

/* ==== Application Includes =============================================== */
#include "LinuxVolumeMixer.h"

/* ==== Standard Library Includes ========================================== */
#include <utility>
#include <vector>

namespace vmx
{

namespace
{

/** @brief How long the constructor waits for the first list of devices; it normally takes milliseconds. */
constexpr std::chrono::milliseconds kFirstListTimeout{2000};

} // namespace

LinuxVolumeMixer::LinuxVolumeMixer()
  : m_peakSamplingThread([this] { peakSample(); }, std::chrono::milliseconds(0))
{
    m_pClient = std::make_shared<pulse::LinuxPulseClient>([this](const pulse::MixerView &view) { onView(view); });
    m_pClient->start(); // Separate, since the first view already needs m_pClient
    m_pClient->waitForFirstAttempt(kFirstListTimeout);
}

LinuxVolumeMixer::~LinuxVolumeMixer()
{
    m_peakSamplingThread.stop();
    m_pClient->close();
}

void
LinuxVolumeMixer::setPeakSamplingPeriod(std::chrono::milliseconds period)
{
    m_peakPeriod.store(period);
    m_peakSamplingThread.changePeriod(period);
}

void
LinuxVolumeMixer::onView(const pulse::MixerView &view)
{
    std::vector<std::pair<std::string, std::shared_ptr<LinuxAudioDevice>>> removed;
    std::vector<std::pair<std::string, std::shared_ptr<LinuxAudioDevice>>> added;
    std::vector<std::pair<std::shared_ptr<LinuxAudioDevice>, const pulse::DeviceView *>> changed;
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        for (auto it = m_audioDevicesMirror.begin(); it != m_audioDevicesMirror.end();)
        {
            if (view.contains(it->first))
            {
                ++it;
                continue;
            }
            removed.emplace_back(it->first, std::move(it->second));
            it = m_audioDevicesMirror.erase(it);
        }
        for (const auto &[id, device] : view)
        {
            const auto it = m_audioDevicesMirror.find(id);
            if (it != m_audioDevicesMirror.end())
            {
                changed.emplace_back(it->second, &device);
                continue;
            }
            auto pDevice = std::make_shared<LinuxAudioDevice>(m_pClient, id, device);
            m_audioDevicesMirror.emplace(id, pDevice);
            added.emplace_back(id, std::move(pDevice));
        }
    }
    for (const auto &[id, pDevice] : removed)
    {
        pDevice->expire();
        removeDevice(id);
    }
    for (const auto &[pDevice, pView] : changed)
    {
        pDevice->update(*pView);
    }
    for (auto &[id, pDevice] : added)
    {
        addDevice(id, std::move(pDevice));
    }
}

void
LinuxVolumeMixer::peakSample()
{
    const std::chrono::milliseconds period = m_peakPeriod.load();
    if (period.count() <= 0)
    {
        return;
    }
    // Published after the main loop's lock is released: observers' locks must not nest inside it.
    for (const pulse::PeakReading &reading : m_pClient->samplePeaks(period))
    {
        std::shared_ptr<LinuxAudioDevice> pDevice;
        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            const auto it = m_audioDevicesMirror.find(reading.deviceId);
            if (it != m_audioDevicesMirror.end())
            {
                pDevice = it->second;
            }
        }
        if (pDevice)
        {
            pDevice->setPeak(reading.sessionKey, reading.peak);
        }
    }
}

/* ==== Factory ============================================================ */
std::unique_ptr<VolumeMixer>
createVolumeMixer(const VolumeMixerOptions & /*options*/)
{
    return std::make_unique<LinuxVolumeMixer>();
}

} // namespace vmx
