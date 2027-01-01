/* ==== Test Includes ====================================================== */
#include "MacOSCoreAudioUtils.h"
#include "MacOSFakeCoreAudio.h"

/* ==== GoogleTest Includes ================================================ */
#include <gtest/gtest.h>

/* ==== Standard Library Includes ========================================== */
#include <filesystem>
#include <string>
#include <vector>

/* ==== Operating System Includes ========================================== */
#include <unistd.h>

namespace
{

using vmx::test::FakeCoreAudio;
namespace macos = vmx::macos;

constexpr AudioObjectID kObj = 10;

TEST(MacOSCoreAudioUtilsTest, HasPropertyAndIsPropertySettable)
{
    FakeCoreAudio fake;
    const auto &api = fake.api();

    EXPECT_FALSE(macos::hasProperty(api, kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput));
    EXPECT_FALSE(macos::isPropertySettable(api, kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput));

    fake.setProperty<UInt32>(kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 0u,
        kAudioObjectPropertyElementMain, true);
    EXPECT_TRUE(macos::hasProperty(api, kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput));
    EXPECT_TRUE(macos::isPropertySettable(api, kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput));

    fake.setPropertySettable(kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, false);
    EXPECT_FALSE(macos::isPropertySettable(api, kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput));

    fake.setPropertySettable(kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, true);
    fake.setPropertyError(kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput,
        FakeCoreAudio::ErrorOp::IsSettable, kAudioHardwareUnspecifiedError);
    EXPECT_FALSE(macos::isPropertySettable(api, kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput));
}

TEST(MacOSCoreAudioUtilsTest, GetAndSetPropertyDataHandlesPresentMissingFailingAndShort)
{
    FakeCoreAudio fake;
    const auto &api = fake.api();

    // Missing property
    EXPECT_FALSE(macos::getPropertyData<UInt32>(api, kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput).has_value());
    EXPECT_NE(macos::setPropertyData<UInt32>(api, kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 1u), noErr);

    // Present and writable
    fake.setProperty<UInt32>(kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 1u);
    auto val = macos::getPropertyData<UInt32>(api, kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput);
    ASSERT_TRUE(val.has_value());
    EXPECT_EQ(*val, 1u);

    EXPECT_EQ(macos::setPropertyData<UInt32>(api, kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 0u), noErr);
    val = macos::getPropertyData<UInt32>(api, kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput);
    ASSERT_TRUE(val.has_value());
    EXPECT_EQ(*val, 0u);

    // Short read size (< sizeof(UInt32))
    fake.setShortSize(kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 2);
    EXPECT_FALSE(macos::getPropertyData<UInt32>(api, kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput).has_value());

    // Failing get and set
    fake.setPropertyError(kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput,
        FakeCoreAudio::ErrorOp::Get, kAudioHardwareUnspecifiedError);
    EXPECT_FALSE(macos::getPropertyData<UInt32>(api, kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput).has_value());

    fake.setPropertyError(kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput,
        FakeCoreAudio::ErrorOp::Set, kAudioHardwareUnspecifiedError);
    EXPECT_EQ(macos::setPropertyData<UInt32>(api, kObj, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 1u),
        kAudioHardwareUnspecifiedError);
}

TEST(MacOSCoreAudioUtilsTest, GetPropertyArrayHandlesPresentMissingFailingEmptyAndShort)
{
    FakeCoreAudio fake;
    const auto &api = fake.api();

    // Missing
    EXPECT_TRUE(macos::getPropertyArray<AudioDeviceID>(api, kAudioObjectSystemObject,
        kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal).empty());

    // Present
    fake.setArrayProperty<AudioDeviceID>(kAudioObjectSystemObject, kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal, { 10, 20, 30 });
    const auto ids = macos::getPropertyArray<AudioDeviceID>(api, kAudioObjectSystemObject,
        kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal);
    EXPECT_EQ(ids, (std::vector<AudioDeviceID>{ 10, 20, 30 }));

    // Empty array (0 bytes)
    fake.setArrayProperty<AudioDeviceID>(kAudioObjectSystemObject, kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal, {});
    EXPECT_TRUE(macos::getPropertyArray<AudioDeviceID>(api, kAudioObjectSystemObject,
        kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal).empty());

    // Short size smaller than one element
    fake.setArrayProperty<AudioDeviceID>(kAudioObjectSystemObject, kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal, { 10 });
    fake.setShortSize(kAudioObjectSystemObject, kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal, 2);
    EXPECT_TRUE(macos::getPropertyArray<AudioDeviceID>(api, kAudioObjectSystemObject,
        kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal).empty());

    // Failing GetPropertyDataSize
    fake.setPropertyError(kAudioObjectSystemObject, kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal, FakeCoreAudio::ErrorOp::GetSize, kAudioHardwareUnspecifiedError);
    EXPECT_TRUE(macos::getPropertyArray<AudioDeviceID>(api, kAudioObjectSystemObject,
        kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal).empty());

    // Failing GetPropertyData
    fake.removeProperty(kAudioObjectSystemObject, kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal);
    fake.setArrayProperty<AudioDeviceID>(kAudioObjectSystemObject, kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal, { 10, 20 });
    fake.setPropertyError(kAudioObjectSystemObject, kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal, FakeCoreAudio::ErrorOp::Get, kAudioHardwareUnspecifiedError);
    EXPECT_TRUE(macos::getPropertyArray<AudioDeviceID>(api, kAudioObjectSystemObject,
        kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal).empty());
}

TEST(MacOSCoreAudioUtilsTest, StringsAndCfStringConversion)
{
    FakeCoreAudio fake;
    const auto &api = fake.api();

    EXPECT_EQ(macos::cfStringToUtf8(nullptr), "");
    EXPECT_EQ(macos::cfStringToUtf8(CFSTR("DirectASCII")), "DirectASCII");

    const UniChar utf16[] = { 0x0043, 0x0061, 0x0066, 0x00E9 }; // "Café"
    macos::ScopedCFRef<CFStringRef> nonAscii(CFStringCreateWithCharacters(kCFAllocatorDefault, utf16, 4));
    ASSERT_TRUE(nonAscii);
    EXPECT_EQ(macos::cfStringToUtf8(nonAscii.get()), "Caf\xC3\xA9");

    // Missing
    EXPECT_FALSE(macos::getStringProperty(api, kObj, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal).has_value());

    // Present (UTF-8 with non-ASCII)
    fake.setStringProperty(kObj, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, "Speakers \xF0\x9F\x94\x8A");
    auto name = macos::getStringProperty(api, kObj, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal);
    ASSERT_TRUE(name.has_value());
    EXPECT_EQ(*name, "Speakers \xF0\x9F\x94\x8A");

    // Short size
    fake.setShortSize(kObj, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, 1);
    EXPECT_FALSE(macos::getStringProperty(api, kObj, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal).has_value());

    // Failing Get
    fake.removeProperty(kObj, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal);
    fake.setStringProperty(kObj, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, "Speakers");
    fake.setPropertyError(kObj, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal,
        FakeCoreAudio::ErrorOp::Get, kAudioHardwareUnspecifiedError);
    EXPECT_FALSE(macos::getStringProperty(api, kObj, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal).has_value());

    // Null CFStringRef returned with noErr
    fake.removeProperty(kObj, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal);
    fake.setNullCFProperty(kObj, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal);
    EXPECT_FALSE(macos::getStringProperty(api, kObj, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal).has_value());
}

TEST(MacOSCoreAudioUtilsTest, UrlPathPropertyHandlesPresentMissingFailingShortAndNull)
{
    FakeCoreAudio fake;
    const auto &api = fake.api();

    // Missing
    EXPECT_FALSE(macos::getUrlPathProperty(api, kObj, kAudioDevicePropertyIcon, kAudioObjectPropertyScopeGlobal).has_value());

    // Present file URL
    fake.setUrlProperty(kObj, kAudioDevicePropertyIcon, kAudioObjectPropertyScopeGlobal, "/Library/Audio/Speakers.icns");
    auto path = macos::getUrlPathProperty(api, kObj, kAudioDevicePropertyIcon, kAudioObjectPropertyScopeGlobal);
    ASSERT_TRUE(path.has_value());
    EXPECT_EQ(*path, "/Library/Audio/Speakers.icns");

    // Short size
    fake.setShortSize(kObj, kAudioDevicePropertyIcon, kAudioObjectPropertyScopeGlobal, 1);
    EXPECT_FALSE(macos::getUrlPathProperty(api, kObj, kAudioDevicePropertyIcon, kAudioObjectPropertyScopeGlobal).has_value());

    // Failing Get
    fake.removeProperty(kObj, kAudioDevicePropertyIcon, kAudioObjectPropertyScopeGlobal);
    fake.setUrlProperty(kObj, kAudioDevicePropertyIcon, kAudioObjectPropertyScopeGlobal, "/Library/Audio/Speakers.icns");
    fake.setPropertyError(kObj, kAudioDevicePropertyIcon, kAudioObjectPropertyScopeGlobal,
        FakeCoreAudio::ErrorOp::Get, kAudioHardwareUnspecifiedError);
    EXPECT_FALSE(macos::getUrlPathProperty(api, kObj, kAudioDevicePropertyIcon, kAudioObjectPropertyScopeGlobal).has_value());

    // Null CFURLRef returned with noErr
    fake.removeProperty(kObj, kAudioDevicePropertyIcon, kAudioObjectPropertyScopeGlobal);
    fake.setNullCFProperty(kObj, kAudioDevicePropertyIcon, kAudioObjectPropertyScopeGlobal);
    EXPECT_FALSE(macos::getUrlPathProperty(api, kObj, kAudioDevicePropertyIcon, kAudioObjectPropertyScopeGlobal).has_value());

    // Non-hierarchical URL with no filesystem path
    fake.removeProperty(kObj, kAudioDevicePropertyIcon, kAudioObjectPropertyScopeGlobal);
    fake.setUrlProperty(kObj, kAudioDevicePropertyIcon, kAudioObjectPropertyScopeGlobal, "mailto:vmx@example.com", false);
    const auto nonFilePath = macos::getUrlPathProperty(api, kObj, kAudioDevicePropertyIcon, kAudioObjectPropertyScopeGlobal);
    EXPECT_TRUE(!nonFilePath.has_value() || nonFilePath->empty());
}

TEST(MacOSCoreAudioUtilsTest, StreamConfigurationAndChannelCounts)
{
    FakeCoreAudio fake;
    const auto &api = fake.api();

    // Missing
    EXPECT_FALSE(macos::getStreamConfiguration(api, kObj, kAudioObjectPropertyScopeOutput).has_value());
    EXPECT_EQ(macos::getOutputChannelCount(api, kObj), 0u);
    EXPECT_EQ(macos::getInputBufferCount(api, kObj), 0u);

    // Multi-buffer output and input configurations
    fake.setStreamConfig(kObj, kAudioObjectPropertyScopeOutput, { 2, 4 });
    fake.setStreamConfig(kObj, kAudioObjectPropertyScopeInput, { 1, 1 });

    const auto outConfig = macos::getStreamConfiguration(api, kObj, kAudioObjectPropertyScopeOutput);
    ASSERT_TRUE(outConfig.has_value());
    EXPECT_EQ(outConfig->bufferCount, 2u);
    EXPECT_EQ(outConfig->totalChannels, 6u);
    EXPECT_EQ(macos::getOutputChannelCount(api, kObj), 6u);
    EXPECT_EQ(macos::getInputBufferCount(api, kObj), 2u);

    // Short / truncated buffer list
    fake.setShortSize(kObj, kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeOutput, 2);
    EXPECT_FALSE(macos::getStreamConfiguration(api, kObj, kAudioObjectPropertyScopeOutput).has_value());

    // Zero size
    fake.setShortSize(kObj, kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeOutput, 0);
    EXPECT_FALSE(macos::getStreamConfiguration(api, kObj, kAudioObjectPropertyScopeOutput).has_value());

    // Failing GetSize
    fake.removeProperty(kObj, kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeOutput);
    fake.setStreamConfig(kObj, kAudioObjectPropertyScopeOutput, { 2 });
    fake.setPropertyError(kObj, kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeOutput,
        FakeCoreAudio::ErrorOp::GetSize, kAudioHardwareUnspecifiedError);
    EXPECT_FALSE(macos::getStreamConfiguration(api, kObj, kAudioObjectPropertyScopeOutput).has_value());

    // Failing Get
    fake.removeProperty(kObj, kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeOutput);
    fake.setStreamConfig(kObj, kAudioObjectPropertyScopeOutput, { 2 });
    fake.setPropertyError(kObj, kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeOutput,
        FakeCoreAudio::ErrorOp::Get, kAudioHardwareUnspecifiedError);
    EXPECT_FALSE(macos::getStreamConfiguration(api, kObj, kAudioObjectPropertyScopeOutput).has_value());
}

TEST(MacOSCoreAudioUtilsTest, ProcessExecutablePathAndResponsibleProcess)
{
    EXPECT_EQ(macos::getProcessExecutablePath(0), "");
    EXPECT_EQ(macos::getProcessExecutablePath(-1), "");

    const pid_t selfPid = getpid();
    const std::string selfPath = macos::getProcessExecutablePath(selfPid);
    ASSERT_FALSE(selfPath.empty());
    EXPECT_TRUE(std::filesystem::exists(selfPath));

    EXPECT_FALSE(macos::getResponsibleProcess(0).has_value());
    EXPECT_EQ(macos::getResponsibleExecutablePath(0), "");

    const auto responsible = macos::getResponsibleProcess(selfPid);
    const std::string responsiblePath = macos::getResponsibleExecutablePath(selfPid);
    if (responsible.has_value())
    {
        EXPECT_GT(responsible->first, 0);
        EXPECT_NE(responsible->first, selfPid);
        EXPECT_EQ(responsiblePath, responsible->second);
    }
    else
    {
        EXPECT_EQ(responsiblePath, "");
    }
}

} // namespace
