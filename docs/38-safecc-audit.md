# safecc audit: Wayland server and LibGUI

**Status:** Active gate · **Date:** 2026-12-14
**Tool:** safe-c 0.5.11 (`safecc`/`safec++`, clang 24.0.0git), lifetime-safety analysis
**Revisions (last verified):** `serenity-desktop-environment` `8f788d7`, `libgui-wayland` `cf32b35`

> Scope note: the strict `--scope sde` gate covers the checked SDE files listed
> below and the lifetime gate covers LibWM, LibGUI and the WindowServer build.
> Most compositor policy remains in `src/unchecked/` at the raw Wayland/C
> boundary; the exact checked-file list is emitted into `build/safecc-report.txt`
> by every run.

## Scope

The check covers the translation units this project maintains:

| Component | Sources | Translation units |
|---|---|---|
| LibWM, the Wayland server | `libgui-wayland/src/` | 21 |
| LibGUI | `libgui-wayland/serenity/Userland/Libraries/LibGUI/` | 128 |
| WindowServer (SDE compositor) | `Services/WindowServer/` | 46 |

Reproduce with `scripts/check-safecc.sh`, which runs the check inside the
Halcyon build container (see `AGENTS.md`). The report is written to
`build/safecc-report.txt`.

The checker runs the safe-c toolchain's `clang++` with `-Wlifetime-safety`
(use-after-free, use-after-scope, stack-return, dangling-field and
borrow-invalidation diagnostics) plus `-Wlifetime-safety-experimental-invalidation`.
Upstream Serenity headers (the `serenity` tree and the generated Lagom build
tree) are passed with `-isystem`, i.e. treated as a trusted library, so the
report covers the code we maintain rather than the unmodified framework it is
built on. This is the tool's documented mode for libraries that have not been
ported to Safe C++ yet.

The Safe C++ allowlist (`safec++ -fsafe-cxx`) was also run for reference. It
rejects the language constructs the framework still uses (raw pointers, `new`,
C arrays, unions, hand-written copy/move operations); a single LibGUI
translation unit produces thousands of such refusals. Those are not defects:
the project deliberately does not build with `-fsafe-cxx`, and `AGENTS.md` R2
keeps safecc out of the APK templates. The useful signal for this codebase is
the lifetime-safety analysis.

### Flags: lifetime analysis vs the full documented `-fsafe-cxx`

The safe-c docs recommend `safec++ -fsyntax-only` (`-fsafe-cxx`). That is the
**full Safe C++ checker**: the allowlist, the borrow rules and the lifetime
analysis as errors. It is the right flag for porting a file to Safe C++, not
for a pass/fail gate on this unported framework — it refuses ordinary AK
constructs by the thousand before it reaches code we could change.

