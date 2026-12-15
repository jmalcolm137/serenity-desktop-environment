#!/usr/bin/env bash
# ci-tier: fast
# Unit tests for the compositor's pure session policy (SessionPolicy.h) and
# startup-command splitter (StartupCommand.h). No compositor or session here.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"

"$SDE_ROOT/scripts/build-tests.sh" libwm-session-policy-test libwm-startup-command-test libwm-portal-policy-test >/dev/null
"$SDE_ROOT/build/test/libwm-session-policy-test"
"$SDE_ROOT/build/test/libwm-startup-command-test"
exec "$SDE_ROOT/build/test/libwm-portal-policy-test"
