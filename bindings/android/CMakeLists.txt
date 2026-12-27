# Source is pinned and verified by the standalone preparation script.
set(codec "${CMAKE_SOURCE_DIR}/build-m2/openh264-2.7.0/codec")
if(NOT EXISTS "${codec}/api/wels/codec_api.h")
    message(FATAL_ERROR "Run cmake -P apps/android/prepare-decoder.cmake first")
endif()
file(GLOB decoder_sources "${codec}/common/src/*.cpp" "${codec}/decoder/core/src/*.cpp"
    "${codec}/decoder/plus/src/*.cpp")
enable_language(C)
set(cpu_features "${CMAKE_ANDROID_NDK}/sources/android/cpufeatures")
add_library(sr_avc STATIC ${decoder_sources} "${cpu_features}/cpu-features.c")
target_include_directories(sr_avc PUBLIC "${codec}/api" PRIVATE
    "${cpu_features}" "${codec}/api/wels" "${codec}/common/inc" "${codec}/decoder/core/inc" "${codec}/decoder/plus/inc")
target_compile_definitions(sr_avc PRIVATE ANDROID_NDK NDEBUG)
target_compile_options(sr_avc PRIVATE -O2 -fno-rtti -fno-exceptions -w)
set_target_properties(sr_avc PROPERTIES CXX_STANDARD 14)

add_library(smartremote SHARED jni.cpp account.cpp software_avc.cpp)
target_link_libraries(smartremote PRIVATE sr_viewer OpenSSL::SSL OpenSSL::Crypto sr_avc jnigraphics log)
target_compile_options(smartremote PRIVATE -O2)
target_link_options(smartremote PRIVATE -Wl,--exclude-libs,ALL -Wl,-z,max-page-size=16384)
set_target_properties(smartremote PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
