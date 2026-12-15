# Serenity Desktop Environment: Code Quality, Security & Organization Review

**Date:** 2026-12-14
**Scope:** `serenity-desktop-environment` (`c10f284`), its `libgui-wayland` relationship (`aae894e`), and the packaging relationship (`cports` r27, Arch AUR recipes).
**Method:** read-only source review, targeted static searches, documentation/link checks and script audits. No code changes or new runtime exploits were produced for this review; prior `check-safecc.sh --scope sde` and lifetime-gate results are treated as the current baseline.

---

## 1. Executive summary

SDE is an unusually well-documented and evidence-driven desktop project. The engineering conventions, patch policy, testing harness and safecc boundary are stronger than most projects at this stage. The main risks are not in the memory-safety layer; they are in **permission and trust handling around the portals, session runtime isolation, and fail-open error paths in desktop-facing services**.

### Strengths

- **Clear architecture and patch discipline.** The split between `libgui-wayland` (framework/port), SDE (system side) and `patches/` (upstreamable changes) is documented and mostly followed. `patches/README.md` and `scripts/check-patches.sh` give the patch queue real ownership.
- **Good engineering conventions.** `AGENTS.md`, `docs/03-engineering-conventions.md` (D0–D8) and `docs/38-safecc-audit.md` make expectations explicit: Halcyon container builds, AK before `std::`, strict checked/unchecked boundaries, reproducible pins, and developer-only safecc.
- **Safe C++ boundary is real and enforceable.** The checked SDE layer passes with zero safety/allowlist diagnostics, and `scripts/check-unchecked-boundary.sh` prevents checked files from including raw Wayland/C headers. This is a sound approach for a codebase built on a C compositor library and SerenityOS C++ idioms.
- **Strong test infrastructure for a young desktop.** `scripts/lib/testlib.sh`, test tiers, headless isolation, fuzzing for WM/xdg-shell/layer/data-device/config, sanitizer/Valgrind runs, CI image caching, and a live-session guard are all substantial, practical investments.
- **Security-conscious details in several places.** `A11yManager` verifies the caller is the owner of `org.gnome.Orca.KeyboardMonitor` (`Services/WindowServer/src/unchecked/accessibility/A11yManager.cpp:161-165`). `sde-lock` disables core dumps/ptrace, wipes passwords, uses a dedicated PAM worker and has focused dialog-output tests. The portal's `Request.Close` cancellation path is tested. Documentation relative links checked clean (0 broken links across `docs/`, `README.md`, `patches/README.md`).

### Highest-priority risks

1. **Permission dialogs and choosers fail open** on helper crashes, malformed output, or cancellation in multiple portal paths (`Access`, `InputCapture`, `AppChooser`, `ScreenCast`, `PickColor`). A cancelled or failed prompt can become *allow*.
2. **ScreenCast, RemoteDesktop and non-interactive Screenshot have no explicit user-consent gate** in the backend, while they expose screen capture and synthetic input. If the frontend does not provide the consent UI (the impl portal model normally expects the backend to), any client can capture/inject without approval.
3. **Portal backend and PolicyKit agent trust any caller that can reach them.** The portal `Service` never checks the sender against `org.freedesktop.portal.Desktop`, and `sde-polkit-agent` accepts `BeginAuthentication`/`CancelAuthentication` from any bus peer.
4. **Session runtime paths fall back to shared, predictable `/tmp` locations**, most notably `/tmp/session/0` on Linux because `root_session_id()` is always `0`, and the session supervisor does not set `LIBWM_SESSION_DIR`. This is also a multi-user isolation problem, not just hygiene.
5. **The session lock is fail-open if the locker process crashes or disconnects.** The compositor clears `locked` on locker destruction without distinguishing an intentional unlock from abnormal client loss.
6. **Multiple `/tmp` fallbacks create predictable paths and symlink/pre-creation risks** for screenshots, state/secret files, sockets, PID/heartbeat files and session app directories.

---

## 2. Findings

### Summary table

| ID | Severity | Area | Finding |
|---|---|---|---|
| H1 | High | Portal permissions | Permission dialogs/choosers default to allow/first choice/full screen on malformed output or cancel |
| H2 | High | Portal privacy | ScreenCast, RemoteDesktop and non-interactive Screenshot lack explicit backend consent prompts |
| H3 | High | D-Bus trust | Portal backend and polkit agent do not authenticate callers |
| H4 | High | Session isolation | `/tmp/session/0` is shared/predictable; `LIBWM_SESSION_DIR` is not set in production |
| H5 | High | Temporary files | Unsafe `/tmp` fallbacks and predictable file/socket creation |
| H6 | High | Lock screen | Lock is released when the locker client exits unexpectedly; lock spawn handling is weak |
| M1 | Medium | Process management | `spawn_async()` leaves zombie children because `Process::disown()` is a no-op on Linux |
| M2 | Medium | Availability | Synchronous D-Bus/helper calls block the portal event loop; documented async model is partly untrue |
| M3 | Medium | Input/data validation | Secret storage permissions, USB legacy store injection, SaveFiles traversal and restore app-id handling |
| M4 | Medium | Command execution | Shell command strings and `system()` in idle/lock/session hooks; `atoi` timeout validation |
| M5 | Medium | Session scripts | `start-sde-session.sh` cleanup is skipped on nonzero exit; orphaned log-rotator; login-time auto-building |
| M6 | Medium | Safecc/static gates | Checked layer covers only 3 files; most policy code is in `unchecked/`; safecc doc revisions stale |
| M7 | Medium | Build/lint hygiene | Missing `.clang-format` despite conventions; warnings and ShellCheck advisory; missing SPDX headers |
| M8 | Medium | Packaging/docs | README/AUR release pins are stale versus Halcyon r27; stale patch commit links; unpublished framework pin |
| M9 | Medium | Organization | Monolithic portal files, duplicated spawn/autostart/state-dir helpers, flat 230+ script directory |
| L1 | Low | Robustness | Crash handler claims strict async-signal safety but uses non-guaranteed calls; smaller parser/UX issues |

---

### H1 — Permission dialogs and choosers fail open (High)

