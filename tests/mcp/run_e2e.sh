#!/bin/bash
# End-to-end test of the MCP server against the real application on a private X display.
# usage: run_e2e.sh <tree> <display-N> <evidence-dir> [python-with-mcp-sdk]
# Uses the helper scripts of the ui-next work environment (run-app.sh, x.sh, data-seed).
# Environment: R=<repository root with .ux-review> when the tree is a worktree; MCP_E2E_PORT (default 13680) when an
# installed copy of the app already serves MCP on that port; MCP_E2E_SEED / MCP_E2E_MODEL (see below).
# Also checks that the server's listening socket is held by the app only (not by WebKit or other child processes)
# and that the port is free again after the app closed.
set -u
TREE=$(readlink -f "${1:?tree}"); N=${2:?display}; EV=$(readlink -f "${3:?evidence dir}"); PY=${4:-python3}
R=${R:-$(cd "$(dirname "$0")/../.." && pwd)}   # repository root
B=$R/.ux-review/build
BIN=$TREE/build/src/Release/orca-slicer
PORT=${MCP_E2E_PORT:-13680}   # use another port when an installed copy of the app already serves MCP on 13680
TOKEN=e2e0123456789abcdef0123456789abcdef0123456789abcdef0123456789ab
DATA=$EV/datadir
# The scenario opens a project named 3DBenchy (the window is found by that title). OrcaSlicer 2.5 ships the Benchy
# only as a Draco mesh (3DBenchy.drc, opened as "Untitled"), so a 3MF project can be given with MCP_E2E_MODEL.
MODEL=${MCP_E2E_MODEL:-$TREE/resources/handy_models/3DBenchy.3mf}
EX=$EV/exchange
mkdir -p "$EV" "$EX"
app_pid() { pgrep -f "^/\S*orca-slicer --datadir $DATA" | head -1; }
kill_app() { pkill -9 -f "^(bwrap|/\S*orca-slicer) .*--datadir $DATA" 2>/dev/null; }
# MCP_E2E_SEED: data folder to start from (default: the shared seed). A seed last written by OrcaSlicer < 2.4 makes
# 2.5 show a modal "Profile syncing change" notice at every start, which swallows the test's key presses.
SEED=${MCP_E2E_SEED:-$B/data-seed}
kill_app 2>/dev/null; rm -rf "$DATA"; cp -r "$SEED" "$DATA"

setconf() { # enabled(true/false)
  "$PY" - "$DATA/OrcaSlicer.conf" "$1" "$PORT" "$TOKEN" "$EX" <<'EOF'
import json, sys
p, en, port, tok, ex = sys.argv[1:]
c = json.load(open(p))
a = c.setdefault("app", {})
a["mcp_server_enabled"] = en
a["mcp_server_port"] = port
a["mcp_server_token"] = tok
a["mcp_allowed_dirs"] = ex
a["language"] = a.get("language", "en_US")
# Two filament slots on the selected printer (the multi-part / filament-per-part / tool-change checks need them).
printer = c.get("presets", {}).get("machine")
for e in c.get("orca_presets", []):
    if e.get("machine") == printer and e.get("filament"):
        e["filament_01"] = e["filament"]
        e["filament_colors"] = "#26A69A,#F1F0EA"
        e["filament_multi_colors"] = "#26A69A,#F1F0EA"
        e["filament_color_types"] = "1,1"
json.dump(c, open(p, "w"), indent=4)
EOF
}

start_app() {
  nohup $B/run-app.sh "$N" "$BIN" "$DATA" "$MODEL" > "$EV/app-$1.log" 2>&1 &
  APP_PID=$!
}
wait_port() { for i in $(seq 1 120); do (exec 3<>/dev/tcp/127.0.0.1/$PORT) 2>/dev/null && return 0; sleep 1; done; return 1; }

echo "== run 1: server enabled"
setconf true
start_app enabled
if ! wait_port; then echo "server did not come up"; exit 1; fi
sleep 8   # let the project finish loading
# A 3MF written by another version makes the app say "loading geometry data only" in a modal box: confirm it.
( . $R/.sysroot/env.sh; export DISPLAY=:$N
  for i in $(seq 1 10); do
    W=$(xdotool search --onlyvisible --name "Load 3MF" 2>/dev/null | tail -1)
    if [ -n "$W" ]; then xdotool windowactivate --sync "$W" key Return 2>/dev/null; sleep 3; break; fi
    sleep 1
  done )
