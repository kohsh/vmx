/**
 * @file LinuxBackendTest.cpp
 * @brief The Linux backend against a real sound server with virtual devices.
 *
 * `sound_server.sh` runs it once with PipeWire and once with PulseAudio. `pactl` plays the
 * part of another mixer, and `pacat` that of the apps.
 */

#include "LinuxPulseApi.h"
#include <vmx/VolumeMixer.h>

#include <gtest/gtest.h>

#include <csignal>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace
{

std::string
run(const std::string &command)
{
    std::string output;
    FILE *pPipe = popen((command + " 2>&1").c_str(), "r");
    if (pPipe == nullptr)
    {
        return output;
    }
    std::array<char, 4096> buffer{};
    size_t count = 0;
    while ((count = fread(buffer.data(), 1, buffer.size(), pPipe)) > 0)
    {
        output.append(buffer.data(), count);
    }
    if (pclose(pPipe) != 0)
    {
        ADD_FAILURE() << command << ": " << output;
    }
    while (!output.empty() && (output.back() == '\n' || output.back() == ' '))
    {
        output.pop_back();
    }
    return output;
}

bool
eventually(const std::function<bool()> &condition, std::chrono::milliseconds timeout = 8s)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!condition())
    {
        if (std::chrono::steady_clock::now() > deadline)
        {
            return false;
        }
        std::this_thread::sleep_for(20ms);
    }
    return true;
}

using Arguments = std::vector<std::string>;

/** An app that plays a steady tone until it is destroyed. */
class Player
{
public:
    /** Plays the tone to @p sink with pacat. */
    explicit Player(const std::string &sink, const Arguments &extra = {}) : Player(pacat(sink, extra)) {}

    /** Runs a program in the folder with the tone, which is also its standard input. */
    explicit Player(const Arguments &command)
    {
        std::vector<char *> argv;
        for (const std::string &argument : command)
        {
            argv.push_back(const_cast<char *>(argument.c_str()));
        }
        argv.push_back(nullptr);
        const std::string tone = toneFile();
        m_pid = fork();
        if (m_pid == 0)
        {
            const int input = open(tone.c_str(), O_RDONLY | O_CLOEXEC);
            if (input >= 0 && dup2(input, STDIN_FILENO) >= 0 && chdir(getenv("XDG_RUNTIME_DIR")) == 0)
            {
                execvp(argv.front(), argv.data());
            }
            _exit(127);
        }
    }
    ~Player()
    {
        kill(m_pid, SIGKILL);
        waitpid(m_pid, nullptr, 0);
    }
    Player(const Player &) = delete;
    Player &operator=(const Player &) = delete;

    pid_t pid() const { return m_pid; }

    /** Five minutes of a sine with a peak of 0.5, as raw 32-bit floats. */
    static std::string toneFile()
    {
        static const std::string path = [] {
            const std::string file = std::string(getenv("XDG_RUNTIME_DIR")) + "/tone.raw";
            std::vector<float> second(48000U * 2U);
            for (size_t i = 0; i < 48000U; i++)
            {
                const auto phase = static_cast<double>(i) * 480.0 / 48000.0 * 2.0 * 3.14159265358979;
                second[2U * i] = second[2U * i + 1U] = static_cast<float>(0.5 * std::sin(phase));
            }
            std::ofstream out(file, std::ios::binary);
            for (int i = 0; i < 300; i++)
            {
                out.write(reinterpret_cast<const char *>(second.data()), static_cast<std::streamsize>(second.size() * sizeof(float)));
            }
            return file;
        }();
        return path;
    }

private:
    static Arguments pacat(const std::string &sink, const Arguments &extra)
    {
        Arguments command{ "pacat", "--device=" + sink, "--format=float32le", "--rate=48000", "--channels=2", "--latency-msec=50" };
        command.insert(command.end(), extra.begin(), extra.end());
        return command;
    }

    pid_t m_pid = -1;
};

