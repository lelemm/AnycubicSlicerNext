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

        if args.exchange:
            await new_tools(client, args, oid, args.exchange)


def write_box_stl(path, x0, y0, z0, x1, y1, z1):
    """ASCII STL of an axis-aligned box (outward normals), for the multi-part import test."""
    v = [(x0, y0, z0), (x1, y0, z0), (x1, y1, z0), (x0, y1, z0), (x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1)]
    faces = [(0, 2, 1), (0, 3, 2), (4, 5, 6), (4, 6, 7), (0, 1, 5), (0, 5, 4), (1, 2, 6), (1, 6, 5), (2, 3, 7), (2, 7, 6), (3, 0, 4), (3, 4, 7)]
    with open(path, "w") as f:
        f.write("solid box\n")
        for a, b, c in faces:
            f.write("facet normal 0 0 0\nouter loop\n")
            for i in (a, b, c):
                f.write("vertex %g %g %g\n" % v[i])
            f.write("endloop\nendfacet\n")
        f.write("endsolid box\n")


def parse_gcode(path):
    """Independent G-code reading (what agents did by hand): tool changes with the Z where they happen and the peak
    volumetric flow of extrusion moves (relative E only)."""
    import math
    import re
    x = y = z = 0.0
    f = 0.0
    relative = False
    tchanges = []
    peak = 0.0
    area = math.pi * (1.75 / 2) ** 2
    num = re.compile(r"([XYZEF])(-?[0-9.]+)")
    seen = in_travel = retracted = seg_retracted = False
    seg_len = 0.0
    travels = travels_retracted = 0
    for line in open(path, errors="replace"):
        if line.startswith("; EXECUTABLE_BLOCK_END"):
            break
        code = line.split(";", 1)[0].strip()
        if not code:
            continue
        if code.startswith("M83"):
            relative = True
        elif code.startswith("M82"):
            relative = False
        elif re.match(r"^T\d+$", code):
            tchanges.append((int(code[1:]), z))
        elif code.startswith(("G0 ", "G1 ")):
            a = dict(num.findall(code))
            nx, ny, nz = float(a.get("X", x)), float(a.get("Y", y)), float(a.get("Z", z))
            f = float(a.get("F", f * 60)) / 60.0
            e = float(a.get("E", 0))
            d = math.hypot(nx - x, ny - y)
            if relative and e > 0 and d >= 0.1 and f > 0:  # same rule as the server: short segments are rounding noise
                peak = max(peak, e * area * f / d)
            # Travels between two extrusions (>= 2 mm), retracted if E < 0 (retract or wipe) since the last extrusion.
            if e < 0:
                retracted = True
            if e > 0 and d == 0:
                retracted = False
            if e > 0 and d > 0:
                if in_travel:
                    in_travel = False
                    if seg_len >= 2.0:
                        travels += 1
                        travels_retracted += seg_retracted
                seen, retracted = True, False
            elif d > 0 and e == 0 and seen:
                if not in_travel:
                    in_travel, seg_len, seg_retracted = True, 0.0, False
                seg_len += d
                seg_retracted |= retracted
            x, y, z = nx, ny, nz
    return {"tool_changes": tchanges, "peak_flow": peak, "relative_e": relative, "travels": travels, "travels_retracted": travels_retracted}


def feature(insp, name):
    return next((f for f in insp["features"] if f["feature"] == name), None)


