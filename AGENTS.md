# Agent rules

These rules apply to every change in this repository and to the sibling
`libgui-wayland` checkout. They are binding for humans and coding agents alike.

## R1: Work inside a Halcyon Linux container

All Serenity Desktop Environment work — configuring, building, testing,
profiling, running the checker and building packages — happens inside a Halcyon
Linux container. The host is only for editing files and driving `podman`; never
compile, test or package SDE code on the host.

The container is the Halcyon package build container: the `cbuild` build root
that produces the `halcyon-core`/`halcyon-extra` APKs. It is a Halcyon/Chimera
userland with the target toolchain, so a result there is the result Halcyon
users get. Run it rootless, with both checkouts mounted at their host paths so
the CMake compile databases remain valid:

```sh
podman run --rm -it \
    -v "$HOME/Projects/serenity-desktop-environment:$HOME/Projects/serenity-desktop-environment" \
    -v "$HOME/Projects/libgui-wayland:$HOME/Projects/libgui-wayland" \
    --rootfs "$HOME/Projects/cports/bldroot" /bin/bash
```

`scripts/check-safecc.sh` re-execs itself in that container automatically. The
Halcyon runtime image (`localhost/halcyon-linux:0.1.30`, imported from the SDE
live rootfs) is for session-level tests that need the installed desktop, not
for builds.

## R2: safecc is the development-time checker

`safecc`/`safec++` from the Halcyon `safec` package are the development-time
memory-safety checker for the SDE and `libgui-wayland`. Use the Safe C/C++
compiler's lifetime-safety analysis on the Wayland server and LibGUI
translation units:

```sh
scripts/check-safecc.sh
```

`scripts/check-safecc.sh` runs `clang++ -Wlifetime-safety` from the safe-c
toolchain over the `src/` and `LibGUI` compile databases and reports
use-after-free, dangling-reference, stack-return and borrow-invalidation
diagnostics. Treat its output as a gate: fix genuine findings before pushing.

Use the checks by layer:

- **SerenityOS code** (`serenity/Userland/Libraries/LibGUI`, AK, LibGfx, …):
  the lifetime gate (`scripts/check-safecc.sh`). It is upstream code that is
  not ported to Safe C++; do not rewrite it wholesale.
- **SDE code** (`libgui-wayland/src`, `Services/WindowServer`, SDE services):
  the documented `safec++ -fsyntax-only` (`-fsafe-cxx`) check:
  `scripts/check-safecc.sh --scope sde`. It is strict: both checked **headers**
  and checked **functions** (`.h` and `.cpp` outside `src/unchecked/`) must
  pass with zero safety diagnostics and zero allowlist refusals; any diagnostic
  in either a checked header or a checked function fails the gate. Write
  checked headers and functions in the Safe-SerenityOS subset: AK
  owners (`Vector`, `ByteString`, `Optional`, `NonnullOwnPtr`, `ErrorOr`) and
  views (`Span`, `StringView`) instead of `new`/raw owning pointers/
  pointer+length, `static_cast` instead of C casts, no `const_cast`, C arrays,
  unions or mutable globals, and indices/values instead of references held
  across calls. The AK/Gfx APINotes (`libgui-wayland` patch 0102) tell the
  checker which AK types are owners and which are views; patch 0103 marks the
  `sv` literal and `insertion_sort` comparator trusted.
- **The Wayland/C boundary** (raw `wl_*` pointers, `wl_listener` callbacks,
  C ABI structs) cannot be Safe C++ by construction. Keep it in
  `libgui-wayland/src/unchecked/` and
  `Services/WindowServer/src/unchecked/`, compiled without `-fsafe-cxx`, and
  expose a checked interface to the SDE logic above it.
  `scripts/check-unchecked-boundary.sh` fails if a checked source includes a
  raw Wayland/C header.

safecc is **not** a build or runtime dependency. The APK templates
(`serenity-lagom`, `serenity-desktop`, `serenity-apps`) build with the
distribution's normal clang/LLVM. Do not add `safec` to a template's
`depends`/`makedepends`, and do not ship binaries built with `-fsafe-cxx`.
The checker is used during development only; the released packages stay
buildable with the normal toolchain.

## R3: AK and the SerenityOS libraries before the C++ standard library

safecc's suggested fixes often use the C++ standard library (`std::vector`,
`std::string`, `std::span`, `std::optional`, `std::unique_ptr`, …). This
project does not use those where SerenityOS already provides the facility:
use AK and the SerenityOS libraries (`Vector`, `ByteString`/`String`,
`Span`, `Optional`, `NonnullOwnPtr`/`OwnPtr`, `RefPtr`/`NonnullRefPtr`,
`ErrorOr`, `HashMap`, …) and the conventions in
`docs/03-engineering-conventions.md` D1/D3/D6.

When a safecc finding suggests a standard-library rewrite, translate the
suggestion to the SerenityOS equivalent and keep the safety property that the
suggestion was about (owned instead of borrowed, bounded instead of raw,
checked instead of unchecked). Do not introduce `std::` types into SDE or
LibGUI code that deliberately uses AK.

## R4: Halcyon musl tracks the latest stable mimalloc

The Halcyon build of musl — `cports` `main/musl` on the `halcyon` branch, the
libc the SDE packages build and run against — must always use the latest
**stable** mimalloc release. Check `microsoft/mimalloc` before any musl change
or cports refresh, update `_mimalloc_ver`/`sha256`/`pkgrel`, and rebase the
3.x libc integration. Never accept an upstream refresh that downgrades it:
the 2026-12 refresh moved it from 3.6.1 to 2.5.5, and it is now 3.7.2. The
full procedure, including the patch set and the verification build, is in
`cports/AGENTS.md`.