/** The same tone as a WAV file, since pw-play doesn't take raw samples; returns its name. */
std::string
toneWave()
{
    const std::string raw = Player::toneFile();
    const std::string name = "tone.wav";
    std::ifstream in(raw, std::ios::binary | std::ios::ate);
    const auto size = static_cast<uint32_t>(in.tellg());
    in.seekg(0);
    std::ofstream out(std::string(getenv("XDG_RUNTIME_DIR")) + "/" + name, std::ios::binary);
    const auto number = [&out](uint32_t value, int bytes) {
        for (int i = 0; i < bytes; i++)
        {
            out.put(static_cast<char>((value >> (8 * i)) & 0xFFU));
        }
    };
    out << "RIFF";
    number(size + 36U, 4);
    out << "WAVEfmt ";
    number(16U, 4);         // Size of the format
    number(3U, 2);          // Floating point
    number(2U, 2);          // Channels
    number(48000U, 4);      // Frames a second
    number(48000U * 8U, 4); // Bytes a second
    number(8U, 2);          // Bytes a frame
    number(32U, 2);         // Bits a sample
    out << "data";
    number(size, 4);
    out << in.rdbuf();
    return name;
}

/** Starts an app and sets its volume like a mixer would: PipeWire 0.3 ignores the volume an app asks for. */
std::unique_ptr<Player>
startPlayer(const std::string &sink, const Arguments &arguments, int percent)
{
    const auto streams = [] { return std::stoi(run("pactl list short sink-inputs | wc -l")); };
    const int before = streams();
    auto pPlayer = std::make_unique<Player>(sink, arguments);
    EXPECT_TRUE(eventually([&] { return streams() == before + 1; }));
    run("pactl set-sink-input-volume $(pactl list short sink-inputs | cut -f1 | sort -n | tail -1) " + std::to_string(percent) + "%");
    return pPlayer;
}

class PeakObserver : public vmx::VolumeMixer::Observer
{
public:
    void onAudioDeviceAdded(const std::string &, std::weak_ptr<vmx::AudioDevice>) override {}
    void onAudioDeviceRemoved(const std::string &) override {}
};

class LinuxBackendTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(eventually([] { return run("pactl list short sink-inputs").empty(); })) << "apps of the test before";
        m_first = run("pactl load-module module-null-sink sink_name=first sink_properties=device.description=First-Device");
        m_second = run("pactl load-module module-null-sink sink_name=second sink_properties=device.description=Second-Device");
        ASSERT_TRUE(eventually([] { return run("pactl list short sinks").find("second") != std::string::npos; }));
        run("pactl set-default-sink first");
        for (const char *sink : { "first", "second" }) // Servers remember volumes, also those of the test before
        {
            run(std::string("pactl set-sink-volume ") + sink + " 100%");
            run(std::string("pactl set-sink-mute ") + sink + " 0");
        }
        m_pMixer = vmx::createVolumeMixer();
        ASSERT_TRUE(eventually([this] { return device("first") && device("second") && device("first")->isDefault(); }));
    }

    void TearDown() override
    {
        m_pMixer.reset();
        if (m_bUnload)
        {
            run("pactl unload-module " + m_first);
            run("pactl unload-module " + m_second);
        }
    }

    std::shared_ptr<vmx::AudioDevice> device(const std::string &id) const
    {
        const auto devices = m_pMixer->getDevices();
        const auto it = devices.find(id);
        return it == devices.end() ? nullptr : it->second.lock();
    }

    std::vector<std::shared_ptr<vmx::AudioSession>> sessions(const std::string &deviceId) const
    {
        std::vector<std::shared_ptr<vmx::AudioSession>> result;
        if (const auto pDevice = device(deviceId))
        {
            for (const auto &[id, weak] : pDevice->getSessions())
            {
                if (auto pSession = weak.lock())
                {
                    result.push_back(std::move(pSession));
                }
            }
        }
        return result;
    }

    std::shared_ptr<vmx::AudioSession> session(const std::string &deviceId, const std::string &name) const
    {
        for (const auto &pSession : sessions(deviceId))
        {
            if (pSession->getName() == name)
            {
                return pSession;
            }
        }
        return nullptr;
    }

    std::shared_ptr<vmx::AudioSession> waitForSession(const std::string &deviceId, const std::string &name) const
    {
        std::shared_ptr<vmx::AudioSession> pSession;
        EXPECT_TRUE(eventually([&] { return (pSession = session(deviceId, name)) != nullptr; })) << name << " on " << deviceId;
        return pSession;
    }

    static bool near(float a, float b, float tolerance = 0.002f) { return std::fabs(a - b) <= tolerance; }

    /** The volume of each channel in percent, as pactl prints them. */
    static std::string sinkVolumes(const std::string &sink)
    {
        return run("pactl get-sink-volume " + sink + " | head -1 | grep -o '[0-9]*%' | tr '\\n' ' '");
    }

    std::unique_ptr<vmx::VolumeMixer> m_pMixer;
    std::string m_first;
    std::string m_second;
    bool m_bUnload = true;
};

} // namespace

