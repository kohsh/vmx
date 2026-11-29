if(NOT WIN32 AND NOT APPLE)
  return()
endif()

include(FetchContent)

# --- Fetch FTXUI --------------------------------------------------------------
set(FTXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_DOCS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  ftxui
  GIT_REPOSITORY https://github.com/ArthurSonzogni/ftxui
  GIT_TAG        v5.0.0
)
FetchContent_MakeAvailable(ftxui)
# ------------------------------------------------------------------------------

# --- Fetch CLI11 --------------------------------------------------------------
FetchContent_Declare(
  cli11
  GIT_REPOSITORY https://github.com/CLIUtils/CLI11
  GIT_TAG        v2.3.2
)
FetchContent_MakeAvailable(cli11)
# ------------------------------------------------------------------------------

# --- Fetch fmt ----------------------------------------------------------------
FetchContent_Declare(
  fmt
  GIT_REPOSITORY https://github.com/fmtlib/fmt
  GIT_TAG        10.1.1
)
FetchContent_MakeAvailable(fmt)
# ------------------------------------------------------------------------------

add_executable(vmx_example_ftxui_windows_observer
	main.cpp
	FTXUIVolumeMixerObserver.cpp
	FTXUIVolumeMixerObserver.h
)

target_link_libraries(vmx_example_ftxui_windows_observer
  PRIVATE CLI11::CLI11
  PRIVATE fmt::fmt
  PRIVATE ftxui::screen
  PRIVATE ftxui::dom
  PRIVATE ftxui::component
  PRIVATE vmx::core
)

set_target_properties(vmx_example_ftxui_windows_observer PROPERTIES CXX_STANDARD 20)
