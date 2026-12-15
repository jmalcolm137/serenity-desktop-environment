#!/usr/bin/env bash
# ci-tier: fast
# Validate the release/distribution pin manifest against the CI framework pin,
# AUR recipes and docs (and sibling checkouts when present).
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"

"$SDE_ROOT/scripts/check-release-pins.sh"
echo "==> release pins test PASSED"
