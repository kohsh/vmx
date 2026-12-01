#pragma once

/* ==== Standard Library Includes ========================================== */
#include <map>
#include <optional>
#include <set>

namespace vmx
{

/**
 * @brief Tracks process-to-output-device bindings across transient pause/detach events.
 *
 * On macOS, applications frequently release their CoreAudio output device when
 * paused (causing kAudioProcessPropertyDevices to become empty) while their
 * audio process object remains alive. Retaining the last-known device binding
 * while the process stays alive keeps its process tap armed so resuming
 * playback does not leak unattenuated audio frames.
 */
template <typename ProcessId, typename DeviceId>
class ProcessDeviceTracker
{
public:
    std::map<DeviceId, std::set<ProcessId>> resolve(
        const std::set<ProcessId> &activeProcesses,
        const std::map<ProcessId, std::set<DeviceId>> &currentProcessDevices,
        const std::set<DeviceId> &knownDevices,
        std::optional<DeviceId> defaultDeviceId = std::nullopt
    )
    {
        const bool bValidDefault =
            defaultDeviceId.has_value() && knownDevices.contains(*defaultDeviceId);
        const std::optional<DeviceId> prevDefaultDeviceId = m_lastDefaultDeviceId;
        const bool bDefaultChanged =
            prevDefaultDeviceId.has_value() &&
            bValidDefault &&
            *prevDefaultDeviceId != *defaultDeviceId;

        if (bValidDefault)
        {
            m_lastDefaultDeviceId = defaultDeviceId;
        }
        else if (!defaultDeviceId.has_value() || !knownDevices.contains(*defaultDeviceId))
        {
            m_lastDefaultDeviceId.reset();
        }

        for (auto it = m_lastDevicesByProcess.begin(); it != m_lastDevicesByProcess.end();)
        {
            if (!activeProcesses.contains(it->first))
            {
                it = m_lastDevicesByProcess.erase(it);
            }
            else
            {
                ++it;
            }
        }

        std::map<DeviceId, std::set<ProcessId>> deviceToProcesses;

        for (const ProcessId &procId : activeProcesses)
        {
            std::set<DeviceId> attachedKnownDevices;
            if (auto procIt = currentProcessDevices.find(procId); procIt != currentProcessDevices.end())
            {
                for (const DeviceId &devId : procIt->second)
                {
                    if (knownDevices.contains(devId))
                    {
                        attachedKnownDevices.insert(devId);
                    }
                }
            }

            if (!attachedKnownDevices.empty())
            {
                m_lastDevicesByProcess[procId] = attachedKnownDevices;
                for (const DeviceId &devId : attachedKnownDevices)
                {
                    deviceToProcesses[devId].insert(procId);
                }
                continue;
            }

            // Process is still alive but currently detached from output devices
            // (e.g. paused). Retain its last-known binding so its tap stays armed.
            auto lastIt = m_lastDevicesByProcess.find(procId);
            if (lastIt == m_lastDevicesByProcess.end())
            {
                continue;
            }

            std::set<DeviceId> retainedDevices;
            for (const DeviceId &prevDev : lastIt->second)
            {
                if (bDefaultChanged && prevDev == *prevDefaultDeviceId)
                {
                    retainedDevices.insert(*defaultDeviceId);
                }
                else if (knownDevices.contains(prevDev))
                {
                    retainedDevices.insert(prevDev);
                }
            }

            if (retainedDevices.empty())
            {
                m_lastDevicesByProcess.erase(lastIt);
            }
            else
            {
                lastIt->second = retainedDevices;
                for (const DeviceId &devId : retainedDevices)
                {
                    deviceToProcesses[devId].insert(procId);
                }
            }
        }

        return deviceToProcesses;
    }

private:
    std::map<ProcessId, std::set<DeviceId>> m_lastDevicesByProcess;
    std::optional<DeviceId> m_lastDefaultDeviceId;
};

} // namespace vmx
