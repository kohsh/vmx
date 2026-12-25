# vmx::mock: a synthetic mixer (MockVolumeMixer) that runs without audio
# hardware, and deterministic fakes (FakeVolumeMixer, FakeAudioDevice,
# FakeAudioSession) for unit tests. Only the headers under <vmx/mock/> are
# public; MockAudioDevice and MockAudioSession stay private.

add_library(vmx_mock
    MockAudioDevice.cpp
    MockAudioDevice.h
    MockAudioSession.cpp
    MockAudioSession.h
    MockVolumeMixer.cpp
    ${include_dir}/vmx/mock/FakeAudioDevice.h
    ${include_dir}/vmx/mock/FakeAudioSession.h
    ${include_dir}/vmx/mock/FakeVolumeMixer.h
    ${include_dir}/vmx/mock/MockVolumeMixer.h
)

add_library(vmx::mock ALIAS vmx_mock)
set_target_properties(vmx_mock PROPERTIES EXPORT_NAME mock)

target_compile_features(vmx_mock PUBLIC cxx_std_20)
target_link_libraries(vmx_mock PUBLIC vmx_core)

target_include_directories(vmx_mock
    PRIVATE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    PUBLIC
        $<BUILD_INTERFACE:${include_dir}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

if (MSVC)
    target_compile_options(vmx_mock PRIVATE /W4 /WX)
else()
    target_compile_options(vmx_mock PRIVATE -Wall -Wextra -Wpedantic -Werror -Wmissing-declarations -Wdeprecated -Wshadow)
    if (VMX_BUILD_FUZZERS)
        target_compile_options(vmx_mock PRIVATE -fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
    endif()
endif()

if(VMX_INSTALL)
    install(
        TARGETS vmx_mock
        EXPORT vmxTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
endif()
