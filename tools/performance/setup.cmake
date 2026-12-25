# Copyright 2026 The Hollycast Authors
# SPDX-License-Identifier: GPL-2.0-or-later
if(NOT PROJECT_IS_TOP_LEVEL)
    return()
endif()
if(APPLE)
    enable_language(OBJC OBJCXX)
    execute_process(COMMAND xcrun --sdk macosx --show-sdk-path
        OUTPUT_VARIABLE sdk OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    set(ZLIB_LIBRARY "${sdk}/usr/lib/libz.tbd" CACHE FILEPATH "SDK zlib for Ninja" FORCE)
endif()

function(hollycast_workloads)
    if(NOT BUILD_TESTING OR NOT TARGET Hollycast)
        message(FATAL_ERROR "Use a native Hollycast build with ENABLE_CTEST=ON and BUILD_TESTING=ON")
    endif()
    target_sources(Hollycast PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/NativeWorkloads.cpp")
endfunction()

cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL hollycast_workloads)
