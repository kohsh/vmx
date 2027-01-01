/**
 * @file AppVolumeStoreTest.cpp
 * @brief AppVolumeStore, appVolumeKey() and VolumeMemory: the file volume
 *        memory keeps, and saving it in the background.
 */

/* ==== Library Includes ==================================================== */
#include "AppVolumeKey.h"
#include "AppVolumeStore.h"
#include "VolumeMemory.h"

#include <gtest/gtest.h>

/* ==== Standard Library Includes =========================================== */
#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace
{

using namespace std::chrono_literals;
using vmx::appVolumeKey;
using vmx::AppVolumeStore;
using vmx::VolumeMemory;

/* ==== Internal Types ====================================================== */

/** @brief A file path, named after the running test, removed at the end. */
struct TempFile
{
    std::filesystem::path path;
    std::filesystem::path tempPath; /**< Where a save writes first. */

    TempFile()
    : path(
          std::filesystem::temp_directory_path() /
          (std::string("vmx-app-volumes-") +
           ::testing::UnitTest::GetInstance()->current_test_info()->name() +
           ".txt")
      ),
      tempPath(path.string() + ".tmp")
    {
        std::filesystem::remove(path);
    }
    ~TempFile()
    {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::filesystem::remove(tempPath, ec);
    }
    TempFile(const TempFile &)            = delete;
    TempFile &operator=(const TempFile &) = delete;
    TempFile(TempFile &&)                 = delete;
    TempFile &operator=(TempFile &&)      = delete;

    [[nodiscard]] std::string read() const
    {
        const std::ifstream in(path, std::ios::binary);
        std::ostringstream  text;
        text << in.rdbuf();
        return text.str();
    }

    void write(
        const std::string &text
    ) const
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << text;
    }
};

/* ==== Tests =============================================================== */

TEST(
    AppVolumeKeyTest,
    NamesAppsBySystemSoundsThenIconPathThenName
)
{
    EXPECT_EQ(appVolumeKey(false, "/System/Applications/Music.app", "Music"),
              "icon:/System/Applications/Music.app");
    EXPECT_EQ(appVolumeKey(false, "", "Music"), "name:Music");
    EXPECT_EQ(appVolumeKey(true, "/System/Library/ExtensionKit/Extensions/Sound.appex", "System Sounds"),
              "system-sounds");
}

TEST(
    AppVolumeKeyTest,
    NothingToRememberWithoutANameOrIcon
)
{
    EXPECT_EQ(appVolumeKey(false, "", ""), "");
}

TEST(
    AppVolumeKeyTest,
    KeysAreAlwaysOneLine
)
{
    EXPECT_EQ(appVolumeKey(false, "", "Bad\nName\twith\rcontrols\x7F"), "name:Bad Name with controls ");
}

TEST(
    AppVolumeStoreTest,
    RemembersVolumesInMemoryWithoutAFile
)
{
    AppVolumeStore store({});
    EXPECT_FALSE(store.find("icon:/a").has_value());
    EXPECT_TRUE(store.remember("icon:/a", 0.25F));
    EXPECT_FLOAT_EQ(store.find("icon:/a").value_or(-1.0F), 0.25F);
    EXPECT_FALSE(store.remember("icon:/a", 0.25F)); // Unchanged.
    EXPECT_TRUE(store.remember("icon:/a", 0.5F));
    EXPECT_FALSE(store.remember("", 0.5F)); // No key, nothing remembered.
    EXPECT_EQ(store.size(), 1U);

    std::string error;
    EXPECT_TRUE(store.save(error)); // Nothing to write.
}

TEST(
    AppVolumeStoreTest,
    ClampsAndRoundsToTheFilesPrecision
)
{
    AppVolumeStore store({});
    store.remember("a", 1.5F);
    store.remember("b", -0.5F);
    store.remember("c", std::numeric_limits<float>::quiet_NaN());
    store.remember("d", 0.333333F);
    EXPECT_FLOAT_EQ(store.find("a").value_or(-1.0F), 1.0F);
    EXPECT_FLOAT_EQ(store.find("b").value_or(-1.0F), 0.0F);
    EXPECT_FLOAT_EQ(store.find("c").value_or(-1.0F), 0.0F);
    EXPECT_FLOAT_EQ(store.find("d").value_or(-1.0F), 0.3333F);
}

