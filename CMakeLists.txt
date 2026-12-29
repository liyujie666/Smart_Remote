cmake_minimum_required(VERSION 3.22...3.24)
project(SmartRemote VERSION 1.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
option(RELAY_ONLY "Build the headless relay without the Windows client" OFF)
set(SR_PRODUCT "" CACHE STRING "Product: desktop (default), hub, core or viewer")
set_property(CACHE SR_PRODUCT PROPERTY STRINGS "" desktop hub core viewer)
if(SR_PRODUCT STREQUAL "")
    if(RELAY_ONLY)
        set(SR_PRODUCT hub)
    else()
        set(SR_PRODUCT desktop)
    endif()
elseif(RELAY_ONLY AND NOT SR_PRODUCT STREQUAL "hub")
    message(FATAL_ERROR "RELAY_ONLY=ON conflicts with SR_PRODUCT=${SR_PRODUCT}")
elseif(NOT SR_PRODUCT MATCHES "^(desktop|hub|core|viewer)$")
    message(FATAL_ERROR "Unsupported SR_PRODUCT=${SR_PRODUCT}. Choose desktop, hub, core or viewer.")
endif()

if(MSVC)
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/utf-8;/W4>")
else()
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic>")
endif()

# Configure the portable targets before Qt setup and Windows definitions.
if(NOT SR_PRODUCT STREQUAL "hub")
    include(CTest)
    add_subdirectory(sdk/wire)
    add_subdirectory(sdk/session)
    if(SR_PRODUCT STREQUAL "viewer")
        if(ANDROID)
            if(NOT SR_OPENSSL_DIR)
                message(FATAL_ERROR "Set SR_OPENSSL_DIR to the output of apps/android/build-openssl.sh")
            endif()
            foreach(lib IN ITEMS SSL Crypto)
                string(TOLOWER "${lib}" name)
                add_library(OpenSSL::${lib} STATIC IMPORTED)
                set_target_properties(OpenSSL::${lib} PROPERTIES
                    IMPORTED_LOCATION "${SR_OPENSSL_DIR}/${ANDROID_ABI}/lib/lib${name}.a"
                    INTERFACE_INCLUDE_DIRECTORIES "${SR_OPENSSL_DIR}/${ANDROID_ABI}/include")
            endforeach()
        else()
            find_package(OpenSSL 3 REQUIRED COMPONENTS SSL Crypto)
        endif()
        add_subdirectory(transport/lan)
    else()
        add_subdirectory(sdk/host)
    endif()
    add_subdirectory(sdk/viewer)
    if(BUILD_TESTING)
        add_subdirectory(tests/core)
    endif()
    if(SR_PRODUCT STREQUAL "viewer")
        if(ANDROID)
            add_subdirectory(bindings/android)
        elseif(BUILD_TESTING)
            add_executable(sr_viewer_probe tests/viewer/viewer_probe.cpp)
            target_link_libraries(sr_viewer_probe PRIVATE sr_viewer)
            add_executable(lan_viewer_tests tests/viewer/lan_viewer_tests.cpp)
            target_link_libraries(lan_viewer_tests PRIVATE sr_viewer)
            add_test(NAME lan_viewer_tests COMMAND lan_viewer_tests)
        endif()
        return()
    endif()
    if(SR_PRODUCT STREQUAL "core")
        return()
    endif()
endif()

find_package(Qt6 6.6 REQUIRED COMPONENTS Core Network Sql)
find_package(OpenSSL 3 REQUIRED COMPONENTS Crypto)
qt_standard_project_setup()
if(WIN32)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _WIN32_WINNT=0x0A00)
endif()

add_library(remote_route STATIC src/relayprotocol.cpp src/relayprotocol.h src/punch.cpp src/punch.h)
target_include_directories(remote_route PUBLIC src)
target_link_libraries(remote_route PUBLIC Qt6::Network)
add_library(remote_relay STATIC src/relayserver.cpp src/relayserver.h src/hubstore.cpp src/hubstore.h
    src/directory.cpp src/directory.h src/identity.cpp src/identity.h)