**Where:**
- `Tools/portal/backend.cpp:1140-1168` (`handle_access`)
- `Tools/portal/input-capture.cpp:269-311` (`parse_dialog_response`, `run_access_prompt`)
- `Tools/portal/backend.cpp:401-420` (`handle_appchooser`)
- `Tools/portal/screencast.cpp:1835-1842` (`parse_chosen_index`)
- `Tools/portal/backend.cpp:856-895` (`PickColor`) and `750-759` (`sample_png_color`)
- `Tools/portal/host.cpp:251-280` (`run_command_async`)

**Evidence:**

- `handle_access()` computes the response as
  `max(0, output->to_number<int>().value_or(0))`. Response `0` means **allowed**. `run_command_async()` delivers an `Optional<ByteString>` containing an empty/trimmed string whenever the helper reaches EOF, regardless of the helper's exit status; `null` is only produced on spawn failure or explicit `Request.Close`. A dialog that crashes, exits nonzero, prints diagnostics before its result (the Polkit dialog parser explicitly documents LibWM diagnostics on stdout as a real possibility), or prints malformed text therefore resolves to `0` — **allow**.
- `InputCapture::parse_dialog_response()` explicitly comments that “a non-numeric (or absent) response means 'allow'” and maps negatives to `0`. `run_access_prompt()` uses a synchronous `Core::command()` helper and accepts a zero exit code even with empty/malformed output. If `SDE_PORTAL_ACCESS_DIALOG` is unset, it returns `0` (allow), relying entirely on the compositor's `SDE_INPUT_CAPTURE=1` gate.
- `handle_appchooser()` maps `-1` (cancel, spawn failure, non-numeric output) to index `0` and replies `response_success` with the first offered app. Cancelling the chooser can therefore silently select the first application.
- `parse_chosen_index()` explicitly maps cancellation/no output to index `0`, which is **“Entire screen”** in `SelectSources` (`labels.append("Entire screen")`). Cancelling the ScreenCast picker shares the entire screen instead of cancelling.
- `PickColor`: cancel/non-numeric output gives `px = py = -1`; `sample_png_color()` clamps negative coordinates to the image center and returns success. Cancelling the colour picker returns the centre pixel as if selected.

**Why it matters:** These are user-consent boundaries. Error handling must preserve security state: a failed, cancelled or unparseable prompt must never become the permissive result. The current tests mostly use stubs that always print `0` and cover `Request.Close` (which happens to produce a null optional and pass), but they do not cover helper crash/nonzero/malformed output or chooser cancellation.

**Recommendation:**

1. Parse dialog results strictly: accept only exact `0` (allow) and `1` (deny); any other value/empty/malformed output is `Cancelled` or `OtherError`. Never use `value_or(0)` for a permission decision.
2. Include the helper's exit status in `AsyncCommand`'s callback; reject any nonzero/signalled exit as cancelled/error. Use a structured result type instead of ad-hoc `Optional<ByteString>`.
3. Make cancellation explicit in ScreenCast (`SelectSources` returns `Cancelled` and does not start capture), AppChooser (return `Cancelled`, not choice 0), and PickColor (return `Cancelled`, not centre pixel).
4. Make InputCapture `Start` use the asynchronous helper path like the other prompts, and decide whether “no dialog configured” should fail open; default to fail-closed unless an explicit documented policy allows it.
5. Add regression tests for: empty output, trailing/leading diagnostics, non-numeric output, negative values, nonzero exit, killed helper, and cancel for Access, USB, InputCapture, AppChooser, ScreenCast chooser and ColorPicker.

---

### H2 — ScreenCast/RemoteDesktop/Screenshot have no explicit consent gate (High)

