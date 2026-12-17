#!/usr/bin/env python3
"""End-to-end test of the slicer's built-in MCP server against the running application.

Runs the scenario: read project -> object facts + rendered image -> read/change settings (wall loops, infill,
layer-height preset) -> rotate / auto-orient -> slice -> read results -> change -> slice again -> compare ->
export G-code -> undo in the UI (real Ctrl+Z through xdotool) and check the change was undone.
Plus protocol and security negative tests (wrong token, wrong Origin/Host, outside path, unknown option,
out-of-range value, legacy session rules, header mismatch, unsupported version).

Needs the official MCP Python SDK (pip install mcp) and httpx2 (installed with it).

Usage: e2e_test.py --url http://127.0.0.1:13680/mcp --token TOKEN --exchange DIR --evidence DIR [--xsh x.sh --display N]
"""
import argparse
import asyncio
import base64
import json
import os
import subprocess
import sys
import time

import httpx2
from mcp import Client
from mcp.client.streamable_http import streamable_http_client
from mcp.shared._httpx_utils import create_mcp_http_client

RESULTS = []
TRANSCRIPT = []


def record(name, ok, detail=""):
    RESULTS.append((name, ok, detail))
    print(("PASS " if ok else "FAIL ") + name + (("  -- " + detail) if detail else ""), flush=True)


def log(kind, payload):
    TRANSCRIPT.append({"t": time.strftime("%H:%M:%S"), "kind": kind, "data": payload})


def sc(result):
    """structuredContent of a CallToolResult as dict."""
    return result.structured_content if result.structured_content is not None else {}


def text_of(result):
    return "\n".join(c.text for c in result.content if getattr(c, "type", "") == "text")


async def call(client, name, args=None, progress=None, expect_error=False):
    t0 = time.time()
    res = await client.call_tool(name, args or {}, progress_callback=progress)
    dt = time.time() - t0
    entry = {"tool": name, "args": args or {}, "isError": bool(res.is_error), "seconds": round(dt, 2)}
    s = sc(res)
    entry["structured"] = s if len(json.dumps(s)) < 6000 else {"(truncated)": json.dumps(s)[:6000]}
    if res.is_error:
        entry["error_text"] = text_of(res)
    log("tools/call", entry)
    if res.is_error and not expect_error:
        raise AssertionError(f"{name} failed: {text_of(res)}")
    return res


def raw_post(url, token, body, headers=None):
    h = {"Content-Type": "application/json", "Accept": "application/json, text/event-stream"}
    if token is not None:
        h["Authorization"] = "Bearer " + token
    h.update(headers or {})
    r = httpx2.post(url, content=json.dumps(body), headers=h, timeout=30)
    log("raw", {"request_headers": {k: ("Bearer ***" if k == "Authorization" else v) for k, v in h.items()}, "body": body,
                "status": r.status_code, "response": r.text[:800]})
    return r


def modern_meta():
    return {"io.modelcontextprotocol/protocolVersion": "2026-07-28",
            "io.modelcontextprotocol/clientInfo": {"name": "e2e-raw", "version": "1"},
            "io.modelcontextprotocol/clientCapabilities": {}}


