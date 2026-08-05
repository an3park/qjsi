add_executable(qjsi_tests test_qjsi.c)
target_link_libraries(qjsi_tests PRIVATE QJSI::qjsi QJSI::qjsi_console Threads::Threads)
target_compile_features(qjsi_tests PRIVATE c_std_11)
target_compile_definitions(qjsi_tests PRIVATE
    "QJSI_MODULES_DIR=\"${CMAKE_SOURCE_DIR}/modules\""
)

if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(qjsi_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME qjsi_tests COMMAND qjsi_tests)
set_tests_properties(qjsi_tests PROPERTIES TIMEOUT 20)

add_test(
    NAME qjsi_abi_symbols
    COMMAND ${CMAKE_COMMAND}
        -DLIBRARY=$<TARGET_FILE:qjsi>
        -DNM=${CMAKE_NM}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/check_symbols.cmake
)