target_link_libraries(remote_relay PUBLIC remote_route PRIVATE OpenSSL::Crypto Qt6::Sql)
add_executable(SmartRemoteRelay src/relaymain.cpp)
target_compile_definitions(SmartRemoteRelay PRIVATE SMART_REMOTE_VERSION="${PROJECT_VERSION}")
if(WIN32)
    enable_language(RC)
    # Windres does not track the ICON file referenced by the generated scripts.
    set_source_files_properties(
        "${CMAKE_CURRENT_BINARY_DIR}/relay.rc"
        "${CMAKE_CURRENT_BINARY_DIR}/console.rc"
        "${CMAKE_CURRENT_BINARY_DIR}/remote.rc"
        PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/remote.ico")
    set(REMOTE_FILE_NAME SmartRemoteRelay)
    set(REMOTE_DESCRIPTION "Smart Remote - account hub and relay")
    configure_file(src/remote.rc.in relay.rc @ONLY)
    target_sources(SmartRemoteRelay PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/relay.rc")
endif()
target_link_libraries(SmartRemoteRelay PRIVATE remote_relay Qt6::Sql)
if(SR_PRODUCT STREQUAL "hub")
    install(TARGETS SmartRemoteRelay RUNTIME DESTINATION bin)
    option(BUILD_TESTING "Build the headless hub tests" OFF)
    if(BUILD_TESTING)
        enable_testing()
        find_package(Qt6 REQUIRED COMPONENTS Test)
        qt_add_executable(directory_tests tests/directory_tests.cpp)
        target_link_libraries(directory_tests PRIVATE remote_relay Qt6::Sql Qt6::Test)
        add_test(NAME directory_tests COMMAND directory_tests)
        qt_add_executable(punch_tests tests/punch_tests.cpp src/lan.cpp)
        target_link_libraries(punch_tests PRIVATE remote_route Qt6::Test)
        add_test(NAME punch_tests COMMAND punch_tests)
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
            add_test(NAME hub_migration COMMAND Python3::Interpreter
                     "${CMAKE_CURRENT_SOURCE_DIR}/tests/hub_migration.py" "$<TARGET_FILE:SmartRemoteRelay>")
            set_tests_properties(hub_migration PROPERTIES TIMEOUT 45)
        endif()
    endif()
    return()
endif()
if(NOT WIN32)
    message(FATAL_ERROR "Use -DSR_PRODUCT=core for the SDK, -DSR_PRODUCT=viewer for the native viewer or -DSR_PRODUCT=hub for the relay.")
endif()
find_package(Qt6 6.9 REQUIRED COMPONENTS Quick QuickControls2 Concurrent)
set(FFMPEG_ROOT "D:/ffmpeg/ffmpeg-7.1-full_build-shared" CACHE PATH "FFmpeg 7.1 development files")
find_path(AV_INCLUDE_DIR libavcodec/avcodec.h HINTS "${FFMPEG_ROOT}/include" REQUIRED NO_DEFAULT_PATH)
foreach(component avcodec avutil swscale swresample)
    find_library(${component}_LIB NAMES ${component} HINTS "${FFMPEG_ROOT}/lib" REQUIRED NO_DEFAULT_PATH)
endforeach()
add_library(remote_core STATIC
    src/protocol.cpp src/protocol.h
    src/clipboardsync.cpp src/clipboardsync.h
    src/controlchannel.cpp src/controlchannel.h
    src/videodatagram.cpp src/videodatagram.h
    src/videochannel.cpp src/videochannel.h src/videofec.h
    src/lan.cpp src/lan.h
    src/session.cpp src/session.h src/controllers.cpp
    src/codec.cpp src/codec.h
    src/video.cpp src/video.h src/hevc.h src/screencontent.h
    src/gpuvideo.cpp src/gpuvideo.h
    src/mfencoder.cpp src/mfencoder.h
    src/audio.cpp src/audio.h
    src/devices.cpp src/devices.h
    src/account.cpp src/account.h
    src/wallpaper.cpp src/wallpaper.h
    src/callroute.cpp src/callroute.h
    src/profiles.cpp src/profiles.h
    src/filetransfer.cpp src/filetransfer.h
    src/updater.cpp src/updater.h src/updatekey.h
    src/peerupdate.cpp src/peerupdate.h
)
set(cloud_server "47.93.200.196:45875")
set(campus_server "10.85.251.230:45875")
set(hub_pin "1dee7d9580829e39dc9f1c0cf0aabe00010493105f673e2b07bdcc5489fc4c82")
set(SMART_REMOTE_SERVER "${cloud_server}" CACHE STRING "Hub hostname or IPv4, optionally with signal port")
set(SMART_REMOTE_PIN "${hub_pin}" CACHE STRING "Hub SHA-256 certificate fingerprint (hex)")
if(SMART_REMOTE_SERVER STREQUAL cloud_server AND SMART_REMOTE_PIN STREQUAL hub_pin)
    target_compile_definitions(remote_core PRIVATE SMART_REMOTE_PREVIOUS_SERVER="${campus_server}")
endif()
if(SMART_REMOTE_SERVER OR SMART_REMOTE_PIN)
    string(LENGTH "${SMART_REMOTE_PIN}" pin_length)
    if(NOT SMART_REMOTE_SERVER MATCHES "^[a-zA-Z0-9.-]+(:[0-9]+)?$" OR
       NOT SMART_REMOTE_PIN MATCHES "^[a-fA-F0-9]+$" OR NOT pin_length EQUAL 64)
        message(FATAL_ERROR "Set both SMART_REMOTE_SERVER and a 64-digit SMART_REMOTE_PIN")
    endif()
endif()
target_compile_definitions(remote_core PRIVATE SMART_REMOTE_VERSION="${PROJECT_VERSION}"
                                               SMART_REMOTE_SERVER="${SMART_REMOTE_SERVER}"
                                               SMART_REMOTE_PIN="${SMART_REMOTE_PIN}")
target_include_directories(remote_core PUBLIC src)
target_include_directories(remote_core SYSTEM PRIVATE "${AV_INCLUDE_DIR}")
target_link_libraries(remote_core PUBLIC sr_viewer_role sr_host remote_route Qt6::Gui Qt6::Network
    PRIVATE Qt6::Concurrent ${avcodec_LIB} ${avutil_LIB} ${swscale_LIB} ${swresample_LIB}
    ole32 uuid mfuuid strmiids crypt32 bcrypt user32 OpenSSL::Crypto)

add_library(remote_desktop STATIC
    src/capture.cpp src/capture.h
    src/console/desktop_agent.cpp src/console/desktop_agent.h src/console/agent_ipc.h
    src/displaymode.cpp src/displaymode.h
    src/nativeinput.cpp src/nativeinput.h
    src/desktopview.cpp src/desktopview.h
    src/devicecover.h
    src/systemtray.cpp src/systemtray.h
    src/bridge.cpp src/bridge.h
)
target_link_libraries(remote_desktop PUBLIC remote_core Qt6::Quick Qt6::QuickControls2
    PRIVATE d3d11 dxgi gdi32 user32 wtsapi32 dwmapi shell32 advapi32)

# Optional, independently installed status monitor. No Qt, transport or input backend.
set(REMOTE_FILE_NAME SmartRemoteConsole)
set(REMOTE_DESCRIPTION "Smart Remote - local console status")
configure_file(src/remote.rc.in console.rc @ONLY)
add_executable(SmartRemoteConsole src/console/console_service.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/console.rc")
set_target_properties(SmartRemoteConsole PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
target_link_libraries(SmartRemoteConsole PRIVATE advapi32 wtsapi32)
if(MINGW)
    target_link_options(SmartRemoteConsole PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Started only by the normal client in its own session. No network, remote
# input backend, updater or service entry point is linked into this process.
add_executable(SmartRemoteDesktopAgent src/console/agent_main.cpp src/capture.cpp)
set_target_properties(SmartRemoteDesktopAgent PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
target_include_directories(SmartRemoteDesktopAgent PRIVATE src)
target_link_libraries(SmartRemoteDesktopAgent PRIVATE Qt6::Gui d3d11 dxgi gdi32 user32 wtsapi32 advapi32)
if(MINGW)
    target_link_options(SmartRemoteDesktopAgent PRIVATE -Wl,--no-insert-timestamp)
endif()

set(REMOTE_FILE_NAME SmartRemote)
set(REMOTE_DESCRIPTION "Smart Remote - desktop sharing")
configure_file(src/remote.rc.in remote.rc @ONLY)
qt_add_executable(SmartRemote WIN32 src/main.cpp "${CMAKE_CURRENT_BINARY_DIR}/remote.rc")
target_compile_definitions(SmartRemote PRIVATE SMART_REMOTE_VERSION="${PROJECT_VERSION}")
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/version.txt" CONTENT "${PROJECT_VERSION}\n")
target_link_libraries(SmartRemote PRIVATE remote_desktop shell32 advapi32)
add_dependencies(SmartRemote SmartRemoteDesktopAgent)
file(GLOB UI_FILES CONFIGURE_DEPENDS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "qml/*.qml" "qml/*.svg")
list(APPEND UI_FILES src/remote.ico)
qt_add_resources(SmartRemote "ui" PREFIX "/" FILES ${UI_FILES})

if(BUILD_TESTING)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    add_subdirectory(tests/interop)
    # Opt-in process counters with synthetic desktops and loopback sessions.
    add_executable(memory_bench EXCLUDE_FROM_ALL tests/video/memory.cpp)
    target_link_libraries(memory_bench PRIVATE remote_desktop Qt6::Test psapi dxgi)
    qt_add_resources(memory_bench "ui" PREFIX "/" FILES ${UI_FILES})
    # Opt-in paired-frame benchmark, requires MF hardware and D3D11.
    add_executable(detail_bench EXCLUDE_FROM_ALL tests/video/detail.cpp)
    target_link_libraries(detail_bench PRIVATE remote_core)
    add_executable(codec_compare EXCLUDE_FROM_ALL tests/video/codec_compare.cpp)
    target_link_libraries(codec_compare PRIVATE remote_core)
    add_executable(gpu_bench EXCLUDE_FROM_ALL tests/video/gpu.cpp)
    target_link_libraries(gpu_bench PRIVATE remote_desktop d3d11)
    add_executable(gpu_quality EXCLUDE_FROM_ALL tests/video/gpu_quality.cpp)
    target_link_libraries(gpu_quality PRIVATE Qt6::Gui)
    add_executable(loss_bench EXCLUDE_FROM_ALL tests/video/loss.cpp tests/video/loss_link.h)
    target_link_libraries(loss_bench PRIVATE remote_core)
    add_executable(control_bench EXCLUDE_FROM_ALL tests/video/control.cpp tests/video/loss_link.h)
    target_link_libraries(control_bench PRIVATE remote_core)
    add_executable(verify_clip EXCLUDE_FROM_ALL tests/video/verify_clip.cpp)
    target_link_libraries(verify_clip PRIVATE remote_core)
    add_executable(dxgi_bench EXCLUDE_FROM_ALL tests/video/dxgi_bench.cpp)
    target_include_directories(dxgi_bench SYSTEM PRIVATE "${AV_INCLUDE_DIR}")
    target_link_libraries(dxgi_bench PRIVATE Qt6::Gui d3d11 dxgi ${avutil_LIB} ${swscale_LIB})
    add_executable(console_status_tests tests/console_status_tests.cpp)
    set_target_properties(console_status_tests PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
    target_include_directories(console_status_tests PRIVATE src)
    target_link_libraries(console_status_tests PRIVATE advapi32 wtsapi32)
    add_test(NAME console_status_tests COMMAND console_status_tests)
    add_test(NAME console_self_test COMMAND SmartRemoteConsole --self-test)
    add_test(NAME desktop_agent_self_test COMMAND SmartRemoteDesktopAgent --self-test)
    add_executable(console_cycle_probe tests/console_cycle_probe.cpp)
    set_target_properties(console_cycle_probe PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
    target_include_directories(console_cycle_probe PRIVATE src)
    target_link_libraries(console_cycle_probe PRIVATE advapi32 wtsapi32)
    if(MINGW)
        target_link_options(console_cycle_probe PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
    add_test(NAME console_cycle_self_test COMMAND console_cycle_probe --self-test)
    foreach(suite remote video hevc_codec video_fec video_channel audio stream filetransfer feature punch control account directory update peerupdate)
        qt_add_executable(${suite}_tests tests/${suite}_tests.cpp)
        target_link_libraries(${suite}_tests PRIVATE remote_core Qt6::Test)
        add_test(NAME ${suite}_tests COMMAND ${suite}_tests)
    endforeach()
    target_link_libraries(feature_tests PRIVATE remote_relay)
    qt_add_executable(clipboard_tests tests/clipboard_tests.cpp)
    target_link_libraries(clipboard_tests PRIVATE remote_core Qt6::Test)
    add_test(NAME clipboard_tests COMMAND clipboard_tests)
    set_tests_properties(clipboard_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    target_link_libraries(account_tests PRIVATE remote_relay)
    target_link_libraries(peerupdate_tests PRIVATE remote_relay)
    target_link_libraries(directory_tests PRIVATE remote_relay Qt6::Sql)

    qt_add_executable(nativeinput_tests tests/nativeinput_tests.cpp)
    target_link_libraries(nativeinput_tests PRIVATE remote_desktop Qt6::Test)
    add_test(NAME nativeinput_tests COMMAND nativeinput_tests)

    qt_add_executable(lockscreen_tests tests/lockscreen_tests.cpp)
    add_dependencies(lockscreen_tests SmartRemoteDesktopAgent)
    target_link_libraries(lockscreen_tests PRIVATE remote_desktop Qt6::Test)
    add_test(NAME lockscreen_tests COMMAND lockscreen_tests)
    set_tests_properties(lockscreen_tests PROPERTIES ENVIRONMENT
        "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QT_SCALE_FACTOR=1")

    qt_add_executable(displaymode_tests tests/displaymode_tests.cpp)
    target_link_libraries(displaymode_tests PRIVATE remote_desktop Qt6::Test)
    add_test(NAME displaymode_tests COMMAND displaymode_tests)

    qt_add_executable(ui_tests tests/ui_tests.cpp)
    target_compile_definitions(ui_tests PRIVATE SMART_REMOTE_VERSION="${PROJECT_VERSION}")
    target_link_libraries(ui_tests PRIVATE remote_desktop remote_relay Qt6::Test)
    qt_add_resources(ui_tests "ui" PREFIX "/" FILES ${UI_FILES})
    add_test(NAME ui_tests COMMAND ui_tests)
    set_tests_properties(ui_tests PROPERTIES ENVIRONMENT
        "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QT_SCALE_FACTOR=1")
endif()
