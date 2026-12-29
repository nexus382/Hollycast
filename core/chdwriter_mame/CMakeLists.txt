#
#	Portions Copyright 2026 The Hollycast Authors
#
#	This file is part of Hollycast.
#
#     Hollycast is free software: you can redistribute it and/or modify
#     it under the terms of the GNU General Public License as published by
#     the Free Software Foundation, either version 2 of the License, or
#     (at your option) any later version.
#
#     Hollycast is distributed in the hope that it will be useful,
#     but WITHOUT ANY WARRANTY; without even the implied warranty of
#     MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
#     GNU General Public License for more details.
#
#     You should have received a copy of the GNU General Public License
#     along with Hollycast.  If not, see <https://www.gnu.org/licenses/>.
#

# Apply HollyCast's writer fixes only in the build directory. Never modify a
# shared submodule checkout (Android can configure several ABIs concurrently).
find_package(Git REQUIRED)
set(writer_dir "${CMAKE_CURRENT_BINARY_DIR}/writer")
file(GLOB writer_files RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/upstream"
	"upstream/src/lib/util/*" "upstream/src/osd/modules/file/stdfile.cpp")
foreach(path IN LISTS writer_files)
	if(NOT IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/upstream/${path}")
		configure_file("upstream/${path}" "${writer_dir}/${path}" @ONLY NEWLINE_STYLE LF)
	endif()
endforeach()
configure_file(writer.patch writer.patch @ONLY NEWLINE_STYLE LF)
set(writer_patches "${CMAKE_CURRENT_BINARY_DIR}/writer.patch")
set(writer_osdcore upstream/src/osd/osdcore.cpp)
if(WINDOWS_STORE)
	# C++/CX rejects throw nullptr and Store apps lack CommandLineToArgvW.
	# Use the writer's error conditions and the caller's UTF-8 arguments.
	set(writer_osdcore "${writer_dir}/src/osd/osdcore.cpp")
	configure_file(upstream/src/osd/osdcore.cpp "${writer_osdcore}" @ONLY NEWLINE_STYLE LF)
	configure_file(writer-uwp.patch writer-uwp.patch @ONLY NEWLINE_STYLE LF)
	list(APPEND writer_patches "${CMAKE_CURRENT_BINARY_DIR}/writer-uwp.patch")
endif()
# Explicit paths keep Git from discovering an unrelated enclosing worktree.
execute_process(COMMAND "${GIT_EXECUTABLE}" "--git-dir=${CMAKE_CURRENT_SOURCE_DIR}/upstream/.git" --work-tree=.
		-c core.autocrlf=false apply --unidiff-zero ${writer_patches}
	WORKING_DIRECTORY "${writer_dir}" RESULT_VARIABLE patch_result)
if(NOT patch_result EQUAL 0)
	message(FATAL_ERROR "Cannot apply the HollyCast CHD writer patch to the pinned sources")
endif()

set(HOLLYCAST_CHDWRITER_SOURCES
	chdwriter_bridge.cpp
	osd_work_queue_stub.cpp
	${writer_dir}/src/lib/util/cdrom.cpp
	${writer_dir}/src/lib/util/chd.cpp
	${writer_dir}/src/lib/util/chdcodec.cpp
	${writer_dir}/src/lib/util/corealloc.cpp
	${writer_dir}/src/lib/util/corefile.cpp
	${writer_dir}/src/lib/util/flac.cpp
	${writer_dir}/src/lib/util/corestr.cpp
	${writer_dir}/src/lib/util/hashing.cpp
	${writer_dir}/src/lib/util/huffman.cpp
	${writer_dir}/src/lib/util/ioprocs.cpp
	${writer_dir}/src/lib/util/md5.cpp
	${writer_dir}/src/lib/util/path.cpp
	${writer_dir}/src/lib/util/strformat.cpp
	${writer_dir}/src/lib/util/unicode.cpp
	${writer_dir}/src/lib/util/vecstream.cpp
	${writer_osdcore}
	${writer_dir}/src/osd/modules/file/stdfile.cpp
	upstream/src/osd/strconv.cpp
	upstream/3rdparty/utf8proc/utf8proc.c
)

if(NOT TARGET FLAC::FLAC)
	set(BUILD_CXXLIBS OFF)
	set(BUILD_PROGRAMS OFF)
	set(BUILD_EXAMPLES OFF)
	set(BUILD_TESTING OFF)
	set(BUILD_DOCS OFF)
	set(WITH_OGG OFF)
	set(WITH_ASM OFF)
	set(WITH_AVX OFF)
	set(WITH_FORTIFY_SOURCE OFF)
	set(WITH_STACK_PROTECTOR OFF)
	set(INSTALL_MANPAGES OFF)
	set(INSTALL_PKGCONFIG_MODULES OFF)
	set(INSTALL_CMAKE_CONFIG_MODULE OFF)
	set(ENABLE_MULTITHREADING OFF)
	add_subdirectory(${CMAKE_SOURCE_DIR}/core/deps/flac ${CMAKE_BINARY_DIR}/core/deps/flac EXCLUDE_FROM_ALL)
	if(WIN32)
		# Static libcdio also exports fopen_utf8. Keep FLAC's copy private to FLAC.
		target_compile_definitions(FLAC PRIVATE fopen_utf8=hollycast_flac_fopen_utf8)
	elseif(ANDROID AND CMAKE_SIZEOF_VOID_P EQUAL 4 AND NOT HAVE_FSEEKO)
		# Before API 24, FLAC maps fseeko/ftello to fseek/ftell. Match their
		# 32-bit offsets so the NDK's weak declarations don't conflict. The
		# CHD writer uses stream callbacks and keeps its own 64-bit offsets.
		target_compile_definitions(FLAC PRIVATE _FILE_OFFSET_BITS=32)
	endif()
endif()

target_sources(${PROJECT_NAME} PRIVATE ${HOLLYCAST_CHDWRITER_SOURCES})
target_link_libraries(${PROJECT_NAME} PRIVATE FLAC::FLAC)

if(NOT TARGET libzstd_static)
	# A system libchdr need not expose its private codec libraries.
	pkg_check_modules(CHD_ZSTD REQUIRED IMPORTED_TARGET libzstd)
	target_link_libraries(${PROJECT_NAME} PRIVATE PkgConfig::CHD_ZSTD)
endif()

# Keep MAME's private headers and macros out of unrelated emulator sources.
set(writer_sources ${HOLLYCAST_CHDWRITER_SOURCES} ${CMAKE_SOURCE_DIR}/core/chdconvert/chdconvert.cpp)
set_property(SOURCE ${writer_sources} DIRECTORY ${PROJECT_SOURCE_DIR} APPEND PROPERTY COMPILE_DEFINITIONS
	CRLF=2
	UTF8PROC_STATIC=1
	HOLLYCAST_CHD_NO_AVHUFF=1
)

# MAME's hash code needs the target byte order to emit standard CHD digests.
if(CMAKE_CXX_BYTE_ORDER STREQUAL "LITTLE_ENDIAN")
	set_property(SOURCE ${writer_sources} DIRECTORY ${PROJECT_SOURCE_DIR} APPEND PROPERTY COMPILE_DEFINITIONS LSB_FIRST)
endif()

set_property(SOURCE ${writer_sources} DIRECTORY ${PROJECT_SOURCE_DIR} APPEND PROPERTY INCLUDE_DIRECTORIES
	${CMAKE_CURRENT_SOURCE_DIR}
	${writer_dir}/src/lib
	${writer_dir}/src/lib/util
	${CMAKE_CURRENT_SOURCE_DIR}/upstream/src/osd
	${CMAKE_CURRENT_SOURCE_DIR}/upstream/src/osd/modules/file
	${CMAKE_CURRENT_SOURCE_DIR}/upstream/3rdparty/utf8proc
	# Use the headers for the LZMA objects compiled directly into Hollycast.
	${CMAKE_SOURCE_DIR}/core/deps/lzma
	${CMAKE_SOURCE_DIR}/core/deps/libchdr/deps/zstd-1.5.6/lib
)
