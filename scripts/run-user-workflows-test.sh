#!/usr/bin/env bash
# ci-tier: full
# ci-timeout: 600
# ci-serial: true
#
# Wrapper for scripts/run-all-tests.sh integration. Runs the complete
# user-perspective desktop workflow regression suite (scripts/run-user-workflows.sh).
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
exec "$SDE_ROOT/scripts/run-user-workflows.sh" "$@"
