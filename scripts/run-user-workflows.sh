#!/usr/bin/env bash
# Unified runner for the SDE User-Perspective Desktop Workflow Regression Suite.
#
# Runs end-to-end user workflows in isolated headless SDE sessions (real
# WindowServer + Taskbar + SerenityOS apps + virtual mouse/keyboard +
# screenshot pixel sanity checks).
#
# Usage:
#   scripts/run-user-workflows.sh [options]
#
#   --list                  list available workflows and their descriptions
#   --only <glob>           run only workflows matching glob (repeatable)
#   --skip <glob>           skip workflows matching glob (repeatable)
#   --keep-artifacts <dir>  save per-workflow logs and PPM screenshots to <dir>
#   --no-build              skip prebuilding WindowServer/tools (sets SDE_TEST_NO_BUILD=1)
#   --timeout <seconds>     per-workflow timeout in seconds (default: 120)
#   -v, --verbose           stream full workflow output as it runs
#   -h, --help              show this help
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORKFLOW_DIR="$SDE_ROOT/scripts/workflows"

LIST_ONLY=0
NO_BUILD="${SDE_TEST_NO_BUILD:-0}"
TIMEOUT=120
ARTIFACTS_DIR=""
VERBOSE=0
ONLY=()
SKIP=()

while [[ $# -gt 0 ]]; do
    case "$1" in
        --list) LIST_ONLY=1; shift ;;
        --only) ONLY+=("${2:?--only needs a glob}"); shift 2 ;;
        --skip) SKIP+=("${2:?--skip needs a glob}"); shift 2 ;;
        --keep-artifacts) ARTIFACTS_DIR="${2:?--keep-artifacts needs a dir}"; shift 2 ;;
        --no-build) NO_BUILD=1; shift ;;
        --timeout) TIMEOUT="${2:?--timeout needs a value}"; shift 2 ;;
        -v|--verbose) VERBOSE=1; shift ;;
        -h|--help) sed -n '2,18p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done

[[ "$TIMEOUT" =~ ^[0-9]+$ ]] || { echo "--timeout must be a number (got '$TIMEOUT')" >&2; exit 2; }

matches_any() {
    local name="$1" pattern
    shift
    for pattern in "$@"; do
        # shellcheck disable=SC2053
        [[ "$name" == $pattern ]] && return 0
    done
    return 1
}

