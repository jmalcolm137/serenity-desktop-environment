cmake_minimum_required(VERSION 3.20)
project(SDE-Tests CXX)

# The SDE's test clients.
#
# LibGUI / LibWindowServer programs that exercise *this desktop's* integration:
# the notify and tooltip portals, the session app directory (the `/bin` shadow),
# the font-parity decision, the session-service layering (deferral vs in-process
# fallback), and the Profiler / SystemMonitor host backends. Their drivers and
# assertions are this repo's `scripts/run-*-test.sh`, and the payloads encode SDE
# expectations, so they are the SDE's, not the framework's — see
# docs/24-libgui-wayland-sde-boundary.md.
#
# They build against the libgui-wayland Lagom build: the Serenity userland
# libraries and the LibWindowServer (LibWM) shim.

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if (NOT DEFINED SERENITY_SRC OR NOT DEFINED SERENITY_BUILD_DIR OR NOT DEFINED LIBGUI_WAYLAND_SRC)
    message(FATAL_ERROR "SERENITY_SRC, SERENITY_BUILD_DIR and LIBGUI_WAYLAND_SRC must be set")
endif()

foreach(_lib ak coreminimal corebasic core gfx gui ipc threading url desktop launch imagedecoderclient vt syntax)
    find_library(LAGOM_${_lib} NAMES lagom-${_lib} PATHS "${SERENITY_BUILD_DIR}/lib" NO_DEFAULT_PATH REQUIRED)
endforeach()
find_library(LAGOM_main NAMES lagom-main PATHS "${SERENITY_BUILD_DIR}/lib" NO_DEFAULT_PATH REQUIRED)
find_library(WINDOWSERVER NAMES windowserver PATHS "${SERENITY_BUILD_DIR}/lib" NO_DEFAULT_PATH REQUIRED)

# add_sde_unit_test(<name> SOURCE <file.cpp> [EXTRA_SOURCES ...] [LIBS ...])
#   For logic with no GUI: links AK/LibCore/LibMain only.
function(add_sde_unit_test name)
    cmake_parse_arguments(ARG "" "SOURCE" "LIBS;EXTRA_SOURCES" ${ARGN})
    add_executable(${name} "${CMAKE_CURRENT_SOURCE_DIR}/${ARG_SOURCE}" ${ARG_EXTRA_SOURCES})
    target_include_directories(${name} PRIVATE "${SERENITY_SRC}" "${SERENITY_SRC}/Userland/Libraries" "${SERENITY_BUILD_DIR}")
    target_compile_options(${name} PRIVATE -Wno-literal-suffix -fno-exceptions)
    target_link_directories(${name} PRIVATE "${SERENITY_BUILD_DIR}/lib")
    target_link_libraries(${name} PRIVATE
        ${LAGOM_ak}
        ${LAGOM_coreminimal}
        ${LAGOM_corebasic}
        ${LAGOM_core}
        ${ARG_LIBS}
        ${LAGOM_main})
    set_target_properties(${name} PROPERTIES
        BUILD_RPATH "${SERENITY_BUILD_DIR}/lib"
        INSTALL_RPATH "${SERENITY_BUILD_DIR}/lib")
endfunction()

# add_sde_test(<name> SOURCE <file.cpp> LIBS <extra libs>)
function(add_sde_test name)
    cmake_parse_arguments(ARG "" "SOURCE" "LIBS;EXTRA_SOURCES" ${ARGN})
    add_executable(${name} "${CMAKE_CURRENT_SOURCE_DIR}/${ARG_SOURCE}" ${ARG_EXTRA_SOURCES})
    set_property(GLOBAL APPEND PROPERTY SDE_TEST_TARGETS ${name})
    target_include_directories(${name} PRIVATE
        "${SERENITY_SRC}"
        "${SERENITY_SRC}/Userland"
        "${SERENITY_SRC}/Userland/Libraries"
        "${SERENITY_SRC}/Userland/Services"
        "${SERENITY_BUILD_DIR}"
        "${SERENITY_BUILD_DIR}/Userland"
        "${SERENITY_BUILD_DIR}/Userland/Libraries"
        "${SERENITY_BUILD_DIR}/Userland/Services"
        "${LIBGUI_WAYLAND_SRC}/src")
    target_compile_options(${name} PRIVATE -Wno-literal-suffix -fno-exceptions)
    # LibWM registers its portal from a static initializer; keep it loaded.
    target_link_options(${name} PRIVATE "-Wl,--no-as-needed")
    target_link_directories(${name} PRIVATE "${SERENITY_BUILD_DIR}/lib")
    target_link_libraries(${name} PRIVATE
        ${LAGOM_ak}
        ${LAGOM_coreminimal}
        ${LAGOM_corebasic}
        ${LAGOM_core}
        ${LAGOM_gfx}
        ${LAGOM_gui}
        ${LAGOM_ipc}
        ${LAGOM_threading}
        ${WINDOWSERVER}
        ${ARG_LIBS}
        ${LAGOM_main})
    set_target_properties(${name} PROPERTIES
        BUILD_RPATH "${SERENITY_BUILD_DIR}/lib"
        INSTALL_RPATH "${SERENITY_BUILD_DIR}/lib")
