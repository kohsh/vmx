cmake_minimum_required(VERSION 3.16)

if(VMX_BUILD_FUZZERS AND NOT DEFINED CMAKE_CXX_COMPILER AND NOT DEFINED ENV{CXX})
    if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
        set(CMAKE_C_COMPILER "/opt/homebrew/opt/llvm/bin/clang" CACHE FILEPATH "C compiler for fuzzing")
        set(CMAKE_CXX_COMPILER "/opt/homebrew/opt/llvm/bin/clang++" CACHE FILEPATH "C++ compiler for fuzzing")
        set(CMAKE_OBJCXX_COMPILER "/opt/homebrew/opt/llvm/bin/clang++" CACHE FILEPATH "ObjC++ compiler for fuzzing")
    else()
        set(CMAKE_C_COMPILER "clang" CACHE FILEPATH "C compiler for fuzzing")
        set(CMAKE_CXX_COMPILER "clang++" CACHE FILEPATH "C++ compiler for fuzzing")
    endif()
endif()

project(
    vmx
    VERSION 0.6.1
    DESCRIPTION "Volume Mixing Library"
    LANGUAGES CXX
)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(VMX_LINUX_PULSE "build the Linux backend; needs libpulse's headers" ON)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    option(VMX_BUILD_EXAMPLES    "whether or not examples should be built" ON)
    option(VMX_BUILD_TESTS       "whether or not unit tests should be built" ON)
    option(VMX_BUILD_FUZZERS     "whether or not libFuzzer targets should be built" OFF)
    option(VMX_BUILD_DOCS        "whether or not Doxygen documentation targets should be generated" OFF)
    option(VMX_BUILD_SRC_PACKAGE "whether or not the source package should be built" ON)
    option(VMX_INSTALL           "whether or not install targets should be generated" ON)
else()
    option(VMX_BUILD_TESTS       "whether or not unit tests should be built" OFF)
    option(VMX_BUILD_FUZZERS     "whether or not libFuzzer targets should be built" OFF)
    option(VMX_BUILD_DOCS        "whether or not Doxygen documentation targets should be generated" OFF)
    option(VMX_INSTALL           "whether or not install targets should be generated" OFF)
endif()

add_subdirectory(src)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    if(VMX_BUILD_SRC_PACKAGE)
        set(package_files include/ src/ cmake/ CMakeLists.txt LICENSE)
        add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/vmx-src.zip
            COMMAND ${CMAKE_COMMAND} -E tar c ${CMAKE_CURRENT_BINARY_DIR}/vmx-src.zip --format=zip -- ${package_files}
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
            DEPENDS ${package_files})
        add_custom_target(vmx_src_package DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/vmx-src.zip)
    endif()

    if(VMX_BUILD_EXAMPLES)
        add_subdirectory(examples)
    endif()

    if(VMX_BUILD_TESTS)
        enable_testing()
        add_subdirectory(tests)
    elseif(VMX_BUILD_FUZZERS)
        add_subdirectory(tests/fuzz fuzz)
    endif()

    if(VMX_BUILD_DOCS)
        find_package(Doxygen REQUIRED dot)
        add_custom_target(vmx_docs
            COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_SOURCE_DIR}/build/docs/html/internal
            COMMAND ${DOXYGEN_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/docs/Doxyfile.public
            COMMAND ${DOXYGEN_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/docs/Doxyfile.internal
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
            COMMENT "Generating public and internal Doxygen documentation"
        )
    endif()
endif()

if(VMX_INSTALL)
    install(
        DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include/
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    )

    install(
        EXPORT vmxTargets
        FILE vmxTargets.cmake
        NAMESPACE vmx::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/vmx
    )

    configure_package_config_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/vmxConfig.cmake.in
        ${CMAKE_CURRENT_BINARY_DIR}/vmxConfig.cmake
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/vmx
    )

    write_basic_package_version_file(
        ${CMAKE_CURRENT_BINARY_DIR}/vmxConfigVersion.cmake
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion
    )

    install(
        FILES
            ${CMAKE_CURRENT_BINARY_DIR}/vmxConfig.cmake
            ${CMAKE_CURRENT_BINARY_DIR}/vmxConfigVersion.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/vmx
    )
endif()