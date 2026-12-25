# Public behavior tests consume canonical SDK headers/targets. Private util tests may access src/ support headers.

function(picpp_add_test name src sdk_target)
    add_executable(${name} "${src}" "${CMAKE_CURRENT_SOURCE_DIR}/test_main.cpp")
    target_compile_definitions(${name} PRIVATE PI_TESTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(${name} PRIVATE doctest ${sdk_target})
    add_test(NAME ${name} COMMAND ${name})
endfunction()

function(picpp_add_private_test name src sdk_target)
    add_executable(${name} "${src}" "${CMAKE_CURRENT_SOURCE_DIR}/test_main.cpp")
    target_compile_definitions(${name} PRIVATE PI_TESTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    target_include_directories(${name} PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(${name} PRIVATE doctest ${sdk_target})
    add_test(NAME ${name} COMMAND ${name})
endfunction()

function(picpp_add_sdk_consumer_test name src sdk_target)
    add_executable(${name} "${src}" "${CMAKE_CURRENT_SOURCE_DIR}/test_main.cpp")
    target_link_libraries(${name} PRIVATE doctest ${sdk_target})
    add_test(NAME ${name} COMMAND ${name})
endfunction()

picpp_add_test(test_smoke "${CMAKE_CURRENT_SOURCE_DIR}/test_smoke.cpp" pi::ai)
picpp_add_private_test(test_string "${CMAKE_CURRENT_SOURCE_DIR}/util/test_string.cpp" pi::ai)
picpp_add_test(test_cancel_token "${CMAKE_CURRENT_SOURCE_DIR}/util/test_cancel_token.cpp" pi::ai)
picpp_add_test(test_event_stream "${CMAKE_CURRENT_SOURCE_DIR}/ai/test_event_stream.cpp" pi::ai)
picpp_add_test(test_provider "${CMAKE_CURRENT_SOURCE_DIR}/ai/test_provider.cpp" pi::ai)
picpp_add_private_test(test_sse_parser "${CMAKE_CURRENT_SOURCE_DIR}/ai/test_sse_parser.cpp" pi::ai)
picpp_add_private_test(test_streaming_json "${CMAKE_CURRENT_SOURCE_DIR}/ai/test_streaming_json.cpp" pi::ai)
picpp_add_private_test(test_provider_compat "${CMAKE_CURRENT_SOURCE_DIR}/ai/test_provider_compat.cpp" pi::ai)
picpp_add_private_test(test_openai_request "${CMAKE_CURRENT_SOURCE_DIR}/ai/test_openai_request.cpp" pi::ai)
picpp_add_private_test(test_openai_completions_decoder "${CMAKE_CURRENT_SOURCE_DIR}/ai/test_openai_completions_decoder.cpp" pi::ai)
picpp_add_private_test(test_openai_tool_streaming "${CMAKE_CURRENT_SOURCE_DIR}/ai/test_openai_tool_streaming.cpp" pi::ai)
picpp_add_private_test(test_anthropic "${CMAKE_CURRENT_SOURCE_DIR}/ai/test_anthropic.cpp" pi::ai)
picpp_add_private_test(test_openai_provider "${CMAKE_CURRENT_SOURCE_DIR}/ai/test_openai_provider.cpp" pi::ai)
picpp_add_private_test(test_retry "${CMAKE_CURRENT_SOURCE_DIR}/ai/test_retry.cpp" pi::ai)
picpp_add_private_test(test_thread_guard "${CMAKE_CURRENT_SOURCE_DIR}/util/test_thread_guard.cpp" pi::ai)
picpp_add_test(test_message_json "${CMAKE_CURRENT_SOURCE_DIR}/agent/test_message_json.cpp" pi::agent)
picpp_add_test(test_events_json "${CMAKE_CURRENT_SOURCE_DIR}/agent/test_events_json.cpp" pi::agent)
picpp_add_test(test_agent_api "${CMAKE_CURRENT_SOURCE_DIR}/agent/test_agent_api.cpp" pi::agent)
picpp_add_test(test_agent_loop "${CMAKE_CURRENT_SOURCE_DIR}/agent/test_agent_loop.cpp" pi::agent)
picpp_add_test(test_agent_tools "${CMAKE_CURRENT_SOURCE_DIR}/agent/test_agent_tools.cpp" pi::agent)
picpp_add_test(test_agent_queue "${CMAKE_CURRENT_SOURCE_DIR}/agent/test_agent_queue.cpp" pi::agent)
picpp_add_test(test_agent_lifecycle "${CMAKE_CURRENT_SOURCE_DIR}/agent/test_agent_lifecycle.cpp" pi::agent)
picpp_add_private_test(test_agent_repair "${CMAKE_CURRENT_SOURCE_DIR}/agent/test_repair.cpp" pi::agent)
picpp_add_private_test(test_tool_validation "${CMAKE_CURRENT_SOURCE_DIR}/agent/test_tool_validation.cpp" pi::agent)

# Compatibility trace producer. It is compiled on every platform but only
# executed by the Linux reference workflow against the exact pi v0.80.0 checkout.
add_executable(
    pi_reference_trace
    "${CMAKE_CURRENT_SOURCE_DIR}/reference/cpp/trace_main.cpp"
)
target_link_libraries(pi_reference_trace PRIVATE pi::ai)

# Agent differential trace producer. Compiled on every platform; executed by
# the Compatibility workflow against the exact pi v0.80.0 checkout.
add_executable(
    pi_agent_reference_trace
    "${CMAKE_CURRENT_SOURCE_DIR}/reference/cpp/agent_trace_main.cpp"
)
target_link_libraries(pi_agent_reference_trace PRIVATE pi::agent)

picpp_add_sdk_consumer_test(
    test_ai_sdk
    "${CMAKE_CURRENT_SOURCE_DIR}/consumer/test_ai_sdk.cpp"
    pi::ai
)
picpp_add_sdk_consumer_test(
    test_agent_sdk
    "${CMAKE_CURRENT_SOURCE_DIR}/consumer/test_agent_sdk.cpp"
    pi::agent
)
picpp_add_sdk_consumer_test(
    test_coding_agent_sdk
    "${CMAKE_CURRENT_SOURCE_DIR}/consumer/test_coding_agent_sdk.cpp"
    pi::coding-agent
)

add_test(NAME picpp_version COMMAND $<TARGET_FILE:picpp> --version)
string(REPLACE "." "\\." picpp_version_pattern "${PROJECT_VERSION}")
set_tests_properties(picpp_version PROPERTIES
    PASS_REGULAR_EXPRESSION "^picpp v${picpp_version_pattern}[\r\n]*$"
)

add_test(NAME picpp_help COMMAND $<TARGET_FILE:picpp> --help)
set_tests_properties(picpp_help PROPERTIES
    PASS_REGULAR_EXPRESSION "--mode text"
)

add_test(NAME picpp_help_default COMMAND $<TARGET_FILE:picpp>)
set_tests_properties(picpp_help_default PROPERTIES
    PASS_REGULAR_EXPRESSION "picpp -p"
)
set_tests_properties(test_agent_tools test_agent_queue test_agent_lifecycle PROPERTIES TIMEOUT 30)

picpp_add_sdk_consumer_test(test_file_mutations
    "${CMAKE_CURRENT_SOURCE_DIR}/consumer/test_file_mutations.cpp" pi::coding-agent)
set_tests_properties(test_file_mutations PROPERTIES TIMEOUT 30)

picpp_add_sdk_consumer_test(test_bash_tool
    "${CMAKE_CURRENT_SOURCE_DIR}/consumer/test_bash_tool.cpp" pi::coding-agent)
set_tests_properties(test_bash_tool PROPERTIES TIMEOUT 45 ENVIRONMENT "PI_TEST_PRIVATE_VALUE=not-for-child")
if(WIN32)
    find_package(Git REQUIRED)
    get_filename_component(git_bin "${GIT_EXECUTABLE}" DIRECTORY)
    find_program(test_git_bash bash.exe HINTS "${git_bin}/../usr/bin" "${git_bin}/../bin"
        NO_DEFAULT_PATH REQUIRED)
    target_compile_definitions(test_bash_tool PRIVATE PI_TEST_BASH="${test_git_bash}")
endif()

picpp_add_sdk_consumer_test(test_workspace_replay
    "${CMAKE_CURRENT_SOURCE_DIR}/consumer/test_workspace_replay.cpp" pi::coding-agent)
set_tests_properties(test_workspace_replay PROPERTIES TIMEOUT 30)

picpp_add_sdk_consumer_test(test_system_prompt
    "${CMAKE_CURRENT_SOURCE_DIR}/consumer/test_system_prompt.cpp" pi::coding-agent)

picpp_add_sdk_consumer_test(test_model_catalog
    "${CMAKE_CURRENT_SOURCE_DIR}/consumer/test_model_catalog.cpp" pi::coding-agent)
picpp_add_sdk_consumer_test(test_model_config
    "${CMAKE_CURRENT_SOURCE_DIR}/consumer/test_model_config.cpp" pi::coding-agent)

# The real HTTP round trip needs only a local Python interpreter and loopback.
if(PROJECT_IS_TOP_LEVEL)
    add_executable(compat_consumer reference/compat/main.cpp)
    target_include_directories(compat_consumer PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(compat_consumer PRIVATE pi::coding-agent)
    add_executable(anthropic_consumer reference/anthropic/main.cpp)
    target_link_libraries(anthropic_consumer PRIVATE pi::ai)
    add_executable(config_consumer reference/config/main.cpp)
    target_link_libraries(config_consumer PRIVATE pi::coding-agent)
    find_package(Python3 3.9 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME test_compat_http COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/reference/test_compat_http.py" $<TARGET_FILE:compat_consumer>)
        set_tests_properties(test_compat_http PROPERTIES TIMEOUT 60)
        add_test(NAME test_anthropic_http COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/reference/test_anthropic_http.py"
            --cpp-runner $<TARGET_FILE:anthropic_consumer> --cli $<TARGET_FILE:picpp>)
        set_tests_properties(test_anthropic_http PROPERTIES TIMEOUT 60)
        add_test(NAME test_model_switch COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/reference/test_model_switch.py"
            $<TARGET_FILE:picpp> $<TARGET_FILE:config_consumer>)
        set_tests_properties(test_model_switch PROPERTIES TIMEOUT 75)
        add_test(NAME test_config_http COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/reference/test_config_http.py"
            --cpp-runner $<TARGET_FILE:config_consumer>)
        set_tests_properties(test_config_http PROPERTIES TIMEOUT 45)
        if(NOT WIN32)
            set(test_git_bash /bin/bash)
        endif()
        add_test(NAME test_print COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/reference/test_print.py"
            --cli $<TARGET_FILE:picpp> --bash "${test_git_bash}")
        set_tests_properties(test_print PROPERTIES TIMEOUT 90)
        add_test(NAME test_repl COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/reference/test_repl.py" $<TARGET_FILE:picpp>)
        set_tests_properties(test_repl PROPERTIES TIMEOUT 60)
        add_test(NAME test_resume COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/reference/test_resume.py" $<TARGET_FILE:picpp>)
        set_tests_properties(test_resume PROPERTIES TIMEOUT 60)
        add_test(NAME test_install COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/install/check.py"
            --cmake "${CMAKE_COMMAND}" --build "${PROJECT_BINARY_DIR}" --config "$<CONFIG>"
            --generator "${CMAKE_GENERATOR}" --platform "${CMAKE_GENERATOR_PLATFORM}"
            --toolset "${CMAKE_GENERATOR_TOOLSET}" --compiler "${CMAKE_CXX_COMPILER}"
            --bindir "${CMAKE_INSTALL_BINDIR}" --includedir "${CMAKE_INSTALL_INCLUDEDIR}"
            --bash "${test_git_bash}")
        set_tests_properties(test_install PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE)
    endif()
endif()

picpp_add_sdk_consumer_test(test_session
    "${CMAKE_CURRENT_SOURCE_DIR}/consumer/test_session.cpp" pi::coding-agent)
target_compile_definitions(test_session PRIVATE
    PI_SESSION_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/pi-v0.80.0/session/all.jsonl")
