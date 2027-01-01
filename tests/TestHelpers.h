#pragma once

/* ==== VMX Includes ======================================================= */
#include <vmx/Log.h>
#include <vmx/VolumeMixer.h>
#include "NotificationDispatcher.h"

/* ==== GoogleTest Includes ================================================ */
#include <gmock/gmock.h>
#include <gtest/gtest.h>

/* ==== Standard Library Includes ========================================== */
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace vmx::test
{

inline void flushDispatcher()
{
    struct FlushState
    {
        std::mutex mutex;
        std::condition_variable cv;
        bool done = false;
    };

    auto dispatcher = NotificationDispatcher::acquire();
    auto state = std::make_shared<FlushState>();

    dispatcher->enqueue([state]()
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->done = true;
        state->cv.notify_one();
    });

    std::unique_lock<std::mutex> lock(state->mutex);
    ASSERT_TRUE(state->cv.wait_for(lock, std::chrono::seconds(2), [&]() { return state->done; }));
}

/** @brief Counts the log messages that contain a text, while it lives. */
class LogCounter
{
public:
    explicit LogCounter(std::string text)
    {
        setLogHandler([this, text = std::move(text)](LogLevel, const std::string &, const std::string &message)
        {
            if (message.find(text) != std::string::npos)
            {
                ++m_count;
            }
        });
    }
    ~LogCounter() { setLogHandler(nullptr); }
    LogCounter(const LogCounter &) = delete;
    LogCounter &operator=(const LogCounter &) = delete;

    int count() const { return m_count.load(); }

private:
    std::atomic<int> m_count{0};
};

class FakeAudioSession : public AudioSession
{
public:
    bool changeVolume(float volume) override { updateVolume(volume); return true; }
    bool changeMute(bool bMuted) override { updateMute(bMuted); return true; }

    void setName(std::string v) { updateName(std::move(v)); }
    void setIconPath(std::string v) { updateIconPath(std::move(v)); }
    void setState(State v) { updateState(v); }
    void setPeak(float v) { updatePeakSample(v); }
    void setProcessId(uint32_t v) { updateProcessId(v); }
    void setSystemSounds(bool v) { updateSystemSounds(v); }
    void setControlCapability(ControlCapability v) { updateControlCapability(v); }
};

class FakeAudioDevice : public AudioDevice
{
public:
    bool changeVolume(float volume) override { updateVolume(volume); return true; }
    bool changeMute(bool bMuted) override { updateMute(bMuted); return true; }

    void setName(std::string v) { updateName(std::move(v)); }
    void setIconPath(std::string v) { updateIconPath(std::move(v)); }
    void setState(State v) { updateState(v); }
    void setDefault(bool v) { updateDefault(v); }
    void setPeak(float v) { updatePeakSample(v); }
    void attachSession(const std::string &id, std::shared_ptr<AudioSession> session)
    {
        addSession(id, std::move(session));
    }
    void detachSession(const std::string &id) { removeSession(id); }
};

class FakeVolumeMixer : public VolumeMixer
{
public:
    void setPeakSamplingPeriod(std::chrono::milliseconds period) override { m_period.store(period); }
    void attachDevice(const std::string &id, std::shared_ptr<AudioDevice> device)
    {
        addDevice(id, std::move(device));
    }
    void detachDevice(const std::string &id) { removeDevice(id); }

    std::atomic<std::chrono::milliseconds> m_period{std::chrono::milliseconds(0)};
};

class MockSessionObserver : public AudioSession::Observer
{
public:
    MOCK_METHOD(void, onNameChange, (std::string name), (override));
    MOCK_METHOD(void, onIconPathChange, (std::string iconPath), (override));
    MOCK_METHOD(void, onStateChange, (AudioSession::State state), (override));
    MOCK_METHOD(void, onVolumeChange, (float volume), (override));
    MOCK_METHOD(void, onMuteChange, (bool bMuted), (override));
    MOCK_METHOD(void, onControlCapabilityChange, (AudioSession::ControlCapability capability), (override));
};

class MockDeviceObserver : public AudioDevice::Observer
{
public:
    MOCK_METHOD(void, onNameChange, (std::string name), (override));
    MOCK_METHOD(void, onIconPathChange, (std::string iconPath), (override));
    MOCK_METHOD(void, onStateChange, (AudioDevice::State state), (override));
    MOCK_METHOD(void, onDefaultChange, (bool bIsDefaultDevice), (override));
    MOCK_METHOD(void, onVolumeChange, (float volume), (override));
    MOCK_METHOD(void, onMuteChange, (bool bMuted), (override));
    MOCK_METHOD(void, onAudioSessionAdded, (const std::string &audioSessionId, std::weak_ptr<AudioSession> pAudioSession), (override));
    MOCK_METHOD(void, onAudioSessionRemoved, (const std::string &audioSessionId), (override));
};

class MockMixerObserver : public VolumeMixer::Observer
{
public:
    MOCK_METHOD(void, onAudioDeviceAdded, (const std::string &audioDeviceId, std::weak_ptr<AudioDevice> pAudioDevice), (override));
    MOCK_METHOD(void, onAudioDeviceRemoved, (const std::string &audioDeviceId), (override));
    MOCK_METHOD(void, onPeakSample, (const std::string &audioDeviceId, const std::string &audioSessionId, float peak), (override));
};

} // namespace vmx::test