async def new_tools(client, args, oid, exchange):
    """Tools added after real use: plate type, filament colour, multi-part objects with a filament per part,
    per-object brim, support blockers (volume and paint), prime tower position, toolpath inspection."""
    # ---- project options agents looked for in set_settings
    e = await call(client, "set_settings", {"values": {"curr_bed_type": "Textured PEI Plate"}}, expect_error=True)
    record("set_settings curr_bed_type points to set_bed_type", e.is_error and "set_bed_type" in text_of(e), text_of(e)[:140])

    # ---- plate type
    proj = sc(await call(client, "get_project"))
    old_bed = proj["bed_type"]
    e = await call(client, "set_bed_type", {"bed_type": "Glass"}, expect_error=True)
    record("set_bed_type unknown type lists the supported ones", e.is_error and "supports" in text_of(e), text_of(e)[:160])
    supported = [t for t in text_of(e).split("supports: ")[-1].rstrip(".").split(", ")]
    target = "Textured PEI Plate" if "Textured PEI Plate" in supported and old_bed != "Textured PEI Plate" else next(t for t in supported if t != old_bed)
    bt = sc(await call(client, "set_bed_type", {"bed_type": target}))
    proj = sc(await call(client, "get_project"))
    record("set_bed_type changes the plate type", proj["bed_type"] == target and bt["old"] == old_bed and len(bt["bed_temperatures"]) >= 1,
           f"{old_bed} -> {proj['bed_type']}, temps={bt['bed_temperatures']}")

    # ---- filament colour
    nfil = len(proj["presets"]["filaments"])
    record("project has two filament slots for the multi-material checks", nfil >= 2, f"{nfil} filaments")
    col = sc(await call(client, "set_filament_color", {"filament": nfil, "color": "#8744B4"}))
    proj = sc(await call(client, "get_project"))
    record("set_filament_color", proj["presets"]["filaments"][nfil - 1]["color"].upper() == "#8744B4", f"{col['old']} -> {col['new']}")

    # ---- two files as the parts of one object, a filament per part, relative positions kept
    write_box_stl(os.path.join(exchange, "part_low.stl"), 20, 20, 0, 40, 40, 10)
    write_box_stl(os.path.join(exchange, "part_high.stl"), 24, 24, 10, 36, 36, 16)
    imp = sc(await call(client, "import_parts", {"paths": ["part_low.stl", "part_high.stl"], "name": "two_parts", "filaments": [1, nfil]}))
    parts = {p["name"]: p for p in imp["parts"]}
    low, high = parts["part_low"], parts["part_high"]
    aligned = abs(high["bounding_box_mm"]["min"][2] - low["bounding_box_mm"]["max"][2]) < 0.01 and \
        abs((high["bounding_box_mm"]["min"][0] - low["bounding_box_mm"]["min"][0]) - 4) < 0.01
    kept = abs(low["bounding_box_mm"]["min"][0] - 20) < 0.01 and abs(low["bounding_box_mm"]["min"][1] - 20) < 0.01
    record("import_parts: one object, two parts, relative positions and file coordinates kept", len(imp["parts"]) == 2 and aligned and kept,
           json.dumps({k: v["bounding_box_mm"] for k, v in parts.items()}))
    record("import_parts: filament per part", high["filament"] == nfil and low["filament"] == 1, f"low={low['filament']} high={high['filament']}")
    two = imp["object_id"]
    hi_idx = high["volume_index"]
    sp = sc(await call(client, "set_part_filament", {"object_id": two, "volume_index": hi_idx, "filament": 1}))
    sp2 = sc(await call(client, "set_part_filament", {"object_id": two, "volume_index": hi_idx, "filament": nfil}))
    det = sc(await call(client, "get_object", {"object_id": two}))
    record("set_part_filament", sp["new_filament"] == 1 and sp2["new_filament"] == nfil and det["volumes"][hi_idx]["filament"] == nfil,
           f"{sp['old_filament']} -> 1 -> {sp2['new_filament']}")

    # ---- brim on one object only (per-object settings), prime tower placed, slice, inspect
    await call(client, "set_settings", {"values": {"brim_type": "no_brim", "enable_prime_tower": True, "enable_support": False}})
    await call(client, "set_settings", {"object_id": two, "values": {"brim_type": "outer_only", "brim_width": 4}})
    pt = sc(await call(client, "set_prime_tower_position", {"x_mm": 170, "y_mm": 190}))
    proj = sc(await call(client, "get_project"))
    record("set_prime_tower_position", proj["plates"][0].get("prime_tower_position_mm") == [170, 190], json.dumps(pt))
    await call(client, "undo")
    proj = sc(await call(client, "get_project"))
    record("undo restores the prime tower position", proj["plates"][0].get("prime_tower_position_mm") == pt["old"],
           f"now {proj['plates'][0].get('prime_tower_position_mm')}, was {pt['old']}")
    await call(client, "set_prime_tower_position", {"x_mm": 170, "y_mm": 190})
    await call(client, "slice", {})
    insp = sc(await call(client, "inspect_toolpaths", {}))
    log("inspect_toolpaths", insp)
    tc = insp["tool_changes"]
    change = next((c for c in tc["list"] if c["to_filament"] == nfil), None)
    record("inspect_toolpaths: change to the second filament at the height where its part starts",
           change is not None and 10.0 <= change["z_mm"] <= 10.6, json.dumps(tc["list"][:4]))
    tower = feature(insp, "Prime tower")
    tbrim = sc(await call(client, "get_settings", {"keys": ["prime_tower_brim_width"]}))["settings"][0]["value"]
    tbrim = max(float(tbrim), 0.0) if isinstance(tbrim, (int, float)) else 0.0
    # The extent includes the tower's own brim, around the corner that was set.
    record("inspect_toolpaths: prime tower where it was placed", tower is not None
           and abs(tower["xy_extent_mm"]["min"][0] - (170 - tbrim)) < 1.0 and abs(tower["xy_extent_mm"]["min"][1] - (190 - tbrim)) < 1.0,
           json.dumps({"extent": tower["xy_extent_mm"] if tower else None, "tower_brim_mm": tbrim}))
    brim = feature(insp, "Brim")
    record("per-object brim only around that object", brim is not None and brim["xy_extent_mm"]["max"][0] < 46 and brim["xy_extent_mm"]["min"][0] > 14,
           json.dumps(brim["xy_extent_mm"] if brim else None))
    fl = insp["flow"]
    record("inspect_toolpaths: peak volumetric flow and filament limits", fl["peak"] and fl["peak"]["mm3_per_s"] > 0 and len(fl["filament_limits"]) >= 2,
           json.dumps(fl["peak"]))
    tr = insp["travels"]
    record("inspect_toolpaths: travels with/without retraction", tr["count"] > 0 and tr["with_retraction"] + tr["without_retraction"] == tr["count"],
           f"count={tr['count']} retracted={tr['with_retraction']} z_hop={tr['with_z_hop']}")
    ex = sc(await call(client, "export_gcode", {"path": "two_parts.gcode", "overwrite": True}))
    g = parse_gcode(ex["path"])
    first_to_2 = next((zz for t, zz in g["tool_changes"] if t == nfil - 1), None)
    record("inspect_toolpaths agrees with the exported G-code: tool changes and their height",
           len(g["tool_changes"]) == tc["total"] and first_to_2 is not None and abs(first_to_2 - change["z_mm"]) < 0.6,
           f"G-code T commands={len(g['tool_changes'])} (first to T{nfil - 1} at z~{first_to_2}), inspect total={tc['total']} (z {change['z_mm'] if change else None})")
    record("inspect_toolpaths agrees with the exported G-code: peak volumetric flow",
           g["relative_e"] and abs(g["peak_flow"] - fl["peak"]["mm3_per_s"]) <= 0.03 * g["peak_flow"] + 0.05,
           f"G-code {g['peak_flow']:.2f} mm3/s, inspect {fl['peak']['mm3_per_s']} mm3/s")
    record("inspect_toolpaths agrees with the exported G-code: travels and retractions",
           g["travels"] == tr["count"] and g["travels_retracted"] == tr["with_retraction"],
           f"G-code {g['travels']} travels / {g['travels_retracted']} retracted, inspect {tr['count']} / {tr['with_retraction']}")
    reg = sc(await call(client, "inspect_toolpaths", {"features": ["Outer wall"], "box_min_mm": [20, 20, 0], "box_max_mm": [40, 40, 5]}))
    ow = feature(reg, "Outer wall")
    record("inspect_toolpaths: region and feature filter", ow is not None and ow["z_range_mm"][1] <= 5.001 and ow["xy_extent_mm"]["max"][0] <= 40.001
           and len(reg["features"]) == 1, json.dumps(ow["xy_extent_mm"] if ow else reg.get("features_note")))

    # ---- support blocker volume on the Benchy
    bb = sc(await call(client, "get_object", {"object_id": oid}))["instance_list"][0]["bounding_box_mm"]
    lo = [bb["min"][0] - 1, bb["min"][1] - 1, -1]
    hi = [bb["max"][0] + 1, bb["max"][1] + 1, bb["max"][2] + 1]
    await call(client, "set_settings", {"values": {"enable_support": True, "support_type": "normal(auto)", "support_on_build_plate_only": False,
                                                  "support_threshold_angle": 50}})
    await call(client, "slice", {})
    base = feature(sc(await call(client, "inspect_toolpaths", {"features": ["Support"], "box_min_mm": lo, "box_max_mm": hi})), "Support")
    base_len = base["length_mm"] if base else 0
    av = sc(await call(client, "add_volume", {"object_id": oid, "type": "support_blocker", "shape": "box",
                                             "size_mm": [hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]],
                                             "center_mm": [(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2]}))
    det = sc(await call(client, "get_object", {"object_id": oid}))
    record("add_volume support_blocker", any(v["type"] == "support_blocker" for v in det["volumes"]), json.dumps(av["bounding_box_mm"]))
    await call(client, "slice", {})
    blk = feature(sc(await call(client, "inspect_toolpaths", {"features": ["Support"], "box_min_mm": lo, "box_max_mm": hi})), "Support")
    record("support blocker removes the supports (inspect_toolpaths in the region)", base_len > 0 and blk is None,
           f"support length before {base_len} mm, after {blk['length_mm'] if blk else 0} mm")
    await call(client, "undo")
    det = sc(await call(client, "get_object", {"object_id": oid}))
    record("undo removes the added blocker", not any(v["type"] == "support_blocker" for v in det["volumes"]), str(len(det["volumes"])))

    # ---- support painting by region
    dry = sc(await call(client, "paint_supports", {"object_id": oid, "state": "blocker", "box_min_mm": lo, "box_max_mm": hi,
                                                  "facing_down_within_deg": 89, "dry_run": True}))
    pa = sc(await call(client, "paint_supports", {"object_id": oid, "state": "blocker", "box_min_mm": lo, "box_max_mm": hi,
                                                 "facing_down_within_deg": 89}))
    det = sc(await call(client, "get_object", {"object_id": oid}))
    painted = sum(v.get("support_paint", {}).get("blocker_triangles", 0) for v in det["volumes"])
    record("paint_supports marks triangles (dry run = real selection)", dry["triangles_selected"] > 0 and dry["triangles_selected"] == pa["triangles_selected"]
           and painted > 0, f"selected={pa['triangles_selected']} painted={painted} area={pa['volumes'][0]['area_mm2']} mm2")
    await call(client, "slice", {})
    pnt = feature(sc(await call(client, "inspect_toolpaths", {"features": ["Support"], "box_min_mm": lo, "box_max_mm": hi})), "Support")
    pnt_len = pnt["length_mm"] if pnt else 0
    record("painted blockers reduce the supports", pnt_len < 0.5 * base_len, f"support length {base_len} -> {pnt_len} mm")
    await call(client, "undo")
    det = sc(await call(client, "get_object", {"object_id": oid}))
    record("undo removes the support paint", not any("support_paint" in v for v in det["volumes"]), "")

    # ---- leave the project as it was for the rest of the run
    await call(client, "set_bed_type", {"bed_type": old_bed})
    await call(client, "set_settings", {"values": {"enable_support": None, "support_type": None, "support_on_build_plate_only": None,
                                                  "brim_type": None, "enable_prime_tower": None, "support_threshold_angle": None}})


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", required=True)
    ap.add_argument("--token", required=True)
    ap.add_argument("--evidence", required=True)
    ap.add_argument("--xsh")
    ap.add_argument("--display")
    ap.add_argument("--decimate", help="path of decimate_stl.py: run the replace-mesh round trip")
    ap.add_argument("--exchange", help="exchange folder of the server: run the checks of the tools added after real use")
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
