add_executable(qjsi_cli main.c)
set_target_properties(qjsi_cli PROPERTIES OUTPUT_NAME qjsi)
target_link_libraries(qjsi_cli PRIVATE QJSI::qjsi QJSI::qjsi_console Threads::Threads)
target_compile_features(qjsi_cli PRIVATE c_std_11)
target_compile_definitions(qjsi_cli PRIVATE
    "QJSI_MODULES_DIR=\"${CMAKE_SOURCE_DIR}/modules\""
)

if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(qjsi_cli PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

install(TARGETS qjsi_cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