/** What opening @p library complains about. */
static std::string
openError(const char *library)
{
    try
    {
        (void)vmx::pulse::LinuxPulseApi::open(library);
    }
    catch (const std::runtime_error &e)
    {
        return e.what();
    }
    return "";
}

TEST(LinuxPulseApiTest, SaysWhatToInstall)
{
    EXPECT_EQ(openError("libpulse.so.0"), "");
    EXPECT_NE(openError("libvmx-missing.so.0").find("Install the package libpulse0"), std::string::npos);
    EXPECT_NE(openError("libc.so.6").find("too old"), std::string::npos) << "a library without the functions";
}

TEST_F(LinuxBackendTest, ListsDevicesAndFollowsTheDefault)
{
    EXPECT_EQ(device("first")->getName(), "First-Device");
    EXPECT_EQ(device("first")->getState(), vmx::AudioDevice::State::Active);
    EXPECT_FALSE(device("second")->isDefault());

    run("pactl set-default-sink second");
    EXPECT_TRUE(eventually([this] { return device("second")->isDefault() && !device("first")->isDefault(); }));

    const std::string third = run("pactl load-module module-null-sink sink_name=third");
    EXPECT_TRUE(eventually([this] { return device("third") != nullptr; }));
    const auto pThird = device("third");
    run("pactl unload-module " + third);
    EXPECT_TRUE(eventually([this] { return device("third") == nullptr; }));
    ASSERT_NE(pThird, nullptr);
    EXPECT_EQ(pThird->getState(), vmx::AudioDevice::State::NotPresent);
    EXPECT_FALSE(pThird->changeVolume(0.5f));
}

TEST_F(LinuxBackendTest, ChangesAndReportsDeviceVolumeAndMute)
{
    EXPECT_FLOAT_EQ(m_pMixer->maxVolume(), 1.5f);
    ASSERT_TRUE(device("first")->changeVolume(0.4f));
    EXPECT_TRUE(eventually([this] { return near(device("first")->getVolume(), 0.4f); }));
    EXPECT_EQ(sinkVolumes("first"), "40% 40%");

    ASSERT_TRUE(device("first")->changeMute(true));
    EXPECT_TRUE(eventually([this] { return device("first")->isMuted(); }));
    EXPECT_EQ(run("LC_ALL=C pactl get-sink-mute first"), "Mute: yes");
    run("pactl set-sink-mute first 0");
    EXPECT_TRUE(eventually([this] { return !device("first")->isMuted(); }));

    // The balance survives, also through a change made elsewhere
    run("pactl set-sink-volume first 80% 40%");
    EXPECT_TRUE(eventually([this] { return near(device("first")->getVolume(), 0.8f); }));
    ASSERT_TRUE(device("first")->changeVolume(0.4f));
    EXPECT_TRUE(eventually([] { return sinkVolumes("first") == "40% 20%"; }));
}

TEST_F(LinuxBackendTest, GoesAboveOneHundredPercent)
{
    ASSERT_TRUE(device("first")->changeVolume(1.3f));
    EXPECT_TRUE(eventually([this] { return near(device("first")->getVolume(), 1.3f); }));
    EXPECT_EQ(sinkVolumes("first"), "130% 130%");
    ASSERT_TRUE(device("first")->changeVolume(3.0f));
    EXPECT_TRUE(eventually([this] { return near(device("first")->getVolume(), 1.5f); }));

    run("pactl set-sink-volume first 180%");
    EXPECT_TRUE(eventually([this] { return near(device("first")->getVolume(), 1.8f); })) << "another program's volume is shown as it is";
}

