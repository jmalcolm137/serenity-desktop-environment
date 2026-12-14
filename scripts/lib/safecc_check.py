#!/usr/bin/env python3
"""Run the safe-c lifetime-safety check over the Wayland server and LibGUI.

This is the engine behind scripts/check-safecc.sh. It reads the Lagom and SDE
compile databases, rewrites each command for the safe-c toolchain's clang++,
and runs `-fsyntax-only -Wlifetime-safety` on the translation units we maintain.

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
from concurrent.futures import ThreadPoolExecutor

DIAGNOSTIC = re.compile(r"^(?P<file>[^:\n]+):(?P<line>\d+):(?P<col>\d+): (?P<kind>warning|error): (?P<message>.*)$")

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
    p.add_argument("--compiler", default="/usr/lib/safe-c/bin/clang++")
    p.add_argument("--jobs", type=int, default=os.cpu_count() or 1)
    p.add_argument("--report", default="")
    p.add_argument("--verbose", action="store_true")
    return p


def is_target_libgui(path, libgui_root):
    if "/src/test/" in path:
        return False
    if path.startswith(libgui_root + "/src/"):
        return True
    return path.startswith(libgui_root + "/serenity/Userland/Libraries/LibGUI/")


def is_target_sde(path, sde_root):
    return path.startswith(sde_root + "/Services/WindowServer/")


def trusted_include(path, libgui_root):
    return path.startswith(libgui_root + "/serenity") or path.startswith(libgui_root + "/build/lagom")


def rewrite_command(entry, compiler, libgui_root, compat_dir):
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
            rewritten.append("-isystem" if trusted_include(path, libgui_root) else "-I")
            rewritten.append(path)
            i += 2
            continue
        if arg.startswith("-I") and len(arg) > 2:
            path = arg[2:]
            rewritten.append(("-isystem" if trusted_include(path, libgui_root) else "-I") + path)
            i += 1
            continue
        rewritten.append(arg)
        i += 1

    rewritten += [
        "-fsyntax-only",
        "-Wlifetime-safety",
        "-Wlifetime-safety-experimental-invalidation",
        "-isystem",
        compat_dir,
        "-Wno-user-defined-literals",
        "-Wno-unused-private-field",
        "-Wno-unused-command-line-argument",
        "-Wno-unknown-warning-option",
    ]
    return rewritten


def collect(db_path, selector, root):
    jobs = []
    with open(db_path) as handle:
        database = json.load(handle)
    for entry in database:
        if selector(entry["file"], root):
            jobs.append(entry)
    return jobs


def run(job, compiler, libgui_root, compat_dir):
    args = rewrite_command(job, compiler, libgui_root, compat_dir)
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

    jobs = collect(options.libgui_db, is_target_libgui, options.libgui_root)
    jobs += collect(options.sde_db, is_target_sde, options.sde_root)
    if not jobs:
        sys.exit("check-safecc: the compile databases contain no target translation units")

    compat_dir = tempfile.mkdtemp(prefix="safecc-compat-")
    with open(os.path.join(compat_dir, "execinfo.h"), "w") as handle:
        handle.write(EXECINFO_STUB)

    results = []
    with ThreadPoolExecutor(max_workers=max(1, options.jobs)) as pool:
        for result in pool.map(lambda job: run(job, options.compiler, options.libgui_root, compat_dir), jobs):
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
    report.append(f"safecc: {len(jobs)} translation units checked")
    report.append(f"safecc: {sum(1 for _, _, kind, _, _ in findings if kind == 'error')} errors, "
                  f"{sum(1 for _, _, kind, _, _ in findings if kind == 'warning')} warnings")

    for path, line, kind, message, unit in findings:
        report.append(f"{path}:{line}: {kind}: {message}")

    for path, returncode, output in failures:
        report.append(f"{path}: checker failed with exit {returncode}\n{output}")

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