TEST(
    AppVolumeStoreTest,
    SavesAndLoadsAgain
)
{
    const TempFile file;
    {
        AppVolumeStore store(file.path);
        EXPECT_EQ(store.loadError(), "");
        store.remember("icon:/Applications/Spotify.app", 0.45F);
        store.remember("system-sounds", 0.2F);
        store.remember("name:With\tTab", 1.0F);
        std::string error;
        ASSERT_TRUE(store.save(error)) << error;
    }
    EXPECT_EQ(
        file.read(), "vmxdeck-app-volumes 1\n"
                     "4500\ticon:/Applications/Spotify.app\n"
                     "2000\tsystem-sounds\n"
                     "10000\tname:With\tTab\n"
    );
    auto temp  = file.path;
    temp      += ".tmp";
    EXPECT_FALSE(std::filesystem::exists(temp));

    const AppVolumeStore again(file.path);
    EXPECT_EQ(again.loadError(), "");
    EXPECT_EQ(again.size(), 3U);
    EXPECT_FLOAT_EQ(
        again.find("icon:/Applications/Spotify.app").value_or(-1.0F), 0.45F
    );
    EXPECT_FLOAT_EQ(again.find("system-sounds").value_or(-1.0F), 0.2F);
    EXPECT_FLOAT_EQ(again.find("name:With\tTab").value_or(-1.0F), 1.0F);
}

TEST(
    AppVolumeStoreTest,
    MakesTheFilesFolder
)
{
    const auto folder = std::filesystem::temp_directory_path() /
                        "vmx-app-volumes-folder-test";
    std::filesystem::remove_all(folder);
    {
        AppVolumeStore store(folder / "nested" / "app-volumes.txt");
        store.remember("a", 0.5F);
        std::string error;
        EXPECT_TRUE(store.save(error)) << error;
    }
    EXPECT_TRUE(std::filesystem::exists(folder / "nested" / "app-volumes.txt"));
    std::filesystem::remove_all(folder);
}

TEST(
    AppVolumeStoreTest,
    SkipsLinesItCantRead
)
{
    const TempFile file;
    file.write(
        "vmxdeck-app-volumes 1\r\n"
        "5000\tgood\r\n"
        "no tab here\n"
        "\tno volume\n"
        "7000\t\n"
        "12000\ttoo loud\n"
        "-1\tnegative\n"
        "0.5\tnot whole\n"
        "2500\talso good\n"
    );
    const AppVolumeStore store(file.path);
    EXPECT_EQ(store.loadError(), "");
    EXPECT_EQ(store.size(), 2U);
    EXPECT_FLOAT_EQ(store.find("good").value_or(-1.0F), 0.5F);
    EXPECT_FLOAT_EQ(store.find("also good").value_or(-1.0F), 0.25F);
}

TEST(
    AppVolumeStoreTest,
    RefusesAFileThatIsntOurs
)
{
    const TempFile file;
    file.write("something else 1\n5000\tgood\n");
    const AppVolumeStore store(file.path);
    EXPECT_NE(store.loadError(), "");
    EXPECT_EQ(store.size(), 0U);
}

TEST(
    AppVolumeStoreTest,
    AMissingFileIsAnEmptyStore
)
{
    const TempFile       file;
    const AppVolumeStore store(file.path);
    EXPECT_EQ(store.loadError(), "");
    EXPECT_EQ(store.size(), 0U);
}

TEST(
    AppVolumeStoreTest,
    ForgetsTheLeastRecentlyChangedAppFirst
)
{
    AppVolumeStore store({});
    for (size_t i = 0U; i < AppVolumeStore::kMaxEntries; ++i)
    {
        store.remember("app" + std::to_string(i), 0.5F);
    }
    store.remember("app0", 0.6F); // Now the most recently changed.
    store.remember("new", 0.5F);  // Pushes out the oldest: app1.
    EXPECT_EQ(store.size(), AppVolumeStore::kMaxEntries);
    EXPECT_TRUE(store.find("app0").has_value());
    EXPECT_FALSE(store.find("app1").has_value());
    EXPECT_TRUE(store.find("app2").has_value());
    EXPECT_TRUE(store.find("new").has_value());
}

