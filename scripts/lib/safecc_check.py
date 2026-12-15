#!/usr/bin/env python3
"""Run the safe-c lifetime-safety check over the Wayland server and LibGUI.

This is the engine behind scripts/check-safecc.sh. It reads the Lagom and SDE
compile databases, rewrites each command for the safe-c toolchain, and checks
the translation units we maintain in one of two modes:

* default: `clang++ -fsyntax-only -Wlifetime-safety` — the lifetime analysis
  from the safe-c toolchain, without the Safe C++ allowlist. This is the gate
  for the unported framework: it can run on the current C++ and reports real
  use-after-free / dangling / borrow diagnostics.
* `--safe-cxx`: the documented `safec++ -fsyntax-only` (`-fsafe-cxx`) run.
  The allowlist refuses the framework's unported constructs in bulk, so the
  output is classified into allowlist refusals versus genuine safety
  diagnostics and only the latter fail the check.

Upstream Serenity headers (the `serenity` tree and the generated Lagom build
tree) are included with -isystem, i.e. treated as a trusted library. The
checker therefore reports diagnostics in our own code, not in the unmodified
framework headers it is built on. That mirrors the tool's own guidance for
libraries that have not been ported to Safe C++ yet.
"""

import argparse
import json
import os
import re
import shlex
import subprocess
import sys
import tempfile
from collections import Counter
from concurrent.futures import ThreadPoolExecutor

DIAGNOSTIC = re.compile(r"^(?P<file>[^:\n]+):(?P<line>\d+):(?P<col>\d+): (?P<kind>warning|error): (?P<message>.*)$")

# Genuine lifetime-safety diagnostics. Allowlist refusals ("is not allowed in
# Safe C++", "temporary of a class that holds a borrow", ...) are policy, not
# defects, and are counted separately in --safe-cxx mode.
SAFETY_MESSAGE = re.compile(
    r"does not live long enough|use.?after|dangling|is later invalidated|"
    r"borrow still in use|used after it was moved|stack memory associated|"
    r"returning reference to local temporary object|outlives",
    re.IGNORECASE,
)

EXECINFO_STUB = """\
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
int backtrace(void**, int);
char** backtrace_symbols(void* const*, int);
void backtrace_symbols_fd(void* const*, int, int);
#ifdef __cplusplus
}
#endif
"""

DROP_WITH_VALUE = {"-o", "-MF", "-MT", "-MQ"}


def parser():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--sde-root", required=True)
    p.add_argument("--libgui-root", required=True)
    p.add_argument("--libgui-db", required=True)
    p.add_argument("--sde-db", required=True)
    p.add_argument("--compiler", default=None)
    p.add_argument("--jobs", type=int, default=os.cpu_count() or 1)
    p.add_argument("--report", default="")
    p.add_argument("--verbose", action="store_true")
    p.add_argument(
        "--safe-cxx",
        action="store_true",
        help="run the documented safec++ -fsyntax-only (-fsafe-cxx) and classify allowlist refusals",
    )
    p.add_argument(
        "--scope",
        choices=["serenity", "sde"],
        default="serenity",
        help="serenity: upstream LibGUI with the lifetime gate; sde: the checked SDE layer with --safe-cxx, strict",
    )
    p.add_argument("--only", default="", help="only translation units whose path contains this substring")
    p.add_argument(
        "--baseline",
        default="",
        help="safe-cxx: file with verified false positives, lines of path-substring|message-substring",
    )
    return p


def is_target_libgui(path, libgui_root):
    if "/src/test/" in path or "/src/unchecked/" in path:
        return False
    return path.startswith(libgui_root + "/serenity/Userland/Libraries/LibGUI/")


def is_sde_libgui(path, libgui_root):
    if "/src/test/" in path or "/src/unchecked/" in path:
        return False
    return path.startswith(libgui_root + "/src/")


# Pure, shared validation/policy modules outside WindowServer that are also part
# of the strict checked SDE layer.
CHECKED_SDE_SHARED = {
    "Libraries/LibXDG/Validation.cpp",
    "Libraries/LibXDG/PortalPolicy.cpp",
}


def is_target_sde(path, sde_root):
    if "/src/unchecked/" in path:
        return False
    if path.startswith(sde_root + "/") and os.path.relpath(path, sde_root) in CHECKED_SDE_SHARED:
        return True
    return path.startswith(sde_root + "/Services/WindowServer/")


def checked_file_label(path, libgui_root, sde_root):
    if path.startswith(libgui_root + "/"):
        return "libgui-wayland/" + os.path.relpath(path, libgui_root)
    if path.startswith(sde_root + "/"):
        return "serenity-desktop-environment/" + os.path.relpath(path, sde_root)
    return path


def append_checked_files(report, jobs, libgui_root, sde_root):
    report.append(f"safecc: checked files ({len(jobs)}):")
    for label in sorted(checked_file_label(job["file"], libgui_root, sde_root) for job in jobs):
        report.append(f"safecc:   {label}")


