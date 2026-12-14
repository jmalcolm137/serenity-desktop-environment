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

safecc is **not** a build or runtime dependency. The APK templates
(`serenity-lagom`, `serenity-desktop`, `serenity-apps`) build with the
distribution's normal clang/LLVM. Do not add `safec` to a template's
`depends`/`makedepends`, and do not ship binaries built with `-fsafe-cxx`.
The checker is used during development only; the released packages stay
buildable with the normal toolchain.
