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

While the server is on, a small **● AI** indicator (**● IA** in Portuguese) is shown next to the slice buttons: grey
dot when no assistant is active, green while an assistant is talking to the app (requests in the last 15 s), red if
the server could not start (for example the port is in use); its tooltip says which. On windows narrower than
1400 px only the coloured dot is shown, because the top bar has no spare room there. Clicking it opens the
**activity log**, which also lists earlier sessions (read from `<data dir>/log/mcp-activity.log`).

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

_Generated by `tests/mcp/gen_reference.py` from the running server (anycubic-slicer-next 01.10.01.50, protocol 2026-07-28, 2025-11-25, 2025-06-18, 2025-03-26)._

### Tools (36)

| Tool | Read-only | Destructive | Summary |
|---|---|---|---|
| [`add_plate`](#tool-add-plate) | no | no | Add a plate |
| [`arrange`](#tool-arrange) | no | no | Arrange all objects |
| [`auto_orient`](#tool-auto-orient) | no | no | Auto-orient |
| [`delete_object`](#tool-delete-object) | no | yes | Delete an object |
| [`delete_plate`](#tool-delete-plate) | no | yes | Delete a plate |
| [`duplicate_object`](#tool-duplicate-object) | no | no | Add copies |
| [`export_gcode`](#tool-export-gcode) | no | no | Export G-code |
| [`export_model`](#tool-export-model) | no | no | Export geometry |
| [`focus_camera`](#tool-focus-camera) | no | no | Frame the camera |
| [`get_object`](#tool-get-object) | yes | no | Object details |
| [`get_preferences`](#tool-get-preferences) | yes | no | Read app preferences |
| [`get_preset_changes`](#tool-get-preset-changes) | yes | no | Unsaved setting changes |
| [`get_project`](#tool-get-project) | yes | no | Project summary |
| [`get_settings`](#tool-get-settings) | yes | no | Read settings |
| [`get_slice_result`](#tool-get-slice-result) | yes | no | Slicing result |
| [`get_ui_state`](#tool-get-ui-state) | yes | no | UI state |
| [`import_model`](#tool-import-model) | no | no | Import a model file |
| [`list_objects`](#tool-list-objects) | yes | no | List objects |
| [`list_presets`](#tool-list-presets) | yes | no | List presets |
| [`open_setting`](#tool-open-setting) | no | no | Show a setting to the user |
| [`redo`](#tool-redo) | no | no | Redo |
| [`render_view`](#tool-render-view) | yes | no | Render an image |
| [`replace_object_mesh`](#tool-replace-object-mesh) | no | yes | Replace an object's mesh |
| [`save_preset`](#tool-save-preset) | no | no | Save as user preset |
| [`search_options`](#tool-search-options) | yes | no | Search setting options |
| [`select_objects`](#tool-select-objects) | no | no | Select objects |
| [`select_preset`](#tool-select-preset) | no | no | Select a preset |
| [`set_object_filament`](#tool-set-object-filament) | no | no | Assign a filament |
| [`set_preference`](#tool-set-preference) | no | no | Change an app preference |
| [`set_settings`](#tool-set-settings) | no | no | Change settings |
| [`simplify_object`](#tool-simplify-object) | no | yes | Simplify a mesh |
| [`slice`](#tool-slice) | no | no | Slice |
| [`split_object`](#tool-split-object) | no | no | Split an object |
| [`switch_tab`](#tool-switch-tab) | no | no | Switch main tab |
| [`transform_object`](#tool-transform-object) | no | no | Move, rotate or scale |
| [`undo`](#tool-undo) | no | no | Undo |

<a id="tool-add-plate"></a>
#### `add_plate` — Add a plate

Adds an empty plate and makes it current.

No arguments.

<a id="tool-arrange"></a>
#### `arrange` — Arrange all objects

Runs the app's arrange on all objects (spreads them over the plates using the arrange settings). Waits for it to finish and returns the objects with their plates.

No arguments.

<a id="tool-auto-orient"></a>
#### `auto_orient` — Auto-orient

Runs the app's auto-orientation (minimises overhangs / support) on the given objects, or on all objects when object_ids is omitted. Waits for it to finish and returns the sizes before and after.

| Argument | Type | Required | Description |
|---|---|---|---|
| `object_ids` | list of integer |  | Objects to orient; omit for all. |

<a id="tool-delete-object"></a>
#### `delete_object` — Delete an object

Deletes an object (all its instances) from the project. Undoable in the app.

| Argument | Type | Required | Description |
|---|---|---|---|
| `object_id` | integer | yes | Object to delete. |

<a id="tool-delete-plate"></a>
#### `delete_plate` — Delete a plate

Deletes a plate together with the objects on it (as the app does). The last plate cannot be deleted.

| Argument | Type | Required | Description |
|---|---|---|---|
| `plate` | integer (>= -1) | yes | Plate index (0-based, -1 = current). |

<a id="tool-duplicate-object"></a>
#### `duplicate_object` — Add copies

Adds instances (copies sharing the same mesh and settings) of an object, like the '+' button.

| Argument | Type | Required | Description |
|---|---|---|---|
| `object_id` | integer | yes | Object to copy. |
| `copies` | integer (>= 1, <= 100) |  | Number of copies to add (default 1). |

<a id="tool-export-gcode"></a>
#### `export_gcode` — Export G-code

Writes the G-code of a sliced plate to a file in an exchange folder, like Export G-code (post-processing scripts configured in the process preset run as usual). Nothing is sent to a printer.

| Argument | Type | Required | Description |
|---|---|---|---|
| `path` | string | yes | Output .gcode file inside an exchange folder (or a plain file name). |
| `plate` | integer (>= -1) |  | Plate (0-based, -1 = current). |
| `overwrite` | boolean |  | Replace an existing file. |

<a id="tool-export-model"></a>
#### `export_model` — Export geometry

Writes geometry to a file in an allowed exchange folder so you can analyse or modify it with other tools: one object or one plate as STL/OBJ (world coordinates in mm, all instance transforms applied, model parts merged; negative volumes and modifiers are not subtracted), or a plate / the whole project as a 3MF (the app's project format, with settings). Bring a modified mesh back with replace_object_mesh (export it with coordinates='object' for that).

| Argument | Type | Required | Description |
|---|---|---|---|
| `scope` | one of `object`, `plate`, `project` | yes | What to export. |
| `format` | one of `stl`, `obj`, `3mf` |  | File format (default stl). 3mf only for plate/project. |
| `object_id` | integer |  | Object to export when scope = object. |
| `plate` | integer (>= -1) |  | Plate when scope = plate (0-based, -1 = current). |
| `path` | string | yes | Output file: a file name (saved in the first exchange folder) or a path inside an exchange folder. Extension must match format. |
| `coordinates` | one of `world`, `object` |  | For scope object: 'world' (default, as placed on the bed) or 'object' (the part's own coordinates, use this when the file will come back through replace_object_mesh). |
| `overwrite` | boolean |  | Replace an existing file (default false). |

<a id="tool-focus-camera"></a>
#### `focus_camera` — Frame the camera

Moves the 3D editor's camera: optionally to a standard view direction, then frames the selection, a plate or all objects. Changes only what the user sees.

| Argument | Type | Required | Description |
|---|---|---|---|
| `target` | one of `selection`, `plate`, `all` |  | What to frame (default plate). |
| `plate` | integer (>= -1) |  | Plate for target 'plate' (0-based, -1 = current). |
| `view` | one of `iso`, `top`, `bottom`, `front`, `rear`, `left`, `right` |  | View direction. |

<a id="tool-get-object"></a>
#### `get_object` — Object details

Everything the app knows about one object: instances (position mm, rotation degrees, scale, mirror, plate, printable, bounding box), volumes (parts, negative volumes, modifiers, support blockers/enforcers) with their own setting overrides and filament, per-object setting overrides, height-range settings, and mesh health as computed by the app on load (open edges, shells, auto-repaired errors).

| Argument | Type | Required | Description |
|---|---|---|---|
| `object_id` | integer | yes | Object id from list_objects. |

<a id="tool-get-preferences"></a>
#### `get_preferences` — Read app preferences

Reads the application preferences that this server may change (3D view and behaviour switches).

No arguments.

<a id="tool-get-preset-changes"></a>
#### `get_preset_changes` — Unsaved setting changes

Lists, per preset type, the options whose current value differs from the selected preset (the unsaved changes shown in the settings tabs), with the preset value and the current value.

| Argument | Type | Required | Description |
|---|---|---|---|
| `preset_type` | one of `process`, `filament`, `printer` |  | Only this preset type. |

<a id="tool-get-project"></a>
#### `get_project` — Project summary

Summary of the project open in the slicer: file name, unsaved state, selected printer / process / filament presets (and how many unsaved setting changes each has), build volume in mm, plates with object counts and whether each is sliced, and the folders where this server may read and write files (exchange_dirs). Call this first.

No arguments.

<a id="tool-get-settings"></a>
#### `get_settings` — Read settings

Current values of setting options with their origin: the selected preset, an unsaved change in the project, or an override on an object / part. Without object_id it reads the project values. With object_id (and optionally volume_index) it reads what that object or part will use; with object_id and no keys it lists that object's overrides.

| Argument | Type | Required | Description |
|---|---|---|---|
| `keys` | list of string |  | Option keys, e.g. ["wall_loops", "sparse_infill_density", "layer_height"]. |
| `object_id` | integer |  | Read the values effective for this object. |
| `volume_index` | integer (>= 0) |  | Read the values for this part/modifier of the object (see get_object). |
| `include_definitions` | boolean |  | Also return each option's definition (type, unit, range, choices, tooltip). |

<a id="tool-get-slice-result"></a>
#### `get_slice_result` — Slicing result

Report of the last valid slicing of a plate (see slice). Sections: always time, layers, filaments, totals and warnings; optionally time_by_feature (outer wall, sparse infill, support, ...: time, %, m, g), time_by_move (travel, retract, ...), objects (layer counts per object) and layers (per-layer time and height, paginated). Fails if the plate is not sliced or was changed after slicing.

| Argument | Type | Required | Description |
|---|---|---|---|
| `plate` | integer (>= -1) |  | Plate (0-based, -1 = current). |
| `include` | list of `time_by_feature`, `time_by_move`, `objects`, `layers` |  | Extra report sections. |
| `layer_offset` | integer (>= 0) |  | First layer (0-based) for the layers section. |
| `layer_limit` | integer (>= 1, <= 2000) |  | Maximum layers in the layers section (default 200). |

<a id="tool-get-ui-state"></a>
#### `get_ui_state` — UI state

Which main tab is shown (home, prepare, preview, device, project), the selected objects, the current plate, and the most recent undo / redo steps.

No arguments.

<a id="tool-import-model"></a>
#### `import_model` — Import a model file

Adds the objects of a model file (STL, OBJ, 3MF, STEP, AMF, PLY) from an exchange folder to the project, like File > Import. Only geometry is imported, not printer/process settings. Returns the new objects.

| Argument | Type | Required | Description |
|---|---|---|---|
| `path` | string | yes | File inside an exchange folder (or a plain file name in the first one). |

<a id="tool-list-objects"></a>
#### `list_objects` — List objects

Lists the objects in the project with their stable object_id (use it in every other tool), name, plate, size in mm (first instance, after rotation/scale), model volume in mm^3, triangle count, number of instances, parts and modifiers, assigned filament (1-based), number of per-object setting overrides, and whether the mesh is manifold.

| Argument | Type | Required | Description |
|---|---|---|---|
| `plate` | integer (>= -1) |  | Only objects on this plate (0-based); -1 = current plate; omit for all plates. |
| `offset` | integer (>= 0) |  | Skip this many objects (pagination). |
| `limit` | integer (>= 1, <= 500) |  | Maximum objects returned (default 100). |

<a id="tool-list-presets"></a>
#### `list_presets` — List presets

Lists the visible presets of a type (system, user and project presets) and marks the selected one. By default only presets compatible with the selected printer. Process presets include their layer height in mm, which is how layer-height profiles (e.g. 0.12 mm Fine, 0.20 mm Standard) are chosen.

| Argument | Type | Required | Description |
|---|---|---|---|
| `preset_type` | one of `process`, `filament`, `printer` | yes | Preset type. |
| `query` | string |  | Only names containing this text (case-insensitive). |
| `include_incompatible` | boolean |  | Also list presets incompatible with the printer. |

<a id="tool-open-setting"></a>
#### `open_setting` — Show a setting to the user

Opens the settings page that contains an option and highlights it, so the user can see or edit it.

| Argument | Type | Required | Description |
|---|---|---|---|
| `key` | string | yes | Option key (see search_options). |

<a id="tool-redo"></a>
#### `redo` — Redo

Redoes step(s) undone before (Ctrl+Y).

| Argument | Type | Required | Description |
|---|---|---|---|
| `steps` | integer (>= 1, <= 20) |  | How many steps (default 1). |

<a id="tool-render-view"></a>
#### `render_view` — Render an image

Renders a PNG image of one object or of a whole plate with the app's thumbnail renderer, from a chosen direction, so you can look at the part. Model parts only (modifiers, bed and supports are not drawn), colored by filament, on a light grey background. Use several views (e.g. iso, front, top) to judge orientation and overhangs.

| Argument | Type | Required | Description |
|---|---|---|---|
| `object_id` | integer |  | Render only this object (its first instance's plate). Omit to render a plate. |
| `plate` | integer (>= -1) |  | Plate to render when object_id is omitted (0-based, -1 = current). |
| `view` | one of `iso`, `top`, `bottom`, `front`, `rear`, `left`, `right` |  | Viewing direction (default iso). |
| `size` | integer (>= 64, <= 1024) |  | Image width and height in pixels (default 512). |

<a id="tool-replace-object-mesh"></a>
#### `replace_object_mesh` — Replace an object's mesh

Replaces the mesh of one part of an object with the mesh from a file (the app's 'Replace with STL'), keeping the object's name, placement, settings and modifiers. This is how an optimised model comes back: export_model -> modify outside -> replace_object_mesh. For multi-part objects pass volume_index.

| Argument | Type | Required | Description |
|---|---|---|---|
| `object_id` | integer | yes | Object to update. |
| `path` | string | yes | New mesh file inside an exchange folder. |
| `volume_index` | integer (>= 0) |  | Part to replace (see get_object); optional for single-part objects. |

<a id="tool-save-preset"></a>
#### `save_preset` — Save as user preset

Saves the current values of a preset type (including unsaved changes) as a user preset with the given name and selects it. Does not overwrite system presets; overwriting a user preset needs overwrite=true.

| Argument | Type | Required | Description |
|---|---|---|---|
| `preset_type` | one of `process`, `filament`, `printer` | yes | Preset type. |
| `name` | string | yes | New preset name. |
| `overwrite` | boolean |  | Replace an existing user preset with this name. |

<a id="tool-search-options"></a>
#### `search_options` — Search setting options

Searches the catalogue of slicer settings (process, filament and printer options) by words in the key, label, category or tooltip. Returns for each option: key, label, category, value type, unit, min/max, allowed choices for enums, default, UI mode (simple/advanced/develop), which preset it belongs to, and whether it can be overridden per object or per part. Use it to find the exact key before get_settings / set_settings. Percent values are written like "15%".

| Argument | Type | Required | Description |
|---|---|---|---|
| `query` | string |  | Words to match (all must match), e.g. 'wall loops', 'infill density', 'support'. Empty = all. |
| `category` | string |  | Exact category name, e.g. 'Quality', 'Strength', 'Speed', 'Support', 'Others'. |
| `preset_type` | one of `process`, `filament`, `printer` |  | Only options of this preset type. |
| `per_object_only` | boolean |  | Only options that can be overridden per object. |
| `include_tooltips` | boolean |  | Include the full help text of each option (longer output). |
| `offset` | integer (>= 0) |  | Skip this many results (pagination). |
| `limit` | integer (>= 1, <= 200) |  | Maximum results (default 50). |

<a id="tool-select-objects"></a>
#### `select_objects` — Select objects

Selects objects in the 3D editor and the object list (an empty list clears the selection), e.g. to show the user which object you are talking about.

| Argument | Type | Required | Description |
|---|---|---|---|
| `object_ids` | list of integer | yes | Objects to select. |

<a id="tool-select-preset"></a>
#### `select_preset` — Select a preset

Selects a printer, process or filament preset by name, like the preset combo boxes. If the current preset has unsaved changes the call is refused unless unsaved_changes is 'keep' (carry the changed options over to the new preset, like the app's 'Transfer') or 'discard'. With several filaments, 'filament' picks the slot (1-based). Changing the printer can change compatible process and filament presets.

| Argument | Type | Required | Description |
|---|---|---|---|
| `preset_type` | one of `process`, `filament`, `printer` | yes | Preset type. |
| `name` | string | yes | Exact preset name from list_presets. |
| `unsaved_changes` | one of `refuse`, `keep`, `discard` |  | What to do with unsaved changes of the current preset (default refuse). |
| `filament` | integer (>= 1) |  | Filament slot (1-based) when the project has several filaments. |

<a id="tool-set-object-filament"></a>
#### `set_object_filament` — Assign a filament

Assigns one of the project's filaments (1-based) to a whole object, like the filament column of the object list. Part-level assignments of that object are cleared, as in the app.

| Argument | Type | Required | Description |
|---|---|---|---|
| `object_id` | integer | yes | Object. |
| `filament` | integer (>= 1) | yes | Filament number (1-based). |

<a id="tool-set-preference"></a>
#### `set_preference` — Change an app preference

Changes one application preference from the safe subset listed by get_preferences. Network, account, sync, language and developer options cannot be changed through MCP.

| Argument | Type | Required | Description |
|---|---|---|---|
| `key` | string | yes | Preference key from get_preferences. |
| `value` | boolean | yes | New value. |

<a id="tool-set-settings"></a>
#### `set_settings` — Change settings

Changes one or more settings, validated against each option's definition (type, min/max, allowed choices). Without object_id the change goes to the project's current presets exactly as if typed in the settings tab (shown as modified, revertible in the tab; not saved to the preset until save_preset). With object_id it sets per-object overrides (or per-part with volume_index), recorded in the undo history. A null value removes an object override / restores the preset value. Use dry_run to validate only. Nothing is applied if any value is invalid. Slice again to see the effect.

| Argument | Type | Required | Description |
|---|---|---|---|
| `values` | object | yes | Map of option key to new value: number, boolean, string (enum name or "15%" for percents), a list for list options (a single value is applied to every entry), or null to revert. |
| `object_id` | integer |  | Apply as an override on this object instead of the project. |
| `volume_index` | integer (>= 0) |  | Apply on this part/modifier of the object. |
| `dry_run` | boolean |  | Only validate and report what would change. |

<a id="tool-simplify-object"></a>
#### `simplify_object` — Simplify a mesh

Reduces the triangle count of an object's parts with the app's quadric edge-collapse simplification (the Simplify tool), runs in the background with progress, and records an undo step. Give either target_triangles (for the whole object) or target_ratio (0-1).

| Argument | Type | Required | Description |
|---|---|---|---|
| `object_id` | integer | yes | Object to simplify. |
| `target_triangles` | integer (>= 4) |  | Wanted triangle count for the whole object. |
| `target_ratio` | number |  | Fraction of triangles to keep, between 0 and 1. |

<a id="tool-slice"></a>
#### `slice` — Slice

Slices the current (or given) plate, or all plates, exactly like the Slice button, waits for the result (sending progress notifications if you pass a progressToken) and returns the report: estimated print time, layer count, filament use per filament in m and g (model / support / wipe tower / flush), cost, and the app's warnings and errors. Use include for more detail. The app switches to the Preview tab.

| Argument | Type | Required | Description |
|---|---|---|---|
| `plate` | integer (>= -1) |  | Plate to slice (0-based, -1 = current; default current). |
| `all_plates` | boolean |  | Slice every plate with printable objects. |
| `include` | list of `time_by_feature`, `time_by_move`, `objects`, `layers` |  | Extra report sections. |
| `timeout_s` | integer (>= 10, <= 7200) |  | Give up waiting after this many seconds (default 900; slicing continues in the app). |

<a id="tool-split-object"></a>
#### `split_object` — Split an object

Splits an object made of several disconnected shells into separate objects ('objects') or into parts of the same object ('parts'), like the Split buttons.

| Argument | Type | Required | Description |
|---|---|---|---|
| `object_id` | integer | yes | Object to split. |
| `mode` | one of `objects`, `parts` |  | Split into (default objects). |

<a id="tool-switch-tab"></a>
#### `switch_tab` — Switch main tab

Shows a main tab of the app: home, prepare (3D editor), preview (sliced result), device, project.

| Argument | Type | Required | Description |
|---|---|---|---|
| `tab` | one of `home`, `prepare`, `preview`, `device`, `project` | yes | Tab to show. |

<a id="tool-transform-object"></a>
#### `transform_object` — Move, rotate or scale

Moves, rotates and/or scales one instance of an object. Rotation is in degrees about the world X, Y, Z axes, applied on top of the current rotation; scale factors are relative to the original mesh (1 = 100%); position is the instance origin in bed coordinates (mm). By default the object is dropped onto the bed afterwards. Returns the transform before and after.

| Argument | Type | Required | Description |
|---|---|---|---|
| `object_id` | integer | yes | Object to transform. |
| `instance` | integer (>= 0) |  | Instance index (default 0). |
| `position_mm` | list of number |  | Absolute position [x, y, z] in mm. |
| `move_by_mm` | list of number |  | Relative move [dx, dy, dz] in mm. |
| `rotate_by_deg` | list of number |  | Rotation [rx, ry, rz] in degrees about the world axes. |
| `scale` | list of number |  | Absolute scale factors [sx, sy, sz] (1 = original size). |
| `drop_to_bed` | boolean |  | Place the lowest point on the bed afterwards (default true). |

<a id="tool-undo"></a>
#### `undo` — Undo

Undoes the last step(s) of the app's undo history (the same as Ctrl+Z), including changes made through this server. Returns what was undone.

| Argument | Type | Required | Description |
|---|---|---|---|
| `steps` | integer (>= 1, <= 20) |  | How many steps (default 1). |

### Resources (3)

| URI | Title | Description |
|---|---|---|
| `slicer://project/summary` | Current project summary | Same content as the get_project tool, as a document. |
| `slicer://objects` | Objects in the project | Summary of every object (as list_objects without pagination). |
| `slicer://slice/current-plate` | Slicing report of the current plate | Report of the current plate's valid slicing result, with time by feature and per-object layers. |

### Prompts (3)

- **`review_printability`** — Asks the assistant to inspect the loaded project and report printability risks, using only the app's data. Arguments: `focus`.
- **`reduce_print_time`** — Asks the assistant to try setting changes that reduce the app's estimated print time, comparing slices. Arguments: `max_quality_loss`.
- **`optimize_mesh_roundtrip`** — Export an object's mesh, improve it with external tools, and replace it in the project. Arguments: `object_id` (required), `goal`.

<!-- END GENERATED REFERENCE -->
