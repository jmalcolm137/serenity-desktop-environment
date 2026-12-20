cmake_minimum_required(VERSION 3.20)
project(WindowServer C CXX)

# The Serenity Desktop Environment's Wayland compositor.
#
# Serenity userland libraries (AK, LibCore, LibGfx, ...) come from the
# libgui-wayland checkout; wlroots is the plumbing. See
# ../../scripts/build-window-server.sh.

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if (NOT DEFINED SERENITY_SRC OR NOT DEFINED SERENITY_BUILD_DIR)
    message(FATAL_ERROR "SERENITY_SRC and SERENITY_BUILD_DIR must be set (the libgui-wayland checkout and its build directory)")
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(WLROOTS REQUIRED wlroots-0.20)
pkg_check_modules(WAYLAND_SERVER REQUIRED wayland-server)
pkg_check_modules(XKBCOMMON REQUIRED xkbcommon)
pkg_check_modules(DRM REQUIRED libdrm)
# R4.6: input device configuration (accel, tap-to-click, natural scroll, ...).
pkg_check_modules(LIBINPUT REQUIRED libinput)
# XWayland (R5): _NET_WM_ICON reading (wlr_xwayland_surface_fetch_icon uses xcb-
# ewmh) for X11 window icons; the wlroots xwayland header pulls in xcb too.
pkg_check_modules(XCB REQUIRED xcb)
pkg_check_modules(XCB_EWMH REQUIRED xcb-ewmh)
# pixman: pointer-constraints region tests (zwp-pointer-constraints-v1).
pkg_check_modules(PIXMAN REQUIRED pixman-1)
# R5 InputCapture (docs/17-input-capture.md): the compositor owns the EIS
# implementation via libeis. Optional: a build without libeis simply does not
# offer the serenity_input_capture protocol.
pkg_check_modules(LIBEIS libeis-1.0)
# R5 accessibility: the session-bus a11y manager (org.freedesktop.a11y.Manager).
# dbus-1, not sd-bus, so the compositor still builds on a non-systemd host.
pkg_check_modules(DBUS REQUIRED dbus-1)

# Serenity userland libraries from the libgui-wayland build.
foreach(_lib ak coreminimal corebasic core gfx unicode ipc compress crypto riff textcodec filesystem url threading main)
    find_library(LAGOM_${_lib} NAMES lagom-${_lib} PATHS "${SERENITY_BUILD_DIR}/lib" NO_DEFAULT_PATH REQUIRED)
endforeach()

# serenity-window: compositor -> LibWindowServer chrome control (see the XML).
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
set(SERENITY_WINDOW_PROTOCOL_DIR "${CMAKE_CURRENT_BINARY_DIR}/protocol")
file(MAKE_DIRECTORY "${SERENITY_WINDOW_PROTOCOL_DIR}")
set(SERENITY_WINDOW_XML "${CMAKE_CURRENT_SOURCE_DIR}/protocol/serenity-window.xml")
add_custom_command(
    OUTPUT
        "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-window-server-protocol.h"
        "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-window-protocol.c"
    COMMAND "${WAYLAND_SCANNER}" server-header "${SERENITY_WINDOW_XML}" "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-window-server-protocol.h"
    COMMAND "${WAYLAND_SCANNER}" private-code "${SERENITY_WINDOW_XML}" "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-window-protocol.c"
    DEPENDS "${SERENITY_WINDOW_XML}"
    VERBATIM
)

# serenity-input-capture: the private compositor <-> portal-backend protocol
# behind org.freedesktop.impl.portal.InputCapture (docs/17-input-capture.md).
set(SERENITY_INPUT_CAPTURE_XML "${CMAKE_CURRENT_SOURCE_DIR}/protocol/serenity-input-capture.xml")
add_custom_command(
    OUTPUT
        "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-input-capture-server-protocol.h"
        "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-input-capture-protocol.c"
    COMMAND "${WAYLAND_SCANNER}" server-header "${SERENITY_INPUT_CAPTURE_XML}" "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-input-capture-server-protocol.h"
    COMMAND "${WAYLAND_SCANNER}" private-code "${SERENITY_INPUT_CAPTURE_XML}" "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-input-capture-protocol.c"
    DEPENDS "${SERENITY_INPUT_CAPTURE_XML}"
    VERBATIM
)

