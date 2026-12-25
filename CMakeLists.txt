cmake_minimum_required(VERSION 3.24)
project(SmartRemote VERSION 0.6.2 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
option(RELAY_ONLY "Build the headless relay without the Windows client" OFF)
find_package(Qt6 6.6 REQUIRED COMPONENTS Core Network)
find_package(OpenSSL 3 REQUIRED COMPONENTS Crypto)
qt_standard_project_setup()
if(WIN32)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _WIN32_WINNT=0x0A00)
endif()
if(MSVC)
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/utf-8;/W4>")
else()
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic>")
endif()

add_library(remote_route STATIC src/relayprotocol.cpp src/relayprotocol.h src/punch.cpp src/punch.h)
target_include_directories(remote_route PUBLIC src)
target_link_libraries(remote_route PUBLIC Qt6::Network)
add_library(remote_relay STATIC src/relayserver.cpp src/relayserver.h
    src/directory.cpp src/directory.h src/identity.cpp src/identity.h)
target_link_libraries(remote_relay PUBLIC remote_route PRIVATE OpenSSL::Crypto)
add_executable(SmartRemoteRelay src/relaymain.cpp)
target_link_libraries(SmartRemoteRelay PRIVATE remote_relay)
if(RELAY_ONLY)
    return()
endif()
if(NOT WIN32)
    message(FATAL_ERROR "Use -DRELAY_ONLY=ON to build just the relay on this platform.")
endif()
enable_language(RC)
find_package(Qt6 6.9 REQUIRED COMPONENTS Quick QuickControls2)
set(FFMPEG_ROOT "D:/ffmpeg/ffmpeg-7.1-full_build-shared" CACHE PATH "FFmpeg 7.1 development files")
find_path(AV_INCLUDE_DIR libavcodec/avcodec.h HINTS "${FFMPEG_ROOT}/include" REQUIRED NO_DEFAULT_PATH)
foreach(component avcodec avutil swscale swresample)
    find_library(${component}_LIB NAMES ${component} HINTS "${FFMPEG_ROOT}/lib" REQUIRED NO_DEFAULT_PATH)
endforeach()
add_library(remote_core STATIC
    src/protocol.cpp src/protocol.h
    src/lan.cpp src/lan.h
    src/session.cpp src/session.h
    src/codec.cpp src/codec.h
    src/video.cpp src/video.h
    src/audio.cpp src/audio.h
    src/streamcontrol.cpp src/streamcontrol.h
    src/devices.cpp src/devices.h
    src/account.cpp src/account.h
    src/callroute.cpp src/callroute.h
    src/profiles.cpp src/profiles.h
    src/filetransfer.cpp src/filetransfer.h
    src/updater.cpp src/updater.h src/updatekey.h
)
target_include_directories(remote_core PUBLIC src)
target_include_directories(remote_core SYSTEM PRIVATE "${AV_INCLUDE_DIR}")
target_link_libraries(remote_core PUBLIC remote_route Qt6::Gui Qt6::Network
    PRIVATE ${avcodec_LIB} ${avutil_LIB} ${swscale_LIB} ${swresample_LIB} ole32 uuid crypt32 bcrypt OpenSSL::Crypto)

add_library(remote_desktop STATIC
    src/capture.cpp src/capture.h
    src/displaymode.cpp src/displaymode.h
    src/nativeinput.cpp src/nativeinput.h
    src/desktopview.cpp src/desktopview.h
    src/bridge.cpp src/bridge.h
)
target_link_libraries(remote_desktop PUBLIC remote_core Qt6::Quick Qt6::QuickControls2
    PRIVATE d3d11 dxgi gdi32 user32 wtsapi32 dwmapi)

configure_file(src/remote.rc.in remote.rc @ONLY)
qt_add_executable(SmartRemote WIN32 src/main.cpp "${CMAKE_CURRENT_BINARY_DIR}/remote.rc")
target_compile_definitions(SmartRemote PRIVATE SMART_REMOTE_VERSION="${PROJECT_VERSION}")
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/version.txt" CONTENT "${PROJECT_VERSION}\n")
target_link_libraries(SmartRemote PRIVATE remote_desktop shell32 advapi32)
file(GLOB UI_FILES CONFIGURE_DEPENDS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "qml/*.qml" "qml/*.svg")
qt_add_resources(SmartRemote "ui" PREFIX "/" FILES ${UI_FILES})

include(CTest)
if(BUILD_TESTING)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    foreach(suite remote video audio filetransfer feature punch account directory update)
        qt_add_executable(${suite}_tests tests/${suite}_tests.cpp)
        target_link_libraries(${suite}_tests PRIVATE remote_core Qt6::Test)
        add_test(NAME ${suite}_tests COMMAND ${suite}_tests)
    endforeach()
    target_link_libraries(feature_tests PRIVATE remote_relay)
    target_link_libraries(account_tests PRIVATE remote_relay)
    target_link_libraries(directory_tests PRIVATE remote_relay)

    qt_add_executable(nativeinput_tests tests/nativeinput_tests.cpp)
    target_link_libraries(nativeinput_tests PRIVATE remote_desktop Qt6::Test)
    add_test(NAME nativeinput_tests COMMAND nativeinput_tests)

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
