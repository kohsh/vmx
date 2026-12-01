# Driver script invoked by CTest (Packaging.FindPackageConsumerSmoke) to verify
# that `cmake --install` exports a working `find_package(vmx CONFIG REQUIRED)` package.

set(INSTALL_DIR "${VMX_BINARY_DIR}/_consumer_smoke_install")
set(BUILD_DIR "${VMX_BINARY_DIR}/_consumer_smoke_build")

file(REMOVE_RECURSE "${INSTALL_DIR}" "${BUILD_DIR}")

set(INSTALL_CMD "${CMAKE_COMMAND}" --install "${VMX_BINARY_DIR}" --prefix "${INSTALL_DIR}")
if (NOT "${VMX_BUILD_CONFIG}" STREQUAL "")
    list(APPEND INSTALL_CMD --config "${VMX_BUILD_CONFIG}")
endif()

execute_process(
    COMMAND ${INSTALL_CMD}
    RESULT_VARIABLE INSTALL_RES
)
if (NOT INSTALL_RES EQUAL 0)
    message(FATAL_ERROR "cmake --install failed with exit code ${INSTALL_RES}")
endif()

set(CONFIG_CMD
    "${CMAKE_COMMAND}"
    -S "${VMX_SOURCE_DIR}/tests/consumer_smoke"
    -B "${BUILD_DIR}"
    "-DCMAKE_PREFIX_PATH=${INSTALL_DIR}"
)
if (NOT "${VMX_GENERATOR}" STREQUAL "")
    list(APPEND CONFIG_CMD -G "${VMX_GENERATOR}")
endif()
if (NOT "${VMX_GENERATOR_PLATFORM}" STREQUAL "")
    list(APPEND CONFIG_CMD -A "${VMX_GENERATOR_PLATFORM}")
endif()
if (NOT "${VMX_GENERATOR_TOOLSET}" STREQUAL "")
    list(APPEND CONFIG_CMD -T "${VMX_GENERATOR_TOOLSET}")
endif()
if (NOT "${VMX_BUILD_CONFIG}" STREQUAL "")
    list(APPEND CONFIG_CMD "-DCMAKE_BUILD_TYPE=${VMX_BUILD_CONFIG}")
endif()

execute_process(
    COMMAND ${CONFIG_CMD}
    RESULT_VARIABLE CONFIG_RES
)
if (NOT CONFIG_RES EQUAL 0)
    message(FATAL_ERROR "Configuring consumer_smoke failed with exit code ${CONFIG_RES}")
endif()

set(BUILD_CMD "${CMAKE_COMMAND}" --build "${BUILD_DIR}")
if (NOT "${VMX_BUILD_CONFIG}" STREQUAL "")
    list(APPEND BUILD_CMD --config "${VMX_BUILD_CONFIG}")
endif()

execute_process(
    COMMAND ${BUILD_CMD}
    RESULT_VARIABLE BUILD_RES
)
if (NOT BUILD_RES EQUAL 0)
    message(FATAL_ERROR "Building consumer_smoke failed with exit code ${BUILD_RES}")
endif()

find_program(CTEST_EXE ctest REQUIRED)
set(TEST_CMD "${CTEST_EXE}" --test-dir "${BUILD_DIR}" --output-on-failure)
if (NOT "${VMX_BUILD_CONFIG}" STREQUAL "")
    list(APPEND TEST_CMD -C "${VMX_BUILD_CONFIG}")
endif()

execute_process(
    COMMAND ${TEST_CMD}
    RESULT_VARIABLE TEST_RES
)
if (NOT TEST_RES EQUAL 0)
    message(FATAL_ERROR "Running consumer_smoke failed with exit code ${TEST_RES}")
endif()
