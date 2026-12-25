#include "FuzzInput.h"

#include <vmx/mock/FakeAudioDevice.h>
#include <vmx/mock/FakeAudioSession.h>
#include <vmx/mock/FakeVolumeMixer.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{

using vmx::AudioDevice;
using vmx::AudioSession;
using vmx::PeakRate;
using vmx::VolumeMixer;
using vmx::mock::FakeAudioDevice;
using vmx::mock::FakeAudioSession;
using vmx::mock::FakeVolumeMixer;

constexpr std::array<const char *, 4> kDevIds = { "d0", "d1", "d2", "d3" };
constexpr std::array<const char *, 4> kSessIds = { "s0", "s1", "s2", "s3" };
constexpr std::array<PeakRate, 6> kRates = {
    PeakRate::Off, PeakRate::Hz2_5, PeakRate::Hz5, PeakRate::Hz10, PeakRate::Hz20, PeakRate::Hz40
};

struct RecordingMixerObserver final
  : public VolumeMixer::Observer,
    public std::enable_shared_from_this<RecordingMixerObserver>
{
    explicit RecordingMixerObserver(VolumeMixer *mixer)
      : m_mixer(mixer)
    {
    }

    void onAudioDeviceAdded(const std::string &id, std::weak_ptr<AudioDevice> dev) override
    {
        bool doThrow = false;
        bool doReentrant = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            FUZZ_CHECK(!m_removedAfterFlush);
            m_deviceHistory[id].push_back(true);
            m_addedDevices.push_back(id);
            doThrow = m_throwNext;
            m_throwNext = false;
            doReentrant = m_reentrantNext;
            m_reentrantNext = false;
        }
        (void)dev.lock();
        if (doReentrant && m_mixer != nullptr)
        {
            (void)m_mixer->getDevices();
            m_mixer->setPeakRate(shared_from_this(), PeakRate::Hz20);
        }
        if (doThrow)
        {
            throw std::runtime_error("fuzz-mixer-obs");
        }
    }

    void onAudioDeviceRemoved(const std::string &id) override
    {
        bool doThrow = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            FUZZ_CHECK(!m_removedAfterFlush);
            m_deviceHistory[id].push_back(false);
            m_removedDevices.push_back(id);
            doThrow = m_throwNext;
            m_throwNext = false;
        }
        if (doThrow)
        {
            throw std::runtime_error("fuzz-mixer-obs");
        }
    }

    void onPeakSample(const std::string &devId, const std::string &sessId, float peak) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        FUZZ_CHECK(!m_removedAfterFlush);
        FUZZ_CHECK(std::isfinite(peak) && peak >= 0.0f);
        m_peaks.push_back({ devId, sessId, peak });
    }

    void setThrowNext(bool v)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_throwNext = v;
    }

    void setReentrantNext(bool v)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_reentrantNext = v;
    }

    void markRemoved()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_removedAfterFlush = true;
    }

    void checkStorySequential(const std::array<std::vector<bool>, 4> &expectedHistory)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (size_t di = 0; di < kDevIds.size(); ++di)
        {
            const std::string id = kDevIds[di];
            auto it = m_deviceHistory.find(id);
            const std::vector<bool> empty;
            const auto &actual = (it == m_deviceHistory.end()) ? empty : it->second;
            FUZZ_CHECK(actual == expectedHistory[di]);
        }
    }

    size_t removedCountFor(const std::string &id)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return static_cast<size_t>(std::count(m_removedDevices.begin(), m_removedDevices.end(), id));
    }

private:
    struct PeakRecord
    {
        std::string dev;
        std::string sess;
        float peak;
    };

    VolumeMixer *m_mixer = nullptr;
    std::mutex m_mutex;
    bool m_throwNext = false;
    bool m_reentrantNext = false;
    bool m_removedAfterFlush = false;
    std::map<std::string, std::vector<bool>> m_deviceHistory;
    std::vector<std::string> m_addedDevices;
    std::vector<std::string> m_removedDevices;
    std::vector<PeakRecord> m_peaks;
};

