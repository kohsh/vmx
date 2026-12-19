/**
 * @file ProcessDeviceTracker.h
 * @brief Stateful resolver that preserves process-to-device bindings across transient pauses.
 * @ingroup internal_core
 */

#pragma once

/* ==== Standard Library Includes ========================================== */
#include <map>
#include <optional>
#include <set>

namespace vmx
{

/**
 * @brief Tracks process-to-output-device bindings across transient pause/detach events.
 * @ingroup internal_core
 *
 * On macOS, applications frequently release their CoreAudio output device when
 * paused (causing `kAudioProcessPropertyDevices` to become empty) while their
 * audio process object remains alive. Retaining the last-known device binding
 * while the process stays alive keeps its process tap armed so resuming
 * playback does not leak unattenuated audio frames.
 *
 * Factored into a platform-independent template header so pause retention,
 * pinned processes (e.g. `systemsoundserverd` on macOS), default-device
 * migration, and exit cleanup are verified deterministically in
 * `tests/ProcessDeviceTrackerTest.cpp` across all platforms.
 *
 * @tparam ProcessId Identifier type for audio processes (e.g. `AudioObjectID`).
 * @tparam DeviceId  Identifier type for output devices (e.g. `AudioDeviceID`).
 * @see @ref macos_architecture
 * @see @ref testing_and_ci
 */
template <typename ProcessId, typename DeviceId>
class ProcessDeviceTracker
{
public:
    /**
     * @brief Computes the effective `DeviceId -> {ProcessId}` assignment for the current snapshot.
     *
     * Processes that exited (absent from @p activeProcesses) are forgotten. Alive processes
     * that temporarily report no attached devices retain their last-known valid device(s),
     * migrating automatically to the new @p defaultDeviceId when the system default changes.
     *
     * @param activeProcesses       Set of currently alive audio process IDs.
     * @param currentProcessDevices Observed process-to-device attachments from the OS.
     * @param knownDevices          Set of currently valid output device IDs.
     * @param defaultDeviceId       Optional current default output device ID for migration.
     * @param pinnedProcesses       Processes that are always attached: while one reports no
     *                              devices of its own it sits on the device given here (e.g. the
     *                              macOS system sounds daemon, on the device that plays sound
     *                              effects), even if it never played anything.
     * @return Map from each device ID to the set of process IDs that should be attached to it.
     */
    std::map<DeviceId, std::set<ProcessId>> resolve(
        const std::set<ProcessId> &activeProcesses,
        const std::map<ProcessId, std::set<DeviceId>> &currentProcessDevices,
        const std::set<DeviceId> &knownDevices,
        std::optional<DeviceId> defaultDeviceId = std::nullopt,
        const std::map<ProcessId, DeviceId> &pinnedProcesses = {}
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

            // A pinned process is always present: idle, it sits on its pinned device.
            if (auto pinIt = pinnedProcesses.find(procId);
                pinIt != pinnedProcesses.end() && knownDevices.contains(pinIt->second))
            {
                m_lastDevicesByProcess[procId] = { pinIt->second };
                deviceToProcesses[pinIt->second].insert(procId);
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
