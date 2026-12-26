# mvc2_extract: the PS Vita port's disc unpacking on a computer (Linux, macOS, Windows with MinGW / MSYS2)
#   cmake -S ports/tools/extract -B build-extract -DCMAKE_BUILD_TYPE=Release && cmake --build build-extract
# Windows from Linux (mingw-w64-gcc): add -DCMAKE_TOOLCHAIN_FILE=ports/tools/extract/mingw64.cmake
cmake_minimum_required(VERSION 3.16)
project(mvc2_extract C)
set(CMAKE_C_STANDARD 11)
add_compile_definitions(_FILE_OFFSET_BITS=64)

set(PORT ${CMAKE_CURRENT_SOURCE_DIR}/../../port)
set(CHDR ${PORT}/ext/libchdr)
file(GLOB CHDR_SOURCES ${CHDR}/src/*.c)
add_library(extract_chdr STATIC ${CHDR_SOURCES} ${CHDR}/deps/lzma-26.02/src/LzmaDec.c ${CHDR}/deps/miniz-3.1.2/miniz.c
            ${CHDR}/deps/zstd-1.5.7/zstddeclib.c)
target_include_directories(extract_chdr PUBLIC ${CHDR}/include ${CHDR}/deps/lzma-26.02/include ${CHDR}/deps/miniz-3.1.2
                           ${CHDR}/deps/zstd-1.5.7)
target_compile_definitions(extract_chdr PRIVATE MINIZ_NO_ARCHIVE_APIS MINIZ_NO_DEFLATE_APIS MINIZ_NO_STDIO MINIZ_NO_TIME
                           WANT_RAW_DATA_SECTOR=1 WANT_SUBCODE=1 VERIFY_BLOCK_CRC=1 LOWRAM_TARGET=0)
if(NOT MSVC)
    target_compile_options(extract_chdr PRIVATE -O2 -w)
endif()

add_executable(mvc2_extract mvc2_extract.c ${PORT}/dc/dc_image.c)
target_include_directories(mvc2_extract PRIVATE ${PORT}/include)
target_link_libraries(mvc2_extract PRIVATE extract_chdr)
# Windows: static, one file with nothing beside it. Linux: dynamic (glibc 2.34 or later): a static glibc carries
# the building system's lowest kernel and refuses older ones
if(MINGW)
    target_link_options(mvc2_extract PRIVATE -static)
endif()
if(NOT MSVC)
    target_link_options(mvc2_extract PRIVATE -s)
endif()