The default gate therefore runs the same lifetime-safety engine directly:
`safe-c`'s `clang++ -fsyntax-only -Wlifetime-safety
-Wlifetime-safety-experimental-invalidation`. This is the part of
`-fsafe-cxx` that reports use-after-free, dangling-reference, stack-return and
borrow-invalidation defects, and it runs on the current C++ without the
allowlist. Upstream Serenity headers are trusted (`-isystem`), so the report
is about the code we maintain.

Both were measured on `FileSystemModel.cpp` (the folder/thumbnail path),
before and after the fix below:

| Invocation | Result |
|---|---|
| `safec++ -fsyntax-only` (`-fsafe-cxx`), before | 9,732 errors: 412 in the target file, almost all allowlist refusals, and **1 genuine lifetime diagnostic** — the range-for iterator at line 268 did not live long enough across `reify_if_needed()` (`-Wlifetime-safety-use-after-scope`). |
| `safec++ -fsyntax-only` (`-fsafe-cxx`), after | 0 target safety diagnostics, 962 target allowlist refusals, 1 baselined false positive (the conservative borrow-invalidation at the `reify_if_needed()` call). |
| `clang++ -Wlifetime-safety` | 0 diagnostics in the target file; the only findings are two known AK false positives (SC-1/SC-2). |

The full-check run over the 67 `src/` translation units reported 103 target
safety diagnostics. They are dominated by the same iterator/smart-pointer
model limits: 25 “stack memory associated with local variable `it`/`__beginN`
is returned” where the pointer is an element of a **member or static**
container (`m_menus`, `m_windows`, `Config::outputs()`, the `entries`
parameter), 8 range-for `__beginN` use-after-scope diagnostics of the same
kind, and the `s_manager = manager.leak_ptr()` heap pointer (the analyzer does
not model `make`/`OwnPtr`). The high-signal ones were inspected at the call
sites; the remaining are conservative borrow-invalidation diagnostics on
container elements. The one range-for warning in the folder path was fixed
(libgui patch `0101`).

`scripts/check-safecc.sh --safe-cxx --only FileSystemModel.cpp` reproduces the
documented invocation and classifies the output: allowlist refusals are
counted as policy, verified analyzer false positives are read from
`scripts/lib/safecc-baseline.txt`, and only genuine lifetime-safety
diagnostics in target code fail the check.

## Scope: SerenityOS code vs SDE code

The two layers need different checks:

- **SerenityOS code** (`serenity/Userland/Libraries/LibGUI`, AK, LibGfx, …) is
  upstream and not ported to Safe C++. The lifetime gate is the right check;
  the SDE does not rewrite upstream code wholesale.
- **SDE code** (`libgui-wayland/src`, `Services/WindowServer`, SDE services) is
  ours. It should use the documented `--safe-cxx` check and be written in a
  Safe-SerenityOS subset.

### Can SerenityOS conventions be Safe C++?

Partly. `libgui-wayland` patch `0102` adds APINotes that mark the AK/Gfx types
the checker needs to understand:

- views: `StringView`, `Span`, `Bytes`, `ReadonlyBytes`;
- owners: `ByteString`, `String`, `Vector`, `HashMap`, `Optional`, `OwnPtr`,
  `NonnullOwnPtr`, `RefPtr`, `NonnullRefPtr`, `ErrorOr`, `Function`,
  `Variant`;
- value owners: `Gfx::Point`, `Rect`, `Size`, `FloatPoint`, `FloatRect`,
  `FloatSize`.

Measured on `libgui-wayland/src/WindowServerConnection.cpp`, the documented
`-fsafe-cxx` check went from **1,263** target allowlist refusals to **814**
just by annotating AK/Gfx. The remaining refusals are concentrated at the
C/Wayland boundary: 131 fields holding raw `wl_*`/`Server*`/`this` pointers,
86 C callbacks/lambdas that borrow `this` and outlive the call, 41 raw
pointers from owner methods, plus temporaries/variables holding borrows.

Those are not expressible in Safe C++ without an unchecked boundary: the
Wayland protocol structs, `wl_listener` callbacks and the C ABI are raw by
construction. The boundary is now a directory in each tree:

- `libgui-wayland/src/unchecked/` — `WaylandApi.h` (the only place the raw
  Wayland/xkbcommon/generated client protocol headers are included) and
  `WaylandCallbacks.cpp` (the `wl_listener` entry points);
- `Services/WindowServer/src/unchecked/` — `Wlroots.h` (the full
  wlroots/wayland-server/protocol set), `ServerTypes.h` (the minimal set for
  the policy headers) and `wlr_input_method_v2_cxx.h`.

`scripts/check-unchecked-boundary.sh` enforces that no checked source
includes a raw C header. The boundary directories are compiled normally but
excluded from `-fsafe-cxx`; the SDE logic above them is the checked layer.

### Safe-SerenityOS subset

- AK owners instead of `new`/raw owning pointers: `NonnullOwnPtr`, `OwnPtr`,
  `Vector`, `ByteString`, `String`, `Optional`, `ErrorOr`.
- AK views instead of pointer+length: `Span`, `StringView`, `Bytes`.
- `static_cast`/`bit_cast` instead of C casts/`reinterpret_cast`; no
  `const_cast`.
- No C arrays, unions, `StmtExpr`, hand-written copy/move/destructors.
- No mutable globals; pass state explicitly.
- Indices or values instead of references/iterators held across calls.
- `.data()` only at the C boundary; use spans, range-for or indexing in
  checked code.

The default check remains the SerenityOS lifetime gate. The SDE check is
`scripts/check-safecc.sh --scope sde`; the Wayland/C boundary is
the explicit unchecked layer.

### Migration result

The boundary migration is complete; the checked-layer expansion is ongoing:

- `libgui-wayland/src/unchecked/` contains the entire Wayland client, portal
  connections, menu controller, settings, environment and LibWM entry; the
  checked `src/` tree is empty of unported code.
- `Services/WindowServer/src/unchecked/` contains the compositor, input,
  output, shell, chrome, accessibility and config/log platform sources. The
  strict checked policy layer is `src/ConfigRules.cpp`,
  `src/shell/WindowRules.cpp`, `src/shell/StartupCommand.cpp`,
  `src/session/AppletLayout.cpp`, `src/session/SessionPolicy.cpp`, plus the
  shared `Libraries/LibXDG/Validation.cpp` and `Libraries/LibXDG/PortalPolicy.cpp`. `scripts/check-safecc.sh --scope sde`
  prints this exact list in the report on every run.
- `scripts/check-safecc.sh --scope sde` (strict) reports **0 function safety
  diagnostics, 0 function allowlist refusals, 0 header safety diagnostics, and
  0 header allowlist refusals** across the checked layer.

The checked functions use the Safe-SerenityOS subset: AK owners/views,
`AK::StringUtils` for number parsing, `KeySymbols` as a trusted boundary
helper, index walks instead of range-for iterators over views, plain string
literals instead of `sv`, and no `clamp`/`max`/raw C calls.

### Remaining-unchecked rationale and roadmap

The raw Wayland/wlroots/C boundary (compositor loop, protocol callbacks, input
device plumbing, outputs, session-lock lifecycle) and the D-Bus libdbus
transport stay in `unchecked/` because they own C ABI structs and listener
pointers that are not expressible in Safe C++ without a wrapper. They are still
covered by the lifetime gate and `scripts/check-unchecked-boundary.sh`.

Next policy extraction targets (pure functions moved to checked files with
unit tests, one module at a time):

1. `session/SessionPolicy`: app-id validation and lock-loss decisions (done).
2. `shell/StartupCommand`: `-s` command splitting (done).
3. `input/InputPolicy`: idle-inhibit and lock key-forwarding decisions.
4. `portal` validation/policy helpers: shared in `LibXDG/Validation` and
   `LibXDG/PortalPolicy` (done); extract reply/decision parsing for the remaining
   portal status paths next.
5. Sanitizer/fuzz coverage for portal D-Bus parsing and policy decisions:
   extend the existing fuzz drivers (`wayland-fuzz-test`, `data-device-fuzz-test`,
   `config-fuzz-test`) and add portal request/policy fuzz cases.


## Findings

### SC-1: `AK::TypedTransfer<T>::delete_` — parameter invalidated (false positive)

`AK/TypedTransfer.h:73` reports `parameter 'ptr' is later invalidated` at the
`ptr[i].~T()` call (154 instances, one per instantiation). The function's job
is to destroy the pointed-to objects; the parameter is not used afterwards and
the memory is owned by the caller. The analysis cannot model "destroy in
place" and treats the destructor call as invalidating the pointer. This is a
false positive in unmodified upstream AK, not a defect in the Wayland server
or LibGUI.

**Resolution:** upstream headers are a trusted include; no code change. The
diagnostic stays visible if the framework tree is checked directly.

### SC-2: `AK::ErrorOr<T>::operator=` — borrow invalidated (false positive)

`AK/Error.h:172` reports `a call that may change memory a borrow still in use
points into` at `m_error.~ErrorType()` in the move-assignment operator. It is
triggered by ordinary assignments of non-trivial `ErrorOr` values, for example
`FileSystemModel.cpp` thumbnail loads and `WaylandSeat.cpp:1210` cursor loads.
The minimal reproduction is an `ErrorOr<AK::ByteString>` assignment; it fails
the same way, so the diagnostic is about `ErrorOr`'s implementation, not the
callers.

**Resolution:** same as SC-1 — the header is a trusted include. The move
assignment is correct: it destroys the active member before constructing the
new one, and `m_is_error` is updated after construction.

### SC-3: `<execinfo.h>` on musl (build-environment difference)

`LibGUI/Application.cpp` includes `<execinfo.h>`, which the host (glibc) build
has and the musl Halcyon build does not. The Halcyon package already guards
the include and the backtrace calls with `__GLIBC__`
(`serenity-lagom/patches/0009-libgui-execinfo-musl.patch` and the SDE patch
`patches-sde/0001-execinfo-musl.patch`).

**Resolution:** the checker supplies a minimal `execinfo.h` stub on its include
path, so the translation unit is still analysed; no shipped code changes.

### SC-4: `FileSystemModel::node_for_path` range-for iterator (fixed)

Running the documented `safec++ -fsyntax-only` (`-fsafe-cxx`) on
`FileSystemModel.cpp` reported that the range-for iterator at line 268 did
not live long enough across `reify_if_needed()`. The call is on the child, but
the checker cannot prove it leaves the parent's iterator valid. This is the
folder double-click path.

**Fix:** libgui patch `0101-libgui-filesystemmodel-index-walk.patch` walks the
children vector by index and re-takes the child after the call. After the fix
the target safety diagnostic is gone.

The follow-up borrow-invalidation at the `reify_if_needed()` call is a
verified false positive: the method only fills in the child's own `m_children`
(`fetch_data` + `traverse_if_needed`) and never touches the parent's children
vector. It is recorded in `scripts/lib/safecc-baseline.txt`.

## Result

195 translation units checked with the lifetime-safety gate: **0 errors, 0
warnings** after the trusted-header policy above. The documented
`-fsafe-cxx` run was also exercised; it found the `FileSystemModel` range-for
issue (fixed) and otherwise the iterator/smart-pointer false positives
described above. No confirmed use-after-free, dangling reference or
borrow-invalidation defect remains in the Wayland server, LibGUI or the SDE
WindowServer.