# serenity-virtual-input: a test-only protocol so the headless harness can inject
# touch and pen/tablet (wlroots has no virtual touch/tablet, and the headless
# backend has no libinput).
set(SERENITY_VIRTUAL_INPUT_XML "${CMAKE_CURRENT_SOURCE_DIR}/protocol/serenity-virtual-input.xml")
add_custom_command(
    OUTPUT
        "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-virtual-input-server-protocol.h"
        "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-virtual-input-protocol.c"
    COMMAND "${WAYLAND_SCANNER}" server-header "${SERENITY_VIRTUAL_INPUT_XML}" "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-virtual-input-server-protocol.h"
    COMMAND "${WAYLAND_SCANNER}" private-code "${SERENITY_VIRTUAL_INPUT_XML}" "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-virtual-input-protocol.c"
    DEPENDS "${SERENITY_VIRTUAL_INPUT_XML}"
    VERBATIM
)

# serenity-wlcs-control: the WLCS harness's test-only placement channel. It is
# only advertised when SDE_WLCS_CONTROL=1.
set(SERENITY_WLCS_CONTROL_XML "${CMAKE_CURRENT_SOURCE_DIR}/protocol/serenity-wlcs-control.xml")
add_custom_command(
    OUTPUT
        "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-wlcs-control-server-protocol.h"
        "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-wlcs-control-protocol.c"
    COMMAND "${WAYLAND_SCANNER}" server-header "${SERENITY_WLCS_CONTROL_XML}" "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-wlcs-control-server-protocol.h"
    COMMAND "${WAYLAND_SCANNER}" private-code "${SERENITY_WLCS_CONTROL_XML}" "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-wlcs-control-protocol.c"
    DEPENDS "${SERENITY_WLCS_CONTROL_XML}"
    VERBATIM
)

# xdg-session-management-v1: let apps restore their toplevels across a restart
# (R4.2). Standard protocol; wlroots 0.20 has no manager for it, so we generate
# and implement the server side (see src/SessionManager.cpp). The protocol
# references the `xdg_toplevel` interface, and wlroots hides its copy, so we
# generate xdg-shell's server code too (for the interface symbol only).
set(XDG_SESSION_XML "${CMAKE_CURRENT_SOURCE_DIR}/protocol/xdg-session-management-v1.xml")
pkg_get_variable(WAYLAND_PROTOCOLS_DATADIR wayland-protocols pkgdatadir)
set(XDG_SHELL_XML "${WAYLAND_PROTOCOLS_DATADIR}/stable/xdg-shell/xdg-shell.xml")
add_custom_command(
    OUTPUT
        "${SERENITY_WINDOW_PROTOCOL_DIR}/xdg-session-management-v1-server-protocol.h"
        "${SERENITY_WINDOW_PROTOCOL_DIR}/xdg-session-management-v1-protocol.c"
    COMMAND "${WAYLAND_SCANNER}" server-header "${XDG_SESSION_XML}" "${SERENITY_WINDOW_PROTOCOL_DIR}/xdg-session-management-v1-server-protocol.h"
    COMMAND "${WAYLAND_SCANNER}" private-code "${XDG_SESSION_XML}" "${SERENITY_WINDOW_PROTOCOL_DIR}/xdg-session-management-v1-protocol.c"
    DEPENDS "${XDG_SESSION_XML}"
    VERBATIM
)
add_custom_command(
    OUTPUT "${SERENITY_WINDOW_PROTOCOL_DIR}/xdg-shell-protocol.c"
    COMMAND "${WAYLAND_SCANNER}" private-code "${XDG_SHELL_XML}" "${SERENITY_WINDOW_PROTOCOL_DIR}/xdg-shell-protocol.c"
    DEPENDS "${XDG_SHELL_XML}"
    VERBATIM
)