struct RecordingDeviceObserver final
  : public AudioDevice::Observer,
    public std::enable_shared_from_this<RecordingDeviceObserver>
{
    explicit RecordingDeviceObserver(AudioDevice *dev)
      : m_dev(dev)
    {
    }

    void onNameChange(std::string name) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        FUZZ_CHECK(!m_removedAfterFlush);
        m_lastName = std::move(name);
        m_hasName = true;
    }

    void onIconPathChange(std::string iconPath) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        FUZZ_CHECK(!m_removedAfterFlush);
        m_lastIcon = std::move(iconPath);
        m_hasIcon = true;
    }

    void onStateChange(AudioDevice::State state) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        FUZZ_CHECK(!m_removedAfterFlush);
        m_lastState = state;
        m_hasState = true;
    }

    void onDefaultChange(bool bDefault) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        FUZZ_CHECK(!m_removedAfterFlush);
        m_lastDefault = bDefault;
        m_hasDefault = true;
    }

    void onVolumeChange(float volume) override
    {
        bool doThrow = false;
        bool doReentrant = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            FUZZ_CHECK(!m_removedAfterFlush);
            FUZZ_CHECK(std::isfinite(volume) && volume >= 0.0f && volume <= 1.0f);
            m_lastVolume = volume;
            m_hasVolume = true;
            ++m_volumeCount;
            doThrow = m_throwNext;
            m_throwNext = false;
            doReentrant = m_reentrantNext;
            m_reentrantNext = false;
        }
        if (doReentrant && m_dev != nullptr)
        {
            (void)m_dev->getVolume();
            (void)m_dev->getSessions();
        }
        if (doThrow)
        {
            throw std::runtime_error("fuzz-dev-obs");
        }
    }

    void onMuteChange(bool bMuted) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        FUZZ_CHECK(!m_removedAfterFlush);
        m_lastMute = bMuted;
        m_hasMute = true;
    }

    void onAudioSessionAdded(const std::string &id, std::weak_ptr<AudioSession> sess) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        FUZZ_CHECK(!m_removedAfterFlush);
        m_sessionHistory[id].push_back(true);
        (void)sess.lock();
    }

    void onAudioSessionRemoved(const std::string &id) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        FUZZ_CHECK(!m_removedAfterFlush);
        m_sessionHistory[id].push_back(false);
    }

    void setThrowNext(bool v)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_throwNext = v;
    }

    void setReentrantNext(bool v)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_reentrantNext = v;
    }

    void markRemoved()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_removedAfterFlush = true;
    }

    size_t volumeCount()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_volumeCount;
    }

    void checkMatchesGetters(
        const AudioDevice &dev,
        bool checkSessionOrder,
        const std::array<std::vector<bool>, 4> &expectedSessHistory
    )
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_hasName)    { FUZZ_CHECK(m_lastName == dev.getName()); }
        if (m_hasIcon)    { FUZZ_CHECK(m_lastIcon == dev.getIconPath()); }
        if (m_hasState)   { FUZZ_CHECK(m_lastState == dev.getState()); }
        if (m_hasDefault) { FUZZ_CHECK(m_lastDefault == dev.isDefault()); }
        if (m_hasVolume)  { FUZZ_CHECK(m_lastVolume == dev.getVolume()); }
        if (m_hasMute)    { FUZZ_CHECK(m_lastMute == dev.isMuted()); }

        if (checkSessionOrder)
        {
            for (size_t si = 0; si < kSessIds.size(); ++si)
            {
                auto it = m_sessionHistory.find(kSessIds[si]);
                const std::vector<bool> empty;
                const auto &actual = (it == m_sessionHistory.end()) ? empty : it->second;
                FUZZ_CHECK(actual == expectedSessHistory[si]);
            }
        }
    }

    size_t sessionRemovedCount(const std::string &id)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_sessionHistory.find(id);
        if (it == m_sessionHistory.end())
        {
            return 0u;
        }
        return static_cast<size_t>(std::count(it->second.begin(), it->second.end(), false));
    }

private:
    AudioDevice *m_dev = nullptr;
    std::mutex m_mutex;
    bool m_throwNext = false;
    bool m_reentrantNext = false;
    bool m_removedAfterFlush = false;
    bool m_hasName = false;
    bool m_hasIcon = false;
    bool m_hasState = false;
    bool m_hasDefault = false;
    bool m_hasVolume = false;
    bool m_hasMute = false;
    std::string m_lastName;
    std::string m_lastIcon;
    AudioDevice::State m_lastState = AudioDevice::State::Unknown;
    bool m_lastDefault = false;
    float m_lastVolume = 0.0f;
    bool m_lastMute = false;
    size_t m_volumeCount = 0;
    std::map<std::string, std::vector<bool>> m_sessionHistory;
};

