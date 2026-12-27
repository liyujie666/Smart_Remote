add_executable(core_viewer_tests viewer_tests.cpp)
target_link_libraries(core_viewer_tests PRIVATE sr_session)
add_test(NAME core_viewer_tests COMMAND core_viewer_tests)

add_executable(core_stream_tests stream_tests.cpp)
target_link_libraries(core_stream_tests PRIVATE sr_session)
add_test(NAME core_stream_tests COMMAND core_stream_tests)

add_executable(core_wire_tests wire_tests.cpp)
target_link_libraries(core_wire_tests PRIVATE sr_wire)
add_test(NAME core_wire_tests COMMAND core_wire_tests "${CMAKE_CURRENT_SOURCE_DIR}/../interop/sr2.txt")

add_executable(core_viewer_role_tests viewer_role_tests.cpp)
target_link_libraries(core_viewer_role_tests PRIVATE sr_viewer_role)
add_test(NAME core_viewer_role_tests COMMAND core_viewer_role_tests)

if(TARGET sr_host)
    add_executable(core_host_tests host_tests.cpp)
    target_link_libraries(core_host_tests PRIVATE sr_host)
    add_test(NAME core_host_tests COMMAND core_host_tests)
endif()
