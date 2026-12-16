cmake_minimum_required(VERSION 3.16)

project(vmx_consumer_smoke LANGUAGES CXX)

find_package(vmx CONFIG REQUIRED)

add_executable(vmx_consumer_smoke main.cpp)
target_link_libraries(vmx_consumer_smoke PRIVATE vmx::mock vmx::core)

if (MSVC)
    target_compile_options(vmx_consumer_smoke PRIVATE /W4 /WX)
else()
    target_compile_options(vmx_consumer_smoke PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

enable_testing()
add_test(NAME consumer_smoke COMMAND vmx_consumer_smoke)
