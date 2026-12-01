# Portions Copyright 2026 The Hollycast Authors
target_sources(${PROJECT_NAME} PRIVATE
        aica.cpp
        aica.h
        aica_if.cpp
        aica_if.h
        aica_mem.cpp
        aica_mem.h
        board_state.cpp
        board_state.h
        dsp.cpp
        dsp.h
        dsp_interp.cpp
        sgc_if.cpp
        sgc_if.h)

if(NOT HOLLYCAST_JITLESS)
    target_sources(${PROJECT_NAME} PRIVATE
        dsp_arm32.cpp
        dsp_arm64.cpp
        dsp_x64.cpp
        dsp_x86.cpp)
endif()
