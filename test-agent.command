#!/bin/bash
# Thief RT test agent (Claude's): builds and test-runs the game when Claude asks,
# so Claude can try its changes on this Mac without taking over the screen.
#
# Double-click it once (it stays open in a Terminal window; close the window to
# stop it). Claude leaves a request in logs/agent/; the agent builds (setup.sh)
# and/or starts the game in a window of its own size that doesn't take the
# keyboard or come to the front, plays a scripted list of clicks and keys in it,
# takes pictures of that window only, and leaves the results beside the request.
#
# A request (logs/agent/req-NAME.txt), one KEY=VALUE a line:
#   ACTION=build | run | buildrun
#   RENDERER=rt | gl          SECONDS=120 (most a run may take; 900 at most)
#   WINDOW=1600x900           SCRIPT=wait:20 shot:menu click:1360,590 ... quit
#   ARG=<one argument for the game>      (any number of these)
#   ENV=DARK_x=... / THIEF_x=... / KEXUI_x=...   (only those)
# Results: logs/agent/run-NAME/ (status, build.log, thief.log, pictures).
# The first picture may need Screen Recording allowed for Terminal (System
# Settings > Privacy & Security > Screen Recording).

cd "$(dirname "$0")" || exit 1
KIT="$PWD"
Q="$KIT/logs/agent"
BIN="$KIT/Thief RT.app/Contents/MacOS/thief-runner"
mkdir -p "$Q"
echo $$ > "$Q/agent.pid"
printf '\033]0;Thief RT test agent\007'
echo "Thief RT test agent: waiting for Claude's test runs."
echo "(Close this window to stop it.)"

handle() {
  local out="$1" action="" renderer="rt" seconds=120 window="1600x900" script=""
  local args=() envs=() line key value
  while IFS= read -r line || [ -n "$line" ]; do
    line="${line%$'\r'}"
    key="${line%%=*}"; value="${line#*=}"
    case "$key" in
      ACTION) action="$value" ;;
      RENDERER) [ "$value" = gl ] && renderer=gl || renderer=rt ;;
      SECONDS) [[ "$value" =~ ^[0-9]+$ ]] && seconds=$(( value > 900 ? 900 : value )) ;;
      WINDOW) [[ "$value" =~ ^[0-9]+x[0-9]+$ ]] && window="$value" ;;
      SCRIPT) script="$value" ;;
      ARG) args+=("$value") ;;
      ENV) [[ "${value%%=*}" =~ ^(DARK|THIEF|KEXUI)_[A-Z0-9_]+$ ]] && envs+=("$value") ;;
    esac
  done < "$out/request.txt"

  echo "$(date '+%H:%M:%S') $(basename "$out"): $action"
  if [ "$action" = build ] || [ "$action" = buildrun ]; then
    echo BUILDING > "$out/status"
    if ! bash setup.sh > "$out/build.log" 2>&1; then
      echo BUILD_FAILED > "$out/status"
      echo "   build failed (logs/agent/$(basename "$out")/build.log)"
      return
    fi
    echo BUILT > "$out/status"
  fi
  if [ "$action" = run ] || [ "$action" = buildrun ]; then
    echo RUNNING > "$out/status"
    ( sleep "$seconds"; pkill -f "$BIN" ) &
    local watchdog=$!
    env "${envs[@]}" THIEF_TEST_DIR="$out" THIEF_TEST_WINDOW="$window" THIEF_TEST_SCRIPT="$script" \
      bash run.sh "--$renderer" "${args[@]}"
    local rc=$?
    kill "$watchdog" 2>/dev/null
    cp -f logs/thief.log "$out/thief.log" 2>/dev/null
    for f in darkengine-diagnostics.log thief-console.log; do
      [ -f "logs/$f" ] && cp -f "logs/$f" "$out/$f"
    done
    echo "DONE $rc" > "$out/status"
    echo "   ran (exit $rc)"
  fi
  [ -f "$out/status" ] || echo "DONE" > "$out/status"
}

while true; do
  date +%s > "$Q/agent.alive"
  for req in "$Q"/req-*.txt; do
    [ -f "$req" ] || continue
    name="$(basename "$req" .txt)"; name="${name#req-}"
    if [[ ! "$name" =~ ^[A-Za-z0-9_-]+$ ]]; then rm -f "$req"; continue; fi
    out="$Q/run-$name"
    rm -rf "$out"; mkdir -p "$out"
    mv "$req" "$out/request.txt"
    handle "$out"
  done
  sleep 2
done