# wp-pointer-warp-v1: standard protocol; wlroots 0.20 has no manager, so the
# compositor implements the server side (see src/Pointer.cpp).
set(POINTER_WARP_XML "${WAYLAND_PROTOCOLS_DATADIR}/staging/pointer-warp/pointer-warp-v1.xml")
add_custom_command(
    OUTPUT
        "${SERENITY_WINDOW_PROTOCOL_DIR}/pointer-warp-v1-server-protocol.h"
        "${SERENITY_WINDOW_PROTOCOL_DIR}/pointer-warp-v1-protocol.c"
    COMMAND "${WAYLAND_SCANNER}" server-header "${POINTER_WARP_XML}" "${SERENITY_WINDOW_PROTOCOL_DIR}/pointer-warp-v1-server-protocol.h"
    COMMAND "${WAYLAND_SCANNER}" private-code "${POINTER_WARP_XML}" "${SERENITY_WINDOW_PROTOCOL_DIR}/pointer-warp-v1-protocol.c"
    DEPENDS "${POINTER_WARP_XML}"
    VERBATIM
)

# ext-input-observation-v1: a draft (wayland-protocols MR !335) that reports the
# pointer relative to a surface, even outside it. Not in wayland-protocols yet,
# so the XML is vendored; LibWM's copy must stay identical.
set(INPUT_OBSERVATION_XML "${CMAKE_CURRENT_SOURCE_DIR}/protocol/ext-input-observation-v1.xml")
add_custom_command(
    OUTPUT
        "${SERENITY_WINDOW_PROTOCOL_DIR}/ext-input-observation-v1-server-protocol.h"
        "${SERENITY_WINDOW_PROTOCOL_DIR}/ext-input-observation-v1-protocol.c"
    COMMAND "${WAYLAND_SCANNER}" server-header "${INPUT_OBSERVATION_XML}" "${SERENITY_WINDOW_PROTOCOL_DIR}/ext-input-observation-v1-server-protocol.h"
    COMMAND "${WAYLAND_SCANNER}" private-code "${INPUT_OBSERVATION_XML}" "${SERENITY_WINDOW_PROTOCOL_DIR}/ext-input-observation-v1-protocol.c"
    DEPENDS "${INPUT_OBSERVATION_XML}"
    VERBATIM
)

# xdg-toplevel-drag-v1: standard protocol; wlroots 0.20 has no manager, so the
# compositor implements the server side (see src/XdgToplevelDrag.cpp).
set(XDG_TOPLEVEL_DRAG_XML "${WAYLAND_PROTOCOLS_DATADIR}/staging/xdg-toplevel-drag/xdg-toplevel-drag-v1.xml")
add_custom_command(
    OUTPUT
        "${SERENITY_WINDOW_PROTOCOL_DIR}/xdg-toplevel-drag-v1-server-protocol.h"
        "${SERENITY_WINDOW_PROTOCOL_DIR}/xdg-toplevel-drag-v1-protocol.c"
    COMMAND "${WAYLAND_SCANNER}" server-header "${XDG_TOPLEVEL_DRAG_XML}" "${SERENITY_WINDOW_PROTOCOL_DIR}/xdg-toplevel-drag-v1-server-protocol.h"
    COMMAND "${WAYLAND_SCANNER}" private-code "${XDG_TOPLEVEL_DRAG_XML}" "${SERENITY_WINDOW_PROTOCOL_DIR}/xdg-toplevel-drag-v1-protocol.c"
    DEPENDS "${XDG_TOPLEVEL_DRAG_XML}"
    VERBATIM
)

