if(NOT HOLLYCAST_JITLESS)
    target_sources(${PROJECT_NAME} PRIVATE
        dyna/blockmanager.cpp
        dyna/blockmanager.h
        dyna/decoder.cpp
        dyna/decoder.h
        dyna/decoder_opcodes.h
        dyna/driver.cpp
        dyna/ngen.h
        dyna/shil_canonical.h
        dyna/shil.cpp
        dyna/shil.h
        dyna/ssa.cpp
        dyna/ssa.h
        dyna/ssa_regalloc.h)
endif()

# Clang's labels-as-values are used only for explicitly JITless builds.
# Keep this scoped unity unit separate from the other targets and compilers.
if(HOLLYCAST_JITLESS AND CMAKE_CXX_COMPILER_ID MATCHES "^(AppleClang|Clang)$"
        AND NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    set_property(SOURCE "${PROJECT_SOURCE_DIR}/tests/src/Sh4InterpreterTest.cpp"
        TARGET_DIRECTORY ${PROJECT_NAME} APPEND PROPERTY
        COMPILE_DEFINITIONS HOLLYCAST_SH4_MAPPED_AVAILABLE)
    target_sources(${PROJECT_NAME} PRIVATE
        interpr/sh4_mapped_unity.cpp
        interpr/sh4_mapped.h
        interpr/sh4_mapped_registry.h
        interpr/sh4_mapped_forms.inc)
    set_source_files_properties(interpr/sh4_mapped_unity.cpp TARGET_DIRECTORY ${PROJECT_NAME}
        PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON)
else()
    target_sources(${PROJECT_NAME} PRIVATE
        interpr/sh4_fpu.cpp
        interpr/sh4_interpreter.cpp
        interpr/sh4_opcodes.cpp)
endif()

target_sources(${PROJECT_NAME} PRIVATE
        fsca-table.h
        interpr/sh4_opcodes.h
        modules/bsc.cpp
        modules/ccn.cpp
        modules/ccn.h
        modules/cpg.cpp
        modules/dmac.cpp
        modules/dmac.h
        modules/fastmmu.cpp
        modules/intc.cpp
        modules/mmu.cpp
        modules/mmu.h
        modules/modules.h
        modules/rtc.cpp
        modules/serial.cpp
        modules/tmu.cpp
        modules/ubc.cpp
        modules/wince.h
        sh4_cache.h
        sh4_cycles.cpp
        sh4_cycles.h
        sh4_core.h
        sh4_core_regs.cpp
        sh4_if.h
        sh4_interpreter.h
        sh4_interrupts.cpp
        sh4_interrupts.h
        sh4_mem.cpp
        sh4_mem.h
        sh4_mmr.cpp
        sh4_mmr.h
        sh4_opcode_list.cpp
        sh4_opcode_list.h
        sh4_rom.cpp
        sh4_rom.h
        sh4_sched.cpp
        sh4_sched.h
        storeq.cpp)
