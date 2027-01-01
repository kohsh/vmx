include(FetchContent)
include(GoogleTest)

# --- Fetch GoogleTest ---------------------------------------------------------
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK ON CACHE BOOL "" FORCE)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG        063de7e9578f82b369302001269680b4b1553359 # v1.18.0
)
FetchContent_MakeAvailable(googletest)
# ------------------------------------------------------------------------------

add_executable(vmx_tests
    TestHelpers.h
    NotificationDispatcherTest.cpp
    AudioSessionTest.cpp
    AudioDeviceTest.cpp
    VolumeMixerTest.cpp
    PeriodicWorkThreadTest.cpp
    SerialWorkerTest.cpp
    $<$<PLATFORM_ID:Windows>:WindowsFakeAudio.h>
    $<$<PLATFORM_ID:Windows>:WindowsFakeAudio.cpp>
    $<$<PLATFORM_ID:Windows>:WindowsAudioSessionTest.cpp>
    $<$<PLATFORM_ID:Windows>:WindowsAudioDeviceTest.cpp>
    $<$<PLATFORM_ID:Windows>:WindowsVolumeMixerTest.cpp>
    $<$<PLATFORM_ID:Windows>:WindowsNotificationClientTest.cpp>
    $<$<PLATFORM_ID:Darwin>:MacOSCoreAudioApiTest.cpp>
    $<$<PLATFORM_ID:Darwin>:MacOSFakeCoreAudio.h>
    $<$<PLATFORM_ID:Darwin>:MacOSFakeCoreAudio.cpp>
    $<$<PLATFORM_ID:Darwin>:MacOSCoreAudioUtilsTest.cpp>
    $<$<PLATFORM_ID:Darwin>:MacOSAudioDeviceTest.cpp>
    $<$<PLATFORM_ID:Darwin>:MacOSAudioSessionTest.cpp>
    $<$<PLATFORM_ID:Darwin>:MacOSVolumeMixerTest.cpp>
    AudioDspTest.cpp
    AudioBufferViewTest.cpp
    CoreAudioBufferListTest.cpp
    LogTest.cpp
    MacOSProcessPolicyTest.cpp
    ProcessDeviceTrackerTest.cpp
    PulseBackendLogicTest.cpp
    SessionStateCacheTest.cpp
    SystemSoundsTest.cpp
    TextEncodingTest.cpp
    VersionResourceTest.cpp
    ConcurrencyStressTest.cpp
    MockVolumeMixerTest.cpp
    FakeVolumeMixerTest.cpp
    PeakRateTest.cpp
    VolumeMemoryTest.cpp
)

target_link_libraries(vmx_tests
    PRIVATE vmx::mock # Before what it links, so Apple's ld sees vmx::core once.
    PRIVATE vmx::core
    PRIVATE GTest::gtest_main
    PRIVATE GTest::gmock
    PRIVATE $<$<PLATFORM_ID:Windows>:Version>
)

target_include_directories(vmx_tests
    PRIVATE ${CMAKE_SOURCE_DIR}/src
)

set_target_properties(vmx_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

if (MSVC)
    target_compile_options(vmx_tests PRIVATE /W4 /WX)
else()
    target_compile_options(vmx_tests PRIVATE -Wall -Wextra -Wpedantic -Werror -Wshadow)
endif()

# The build runs the program once to list its tests. CMake's own limit, 5 s, is too short
# for a build machine that stands still for a moment.
gtest_discover_tests(vmx_tests
    DISCOVERY_TIMEOUT 60
    PROPERTIES
        LABELS "unit"
        TIMEOUT 15
)

# VersionResource.AgreesWithWindowsOnSystemPrograms reads every program in System32. On a
# fresh build machine the first opening of each takes time the test can't control: 7.5 s to
# more than 25 s on GitHub's Windows runners, 0.03 to 0.08 s once the files have been opened
# (VMX's own reading takes 1 ms). It gets 120 s; the others keep 15 s. The discovered tests
# exist only when CTest runs, so the limit is set from a file CTest reads after them, which
# ignores a name it doesn't know: the configure checks that the test still has this one.
if (WIN32)
    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VersionResourceTest.cpp" vmx_tests_slow
        REGEX "^TEST\\(VersionResource, AgreesWithWindowsOnSystemPrograms\\)")
    if (NOT vmx_tests_slow)
        message(FATAL_ERROR "VersionResource.AgreesWithWindowsOnSystemPrograms is gone from "
            "VersionResourceTest.cpp: give its new name the 120 s limit below.")
    endif()
    set(vmx_tests_timeouts "${CMAKE_CURRENT_BINARY_DIR}/vmx_tests_timeouts.cmake")
    file(WRITE "${vmx_tests_timeouts}"
        "set_tests_properties(VersionResource.AgreesWithWindowsOnSystemPrograms PROPERTIES TIMEOUT 120)\n")
    set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${vmx_tests_timeouts}")
endif()

if (VMX_INSTALL)
    add_test(
        NAME Packaging.FindPackageConsumerSmoke
        COMMAND ${CMAKE_COMMAND}
            -DVMX_SOURCE_DIR=${CMAKE_SOURCE_DIR}
            -DVMX_BINARY_DIR=${CMAKE_BINARY_DIR}
            -DVMX_BUILD_CONFIG=$<CONFIG>
            -DVMX_GENERATOR=${CMAKE_GENERATOR}
            -DVMX_GENERATOR_PLATFORM=${CMAKE_GENERATOR_PLATFORM}
            -DVMX_GENERATOR_TOOLSET=${CMAKE_GENERATOR_TOOLSET}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/run_consumer_smoke.cmake
    )
    set_tests_properties(Packaging.FindPackageConsumerSmoke PROPERTIES
        LABELS "packaging"
        TIMEOUT 120
    )
endif()

# The Linux backend against real sound servers with virtual devices. Skipped where
# the server isn't installed.
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND VMX_LINUX_PULSE)
    add_executable(vmx_linux_tests linux/LinuxBackendTest.cpp)
    target_link_libraries(vmx_linux_tests PRIVATE vmx::core PRIVATE GTest::gtest_main)
    target_include_directories(vmx_linux_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_options(vmx_linux_tests PRIVATE -Wall -Wextra -Wpedantic -Werror -Wshadow)
    foreach (server IN ITEMS pipewire pulseaudio)
        set(script ${CMAKE_CURRENT_SOURCE_DIR}/linux/sound_server.sh)
        add_test(NAME LinuxBackend.${server} COMMAND ${script} run $<TARGET_FILE:vmx_linux_tests>)
        set_tests_properties(LinuxBackend.${server} PROPERTIES
            ENVIRONMENT "VMX_TEST_SERVER=${server};VMX_TEST_SERVER_SCRIPT=${script};TSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/linux/tsan.supp"
            LABELS "integration"
            SKIP_RETURN_CODE 77
            TIMEOUT 240
        )
    endforeach()
endif()

add_subdirectory(fuzz)