add_executable(WindowServer
    # Core compositor, model, config, focus and instrumentation.
    src/unchecked/main.cpp
    src/unchecked/Compositor.cpp
    src/unchecked/Config.cpp
    src/ConfigRules.cpp
    src/unchecked/Focus.cpp
    src/unchecked/Interop.cpp
    src/unchecked/Performance.cpp
    src/unchecked/Resources.cpp
    src/unchecked/Trace.cpp
    src/unchecked/KeySymbols.cpp
    src/unchecked/WlcsControl.cpp
    # Input (pointer, keyboard, tablet, IME, DnD, EIS capture, virtual input).
    src/unchecked/input/DragAndDrop.cpp
    src/unchecked/input/InputObservation.cpp
    src/unchecked/input/InputCapture.cpp
    src/unchecked/input/InputDevices.cpp
    src/unchecked/input/InputMethod.cpp
    src/unchecked/input/Keyboard.cpp
    src/unchecked/input/Pointer.cpp
    src/unchecked/input/Tablet.cpp
    src/unchecked/input/VirtualInput.cpp
    # Accessibility manager (KeyboardMonitor/PointerLocator for at-spi2-core).
    src/unchecked/accessibility/A11yManager.cpp
    # The small AK-side dbus-1 service layer (shared with the portals).
    "${CMAKE_SOURCE_DIR}/Tools/portal/dbus.cpp"
    # The AudioServer/AudioManager protocol client: volume keys change the
    # system sink through the running AudioServer service without linking a
    # second PipeWire client into the compositor.
    "${SERENITY_SRC}/Userland/Libraries/LibAudio/ConnectionToManagerServer.cpp"
    # Shell protocols and window management (XDG, XWayland, layer-shell, WMS).
    src/unchecked/shell/LayerShell.cpp
    src/unchecked/shell/SerenityWindow.cpp
    src/unchecked/shell/WindowManager.cpp
    src/shell/WindowRules.cpp
    src/shell/StartupCommand.cpp
    src/unchecked/shell/XWayland.cpp
    src/unchecked/shell/XdgShell.cpp
    src/unchecked/shell/XdgToplevelDrag.cpp
    # Window chrome, overlays, themes, wallpaper and animations.
    src/unchecked/chrome/Animations.cpp
    src/unchecked/chrome/Appearance.cpp
    src/unchecked/chrome/CursorHighlight.cpp
    src/unchecked/chrome/Frame.cpp
    src/unchecked/chrome/Overlays.cpp
    src/unchecked/chrome/Wallpaper.cpp
    src/unchecked/chrome/WindowMenu.cpp
    src/unchecked/chrome/WindowSwitcher.cpp
    src/unchecked/chrome/XWaylandFrame.cpp
    # Output layout and modes.
    src/unchecked/output/Output.cpp
    src/unchecked/output/OutputManagement.cpp
    # Session lifecycle, lock, idle and taskbar applets.
    src/session/AppletLayout.cpp
    src/session/SessionPolicy.cpp
    src/unchecked/session/AppletManager.cpp
    src/unchecked/session/Idle.cpp
    src/unchecked/session/SessionLock.cpp
    src/unchecked/session/SessionManager.cpp
    # Generated Wayland protocol glue.
    "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-window-protocol.c"
    "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-input-capture-protocol.c"
    "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-virtual-input-protocol.c"
    "${SERENITY_WINDOW_PROTOCOL_DIR}/serenity-wlcs-control-protocol.c"
    "${SERENITY_WINDOW_PROTOCOL_DIR}/xdg-shell-protocol.c"
    "${SERENITY_WINDOW_PROTOCOL_DIR}/xdg-session-management-v1-protocol.c"
    "${SERENITY_WINDOW_PROTOCOL_DIR}/pointer-warp-v1-protocol.c"
    "${SERENITY_WINDOW_PROTOCOL_DIR}/ext-input-observation-v1-protocol.c"
    "${SERENITY_WINDOW_PROTOCOL_DIR}/xdg-toplevel-drag-v1-protocol.c")