def trusted_include(path, libgui_root, sde_root="", safe_cxx=False):
    if path.startswith(libgui_root + "/serenity") or path.startswith(libgui_root + "/build/lagom"):
        return True
    # Only the explicit src/unchecked boundary directories are trusted system
    # headers for -fsafe-cxx; checked SDE headers and sources must both pass
    # the safecc checks cleanly.
    if safe_cxx and "/src/unchecked" in path:
        return True
    return False


def rewrite_command(entry, compiler, libgui_root, compat_dir, safe_cxx=False, sde_root=""):
    args = shlex.split(entry["command"])
    if not args:
        return None
    args[0] = compiler

    out = []
    skip = False
    for arg in args:
        if skip:
            skip = False
            continue
        if arg in DROP_WITH_VALUE:
            skip = True
            continue
        if arg == "-c" or arg.startswith("-MD") or arg.startswith("-MMD"):
            continue
        if arg.startswith("-o") and len(arg) > 2:
            continue
        if arg == "-Werror" or arg.startswith("-Werror="):
            continue
        if arg == "-fdiagnostics-color=always":
            arg = "-fdiagnostics-color=never"
        out.append(arg)

    # Rewrite -I to -isystem for the trusted framework headers. Both the
    # joined (-Ipath) and split (-I path) spellings occur in the databases.
    rewritten = []
    i = 0
    while i < len(out):
        arg = out[i]
        if arg == "-I" and i + 1 < len(out):
            path = out[i + 1]
            rewritten.append("-isystem" if trusted_include(path, libgui_root, sde_root, safe_cxx) else "-I")
            rewritten.append(path)
            i += 2
            continue
        if arg.startswith("-I") and len(arg) > 2:
            path = arg[2:]
            rewritten.append(("-isystem" if trusted_include(path, libgui_root, sde_root, safe_cxx) else "-I") + path)
            i += 1
            continue
        rewritten.append(arg)
        i += 1

    rewritten += [
        "-fsyntax-only",
        "-isystem",
        compat_dir,
        "-Wno-user-defined-literals",
        "-Wno-unused-private-field",
        "-Wno-unused-command-line-argument",
        "-Wno-unknown-warning-option",
    ]
    if safe_cxx:
        # The safec++ wrapper adds -fsafe-cxx; keep every diagnostic so the
        # borrow checker's findings are not cut off by the default 20-error cap.
        rewritten += ["-ferror-limit=0", "-fapinotes", "-D__SAFE_CXX__"]
    else:
        rewritten += ["-Wlifetime-safety", "-Wlifetime-safety-experimental-invalidation"]
    return rewritten


def collect(db_path, selector, root):
    jobs = []
    with open(db_path) as handle:
        database = json.load(handle)
    for entry in database:
        # The compile database may predate a source move; only check files that
        # still exist in the current tree.
        if os.path.exists(entry["file"]) and selector(entry["file"], root):
            jobs.append(entry)
    return jobs


def load_baseline(path):
    """Read `path-substring|message-substring` entries for verified false positives."""
    entries = []
    if path and os.path.exists(path):
        with open(path) as handle:
            for line in handle:
                line = line.strip()
                if not line or line.startswith("#"):
                    continue
                path_part, _, message_part = line.partition("|")
                if path_part and message_part:
                    entries.append((path_part, message_part))
    return entries


def run(job, compiler, libgui_root, compat_dir, safe_cxx=False, sde_root=""):
    args = rewrite_command(job, compiler, libgui_root, compat_dir, safe_cxx, sde_root)
    if args is None:
        return job, 2, "no command line\n"
    try:
        completed = subprocess.run(args, cwd=job["directory"], capture_output=True, text=True, timeout=1800)
    except subprocess.TimeoutExpired:
        return job, 124, "safecc: timed out\n"
    return job, completed.returncode, completed.stdout + completed.stderr