endfunction()

# Starts a LibGUI DragOperation on a mouse press, to exercise the DnD bridge.
add_sde_test(libwm-drag-test SOURCE DragTest.cpp)

# Probes the launch and image session-service portals, with and without an
# external session service (in-process fallback vs. deferral).
add_sde_test(libwm-services-test SOURCE ServiceLayeringTest.cpp
    LIBS ${LAGOM_url} ${LAGOM_desktop} ${LAGOM_launch} ${LAGOM_imagedecoderclient})

# Shows a notification through LibGUI::Notification, to exercise the notify portal.
add_sde_test(libwm-notify-test SOURCE NotificationTest.cpp LIBS ${LAGOM_url})

# Shows a tooltip, to exercise the tooltip layer surface.
add_sde_test(libwm-tooltip-test SOURCE TooltipTest.cpp)

# Confirms the font-parity decision (bitmap Katica, no size-based zoom).
add_sde_test(libwm-font-parity-test SOURCE FontParityTest.cpp)

# Reads /proc for SystemMonitor's host backend.
add_sde_test(libwm-procstat-test SOURCE ProcStatTest.cpp)

# Resolves executables through the session's /bin shadow and app directory.
add_sde_test(libwm-binpath-test SOURCE BinPathTest.cpp)

# XDG user directories: Core::StandardPaths honours user-dirs.dirs.
add_sde_unit_test(libwm-user-dirs-test SOURCE UserDirsTest.cpp)

# The Screenshot portal's wl_shm -> BGRA conversion keeps every layout's channel
# order (a GLES2 compositor's XBGR8888 frames used to come out BGR-swapped).
add_sde_unit_test(shm-pixel-conversion-test SOURCE ShmPixelConversionTest.cpp LIBS ${LAGOM_gfx})
set_property(GLOBAL APPEND PROPERTY SDE_TEST_TARGETS shm-pixel-conversion-test)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SHM_TEST_WAYLAND REQUIRED IMPORTED_TARGET wayland-client)
target_link_libraries(shm-pixel-conversion-test PRIVATE PkgConfig::SHM_TEST_WAYLAND)

# Launches an executable file directly (the desktop's "Display Settings" entry).
add_sde_test(libwm-launch-exec-test SOURCE LaunchExecTest.cpp
    LIBS ${LAGOM_url} ${LAGOM_desktop} ${LAGOM_imagedecoderclient})

# Opens a ComboBox popup, to exercise the popup positioning.
add_sde_test(libwm-combo-test SOURCE ComboBoxTest.cpp)

# Accessibility payload: a frame, Text label, Button/Action, and editable text.
add_sde_test(libwm-accessibility-test SOURCE AccessibilityTest.cpp)

# Accessibility keyboard monitor: a focused window that reports the keys it gets.
add_sde_test(libwm-keyboard-monitor-test SOURCE KeyboardMonitorTest.cpp)

# Structured fuzzer for the WindowManagerServer protocol (the shell's requests).
add_sde_test(libwm-wm-fuzz-test SOURCE WindowManagerFuzzTest.cpp)

# Changes a setting the desktop owns and reads it back: the shim must forward it
# over serenity-window rather than writing the desktop's configuration.
add_sde_test(libwm-setting-test SOURCE SettingRoundTripTest.cpp)

# A deferred callback with no event loop (the teardown path the coredump showed).
add_sde_test(libwm-eventloop-teardown-test SOURCE EventLoopTeardownTest.cpp)

# "Clear to previous mark" after the scrollback ring has wrapped (a Terminal crash).
add_sde_test(libvt-history-test SOURCE VtHistoryTest.cpp LIBS ${LAGOM_vt})

# Hyperlinks are stored once per terminal; cells carry a small index.
add_sde_test(libvt-hyperlink-test SOURCE VtHyperlinkTest.cpp LIBS ${LAGOM_vt})

# TextEditor's mouse hit-testing must agree with the laid-out visual lines
# (uniform, folded and wrapped) without scanning every line.
add_sde_test(texteditor-hittest-test SOURCE TextEditorHitTest.cpp LIBS ${LAGOM_syntax})

# TextEditor selection changes must damage only the affected lines, and the
# modified callback must fire only on modified-state transitions.
add_sde_test(texteditor-repaint-test SOURCE TextEditorRepaintTest.cpp LIBS ${LAGOM_syntax})

