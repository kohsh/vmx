get_filename_component(include_dir ${CMAKE_CURRENT_SOURCE_DIR}/../include ABSOLUTE)

if (APPLE)
    enable_language(OBJCXX)
endif()

add_library(vmx_core
    AudioDevice.cpp
    AudioSession.cpp
    AppVolumeKey.h
    AppVolumeStore.cpp
    AppVolumeStore.h
    Log.cpp
    NotificationDispatcher.cpp
    NotificationDispatcher.h
    ObserverUtils.h
    PeakRouter.cpp
    PeakRouter.h
    PeakSink.h
    VolumeMemory.cpp
    VolumeMemory.h
    VolumeMixer.cpp
    AudioBufferView.h
    AudioDsp.h
    CoreAudioBufferList.h
    MacOSProcessPolicy.h
    PeriodicWorkThread.h
    ProcessDeviceTracker.h
    SessionStateCache.h
    SystemSounds.h
    VersionResource.h
    ${include_dir}/vmx/AudioDevice.h
    ${include_dir}/vmx/AudioSession.h
    ${include_dir}/vmx/Log.h
    ${include_dir}/vmx/PeakRate.h
    ${include_dir}/vmx/VolumeMixer.h
    ${include_dir}/vmx/VolumeMixerOptions.h
    $<$<PLATFORM_ID:Windows>:
       WindowsAudioDevice.cpp
       WindowsAudioDevice.h
       WindowsAudioSession.cpp
       WindowsAudioSession.h
       WindowsUtils.h
       WindowsVolumeMixer.cpp
       WindowsVolumeMixer.h
    >
    $<$<PLATFORM_ID:Darwin>:
       MacOSAudioDevice.cpp
       MacOSAudioDevice.h
       MacOSAudioSession.cpp
       MacOSAudioSession.h
       MacOSCoreAudioUtils.h
       MacOSProcessTap.mm
       MacOSProcessTap.h
       MacOSVolumeMixer.cpp
       MacOSVolumeMixer.h
    >
)

add_library(vmx::core ALIAS vmx_core)
set_target_properties(vmx_core PROPERTIES EXPORT_NAME core)

target_compile_features(vmx_core PUBLIC cxx_std_20) # required for jthread in WindowsUtils.h

target_link_libraries(vmx_core PRIVATE $<$<PLATFORM_ID:Windows>:Version>)
if (APPLE)
    set_target_properties(vmx_core PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED ON)
    set_source_files_properties(MacOSProcessTap.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(vmx_core PRIVATE
        "-framework CoreAudio"
        "-framework AudioToolbox"
        "-framework CoreFoundation"
        "-framework Foundation"
    )
endif()

target_include_directories(vmx_core
    PRIVATE
        $<BUILD_INTERFACE:${include_dir}>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    PUBLIC
        $<BUILD_INTERFACE:${include_dir}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

if (MSVC)
    target_compile_options(vmx_core PRIVATE /W4 /WX)
else()
    target_compile_options(vmx_core PRIVATE -Wall -Wextra -Wpedantic -Werror -Wmissing-declarations -Wdeprecated -Wshadow)
    if (VMX_BUILD_FUZZERS)
        target_compile_options(vmx_core PRIVATE -fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
    endif()
endif()

if(VMX_INSTALL)
    install(
        TARGETS vmx_core
        EXPORT vmxTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
endif()

add_subdirectory(mock)