**Where:**
- `Tools/portal/screencast.cpp:1959-2102` (`handle_screencast`)
- `Tools/portal/remote-desktop.cpp:456-552` (`handle_remote_desktop`, especially `Start`)
- `Tools/portal/backend.cpp:793-896` (`handle_screenshot`)
- `docs/15-xdg-desktop-portal-serenity.md` (implements these interfaces, but only InputCapture/USB document a prompt)
- `docs/17-input-capture.md:202-218` (InputCapture's explicit security model)

**Evidence:**

- `ScreenCast::SelectSources` only launches a chooser when `types & 2` (window sources) **and** `SDE_PORTAL_CHOOSER` is configured. The default session type is monitor (`session->types = 1`). `Start` captures the primary output and returns a PipeWire stream without any `AccessDialog` call. `restore_data` in `SelectSources` skips the chooser entirely.
- `RemoteDesktop::Start` sets up virtual pointer/keyboard and the paired stream, and `ConnectToEIS` hands out an EIS fd, with no user prompt or lockdown check in this backend.
- `Screenshot` non-interactive capture writes a PNG and returns its URI directly. `PickColor` captures and returns a pixel; its only “consent” is the colour picker UI, which is not an approval dialog.
- By contrast, `InputCapture::Start` calls `run_access_prompt()` and `Usb::AcquireDevices` refuses without `SDE_PORTAL_ACCESS_DIALOG` when policy is `ask`. That contrast suggests the missing prompts are omissions rather than a deliberate frontend-only design — but if the design does rely on the frontend, it is undocumented and implicit.

**Why it matters:** The freedesktop `org.freedesktop.impl.portal.*` backends are responsible for the user-facing selection/consent UI; the frontend routes calls. Without a backend prompt, screen capture and input injection can be granted to an application with no user interaction. Even if `xdg-desktop-portal` has additional policy on a given distro, relying on it silently is a dangerous configuration dependency.

**Recommendation:**

1. Add an explicit `AccessDialog` prompt for ScreenCast/RemoteDesktop (and decide policy for non-interactive Screenshot) unless a documented, verified frontend permission is guaranteed. Use the existing `SDE_PORTAL_ACCESS_DIALOG` seam and persist grants in the permission store keyed by the frontend-supplied app id.
2. Do not treat client-supplied `restore_data` as proof of consent by itself: it is a self-contained, unauthenticated blob. Keep the authoritative grant in the permission store/backend state and verify it against the current app id and session.
3. Ensure cancelling a source/session dialog returns `Cancelled` and tears down any capture/input session already created.
4. Add tests that request ScreenCast/RemoteDesktop with no remembered grant and verify a prompt is shown, denial/cancel leaves no active stream/EIS fd, and remembered grants are scoped to the app.

---

### H3 — Portal backend and polkit agent do not authenticate callers (High)

**Where:**
- `Tools/portal/dbus.cpp:917-1014` (`Service::filter`, `Service::handle_message`)
- `Tools/portal/backend.cpp:1050-1106` (`Secret`), `usb.cpp:173-251`, `remote-desktop.cpp:456-552`
- `Tools/sde-polkit-agent/main.cpp:321-382` (`handle_call`, `begin_authentication`, `cancel_authentication`)
- `Base/dbus-1/services/` and `Base/xdg-desktop-portal/` (service activation files only; no D-Bus policy)

**Evidence:**

- `Portal::Service` parses `MethodCall::sender()` (`Tools/portal/dbus.h:166`) and `A11yManager` uses it correctly, but the portal backend never checks it. Any peer that can address `org.freedesktop.impl.portal.desktop.serenity` can invoke `Secret.RetrieveSecret`, `Usb.AcquireDevices`, `DynamicLauncher.Launch`, `OpenURI`, `RemoteDesktop`, `InputCapture`, etc. and choose any `app_id` string. The frontend's sandboxing/bus filtering is the only boundary; the backend provides no defense in depth.
- `handle_request_close()` matches only the object path, not the sender that created the request. A peer that can guess/learn a request path can close another app's request.
- `sde-polkit-agent` serves `org.freedesktop.PolicyKit1.AuthenticationAgent` on the system bus under its unique name, but `handle_call()` accepts `BeginAuthentication`/`CancelAuthentication` from any sender. Any peer able to address that unique name can display a password prompt with attacker-controlled action/message/details, and `CancelAuthentication` accepts any cookie. The queue `m_queue` is unbounded and there is no rate limit, so repeated calls can grow memory/queue indefinitely.
- The portal backend's `Secret` implementation trusts the `app_id` argument directly (`backend.cpp:1070-1074`); the USB broker trusts the app id for grant lookup and persistence.

**Recommendation:**

1. Verify the caller on every sensitive call: resolve the well-known name (`org.freedesktop.portal.Desktop` for the portal backend; `org.freedesktop.PolicyKit1` for the polkit agent) with `GetNameOwner`, cache the owner plus `NameOwnerChanged`, and reject calls from any other unique name.
2. Record the request sender when a request object/path is created and require `Request.Close` to come from that sender (or its frontend). Do not allow path-only authorization.
3. Add system/session D-Bus policy files in packaging where applicable. For the polkit agent, require the caller to be the current polkitd owner and validate identities/cookies against the registered request context.
4. Bound and rate-limit polkit queue/requests, dialog helper concurrency and portal request/session counts. Validate `app_id` as a syntactically valid application id and reject control characters before using it in paths or flat files.
5. Add tests that call each sensitive interface from a second bus connection and assert `AccessDenied`.

---

### H4 — Session runtime directory is shared and predictable (`/tmp/session/0`) (High)

**Where:**
- `../libgui-wayland/serenity/Userland/Libraries/LibCore/SessionManagement.cpp:18-28` (`root_session_id()` returns `0` on non-Serenity)
- `../libgui-wayland/serenity/Userland/Libraries/LibCore/SessionManagement.cpp:55-74` (`parse_path_with_sid`, `create_session_temporary_directory_if_needed`)
- `Services/LaunchServer/src/main.cpp:76-95`
- `Services/WindowServer/src/unchecked/main.cpp:691-718`
- `scripts/start-sde-session.sh` (does not set `LIBWM_SESSION_DIR`)
- `scripts/sde-session.sh:288` (forwards it only if already set)
- `docs/07-systemserver-roles.md:124-130` (acknowledges `%sid` always `0`)

**Evidence:**

- On Linux, `root_session_id()` always returns `0`, so every `%sid` path resolves to `/tmp/session/0/...`. Every test sets `LIBWM_SESSION_DIR` via `scripts/lib/test-env.sh`/`scripts/lib/testlib.sh`, so the suite never exercises the production path.
- `LaunchServer` computes `/tmp/session/%sid/portal/launch` → `/tmp/session/0/portal/launch`, creates its parent with `Core::Directory::create(..., CreateDirectories::Yes)` (default mode), ignores `unlink()` failure, then listens. `LocalServer::listen()` does `fchmod(0600)` on the socket, which protects the socket inode, but the **parent directory path is predictable and shared** across users/sessions.
- A local user can pre-create `/tmp/session`/`/tmp/session/0` (or a symlink) with permissive ownership, causing another user's login to fail to create/bind, or placing the socket under an attacker-controlled directory where it can be unlinked/replaced. Multiple same-user sessions also share one socket path and can cross-connect.
- The WindowServer's fallback `/tmp/portal/wm` has the same class of issue when `XDG_RUNTIME_DIR` is unset, and `docs/07` notes the `/tmp/session/0` behavior without a mitigation.

**Recommendation:**

1. In `scripts/start-sde-session.sh`, export a private session directory under `$XDG_RUNTIME_DIR` (already required by the script), e.g. `LIBWM_SESSION_DIR="$XDG_RUNTIME_DIR/sde-session"`, create it with mode `0700`, and pass it to `sde-session.sh`, the compositor and all services. Do the same in the installed `sde-session` launcher path.
2. On the host, make `SessionManagement::parse_path_with_sid()` prefer `$XDG_RUNTIME_DIR` (or a per-user/session directory) instead of `/tmp/session/0`; ensure `create_session_temporary_directory_if_needed()` creates `0700` and verifies ownership.
3. In `LaunchServer`, `WindowServer` and `LocalServer::listen`: fail closed if the runtime directory is missing/untrusted instead of falling back to `/tmp`; create directories with `0700`; verify owner/mode with `lstat` or use `openat`/`O_NOFOLLOW`; do not blindly `unlink()`/bind a path you do not own.
4. Add an explicit multi-user/multi-session isolation test and ensure production start scripts set the same environment as tests.

---

### H5 — Unsafe `/tmp` fallbacks and predictable temporary files (High)

**Where:**
- `Tools/portal/host.cpp:52-73` (`runtime_dir()`, `state_file()`)
- `Tools/portal/backend.cpp:351-377` (`write_autostart`), `459-490` (`materialize_fd`), `737-745` (`save_png`), `793-896` (`handle_screenshot`)
- `Tools/portal/settings-portal.cpp:47-57`
- `Tools/portal/global-shortcuts.cpp:46-60`, `241-253`
- `Tools/portal/screencast.cpp:1929-1947`
- `Services/WindowServer/src/unchecked/session/SessionManager.cpp:364-400`
- `scripts/sde-session.sh:58-63, 211-217, 534-542, 582-595`
- `Services/WindowServer/src/unchecked/main.cpp:696-718`

**Evidence:**

- `host.cpp::runtime_dir()` returns `/tmp` when `XDG_RUNTIME_DIR` is missing or empty. `state_file()` falls back to `/tmp/sde`, calls `mkdir(base, 0700)` and ignores its result; it does not verify the directory is owned by the user or not a symlink.
- `handle_screenshot()` builds `$runtime/sde-screenshot-<pid>.png` / `sde-pickcolor-<pid>.png` and `Screenshot::capture_png()`/`save_png()` open with `Write | Truncate` (default `Core::File` creation mode, no `O_NOFOLLOW`/`O_EXCL`, no explicit `0600`). With the `/tmp` fallback this is a predictable path; local users can pre-create a symlink or read screenshots left behind. Screenshot files are never cleaned up.
- `materialize_fd()` uses `mkstemp` in `$TMPDIR` or `/tmp` (good 0600 creation) but **never unlinks** the materialized `sde-openfile-XXXXXX` file. Documents passed through `OpenURI.OpenFile` remain in `/tmp` after the app is done with them.
- `write_autostart()` falls back to `/tmp/autostart` and creates a predictable `.desktop` path; `settings-portal.cpp` reads `/tmp/sde-theme`; `global-shortcuts.cpp` creates `/tmp/sde-global-shortcuts.fifo`; `screencast_state_path()` falls back to `/tmp`; `sde-session.sh` falls back to `/tmp` for heartbeat/PID/watchdog/session-bin/app-bin paths; `SessionManager` falls back to `/tmp/sde-session-apps`.
- Several of these calls use `mkdir` without checking `EEXIST` ownership or symlink status; several open/write files with `O_TRUNC`/default mode. The session supervisor normally has `XDG_RUNTIME_DIR`, but D-Bus activation, nested/dev launches, tests and misconfigured sessions can reach the fallbacks.

**Recommendation:**

1. Treat `XDG_RUNTIME_DIR` (and `XDG_CONFIG_HOME`/`HOME` for state) as required for session services, or create a private `0700` directory with `mkdtemp` under `TMPDIR`/`/tmp` and hold it for the service lifetime. Never use a fixed `/tmp/sde`/`/tmp/autostart`/`/tmp/sde-theme` path.
2. Centralize state/runtime path resolution in one helper/library rather than duplicating `state_file`/`state_directory` logic in `host.cpp`, `screencast.cpp`, `SessionManager.cpp`, `Config.cpp`, `sde-session.sh` and `LaunchServer`.
3. Create files with `O_CREAT|O_EXCL|O_NOFOLLOW` (or `mkstemp`/`openat` in a verified directory), `fchmod(0600)` as needed, and unlink temporary materialized files after opening/returning the URI. Clean up screenshot files on session end or when superseded.
4. Verify existing directories are owned by the current uid and have safe modes before writing; fail closed on suspicious state/runtime directories.
5. Add tests that launch services with `XDG_RUNTIME_DIR`/`HOME` unset and pre-created `/tmp` paths/symlinks.

---

### H6 — Session lock fails open when the locker exits/crashes (High)

**Where:**
- `Services/WindowServer/src/unchecked/session/SessionLock.cpp:24-37` (`spawn_lock_client`)
- `Services/WindowServer/src/unchecked/session/SessionLock.cpp:160-183` (`session_lock_unlock`, `session_lock_destroy`)
- `scripts/start-sde-session.sh:193-195`
- `scripts/sde-session.sh:219-235`
- `scripts/install-session.sh:95-99`

**Evidence:**

- `spawn_lock_client()` forks and runs `execl("/bin/sh", "/bin/sh", "-c", command, ...)` using `SDE_LOCK_CMD` (default `swaylock`). It does not check `fork() < 0`, does not report/exec failure, and does not reap the child.
- `session_lock_destroy()` runs when the `wlr_session_lock_v1` object is destroyed. It removes listeners, sets `server.lock.locked = false`, and refreshes idle inhibition. It does not distinguish the normal `unlock` event from the locker client disconnecting/crashing. If `sde-lock` (or `swaylock`) dies while locked, the compositor drops the lock state and exposes the session again instead of keeping the session obscured and starting a fallback/recovery locker.
- Source checkout inconsistency: `start-sde-session.sh` exports `SDE_LOCK_CMD="${SDE_LOCK_CMD:-swaylock}"` before starting `sde-session.sh`, so `sde-session.sh`'s preference for a built native `sde-lock` is never reached; the dev/install scripts still warn only about `swaylock`. Packaged launchers point `SDE_LOCK_CMD` at `sde-lock`, so source and installed behavior differ.

**Recommendation:**

1. Keep the session locked on locker destruction unless an explicit `unlock` request was received. On abnormal locker exit, keep output blank/lock surfaces handled by a fallback locker or relaunch the configured locker; never clear `locked` solely because the client vanished. Add a state distinguishing `locking`, `locked`, `unlocking`, `locker-lost`.
2. Check `fork`/spawn failure and detect exec failure (e.g. `posix_spawn` error pipe); use an argv-based lock command where possible and reserve `/bin/sh -c` for explicitly documented shell hooks. Reap the locker and DPMS helper children.
3. Fix lock-command precedence so source builds use the native `sde-lock` when available and installed/dev scripts agree; update `install-session.sh`.
4. Add a lock test that kills the locker while `--no-unlock` (the existing `lock-test` has a no-unlock mode) and asserts the session remains locked / covered.

---

### M1 — Zombie helper processes from `spawn_async()` / `Process::disown()` (Medium)

**Where:**
- `Tools/portal/host.cpp:332-353` (`spawn_async`)
- `Tools/sde-lock/main.cpp:101-108` (`set_display_power`)
- `../libgui-wayland/serenity/Userland/Libraries/LibCore/Process.cpp:416-428`
- `../libgui-wayland/serenity/Userland/Libraries/LibCore/Process.h:77-80`

**Evidence:**

- On Linux, `Core::Process::disown()` is a FIXME no-op: it clears `m_should_disown` and returns success without reaping/detaching (`#ifdef AK_OS_SERENITY` branch only). `Process::~Process()` calls `disown()`.
- `Portal::spawn_async()` spawns openers, notifiers, launcher helpers and the inhibit seam then calls `(void)process.disown()`. The portal backend is long-running; each exited helper remains a zombie until the backend exits. `sde-lock::set_display_power()` has the same pattern.
- This also makes `spawn_async()` unable to report whether the child later executed successfully; it only knows `spawn()` returned.

**Recommendation:** Fix `Core::Process::disown()` on Linux (or add an explicit reaper) using `waitpid(WNOHANG)`/pidfd or double-fork with a reaper; in `Tools/portal/host.cpp`, reuse the existing `AsyncCommand` reaping machinery for fire-and-forget helpers. Add a test that spawns and exits many helpers and verifies no zombie children accumulate (`ps`/`waitpid(-1, WNOHANG)` or `/proc/<pid>/stat` state).

---

### M2 — Synchronous operations block the portal event loop (Medium)

**Where:**
- `Tools/portal/input-capture.cpp:286-312` (`run_access_prompt` uses `Core::command`)
- `Tools/portal/permission-store.cpp:54-183` (blocking `send_with_reply_and_block`, up to 1s per lookup/set/delete)
- `Tools/portal/inhibit.cpp:98-143` (blocking logind `Inhibit`, up to 1s per flag)
- `Tools/portal/backend.cpp:900-921` (`collect_printers` runs `lpstat`)
- `docs/15-xdg-desktop-portal-serenity.md:350-359` claims all dialogs async and only `lpstat` is synchronous

**Evidence:** `InputCapture::Start` runs the Access dialog synchronously through `Core::command` inside a D-Bus method handler, so the portal backend cannot process any other request while the prompt is open. The permission-store client opens a private connection and performs blocking calls per USB request; `Inhibit` blocks on logind per flag. The docs statement that every dialog except `lpstat` is asynchronous is inaccurate for InputCapture.

**Recommendation:** Use the existing asynchronous helper/`DeferredReply` path for InputCapture; move permission-store/logind calls to an async connection or a worker with timeouts, and cache lookups where sensible. Keep the event loop non-blocking under a hung D-Bus peer/helper. Update `docs/15` and add a variant of the existing “another portal call answered while dialog open” test for InputCapture and USB/permission-store latency.

---

### M3 — Input/data validation and secret-storage hygiene (Medium)

**Where:**
- `Tools/portal/backend.cpp:1050-1106` (`Secret`)
- `Tools/portal/usb.cpp:62-104` (`usb-permissions` flat-file fallback)
- `Tools/portal/backend.cpp:713-720` (`SaveFiles` URI construction)
- `Services/WindowServer/src/unchecked/session/SessionManager.cpp:373-400` and `scripts/sde-session.sh:376-393` (restore app ids)

**Evidence:**

- `Secret` stores each app's 64-byte secret in a plain file under `secrets/`. `sanitized_app_id()` only replaces `/` and `\`; directory creation ignores existing ownership/mode, and file open has no explicit `0600`/`O_NOFOLLOW`. App ids containing `.`/`..`, unusual characters or path-like content are not rejected, and the file format/threat model is not documented beyond “stable per-app secret”.
- The USB legacy fallback writes `<app_id>\t<device_id>\t<writable>\n` and parses it by splitting tabs/newlines. `app_id` and `device_id` originate from D-Bus and are not escaped/validated; a crafted id can corrupt or inject records. `Core::File::open` also has no explicit `0600` or symlink protection.
- `SaveFiles` constructs returned URIs as `<chosen-dir>/<save_files_names[i]>` without requiring each supplied name to be a single path component; `../` names can escape the chosen directory in the returned `file://` URIs. The frontend/consumers may then treat the outside path as the selected save location.
- `SessionManager::update_running_apps()` writes raw xdg-shell `app_id` strings to `session-apps`; `sde-session.sh` reads lines and executes `$APP_BIN/$id` if executable, otherwise `command -v "$id"`. A client-controlled app id containing `/`, `..`, newlines or command-name collisions can manipulate restore behavior or persist an unintended launch across compositor restarts. (This is same-user code execution, but it violates the assumption that restored entries come from trusted desktop entry ids.)

**Recommendation:**

1. Define and enforce a strict application-id format (single safe filename component, no dot components, length limit, no control characters/newlines). Use it consistently for Secret, USB permission files, restore data and frontend-supplied `app_id`.
2. Create secrets/permission files with `0600`, directories with `0700`, and open with `O_NOFOLLOW`/`O_EXCL` where appropriate; consider using the system keyring/encrypted storage or explicitly document that portal secrets are plaintext-at-rest for this backend.
3. Reject path separators and dot components in `SaveFiles` names; normalise and verify the final path remains within the chosen directory.
4. In session restore, store/parse record-oriented data safely, validate ids against an allowlist of installed desktop entry ids/app directory entries, and never interpret arbitrary app-id strings as paths or PATH-resolved commands.
5. Add malformed-id tests for Secret/USB/restore/SaveFiles.

---

### M4 — Shell command strings and idle command handling (Medium)

**Where:**
- `Tools/sde-idle.c:43-62`, `97-121` (`system()`, `atoi`, fixed 64-array)
- `Services/WindowServer/src/unchecked/session/SessionLock.cpp:24-37`
- `Services/WindowServer/src/unchecked/main.cpp:405-446` (`spawn_startup_command`)
- `scripts/sde-sleep.sh:28-50` (`setsid sh -c "$*"`)
- `scripts/sde-session.sh:90-125` (`eval` in `apply_session_setting`; `sh -c` in fallback autostart)
- `Tools/portal/backend.cpp:109-151` (`feed_fd_to_shell` with `SDE_PORTAL_PRINT_CMD`)

**Evidence:**

- `sde-idle` parses `timeout <seconds> <command>` with `atoi()`: negative values, overflow and non-numeric strings become `0` or a huge unsigned timeout; no range check occurs. Commands run through `system()` (`/bin/sh -c`), the status is discarded, and the call **blocks the Wayland event loop** until the command exits. For `sde-lock`/`swaylock` that means idle processing is blocked for the entire lock duration, and a hung command stalls the daemon; `SDE_LOCK_CMD` is passed through `sh -c` by the compositor as well.
- `sde-session.sh` uses `eval "[ -n \"\${$var+x}\" ]"` even though the variable name comes from a fixed case list; this is unnecessary eval. Its fallback autostart parser runs `setsid sh -c "$cmd"` on a raw `Exec=` line, which is a second autostart implementation with different semantics (does not handle `OnlyShowIn`, `NotShowIn`, `TryExec`, `Path`, `Terminal`, quoting/field-code rules correctly) and executes shell syntax in desktop entries.
- `sde-sleep.sh` also runs lock/hook commands via `setsid sh -c "$*"`.

**Recommendation:** Validate numeric arguments with `strtoul`/range checks; spawn commands as argv (`posix_spawnp`/`Process::spawn`) rather than `/bin/sh -c` for the normal case, keeping shell expansion only for explicitly documented hook settings. Use non-blocking child handling/reaping in `sde-idle` (or run commands detached with an async reaper) so the compositor connection stays responsive. Remove `eval` from session config parsing, delete or share the fallback autostart implementation, and share one spawn helper between `sde-open`, `sde-autostart`, and portal helpers.

---

### M5 — Session supervisor/startup script lifecycle issues (Medium)

**Where:**
- `scripts/start-sde-session.sh:15, 34-71, 380-407`
- `scripts/sde-session.sh:48, 219-238, 534-596, 739-748`
- `scripts/install-session.sh`
- `scripts/install-sde.sh`

**Evidence:**

- `start-sde-session.sh` sets `set -euo pipefail` and then does `wait "$SUPERVISOR_PID"` followed by `status=$?`. If the supervisor exits nonzero (e.g. safe mode gives up with `exit 1`), `set -e` terminates the script at `wait` before the subsequent `kill` cleanup of LaunchServer, ImageDecoder, Portal, Notifications and Polkit agent. There is no `EXIT` trap to guarantee cleanup.
- When stdout is not a terminal (display-manager login), the script starts a background log-rotator subshell (`44-71`) that holds a FIFO fd open (`exec 9<>"$log_fifo"`) and loops forever; it is never tracked/killed, so it can survive the session or hold resources until the whole session cgroup is torn down.
- `sde-session.sh` only uses `set -u` and automatically invokes build scripts at login when services/Taskbar/tools are missing (`session_service_binary`, `build-services.sh`, `build-taskbar.sh`, `build-tools.sh`, `build-tools.sh` in `start-sde-session`). That is useful for a developer checkout but surprising and slow/unsafe for a packaged session (network/build dependencies at login, output suppressed). Build-on-demand belongs in an explicit developer launcher, not the production session entry.
- State-directory resolution is duplicated in `sde-session.sh`, `host.cpp`, `screencast.cpp`, `SessionManager.cpp`, `Config.cpp`, `LaunchServer` and `settings-portal.cpp`; fallbacks differ (`HOME`, `/tmp`, `$XDG_CONFIG_HOME/sde`, `$SDE_STATE_DIR`). This drift is how a missing env var silently selects a shared `/tmp` path.

**Recommendation:** Add an `EXIT`/`INT`/`TERM` trap in `start-sde-session.sh` that kills and reaps all service PIDs, use `wait "$SUPERVISOR_PID" || status=$?`, and track/kill the log-rotator child. Set `SDE_STATE_DIR`, `XDG_RUNTIME_DIR`, `LIBWM_SESSION_DIR` and the app bin dir explicitly before launching services. Remove build-on-demand from the installed session path (keep it in `start-sde-nested.sh`/dev launcher). Consolidate state/runtime path resolution in one helper and test the varying-environment cases.

---

### M6 — safecc/static-analysis coverage and documentation freshness (Medium)

**Where:**
- `Services/WindowServer/src/unchecked/` (most compositor policy)
- `docs/38-safecc-audit.md:5, 143-161, 223-229`
- `scripts/check-safecc.sh`

**Evidence:**

- The strict `--scope sde` check is clean, but the checked layer consists of only three pure policy files: `ConfigRules.cpp`, `WindowRules.cpp`, `AppletLayout.cpp`. The compositor main loop, shell protocols, input, outputs, accessibility, session management, session lock, portals and tools remain in `src/unchecked/` or outside the checked compile database. The gate is real but currently evidences a narrow slice; the name “safecc audit: Wayland server and LibGUI” can overstate coverage if readers do not note the scope section.
- `docs/38` lists revisions `686e3a6`/`6a0029d` while current repository heads are `c10f284`/`aae894e`; it marks the audit complete, and says the rest stays in `src/unchecked/` “until it is ported”. Update the record with current revisions and an explicit remaining-unchecked rationale/roadmap.

**Recommendation:** Keep the strict gate, but define a migration target for policy-heavy code (especially permission/dialog decisions, window rules, layout, configuration validation, sandbox-boundary parsing) and move pure/testable functions into checked files with unit tests. Expand sanitizer/fuzz coverage to portal D-Bus parsing and policy decisions. Refresh `docs/38` revisions and state the exact checked-file list automatically from the script/report.

---

### M7 — Build/lint hygiene is weaker than the documented conventions (Medium)

**Where:**
- `docs/03-engineering-conventions.md:127-140` mentions `.clang-format`; repository has no `.clang-format`
- `.github/workflows/ci.yml:45-52` (Bash syntax gate, ShellCheck advisory `continue-on-error: true`, `-S error`)
- `CMakeLists.txt`, per-component `CMakeLists.txt`
- `scripts/*.sh`, `Tests/`

**Evidence:**

- No `.clang-format`, `.editorconfig` or `.shellcheckrc` is present despite D3 referencing `.clang-format` (clang-format 20+).
- Most targets do not enable `-Wall -Wextra`; only some tools/tests do. Warnings are not gated in CI. There is no compile-warning budget or `-Werror` for SDE targets.
- CI ShellCheck is explicitly advisory and limited to `-S error`; in a 24k-line shell surface, warnings and portability issues are not caught. We found 11 session/helper scripts without `set -euo pipefail` (some are intentionally sourced helpers, but `sde-session.sh` and service supervisors are also in that list), 19 `run-*-test.sh` scripts that neither source `testlib.sh` nor contain a literal `trap`, and 29 scripts duplicating `eval "$2"` check helpers.
- 11 source/header/test files lack SPDX headers (including `Tools/sde-screenshot.c`, `Libraries/LibSerenitySystem/{Profiling.h,SerenitySystem.h}`, `Libraries/Compat/WindowServer/Window.h`, `Tests/VtHistoryTest.cpp`, `Tests/VtHyperlinkTest.cpp`).

**Recommendation:** Add `.clang-format` matching upstream SerenityOS style and a CI formatting check (at least on changed files). Enable consistent `-Wall -Wextra` (with targeted suppressions) and treat new warnings as errors. Promote ShellCheck to gating with `-S warning`/a checked baseline; remove `eval`-based check helpers in favor of `testlib.sh` functions; standardize strict mode and cleanup traps in scripts. Add SPDX headers to the remaining tracked sources.

---

### M8 — Packaging and release metadata have drifted (Medium)

**Where:**
- `README.md:27-48, 82-90` (Arch v0.1.0 packages only)
- `Meta/packaging/aur/serenity-lagom-git/PKGBUILD` (source pin `libgui-wayland` `40112fc0…`; SDE `v0.1.0`)
- `Meta/packaging/aur/serenity-desktop-environment-git/PKGBUILD` (`pkgver=r578…`, source `v0.1.0`)
- `../cports/halcyon-extra/serenity-lagom/template.py` (r27 pins `aae894e`, `c10f284`, `38aac4d0`)
- `patches/README.md:23-25` (links to old fork commits `f4656609`, `8ad8bb45`; current `jmalcolm137/serenity` `fixes` tip is `c2d56bf915` after rebase)
- `.github/workflows/ci.yml:78-95`, `.github/workflows/ci-image.yml:55-58`, `Meta/CI/Containerfile:84` (`Meta/framework-revision` referenced, but file absent)
- `docs/33-launch-release-checklist.md`, `docs/13-native-session-and-aur-packaging.md`, `docs/38-safecc-audit.md`

**Evidence:**

- The repository README still directs users to the v0.1.0 Arch release and `pacman -U` packages, while current work is packaged as Halcyon `serenity-lagom`/`serenity-desktop`/`serenity-apps` r27 with different pins. There is no in-repo Halcyon install section or pointer to `cports`.
- The AUR `PKGBUILD`s retain old pins (`libgui-wayland` commit `40112fc…`, `serenity-desktop-environment` tag `v0.1.0`, `pkgver=r578…`) that do not match the current cports r27 pins or current repository heads.
- `patches/README.md` commits `f4656609`/`8ad8bb45` are absent from the current fork history after the rebase/force-push (the `fixes` branch tip is `c2d56bf915`); the status table points readers at unreachable commits.
- `Meta/framework-revision` is absent, so CI image builds resolve `libgui-wayland` `main` dynamically (`git ls-remote`) rather than building from an SDE-pinned framework revision; this weakens reproducibility and means the image-freshness model checks against a moving branch. The workflows also list `Meta/framework-revision` as a path trigger/dependency.

**Recommendation:** Decide the supported distribution story (Halcyon primary, Arch optional/legacy) and document both in README, with current commands and bisect/known-limitations pointers. Generate or validate package pins from one release manifest (cports + AUR + README), add a release/pin consistency test, and pin `Meta/framework-revision` (or a similar manifest) for reproducible CI/release builds. Update `patches/README.md` links to current fork commits or stable branch URLs; refresh or archive `docs/33`/`docs/13` as historical release/plan records.

---

### M9 — Code and script organization (Medium)

**Where:**
- `Tools/portal/backend.cpp` (1397 lines), `Tools/portal/screencast.cpp` (2485 lines), `Tools/portal/dbus.cpp` (1039 lines)
- `Applets/WiFi/src/NetworkManagerClient.cpp` (1450 lines), `WifiPopup.cpp` (1137 lines), `Services/WindowServer/src/unchecked/main.cpp` (905 lines), `services/.../WindowManager.cpp` (1265 lines)
- `scripts/` (230+ files, ~24.8k lines of shell; 172 `run-*-test.sh`, 25 build wrappers)
- duplicate logic: `Tools/sde-open/main.cpp` vs `Tools/sde-autostart/main.cpp` fork/setsid/exec; `sde-session.sh` fallback autostart vs `sde-autostart`; state-dir resolution in 5+ places; many `eval`/custom `check()` implementations

**Evidence:**

- `backend.cpp` registers and implements ~20 portal interfaces in one file with environment seams and policy logic interleaved; `screencast.cpp` mixes Wayland capture, PipeWire, DMA-BUF, D-Bus handlers and restore-data parsing in one 2.5k-line translation unit with global state. This makes security review and unit testing harder (there are no unit tests for portal D-Bus/policy parsing, only shell-driven integration tests).
- `sde-open` and `sde-autostart` duplicate the same fork/setsid/stdio/chdir/exec sequence; both ignore some failures and report nothing when exec later fails. The session fallback autostart reimplements a subset of `sde-autostart` differently.
- The `scripts/` directory is flat with 172 test drivers alongside session, build, packaging and maintenance scripts; `testlib.sh` is a good foundation but many scripts still hand-roll `check()`/`eval`.

**Recommendation:** Split portal policy/validation from transport/framework code (e.g., pure functions for dialog-result parsing, permission decisions, restore-data verification, app-id validation) so they can be unit-tested under `Tests/`. Extract shared spawn and state-path helpers used by open/autostart/portal/session. Group scripts under clear subdirectories (or at least add a `scripts/README.md` index and stable aliases) and migrate custom assertions to `testlib.sh`; keep `run-*-test.sh` entry points if docs depend on them. Do not perform this as a broad refactor without tests; add characterization tests first, especially around the fail-open cases in H1.

---

### L1 — Lower-priority robustness notes (Low)

- **Crash handler:** `Services/WindowServer/src/unchecked/main.cpp:511-560` claims async-signal-safe calls, but `strlen`, `backtrace`, `signal`/`raise` are not all guaranteed async-signal-safe; `backtrace` can allocate/take locks in a crash context. Pre-open the crash log fd when safe, use `sigaction`, and keep the signal handler to `write`/`_exit`/`raise` (or report via a helper/core dump). Also the crash log open uses `0644` and follows symlinks; use `0600`/`O_NOFOLLOW` in a verified directory.
- **`sde-screenshot.c`:** reports success after `fopen` failure? `buffer_handle_ready` sets `s_done = 1` even when `fopen` fails, so `main` can return 0 without writing output. `sde-dpms` ignores errors from output power protocol; `sde-idle` logs command status nowhere.
- **LibXDG parsing:** `DesktopEntry` parser trims values (losing leading/trailing spaces in names), does not implement all Desktop Entry string escapes/localized keys, and `%f`/`%u` URI handling has limited encoding; low standards-compliance debt, covered partially by `XdgMimeTest`. `sde-open`/`sde-autostart` don't report child exec failure.
- **ScreenCast/RemoteDesktop resource limits:** `handle_wallpaper` decodes caller-supplied images without explicit pixel/dimension caps; notification icon decoding limits dimensions for `image-data` but `load_icon_path` loads arbitrary files with LibGfx; consider central image-size and input-size limits.
- **`sde-idle`** static 64-timeout cap and lack of validation; see M4.
- **No test for `docs/03` conventions drift:** docs mention `Dialogs` without `Auth`; `docs/03:145` says `src/LibSerenitySystem` while actual path is `Libraries/LibSerenitySystem`; `docs/26:1` says “140+ test scripts” while 172 exist; `docs/15` lacks a status/date header like newer docs; `docs/15:350-359` overstates async dialog coverage. Add a docs index/front-matter convention and lightweight checks for links/references (links currently pass) and code-path references where practical.
- **Test script audit:** 19 `run-*-test.sh` scripts neither source `testlib.sh` nor contain `trap`; some are trivial unit tests that do not need cleanup, but scripts that start clients/compositors should be audited against D8.

---

## 3. Recommended improvement order

### Immediate (security correctness, small focused changes)

1. **Fix H1 fail-open parsing/exit handling** and add regression tests for malformed/crash/cancel in every dialog/chooser.
2. **Add explicit consent gates for ScreenCast/RemoteDesktop/Screenshot** (H2) and verify `restore_data` is not a consent bypass.
3. **Authenticate portal/polkit D-Bus callers** (H3), validate `app_id`, and add policy/bounds.
4. **Move production session runtime paths into `$XDG_RUNTIME_DIR`** (H4) and remove `/tmp` fallbacks / unsafe predictable files (H5).
5. **Make session lock fail-closed on locker loss** (H6) and fix lock-command precedence.

### Near term (stability and hygiene)

6. Fix `Process::disown()`/reaping (M1), make portal dialogs/helpers async and propagate exit status (M2).
7. Harden input validation and secret/permission file handling (M3); validate restore app ids and SaveFiles names.
8. Fix `start-sde-session.sh` cleanup and remove build-on-demand from production startup (M5); consolidate env/state helpers.
9. Turn ShellCheck/warnings into real gates, add `.clang-format`, add missing SPDX headers, and promote test helpers to `testlib.sh` (M7).
10. Add a single release pin manifest and refresh README/AUR/patch links/docs (M8).

### Medium/long term (structure and assurance)

11. Split portal policy/validation into testable modules; add D-Bus/portal fuzzing and unit tests (M9/M6).
12. Expand the safecc checked layer from three pure files to policy/validation modules, with an explicit migration list; update `docs/38`.
13. Add a docs index and status/date/owner front matter; archive historical plans/checklists rather than leaving them indistinguishable from current design docs.
14. Revisit the script directory layout after adding an index and shared assertion helpers; avoid churn that breaks documented stable entry points.

---

## 4. Suggested test additions

- **Portal parsing/policy unit tests:** exact allow/deny/cancel/malformed/diagnostics/nonzero-exit/killed-helper cases for Access, InputCapture, USB, AppChooser, ScreenCast chooser, ColorPicker and FileChooser SaveFiles names.
- **D-Bus authorization tests:** second connection to portal backend and polkit agent must get `AccessDenied` for sensitive calls and `Request.Close` on another sender's handle; malformed app ids rejected.
- **Session isolation tests:** two users/sessions cannot share `/tmp/session/0`; `LIBWM_SESSION_DIR` is set by production start; runtime/state dirs are `0700` and ownership checked; missing env vars fail or use private temp dirs.
- **Consent tests:** ScreenCast/RemoteDesktop/Screenshot without remembered grant requires prompt; deny/cancel yields no active stream/input/EIS fd; remembered grant is scoped to app and revocable.
- **Lock resilience test:** kill the locker while locked; assert screen stays covered and a fallback/relock path runs; verify failed exec is reported and no zombie remains.
- **Process lifecycle test:** repeated `spawn_async()` helpers do not accumulate zombies; session supervisor cleanup runs when it exits nonzero.
- **Lint/static checks:** clang-format, `-Wall -Wextra`, ShellCheck warning/error gate, docs/pin consistency check for packaging releases.
