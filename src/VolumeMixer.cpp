/* ==== Application Includes =============================================== */
#include <vmx/VolumeMixer.h>

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <functional>
#include <queue>
#include <stdexcept>
#include <thread>
#include <utility>

/* ==== Macros ============================================================= */
#define LOCK_GUARD(mutex_var) const std::lock_guard<decltype(mutex_var)> lock(mutex_var)

namespace vmx
{

/* ==== Internal Notification Dispatcher =================================== */
class NotificationDispatcher
{
public:
    static std::shared_ptr<NotificationDispatcher> acquire()
    {
        static std::mutex s_mutex;
        static std::weak_ptr<NotificationDispatcher> s_instance;

        std::lock_guard<std::mutex> lock(s_mutex);
        auto dispatcher = s_instance.lock();
        if (!dispatcher)
        {
            dispatcher = std::shared_ptr<NotificationDispatcher>(new NotificationDispatcher());
            s_instance = dispatcher;
        }
        return dispatcher;
    }

    ~NotificationDispatcher()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_bStopping = true;
        }
        m_cv.notify_one();

        if (m_thread.joinable())
        {
            if (std::this_thread::get_id() != m_thread.get_id())
            {
                m_thread.join();
            }
            else
            {
                m_thread.detach();
            }
        }
    }

    NotificationDispatcher(const NotificationDispatcher&) = delete;
    NotificationDispatcher& operator=(const NotificationDispatcher&) = delete;

    void enqueue(std::function<void()> task)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_bStopping)
            {
                return;
            }
            m_queue.push(std::move(task));
        }
        m_cv.notify_one();
    }

private:
    NotificationDispatcher()
      : m_thread(&NotificationDispatcher::run, this)
    {
    }

    void run()
    {
        while (true)
        {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_cv.wait(lock, [this] { return m_bStopping || !m_queue.empty(); });
                if (m_bStopping)
                {
                    return;
                }
                task = std::move(m_queue.front());
                m_queue.pop();
            }
            try
            {
                task();
            }
            catch (...)
            {
            }
        }
    }

    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::queue<std::function<void()>> m_queue;
    bool m_bStopping = false;
    std::thread m_thread;
};

namespace
{

constexpr float kFloatComparisonEpsilon = 1e-4f;

bool floatNearlyEqual(float a, float b, float epsilon = kFloatComparisonEpsilon)
{
    if ((a == 0.0f) != (b == 0.0f) || (a == 1.0f) != (b == 1.0f))
    {
        return false;
    }
    return std::fabs(a - b) <= epsilon;
}

template <typename ObserverT>
std::vector<std::weak_ptr<ObserverT>>
snapshotAndPrune(std::vector<std::weak_ptr<ObserverT>> &observers)
{
    std::vector<std::weak_ptr<ObserverT>> active;
    active.reserve(observers.size());
    for (auto it = observers.begin(); it != observers.end();)
    {
        if (it->expired())
        {
            it = observers.erase(it);
        }
        else
        {
            active.push_back(*it);
            ++it;
        }
    }
    return active;
}

template <typename ObserverT, typename CallbackT>
void
dispatchToObservers(
    const std::shared_ptr<NotificationDispatcher> &dispatcher,
    std::vector<std::weak_ptr<ObserverT>> observers,
    CallbackT callback
)
{
    if (observers.empty() || !dispatcher)
    {
        return;
    }

    dispatcher->enqueue(
        [obsList = std::move(observers), fn = std::move(callback)]()
        {
            for (const auto &wptr : obsList)
            {
                if (auto sptr = wptr.lock())
                {
                    try
                    {
                        fn(*sptr);
                    }
                    catch (...)
                    {
                    }
                }
            }
        }
    );
}

} // namespace

/* ==== AudioSession Methods =============================================== */
AudioSession::AudioSession()
  : m_dispatcher(NotificationDispatcher::acquire())
{
}

AudioSession::~AudioSession() = default;

