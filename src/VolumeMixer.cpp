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

template <typename ObserverT>
void
addUniqueObserver(
    std::vector<std::weak_ptr<ObserverT>> &observers,
    const std::shared_ptr<ObserverT> &pObserver
)
{
    auto isEqual = [&pObserver](const std::weak_ptr<ObserverT> &wptr)
    {
        return wptr.lock() == pObserver;
    };
    if (std::find_if(observers.begin(), observers.end(), isEqual) == observers.end())
    {
        observers.emplace_back(pObserver);
    }
}

template <typename ObserverT>
void
eraseObserver(
    std::vector<std::weak_ptr<ObserverT>> &observers,
    const std::shared_ptr<ObserverT> &pObserver
)
{
    observers.erase(
        std::remove_if(
            observers.begin(),
            observers.end(),
            [&pObserver](const std::weak_ptr<ObserverT> &wptr)
            {
                return wptr.expired() || wptr.lock() == pObserver;
            }
        ),
        observers.end()
    );
}

template <typename MutexT, typename ValueT, typename EqualFn, typename ObserverT>
void
updateFieldAndNotify(
    MutexT &mutex,
    ValueT &field,
    ValueT newValue,
    EqualFn equalFn,
    const std::shared_ptr<NotificationDispatcher> &dispatcher,
    std::vector<std::weak_ptr<ObserverT>> &observers,
    void (ObserverT::*callback)(ValueT)
)
{
    std::lock_guard<MutexT> lock(mutex);
    if (equalFn(field, newValue))
    {
        return;
    }
    field = newValue;
    dispatchToObservers(dispatcher, snapshotAndPrune(observers), [val = std::move(newValue), callback](ObserverT &obs) {
        (obs.*callback)(val);
    });
}

template <typename MutexT, typename ValueT, typename ObserverT>
void
updateFieldAndNotify(
    MutexT &mutex,
    ValueT &field,
    ValueT newValue,
    const std::shared_ptr<NotificationDispatcher> &dispatcher,
    std::vector<std::weak_ptr<ObserverT>> &observers,
    void (ObserverT::*callback)(ValueT)
)
{
    updateFieldAndNotify(
        mutex,
        field,
        std::move(newValue),
        std::equal_to<ValueT>{},
        dispatcher,
        observers,
        callback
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
    addUniqueObserver(m_observers, pObserver);

    if (bNotifyNow && m_dispatcher)
    {
        std::weak_ptr<AudioSession::Observer> weakObs = pObserver;
        std::string name = m_name;
        std::string iconPath = m_iconPath;
        State state = m_state;
        float volume = m_volume;
        bool bMuted = m_bMuted;
        float peak = m_peak;
        ControlCapability capability = m_controlCapability;

        m_dispatcher->enqueue(
            [weakObs = std::move(weakObs),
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
    eraseObserver(m_observers, pObserver);
}

void
AudioSession::updateName(std::string name)
{
    updateFieldAndNotify(m_mutex, m_name, std::move(name), m_dispatcher, m_observers, &Observer::onNameChange);
}

void
AudioSession::updateIconPath(std::string iconPath)
{
    updateFieldAndNotify(m_mutex, m_iconPath, std::move(iconPath), m_dispatcher, m_observers, &Observer::onIconPathChange);
}

void
AudioSession::updateState(AudioSession::State state)
{
    updateFieldAndNotify(m_mutex, m_state, state, m_dispatcher, m_observers, &Observer::onStateChange);
}

void
AudioSession::updateVolume(float volume)
{
    updateFieldAndNotify(
        m_mutex,
        m_volume,
        volume,
        [](float a, float b) { return floatNearlyEqual(a, b); },
        m_dispatcher,
        m_observers,
        &Observer::onVolumeChange
    );
}

void
AudioSession::updateMute(bool bMuted)
{
    updateFieldAndNotify(m_mutex, m_bMuted, bMuted, m_dispatcher, m_observers, &Observer::onMuteChange);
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
AudioSession::updateControlCapability(ControlCapability capability)
{
    updateFieldAndNotify(
        m_mutex,
        m_controlCapability,
        capability,
        m_dispatcher,
        m_observers,
        &Observer::onControlCapabilityChange
    );
}

void
AudioSession::updatePeakSample(float peak)
{
    updateFieldAndNotify(
        m_mutex,
        m_peak,
        peak,
        [](float a, float b) { return floatNearlyEqual(a, b); },
        m_dispatcher,
        m_observers,
        &Observer::onPeakSample
    );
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
    addUniqueObserver(m_observers, pObserver);

    if (bNotifyNow && m_dispatcher)
    {
        std::weak_ptr<AudioDevice::Observer> weakObs = pObserver;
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
            [weakObs = std::move(weakObs),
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
    eraseObserver(m_observers, pObserver);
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
AudioDevice::updateName(std::string name)
{
    updateFieldAndNotify(m_mutex, m_name, std::move(name), m_dispatcher, m_observers, &Observer::onNameChange);
}

void
AudioDevice::updateIconPath(std::string iconPath)
{
    updateFieldAndNotify(m_mutex, m_iconPath, std::move(iconPath), m_dispatcher, m_observers, &Observer::onIconPathChange);
}

void
AudioDevice::updateState(State state)
{
    updateFieldAndNotify(m_mutex, m_state, state, m_dispatcher, m_observers, &Observer::onStateChange);
}

void
AudioDevice::updateDefault(bool bIsDefaultDevice)
{
    updateFieldAndNotify(m_mutex, m_bIsDefaultDevice, bIsDefaultDevice, m_dispatcher, m_observers, &Observer::onDefaultChange);
}

void
AudioDevice::updateVolume(float volume)
{
    updateFieldAndNotify(
        m_mutex,
        m_volume,
        volume,
        [](float a, float b) { return floatNearlyEqual(a, b); },
        m_dispatcher,
        m_observers,
        &Observer::onVolumeChange
    );
}

void
AudioDevice::updateMute(bool bMuted)
{
    updateFieldAndNotify(m_mutex, m_bMuted, bMuted, m_dispatcher, m_observers, &Observer::onMuteChange);
}

void
AudioDevice::updatePeakSample(float peak)
{
    updateFieldAndNotify(
        m_mutex,
        m_peak,
        peak,
        [](float a, float b) { return floatNearlyEqual(a, b); },
        m_dispatcher,
        m_observers,
        &Observer::onPeakSample
    );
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
    addUniqueObserver(m_observers, pObserver);

    if (bNotifyNow && m_dispatcher)
    {
        std::weak_ptr<VolumeMixer::Observer> weakObs = pObserver;
        std::vector<std::pair<std::string, std::weak_ptr<AudioDevice>>> devices;
        devices.reserve(m_audioDevices.size());
        for (const auto &entry : m_audioDevices)
        {
            devices.emplace_back(entry.first, entry.second);
        }

        m_dispatcher->enqueue(
            [weakObs = std::move(weakObs), devices = std::move(devices)]()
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
    eraseObserver(m_observers, pObserver);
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