$B/x.sh "$N" "$EV/01-app-with-indicator.png" 1

"$PY" "$TREE/tests/mcp/e2e_test.py" --url "http://127.0.0.1:$PORT/mcp" --token "$TOKEN" --evidence "$EV" \
  --xsh "$B/x.sh" --display "$N" --only all --decimate "$TREE/tests/mcp/decimate_stl.py" --exchange "$EX" | tee "$EV/e2e-output.txt"
RC=${PIPESTATUS[0]}
$B/x.sh "$N" "$EV/02-after-scenario.png" 1

echo "== the listening socket is not inherited by the app's child processes"
"$PY" "$TREE/tests/mcp/check_port_holders.py" --port "$PORT" --pid "$(app_pid)" | tee -a "$EV/results-all.txt"
[ "${PIPESTATUS[0]}" = 0 ] || RC=1

echo "== clean exit while a client keeps a connection open"
"$PY" - "$PORT" "$TOKEN" <<'EOF' &
import socket, sys, time
s = socket.create_connection(("127.0.0.1", int(sys.argv[1])))
# Open keep-alive connection that never sends a complete request.
s.sendall(b"POST /mcp HTTP/1.1\r\nHost: 127.0.0.1:" + sys.argv[1].encode() + b"\r\nAuthorization: Bearer " + sys.argv[2].encode() + b"\r\nContent-Length: 100\r\n\r\n{")
time.sleep(60)
EOF
HOLDER=$!
sleep 1
PID=$(app_pid)
. $R/.sysroot/env.sh
export DISPLAY=:$N
# Click the top bar's close button (right end of the bar), then "No" in the "save changes?" prompt.
WID=$(xdotool search --onlyvisible --name "3DBenchy" | tail -1)
eval "$(xdotool getwindowgeometry --shell "$WID")"
$B/x.sh "$N" - 2 mousemove $((X + WIDTH - 31)) $((Y + 19)) click 1
$B/x.sh "$N" "$EV/03-save-prompt.png" 1
for i in $(seq 1 8); do
  [ -z "$(app_pid)" ] && break
  SW=$(xdotool search --onlyvisible --name " - Save" | tail -1)
  if [ -n "$SW" ]; then   # "save the project?" -> No
    eval "$(xdotool getwindowgeometry --shell "$SW")"
    $B/x.sh "$N" "$EV/03-prompt-$i.png" 0 >/dev/null
    $B/x.sh "$N" - 2 mousemove $((X + 526)) $((Y + 104)) click 1
    continue
  fi
  UW=$(xdotool search --onlyvisible --name "unsaved changes" | tail -1)
  if [ -n "$UW" ]; then   # "modified presets" -> Discard
    eval "$(xdotool getwindowgeometry --shell "$UW")"
    $B/x.sh "$N" "$EV/03-prompt-$i.png" 0 >/dev/null
    $B/x.sh "$N" - 2 mousemove $((X + WIDTH - 180)) $((Y + HEIGHT - 37)) click 1
    continue
  fi
  sleep 1
done
for i in $(seq 1 20); do [ -z "$(app_pid)" ] && break; sleep 1; done
if [ -z "$(app_pid)" ]; then echo "PASS app exited cleanly with an MCP connection open" | tee -a "$EV/results-all.txt"
else echo "FAIL app still running after close" | tee -a "$EV/results-all.txt"; kill_app; RC=1; fi
sleep 2
grep -n "MCP: server stopped\|MCP: server listening" "$DATA/log/"*.log 2>/dev/null | tail -3 >> "$EV/results-all.txt"
kill $HOLDER 2>/dev/null
sleep 1
"$PY" "$TREE/tests/mcp/check_port_holders.py" --port "$PORT" --free | tee -a "$EV/results-all.txt"
[ "${PIPESTATUS[0]}" = 0 ] || RC=1

echo "== run 2: server disabled (default)"
setconf false
start_app disabled
sleep 25
if (exec 3<>/dev/tcp/127.0.0.1/$PORT) 2>/dev/null; then echo "FAIL server reachable while disabled" | tee -a "$EV/results-all.txt"; RC=1
else echo "PASS server disabled -> connection refused" | tee -a "$EV/results-all.txt"; fi
$B/x.sh "$N" "$EV/04-disabled-no-indicator.png" 1
kill_app
exit $RC
