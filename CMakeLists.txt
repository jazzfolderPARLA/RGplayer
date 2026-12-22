cmake_minimum_required(VERSION 3.16)
project(RGplayer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED sdl2)
pkg_check_modules(ALSA REQUIRED alsa)
pkg_check_modules(GLIB REQUIRED glib-2.0 gthread-2.0 gio-2.0)

find_path(FLUID_INC fluidsynth.h PATHS /tmp/fs-install/include NO_DEFAULT_PATH)
find_library(FLUID_LIB NAMES fluidsynth libfluidsynth.a PATHS /tmp/fs-install/lib /tmp/fs-install/lib/aarch64-linux-gnu NO_DEFAULT_PATH)

if(NOT FLUID_INC OR NOT FLUID_LIB)
    pkg_check_modules(FLUID_PKG REQUIRED fluidsynth)
    set(FLUID_INC ${FLUID_PKG_INCLUDE_DIRS})
    set(FLUID_LIB ${FLUID_PKG_LIBRARIES})
endif()

add_executable(rgplayer
    src/main.cpp
    src/synth.cpp
    src/midi.cpp
    src/ble_midi.cpp
    src/config.cpp
)

target_include_directories(rgplayer PRIVATE
    src
    ${FLUID_INC}
    ${SDL2_INCLUDE_DIRS}
    ${ALSA_INCLUDE_DIRS}
    ${GLIB_INCLUDE_DIRS}
)

target_link_directories(rgplayer PRIVATE
    ${SDL2_LIBRARY_DIRS}
    ${ALSA_LIBRARY_DIRS}
    ${GLIB_LIBRARY_DIRS}
)

target_link_libraries(rgplayer PRIVATE
    ${FLUID_LIB}
    ${GLIB_LIBRARIES}
    ${SDL2_LIBRARIES}
    ${ALSA_LIBRARIES}
    pthread
    m
    dl
)

target_link_options(rgplayer PRIVATE -static-libgcc -static-libstdc++)
