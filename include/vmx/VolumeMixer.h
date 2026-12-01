#pragma once

/* ==== VMX Includes ======================================================= */
#include <vmx/AudioDevice.h>
#include <vmx/AudioSession.h>
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace vmx
{

class NotificationDispatcher;

/* ==== Classes ============================================================ */
class VolumeMixer
{
public: /* Classes */
    class Observer
    {
    public: /* Virtual Methods */
        virtual ~Observer() = default;
        virtual void onAudioDeviceAdded(const std::string &audioDeviceId, std::weak_ptr<AudioDevice> pAudioDevice) = 0;
        virtual void onAudioDeviceRemoved(const std::string &audioDeviceId) = 0;
    };

public: /* Methods */
    VolumeMixer();
    void addObserver(std::shared_ptr<Observer> pObserver, bool bNotifyNow);
    void removeObserver(std::shared_ptr<Observer> pObserver);
    std::map<std::string, std::weak_ptr<AudioDevice>> getDevices() const;

public: /* Virtual Methods */
    virtual ~VolumeMixer();
    virtual void setPeakSamplingPeriod(std::chrono::milliseconds period) = 0;

protected: /* Methods */
    void addDevice(const std::string &audioDeviceId, std::shared_ptr<AudioDevice> pAudioDevice);
    void removeDevice(const std::string &audioDeviceId);

private: /* Members */
    std::shared_ptr<NotificationDispatcher> m_dispatcher;
    mutable std::mutex m_mutex;
    std::vector<std::weak_ptr<Observer>> m_observers;
    std::map<std::string /*audioDeviceId*/, std::shared_ptr<AudioDevice>> m_audioDevices;
};

/* ==== Factory Functions ================================================== */
std::unique_ptr<VolumeMixer> createVolumeMixer();

} // namespace vmx
