target_sources(${PROJECT_NAME} PRIVATE
        arm7.cpp
        arm7.h
        arm_mem.cpp
        arm_mem.h
        arm-new.h)

if(NOT HOLLYCAST_JITLESS)
    target_sources(${PROJECT_NAME} PRIVATE
        arm7_rec_arm32.cpp
        arm7_rec_arm64.cpp
        arm7_rec_x64.cpp
        arm7_rec.cpp
        arm7_rec.h)
endif()