void
AudioSession::addObserver
(
    std::shared_ptr<AudioSession::Observer> pObserver,
    bool bNotifyNow
)
{
    if (!pObserver)
    {
        return;
    }

    LOCK_GUARD(m_mutex);
    std::weak_ptr<AudioSession::Observer> ptr = pObserver;

    auto is_equal =
        [&](const std::weak_ptr<Observer>& wptr)
        {
            return wptr.lock() == pObserver;
        };

    if (std::find_if(m_observers.begin(), m_observers.end(), is_equal) == m_observers.end())
    {
        m_observers.push_back(ptr);
    }

    if (bNotifyNow && m_dispatcher)
    {
        std::string name = m_name;
        std::string iconPath = m_iconPath;
        State state = m_state;
        float volume = m_volume;
        bool bMuted = m_bMuted;
        float peak = m_peak;
        ControlCapability capability = m_controlCapability;

        m_dispatcher->enqueue(
            [weakObs = std::move(ptr),
             name = std::move(name),
             iconPath = std::move(iconPath),
             state,
             volume,
             bMuted,
             peak,
             capability]()
            {
                if (auto obs = weakObs.lock())
                {
                    obs->onNameChange(name);
                    obs->onIconPathChange(iconPath);
                    obs->onStateChange(state);
                    obs->onVolumeChange(volume);
                    obs->onMuteChange(bMuted);
                    obs->onPeakSample(peak);
                    obs->onControlCapabilityChange(capability);
                }
            }
        );
    }
}

void
AudioSession::removeObserver
(
    std::shared_ptr<AudioSession::Observer> pObserver
)
{
    LOCK_GUARD(m_mutex);
    m_observers.erase(
        std::remove_if(
            m_observers.begin(),
            m_observers.end(),
            [&](const std::weak_ptr<AudioSession::Observer>& wptr)
            {
                return wptr.expired() || wptr.lock() == pObserver;
            }
        ),
        m_observers.end()
    );
}

void
AudioSession::updateName
(
    std::string name
)
{
    LOCK_GUARD(m_mutex);
    if (m_name == name) return;
    m_name = name;
    dispatchToObservers(m_dispatcher, snapshotAndPrune(m_observers), [val = std::move(name)](Observer &obs) {
        obs.onNameChange(val);
    });
}

void
AudioSession::updateIconPath
(
    std::string iconPath
)
{
    LOCK_GUARD(m_mutex);
    if (m_iconPath == iconPath) return;
    m_iconPath = iconPath;
    dispatchToObservers(m_dispatcher, snapshotAndPrune(m_observers), [val = std::move(iconPath)](Observer &obs) {
        obs.onIconPathChange(val);
    });
}

void
AudioSession::updateState
(
    AudioSession::State state
)
{
    LOCK_GUARD(m_mutex);
    if (m_state == state) return;
    m_state = state;
    dispatchToObservers(m_dispatcher, snapshotAndPrune(m_observers), [state](Observer &obs) {
        obs.onStateChange(state);
    });
}

void
AudioSession::updateVolume
(
    float volume
)
{
    LOCK_GUARD(m_mutex);
    if (floatNearlyEqual(m_volume, volume)) return;
    m_volume = volume;
    dispatchToObservers(m_dispatcher, snapshotAndPrune(m_observers), [volume](Observer &obs) {
        obs.onVolumeChange(volume);
    });
}

void
AudioSession::updateMute
(
    bool bMuted
)
{
    LOCK_GUARD(m_mutex);
    if (m_bMuted == bMuted) return;
    m_bMuted = bMuted;
    dispatchToObservers(m_dispatcher, snapshotAndPrune(m_observers), [bMuted](Observer &obs) {
        obs.onMuteChange(bMuted);
    });
}

std::string
AudioSession::getName() const
{
    LOCK_GUARD(m_mutex);
    return m_name;
}

std::string
AudioSession::getIconPath() const
{
    LOCK_GUARD(m_mutex);
    return m_iconPath;
}

AudioSession::State
AudioSession::getState() const
{
    LOCK_GUARD(m_mutex);
    return m_state;
}

float
AudioSession::getVolume() const
{
    LOCK_GUARD(m_mutex);
    return m_volume;
}

bool
AudioSession::isMuted() const
{
    LOCK_GUARD(m_mutex);
    return m_bMuted;
}

float
AudioSession::getPeak() const
{
    LOCK_GUARD(m_mutex);
    return m_peak;
}

