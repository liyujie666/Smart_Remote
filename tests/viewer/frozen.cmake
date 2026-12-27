# Build a separate fixture against the release's own Session and media libraries.
function(add_lan_fixture)
    add_executable(sr_lan_host "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/host.cpp")
    target_link_libraries(sr_lan_host PRIVATE remote_desktop Qt6::Test)
    target_compile_definitions(sr_lan_host PRIVATE SR_HOST_VERSION="${PROJECT_VERSION}")
endfunction()
cmake_language(DEFER CALL add_lan_fixture)