TEST_F(LinuxBackendTest, ShowsAndControlsApps)
{
    const auto pPlayer = startPlayer("first", { "--client-name=Music" }, 50);
    const auto pMusic = waitForSession("first", "Music");
    ASSERT_NE(pMusic, nullptr);
    EXPECT_EQ(pMusic->getProcessId(), static_cast<uint32_t>(pPlayer->pid()));
    EXPECT_TRUE(eventually([&] { return near(pMusic->getVolume(), 0.5f); }));
    EXPECT_FALSE(pMusic->isSystemSounds());
    EXPECT_TRUE(pMusic->canControlVolume());
    EXPECT_TRUE(eventually([&] { return pMusic->getState() == vmx::AudioSession::State::Active; }));

    ASSERT_TRUE(pMusic->changeVolume(1.2f));
    EXPECT_TRUE(eventually([&] { return near(pMusic->getVolume(), 1.2f); }));
    ASSERT_TRUE(pMusic->changeMute(true));
    EXPECT_TRUE(eventually([&] { return pMusic->isMuted(); }));
    EXPECT_NE(run("LC_ALL=C pactl list sink-inputs").find("Mute: yes"), std::string::npos);

    std::shared_ptr<vmx::AudioSession> pGone;
    {
        const Player other("first", { "--client-name=Other" });
        pGone = waitForSession("first", "Other");
        EXPECT_EQ(sessions("first").size(), 2U);
    }
    ASSERT_NE(pGone, nullptr);
    EXPECT_TRUE(eventually([this] { return session("first", "Other") == nullptr; }));
    EXPECT_EQ(pGone->getState(), vmx::AudioSession::State::Expired);
    EXPECT_FALSE(pGone->changeVolume(0.1f));
}

TEST_F(LinuxBackendTest, GroupsTheStreamsOfOneApp)
{
    // Two tabs of one browser: the same process, at 80 % and 40 %
    const Arguments process{ "--client-name=Browser", "--property=application.process.id=4242" };
    const auto pTab1 = startPlayer("first", process, 80);
    const auto pTab2 = startPlayer("first", process, 40);
    const Player beep1("first", { "--property=media.role=event" });
    const Player beep2("first", { "--property=media.role=event" });

    ASSERT_TRUE(eventually([] { return run("pactl list short sink-inputs | wc -l") == "4"; }));
    ASSERT_TRUE(eventually([this] { return sessions("first").size() == 2U && session("first", "Browser") && session("first", "System Sounds"); }));
    EXPECT_TRUE(session("first", "System Sounds")->isSystemSounds());
    const auto pBrowser = session("first", "Browser");
    EXPECT_EQ(pBrowser->getProcessId(), 4242U);
    EXPECT_TRUE(eventually([&] { return near(pBrowser->getVolume(), 0.8f); }));

    ASSERT_TRUE(pBrowser->changeVolume(0.4f));
    const auto volumes = [] {
        return run("LC_ALL=C pactl list sink-inputs | awk '/Volume:/{v=$5} /process.id = \"4242\"/{print v}' | sort -n | tr '\\n' ' '");
    };
    EXPECT_TRUE(eventually([&] { return volumes() == "20% 40%"; })) << volumes();
}

TEST_F(LinuxBackendTest, FollowsAnAppToAnotherDevice)
{
    const Player music("first", { "--client-name=Moving" });
    ASSERT_NE(waitForSession("first", "Moving"), nullptr);
    const std::string stream = run("pactl list short sink-inputs | cut -f1");
    for (const char *target : { "second", "first", "second" })
    {
        const std::string sink = run(std::string("pactl list short sinks | awk '$2 == \"") + target + "\" { print $1 }'");
        // On a busy machine PipeWire drops a move that follows another one closely
        ASSERT_TRUE(eventually([&] {
            run("pactl move-sink-input " + stream + " " + target);
            return eventually([&] { return run("pactl list short sink-inputs | cut -f2") == sink; }, 500ms);
        })) << "the server didn't move the app";
        const std::string other = std::string(target) == "first" ? "second" : "first";
        EXPECT_TRUE(eventually([&] { return session(target, "Moving") && !session(other, "Moving"); })) << target;
    }
}

