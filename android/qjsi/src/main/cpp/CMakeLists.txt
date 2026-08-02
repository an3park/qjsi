cmake_minimum_required(VERSION 3.22.1)

project(qjsi_android LANGUAGES C)

set(QJSI_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../../..")
set(QJSI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(QJS_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory("${QJSI_ROOT}" "${CMAKE_BINARY_DIR}/qjsi-core")

add_library(qjsi_jni SHARED qjsi_jni.c)
target_link_libraries(qjsi_jni PRIVATE qjsi log)
target_compile_options(qjsi_jni PRIVATE -Wall -Wextra -Wpedantic -Werror)
