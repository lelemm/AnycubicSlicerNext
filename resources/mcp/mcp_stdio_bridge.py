#!/usr/bin/env python3
"""stdio <-> Streamable HTTP bridge for the AnycubicSlicerNext MCP server.

Some MCP clients (for example Claude Desktop's local configuration) can only start a command and talk to it
over stdin/stdout. This script is that command: it forwards every JSON-RPC message it reads on stdin to the
slicer's MCP endpoint (http://127.0.0.1:<port>/mcp) and writes the replies to stdout, one JSON message per line.

Configuration (environment variables):
  ACNEXT_MCP_URL    endpoint, default http://127.0.0.1:13680/mcp
  ACNEXT_MCP_TOKEN  access token shown in the slicer's Preferences > AI assistant (MCP)  [required]

Only the Python standard library is used. The slicer must be running with the MCP server enabled.
"""
import http.client
import json
import os
import sys
import threading
import urllib.parse

URL = os.environ.get("ACNEXT_MCP_URL", "http://127.0.0.1:13680/mcp")
TOKEN = os.environ.get("ACNEXT_MCP_TOKEN", "")
MODERN = "2026-07-28"

_out_lock = threading.Lock()
_state = {"session": None, "version": None}
_inflight = {}  # request id (json) -> HTTPConnection, for cancellation
_inflight_lock = threading.Lock()


def emit(msg):
    line = json.dumps(msg, separators=(",", ":"))
    with _out_lock:
        sys.stdout.write(line + "\n")
        sys.stdout.flush()


def log(text):
    sys.stderr.write("[acnext-mcp-bridge] " + text + "\n")
    sys.stderr.flush()


def error_reply(msg_id, code, message):
    if msg_id is not None:
        emit({"jsonrpc": "2.0", "id": msg_id, "error": {"code": code, "message": message}})


def post(msg):
    u = urllib.parse.urlparse(URL)
    conn = http.client.HTTPConnection(u.hostname, u.port or 80, timeout=3600)
    method = msg.get("method")
    params = msg.get("params") or {}
    meta = params.get("_meta") or {}
    headers = {
        "Content-Type": "application/json",
        "Accept": "application/json, text/event-stream",
        "Authorization": "Bearer " + TOKEN,
    }
    version = meta.get("io.modelcontextprotocol/protocolVersion") or _state["version"]
    if version:
        headers["MCP-Protocol-Version"] = version
    if method and "id" in msg:
        headers["Mcp-Method"] = method
        name = params.get("uri") if method == "resources/read" else params.get("name")
        if method in ("tools/call", "prompts/get", "resources/read") and name is not None:
            try:
                name.encode("ascii")
                headers["Mcp-Name"] = name
            except UnicodeEncodeError:
                import base64
                headers["Mcp-Name"] = "=?base64?" + base64.b64encode(name.encode("utf-8")).decode() + "?="
    if _state["session"]:
        headers["Mcp-Session-Id"] = _state["session"]
    body = json.dumps(msg).encode("utf-8")
    msg_id = msg.get("id")
    key = json.dumps(msg_id) if msg_id is not None else None
    if key:
        with _inflight_lock:
            _inflight[key] = conn
    try:
        conn.request("POST", u.path or "/mcp", body=body, headers=headers)
        resp = conn.getresponse()
        sid = resp.getheader("Mcp-Session-Id")
        if sid:
            _state["session"] = sid
        ctype = (resp.getheader("Content-Type") or "").split(";")[0].strip()
        if resp.status == 202:
            resp.read()
            return
        if ctype == "text/event-stream":
            data_lines = []
            while True:
                raw = resp.fp.readline()
                if not raw:
                    break
                line = raw.decode("utf-8").rstrip("\r\n")
                if line == "":
                    if data_lines:
                        emit(json.loads("\n".join(data_lines)))
                        data_lines = []
                    continue
                if line.startswith(":"):
                    continue
                if line.startswith("data:"):
                    data_lines.append(line[5:].lstrip(" "))
            return
        payload = resp.read().decode("utf-8")
        if not payload:
            if resp.status >= 400:
                error_reply(msg_id, -32603, "HTTP %d from the slicer" % resp.status)
            return
        reply = json.loads(payload)
        if method == "initialize" and isinstance(reply.get("result"), dict):
            _state["version"] = reply["result"].get("protocolVersion")
        if reply.get("id") is None and msg_id is not None and "error" in reply:
            reply["id"] = msg_id
        if msg_id is not None:
            emit(reply)
    except (ConnectionError, OSError) as e:
        error_reply(msg_id, -32603, "Cannot reach the slicer at %s (%s). Is it running with the MCP server enabled?" % (URL, e))
    except Exception as e:  # noqa: BLE001 - report everything to the client
        error_reply(msg_id, -32603, "Bridge error: %s" % e)
    finally:
        if key:
            with _inflight_lock:
                _inflight.pop(key, None)
        conn.close()


def main():
    if not TOKEN:
        log("ACNEXT_MCP_TOKEN is not set; copy the configuration from the slicer's Preferences.")
    for raw in sys.stdin:
        raw = raw.strip()
        if not raw:
            continue
        try:
            msg = json.loads(raw)
        except json.JSONDecodeError:
            emit({"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": "Parse error"}})
            continue
        if msg.get("method") == "notifications/cancelled" and not _state["session"]:
            # Stateless revision: cancelling = closing the request's HTTP stream.
            rid = json.dumps((msg.get("params") or {}).get("requestId"))
            with _inflight_lock:
                conn = _inflight.get(rid)
            if conn is not None and conn.sock is not None:
                try:
                    conn.sock.shutdown(2)
                except OSError:
                    pass
            continue
        if msg.get("method") == "initialize":
            post(msg)  # sequential: later requests need the session id
        else:
            threading.Thread(target=post, args=(msg,), daemon=True).start()


if __name__ == "__main__":
    main()