TEST_F(LinuxBackendTest, KeepsMeasuringAnAppThatMoves)
{
    const auto pPlayer = startPlayer("first", { "--client-name=Wanderer" }, 100);
    ASSERT_NE(waitForSession("first", "Wanderer"), nullptr);
    const auto pObserver = std::make_shared<PeakObserver>();
    m_pMixer->addObserver(pObserver, false, vmx::PeakRate::Hz40);
    const auto plays = [this](const std::string &where) {
        const auto pSession = session(where, "Wanderer");
        return pSession && near(pSession->getPeak(), 0.5f, 0.02f) && near(device(where)->getPeak(), 0.5f, 0.02f);
    };
    EXPECT_TRUE(eventually([&] { return plays("first"); }));
    const std::string stream = run("pactl list short sink-inputs | cut -f1");
    EXPECT_TRUE(eventually([&] {
        run("pactl move-sink-input " + stream + " second");
        return eventually([&] { return plays("second") && device("first")->getPeak() == 0.0f; }, 2s);
    }));
}

TEST_F(LinuxBackendTest, IgnoresVolumesThatArentNumbers)
{
    const auto pPlayer = startPlayer("first", { "--client-name=Steady" }, 60);
    const auto pSession = waitForSession("first", "Steady");
    ASSERT_NE(pSession, nullptr);
    for (const float bad : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() })
    {
        EXPECT_FALSE(pSession->changeVolume(bad));
        EXPECT_FALSE(device("first")->changeVolume(bad));
    }
    EXPECT_EQ(sinkVolumes("first"), "100% 100%");
    EXPECT_TRUE(eventually([&] { return near(pSession->getVolume(), 0.6f); }));
}

TEST_F(LinuxBackendTest, MeasuresPeaks)
{
    const auto pMusicPlayer = startPlayer("first", { "--client-name=Peaky" }, 100);
    const auto pQuietPlayer = startPlayer("first", { "--client-name=Quiet" }, 50);
    const auto pMusic = waitForSession("first", "Peaky");
    const auto pQuiet = waitForSession("first", "Quiet");
    ASSERT_TRUE(pMusic && pQuiet);

    const auto pObserver = std::make_shared<PeakObserver>();
    m_pMixer->addObserver(pObserver, false, vmx::PeakRate::Hz40);
    // The tone peaks at 0.5; 50 % is an eighth of the amplitude on libpulse's cubic scale
    EXPECT_TRUE(eventually([&] { return near(pMusic->getPeak(), 0.5f, 0.01f) && near(pQuiet->getPeak(), 0.0625f, 0.005f); }))
        << pMusic->getPeak() << ' ' << pQuiet->getPeak();
    // Equal tones add up or cancel, depending on when each app started: 0.5 give or take 0.0625
    EXPECT_TRUE(eventually([this] { return near(device("first")->getPeak(), 0.5f, 0.07f) && device("second")->getPeak() == 0.0f; }));

    std::this_thread::sleep_for(500ms); // The first burst fills the queue
    int steady = 0;
    std::string seen;
    for (int i = 0; i < 100; i++)
    {
        std::this_thread::sleep_for(20ms);
        const float peak = pMusic->getPeak();
        steady += near(peak, 0.5f, 0.02f) ? 1 : 0;
        seen += std::to_string(peak).substr(0, 5) + '/' + std::to_string(device("first")->getPeak()).substr(0, 5) + ' ';
    }
    // PipeWire 0.3.48 delivers all but one app's meter irregularly, with pauses of over a second
    const bool bOldPipeWire = run("LC_ALL=C pactl info").find("on PipeWire 0.3.4") != std::string::npos;
    EXPECT_GE(steady, bOldPipeWire ? 20 : 95) << "the meter of a steady tone must not flicker (app/device): " << seen;

    // On one side only, the sound is as loud as before
    run("pactl set-sink-input-volume $(pactl list short sink-inputs | cut -f1 | sort -n | head -1) 100% 0%");
    std::this_thread::sleep_for(1s);
    EXPECT_TRUE(near(pMusic->getPeak(), 0.5f, 0.02f)) << pMusic->getPeak();

    pMusic->changeMute(true);
    EXPECT_TRUE(eventually([&] { return pMusic->getPeak() == 0.0f; }));

    // Or GNOME shows its microphone icon as long as a meter runs
    EXPECT_NE(run("pactl list source-outputs").find("application.id = \"org.PulseAudio.pavucontrol\""), std::string::npos);
    m_pMixer->removeObserver(pObserver);
    EXPECT_TRUE(eventually([] { return run("pactl list short source-outputs").empty(); })) << "meters stay attached for nobody: " << run("pactl list source-outputs");
}

