# Inject just the test targets at the end of a frozen release's top-level project.
# No source, version macro or link dependency of the release is patched.
function(sr_add_interop_tests)
    include("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/CMakeLists.txt")
    set_target_properties(sr2_wire_tests sr2_interop_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/interop")
endfunction()
cmake_language(DEFER CALL sr_add_interop_tests)
