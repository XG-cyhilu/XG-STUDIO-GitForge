cmake_minimum_required(VERSION 3.21)
project(GitForge VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# 产物统一输出到 build/out
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/out)
foreach(cfg DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${cfg} ${CMAKE_BINARY_DIR}/out)
endforeach()

# ---------- libgit2 ----------
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_CLAR OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
set(USE_SSH OFF CACHE STRING "" FORCE)
set(USE_GSSAPI OFF CACHE BOOL "" FORCE)
set(USE_HTTPS WinHTTP CACHE STRING "" FORCE)
set(USE_SHA256 ON CACHE STRING "" FORCE)

if(NOT EXISTS ${CMAKE_SOURCE_DIR}/third_party/libgit2)
    message(FATAL_ERROR "缺少 third_party/libgit2，请先运行 build.ps1 自动下载依赖")
endif()
add_subdirectory(third_party/libgit2 EXCLUDE_FROM_ALL)

if(TARGET libgit2package)
    set(GITFORGE_LIBGIT2 libgit2package)
elseif(TARGET libgit2)
    set(GITFORGE_LIBGIT2 libgit2)
else()
    message(FATAL_ERROR "libgit2 构建目标未找到")
endif()
message(STATUS "libgit2 target: ${GITFORGE_LIBGIT2}")

# ---------- WebView2 ----------
set(WEBVIEW2_ROOT ${CMAKE_SOURCE_DIR}/third_party/webview2)
if(NOT EXISTS ${WEBVIEW2_ROOT}/build/native/include/WebView2.h)
    message(FATAL_ERROR "缺少 WebView2 SDK，请先运行 build.ps1 自动下载依赖")
endif()

add_executable(GitForge WIN32
    backend/main.cpp
    backend/bridge.cpp
    backend/git_engine.cpp
)

target_include_directories(GitForge PRIVATE
    backend
    third_party
    third_party/libgit2/include
    ${CMAKE_BINARY_DIR}/third_party/libgit2/include
    ${WEBVIEW2_ROOT}/build/native/include
)

target_compile_definitions(GitForge PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
)

if(MSVC)
    target_compile_options(GitForge PRIVATE /utf-8 /W3 /EHsc /MP)
endif()

target_link_libraries(GitForge PRIVATE
    ${GITFORGE_LIBGIT2}
    ${WEBVIEW2_ROOT}/build/native/x64/WebView2LoaderStatic.lib
    user32 gdi32 ole32 oleaut32 shell32 shlwapi advapi32 dwmapi
    winhttp ws2_32 crypt32 secur32 rpcrt4 bcrypt
)

# ---------- 拷贝前端资源 ----------
add_custom_command(TARGET GitForge POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${CMAKE_SOURCE_DIR}/frontend
        $<TARGET_FILE_DIR:GitForge>/frontend
    COMMENT "复制前端资源到输出目录"
)

# ---------- 引擎自检（控制台，仅开发使用） ----------
add_executable(GitForgeTest backend/git_engine.cpp tools/selftest.cpp)
target_include_directories(GitForgeTest PRIVATE
    backend
    third_party
    third_party/libgit2/include
    ${CMAKE_BINARY_DIR}/third_party/libgit2/include
)
target_compile_definitions(GitForgeTest PRIVATE UNICODE _UNICODE NOMINMAX)
if(MSVC)
    target_compile_options(GitForgeTest PRIVATE /utf-8 /W3 /EHsc)
endif()
target_link_libraries(GitForgeTest PRIVATE ${GITFORGE_LIBGIT2}
    winhttp ws2_32 crypt32 secur32 rpcrt4 bcrypt
)
