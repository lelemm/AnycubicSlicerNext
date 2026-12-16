# MCP server (AI assistant connection)

AnycubicSlicerNext contains a [Model Context Protocol](https://modelcontextprotocol.io) server. When it is
switched on, an AI assistant running on the same computer (Claude Desktop, Claude Code or any other MCP client)
can connect to the running slicer and:

- **read** what is loaded: project, plates, presets, objects with their size, volume, triangles, transforms,
  overrides, modifiers and mesh health, rendered images of an object or plate, and the slicing results;
- **change** settings (any process, filament or printer option, at project level or per object / per part),
  presets, application preferences (safe subset) and the scene (import, replace a mesh, move / rotate / scale,
  auto-orient, arrange, copies, delete, split, filament assignment, plates, simplify);
- **slice** and read the outcome (time, filament per filament in m and g, cost, time per feature, layers,
  warnings), then iterate: inspect, propose, apply, slice, compare, and export the G-code.

Every tool is a thin wrapper around something the application already does; the server does not compute its own
estimates or analyses. When the app cannot do something (for example mesh repair outside Windows) the tool says so.

**Nothing is sent to a printer.** No tool can start, stop or affect a print, heat, move axes or upload files to a
printer.

## Enabling it

1. Open **Preferences** (application menu > Preferences), section **AI assistant (MCP)**.
2. Turn on **Allow AI assistants to connect (MCP server)**. It is off by default.
3. Use **Copy configuration** (HTTP clients such as Claude Code) or **Copy for Claude Desktop** (clients that only
   start commands) and paste the result into the client's configuration.

While the server is on, an **Assistant** indicator is shown next to the slice buttons: grey when no assistant is
active, green while an assistant is talking to the app (requests in the last 15 s), red if the server could not
start (for example the port is in use). Clicking it opens the **activity log**.

### Claude Code

Paste the copied JSON into the project's `.mcp.json`, or run:

```sh
claude mcp add --transport http anycubic-slicer http://127.0.0.1:13680/mcp \
  --header "Authorization: Bearer <token from Preferences>"
```

The copied configuration looks like this:

```json
{
  "mcpServers": {
    "anycubic-slicer": {
      "type": "http",
      "url": "http://127.0.0.1:13680/mcp",
      "headers": { "Authorization": "Bearer <token>" }
    }
  }
}
```

### Claude Desktop (and other clients that only launch commands)

These clients start a local program and talk to it over stdin/stdout. The app ships a small bridge,
`resources/mcp/mcp_stdio_bridge.py` (Python 3, standard library only), that forwards those messages to the HTTP
endpoint. **Copy for Claude Desktop** produces the entry for `claude_desktop_config.json`:

```json
{
  "mcpServers": {
    "anycubic-slicer": {
      "command": "python3",
      "args": ["<app resources>/mcp/mcp_stdio_bridge.py"],
      "env": {
        "ACNEXT_MCP_URL": "http://127.0.0.1:13680/mcp",
        "ACNEXT_MCP_TOKEN": "<token>"
      }
    }
  }
}
```

A generic bridge such as `npx mcp-remote http://127.0.0.1:13680/mcp --header "Authorization: Bearer <token>"`
works too. The slicer must be running with the server enabled; the bridge does not start it.

## Security model

This is a control channel into the user's machine, so:

- **Off by default.** Only the Preferences switch turns it on.
- **Loopback only.** The server binds `127.0.0.1` (default port 13680, configurable). It is not reachable from the
  network.
- **Bearer token.** Every request must carry `Authorization: Bearer <token>`. The token (32 random bytes, hex) is
  generated per installation when the server is first enabled and stored in the app configuration. **New token**
  in Preferences invalidates the old one. Tokens in the URL are not accepted. Wrong or missing token: `401`.
- **Origin and Host validation.** As the MCP transport specification requires, requests with an `Origin` header
  other than the server's own (`http://127.0.0.1:<port>` / `http://localhost:<port>`) get `403`, so web pages in a
  browser cannot use the server. The `Host` header must be `127.0.0.1:<port>` or `localhost:<port>` (protection
  against DNS rebinding), otherwise `403`.
- **Confined file access.** Tools that read or write files (import, replace mesh, export model / G-code) only
  accept paths inside the **exchange folders** listed in Preferences (default: `Documents/AnycubicSlicerNext-MCP`).
  Paths are resolved (`..`, `.` and symbolic links) before the check; relative paths and plain file names go to the
  first exchange folder; existing files are only replaced with `overwrite: true`.
- **No printer control** (see above). Network, account, sync, language and developer preferences cannot be changed.
- **Undo and audit.** Every change to the 3D project (transform, settings per object, import, replace, split,
  delete, simplify, orient, arrange, filament assignment, plates) is taken through the app's undo snapshots, so the
  user can undo it with Ctrl+Z like their own edits. Project-level setting changes behave like edits in the settings
  tabs: they show as modified (with the revert arrow) and are not saved to the preset unless `save_preset` is
  called; the app does not keep preset edits in the 3D undo history, so `set_settings` with `null` restores the
  preset value. Every changing call (and every export) is listed in the **activity log** (time, client name,
  action, result, details), which is also appended to `<data dir>/log/mcp-activity.log`.
- **Request limits.** 16 MB per request body, 32 concurrent connections, 5 minutes idle timeout per connection.

## Protocol

- Transport: **Streamable HTTP**, one endpoint `POST http://127.0.0.1:<port>/mcp`, implemented in the app itself
  (Boost.Beast) on its own threads.
- Implemented revision: **2026-07-28** (current), stateless: each request carries
  `params._meta["io.modelcontextprotocol/protocolVersion"]` and `clientCapabilities`; the `MCP-Protocol-Version`,
  `Mcp-Method` and `Mcp-Name` headers are checked against the body (`400`, error `-32020` on mismatch);
  `server/discover` is answered; results carry `resultType` and `_meta["io.modelcontextprotocol/serverInfo"]`;
  list / read / discover results carry `ttlMs` and `cacheScope: "private"`; unknown methods get `404` with
  `-32601`; unsupported versions get `400` with `-32022` and the supported list.
- Legacy revisions **2025-11-25, 2025-06-18, 2025-03-26** are also served (dual-era server, as the 2026-07-28
  versioning rules allow): `initialize` starts a session (`Mcp-Session-Id`), requests without a known session get
  `400` / `404`, `DELETE` ends a session, `ping` and `notifications/cancelled` work.
- `GET` on the endpoint returns `405`: the server never sends messages outside a request.
- Capabilities: `tools`, `resources`, `prompts` (no list-changed notifications, no subscriptions, no logging).
- **Long operations** (`slice`, `auto_orient`, `arrange`, `simplify_object`, `export_gcode`, `duplicate_object`) answer
  with an SSE stream: `notifications/progress` when the request has a `progressToken`, keep-alive comments every
  second, then the result. **Cancellation**: closing the stream (2026-07-28) or `notifications/cancelled`
  (legacy) stops the wait; slicing that already started continues in the app, as if the user had clicked Slice.
- Tool results contain `structuredContent` (JSON with units in the field names: `_mm`, `_mm3`, `_deg`, `_s`, `_g`,
  `_m`) and the same JSON as text; `render_view` adds an `image/png` content block. Errors the model can fix are
  tool results with `isError: true` and an actionable message (`Option 'wall_loop' not found. Did you mean
  'wall_loops'?`). Unknown arguments are rejected with the list of valid ones.
- Tool annotations: `readOnlyHint`, `destructiveHint`, `idempotentHint` set per tool, `openWorldHint: false`.
- Threading: requests are parsed on the server's connection threads; anything that touches the model, presets or wx
  objects is run on the UI thread and awaited (20 s default; if the UI thread is blocked, e.g. by a dialog, the
  call is abandoned and never runs late). One project-changing tool runs at a time. On exit the server is stopped
  before the 3D scene is torn down; open connections are closed.

## Typical loop

1. `get_project`, `list_objects`, `get_object`, `render_view` (iso / front / top).
2. `search_options` to find keys, `get_settings` to read them (with origin), `list_presets` for layer-height
   profiles.
3. `set_settings` / `select_preset` / scene tools.
4. `slice` (with `include: ["time_by_feature"]`), `get_slice_result`.
5. Change one thing, slice again, compare.
6. `export_gcode` into the exchange folder.

To optimise geometry outside the app: `export_model` (STL of one object) -> modify with external tools ->
`replace_object_mesh` (keeps placement, settings and modifiers; undoable).

## Limits and what is intentionally not exposed

- Printer control and sending to printers (later, separately confirmed step).
- Mesh repair ("Fix model") is only available on Windows in the app and is interactive; `get_object` reports mesh
  health but there is no repair tool.
- Cut: the app's cut works through the interactive gizmo; no cut tool is provided.
- Painting (supports, seams, colors), variable layer height editing and height-range modifiers are read-only
  (reported by `get_object`), not editable.
- Rendered images use the thumbnail renderer: model parts only, no bed, supports or toolpaths. There is no
  rendering of the sliced preview.
- Per-layer data is what the app's estimator gives (time per layer; heights when they can be matched to the
  extrusion moves). There are no invented quality or strength scores.
- Preset selection may show the app's own confirmation dialogs (e.g. when changing printers). While a modal
  dialog is open the server answers "the application did not respond".
- Imports may show the app's dialogs (e.g. "object too large, scale it?") in the app window.

## Tool, resource and prompt reference

<!-- BEGIN GENERATED REFERENCE -->
(generated)
<!-- END GENERATED REFERENCE -->