def main():
    options = parser().parse_args()
    if not os.path.exists(options.libgui_db):
        sys.exit(f"check-safecc: no compile database at {options.libgui_db}; build the Lagom tree first")
    if not os.path.exists(options.sde_db):
        sys.exit(f"check-safecc: no compile database at {options.sde_db}; build the SDE first")

    compiler = options.compiler or ("/usr/bin/safec++" if (options.safe_cxx or options.scope == "sde") else "/usr/lib/safe-c/bin/clang++")
    safe_cxx = options.safe_cxx or options.scope == "sde"
    strict = options.scope == "sde"
    baseline_path = options.baseline or os.path.join(options.sde_root, "scripts/lib/safecc-baseline.txt")
    baseline = load_baseline(baseline_path)

    if options.scope == "sde":
        collected = collect(options.libgui_db, is_sde_libgui, options.libgui_root)
        collected += collect(options.sde_db, is_target_sde, options.sde_root)
    else:
        collected = collect(options.libgui_db, is_target_libgui, options.libgui_root)
    # A source compiled for both the compositor and a unit test appears twice in
    # the compile databases; check each translation unit once.
    jobs = []
    seen_files = set()
    for job in collected:
        real = os.path.realpath(job["file"])
        if real in seen_files:
            continue
        seen_files.add(real)
        jobs.append(job)
    if options.only:
        jobs = [job for job in jobs if options.only in job["file"]]
    if not jobs:
        sys.exit("check-safecc: the compile databases contain no target translation units")

    compat_dir = tempfile.mkdtemp(prefix="safecc-compat-")
    with open(os.path.join(compat_dir, "execinfo.h"), "w") as handle:
        handle.write(EXECINFO_STUB)

    results = []
    with ThreadPoolExecutor(max_workers=max(1, options.jobs)) as pool:
        for result in pool.map(lambda job: run(job, compiler, options.libgui_root, compat_dir, safe_cxx, options.sde_root), jobs):
            results.append(result)

    findings = []
    failures = []
    for job, returncode, output in results:
        for line in output.splitlines():
            match = DIAGNOSTIC.match(line)
            if not match:
                continue
            findings.append(
                (match.group("file"), int(match.group("line")), match.group("kind"), match.group("message"), job["file"])
            )
        if returncode not in (0, 1) and "error:" not in output:
            failures.append((job["file"], returncode, output[-2000:]))

    findings.sort()
    report = []

    if options.safe_cxx or safe_cxx:
        target_safety = []
        baselined = []
        target_policy = []
        headers = []
        for path, line, kind, message, unit in findings:
            target = is_sde_libgui(path, options.libgui_root) or is_target_sde(path, options.sde_root) or is_target_libgui(path, options.libgui_root)
            if not target:
                headers.append((path, line, kind, message, unit))
            elif SAFETY_MESSAGE.search(message):
                if any(path_part in path and message_part in message for path_part, message_part in baseline):
                    baselined.append((path, line, kind, message, unit))
                else:
                    target_safety.append((path, line, kind, message, unit))
            else:
                target_policy.append((path, line, kind, message, unit))

        def is_main(item):
            return os.path.realpath(item[0]) == os.path.realpath(item[4])

        main_safety = [item for item in target_safety if is_main(item)]
        header_safety = [item for item in target_safety if not is_main(item)]
        main_policy = [item for item in target_policy if is_main(item)]
        header_policy = [item for item in target_policy if not is_main(item)]

        report.append(
            f"safecc: {len(jobs)} translation units checked with safec++ -fsyntax-only (-fsafe-cxx)"
            + (" [strict]" if strict else "")
        )
        report.append(
            f"safecc: {len(main_safety)} function safety diagnostics, {len(main_policy)} function allowlist refusals, "
            f"{len(header_safety)} header safety diagnostics, {len(header_policy)} header allowlist refusals, "
            f"{len(baselined)} baselined false positives"
        )
        if main_policy:
            report.append("safecc: top function allowlist refusals (policy, not defects):")
            for message, count in Counter(item[3] for item in main_policy).most_common(10):
                report.append(f"safecc:   {count}x {message}")
            report.append("safecc: refusals by translation unit:")
            for unit, count in Counter(item[4] for item in main_policy).most_common(20):
                report.append(f"safecc:   {count}x {unit}")
            if options.verbose:
                for path, line, kind, message, unit in main_policy:
                    report.append(f"{path}:{line}: {kind}: {message}")
        for path, line, kind, message, unit in main_safety:
            report.append(f"{path}:{line}: {kind}: {message}")
        for path, line, kind, message, unit in baselined:
            report.append(f"baselined: {path}:{line}: {kind}: {message}")
        if header_safety or header_policy:
            report.append(
                f"safecc: checked headers: {len(header_safety)} safety, {len(header_policy)} policy diagnostics"
            )
            for path, line, kind, message, unit in header_safety + header_policy:
                report.append(f"checked header: {path}:{line}: {kind}: {message}")
        for path, returncode, output in failures:
            report.append(f"{path}: checker failed with exit {returncode}\n{output}")
        append_checked_files(report, jobs, options.libgui_root, options.sde_root)

        text = "\n".join(report) + "\n"
        if options.verbose or main_safety or main_policy or header_safety or header_policy or failures:
            sys.stdout.write(text)
        if options.report:
            with open(options.report, "w") as handle:
                handle.write(text)
            print(f"safecc: report written to {options.report}")
        return 1 if main_safety or header_safety or (strict and (main_policy or header_policy)) or failures else 0

    report.append(f"safecc: {len(jobs)} translation units checked")
    report.append(f"safecc: {sum(1 for _, _, kind, _, _ in findings if kind == 'error')} errors, "
                  f"{sum(1 for _, _, kind, _, _ in findings if kind == 'warning')} warnings")

    for path, line, kind, message, unit in findings:
        report.append(f"{path}:{line}: {kind}: {message}")

    for path, returncode, output in failures:
        report.append(f"{path}: checker failed with exit {returncode}\n{output}")
    append_checked_files(report, jobs, options.libgui_root, options.sde_root)

    text = "\n".join(report) + "\n"
    if options.verbose or findings or failures:
        sys.stdout.write(text)
    if options.report:
        with open(options.report, "w") as handle:
            handle.write(text)
        print(f"safecc: report written to {options.report}")

    return 1 if findings or failures else 0


if __name__ == "__main__":
    sys.exit(main())