struct RecordingSessionObserver final
  : public AudioSession::Observer,
    public std::enable_shared_from_this<RecordingSessionObserver>
{
    explicit RecordingSessionObserver(AudioSession *sess)
      : m_sess(sess)
    {
    }

    void onNameChange(std::string name) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        FUZZ_CHECK(!m_removedAfterFlush);
        m_lastName = std::move(name);
        m_hasName = true;
    }

    void onIconPathChange(std::string iconPath) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        FUZZ_CHECK(!m_removedAfterFlush);
        m_lastIcon = std::move(iconPath);
        m_hasIcon = true;
    }

    void onStateChange(AudioSession::State state) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        FUZZ_CHECK(!m_removedAfterFlush);
        m_lastState = state;
        m_hasState = true;
    }

    void onVolumeChange(float volume) override
    {
        bool doThrow = false;
        bool doReentrant = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            FUZZ_CHECK(!m_removedAfterFlush);
            FUZZ_CHECK(std::isfinite(volume) && volume >= 0.0f && volume <= 1.0f);
            m_lastVolume = volume;
            m_hasVolume = true;
            ++m_volumeCount;
            doThrow = m_throwNext;
            m_throwNext = false;
            doReentrant = m_reentrantNext;
            m_reentrantNext = false;
        }
        if (doReentrant && m_sess != nullptr)
        {
            (void)m_sess->getVolume();
            (void)m_sess->canControlVolume();
        }
        if (doThrow)
        {
            throw std::runtime_error("fuzz-sess-obs");
        }
    }

    void onMuteChange(bool bMuted) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        FUZZ_CHECK(!m_removedAfterFlush);
        m_lastMute = bMuted;
        m_hasMute = true;
    }

    void onControlCapabilityChange(AudioSession::ControlCapability cap) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        FUZZ_CHECK(!m_removedAfterFlush);
        m_lastCap = cap;
        m_hasCap = true;
    }

    void setThrowNext(bool v)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_throwNext = v;
    }

    void setReentrantNext(bool v)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_reentrantNext = v;
    }

    void markRemoved()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_removedAfterFlush = true;
    }

    size_t volumeCount()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_volumeCount;
    }

    void checkMatchesGetters(const AudioSession &sess)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_hasName)  { FUZZ_CHECK(m_lastName == sess.getName()); }
        if (m_hasIcon)  { FUZZ_CHECK(m_lastIcon == sess.getIconPath()); }
        if (m_hasState) { FUZZ_CHECK(m_lastState == sess.getState()); }
        if (m_hasVolume){ FUZZ_CHECK(m_lastVolume == sess.getVolume()); }
        if (m_hasMute)  { FUZZ_CHECK(m_lastMute == sess.isMuted()); }
        if (m_hasCap)   { FUZZ_CHECK(m_lastCap == sess.getControlCapability()); }
    }

private:
    AudioSession *m_sess = nullptr;
    std::mutex m_mutex;
    bool m_throwNext = false;
    bool m_reentrantNext = false;
    bool m_removedAfterFlush = false;
    bool m_hasName = false;
    bool m_hasIcon = false;
    bool m_hasState = false;
    bool m_hasVolume = false;
    bool m_hasMute = false;
    bool m_hasCap = false;
    std::string m_lastName;
    std::string m_lastIcon;
    AudioSession::State m_lastState = AudioSession::State::Unknown;
    float m_lastVolume = 0.0f;
    bool m_lastMute = false;
    AudioSession::ControlCapability m_lastCap = AudioSession::ControlCapability::Full;
    size_t m_volumeCount = 0;
};

struct Op
{
    uint8_t threadIdx = 0;
    uint8_t code = 0;
    uint8_t idx = 0;
    uint8_t aux = 0;
    bool flag = false;
    float fval = 0.0f;
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    vmx::fuzz::FuzzInput input(data, size);

    const size_t threadCount = input.range<size_t>(1, 3);
    const size_t opCount = input.range<size_t>(1, 48);

