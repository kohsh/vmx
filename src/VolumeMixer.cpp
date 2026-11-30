/* ==== Application Includes =============================================== */
#include <vmx/VolumeMixer.h>

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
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

    std::string name;
    std::string iconPath;
    State state = State::Unknown;
    float volume = 0.0f;
    bool bMuted = false;
    float peak = 0.0f;

    {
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

        if (bNotifyNow)
        {
            name = m_name;
            iconPath = m_iconPath;
            state = m_state;
            volume = m_volume;
            bMuted = m_bMuted;
            peak = m_peak;
        }
    }

    if (bNotifyNow)
    {
        pObserver->onNameChange(name);
        pObserver->onIconPathChange(iconPath);
        pObserver->onStateChange(state);
        pObserver->onVolumeChange(volume);
        pObserver->onMuteChange(bMuted);
        pObserver->onPeakSample(peak);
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
    std::vector<std::weak_ptr<Observer>> observers;
    {
        LOCK_GUARD(m_mutex);
        if (m_name == name) return;
        m_name = name;
        observers = snapshotAndPrune(m_observers);
    }
    dispatchToObservers(m_dispatcher, std::move(observers), [val = std::move(name)](Observer &obs) {
        obs.onNameChange(val);
    });
}

void
AudioSession::updateIconPath
(
    std::string iconPath
)
{
    std::vector<std::weak_ptr<Observer>> observers;
    {
        LOCK_GUARD(m_mutex);
        if (m_iconPath == iconPath) return;
        m_iconPath = iconPath;
        observers = snapshotAndPrune(m_observers);
    }
    dispatchToObservers(m_dispatcher, std::move(observers), [val = std::move(iconPath)](Observer &obs) {
        obs.onIconPathChange(val);
    });
}

void
AudioSession::updateState
(
    AudioSession::State state
)
{
    std::vector<std::weak_ptr<Observer>> observers;
    {
        LOCK_GUARD(m_mutex);
        if (m_state == state) return;
        m_state = state;
        observers = snapshotAndPrune(m_observers);
    }
    dispatchToObservers(m_dispatcher, std::move(observers), [state](Observer &obs) {
        obs.onStateChange(state);
    });
}

void
AudioSession::updateVolume
(
    float volume
)
{
    std::vector<std::weak_ptr<Observer>> observers;
    {
        LOCK_GUARD(m_mutex);
        if (m_volume == volume) return;
        m_volume = volume;
        observers = snapshotAndPrune(m_observers);
    }
    dispatchToObservers(m_dispatcher, std::move(observers), [volume](Observer &obs) {
        obs.onVolumeChange(volume);
    });
}

void
AudioSession::updateMute
(
    bool bMuted
)
{
    std::vector<std::weak_ptr<Observer>> observers;
    {
        LOCK_GUARD(m_mutex);
        if (m_bMuted == bMuted) return;
        m_bMuted = bMuted;
        observers = snapshotAndPrune(m_observers);
    }
    dispatchToObservers(m_dispatcher, std::move(observers), [bMuted](Observer &obs) {
        obs.onMuteChange(bMuted);
    });
}

