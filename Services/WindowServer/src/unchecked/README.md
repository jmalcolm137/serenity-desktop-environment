# The unchecked Wayland/C boundary (compositor)

`Services/WindowServer/src/unchecked/` is the only place the compositor sees
the raw Wayland/wlroots C API.

## Contract

- Only files here may include `<wayland-server…>`, `<wlr/…>`,
  `<xkbcommon/…>`, `<linux/input…>`, `<drm_fourcc.h>` or a generated
  `*-server-protocol.h`.
- `Wlroots.h` is the full boundary header for files that wire the compositor
  to wlroots. `ServerTypes.h` is the minimal set the policy headers
  (`Model.h` and the state headers) need.
- `wlr_input_method_v2_cxx.h` is the boundary wrapper for the one wlroots
  header that cannot be parsed as C++ (`delete` is a member name).
- Policy modules include `unchecked/ServerTypes.h`; only the platform/wiring
  files include `unchecked/Wlroots.h`. The checked SDE logic must not include
  either directly; it works with the compositor's own model types.
- This directory is not checked with safecc's `-fsafe-cxx`; it is the trusted
  C layer the Safe-SerenityOS code above it calls.

## Enforcing it

`scripts/check-unchecked-boundary.sh` fails when a source outside
`src/unchecked/` includes a raw Wayland/C header.

## Migrating

The remaining boundary work is to move the `wl_listener` callback
implementations and the raw `wl_*`/`wlr_*` fields out of the policy modules:
keep the C structs and callbacks in this directory, expose ids/handles and
checked methods, and let the checked code hold those instead.
