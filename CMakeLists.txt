cmake_minimum_required(VERSION 3.25)

project(picpp VERSION 0.1.3 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)
if(PROJECT_IS_TOP_LEVEL)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

# 依赖先于警告选项引入（FetchContent 的子目录不继承本目录的 -Werror）
include(cmake/deps.cmake)

if(MSVC)
    add_compile_options(/W4 /WX /utf-8)
else()
    add_compile_options(-Wall -Wextra -Werror)
endif()

configure_file(cmake/version.h.in "${CMAKE_CURRENT_BINARY_DIR}/generated/version.h" @ONLY)

# ai SDK：LLM message/content、L1 provider events，以及 v0.0.2 起的 Provider/EventStream。
add_library(pi_ai STATIC
    src/ai/message.cpp
    src/ai/events.cpp
    src/ai/sse_parser.cpp
    src/ai/streaming_json.cpp
    src/ai/openai_request.cpp
    src/ai/model_replay.cpp
    src/ai/openai_completions_decoder.cpp
    src/ai/http_provider.cpp
    src/ai/anthropic_request.cpp
    src/ai/anthropic_decoder.cpp
    src/ai/http.cpp
    src/ai/retry.cpp
    src/util/string.cpp
)
add_library(pi::ai ALIAS pi_ai)
target_include_directories(pi_ai
    PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(pi_ai
    PUBLIC "$<BUILD_INTERFACE:nlohmann_json>"
    PRIVATE cpr::cpr
)

# agent SDK：AgentMessage、L2 AgentEvent，以及 v0.0.3 的 Agent/runLoop/tool runtime。
add_library(pi_agent STATIC
    src/agent/message.cpp
    src/agent/events.cpp
    src/agent/agent.cpp
    src/agent/agent_loop.cpp
    src/agent/convert_to_llm.cpp
    src/agent/tool_validation.cpp
)
add_library(pi::agent ALIAS pi_agent)
target_include_directories(pi_agent
    PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
find_package(Threads REQUIRED)
target_link_libraries(pi_agent PUBLIC pi::ai Threads::Threads)

# coding-agent SDK：v0.0.4 起加入 coding tools；v0.0.1 已冻结依赖与 public include 边界。
add_library(pi_coding_agent STATIC
    src/coding-agent/coding_agent.cpp
    src/coding-agent/config.cpp
    src/coding-agent/model_catalog.cpp
    src/coding-agent/model_compat.cpp
    src/coding-agent/session.cpp
    src/coding-agent/session_file.cpp
    src/coding-agent/session_context.cpp
    src/coding-agent/session_stats.cpp
    src/coding-agent/branch_summary.cpp
    src/coding-agent/compaction.cpp
    src/coding-agent/system_prompt.cpp
    src/coding-agent/bash.cpp
    src/coding-agent/workspace.cpp
    src/coding-agent/read.cpp
    src/coding-agent/mutation.cpp
    src/coding-agent/mutation_queue.cpp
)
if(WIN32)
    target_sources(pi_coding_agent PRIVATE src/coding-agent/bash_windows.cpp)
else()
    target_sources(pi_coding_agent PRIVATE src/coding-agent/bash_posix.cpp)
endif()
add_library(pi::coding-agent ALIAS pi_coding_agent)
target_include_directories(pi_coding_agent
    PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
)
target_link_libraries(pi_coding_agent PUBLIC pi::agent)
if(WIN32)
    target_link_libraries(pi_coding_agent PRIVATE bcrypt)
elseif(NOT APPLE)
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    target_link_libraries(pi_coding_agent PRIVATE OpenSSL::Crypto)
endif()

add_executable(picpp apps/picpp/main.cpp apps/picpp/terminal.cpp apps/picpp/print.cpp apps/picpp/repl.cpp)
target_include_directories(picpp PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(picpp PRIVATE pi::coding-agent)

foreach(layer IN ITEMS ai agent coding-agent)
    string(REPLACE "-" "_" target "pi_${layer}")
    set_target_properties(${target} PROPERTIES EXPORT_NAME "${layer}")
    target_compile_features(${target} PUBLIC cxx_std_17)
    target_include_directories(${target} PUBLIC "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
endforeach()

if(PROJECT_IS_TOP_LEVEL)
    include(cmake/install.cmake)
endif()

enable_testing()
add_subdirectory(tests)