TEST_F(LinuxBackendTest, MetersNeverSilenceAnApp)
{
    // PipeWire 1.0 leaves a native player silent if meters with a short delay leave and return at once
    std::unique_ptr<Player> pPlayer;
    if (std::string(getenv("VMX_TEST_SERVER")) == "pipewire")
    {
        pPlayer = std::make_unique<Player>(Arguments{ "pw-play", toneWave() });
    }
    else
    {
        pPlayer = std::make_unique<Player>("first");
    }
    ASSERT_TRUE(eventually([this] { return sessions("first").size() == 1U; }));
    for (int i = 0; i < 20; i++)
    {
        m_pMixer.reset(); // Detaches its meters at once
        m_pMixer = vmx::createVolumeMixer();
        const auto pObserver = std::make_shared<PeakObserver>();
        m_pMixer->addObserver(pObserver, false, vmx::PeakRate::Hz40);
        EXPECT_TRUE(eventually([this] { return device("first") && device("first")->getPeak() > 0.4f; }, 3s)) << "round " << i;
    }
}

TEST_F(LinuxBackendTest, SurvivesARestartOfTheServer)
{
    m_bUnload = false; // The restart removes the devices
    const std::string script = std::string(getenv("VMX_TEST_SERVER_SCRIPT"));
    const auto pObserver = std::make_shared<PeakObserver>();
    m_pMixer->addObserver(pObserver, false, vmx::PeakRate::Hz40);
    const Player player("first", { "--client-name=Interrupted" });
    const auto pSession = waitForSession("first", "Interrupted");
    ASSERT_NE(pSession, nullptr);
    const auto pOld = device("first");
    EXPECT_TRUE(eventually([&] { return pSession->getPeak() > 0.4f; }));

    run(script + " stop");
    EXPECT_TRUE(eventually([this] { return m_pMixer->getDevices().empty(); }));
    EXPECT_FALSE(pOld->changeVolume(0.5f));
    EXPECT_FALSE(pOld->changeMute(true));
    EXPECT_EQ(pSession->getState(), vmx::AudioSession::State::Expired);
    EXPECT_FALSE(pSession->changeMute(true));

    // A mixer made while there is no server starts empty, soon, and fills up later
    const auto before = std::chrono::steady_clock::now();
    const auto pEarly = vmx::createVolumeMixer();
    EXPECT_LT(std::chrono::steady_clock::now() - before, 1s);
    EXPECT_TRUE(pEarly->getDevices().empty());

    run(script + " start");
    run("pactl load-module module-null-sink sink_name=again");
    EXPECT_TRUE(eventually([this] { return device("again") != nullptr; }, 15s));
    EXPECT_TRUE(eventually([&] { return pEarly->getDevices().contains("again"); }, 15s));
    EXPECT_TRUE(device("again")->changeVolume(0.7f));
    EXPECT_TRUE(eventually([this] { return near(device("again")->getVolume(), 0.7f); }));
}

TEST_F(LinuxBackendTest, StartsAndStopsUnderLoad)
{
    for (int i = 0; i < 30; i++)
    {
        const Player player("first");
        const auto pMixer = vmx::createVolumeMixer();
        const auto pObserver = std::make_shared<PeakObserver>();
        pMixer->addObserver(pObserver, true, vmx::PeakRate::Hz40);
        for (const auto &[id, weak] : pMixer->getDevices())
        {
            if (const auto pDevice = weak.lock())
            {
                pDevice->changeVolume(static_cast<float>(i) / 30.0f);
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(i * 3));
    }
}
