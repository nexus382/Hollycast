# Portions Copyright 2026 The Hollycast Authors

target_sources(${PROJECT_NAME} PRIVATE stubs.c nswitch.h ucontext.h)
if(NINTENDO_SWITCH2 AND LIBRETRO)
	target_sources(${PROJECT_NAME} PRIVATE ../switch2/libounce_vmem.cpp)
else()
	target_sources(${PROJECT_NAME} PRIVATE libnx_vmem.cpp context_switch.S)
endif()
if(NOT LIBRETRO)
	target_sources(${PROJECT_NAME} PRIVATE
		i18n.cpp
		keyboard.cpp
		switch_gamepad.h
		switch_main.cpp)
endif()