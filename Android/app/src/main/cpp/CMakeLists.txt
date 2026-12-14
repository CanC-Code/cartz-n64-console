cmake_minimum_required(VERSION 3.22.1)
project(cartzconsole)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_definitions(_LANGUAGE_C PORT=1 __aarch64__ F3DEX_GBI __ANDROID__)

set(NDK_GLUE_DIR ${CMAKE_ANDROID_NDK}/sources/android/native_app_glue)
if(NOT EXISTS "${NDK_GLUE_DIR}/android_native_app_glue.c")
    set(NDK_GLUE_DIR $ENV{ANDROID_NDK_HOME}/sources/android/native_app_glue)
endif()
if(NOT EXISTS "${NDK_GLUE_DIR}/android_native_app_glue.c")
    message(FATAL_ERROR "android_native_app_glue.c not found under ${NDK_GLUE_DIR}")
endif()

set(CARTZ_CONSOLE_SOURCES
    cartz/cartz_core.cpp
    emulator/n64_core.cpp
    emulator/pi_hle.cpp
    emulator/resource_mgr.cpp
    emulator/gfx_interpreter.cpp
    emulator/ptr_shim.cpp
    emulator/stubs.cpp
    emulator/texture_png_loader.cpp
    menu/menu.cpp
    ultra/NativeBridge.cpp
    ultra/parameters.cpp
    ultra/libm_vals.cpp
    ultra/exceptasm.cpp
    ultra/LinkerSymbols.cpp
    ultra/setintmask.cpp
    ultra/math_bridge.cpp
    ultra/audio_bridge.cpp
    ultra/audio_helper.cpp
    ultra/lowlevel_bridge.cpp
    native_main.cpp
)

set(ZLIB_SOURCES
    ultra/zlib/adler32.c
    ultra/zlib/compress.c
    ultra/zlib/crc32.c
    ultra/zlib/deflate.c
    ultra/zlib/infback.c
    ultra/zlib/inffast.c
    ultra/zlib/inflate.c
    ultra/zlib/inftrees.c
    ultra/zlib/trees.c
    ultra/zlib/uncompr.c
    ultra/zlib/zutil.c
)

add_library(cartzconsole SHARED ${CARTZ_CONSOLE_SOURCES} ${ZLIB_SOURCES})

target_include_directories(cartzconsole PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/cartz
    ${CMAKE_CURRENT_SOURCE_DIR}/emulator
    ${CMAKE_CURRENT_SOURCE_DIR}/menu
    ${CMAKE_CURRENT_SOURCE_DIR}/ultra
    ${CMAKE_CURRENT_SOURCE_DIR}/ultra/zlib
    ${NDK_GLUE_DIR}
)

set_source_files_properties(${CARTZ_CONSOLE_SOURCES} PROPERTIES
    COMPILE_FLAGS "-std=c++17 -O3 -w -fpermissive"
)
set_source_files_properties(${ZLIB_SOURCES} PROPERTIES
    COMPILE_FLAGS "-std=gnu11 -O3 -w"
)

add_library(native_app_glue STATIC "${NDK_GLUE_DIR}/android_native_app_glue.c")
target_include_directories(native_app_glue PUBLIC "${NDK_GLUE_DIR}")
set_source_files_properties("${NDK_GLUE_DIR}/android_native_app_glue.c" PROPERTIES
    COMPILE_FLAGS "-std=gnu11 -O2 -w"
)

find_library(log-lib log)
find_library(android-lib android)
find_library(egl-lib EGL)
find_library(gles3-lib GLESv3)
find_library(gles2-lib GLESv2)

target_link_libraries(cartzconsole
    ${log-lib}
    ${android-lib}
    ${egl-lib}
    ${gles3-lib}
    ${gles2-lib}
    native_app_glue
    atomic
    m
    dl
)

target_link_options(cartzconsole PRIVATE
    "-Wl,--export-dynamic"
    "-Wl,-u,ANativeActivity_onCreate"
)
