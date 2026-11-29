cmake_minimum_required(VERSION 3.20)

project(GitForge VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 输出目录统一放到 build/out 下，方便运行时定位 frontend
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/out)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/out)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/out)

# ---------------------------------------------------------------------------
# libgit2（静态库）
# ---------------------------------------------------------------------------
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_CLI OFF CACHE BOOL "" FORCE)
set(BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
set(USE_SSH OFF CACHE BOOL "" FORCE)
set(USE_BUNDLED_ZLIB ON CACHE BOOL "" FORCE)
set(STATIC_CRT OFF CACHE BOOL "" FORCE)  # 使用动态 CRT(/MD)，与主程序一致

add_subdirectory(third_party/libgit2)

# ---------------------------------------------------------------------------
# WebView2 SDK
# ---------------------------------------------------------------------------
set(WEBVIEW2_SDK_DIR ${CMAKE_SOURCE_DIR}/third_party/webview2-sdk)
set(WEBVIEW2_INCLUDE_DIR ${WEBVIEW2_SDK_DIR}/build/native/include)

# ---------------------------------------------------------------------------
# 主程序
# ---------------------------------------------------------------------------
add_executable(GitForge WIN32
    backend/main.cpp
    backend/bridge.cpp
    backend/git_engine.cpp
)

target_include_directories(GitForge PRIVATE
    ${CMAKE_SOURCE_DIR}/backend
    ${WEBVIEW2_INCLUDE_DIR}
)

# libgit2 头文件（源码树内）
target_include_directories(GitForge PRIVATE
    ${CMAKE_SOURCE_DIR}/third_party/libgit2/include
)

target_link_libraries(GitForge PRIVATE
    libgit2package
    ${WEBVIEW2_SDK_DIR}/build/native/x64/WebView2LoaderStatic.lib
)

# Windows 系统库
target_link_libraries(GitForge PRIVATE
    user32
    gdi32
    ole32
    oleaut32
    shell32
    shlwapi
    version
    advapi32
    comctl32
    windowscodecs
    winhttp
    crypt32
    rpcrt4
    bcrypt
    ws2_32
)

target_compile_definitions(GitForge PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0A00
)

# 启用 utf-8 源文件
if(MSVC)
    target_compile_options(GitForge PRIVATE /utf-8 /W3 /EHsc)
endif()

# 复制前端资源到输出目录
add_custom_command(TARGET GitForge POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${CMAKE_SOURCE_DIR}/frontend
        $<TARGET_FILE_DIR:GitForge>/frontend
    COMMENT "Copying frontend assets"
)
