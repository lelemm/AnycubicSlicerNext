#!/bin/bash
# End-to-end test of the MCP server against the real application on a private X display.
# usage: run_e2e.sh <tree> <display-N> <evidence-dir> [python-with-mcp-sdk]
# Uses the helper scripts of the ui-next work environment (run-app.sh, x.sh, data-seed).
set -u
TREE=$(readlink -f "${1:?tree}"); N=${2:?display}; EV=$(readlink -f "${3:?evidence dir}"); PY=${4:-python3}
R=/home/leandro-menezes/AnycubicSlicerNext
B=$R/.ux-review/build
BIN=$TREE/build/src/Release/orca-slicer
PORT=13680
TOKEN=e2e0123456789abcdef0123456789abcdef0123456789abcdef0123456789ab
DATA=$EV/datadir
EX=$EV/exchange
mkdir -p "$EV" "$EX"
rm -rf "$DATA"; cp -r $B/data-seed "$DATA"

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
json.dump(c, open(p, "w"), indent=4)
EOF
}

start_app() {
  nohup $B/run-app.sh "$N" "$BIN" "$DATA" "$TREE/resources/handy_models/3DBenchy.3mf" > "$EV/app-$1.log" 2>&1 &
  APP_PID=$!
}
wait_port() { for i in $(seq 1 120); do (exec 3<>/dev/tcp/127.0.0.1/$PORT) 2>/dev/null && return 0; sleep 1; done; return 1; }
app_pid() { pgrep -f "orca-slicer --datadir $DATA" | head -1; }

echo "== run 1: server enabled"
setconf true
start_app enabled
if ! wait_port; then echo "server did not come up"; exit 1; fi
sleep 8   # let the project finish loading
$B/x.sh "$N" "$EV/01-app-with-indicator.png" 1

"$PY" "$TREE/tests/mcp/e2e_test.py" --url "http://127.0.0.1:$PORT/mcp" --token "$TOKEN" --evidence "$EV" \
  --xsh "$B/x.sh" --display "$N" --only all --decimate "$TREE/tests/mcp/decimate_stl.py" | tee "$EV/e2e-output.txt"
RC=${PIPESTATUS[0]}
$B/x.sh "$N" "$EV/02-after-scenario.png" 1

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
DISPLAY=:$N xdotool search --pid "$PID" --name "" 2>/dev/null | head -1 > /dev/null
# Close the main window (WM close); the app may ask to save the modified project: answer "Don't save".
WID=$(DISPLAY=:$N xdotool search --onlyvisible --class orca-slicer 2>/dev/null | head -1)
[ -n "$WID" ] && DISPLAY=:$N xdotool windowclose "$WID" 2>/dev/null || kill -TERM "$PID"
for i in $(seq 1 10); do sleep 1; [ -z "$(app_pid)" ] && break; $B/x.sh "$N" "$EV/03-closing-$i.png" 0 >/dev/null; DISPLAY=:$N xdotool key Escape 2>/dev/null; done
# If a save prompt is still up, choose "Don't save" via keyboard (Tab to it is layout dependent: try n / alt+n).
for i in $(seq 1 20); do [ -z "$(app_pid)" ] && break; DISPLAY=:$N xdotool key alt+n 2>/dev/null; sleep 1; done
if [ -z "$(app_pid)" ]; then echo "PASS app exited cleanly with an MCP connection open" | tee -a "$EV/results-all.txt"
else echo "FAIL app still running after close" | tee -a "$EV/results-all.txt"; kill -9 "$(app_pid)"; RC=1; fi
grep -n "MCP: server stopped\|MCP: server listening" "$DATA/log/"*.log 2>/dev/null | tail -3 >> "$EV/results-all.txt"
kill $HOLDER 2>/dev/null

echo "== run 2: server disabled (default)"
setconf false
start_app disabled
sleep 25
if (exec 3<>/dev/tcp/127.0.0.1/$PORT) 2>/dev/null; then echo "FAIL server reachable while disabled" | tee -a "$EV/results-all.txt"; RC=1
else echo "PASS server disabled -> connection refused" | tee -a "$EV/results-all.txt"; fi
$B/x.sh "$N" "$EV/04-disabled-no-indicator.png" 1
kill "$(app_pid)" 2>/dev/null; sleep 2; kill -9 "$(app_pid)" 2>/dev/null
exit $RC
