get_filename_component(include_dir ${CMAKE_CURRENT_SOURCE_DIR}/../include ABSOLUTE)

if (APPLE)
    enable_language(OBJCXX)
endif()

add_library(vmx_core
    AudioDevice.cpp
    AudioSession.cpp
    NotificationDispatcher.cpp
    NotificationDispatcher.h
    ObserverUtils.h
    VolumeMixer.cpp
    AudioDsp.h
    PeriodicWorkThread.h
    ${include_dir}/vmx/AudioDevice.h
    ${include_dir}/vmx/AudioSession.h
    ${include_dir}/vmx/VolumeMixer.h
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

function(add_alias name target)
    add_library(${name} ALIAS ${target})
    set_target_properties(${target} PROPERTIES EXPORT_NAME ${name})
endfunction()

add_alias(vmx::core vmx_core)

target_compile_features(vmx_core PUBLIC cxx_std_20) # required for jthread in WindowsVolumeMixer.h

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

target_include_directories(vmx_core PRIVATE $<BUILD_INTERFACE:${include_dir}> $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../src>)
target_include_directories(vmx_core PUBLIC $<BUILD_INTERFACE:${include_dir}>)
target_include_directories(vmx_core SYSTEM INTERFACE $<INSTALL_INTERFACE:include>)

if (MSVC)
    target_compile_options(vmx_core PRIVATE /W4 /WX)
else()
    target_compile_options(vmx_core PRIVATE -Wall -Wextra -Wpedantic -Werror -Wmissing-declarations -Wdeprecated -Wshadow)
endif()
