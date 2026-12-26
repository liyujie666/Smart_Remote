add_executable(core_wire_tests wire_tests.cpp)
target_link_libraries(core_wire_tests PRIVATE sr_wire)
add_test(NAME core_wire_tests COMMAND core_wire_tests "${CMAKE_CURRENT_SOURCE_DIR}/../interop/sr2.txt")