    std::vector<Op> ops(opCount);
    for (size_t i = 0; i < opCount; ++i)
    {
        ops[i].threadIdx = static_cast<uint8_t>(input.u8() % threadCount);
        ops[i].code = input.u8() % 20u;
        ops[i].idx = input.u8();
        ops[i].aux = input.u8();
        ops[i].flag = input.bit();
        ops[i].fval = input.levelFloat();
    }

    auto mixer = std::make_shared<FakeVolumeMixer>();
    std::array<std::shared_ptr<FakeAudioDevice>, 4> devices;
    std::array<std::shared_ptr<FakeAudioSession>, 4> sessions;
    for (size_t i = 0; i < 4; ++i)
    {
        devices[i] = std::make_shared<FakeAudioDevice>("Dev" + std::to_string(i), i == 0, 0.5f, false);
        sessions[i] = std::make_shared<FakeAudioSession>("Sess" + std::to_string(i), static_cast<uint32_t>(100 + i), 0.5f, false);
    }

    std::array<std::shared_ptr<RecordingMixerObserver>, 3> mixerObs;
    std::array<std::shared_ptr<RecordingDeviceObserver>, 3> devObs;
    std::array<std::shared_ptr<RecordingSessionObserver>, 3> sessObs;
    for (size_t i = 0; i < 3; ++i)
    {
        mixerObs[i] = std::make_shared<RecordingMixerObserver>(mixer.get());
        devObs[i] = std::make_shared<RecordingDeviceObserver>(devices[0].get());
        sessObs[i] = std::make_shared<RecordingSessionObserver>(sessions[0].get());
    }

