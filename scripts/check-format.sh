#!/usr/bin/env bash
# Check C/C++ formatting on the lines changed since a base revision.
#
#   scripts/check-format.sh [<base>]
#
# Defaults to origin/$GITHUB_BASE_REF on pull requests, or HEAD^ locally. Only
# added/changed lines are checked, so existing unformatted history does not block
# a change and new code follows .clang-format (SerenityOS style).
set -euo pipefail

if ! command -v clang-format >/dev/null 2>&1; then
    echo "check-format: clang-format is required (20+)" >&2
    exit 1
fi

base="${1:-}"
if [ -z "$base" ]; then
    if [ -n "${GITHUB_BASE_REF:-}" ]; then
        base="origin/${GITHUB_BASE_REF}"
    elif git rev-parse --verify -q HEAD^ >/dev/null; then
        base=HEAD^
    else
        echo "check-format: no base revision to compare against"
        exit 0
    fi
fi
if ! git rev-parse --verify -q "${base}^{commit}" >/dev/null; then
    echo "check-format: base revision '$base' is not available" >&2
    exit 1
fi

python3 - "$base" <<'PY'
import pathlib, re, subprocess, sys

base = sys.argv[1]
diff_names = subprocess.check_output(
    ["git", "diff", "--name-only", "--diff-filter=ACMR", base, "HEAD", "--", "*.c", "*.cpp", "*.h", "*.hpp"],
    text=True,
).splitlines()
if not diff_names:
    print("check-format: no changed C/C++ files")
    sys.exit(0)

hunk = re.compile(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@")
failures = []
for name in diff_names:
    path = pathlib.Path(name)
    if not path.exists():
        continue
    diff = subprocess.check_output(["git", "diff", "-U0", base, "HEAD", "--", name], text=True)
    ranges = []
    for line in diff.splitlines():
        match = hunk.match(line)
        if not match:
            continue
        start = int(match.group(1))
        count = int(match.group(2)) if match.group(2) is not None else 1
        if count > 0:
            ranges.append((start, start + count - 1))
    if not ranges and "new file mode" in diff:
        ranges = [(1, len(path.read_text(errors="ignore").splitlines()))]
    for start, end in ranges:
        result = subprocess.run(
            ["clang-format", "--style=file", "--dry-run", "--Werror", f"--lines={start}:{end}", name],
            capture_output=True,
            text=True,
        )
        if result.returncode != 0:
            failures.append((name, start, end, result.stderr.strip()))

if failures:
    for name, start, end, message in failures:
        print(f"check-format: {name}:{start}-{end} is not clang-format clean")
        if message:
            print(message)
    sys.exit(1)
print(f"check-format: {len(diff_names)} changed C/C++ file(s) clean")
PY