def negative_http_tests(url, token):
    port = url.split(":")[2].split("/")[0]
    disc = {"jsonrpc": "2.0", "id": 1, "method": "server/discover", "params": {"_meta": modern_meta()}}
    mh = {"MCP-Protocol-Version": "2026-07-28", "Mcp-Method": "server/discover"}

    r = raw_post(url, None, disc, mh)
    record("no token -> 401", r.status_code == 401, str(r.status_code))
    r = raw_post(url, "wrong-token", disc, mh)
    record("wrong token -> 401", r.status_code == 401 and "WWW-Authenticate" in r.headers, str(r.status_code))
    r = raw_post(url, token, disc, dict(mh, Origin="https://evil.example"))
    record("foreign Origin -> 403", r.status_code == 403, str(r.status_code))
    r = raw_post(url, token, disc, dict(mh, Origin=f"http://127.0.0.1:{port}"))
    record("same Origin accepted", r.status_code == 200, str(r.status_code))
    r = raw_post(url, token, disc, dict(mh, Host="attacker.example:" + port))
    record("foreign Host (DNS rebinding) -> 403", r.status_code == 403, str(r.status_code))
    r = httpx2.get(url, headers={"Authorization": "Bearer " + token, "Accept": "text/event-stream"}, timeout=10)
    log("raw", {"request": "GET " + url, "status": r.status_code})
    record("GET stream -> 405", r.status_code == 405, str(r.status_code))
    r = raw_post(url, token, disc)  # modern body without the required headers
    record("modern request without MCP headers -> 400 -32020", r.status_code == 400 and r.json()["error"]["code"] == -32020, r.text[:120])
    bad = json.loads(json.dumps(disc))
    bad["params"]["_meta"]["io.modelcontextprotocol/protocolVersion"] = "1999-01-01"
    r = raw_post(url, token, bad, {"MCP-Protocol-Version": "1999-01-01", "Mcp-Method": "server/discover"})
    ok = r.status_code == 400 and r.json()["error"]["code"] == -32022 and "2026-07-28" in r.json()["error"]["data"]["supported"]
    record("unsupported protocol version -> 400 -32022 with supported list", ok, r.text[:160])
    r = raw_post(url, token, disc, mh)
    ok = r.status_code == 200 and r.json()["result"]["resultType"] == "complete" and "2026-07-28" in r.json()["result"]["supportedVersions"]
    record("server/discover (2026-07-28)", ok, r.text[:160])
    r = raw_post(url, token, {"jsonrpc": "2.0", "id": 2, "method": "nope/x", "params": {"_meta": modern_meta()}},
                 {"MCP-Protocol-Version": "2026-07-28", "Mcp-Method": "nope/x"})
    record("unknown method (modern) -> 404 -32601", r.status_code == 404 and r.json()["error"]["code"] == -32601, str(r.status_code))
    r = raw_post(url, token, {"jsonrpc": "2.0", "id": 3, "method": "tools/call",
                              "params": {"name": "get_project", "arguments": {}, "_meta": modern_meta()}},
                 {"MCP-Protocol-Version": "2026-07-28", "Mcp-Method": "tools/call", "Mcp-Name": "list_objects"})
    record("Mcp-Name mismatch -> 400 -32020", r.status_code == 400 and r.json()["error"]["code"] == -32020, str(r.status_code))

    # Legacy (2025-11-25) handshake and session rules.
    init = {"jsonrpc": "2.0", "id": 1, "method": "initialize",
            "params": {"protocolVersion": "2025-11-25", "capabilities": {}, "clientInfo": {"name": "e2e-legacy", "version": "1"}}}
    r = raw_post(url, token, init)
    sid = r.headers.get("Mcp-Session-Id")
    record("legacy initialize -> session id", r.status_code == 200 and bool(sid) and r.json()["result"]["protocolVersion"] == "2025-11-25", str(sid))
    r = raw_post(url, token, {"jsonrpc": "2.0", "method": "notifications/initialized"},
                 {"Mcp-Session-Id": sid, "MCP-Protocol-Version": "2025-11-25"})
    record("legacy notification -> 202", r.status_code == 202, str(r.status_code))
    r = raw_post(url, token, {"jsonrpc": "2.0", "id": 2, "method": "tools/list"}, {"Mcp-Session-Id": sid, "MCP-Protocol-Version": "2025-11-25"})
    record("legacy tools/list in session", r.status_code == 200 and len(r.json()["result"]["tools"]) > 10, str(r.status_code))
    r = raw_post(url, token, {"jsonrpc": "2.0", "id": 3, "method": "tools/list"}, {"Mcp-Session-Id": "deadbeef", "MCP-Protocol-Version": "2025-11-25"})
    record("unknown session -> 404", r.status_code == 404, str(r.status_code))
    r = raw_post(url, token, {"jsonrpc": "2.0", "id": 4, "method": "tools/list"})
    record("no session and no _meta -> 400", r.status_code == 400, str(r.status_code))
    r = httpx2.delete(url, headers={"Authorization": "Bearer " + token, "Mcp-Session-Id": sid}, timeout=10)
    record("legacy DELETE session -> 200", r.status_code == 200, str(r.status_code))
    r = raw_post(url, token, {"jsonrpc": "2.0", "id": 5, "method": "tools/list"}, {"Mcp-Session-Id": sid, "MCP-Protocol-Version": "2025-11-25"})
    record("deleted session -> 404", r.status_code == 404, str(r.status_code))