TEST(
    AppVolumeStoreTest,
    KeepsRecencyAcrossASaveAndLoad
)
{
    const TempFile file;
    {
        AppVolumeStore store(file.path);
        store.remember("old", 0.1F);
        store.remember("newer", 0.2F);
        store.remember("old", 0.3F); // "old" is now the newest.
        std::string error;
        ASSERT_TRUE(store.save(error)) << error;
    }
    EXPECT_EQ(file.read(), "vmxdeck-app-volumes 1\n2000\tnewer\n3000\told\n");
}

TEST(
    VolumeMemoryTest,
    RecallsWhatAnEarlierRunRemembered
)
{
    const TempFile file;
    {
        VolumeMemory memory(file.path, 10s);
        memory.remember("icon:/Applications/Spotify.app", 0.45F);
        memory.remember("", 0.9F); // no key: ignored
    } // destruction writes what is unsaved, without waiting for the delay
    EXPECT_EQ(file.read(), "vmxdeck-app-volumes 1\n4500\ticon:/Applications/Spotify.app\n");

    const VolumeMemory again(file.path);
    EXPECT_EQ(again.lastError(), "");
    EXPECT_FLOAT_EQ(again.recall("icon:/Applications/Spotify.app").value_or(-1.0F), 0.45F);
    EXPECT_FALSE(again.recall("icon:/Applications/Other.app").has_value());
}

TEST(
    VolumeMemoryTest,
    WritesTheFileAMomentAfterAChange)
{
    const TempFile file;
    VolumeMemory memory(file.path, 20ms);
    memory.remember("a", 0.5F);
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!std::filesystem::exists(file.path) && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(5ms);
    }
    EXPECT_EQ(file.read(), "vmxdeck-app-volumes 1\n5000\ta\n");
}

TEST(
    VolumeMemoryTest,
    ReportsAFileThatIsntOurs)
{
    const TempFile file;
    file.write("something else 1\n");
    const VolumeMemory memory(file.path);
    EXPECT_NE(memory.lastError(), "");
}

TEST(
    VolumeMemoryTest,
    ReportsAFileItCantWrite)
{
    const TempFile file;
    std::filesystem::create_directories(file.path); // a folder where the file should be
    {
        VolumeMemory memory(file.path, 10s);
        memory.remember("a", 0.5F);
        memory.flush();
        EXPECT_NE(memory.lastError(), "");
    }
    std::filesystem::remove_all(file.path);
}

TEST(
    VolumeMemoryTest,
    RemembersFromManyThreads)
{
    const TempFile file;
    {
        VolumeMemory memory(file.path, 1ms);
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t)
        {
            threads.emplace_back([&memory, t]() {
                for (int i = 0; i < 200; ++i)
                {
                    memory.remember("app" + std::to_string(t), static_cast<float>(i) / 200.0F);
                    (void)memory.recall("app" + std::to_string((t + 1) % 4));
                    if (i % 50 == 0)
                    {
                        memory.flush();
                    }
                }
            });
        }
        for (auto &thread : threads)
        {
            thread.join();
        }
    }
    const VolumeMemory again(file.path);
    for (int t = 0; t < 4; ++t)
    {
        EXPECT_FLOAT_EQ(again.recall("app" + std::to_string(t)).value_or(-1.0F), 0.995F);
    }
}

} // namespace

TEST(
    AppVolumeStoreTest,
    AnEmptyFileIsReportedAsUnreadable
)
{
    const TempFile file;
    file.write("");
    const AppVolumeStore store(file.path);
    EXPECT_EQ(store.loadError(), "can't read " + file.path.string());
    EXPECT_EQ(store.size(), 0U);
}

TEST(
    AppVolumeStoreTest,
    AFolderThatCannotBeMadeIsReported
)
{
    const TempFile file;
    file.write("a file, not a folder");
    AppVolumeStore store(file.path / "volumes.txt");
    ASSERT_TRUE(store.remember("name:Music", 0.5F));
    std::string error;
    EXPECT_FALSE(store.save(error));
    EXPECT_TRUE(error.starts_with("can't write ")) << error;
    EXPECT_EQ(file.read(), "a file, not a folder");
}
