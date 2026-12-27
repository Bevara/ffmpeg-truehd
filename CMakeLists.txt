cmake_minimum_required(VERSION 3.7)
project(Filters)

include(filters.cmake)

add_definitions(-fpic)

SET(FF_SRC_TRUEHD
        ${CMAKE_CURRENT_SOURCE_DIR}/dec_truehd.c
        ${CMAKE_CURRENT_SOURCE_DIR}/truehd_stubs.c
)

SET(FF_LIB_TRUEHD
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libavcodec.a
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libavutil.a
)

SET(FF_INCLUDE_TRUEHD
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

# these define functions of the C library: the compiler must not turn them into calls to themselves
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/truehd_stubs.c PROPERTIES COMPILE_FLAGS "-fno-builtin")

add_filter(ffmpeg-truehd
        "${FF_SRC_TRUEHD}"
        "${FF_LIB_TRUEHD}"
        []
        GPAC_HAS_FFMPEG
        "${FF_INCLUDE_TRUEHD}"
        ""
        "1")