selected=()
for script in "$WORKFLOW_DIR"/[0-9][0-9]-*.sh; do
    [[ -f "$script" ]] || continue
    name="$(basename "$script" .sh)"
    [[ ${#ONLY[@]} -gt 0 ]] && { matches_any "$name" "${ONLY[@]}" || continue; }
    [[ ${#SKIP[@]} -gt 0 ]] && matches_any "$name" "${SKIP[@]}" && continue
    selected+=("$script")
done

if [[ ${#selected[@]} -eq 0 ]]; then
    echo "no workflows selected" >&2
    exit 1
fi

if [[ "$LIST_ONLY" -eq 1 ]]; then
    for script in "${selected[@]}"; do
        name="$(basename "$script" .sh)"
        desc="$(sed -n '2s/^#[[:space:]]*//p' "$script")"
        printf '%-40s %s\n' "$name" "$desc"
    done
    exit 0
fi

# Live-session guard (delegates to run-all-tests.sh --check-guard unless overridden).
if [[ "${SDE_ALLOW_LIVE_SESSION:-0}" != 1 && "${SDE_TEST_ENV:-}" != "runner" ]]; then
    if ! "$SDE_ROOT/scripts/run-all-tests.sh" --check-guard >/dev/null 2>&1; then
        "$SDE_ROOT/scripts/run-all-tests.sh" --check-guard || exit $?
    fi
fi

if [[ "$NO_BUILD" != "1" ]]; then
    echo "== prebuilding WindowServer, tools, portal dialogs, and virtual-input harness =="
    "$SDE_ROOT/scripts/build-target.sh" WindowServer sde-tools virtual-input-test >/dev/null
    "$SDE_ROOT/scripts/build-portal-apps.sh" >/dev/null 2>&1 || true
    export SDE_TEST_NO_BUILD=1
else
    export SDE_TEST_NO_BUILD=1
fi

if [[ -n "$ARTIFACTS_DIR" ]]; then
    mkdir -p "$ARTIFACTS_DIR"
    WF_ARTIFACTS_DIR="$(cd "$ARTIFACTS_DIR" && pwd)"
    export WF_ARTIFACTS_DIR
fi

LOG_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/sde-user-workflows.XXXXXX")"
cleanup() {
    if [[ -z "$ARTIFACTS_DIR" ]]; then
        rm -rf "$LOG_ROOT"
    fi
}
trap cleanup EXIT

# Drop any live-session environment variables before running hermetic workflows.
unset SDE_HEARTBEAT_FILE SDE_SESSION_LOG SDE_SESSION_DISPLAY LIBWM_WM_PORTAL_PATH \
      SDE_STATE_DIR SDE_SESSION_SHELL SDE_SESSION_IDLE_SECONDS \
      SDE_SESSION_WATCHDOG_SECONDS SDE_SESSION_SAFE_MODE SDE_LOCK_CMD \
      SDE_SESSION_IDLE_DPMS_SECONDS SDE_SESSION_COMPOSITOR_SAFE

passed=0
failed=0
skipped=0
results=()
suite_start="$(date +%s)"

echo "Running ${#selected[@]} user desktop workflows..."
echo

for script in "${selected[@]}"; do
    name="$(basename "$script" .sh)"
    log="$LOG_ROOT/$name.log"
    t0="$(date +%s)"

    set +e
    if [[ "$VERBOSE" -eq 1 ]]; then
        timeout --signal=TERM --kill-after=15 "$TIMEOUT" bash "$script" 2>&1 | tee "$log"
        rc=${PIPESTATUS[0]}
    else
        timeout --signal=TERM --kill-after=15 "$TIMEOUT" bash "$script" > "$log" 2>&1
        rc=$?
    fi
    set -e

    t1="$(date +%s)"
    elapsed=$((t1 - t0))

    if [[ "$rc" -eq 0 ]]; then
        if grep -qE '^SKIP:|SKIPPED' "$log" && ! grep -qE 'PASSED$' "$log"; then
            status="SKIP"
            skipped=$((skipped + 1))
        else
            status="PASS"
            passed=$((passed + 1))
        fi
    elif [[ "$rc" -eq 124 ]]; then
        status="TIMEOUT"
        failed=$((failed + 1))
    else
        status="FAIL"
        failed=$((failed + 1))
    fi

    results+=("$(printf '%-7s %4ds  %s' "$status" "$elapsed" "$name")")
    printf '  [%-7s] %-40s (%ds)\n' "$status" "$name" "$elapsed"

    if [[ "$status" == "FAIL" || "$status" == "TIMEOUT" ]]; then
        if [[ "$VERBOSE" -ne 1 ]]; then
            echo "    --- tail of $name output ---"
            tail -30 "$log" | sed 's/^/    /'
        fi
        if [[ -n "$ARTIFACTS_DIR" ]]; then
            cp "$log" "$WF_ARTIFACTS_DIR/$name.log"
        fi
    elif [[ "$status" == "SKIP" && "$VERBOSE" -ne 1 ]]; then
        grep -m1 -E '^SKIP:|SKIPPED' "$log" | sed 's/^/    /' || true
    fi
done

suite_elapsed=$(( $(date +%s) - suite_start ))
echo
echo "=== User Workflow Summary (${suite_elapsed}s) ==="
printf '  %s\n' "${results[@]}"
echo
echo "Total: ${#selected[@]} | Passed: $passed | Failed: $failed | Skipped: $skipped"
if [[ -n "$ARTIFACTS_DIR" ]]; then
    echo "Artifacts saved to: $WF_ARTIFACTS_DIR"
fi

[[ "$failed" -eq 0 ]]
