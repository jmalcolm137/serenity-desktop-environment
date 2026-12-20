#!/usr/bin/env bash
# User Workflow 04: Interactive Terminal Workflow
#
# Simulates a user working in the SerenityOS Terminal:
#   1. Open Terminal on the desktop.
#   2. Type a real shell command via virtual keyboard to write a file.
#   3. Verify the file is created with the exact expected text (proving full
#      end-to-end keyboard -> compositor -> LibGUI -> Terminal -> PTY -> shell).
#   4. Start a long-running command (`sleep 30`), interrupt it with Ctrl+C,
#      and run a follow-up command to verify Terminal stays responsive.
#   5. Verify the rendered screen visibly updates as commands are typed.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/workflows/lib.sh
. "$SDE_ROOT/scripts/workflows/lib.sh"

wf_init terminal
wf_require_bin "$BUILD/bin/Terminal" "Terminal"

wf_write_ini "[Placement]
Windows=Terminal:60,50,760,460"

echo "== (1) Boot desktop and launch Terminal =="
wf_start_desktop

# Tiny interactive shell launcher so we wait deterministically for the PTY shell
# to be ready and reset SIGINT to SIG_DFL (backgrounded jobs in non-interactive
# bash inherit SIGINT=SIG_IGN, which would mask Ctrl+C).
cat > "$RUNTIME/sh-env.sh" <<EOF
echo ready > "$RUNTIME/sh-ready"
EOF
cat > "$RUNTIME/start-sh.sh" <<EOF
#!/bin/sh
cd "$WF_WORKDIR"
export ENV="$RUNTIME/sh-env.sh"
exec python3 -c 'import os, signal; signal.signal(signal.SIGINT, signal.SIG_DFL); os.execv("/bin/sh", ["/bin/sh", "-i"])'
EOF
chmod +x "$RUNTIME/start-sh.sh"

wf_launch_app terminal env SHELL="$RUNTIME/start-sh.sh" "$BUILD/bin/Terminal" -e "$RUNTIME/start-sh.sh"
wf_expect "Terminal window mapped" wf_wait_window_mapped "Terminal" 80
wf_expect "Terminal shell initialized" wf_wait_file "$RUNTIME/sh-ready" 80
sleep 0.8

SHOT_EMPTY="$(wf_screenshot terminal-open)"
wf_assert_screen_nonblank "$SHOT_EMPTY" "Terminal renders non-blank desktop"

# Click inside Terminal to guarantee keyboard focus.
wf_click 300 240
sleep 0.2

echo "== (2) Type a shell command and verify output file =="
OUT1="$WF_WORKDIR/hello.txt"
wf_type_text "echo hello-sde-user > hello.txt" --enter
wf_expect "command output file created by Terminal" wf_wait_file_contains "$OUT1" "hello-sde-user" 60

SHOT_AFTER_CMD="$(wf_screenshot terminal-after-cmd)"
wf_assert_screens_differ "$SHOT_EMPTY" "$SHOT_AFTER_CMD" "typing in Terminal visibly updates the screen"

echo "== (3) Interrupt a running command with Ctrl+C and continue working =="
wf_type_text "sleep 30" --enter
sleep 0.4
wf_key_combo "ctrl+c"
sleep 0.3

OUT2="$WF_WORKDIR/after_sigint.txt"
wf_type_text "echo recovered-after-ctrl-c > after_sigint.txt" --enter
wf_expect "Terminal executes next command after Ctrl+C" \
    wf_wait_file_contains "$OUT2" "recovered-after-ctrl-c" 60

wf_finish
