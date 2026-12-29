# Portions Copyright 2026 The Hollycast Authors

option(HOLLYCAST_TEST_HARNESS "Enable native interactive testing and live telemetry" OFF)
if(HOLLYCAST_TEST_HARNESS)
    if(LIBRETRO OR ANDROID OR APPLE OR WINDOWS_STORE OR ENABLE_CTEST OR BUILD_TESTING OR TEST_AUTOMATION
            OR NOT (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
        message(FATAL_ERROR "The native testing harness requires a standalone Windows/Linux application build")
    endif()
    target_compile_definitions(${PROJECT_NAME} PRIVATE HOLLYCAST_TEST_HARNESS IMGUI_ENABLE_TEST_ENGINE)
    target_sources(${PROJECT_NAME} PRIVATE test_harness.cpp test_harness.h test_harness_protocol.h
            test_harness_ui.cpp test_harness_ui.h test_harness_capture.cpp test_harness_capture.h
            test_harness_telemetry.cpp test_harness_telemetry.h test_harness_watch.h)
endif()

if(NOT LIBRETRO)
    if(ENABLE_CTEST)
        target_compile_definitions(${PROJECT_NAME} PRIVATE HOLLYCAST_DISABLE_STARTUP_UPDATES)
    endif()
    option(HOLLYCAST_REQUIRE_SCREENSCRAPER "Require application access in official standalone builds"
            "$ENV{HOLLYCAST_REQUIRE_SCREENSCRAPER}")
    # Release builds receive application credentials through the build environment.
    # Keep them out of CMakeCache, compiler command lines, and the source tree.
    set(HOLLYCAST_SS_DEV_ID "$ENV{HOLLYCAST_SCREENSCRAPER_DEV_ID}")
    set(HOLLYCAST_SS_DEV_PASSWORD "$ENV{HOLLYCAST_SCREENSCRAPER_DEV_PASSWORD}")
    if(HOLLYCAST_REQUIRE_SCREENSCRAPER
            AND (HOLLYCAST_SS_DEV_ID STREQUAL "" OR HOLLYCAST_SS_DEV_PASSWORD STREQUAL ""))
        message(FATAL_ERROR "Official Hollycast builds require ScreenScraper application credentials for guest access.")
    endif()
    if((HOLLYCAST_SS_DEV_ID STREQUAL "" AND NOT HOLLYCAST_SS_DEV_PASSWORD STREQUAL "")
            OR (NOT HOLLYCAST_SS_DEV_ID STREQUAL "" AND HOLLYCAST_SS_DEV_PASSWORD STREQUAL ""))
        message(FATAL_ERROR "ScreenScraper build provisioning requires both developer environment variables.")
    endif()
    foreach(field HOLLYCAST_SS_DEV_ID HOLLYCAST_SS_DEV_PASSWORD)
        string(REPLACE "\\" "\\\\" ${field} "${${field}}")
        string(REPLACE "\"" "\\\"" ${field} "${${field}}")
        string(REPLACE "\n" "\\n" ${field} "${${field}}")
        string(REPLACE "\r" "\\r" ${field} "${${field}}")
        string(REPLACE "\t" "\\t" ${field} "${${field}}")
    endforeach()
    configure_file(boxart/screenscraper_build_credentials.h.in
            generated/screenscraper_build_credentials.h @ONLY)
    target_include_directories(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    unset(HOLLYCAST_SS_DEV_ID)
    unset(HOLLYCAST_SS_DEV_PASSWORD)

    target_sources(${PROJECT_NAME} PRIVATE
            ../deps/qrcodegen/qrcodegen.cpp
            ../deps/qrcodegen/qrcodegen.hpp
            app_updater.cpp
            app_updater.h
            app_update_catalog.cpp
            app_update_install.cpp
            app_update_cleanup.cpp
            app_update_package.h
            game_scanner.cpp
            game_scanner.h
            imgui_driver.h
            graphics_capture.h
            graphics_compare.cpp
            graphics_compare.h
            graphics_compare_view.cpp
            graphics_compare_view.h
            graphics_controls.h
            graphics_help.h
            graphics_motion.h
            graphics_profile.cpp
            graphics_profile.h
            gui.cpp
            ggpo_lobby.cpp
            ggpo_lobby.h
            library.cpp
            gui.h
            gui_font.cpp
            gui_font.h
            gui_menu.cpp
            gui_menu.h
            gui_achievements.cpp
            dcnet_status.cpp
            dcnet_status.h
            dcnet_probe.cpp
            dcnet_probe.h
            gui_dcnet.cpp
            gui_dcnet.h
            vgamepad.cpp
            vgamepad.h
            gui_chat.h
            gui_cheats.cpp
            gui_debugger.cpp
            gui_debugger.h
            gui_util.cpp
            gui_util.h
            vmu_editor/card.cpp
            vmu_editor/formats.cpp
            vmu_editor/transaction.cpp
            vmu_editor/host_store.cpp
            vmu_editor/manager.cpp
            save_transfer.cpp
            save_transfer_bundle.cpp
            save_transfer_lan.cpp
            save_transfer_storage.cpp
            mainui.cpp
            mainui.h
            performance_overlay.cpp
            performance_overlay.h
            readiness.h
            setup_checklist_lifecycle.h
            setup_checklist_popup.h
            settings.cpp
            settings.h
            settings_about.cpp
            settings_audio.cpp
            settings_controls.cpp
            settings_general.cpp
            custom_theme.cpp
            custom_theme.h
            settings_network.cpp
            settings_video.cpp
            settings_about_tab.cpp
            settings_video_tab.cpp
            settings_shader_tab.cpp
            settings_osd_tab.cpp
            settings_audio_tab.cpp
            settings_controls_tab.cpp
            settings_network_tab.cpp
            settings_new.cpp
            settings_chd.cpp
            settings_new_internal.h
            settings_new.h
            video_preset.cpp
            video_preset.h
            theme.h
            theme.cpp
            theme_parser.cpp
            theme_repository.h
            theme_repository.cpp
            theme_browser.h
            theme_browser.cpp
            theme_library.h
            theme_library.cpp
            theme_artwork.h
            theme_artwork.cpp
            boxart/arcade_scraper.h
            boxart/boxart.cpp
            boxart/boxart.h
            boxart/artwork_adapter.cpp
            boxart/artwork_adapter.h
            boxart/gamesdb.cpp
            boxart/gamesdb.h
            boxart/screenscraper.cpp
            boxart/screenscraper.h
            boxart/launchbox.cpp
            boxart/launchbox.h
            boxart/pvrparser.h
            boxart/scraper.cpp
            boxart/scraper.h
            boxart/vmu_icon.cpp
            boxart/vmu_icon.h)

    if(USE_DISCORD)
        target_sources(${PROJECT_NAME} PRIVATE discord.cpp)
    endif()
endif()

if(HOLLYCAST_HAVE_SAVE_INTERNET AND ANDROID)
    # Use the same per-ABI static libraries as the Remote Play build.
    set(OPENSSL_ROOT_DIR "${HOLLYCAST_ANDROID_WEBRTC_OPENSSL}")
    if(EXISTS "${OPENSSL_ROOT_DIR}/${ANDROID_ABI}/include/openssl/ssl.h")
        set(OPENSSL_ROOT_DIR "${OPENSSL_ROOT_DIR}/${ANDROID_ABI}")
    endif()
    if(NOT HOLLYCAST_ANDROID_WEBRTC_OPENSSL OR NOT EXISTS "${OPENSSL_ROOT_DIR}/include/openssl/ssl.h")
        message(FATAL_ERROR "Save transfers require OpenSSL for ${ANDROID_ABI}. Run prepare-remote-play.sh and pass -PremotePlayAndroidOpenSslDir=<output>/openssl.")
    endif()
    set(OPENSSL_USE_STATIC_LIBS TRUE)
    set(OPENSSL_INCLUDE_DIR "${OPENSSL_ROOT_DIR}/include")
    set(OPENSSL_SSL_LIBRARY "${OPENSSL_ROOT_DIR}/lib/libssl.a")
    set(OPENSSL_CRYPTO_LIBRARY "${OPENSSL_ROOT_DIR}/lib/libcrypto.a")
    find_package(OpenSSL 3 REQUIRED)
endif()
if(HOLLYCAST_HAVE_REMOTE_PLAY)
    target_sources(${PROJECT_NAME} PRIVATE
            remoteplay/remote_play.cpp
            remoteplay/remote_play.h
            remoteplay/remote_play_page.h
            remoteplay/remote_play_protocol.h
            remoteplay/cloudflare_tunnel.cpp
            remoteplay/cloudflare_tunnel.h
            remoteplay/webrtc_peer.cpp
            remoteplay/webrtc_peer.h
            remoteplay/audio_stream.cpp
            remoteplay/audio_stream.h
            remoteplay/h264_encoder.h)
    # WebRTC Remote Play: libdatachannel + a platform H.264 encoder.
    # Android uses MediaCodec, macOS uses VideoToolbox and Windows uses Media Foundation.
    option(HOLLYCAST_REMOTEPLAY_WEBRTC "Enable WebRTC for Remote Play" ON)
    option(HOLLYCAST_REMOTEPLAY_WINDOWS_WEBRTC "Enable the Windows Remote Play encoder and its OpenSSL dependency" OFF)
    if(HOLLYCAST_REMOTEPLAY_WEBRTC AND (MINGW OR (APPLE AND NOT IOS)
            OR (WIN32 AND NOT WINDOWS_STORE AND MSVC AND HOLLYCAST_REMOTEPLAY_WINDOWS_WEBRTC)
            OR (ANDROID AND HOLLYCAST_ANDROID_WEBRTC_OPENSSL))
            AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../core/deps/libdatachannel/CMakeLists.txt")
        if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../core/deps/opus/CMakeLists.txt")
            message(FATAL_ERROR "Remote Play audio requires Opus. Run git submodule update --init core/deps/opus")
        endif()
        function(add_remoteplay_opus)
            set(BUILD_TESTING OFF)
            set(BUILD_SHARED_LIBS OFF)
            set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
            set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
            add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../core/deps/opus"
                    "${CMAKE_CURRENT_BINARY_DIR}/opus" EXCLUDE_FROM_ALL)
        endfunction()
        add_remoteplay_opus()
        target_sources(${PROJECT_NAME} PRIVATE remoteplay/opus_encoder.cpp)
        if(ANDROID)
            target_sources(${PROJECT_NAME} PRIVATE remoteplay/h264_encoder_android.cpp)
            target_link_libraries(${PROJECT_NAME} PRIVATE mediandk EGL)
            # Chrome may fragment the DTLS ClientHello. The Mbed TLS 3.6
            # server rejects those fragments before it can negotiate SRTP.
            set(USE_MBEDTLS OFF)
            set(ENABLE_OPENSSL ON)
            set(LIBSRTP_TEST_APPS OFF)
        elseif(MINGW AND NOT HOLLYCAST_REMOTEPLAY_WINDOWS_WEBRTC)
            # MinGW supports direct controller data channels without a media encoder.
            target_sources(${PROJECT_NAME} PRIVATE remoteplay/h264_encoder_stub.cpp)
            set(OPENSSL_USE_STATIC_LIBS TRUE)
        elseif(APPLE)
            target_sources(${PROJECT_NAME} PRIVATE remoteplay/h264_encoder_vt.mm)
            target_link_libraries(${PROJECT_NAME} PRIVATE
                    "-framework VideoToolbox" "-framework CoreMedia" "-framework CoreVideo")
        else()
            target_sources(${PROJECT_NAME} PRIVATE remoteplay/h264_encoder_mf.cpp)
            target_link_libraries(${PROJECT_NAME} PRIVATE mfplat mfuuid ole32 strmiids)
            if(MINGW AND OPENSSL_USE_STATIC_LIBS)
                # MSYS2's static libcrypto also imports BCrypt and GDI on Windows.
                find_package(OpenSSL REQUIRED)
                set_property(TARGET OpenSSL::Crypto APPEND PROPERTY INTERFACE_LINK_LIBRARIES bcrypt gdi32)
            endif()
        endif()
        # Hollycast already vendors libjuice: reuse it instead of letting
        # libdatachannel create a second "juice" target.
        if(TARGET juice-static AND NOT TARGET LibJuice::LibJuice)
            add_library(LibJuice::LibJuice ALIAS juice-static)
        endif()
        set(USE_SYSTEM_JUICE ON CACHE BOOL "" FORCE)
        set(NO_WEBSOCKET ON CACHE BOOL "" FORCE)
        set(NO_EXAMPLES ON CACHE BOOL "" FORCE)
        set(NO_TESTS ON CACHE BOOL "" FORCE)
        if(NOT OPENSSL_ROOT_DIR AND EXISTS "/opt/homebrew/opt/openssl@3")
            set(OPENSSL_ROOT_DIR "/opt/homebrew/opt/openssl@3")
        elseif(NOT OPENSSL_ROOT_DIR AND EXISTS "/usr/local/opt/openssl@3")
            set(OPENSSL_ROOT_DIR "/usr/local/opt/openssl@3")
        endif()
        # The top-level HTTP configuration also has ENABLE_OPENSSL and
        # defaults it to OFF on Apple. libdatachannel's bundled libSRTP
        # needs its crypto backend enabled to support the GCM profiles it
        # advertises during DTLS negotiation. Keep this override local to
        # this directory, without changing Hollycast's HTTP backend.
        if(NOT USE_SYSTEM_SRTP)
            if(USE_MBEDTLS)
                set(ENABLE_MBEDTLS ON)
            elseif(NOT USE_GNUTLS)
                set(ENABLE_OPENSSL ON)
            endif()
        endif()
        if(APPLE OR MINGW)
            # Keep warnings visible for the pinned libSRTP, whose diagnostics
            # also trigger MinGW printf format warnings.
            set(ENABLE_WARNINGS_AS_ERRORS OFF)
        endif()
        add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../core/deps/libdatachannel"
                "${CMAKE_CURRENT_BINARY_DIR}/libdatachannel" EXCLUDE_FROM_ALL)
        # The private room uses the same WebRTC transport without any media tracks.
        if(NOT TARGET OpenSSL::Crypto)
            find_package(OpenSSL REQUIRED)
        endif()
        target_sources(${PROJECT_NAME} PRIVATE
                ../network/ggpo_invite.cpp
                ../network/ggpo_invite.h
                ../network/ggpo_room.cpp
                ../network/ggpo_room.h)
        target_link_libraries(${PROJECT_NAME} PRIVATE datachannel-static opus OpenSSL::Crypto)
        target_compile_definitions(${PROJECT_NAME} PRIVATE HOLLYCAST_HAVE_WEBRTC=1)
        set(HOLLYCAST_PLAY_SERVER "" CACHE STRING "Public HTTPS origin for private rooms and Remote Play links")
        if(HOLLYCAST_PLAY_SERVER)
            if(NOT HOLLYCAST_PLAY_SERVER MATCHES "^https://[A-Za-z0-9.-]+(:[0-9]+)?$")
                message(FATAL_ERROR "HOLLYCAST_PLAY_SERVER must be an HTTPS origin without a path")
            endif()
            target_compile_definitions(${PROJECT_NAME} PRIVATE HOLLYCAST_PLAY_SERVER="${HOLLYCAST_PLAY_SERVER}")
        endif()
    elseif(WIN32 AND (MSVC OR MINGW) AND HOLLYCAST_REMOTEPLAY_WEBRTC AND HOLLYCAST_REMOTEPLAY_WINDOWS_WEBRTC)
        message(FATAL_ERROR "Windows WebRTC requested but libdatachannel is missing. Run git submodule update --init --recursive core/deps/libdatachannel")
    else()
        target_sources(${PROJECT_NAME} PRIVATE remoteplay/h264_encoder_stub.cpp)
    endif()

endif()

if(HOLLYCAST_HAVE_SAVE_INTERNET)
    if(NOT TARGET OpenSSL::SSL)
        find_package(OpenSSL 1.1.1 REQUIRED)
    endif()
    target_sources(${PROJECT_NAME} PRIVATE save_transfer_internet.cpp save_relay_socket.cpp)
    target_link_libraries(${PROJECT_NAME} PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    if(WIN32)
        target_link_libraries(${PROJECT_NAME} PRIVATE crypt32)
    elseif(APPLE)
        target_link_libraries(${PROJECT_NAME} PRIVATE "-framework Security" "-framework CoreFoundation")
    endif()
    set(HOLLYCAST_SAVE_RELAY_HOST "hollycast-save-relay.tnt-studios-607.workers.dev" CACHE STRING "Hollycast save relay hostname")
    # Hollycast is created in the parent directory, which owns source properties.
    set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/save_transfer.cpp TARGET_DIRECTORY ${PROJECT_NAME}
            APPEND PROPERTY COMPILE_DEFINITIONS HOLLYCAST_HAVE_SAVE_INTERNET)
    set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/save_relay_socket.cpp TARGET_DIRECTORY ${PROJECT_NAME}
            APPEND PROPERTY COMPILE_DEFINITIONS HOLLYCAST_SAVE_RELAY_HOST="${HOLLYCAST_SAVE_RELAY_HOST}")
endif()
