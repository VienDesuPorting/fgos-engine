cmake_minimum_required(VERSION 3.16)
project(fgos LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# SDL2 via CMake config (libsdl2-dev), pkg-config, or manual hints:
#   cmake -DSDL2_INCLUDE_DIR=... -DSDL2_LIBRARY=...
find_package(SDL2 QUIET)
if(NOT SDL2_FOUND)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(SDL2 IMPORTED_TARGET sdl2)
    endif()
endif()
if(NOT SDL2_FOUND AND NOT TARGET PkgConfig::SDL2)
    find_path(SDL2_INCLUDE_DIR SDL.h HINTS ${SDL2_INCLUDE_DIR} PATH_SUFFIXES SDL2)
    find_library(SDL2_LIBRARY NAMES SDL2 HINTS ${SDL2_LIBRARY})
    if(NOT SDL2_INCLUDE_DIR OR NOT SDL2_LIBRARY)
        message(FATAL_ERROR "SDL2 not found — install libsdl2-dev or pass -DSDL2_INCLUDE_DIR/-DSDL2_LIBRARY")
    endif()
    set(SDL2_INCLUDE_DIRS ${SDL2_INCLUDE_DIR})
    set(SDL2_LIBRARIES ${SDL2_LIBRARY})
endif()

add_executable(fgos
    src/main.cpp
    src/cp932.cpp
    src/psf.cpp
    src/fgf.cpp
    src/bmp.cpp
    src/audio.cpp
    src/movie.cpp
    src/ogg.cpp
    src/text.cpp
    src/script.cpp
    src/sav.cpp
)
target_include_directories(fgos PRIVATE src third_party)
if(TARGET PkgConfig::SDL2)
    target_link_libraries(fgos PRIVATE PkgConfig::SDL2 m)
else()
    target_include_directories(fgos PRIVATE ${SDL2_INCLUDE_DIRS})
    target_link_libraries(fgos PRIVATE ${SDL2_LIBRARIES} m)
endif()

# Android notes (задел): SDL2 ships an Android CMake workflow (see SDL's
# docs/README-android.md); fgos is plain C++17 + SDL2 + stdlib only —
# CP932 decoding is table-driven (no iconv), file access is stdio-based,
# so only the usual SDL_main/asset-path glue is needed.
