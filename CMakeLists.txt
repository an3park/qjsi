cmake_minimum_required(VERSION 3.21)

project(qjsi VERSION 0.1.0 LANGUAGES C)

include(CTest)
include(GNUInstallDirs)

option(QJSI_BUILD_TESTS "Build QJSI tests" ${BUILD_TESTING})
option(QJSI_ENABLE_ASAN "Enable AddressSanitizer" OFF)
option(QJSI_ENABLE_UBSAN "Enable UndefinedBehaviorSanitizer" OFF)
if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
   AND NOT ANDROID)
    option(QJSI_BUILD_CLI "Build the qjsi command-line tool" ON)
else()
    option(QJSI_BUILD_CLI "Build the qjsi command-line tool" OFF)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(QJS_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(QJS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(QJS_BUILD_LIBC OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/quickjs-ng EXCLUDE_FROM_ALL)

find_package(Threads REQUIRED)

add_library(qjsi STATIC
    core/src/event_loop.c
    core/src/native_module_bridge.c
    core/src/native_modules.c
    core/src/runtime.c
    core/src/workers.c
)
add_library(QJSI::qjsi ALIAS qjsi)

target_include_directories(qjsi
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/core/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE core/src
)
target_link_libraries(qjsi PRIVATE qjs Threads::Threads)
target_compile_definitions(qjsi PRIVATE QJSI_BUILDING_LIBRARY)
set_target_properties(qjsi PROPERTIES
    C_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
    PUBLIC_HEADER core/include/qjsi/qjsi.h
)

add_library(qjsi_console STATIC
    modules/console/qjsi_console.c
)
add_library(QJSI::qjsi_console ALIAS qjsi_console)
target_include_directories(qjsi_console
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/modules/console>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_link_libraries(qjsi_console PUBLIC QJSI::qjsi)
target_compile_features(qjsi_console PRIVATE c_std_11)

if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(qjsi PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(qjsi_console PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

if(QJSI_ENABLE_ASAN)
    target_compile_options(qjsi PRIVATE -fsanitize=address -fno-omit-frame-pointer)
    target_compile_options(qjsi_console PRIVATE -fsanitize=address -fno-omit-frame-pointer)
    target_link_options(qjsi PUBLIC -fsanitize=address)
endif()

if(QJSI_ENABLE_UBSAN)
    target_compile_options(qjsi PRIVATE -fsanitize=undefined -fno-omit-frame-pointer)
    target_compile_options(qjsi_console PRIVATE -fsanitize=undefined -fno-omit-frame-pointer)
    target_link_options(qjsi PUBLIC -fsanitize=undefined)
endif()

if(QJSI_BUILD_TESTS)
    add_subdirectory(core/tests)
endif()

if(QJSI_BUILD_CLI)
    add_subdirectory(cli)
endif()

install(TARGETS qjsi qjsi_console
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/qjsi
)
install(FILES modules/console/qjsi_console.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(FILES
    modules/console/console.js
    modules/native-module/native-module.js
    DESTINATION ${CMAKE_INSTALL_DATADIR}/qjsi/modules
)
