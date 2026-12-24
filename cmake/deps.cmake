include(FetchContent)

# CMake 4 兼容：允许声明 cmake_minimum_required < 3.5 的旧依赖（如 doctest）
set(CMAKE_POLICY_VERSION_MINIMUM "3.5" CACHE STRING "")

# FetchContent dependencies are implementation details of the SDK. Keep them
# static so an external pi::ai consumer does not inherit private CPR/libcurl
# runtime DLL deployment requirements on Windows. Use a directory-scoped normal
# variable instead of forcing the parent project's BUILD_SHARED_LIBS cache.
set(BUILD_SHARED_LIBS OFF)

# 关闭依赖自带的测试与示例，避免拖慢构建
set(DOCTEST_WITH_TESTS OFF CACHE BOOL "")
set(DOCTEST_WITH_EXAMPLES OFF CACHE BOOL "")
set(CPR_BUILD_TESTS OFF CACHE BOOL "")
set(CPR_BUILD_TESTS_SSL OFF CACHE BOOL "")
set(CPR_BUILD_TESTS_PROXY OFF CACHE BOOL "")
set(CPR_CURL_NOSIGNAL ON CACHE BOOL "")
set(CPR_USE_SYSTEM_CURL OFF CACHE BOOL "")
set(CPR_ENABLE_CURL_HTTP_ONLY ON CACHE BOOL "")
set(CPR_CURL_USE_LIBPSL OFF CACHE BOOL "")
set(CURL_ZLIB OFF CACHE BOOL "")

# Declare 全部前置 → 统一 MakeAvailable；pin 精确 tag；SYSTEM 隔离依赖警告
FetchContent_Declare(json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG        v3.11.3
    SYSTEM)
FetchContent_Declare(doctest
    GIT_REPOSITORY https://github.com/doctest/doctest.git
    GIT_TAG        v2.4.12
    SYSTEM)
FetchContent_Declare(cpr
    GIT_REPOSITORY https://github.com/libcpr/cpr.git
    GIT_TAG        1.14.2
    SYSTEM)

# Keep static transport linkage independent of optional packages on the build host.
# Local variables also override AUTO values in pre-existing build directories.
# Seed typed cache entries before curl's pre-CMP0126 option macro sets AUTO.
foreach(codec IN ITEMS CURL_BROTLI CURL_ZSTD)
    set(${codec} OFF CACHE STRING "Optional curl codec")
    set(${codec} OFF)
endforeach()
# curl tests these cached pkg-config results even when detection is disabled.
set(BROTLI_FOUND OFF)
set(ZSTD_FOUND OFF)
set(USE_LIBIDN2 OFF)
set(USE_NGHTTP2 OFF)
set(CURL_USE_LIBSSH2 OFF)
if(PROJECT_IS_TOP_LEVEL)
    set(CURL_DISABLE_INSTALL ON)
endif()

FetchContent_MakeAvailable(json doctest cpr)

# The top-level SDK controls the layout of bundled libraries and their licenses.
if(PROJECT_IS_TOP_LEVEL)
    foreach(dep IN ITEMS json doctest cpr)
        set_property(DIRECTORY "${${dep}_SOURCE_DIR}" PROPERTY EXCLUDE_FROM_ALL TRUE)
    endforeach()
endif()