target_include_directories(WindowServer PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/accessibility"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/input"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/shell"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/chrome"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/output"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/session"
    "${CMAKE_SOURCE_DIR}/Tools"
    "${SDE_WLROOTS_SRC}/patched-include"
    ${WLROOTS_INCLUDE_DIRS}
    ${WAYLAND_SERVER_INCLUDE_DIRS}
    ${XKBCOMMON_INCLUDE_DIRS}
    ${DRM_INCLUDE_DIRS}
    ${LIBINPUT_INCLUDE_DIRS}
    ${DBUS_INCLUDE_DIRS}
    ${XCB_INCLUDE_DIRS}
    ${XCB_EWMH_INCLUDE_DIRS}
    "${SERENITY_SRC}"
    "${SERENITY_SRC}/Userland/Libraries"
    "${SERENITY_SRC}/Userland/Services"
    "${SERENITY_WINDOW_PROTOCOL_DIR}"
    "${SERENITY_BUILD_DIR}"
    "${SERENITY_BUILD_DIR}/Userland/Services")

target_compile_options(WindowServer PRIVATE -fno-exceptions)
target_compile_definitions(WindowServer PRIVATE WLR_USE_UNSTABLE)
target_link_options(WindowServer PRIVATE "LINKER:--as-needed")

if (DEFINED WLROOTS_PROTOCOL_INCLUDE_DIR)
    target_include_directories(WindowServer PRIVATE "${WLROOTS_PROTOCOL_INCLUDE_DIR}")
endif()

target_link_directories(WindowServer PRIVATE
    ${WLROOTS_LIBRARY_DIRS}
    ${WAYLAND_SERVER_LIBRARY_DIRS}
    ${XKBCOMMON_LIBRARY_DIRS}
    ${DRM_LIBRARY_DIRS}
    ${LIBINPUT_LIBRARY_DIRS}
    ${XCB_LIBRARY_DIRS}
    ${XCB_EWMH_LIBRARY_DIRS}
    "${SERENITY_BUILD_DIR}/lib")

target_link_libraries(WindowServer PRIVATE
    ${WLROOTS_LIBRARIES}
    ${WAYLAND_SERVER_LIBRARIES}
    ${XKBCOMMON_LIBRARIES}
    ${DRM_LIBRARIES}
    ${LIBINPUT_LIBRARIES}
    ${DBUS_LIBRARIES}
    ${XCB_LIBRARIES}
    ${XCB_EWMH_LIBRARIES}
    ${PIXMAN_LIBRARIES}
    ${LAGOM_ak}
    ${LAGOM_coreminimal}
    ${LAGOM_corebasic}
    ${LAGOM_core}
    ${LAGOM_gfx}
    ${LAGOM_unicode}
    ${LAGOM_ipc}
    ${LAGOM_compress}
    ${LAGOM_crypto}
    ${LAGOM_riff}
    ${LAGOM_textcodec}
    ${LAGOM_filesystem}
    ${LAGOM_url}
    ${LAGOM_threading}
    ${LAGOM_main}
    sde-xdg
    sde-hardware)

# R5 InputCapture: link libeis when present (see src/InputCapture.cpp).
if (LIBEIS_FOUND)
    target_compile_definitions(WindowServer PRIVATE SDE_HAVE_LIBEIS)
    target_include_directories(WindowServer PRIVATE ${LIBEIS_INCLUDE_DIRS})
    target_link_directories(WindowServer PRIVATE ${LIBEIS_LIBRARY_DIRS})
    target_link_libraries(WindowServer PRIVATE ${LIBEIS_LIBRARIES})
endif()

set_target_properties(WindowServer PROPERTIES
    BUILD_RPATH "${SERENITY_BUILD_DIR}/lib"
    INSTALL_RPATH "${SERENITY_BUILD_DIR}/lib")
