if(NOT WIN32 AND NOT APPLE AND NOT (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND VMX_LINUX_PULSE))
  return()
endif()

include(FetchContent)

# --- Fetch FTXUI --------------------------------------------------------------
set(FTXUI_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_DOCS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  ftxui
  GIT_REPOSITORY https://github.com/ArthurSonzogni/ftxui
  GIT_TAG        cdf28903a7781f97ba94d30b79c3a4b0c97ccce7 # v5.0.0
)
FetchContent_MakeAvailable(ftxui)
# ------------------------------------------------------------------------------

# --- Fetch CLI11 --------------------------------------------------------------
set(CLI11_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CLI11_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CLI11_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(CLI11_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  cli11
  GIT_REPOSITORY https://github.com/CLIUtils/CLI11
  GIT_TAG        cbd58a3696887b34c70949aef21a71735a0c2ad5 # v2.7.2
)
FetchContent_MakeAvailable(cli11)
# ------------------------------------------------------------------------------

# --- Fetch fmt ----------------------------------------------------------------
set(FMT_DOC OFF CACHE BOOL "" FORCE)
set(FMT_TEST OFF CACHE BOOL "" FORCE)
set(FMT_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  fmt
  GIT_REPOSITORY https://github.com/fmtlib/fmt
  GIT_TAG        208219daff58f2a7438f6931cc2ddc358acf33ef # 12.2.1
)
FetchContent_MakeAvailable(fmt)
# ------------------------------------------------------------------------------

add_executable(vmx_example_ftxui_observer
	main.cpp
	FTXUIHelpers.h
	FTXUILogPanel.cpp
	FTXUILogPanel.h
	FTXUIAudioSessionObserver.cpp
	FTXUIAudioSessionObserver.h
	FTXUIAudioDeviceObserver.cpp
	FTXUIAudioDeviceObserver.h
	FTXUIVolumeMixerObserver.cpp
	FTXUIVolumeMixerObserver.h
)

target_link_libraries(vmx_example_ftxui_observer
  PRIVATE CLI11::CLI11
  PRIVATE fmt::fmt
  PRIVATE ftxui::screen
  PRIVATE ftxui::dom
  PRIVATE ftxui::component
  PRIVATE vmx::mock # Before what it links, so Apple's ld sees vmx::core once.
  PRIVATE vmx::core
)

set_target_properties(vmx_example_ftxui_observer PROPERTIES CXX_STANDARD 20)

if(APPLE)
  target_link_options(vmx_example_ftxui_observer PRIVATE
    "LINKER:-sectcreate,__TEXT,__info_plist,${CMAKE_CURRENT_SOURCE_DIR}/Info.plist"
  )
  set_property(TARGET vmx_example_ftxui_observer APPEND PROPERTY
    LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist"
  )
  add_custom_command(TARGET vmx_example_ftxui_observer POST_BUILD
    COMMAND codesign --force --sign - $<TARGET_FILE:vmx_example_ftxui_observer>
    COMMENT "Ad-hoc signing vmx_example_ftxui_observer to bind embedded Info.plist"
  )
endif()
