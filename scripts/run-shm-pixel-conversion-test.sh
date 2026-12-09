#!/usr/bin/env bash
# ci-tier: fast
# The Screenshot portal must keep the channel order of every wl_shm layout a
# compositor can advertise. It used to wrap each frame as BGRA, so under a GLES2
# renderer (XBGR8888 / BGR888 read-back) screenshots came out with red and blue
# swapped, or failed with "Invalid stride".
#
# The payload (Tests/ShmPixelConversionTest.cpp) feeds an orange frame in each
# layout through Tools/portal/shm-pixels.h and checks it decodes as orange.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"
. "$SDE_ROOT/scripts/lib/testlib.sh"
sde_test_init shm-pixel-conversion
sde_test_export_roots

TEST="$SDE_ROOT/build/test/shm-pixel-conversion-test"
"$SDE_ROOT/scripts/build-tests.sh" shm-pixel-conversion-test >/dev/null

status=0
LD_LIBRARY_PATH="$BUILD/lib" timeout 30 "$TEST" > "$RUNTIME/test.log" 2>&1 || status=$?
cat "$RUNTIME/test.log"
if [[ "$status" -eq 0 ]]; then
    sde_test_check "$RUNTIME/test.log" 'ok: every wl_shm layout keeps its channel order' \
        "every wl_shm layout keeps its channel order"
else
    echo "  FAIL: shm-pixel-conversion-test exited with status $status"
    SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
fi
sde_test_finish "$RUNTIME/test.log"