async def scenario(args):
    http = create_mcp_http_client(headers={"Authorization": "Bearer " + args.token})
    transport = streamable_http_client(args.url, http_client=http)
    async with Client(transport, mode="auto", read_timeout_seconds=900) as client:
        record("SDK connected (protocol %s)" % client.protocol_version, client.protocol_version == "2026-07-28")
        tools = await client.list_tools()
        names = sorted(t.name for t in tools.tools)
        log("tools/list", names)
        record("tools/list (%d tools)" % len(names), len(names) >= 30)
        ro = {t.name: t.annotations.read_only_hint for t in tools.tools}
        record("annotations: get_project read-only, set_settings not", ro.get("get_project") is True and ro.get("set_settings") is False)
        res = await client.list_resources()
        record("resources/list", len(res.resources) >= 3, ", ".join(str(r.uri) for r in res.resources))
        rr = await client.read_resource("slicer://project/summary")
        record("resources/read project summary", "plates" in rr.contents[0].text)
        pr = await client.list_prompts()
        record("prompts/list", len(pr.prompts) >= 3, ", ".join(p.name for p in pr.prompts))
        gp = await client.get_prompt("review_printability", {"focus": "overhangs"})
        record("prompts/get", "overhangs" in gp.messages[0].content.text)

        # ---- read project and object
        proj = sc(await call(client, "get_project"))
        record("get_project", proj.get("objects_total", 0) >= 1, f"{proj.get('project_name')} printer={proj['presets']['printer']['name']}")
        objs = sc(await call(client, "list_objects"))["objects"]
        obj = objs[0]
        oid = obj["object_id"]
        record("list_objects", obj["triangles"] > 1000, f"id={oid} name={obj['name']} size={obj['size_mm']} volume={obj['volume_mm3']}")
        det = sc(await call(client, "get_object", {"object_id": oid}))
        record("get_object mesh health", "mesh_health" in det and "open_edges" in det["mesh_health"], json.dumps(det["mesh_health"]))
        for view in ("iso", "front"):
            img = await call(client, "render_view", {"object_id": oid, "view": view, "size": 512})
            imgs = [c for c in img.content if getattr(c, "type", "") == "image"]
            ok = bool(imgs) and imgs[0].mime_type == "image/png"
            if ok:
                path = os.path.join(args.evidence, f"render_{view}.png")
                with open(path, "wb") as f:
                    f.write(base64.b64decode(imgs[0].data))
            record(f"render_view {view} -> PNG", ok, path if ok else text_of(img))

        # ---- settings
        found = sc(await call(client, "search_options", {"query": "wall loops"}))
        record("search_options 'wall loops'", any(o["key"] == "wall_loops" for o in found["options"]))
        cur = sc(await call(client, "get_settings", {"keys": ["wall_loops", "sparse_infill_density", "layer_height"], "include_definitions": True}))
        vals = {s["key"]: s["value"] for s in cur["settings"]}
        record("get_settings", "wall_loops" in vals, json.dumps(vals))
        e = await call(client, "set_settings", {"values": {"wall_loop": 3}}, expect_error=True)
        record("unknown option -> did-you-mean", e.is_error and "wall_loops" in text_of(e), text_of(e)[:160])
        e = await call(client, "set_settings", {"values": {"wall_loops": -2}}, expect_error=True)
        record("out-of-range value rejected", e.is_error and "minimum" in text_of(e), text_of(e)[:160])
        e = await call(client, "set_settings", {"values": {"sparse_infill_pattern": "spaghetti"}}, expect_error=True)
        record("invalid enum rejected with choices", e.is_error and "gyroid" in text_of(e), text_of(e)[:160])
        e = await call(client, "get_object", {"object_id": oid, "detail": True}, expect_error=True)
        record("unknown argument rejected", e.is_error and "Unknown argument" in text_of(e), text_of(e)[:120])

        presets = sc(await call(client, "list_presets", {"preset_type": "process"}))["presets"]
        selected = next(p for p in presets if p.get("selected"))
        record("list_presets process", bool(selected), f"selected={selected['name']} ({len(presets)} compatible)")
        # The Kobra S1 ships one process preset; make a finer layer-height preset and switch between them.
        await call(client, "set_settings", {"values": {"layer_height": 0.16}})
        sv = sc(await call(client, "save_preset", {"preset_type": "process", "name": "MCP test 0.16mm", "overwrite": True}))
        record("save_preset (0.16 mm layer height)", sv["saved_as"] == "MCP test 0.16mm")
        back = sc(await call(client, "select_preset", {"preset_type": "process", "name": selected["name"]}))
        record("select_preset back to the system preset", abs(back.get("layer_height_mm", 0) - selected["layer_height_mm"]) < 1e-6,
               f"layer_height_mm={back.get('layer_height_mm')}")
        sel = sc(await call(client, "select_preset", {"preset_type": "process", "name": "MCP test 0.16mm"}))
        record("select_preset (layer-height preset 0.16 mm)", abs(sel.get("layer_height_mm", 0) - 0.16) < 1e-6, f"layer_height_mm={sel.get('layer_height_mm')}")
        ch = sc(await call(client, "set_settings", {"values": {"wall_loops": 3, "sparse_infill_density": "25%"}}))
        record("set_settings project", len(ch["changes"]) == 2, json.dumps(ch["changes"]))
        e = await call(client, "select_preset", {"preset_type": "process", "name": selected["name"]}, expect_error=True)
        record("select_preset refuses with unsaved changes", e.is_error and "unsaved" in text_of(e), text_of(e)[:140])
        diff = sc(await call(client, "get_preset_changes", {"preset_type": "process"}))
        keys = [c["key"] for c in diff["process"]["changes"]]
        record("get_preset_changes", "wall_loops" in keys and "sparse_infill_density" in keys, ", ".join(keys))
        ov = sc(await call(client, "set_settings", {"object_id": oid, "values": {"top_shell_layers": 5}}))
        record("set_settings per object (undoable)", ov["scope"] == "object", json.dumps(ov["changes"]))

        # ---- geometry change: rotate
        before = sc(await call(client, "get_object", {"object_id": oid}))["instance_list"][0]
        tr = sc(await call(client, "transform_object", {"object_id": oid, "rotate_by_deg": [0, 0, 90]}))
        rz = tr["after"]["rotation_deg"][2]
        record("transform_object rotate 90 deg", abs(abs(rz - before["rotation_deg"][2]) - 90) < 0.5 or abs(abs(rz - before["rotation_deg"][2]) - 270) < 0.5,
               f"before={before['rotation_deg']} after={tr['after']['rotation_deg']}")

        # ---- slice 1
        progress = []

        async def on_progress(p, total, message):
            progress.append((p, total, message))

        s1 = sc(await call(client, "slice", {"include": ["time_by_feature", "objects"]}, progress=on_progress))
        p1 = s1["plates"][0]
        record("slice #1", p1["estimated_time_s"] > 0 and p1["layer_count"] > 0,
               f"time={p1['estimated_time']} layers={p1['layer_count']} filament={p1['totals']['filament_g']} g in {s1['elapsed_s']} s")
        record("progress notifications received", len(progress) >= 2 and progress[-1][0] == 100, f"{len(progress)} notifications, last={progress[-1] if progress else None}")
        lr = sc(await call(client, "get_slice_result", {"include": ["layers"], "layer_limit": 5}))
        record("get_slice_result layers", len(lr["layers"]) == 5, json.dumps(lr["layers"][:2]))

        # ---- change and slice 2, compare
        await call(client, "set_settings", {"values": {"sparse_infill_density": "10%", "wall_loops": 2}})
        s2 = sc(await call(client, "slice", {"include": ["time_by_feature"]}, progress=on_progress))
        p2 = s2["plates"][0]
        cmp = {"time_s": [p1["estimated_time_s"], p2["estimated_time_s"]], "filament_g": [p1["totals"]["filament_g"], p2["totals"]["filament_g"]]}
        log("compare", cmp)
        record("slice #2 differs (less infill/walls -> less filament)", p2["totals"]["filament_g"] < p1["totals"]["filament_g"], json.dumps(cmp))

        # ---- export G-code
        e = await call(client, "export_gcode", {"path": "/tmp/outside.gcode"}, expect_error=True)
        record("path outside exchange folder rejected", e.is_error and "outside" in text_of(e), text_of(e)[:150])
        e = await call(client, "export_gcode", {"path": "../escape.gcode"}, expect_error=True)
        record("path traversal (..) rejected", e.is_error and "outside" in text_of(e), text_of(e)[:150])
        ex = sc(await call(client, "export_gcode", {"path": "benchy_mcp.gcode", "overwrite": True}))
        ok = os.path.exists(ex["path"]) and os.path.getsize(ex["path"]) > 10000
        record("export_gcode into exchange folder", ok, f"{ex['path']} {ex.get('size_bytes')} bytes")
        st = sc(await call(client, "export_model", {"scope": "object", "object_id": oid, "format": "stl", "path": "benchy.stl", "overwrite": True}))
        record("export_model STL", os.path.exists(st["path"]), f"{st['path']} triangles={st['triangles']}")

        # ---- undo in the UI (real Ctrl+Z)
        hist = sc(await call(client, "get_ui_state"))["history"]
        record("undo history lists MCP steps", any("MCP" in h for h in hist["undo"]), json.dumps(hist["undo"][:5]))
        if args.xsh:
            await call(client, "switch_tab", {"tab": "prepare"})
            await call(client, "focus_camera", {"target": "all"})
            subprocess.run([args.xsh, args.display, os.path.join(args.evidence, "before_undo.png"), "1"], check=False)
            # Click into the 3D view to give it focus, then Ctrl+Z (undoes the per-object setting first, then the rotation).
            subprocess.run([args.xsh, args.display, "-", "1", "mousemove", "900", "600", "click", "1"], check=False)
            await call(client, "select_objects", {"object_ids": []})
            undo_ok = False
            for i in range(4):
                subprocess.run([args.xsh, args.display, "-", "1.5", "key", "ctrl+z"], check=False)
                now = sc(await call(client, "get_object", {"object_id": oid}))
                if abs(now["instance_list"][0]["rotation_deg"][2] - before["rotation_deg"][2]) < 0.5:
                    undo_ok = True
                    break
            subprocess.run([args.xsh, args.display, os.path.join(args.evidence, "after_undo.png"), "1"], check=False)
            record("Ctrl+Z in the app undid the MCP rotation", undo_ok,
                   f"rotation now {now['instance_list'][0]['rotation_deg']} (was {before['rotation_deg']}), presses={i + 1}")
            # The per-object override was the step before the rotation: one more Ctrl+Z.
            subprocess.run([args.xsh, args.display, "-", "1.5", "key", "ctrl+z"], check=False)
            obj_after = sc(await call(client, "get_object", {"object_id": oid}))
            record("Ctrl+Z also undid the MCP per-object setting", "top_shell_layers" not in obj_after["object_settings"],
                   json.dumps(obj_after["object_settings"]))

        # ---- auto-orient (runs the app's job and waits)
        ao = sc(await call(client, "auto_orient", {"object_ids": [oid]}))
        record("auto_orient", "after" in ao, json.dumps(ao["after"][0]["size_mm"]))
        await call(client, "undo")

        # ---- replace mesh round trip (decimated outside the app)
        if args.decimate:
            ob = sc(await call(client, "export_model", {"scope": "object", "object_id": oid, "format": "stl", "coordinates": "object",
                                                      "path": "benchy_object.stl", "overwrite": True}))
            dec_path = os.path.join(os.path.dirname(ob["path"]), "benchy_decimated.stl")
            out = subprocess.run([sys.executable, args.decimate, ob["path"], dec_path, "0.6"], capture_output=True, text=True)
            log("external tool", {"cmd": "decimate_stl.py", "stdout": out.stdout, "stderr": out.stderr})
            rp = sc(await call(client, "replace_object_mesh", {"object_id": oid, "path": "benchy_decimated.stl"}))
            record("replace_object_mesh with an externally modified mesh", rp["after"]["triangles"] < rp["before"]["triangles"],
                   f"triangles {rp['before']['triangles']} -> {rp['after']['triangles']}, size {rp['before'].get('size_mm')} -> {rp['after'].get('size_mm')}")
            img = await call(client, "render_view", {"object_id": oid, "view": "iso", "size": 512})
            for c in img.content:
                if getattr(c, "type", "") == "image":
                    with open(os.path.join(args.evidence, "render_decimated.png"), "wb") as f:
                        f.write(base64.b64decode(c.data))
            s3 = sc(await call(client, "slice", {}))
            record("slice after replacement", s3["plates"][0]["estimated_time_s"] > 0, s3["plates"][0]["estimated_time"])
            await call(client, "undo")
            back = sc(await call(client, "get_object", {"object_id": oid}))
            record("undo restores the original mesh", back["triangles"] == rp["before"]["triangles"], str(back["triangles"]))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", required=True)
    ap.add_argument("--token", required=True)
    ap.add_argument("--evidence", required=True)
    ap.add_argument("--xsh")
    ap.add_argument("--display")
    ap.add_argument("--decimate", help="path of decimate_stl.py: run the replace-mesh round trip")
    ap.add_argument("--only", choices=["negative", "scenario", "all"], default="all")
    args = ap.parse_args()
    os.makedirs(args.evidence, exist_ok=True)
    try:
        if args.only in ("negative", "all"):
            negative_http_tests(args.url, args.token)
        if args.only in ("scenario", "all"):
            asyncio.run(scenario(args))
    except Exception as e:  # noqa: BLE001
        import traceback
        traceback.print_exc()
        record("scenario aborted", False, repr(e))
    finally:
        with open(os.path.join(args.evidence, f"transcript-{args.only}.json"), "w") as f:
            json.dump(TRANSCRIPT, f, indent=1)
        passed = sum(1 for r in RESULTS if r[1])
        print(f"\n{passed}/{len(RESULTS)} checks passed")
        with open(os.path.join(args.evidence, f"results-{args.only}.txt"), "w") as f:
            for n, ok, d in RESULTS:
                f.write(("PASS " if ok else "FAIL ") + n + (("  -- " + d) if d else "") + "\n")
            f.write(f"\n{passed}/{len(RESULTS)} checks passed\n")
    sys.exit(0 if all(r[1] for r in RESULTS) else 1)


if __name__ == "__main__":
    main()
