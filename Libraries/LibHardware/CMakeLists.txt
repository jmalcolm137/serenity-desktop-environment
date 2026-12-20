cmake_minimum_required(VERSION 3.20)
project(LibHardware CXX)

# Host hardware controls shared by the desktop's processes (the battery applet's
# brightness slider and the compositor's brightness keys). AK/LibCore for file
# I/O and the reference libdbus for logind's Session.SetBrightness.

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if (NOT DEFINED SERENITY_SRC OR NOT DEFINED SERENITY_BUILD_DIR)
    message(FATAL_ERROR "SERENITY_SRC and SERENITY_BUILD_DIR must be set")
endif()

foreach(_lib ak coreminimal corebasic core)
    find_library(LAGOM_${_lib} NAMES lagom-${_lib} PATHS "${SERENITY_BUILD_DIR}/lib" NO_DEFAULT_PATH REQUIRED)
endforeach()

find_package(PkgConfig REQUIRED)
pkg_check_modules(DBUS REQUIRED dbus-1)

add_library(sde-hardware STATIC
    Brightness.cpp)

target_include_directories(sde-hardware PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/.."
    "${SERENITY_SRC}"
    "${SERENITY_SRC}/Userland/Libraries"
    "${SERENITY_BUILD_DIR}"
    ${DBUS_INCLUDE_DIRS})
target_compile_options(sde-hardware PRIVATE -fno-exceptions)
target_link_directories(sde-hardware PUBLIC "${SERENITY_BUILD_DIR}/lib" ${DBUS_LIBRARY_DIRS})
target_link_libraries(sde-hardware PUBLIC
    ${LAGOM_ak}
    ${LAGOM_coreminimal}
    ${LAGOM_corebasic}
    ${LAGOM_core}
    ${DBUS_LIBRARIES})