void
AudioSession::updatePeakSample
(
    float peak
)
{
    std::vector<std::weak_ptr<Observer>> observers;
    {
        LOCK_GUARD(m_mutex);
        if (m_peak == peak) return;
        m_peak = peak;
        observers = snapshotAndPrune(m_observers);
    }
    dispatchToObservers(m_dispatcher, std::move(observers), [peak](Observer &obs) {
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

    std::string name;
    std::string iconPath;
    State state = State::Unknown;
    bool bIsDefaultDevice = false;
    float volume = 0.0f;
    bool bMuted = false;
    float peak = 0.0f;
    std::vector<std::pair<std::string, std::weak_ptr<AudioSession>>> sessions;

    {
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

        if (bNotifyNow)
        {
            name = m_name;
            iconPath = m_iconPath;
            state = m_state;
            bIsDefaultDevice = m_bIsDefaultDevice;
            volume = m_volume;
            bMuted = m_bMuted;
            peak = m_peak;
            sessions.reserve(m_audioSessions.size());
            for (const auto &entry : m_audioSessions)
            {
                sessions.emplace_back(entry.first, entry.second);
            }
        }
    }

    if (bNotifyNow)
    {
        pObserver->onNameChange(name);
        pObserver->onIconPathChange(iconPath);
        pObserver->onStateChange(state);
        pObserver->onDefaultChange(bIsDefaultDevice);
        pObserver->onVolumeChange(volume);
        pObserver->onMuteChange(bMuted);
        pObserver->onPeakSample(peak);

        for (const auto &entry : sessions)
        {
            pObserver->onAudioSessionAdded(entry.first, entry.second);
        }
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

void
AudioDevice::updateName
(
    std::string name
)
{
    std::vector<std::weak_ptr<Observer>> observers;
    {
        LOCK_GUARD(m_mutex);
        if (m_name == name) return;
        m_name = name;
        observers = snapshotAndPrune(m_observers);
    }
    dispatchToObservers(m_dispatcher, std::move(observers), [val = std::move(name)](Observer &obs) {
        obs.onNameChange(val);
    });
}

void
AudioDevice::updateIconPath
(
    std::string iconPath
)
{
    std::vector<std::weak_ptr<Observer>> observers;
    {
        LOCK_GUARD(m_mutex);
        if (m_iconPath == iconPath) return;
        m_iconPath = iconPath;
        observers = snapshotAndPrune(m_observers);
    }
    dispatchToObservers(m_dispatcher, std::move(observers), [val = std::move(iconPath)](Observer &obs) {
        obs.onIconPathChange(val);
    });
}

void
AudioDevice::updateState
(
    State state
)
{
    std::vector<std::weak_ptr<Observer>> observers;
    {
        LOCK_GUARD(m_mutex);
        if (m_state == state) return;
        m_state = state;
        observers = snapshotAndPrune(m_observers);
    }
    dispatchToObservers(m_dispatcher, std::move(observers), [state](Observer &obs) {
        obs.onStateChange(state);
    });
}

void
AudioDevice::updateDefault
(
    bool bIsDefaultDevice
)
{
    std::vector<std::weak_ptr<Observer>> observers;
    {
        LOCK_GUARD(m_mutex);
        if (m_bIsDefaultDevice == bIsDefaultDevice) return;
        m_bIsDefaultDevice = bIsDefaultDevice;
        observers = snapshotAndPrune(m_observers);
    }
    dispatchToObservers(m_dispatcher, std::move(observers), [bIsDefaultDevice](Observer &obs) {
        obs.onDefaultChange(bIsDefaultDevice);
    });
}

void
AudioDevice::updateVolume
(
    float volume
)
{
    std::vector<std::weak_ptr<Observer>> observers;
    {
        LOCK_GUARD(m_mutex);
        if (m_volume == volume) return;
        m_volume = volume;
        observers = snapshotAndPrune(m_observers);
    }
    dispatchToObservers(m_dispatcher, std::move(observers), [volume](Observer &obs) {
        obs.onVolumeChange(volume);
    });
}

void
AudioDevice::updateMute
(
    bool bMuted
)
{
    std::vector<std::weak_ptr<Observer>> observers;
    {
        LOCK_GUARD(m_mutex);
        if (m_bMuted == bMuted) return;
        m_bMuted = bMuted;
        observers = snapshotAndPrune(m_observers);
    }
    dispatchToObservers(m_dispatcher, std::move(observers), [bMuted](Observer &obs) {
        obs.onMuteChange(bMuted);
    });
}

void
AudioDevice::updatePeakSample
(
    float peak
)
{
    std::vector<std::weak_ptr<Observer>> observers;
    {
        LOCK_GUARD(m_mutex);
        if (m_peak == peak) return;
        m_peak = peak;
        observers = snapshotAndPrune(m_observers);
    }
    dispatchToObservers(m_dispatcher, std::move(observers), [peak](Observer &obs) {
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
    std::vector<std::weak_ptr<Observer>> observers;
    std::weak_ptr<AudioSession> weakSession = pAudioSession;
    {
        LOCK_GUARD(m_mutex);
        m_audioSessions[audioSessionId] = std::move(pAudioSession);
        observers = snapshotAndPrune(m_observers);
    }
    dispatchToObservers(m_dispatcher, std::move(observers), [id = audioSessionId, session = std::move(weakSession)](Observer &obs) {
        obs.onAudioSessionAdded(id, session);
    });
}

void
AudioDevice::removeSession
(
    const std::string &audioSessionId
)
{
    std::vector<std::weak_ptr<Observer>> observers;
    {
        LOCK_GUARD(m_mutex);
        m_audioSessions.erase(audioSessionId);
        observers = snapshotAndPrune(m_observers);
    }
    dispatchToObservers(m_dispatcher, std::move(observers), [id = audioSessionId](Observer &obs) {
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

    std::vector<std::pair<std::string, std::weak_ptr<AudioDevice>>> devices;

    {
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

        if (bNotifyNow)
        {
            devices.reserve(m_audioDevices.size());
            for (const auto &entry : m_audioDevices)
            {
                devices.emplace_back(entry.first, entry.second);
            }
        }
    }

    if (bNotifyNow)
    {
        for (const auto &entry : devices)
        {
            pObserver->onAudioDeviceAdded(entry.first, entry.second);
        }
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

void
VolumeMixer::addDevice
(
    const std::string &audioDeviceId,
    std::shared_ptr<AudioDevice> pAudioDevice
)
{
    std::vector<std::weak_ptr<Observer>> observers;
    std::weak_ptr<AudioDevice> weakDevice = pAudioDevice;
    {
        LOCK_GUARD(m_mutex);
        m_audioDevices[audioDeviceId] = std::move(pAudioDevice);
        observers = snapshotAndPrune(m_observers);
    }
    dispatchToObservers(m_dispatcher, std::move(observers), [id = audioDeviceId, device = std::move(weakDevice)](Observer &obs) {
        obs.onAudioDeviceAdded(id, device);
    });
}

void
VolumeMixer::removeDevice
(
    const std::string &audioDeviceId
)
{
    std::vector<std::weak_ptr<Observer>> observers;
    {
        LOCK_GUARD(m_mutex);
        m_audioDevices.erase(audioDeviceId);
        observers = snapshotAndPrune(m_observers);
    }
    dispatchToObservers(m_dispatcher, std::move(observers), [id = audioDeviceId](Observer &obs) {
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
