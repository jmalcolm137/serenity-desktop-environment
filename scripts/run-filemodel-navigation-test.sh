#!/usr/bin/env bash
# ci-tier: fast
# Navigating a FileSystemModel must clear the index FileManager remembered from
# the previous tree. The old code kept pointing at a freed Node, so the next
# tree-view selection wrote through freed memory and could kill the process
# while drilling through folders.
#
# The payload (Tests/FileSystemModelNavigationTest.cpp) builds a small tree,
# selects a subdirectory, navigates into it, and checks that the remembered
# index is gone and that selecting in the new tree still works.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"
. "$SDE_ROOT/scripts/lib/testlib.sh"
sde_test_init filemodel-navigation
sde_test_export_roots

TEST="$SDE_ROOT/build/test/filemodel-navigation-test"

"$SDE_ROOT/scripts/build-tests.sh" filemodel-navigation-test >/dev/null 2>&1 || true
[[ -x "$TEST" ]] || { echo "SKIP: filemodel-navigation-test not built"; exit 0; }

# LibGUI::Application needs a session endpoint, and the shim needs a compositor.
SESSION_DIR="$RUNTIME/session"
mkdir -p "$SESSION_DIR/portal"
export LIBWM_SESSION_DIR="$SESSION_DIR"

sde_test_compositor

status=0
env WAYLAND_DISPLAY="$SOCK" \
    LIBWM_SESSION_DIR="$SESSION_DIR" \
    SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" \
    LD_LIBRARY_PATH="$BUILD/lib" \
    timeout 30 "$TEST" > "$RUNTIME/test.log" 2>&1 || status=$?

cat "$RUNTIME/test.log"
if [[ "$status" -eq 0 ]]; then
    sde_test_check "$RUNTIME/test.log" 'ok: navigation drops the previous selection' \
        "navigation drops the previous selection"
else
    echo "  FAIL: filemodel-navigation-test exited with status $status"
    SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
fi

sde_test_no_fault "$RUNTIME/test.log"
sde_test_finish "$RUNTIME/test.log"