    if (threadCount == 1)
    {
        std::array<bool, 4> devAttached{};
        std::array<int, 4> sessOnDev0{};
        std::array<bool, 3> mixerObsReg{};
        std::array<bool, 3> devObsReg{};
        std::array<bool, 3> sessObsReg{};
        std::array<std::array<std::vector<bool>, 4>, 3> expectedDevHistory{};
        std::array<std::array<std::vector<bool>, 4>, 3> expectedSessHistory{};
        std::array<std::array<size_t, 4>, 3> expectedDevRemovals{};
        std::array<std::array<size_t, 4>, 3> expectedSessRemovals{};

        for (const Op &op : ops)
        {
            const size_t d = op.idx % 4u;
            const size_t s = op.aux % 4u;
            const size_t o = op.idx % 3u;

            switch (op.code)
            {
                case 0:
                    mixer->addFakeDevice(kDevIds[d], devices[d]);
                    devAttached[d] = true;
                    for (size_t oi = 0; oi < 3; ++oi)
                    {
                        if (mixerObsReg[oi]) { expectedDevHistory[oi][d].push_back(true); }
                    }
                    break;
                case 1:
                    if (devAttached[d])
                    {
                        mixer->removeFakeDevice(kDevIds[d]);
                        for (size_t oi = 0; oi < 3; ++oi)
                        {
                            if (mixerObsReg[oi] && mixerObs[oi])
                            {
                                expectedDevRemovals[oi][d] += 1u;
                                expectedDevHistory[oi][d].push_back(false);
                            }
                        }
                        devAttached[d] = false;
                    }
                    break;
                case 2:
                    devices[d]->addFakeSession(kSessIds[s], sessions[s]);
                    if (d == 0)
                    {
                        sessOnDev0[s] = 1;
                        for (size_t oi = 0; oi < 3; ++oi)
                        {
                            if (devObsReg[oi]) { expectedSessHistory[oi][s].push_back(true); }
                        }
                    }
                    break;
                case 3:
                    if (d != 0 || sessOnDev0[s] != 0)
                    {
                        devices[d]->removeFakeSession(kSessIds[s]);
                        if (d == 0)
                        {
                            for (size_t oi = 0; oi < 3; ++oi)
                            {
                                if (devObsReg[oi] && devObs[oi])
                                {
                                    expectedSessRemovals[oi][s] += 1u;
                                    expectedSessHistory[oi][s].push_back(false);
                                }
                            }
                            sessOnDev0[s] = 0;
                        }
                    }
                    break;
                case 4:
                    if (!mixerObs[o])
                    {
                        mixerObs[o] = std::make_shared<RecordingMixerObserver>(mixer.get());
                        mixerObsReg[o] = false;
                        for (auto &vec : expectedDevHistory[o]) { vec.clear(); }
                    }
                    if (op.flag)
                    {
                        for (size_t di = 0; di < 4; ++di)
                        {
                            if (devAttached[di])
                            {
                                expectedDevHistory[o][di].push_back(true);
                            }
                        }
                    }
                    mixer->addObserver(mixerObs[o], op.flag, kRates[op.aux % kRates.size()]);
                    mixerObsReg[o] = true;
                    break;
                case 5:
                    if (mixerObs[o])
                    {
                        vmx::fuzz::flushDispatcher();
                        mixer->removeObserver(mixerObs[o]);
                        mixerObs[o]->markRemoved();
                        mixerObsReg[o] = false;
                        expectedDevRemovals[o].fill(0);
                        for (auto &vec : expectedDevHistory[o]) { vec.clear(); }
                        // Trigger a change after removal to confirm nothing is delivered.
                        devices[0]->emitPeak(0.5f);
                        vmx::fuzz::flushDispatcher();
                        mixerObs[o] = std::make_shared<RecordingMixerObserver>(mixer.get());
                    }
                    break;
                case 6:
                    if (mixerObsReg[o] && mixerObs[o])
                    {
                        vmx::fuzz::flushDispatcher();
                        mixerObs[o].reset();
                        mixerObsReg[o] = false;
                        expectedDevRemovals[o].fill(0);
                        for (auto &vec : expectedDevHistory[o]) { vec.clear(); }
                    }
                    break;
                case 7:
                    if (!devObs[o])
                    {
                        devObs[o] = std::make_shared<RecordingDeviceObserver>(devices[0].get());
                        devObsReg[o] = false;
                        for (auto &vec : expectedSessHistory[o]) { vec.clear(); }
                    }
                    if (op.flag)
                    {
                        for (size_t si = 0; si < 4; ++si)
                        {
                            if (sessOnDev0[si] != 0)
                            {
                                expectedSessHistory[o][si].push_back(true);
                            }
                        }
                    }
                    devices[0]->addObserver(devObs[o], op.flag);
                    devObsReg[o] = true;
                    break;
                case 8:
                    if (devObs[o])
                    {
                        vmx::fuzz::flushDispatcher();
                        devices[0]->removeObserver(devObs[o]);
                        devObs[o]->markRemoved();
                        devObsReg[o] = false;
                        expectedSessRemovals[o].fill(0);
                        for (auto &vec : expectedSessHistory[o]) { vec.clear(); }
                        devices[0]->emitName("AfterRemove");
                        vmx::fuzz::flushDispatcher();
                        devObs[o] = std::make_shared<RecordingDeviceObserver>(devices[0].get());
                    }
                    break;
                case 9:
                    if (!sessObs[o])
                    {
                        sessObs[o] = std::make_shared<RecordingSessionObserver>(sessions[0].get());
                        sessObsReg[o] = false;
                    }
                    sessions[0]->addObserver(sessObs[o], op.flag);
                    sessObsReg[o] = true;
                    break;
                case 10:
                    if (sessObs[o])
                    {
                        vmx::fuzz::flushDispatcher();
                        sessions[0]->removeObserver(sessObs[o]);
                        sessObs[o]->markRemoved();
                        sessObsReg[o] = false;
                        sessions[0]->emitName("AfterRemove");
                        vmx::fuzz::flushDispatcher();
                        sessObs[o] = std::make_shared<RecordingSessionObserver>(sessions[0].get());
                    }
                    break;
                case 11:
                {
                    const float prevVol = devices[d]->getVolume();
                    const bool applied = op.flag ? devices[d]->changeVolume(op.fval)
                                                 : (devices[d]->emitVolume(op.fval), true);
                    (void)applied;
                    if (!std::isfinite(op.fval))
                    {
                        FUZZ_CHECK(devices[d]->getVolume() == prevVol);
                    }
                    else
                    {
                        const float v = devices[d]->getVolume();
                        FUZZ_CHECK(std::isfinite(v) && v >= 0.0f && v <= 1.0f);
                    }
                    break;
                }
                case 12:
                {
                    const float prevPeak = devices[d]->getPeak();
                    devices[d]->emitPeak(op.fval);
                    if (!std::isfinite(op.fval))
                    {
                        FUZZ_CHECK(devices[d]->getPeak() == prevPeak);
                    }
                    else
                    {
                        const float p = devices[d]->getPeak();
                        FUZZ_CHECK(std::isfinite(p) && p >= 0.0f);
                        if (op.fval > 1.0f)
                        {
                            FUZZ_CHECK(p == op.fval);
                        }
                    }
                    break;
                }
                case 13:
                {
                    const float prevVol = sessions[s]->getVolume();
                    const bool applied = op.flag ? sessions[s]->changeVolume(op.fval)
                                                 : (sessions[s]->emitVolume(op.fval), true);
                    (void)applied;
                    if (!std::isfinite(op.fval))
                    {
                        FUZZ_CHECK(sessions[s]->getVolume() == prevVol);
                    }
                    else
                    {
                        const float v = sessions[s]->getVolume();
                        FUZZ_CHECK(std::isfinite(v) && v >= 0.0f && v <= 1.0f);
                    }
                    break;
                }
                case 14:
                {
                    const float prevPeak = sessions[s]->getPeak();
                    sessions[s]->emitPeak(op.fval);
                    if (!std::isfinite(op.fval))
                    {
                        FUZZ_CHECK(sessions[s]->getPeak() == prevPeak);
                    }
                    else
                    {
                        const float p = sessions[s]->getPeak();
                        FUZZ_CHECK(std::isfinite(p) && p >= 0.0f);
                        if (op.fval > 1.0f)
                        {
                            FUZZ_CHECK(p == op.fval);
                        }
                    }
                    break;
                }
                case 15:
                    devices[d]->emitMute(op.flag);
                    sessions[s]->emitMute(op.flag);
                    break;
                case 16:
                    devices[d]->emitName("D" + std::to_string(op.aux));
                    devices[d]->emitDefault(op.flag);
                    devices[d]->emitState(static_cast<AudioDevice::State>(op.aux % 5u));
                    break;
                case 17:
                    sessions[s]->emitName("S" + std::to_string(op.aux));
                    sessions[s]->emitState(static_cast<AudioSession::State>(op.aux % 4u));
                    sessions[s]->emitControlCapability(static_cast<AudioSession::ControlCapability>(op.aux % 3u));
                    break;
                case 18:
                    if (mixerObs[o]) { mixerObs[o]->setThrowNext(op.flag); mixerObs[o]->setReentrantNext(!op.flag); }
                    if (devObs[o])   { devObs[o]->setThrowNext(op.flag); devObs[o]->setReentrantNext(!op.flag); }
                    if (sessObs[o])  { sessObs[o]->setThrowNext(op.flag); sessObs[o]->setReentrantNext(!op.flag); }
                    break;
                default:
                    devices[d]->setFailBackend(op.flag);
                    sessions[s]->setFailBackend(op.flag);
                    break;
            }
        }

        // Explicitly check non-finite level does not notify when value is unchanged.
        if (devObsReg[0] && devObs[0])
        {
            vmx::fuzz::flushDispatcher();
            const size_t beforeCount = devObs[0]->volumeCount();
            const float beforeVol = devices[0]->getVolume();
            devices[0]->emitVolume(std::numeric_limits<float>::quiet_NaN());
            devices[0]->emitVolume(std::numeric_limits<float>::infinity());
            vmx::fuzz::flushDispatcher();
            FUZZ_CHECK(devices[0]->getVolume() == beforeVol);
            FUZZ_CHECK(devObs[0]->volumeCount() == beforeCount);
        }
        if (sessObsReg[0] && sessObs[0])
        {
            vmx::fuzz::flushDispatcher();
            const size_t beforeCount = sessObs[0]->volumeCount();
            const float beforeVol = sessions[0]->getVolume();
            sessions[0]->emitVolume(std::numeric_limits<float>::quiet_NaN());
            sessions[0]->emitVolume(-std::numeric_limits<float>::infinity());
            vmx::fuzz::flushDispatcher();
            FUZZ_CHECK(sessions[0]->getVolume() == beforeVol);
            FUZZ_CHECK(sessObs[0]->volumeCount() == beforeCount);
        }

        vmx::fuzz::flushDispatcher();

        for (size_t oi = 0; oi < 3; ++oi)
        {
            if (mixerObsReg[oi] && mixerObs[oi])
            {
                mixerObs[oi]->checkStorySequential(expectedDevHistory[oi]);
                for (size_t di = 0; di < 4; ++di)
                {
                    FUZZ_CHECK(mixerObs[oi]->removedCountFor(kDevIds[di]) == expectedDevRemovals[oi][di]);
                }
            }
            if (devObsReg[oi] && devObs[oi])
            {
                devObs[oi]->checkMatchesGetters(*devices[0], true, expectedSessHistory[oi]);
                for (size_t si = 0; si < 4; ++si)
                {
                    FUZZ_CHECK(devObs[oi]->sessionRemovedCount(kSessIds[si]) == expectedSessRemovals[oi][si]);
                }
            }
            if (sessObsReg[oi] && sessObs[oi])
            {
                sessObs[oi]->checkMatchesGetters(*sessions[0]);
            }
        }
        (void)devAttached;
        (void)sessOnDev0;
    }
    else
    {
        // Multi-threaded mode for TSan coverage across 2 or 3 threads.
        std::array<bool, 3> mixerReg{};
        std::array<bool, 3> devReg{};
        std::array<bool, 3> sessReg{};
        mixer->addObserver(mixerObs[0], true, PeakRate::Hz40);
        mixerReg[0] = true;
        devices[0]->addObserver(devObs[0], true);
        devReg[0] = true;
        sessions[0]->addObserver(sessObs[0], true);
        sessReg[0] = true;

        std::vector<std::thread> threads;
        for (size_t t = 0; t < threadCount; ++t)
        {
            threads.emplace_back([&, t]()
            {
                for (const Op &op : ops)
                {
                    if ((op.threadIdx % threadCount) != t)
                    {
                        continue;
                    }
                    const size_t d = op.idx % 4u;
                    const size_t s = op.aux % 4u;
                    const size_t o = 1u + (op.idx % 2u);
                    switch (op.code % 12u)
                    {
                        case 0: mixer->addFakeDevice(kDevIds[d], devices[d]); break;
                        case 1: mixer->removeFakeDevice(kDevIds[d]); break;
                        case 2: devices[d]->addFakeSession(kSessIds[s], sessions[s]); break;
                        case 3: devices[d]->removeFakeSession(kSessIds[s]); break;
                        case 4: devices[d]->emitVolume(op.fval); break;
                        case 5: devices[d]->emitPeak(op.fval); break;
                        case 6: sessions[s]->emitVolume(op.fval); break;
                        case 7: sessions[s]->emitPeak(op.fval); break;
                        case 8:
                            mixer->addObserver(mixerObs[o], op.flag, kRates[op.aux % kRates.size()]);
                            break;
                        case 9:
                            mixer->removeObserver(mixerObs[o]);
                            break;
                        case 10:
                            devices[0]->addObserver(devObs[o], op.flag);
                            break;
                        default:
                            sessions[0]->addObserver(sessObs[o], op.flag);
                            break;
                    }
                }
            });
        }

        for (auto &th : threads)
        {
            th.join();
        }
        vmx::fuzz::flushDispatcher();

        for (size_t i = 0; i < 4; ++i)
        {
            const float dv = devices[i]->getVolume();
            const float dp = devices[i]->getPeak();
            const float sv = sessions[i]->getVolume();
            const float sp = sessions[i]->getPeak();
            FUZZ_CHECK(std::isfinite(dv) && dv >= 0.0f && dv <= 1.0f);
            FUZZ_CHECK(std::isfinite(dp) && dp >= 0.0f);
            FUZZ_CHECK(std::isfinite(sv) && sv >= 0.0f && sv <= 1.0f);
            FUZZ_CHECK(std::isfinite(sp) && sp >= 0.0f);
        }

        const std::array<std::vector<bool>, 4> noOrder{};
        if (devReg[0])  { devObs[0]->checkMatchesGetters(*devices[0], false, noOrder); }
        if (sessReg[0]) { sessObs[0]->checkMatchesGetters(*sessions[0]); }
        (void)mixerReg;
    }

    return 0;
}