uint32_t
AudioSession::getProcessId() const
{
    LOCK_GUARD(m_mutex);
    return m_processId;
}

bool
AudioSession::isSystemSounds() const
{
    LOCK_GUARD(m_mutex);
    return m_bSystemSounds;
}

AudioSession::ControlCapability
AudioSession::getControlCapability() const
{
    LOCK_GUARD(m_mutex);
    return m_controlCapability;
}

bool
AudioSession::canControlVolume() const
{
    return getControlCapability() == ControlCapability::Full;
}

void
AudioSession::updateProcessId
(
    uint32_t processId
)
{
    LOCK_GUARD(m_mutex);
    m_processId = processId;
}

void
AudioSession::updateSystemSounds
(
    bool bSystemSounds
)
{
    LOCK_GUARD(m_mutex);
    m_bSystemSounds = bSystemSounds;
}

void
AudioSession::updateControlCapability
(
    ControlCapability capability
)
{
    LOCK_GUARD(m_mutex);
    if (m_controlCapability == capability) return;
    m_controlCapability = capability;
    dispatchToObservers(m_dispatcher, snapshotAndPrune(m_observers), [capability](Observer &obs) {
        obs.onControlCapabilityChange(capability);
    });
}

void
AudioSession::updatePeakSample
(
    float peak
)
{
    LOCK_GUARD(m_mutex);
    if (floatNearlyEqual(m_peak, peak)) return;
    m_peak = peak;
    dispatchToObservers(m_dispatcher, snapshotAndPrune(m_observers), [peak](Observer &obs) {
        obs.onPeakSample(peak);
    });
}

/* ==== AudioDevice Methods ================================================ */
AudioDevice::AudioDevice()
  : m_dispatcher(NotificationDispatcher::acquire())
{
}

AudioDevice::~AudioDevice() = default;

void
AudioDevice::addObserver
(
    std::shared_ptr<AudioDevice::Observer> pObserver,
    bool bNotifyNow
)
{
    if (!pObserver)
    {
        return;
    }

    LOCK_GUARD(m_mutex);
    std::weak_ptr<AudioDevice::Observer> ptr = pObserver;

    auto is_equal =
        [&](const std::weak_ptr<AudioDevice::Observer>& wptr)
        {
            return wptr.lock() == pObserver;
        };

    if (std::find_if(m_observers.begin(), m_observers.end(), is_equal) == m_observers.end())
    {
        m_observers.push_back(ptr);
    }

    if (bNotifyNow && m_dispatcher)
    {
        std::string name = m_name;
        std::string iconPath = m_iconPath;
        State state = m_state;
        bool bIsDefaultDevice = m_bIsDefaultDevice;
        float volume = m_volume;
        bool bMuted = m_bMuted;
        float peak = m_peak;
        std::vector<std::pair<std::string, std::weak_ptr<AudioSession>>> sessions;
        sessions.reserve(m_audioSessions.size());
        for (const auto &entry : m_audioSessions)
        {
            sessions.emplace_back(entry.first, entry.second);
        }

        m_dispatcher->enqueue(
            [weakObs = std::move(ptr),
             name = std::move(name),
             iconPath = std::move(iconPath),
             state,
             bIsDefaultDevice,
             volume,
             bMuted,
             peak,
             sessions = std::move(sessions)]()
            {
                if (auto obs = weakObs.lock())
                {
                    obs->onNameChange(name);
                    obs->onIconPathChange(iconPath);
                    obs->onStateChange(state);
                    obs->onDefaultChange(bIsDefaultDevice);
                    obs->onVolumeChange(volume);
                    obs->onMuteChange(bMuted);
                    obs->onPeakSample(peak);

                    for (const auto &entry : sessions)
                    {
                        obs->onAudioSessionAdded(entry.first, entry.second);
                    }
                }
            }
        );
    }
}

void
AudioDevice::removeObserver
(
    std::shared_ptr<AudioDevice::Observer> pObserver
)
{
    LOCK_GUARD(m_mutex);
    m_observers.erase(
        std::remove_if(
            m_observers.begin(),
            m_observers.end(),
            [&](const std::weak_ptr<AudioDevice::Observer>& wptr)
            {
                return wptr.expired() || wptr.lock() == pObserver;
            }
        ),
        m_observers.end()
    );
}

