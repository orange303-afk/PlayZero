cmake_minimum_required(VERSION 3.22)

project(PlayZero VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32)
    message(FATAL_ERROR "PlayZero is a Windows desktop application.")
endif()

# Locate the FFmpeg shared development package in third_party/ffmpeg-*.
file(GLOB FFMPEG_CANDIDATES LIST_DIRECTORIES true "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg-*")
if(NOT FFMPEG_DIR)
    foreach(candidate ${FFMPEG_CANDIDATES})
        if(EXISTS "${candidate}/include/libavformat/avformat.h" AND EXISTS "${candidate}/lib/avformat.lib")
            set(FFMPEG_DIR "${candidate}")
            break()
        endif()
    endforeach()
endif()
if(NOT FFMPEG_DIR)
    message(FATAL_ERROR "FFmpeg shared dev package not found. Run scripts/fetch-ffmpeg.ps1 first (expects third_party/ffmpeg-* with include/, lib/, bin/).")
endif()
message(STATUS "FFmpeg: ${FFMPEG_DIR}")

set(PLAYZERO_SOURCES
    src/main.cpp
    src/audio_engine.cpp
    src/audio_engine.hpp
    src/association_dialog.cpp
    src/association_dialog.hpp
    src/graphics.cpp
    src/graphics.hpp
    src/settings.cpp
    src/settings.hpp
    src/ui_helpers.cpp
    src/ui_helpers.hpp
    src/formats.hpp
    resources/playzero.rc
)

add_executable(PlayZero WIN32 ${PLAYZERO_SOURCES})
target_include_directories(PlayZero PRIVATE src "${FFMPEG_DIR}/include")
target_compile_definitions(PlayZero PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _CRT_SECURE_NO_WARNINGS
)
if(MSVC)
    target_compile_options(PlayZero PRIVATE /W3 /permissive- /utf-8 /EHsc)
    set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT PlayZero)
endif()

target_link_directories(PlayZero PRIVATE "${FFMPEG_DIR}/lib")
target_link_libraries(PlayZero PRIVATE
    avformat avcodec avutil swresample
    d2d1 dwrite d3d11 dxgi dcomp dwmapi
    mmdevapi ole32 user32 gdi32 shell32 shlwapi comctl32
)

# Copy runtime DLLs and create a self-contained runnable directory.
set(PLAYZERO_FFMPEG_RUNTIME
    avcodec-62.dll
    avformat-62.dll
    avutil-60.dll
    swresample-6.dll
)
foreach(dll ${PLAYZERO_FFMPEG_RUNTIME})
    add_custom_command(TARGET PlayZero POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${FFMPEG_DIR}/bin/${dll}"
            "$<TARGET_FILE_DIR:PlayZero>/${dll}"
    )
endforeach()
if(EXISTS "${FFMPEG_DIR}/LICENSE.txt")
    add_custom_command(TARGET PlayZero POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${FFMPEG_DIR}/LICENSE.txt"
            "$<TARGET_FILE_DIR:PlayZero>/FFmpeg-LICENSE.txt"
    )
endif()

# Portable/installer staging directory: build/Release/PlayZero.exe + DLLs is ready to run.
set_target_properties(PlayZero PROPERTIES
    OUTPUT_NAME "PlayZero"
)
