# mvc2_bgm: stage songs (bgm.adx) for the PS Vita port's added stages, on a computer (Linux, macOS, Windows)
#   cmake -S ports/tools/bgm -B build-bgm -DCMAKE_BUILD_TYPE=Release && cmake --build build-bgm
# Windows from Linux (mingw-w64-gcc): add -DCMAKE_TOOLCHAIN_FILE=ports/tools/extract/mingw64.cmake
cmake_minimum_required(VERSION 3.16)
project(mvc2_bgm C)
set(CMAKE_C_STANDARD 11)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

set(PORT ${CMAKE_CURRENT_SOURCE_DIR}/../../port)
set(VORBIS ${PORT}/ext/vorbis)

# libogg and libvorbis's decoder (the port's own copy), with vorbisfile
set(VORBIS_SOURCES bitwise.c framing.c block.c codebook.c envelope.c floor0.c floor1.c info.c lookup.c lpc.c lsp.c
    mapping0.c mdct.c psy.c registry.c res0.c sharedbook.c smallft.c synthesis.c window.c bitrate.c analysis.c
    vorbisfile.c)
list(TRANSFORM VORBIS_SOURCES PREPEND ${VORBIS}/src/)
add_library(bgm_vorbis STATIC ${VORBIS_SOURCES})
target_include_directories(bgm_vorbis PUBLIC ${VORBIS}/include PRIVATE ${VORBIS}/src)
if(NOT MSVC)
    target_compile_options(bgm_vorbis PRIVATE -O2 -w)
endif()

add_executable(mvc2_bgm mvc2_bgm.c)
# dr_mp3 and dr_wav beside this file; dr_flac is libchdr's copy
target_include_directories(mvc2_bgm PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/dr_libs ${PORT}/ext/libchdr/include)
target_link_libraries(mvc2_bgm PRIVATE bgm_vorbis)
if(NOT MSVC)
    target_compile_options(mvc2_bgm PRIVATE -O3 -Wall)
    target_link_libraries(mvc2_bgm PRIVATE m)
endif()
# Windows: Media Foundation for M4A/AAC/WMA; static, one file with nothing beside it
if(WIN32)
    target_link_libraries(mvc2_bgm PRIVATE mfuuid ole32 shell32)
    if(MINGW)
        target_link_options(mvc2_bgm PRIVATE -static)
    endif()
endif()
if(NOT MSVC)
    target_link_options(mvc2_bgm PRIVATE -s)
endif()
