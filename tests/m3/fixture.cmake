# Imported only into an isolated desktop build via CMAKE_PROJECT_SmartRemote_INCLUDE.
# The legacy build links the tag's own Account, Session, Directory and RelayServer.
function(add_account_fixture)
    set(here "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    add_executable(sr_account_host "${here}/account_host.cpp")
    target_link_libraries(sr_account_host PRIVATE remote_core remote_relay Qt6::Test)
    target_compile_definitions(sr_account_host PRIVATE M3_VERSION="${PROJECT_VERSION}")

    # Translate only the loopback LAN announcement for Android Emulator's host
    # alias. Do not alter address validation, binding or Windows session code.
    set(directory "${CMAKE_CURRENT_SOURCE_DIR}/src/directory.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${directory}")
    file(READ "${directory}" original)
    string(REPLACE [[{"addresses", addresses}, {"port", port}]]
        [[{"addresses", !qEnvironmentVariableIsSet("SR_M3_SELF_TEST") && addresses == QJsonArray{"127.0.0.1"} ? QJsonArray{"10.0.2.2"} : addresses}, {"port", port}]]
        translated "${original}")
    if(translated STREQUAL original)
        message(FATAL_ERROR "Cannot locate loopback announcement in Directory")
    endif()
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/m3_gateway.cpp" "${translated}")
    add_executable(sr_account_lan_host "${here}/account_host.cpp" "${CMAKE_CURRENT_BINARY_DIR}/m3_gateway.cpp")
    target_link_libraries(sr_account_lan_host PRIVATE remote_core remote_relay Qt6::Sql Qt6::Test OpenSSL::Crypto)
    target_compile_definitions(sr_account_lan_host PRIVATE M3_VERSION="${PROJECT_VERSION}" M3_LAN)

    # Only the emulator sees the host through the guest gateway alias. No
    # changes to the actual client, UDP protocol, MACs, or peer verification.
    set(punch "${CMAKE_CURRENT_SOURCE_DIR}/src/punch.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${punch}")
    file(READ "${punch}" original)
    string(REPLACE [[qToBigEndian(peer.ip.toIPv4Address(), body.data());]]
        [[qToBigEndian(!host && peer.ip.isLoopback() ? quint32(0x0a000202) : peer.ip.toIPv4Address(), body.data());]]
        translated "${original}")
    if(translated STREQUAL original)
        message(FATAL_ERROR "Cannot locate UDP endpoint announcement in PunchServer")
    endif()
    # Test injection starts only after an established session has acknowledged
    # five frames. Stop UDP egress without disturbing either TCP connection.
    string(REPLACE "udp.writeDatagram(" "if (!qEnvironmentVariableIsSet(\"SR_M4_UDP_OUTAGE\")) udp.writeDatagram("
        translated "${translated}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/m4_gateway.cpp" "${translated}")
    add_executable(sr_account_udp_host "${here}/account_host.cpp" "${CMAKE_CURRENT_BINARY_DIR}/m4_gateway.cpp")
    target_link_libraries(sr_account_udp_host PRIVATE remote_core remote_relay Qt6::Test)
    target_compile_definitions(sr_account_udp_host PRIVATE M3_VERSION="${PROJECT_VERSION}")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/sdk/viewer/lan_viewer.cpp")
        foreach(fixture sr_account_host sr_account_lan_host sr_account_udp_host)
            target_compile_definitions(${fixture} PRIVATE SR_TEST_TEXT)
        endforeach()
    endif()
endfunction()
cmake_language(DEFER CALL add_account_fixture)
