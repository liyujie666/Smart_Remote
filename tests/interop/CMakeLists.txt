# Built both by the working tree and by the two unmodified release trees.
add_executable(sr2_wire_tests "${CMAKE_CURRENT_LIST_DIR}/wire_tests.cpp")
target_link_libraries(sr2_wire_tests PRIVATE remote_core Qt6::Test)
target_compile_definitions(sr2_wire_tests PRIVATE SR2_FIXTURE="${CMAKE_CURRENT_LIST_DIR}/sr2.txt")
add_test(NAME sr2_wire_tests COMMAND sr2_wire_tests)

add_executable(sr2_interop_tests "${CMAKE_CURRENT_LIST_DIR}/interop_tests.cpp")
target_link_libraries(sr2_interop_tests PRIVATE remote_desktop remote_relay Qt6::Test)
add_test(NAME sr2_interop_tests COMMAND sr2_interop_tests)
set_tests_properties(sr2_interop_tests PROPERTIES TIMEOUT 180)