std::string
AudioDevice::getName() const
{
    LOCK_GUARD(m_mutex);
    return m_name;
}

std::string
AudioDevice::getIconPath() const
{
    LOCK_GUARD(m_mutex);
    return m_iconPath;
}

AudioDevice::State
AudioDevice::getState() const
{
    LOCK_GUARD(m_mutex);
    return m_state;
}

bool
AudioDevice::isDefault() const
{
    LOCK_GUARD(m_mutex);
    return m_bIsDefaultDevice;
}

float
AudioDevice::getVolume() const
{
    LOCK_GUARD(m_mutex);
    return m_volume;
}

bool
AudioDevice::isMuted() const
{
    LOCK_GUARD(m_mutex);
    return m_bMuted;
}

float
AudioDevice::getPeak() const
{
    LOCK_GUARD(m_mutex);
    return m_peak;
}

std::map<std::string, std::weak_ptr<AudioSession>>
AudioDevice::getSessions() const
{
    LOCK_GUARD(m_mutex);
    std::map<std::string, std::weak_ptr<AudioSession>> result;
    for (const auto &entry : m_audioSessions)
    {
        result.emplace(entry.first, entry.second);
    }
    return result;
}

void
AudioDevice::updateName
(
    std::string name
)
{
    LOCK_GUARD(m_mutex);
    if (m_name == name) return;
    m_name = name;
    dispatchToObservers(m_dispatcher, snapshotAndPrune(m_observers), [val = std::move(name)](Observer &obs) {
        obs.onNameChange(val);
    });
}

void
AudioDevice::updateIconPath
(
    std::string iconPath
)
{
    LOCK_GUARD(m_mutex);
    if (m_iconPath == iconPath) return;
    m_iconPath = iconPath;
    dispatchToObservers(m_dispatcher, snapshotAndPrune(m_observers), [val = std::move(iconPath)](Observer &obs) {
        obs.onIconPathChange(val);
    });
}

void
AudioDevice::updateState
(
    State state
)
{
    LOCK_GUARD(m_mutex);
    if (m_state == state) return;
    m_state = state;
    dispatchToObservers(m_dispatcher, snapshotAndPrune(m_observers), [state](Observer &obs) {
        obs.onStateChange(state);
    });
}

void
AudioDevice::updateDefault
(
    bool bIsDefaultDevice
)
{
    LOCK_GUARD(m_mutex);
    if (m_bIsDefaultDevice == bIsDefaultDevice) return;
    m_bIsDefaultDevice = bIsDefaultDevice;
    dispatchToObservers(m_dispatcher, snapshotAndPrune(m_observers), [bIsDefaultDevice](Observer &obs) {
        obs.onDefaultChange(bIsDefaultDevice);
    });
}

void
AudioDevice::updateVolume
(
    float volume
)
{
    LOCK_GUARD(m_mutex);
    if (floatNearlyEqual(m_volume, volume)) return;
    m_volume = volume;
    dispatchToObservers(m_dispatcher, snapshotAndPrune(m_observers), [volume](Observer &obs) {
        obs.onVolumeChange(volume);
    });
}

void
AudioDevice::updateMute
(
    bool bMuted
)
{
    LOCK_GUARD(m_mutex);
    if (m_bMuted == bMuted) return;
    m_bMuted = bMuted;
    dispatchToObservers(m_dispatcher, snapshotAndPrune(m_observers), [bMuted](Observer &obs) {
        obs.onMuteChange(bMuted);
    });
}

void
AudioDevice::updatePeakSample
(
    float peak
)
{
    LOCK_GUARD(m_mutex);
    if (floatNearlyEqual(m_peak, peak)) return;
    m_peak = peak;
    dispatchToObservers(m_dispatcher, snapshotAndPrune(m_observers), [peak](Observer &obs) {
        obs.onPeakSample(peak);
    });
}

void
AudioDevice::addSession
(
    const std::string &audioSessionId,
    std::shared_ptr<AudioSession> pAudioSession
)
{
    LOCK_GUARD(m_mutex);
    std::weak_ptr<AudioSession> weakSession = pAudioSession;
    m_audioSessions[audioSessionId] = std::move(pAudioSession);
    dispatchToObservers(m_dispatcher, snapshotAndPrune(m_observers), [id = audioSessionId, session = std::move(weakSession)](Observer &obs) {
        obs.onAudioSessionAdded(id, session);
    });
}

