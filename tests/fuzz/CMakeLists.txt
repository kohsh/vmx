function(vmx_add_fuzzer name)
    if(VMX_BUILD_FUZZERS)
        if(APPLE)
            add_executable(${name} ${name}.cpp MacOSFuzzSymbolizer.cpp)
        else()
            add_executable(${name} ${name}.cpp)
        endif()
        target_link_libraries(${name}
            PRIVATE vmx::mock
            PRIVATE vmx::core
        )
        target_include_directories(${name}
            PRIVATE ${CMAKE_SOURCE_DIR}/src
            PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
            PRIVATE ${CMAKE_SOURCE_DIR}/tests
        )
        set_target_properties(${name} PROPERTIES
            CXX_STANDARD 20
            CXX_STANDARD_REQUIRED ON
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/fuzz"
        )
        target_compile_options(${name} PRIVATE
            -Wall -Wextra -Wpedantic -Werror -Wshadow
            -fsanitize=fuzzer,address,undefined
            -fno-sanitize-recover=undefined
            -fno-omit-frame-pointer
        )
        target_link_options(${name} PRIVATE
            -fsanitize=fuzzer,address,undefined
            -fno-sanitize-recover=undefined
        )
    endif()

    if(VMX_BUILD_TESTS)
        add_executable(replay_${name} FuzzReplayMain.cpp ${name}.cpp)
        target_link_libraries(replay_${name}
            PRIVATE vmx::mock
            PRIVATE vmx::core
        )
        target_include_directories(replay_${name}
            PRIVATE ${CMAKE_SOURCE_DIR}/src
            PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
            PRIVATE ${CMAKE_SOURCE_DIR}/tests
        )
        set_target_properties(replay_${name} PROPERTIES
            CXX_STANDARD 20
            CXX_STANDARD_REQUIRED ON
        )
        if(MSVC)
            target_compile_options(replay_${name} PRIVATE /W4 /WX)
        else()
            target_compile_options(replay_${name} PRIVATE -Wall -Wextra -Wpedantic -Werror -Wshadow)
        endif()
        if(VMX_BUILD_FUZZERS)
            target_link_options(replay_${name} PRIVATE
                -fsanitize=address,undefined
                -fno-sanitize-recover=undefined
            )
        endif()

        add_test(
            NAME fuzz-corpus.${name}
            COMMAND replay_${name} "${CMAKE_CURRENT_SOURCE_DIR}/corpus/${name}"
        )
        set_tests_properties(fuzz-corpus.${name} PROPERTIES
            LABELS "fuzz-corpus"
            TIMEOUT 30
        )
    endif()
endfunction()

vmx_add_fuzzer(vf01_audio_dsp)
vmx_add_fuzzer(vf02_volume_file)
vmx_add_fuzzer(vf03_volume_store)
vmx_add_fuzzer(vf04_process_tracker)
vmx_add_fuzzer(vf05_process_policy)
vmx_add_fuzzer(vf06_object_graph)
vmx_add_fuzzer(vf07_peak_router)
vmx_add_fuzzer(vf08_state_cache)
vmx_add_fuzzer(vf09_peak_rate)
vmx_add_fuzzer(vf10_log)
vmx_add_fuzzer(vf11_buffer_view)
vmx_add_fuzzer(vf12_version_resource)
vmx_add_fuzzer(vf13_buffer_list)
vmx_add_fuzzer(vf15_pulse_policy)
vmx_add_fuzzer(vf16_pulse_tracker)
