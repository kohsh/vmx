add_executable(vmx_tests
    vmx_tests.cpp
)

target_link_libraries(vmx_tests
    PRIVATE vmx::core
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

add_test(NAME vmx_unit_tests COMMAND vmx_tests)