void
AudioDevice::removeSession
(
    const std::string &audioSessionId
)
{
    LOCK_GUARD(m_mutex);
    m_audioSessions.erase(audioSessionId);
    dispatchToObservers(m_dispatcher, snapshotAndPrune(m_observers), [id = audioSessionId](Observer &obs) {
        obs.onAudioSessionRemoved(id);
    });
}

/* ==== VolumeMixer Methods ================================================ */
VolumeMixer::VolumeMixer()
  : m_dispatcher(NotificationDispatcher::acquire())
{
}

VolumeMixer::~VolumeMixer() = default;

void
VolumeMixer::addObserver
(
    std::shared_ptr<VolumeMixer::Observer> pObserver,
    bool bNotifyNow
)
{
    if (!pObserver)
    {
        return;
    }

    LOCK_GUARD(m_mutex);
    std::weak_ptr<VolumeMixer::Observer> ptr = pObserver;

    auto is_equal =
        [&](const std::weak_ptr<VolumeMixer::Observer>& wptr)
        {
            return wptr.lock() == pObserver;
        };

    if (std::find_if(m_observers.begin(), m_observers.end(), is_equal) == m_observers.end())
    {
        m_observers.push_back(ptr);
    }

    if (bNotifyNow && m_dispatcher)
    {
        std::vector<std::pair<std::string, std::weak_ptr<AudioDevice>>> devices;
        devices.reserve(m_audioDevices.size());
        for (const auto &entry : m_audioDevices)
        {
            devices.emplace_back(entry.first, entry.second);
        }

        m_dispatcher->enqueue(
            [weakObs = std::move(ptr), devices = std::move(devices)]()
            {
                if (auto obs = weakObs.lock())
                {
                    for (const auto &entry : devices)
                    {
                        obs->onAudioDeviceAdded(entry.first, entry.second);
                    }
                }
            }
        );
    }
}

void
VolumeMixer::removeObserver
(
    std::shared_ptr<VolumeMixer::Observer> pObserver
)
{
    LOCK_GUARD(m_mutex);
    m_observers.erase(
        std::remove_if(
            m_observers.begin(),
            m_observers.end(),
            [&](const std::weak_ptr<VolumeMixer::Observer>& wptr)
            {
                return wptr.expired() || wptr.lock() == pObserver;
            }
        ),
        m_observers.end()
    );
}

std::map<std::string, std::weak_ptr<AudioDevice>>
VolumeMixer::getDevices() const
{
    LOCK_GUARD(m_mutex);
    std::map<std::string, std::weak_ptr<AudioDevice>> result;
    for (const auto &entry : m_audioDevices)
    {
        result.emplace(entry.first, entry.second);
    }
    return result;
}

void
VolumeMixer::addDevice
(
    const std::string &audioDeviceId,
    std::shared_ptr<AudioDevice> pAudioDevice
)
{
    LOCK_GUARD(m_mutex);
    std::weak_ptr<AudioDevice> weakDevice = pAudioDevice;
    m_audioDevices[audioDeviceId] = std::move(pAudioDevice);
    dispatchToObservers(m_dispatcher, snapshotAndPrune(m_observers), [id = audioDeviceId, device = std::move(weakDevice)](Observer &obs) {
        obs.onAudioDeviceAdded(id, device);
    });
}

void
VolumeMixer::removeDevice
(
    const std::string &audioDeviceId
)
{
    LOCK_GUARD(m_mutex);
    m_audioDevices.erase(audioDeviceId);
    dispatchToObservers(m_dispatcher, snapshotAndPrune(m_observers), [id = audioDeviceId](Observer &obs) {
        obs.onAudioDeviceRemoved(id);
    });
}

#if !defined(_WIN32) && !defined(__APPLE__)
std::unique_ptr<VolumeMixer>
createVolumeMixer()
{
    throw std::runtime_error("vmx::createVolumeMixer() is not implemented for this platform");
}
#endif

} // namespace vmx