# A large paste must be a single batched edit, not one notification per code point.
add_sde_test(texteditor-large-paste-test SOURCE TextEditorLargePasteTest.cpp LIBS ${LAGOM_syntax})

# A transient child outliving its parent must not leave a dangling modal-chain
# pointer that the next pointer motion dereferences.
add_sde_test(transient-parent-test SOURCE TransientParentTest.cpp)

# FileSystemModel thumbnails decode through the UI event loop and in-flight
# requests are deduplicated.
add_sde_test(filemodel-thumbnail-test SOURCE FileSystemModelThumbnailTest.cpp
    LIBS ${LAGOM_gfx} ${LAGOM_imagedecoderclient})

# Navigating the model must drop a selection from the old tree; FileManager used
# to write through the freed Node on its next tree selection.
add_sde_test(filemodel-navigation-test SOURCE FileSystemModelNavigationTest.cpp)

# A large LibIPC message must not pump the event loop while its write is
# waiting for socket buffer space.
add_sde_test(libipc-write-test SOURCE LibIPCWriteTest.cpp LIBS ${LAGOM_ipc})

# The polkit agent must keep the password separate from the remember flag in
# sde-auth-dialog's output, drain SUCCESS/FAILURE before EOF, and isolate
# per-user cached passwords with TTL expiry.
add_sde_unit_test(polkit-dialog-output-test
    SOURCE PolkitDialogOutputTest.cpp
    EXTRA_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/../Tools/sde-polkit-agent/PolkitHelper.cpp")

# A large clipboard copy must not exit the application through the clipboard
# connection.
add_sde_test(clipboard-large-copy-test SOURCE ClipboardLargeCopyTest.cpp)

# Text-change accessibility notifications must not copy the whole document.
add_sde_test(accessibility-text-change-test SOURCE AccessibilityTextChangeTest.cpp)

# Types into a text box before and after the only keyboard is unplugged and a
# new one plugged in: LibWM must re-acquire wl_keyboard when the capability returns.
add_sde_test(libwm-keyboard-replug-test SOURCE KeyboardReplugTest.cpp)

# Server-decorated alpha windows (e.g. Terminal with background opacity < 255)
# must blend with what is behind the window rather than an opaque frame backing rect.
add_sde_test(libwm-window-opacity-test SOURCE WindowOpacityTest.cpp)

# Window::set_frameless() (e.g. Eyes -h and "Show Window Frame") must hide and
# restore the compositor's server-side frame over serenity_toplevel.set_frameless.
add_sde_test(libwm-window-frameless-test SOURCE WindowFramelessTest.cpp)

# One target for the whole group, so scripts/build-tests.sh is a one-liner.
get_property(SDE_TEST_TARGETS GLOBAL PROPERTY SDE_TEST_TARGETS)
add_custom_target(sde-tests DEPENDS ${SDE_TEST_TARGETS})

# The window manager's placement rules (WindowRules.h): pure functions, compiled
# from the compositor's own source, so the test and the compositor cannot drift
# apart. No compositor, no wlroots, no Wayland.
# A pure-logic unit test: AK and the file under test, without LibGUI. Linking
# LibGUI would pull in its static initialisers (the font database wants a
# resource root) for a test that has nothing to do with a GUI.
add_sde_unit_test(libwm-window-rules-test SOURCE WindowRulesTest.cpp
    EXTRA_SOURCES "${CMAKE_SOURCE_DIR}/Services/WindowServer/src/shell/WindowRules.cpp")
target_include_directories(libwm-window-rules-test PRIVATE
    "${CMAKE_SOURCE_DIR}/Services/WindowServer/src"
    "${CMAKE_SOURCE_DIR}/Services/WindowServer/src/shell")

# The config validation rules (ConfigRules.h): keybinding combos, output scales,
# booleans and the input ranges. The loader calls exactly these, so the schema in
# docs/14-r4.4-config.md is checked without starting a session.
add_sde_unit_test(libwm-config-rules-test SOURCE ConfigRulesTest.cpp
    EXTRA_SOURCES
        "${CMAKE_SOURCE_DIR}/Services/WindowServer/src/ConfigRules.cpp"
        "${CMAKE_SOURCE_DIR}/Services/WindowServer/src/unchecked/KeySymbols.cpp"
    LIBS xkbcommon)
target_include_directories(libwm-config-rules-test PRIVATE "${CMAKE_SOURCE_DIR}/Services/WindowServer/src")

# The Taskbar's applet area layout (AppletLayout.h): the configured order and the
# rectangle each applet gets. Pure, so the layout is checked without a Taskbar.
add_sde_unit_test(libwm-applet-layout-test SOURCE AppletLayoutTest.cpp
    EXTRA_SOURCES "${CMAKE_SOURCE_DIR}/Services/WindowServer/src/session/AppletLayout.cpp")
target_include_directories(libwm-applet-layout-test PRIVATE
    "${CMAKE_SOURCE_DIR}/Services/WindowServer/src"
    "${CMAKE_SOURCE_DIR}/Services/WindowServer/src/session")

# The session restore/lock policy (SessionPolicy.h): safe application ids and
# the fail-closed lock-loss decision.
add_sde_unit_test(libwm-session-policy-test SOURCE SessionPolicyTest.cpp
    EXTRA_SOURCES "${CMAKE_SOURCE_DIR}/Services/WindowServer/src/session/SessionPolicy.cpp")
target_include_directories(libwm-session-policy-test PRIVATE
    "${CMAKE_SOURCE_DIR}/Services/WindowServer/src"
    "${CMAKE_SOURCE_DIR}/Services/WindowServer/src/session")

# The compositor's startup-command splitter (StartupCommand.h).
add_sde_unit_test(libwm-startup-command-test SOURCE StartupCommandTest.cpp
    EXTRA_SOURCES "${CMAKE_SOURCE_DIR}/Services/WindowServer/src/shell/StartupCommand.cpp")
target_include_directories(libwm-startup-command-test PRIVATE
    "${CMAKE_SOURCE_DIR}/Services/WindowServer/src"
    "${CMAKE_SOURCE_DIR}/Services/WindowServer/src/shell")

# Shared portal/compositor validation rules (XDG::valid_app_id and friends).
add_sde_unit_test(libwm-xdg-validation-test SOURCE XdgValidationTest.cpp
    EXTRA_SOURCES "${CMAKE_SOURCE_DIR}/Libraries/LibXDG/Validation.cpp")
target_include_directories(libwm-xdg-validation-test PRIVATE "${CMAKE_SOURCE_DIR}/Libraries")

add_sde_unit_test(libwm-portal-policy-test SOURCE PortalPolicyTest.cpp
    EXTRA_SOURCES "${CMAKE_SOURCE_DIR}/Libraries/LibXDG/PortalPolicy.cpp")
target_include_directories(libwm-portal-policy-test PRIVATE "${CMAKE_SOURCE_DIR}/Libraries")

# WifiApplet's NetworkManager client (NetworkManagerClient.h), against
# Tools/mock-networkmanager on a private bus: actions, a slow, stuck, busy or
# restarting NetworkManager, a bus that drops or is late, and that the applet's
# thread never waits on any of it. Compiled from the applet's own source.
find_package(PkgConfig REQUIRED)
pkg_check_modules(DBUS REQUIRED dbus-1)
add_sde_unit_test(libwm-wifi-client-test SOURCE WifiClientTest.cpp
    EXTRA_SOURCES "${CMAKE_SOURCE_DIR}/Applets/WiFi/src/NetworkManagerClient.cpp"
    LIBS ${DBUS_LIBRARIES})
target_include_directories(libwm-wifi-client-test PRIVATE "${CMAKE_SOURCE_DIR}/Applets/WiFi/src" ${DBUS_INCLUDE_DIRS})
target_link_directories(libwm-wifi-client-test PRIVATE ${DBUS_LIBRARY_DIRS})

# LibXDG pure-logic unit tests (F1: BaseDirs + Autostart, F2: MIME + MimeApps + DesktopEntry, F3: IconTheme, F4: Trash, F5: RecentlyUsed + SoundTheme).
add_sde_unit_test(libwm-xdg-basedirs-test SOURCE XdgBaseDirsTest.cpp LIBS sde-xdg)
add_sde_unit_test(libwm-xdg-autostart-test SOURCE XdgAutostartTest.cpp LIBS sde-xdg)
add_sde_unit_test(libwm-xdg-mime-test SOURCE XdgMimeTest.cpp LIBS sde-xdg)

# sde-lock pure-logic unit tests: KeyInput, HiDPI LockRenderer layout, GECOS display name, cursor bitmap.
add_sde_unit_test(sde-lock-unit-test
    SOURCE LockUnitTest.cpp
    EXTRA_SOURCES
        "${CMAKE_SOURCE_DIR}/Tools/sde-lock/KeyInput.cpp"
        "${CMAKE_SOURCE_DIR}/Tools/sde-lock/LockScreen.cpp"
    LIBS ${LAGOM_gfx} xkbcommon)
add_sde_unit_test(libwm-xdg-icon-theme-test SOURCE XdgIconThemeTest.cpp LIBS sde-xdg)
add_sde_unit_test(libwm-xdg-trash-test SOURCE XdgTrashTest.cpp LIBS sde-xdg)
add_sde_unit_test(libwm-xdg-f5-test SOURCE XdgF5Test.cpp LIBS sde-xdg)
