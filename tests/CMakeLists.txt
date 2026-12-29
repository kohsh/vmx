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
