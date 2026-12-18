cmake_minimum_required(VERSION 3.16)
project(xplay VERSION 0.1.0 LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 99)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# ---------------------------------------------------------------------------
# Vendored dependencies (source copies, no system libraries)
# ---------------------------------------------------------------------------

add_library(xplay_miniaudio STATIC src/miniaudio_impl.c)
target_include_directories(xplay_miniaudio PUBLIC third_party/miniaudio)
if(UNIX AND NOT APPLE)
  target_link_libraries(xplay_miniaudio PUBLIC ${CMAKE_DL_LIBS} pthread m)
elseif(APPLE)
  target_link_libraries(xplay_miniaudio PUBLIC
    "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox")
elseif(WIN32)
  target_link_libraries(xplay_miniaudio PUBLIC ole32)
endif()

add_library(ogg STATIC
  third_party/ogg/src/bitwise.c
  third_party/ogg/src/framing.c)
target_include_directories(ogg PUBLIC third_party/ogg/include)

set(XPLAY_VORBIS_SOURCES
  third_party/vorbis/lib/mdct.c
  third_party/vorbis/lib/smallft.c
  third_party/vorbis/lib/block.c
  third_party/vorbis/lib/envelope.c
  third_party/vorbis/lib/window.c
  third_party/vorbis/lib/lsp.c
  third_party/vorbis/lib/lpc.c
  third_party/vorbis/lib/analysis.c
  third_party/vorbis/lib/synthesis.c
  third_party/vorbis/lib/psy.c
  third_party/vorbis/lib/info.c
  third_party/vorbis/lib/floor1.c
  third_party/vorbis/lib/floor0.c
  third_party/vorbis/lib/res0.c
  third_party/vorbis/lib/mapping0.c
  third_party/vorbis/lib/registry.c
  third_party/vorbis/lib/codebook.c
  third_party/vorbis/lib/sharedbook.c
  third_party/vorbis/lib/lookup.c
  third_party/vorbis/lib/bitrate.c)
add_library(vorbis STATIC ${XPLAY_VORBIS_SOURCES})
target_include_directories(vorbis
  PUBLIC third_party/vorbis/include
  PRIVATE third_party/vorbis/lib)
target_link_libraries(vorbis PUBLIC ogg)
if(MSVC)
  target_compile_definitions(vorbis PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/opus EXCLUDE_FROM_ALL)

# ---------------------------------------------------------------------------
# xplay
# ---------------------------------------------------------------------------

find_package(Threads REQUIRED)

add_library(xplay_core STATIC
  src/decoder.cpp
  src/decode_miniaudio.cpp
  src/demux_ogg.cpp
  src/demux_matroska.cpp
  src/demux_mp4.cpp
  src/metadata.cpp
  src/playlist.cpp
  src/favorites.cpp
  src/probe.cpp
  src/state.cpp)
target_include_directories(xplay_core PUBLIC src)
target_link_libraries(xplay_core PUBLIC
  xplay_miniaudio ogg vorbis opus)
if(UNIX AND NOT APPLE)
  target_link_libraries(xplay_core PUBLIC m)
endif()

add_executable(xplay
  src/main.cpp
  src/app.cpp
  src/audio_out.cpp
  src/player.cpp
  src/tui.cpp)
target_link_libraries(xplay PRIVATE xplay_core Threads::Threads)
if(MINGW)
  target_link_options(xplay PRIVATE -static)
endif()
target_compile_options(xplay PRIVATE
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra>)
target_compile_options(xplay_core PRIVATE
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra>)

install(TARGETS xplay RUNTIME DESTINATION bin)
install(FILES man/xplay.1 DESTINATION share/man/man1)

enable_testing()
add_subdirectory(tests)
