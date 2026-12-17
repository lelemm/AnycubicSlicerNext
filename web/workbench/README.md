# Workbench (printer monitoring and control)

Our own Workbench for AnycubicSlicerNext: one list of cloud and LAN printers, the running job, camera (LAN),
temperatures, material (ACE / rack) and secondary controls one level down. Vue 3 + TypeScript, built with Vite into
`resources/web/workbench/` (static files a webview can load). Two runtime dependencies: `vue` and `mpegts.js`
(HTTP-FLV camera stream, loaded only when the camera is started).

The app talks to the native host and to the printers through the same contract as Anycubic's own Workbench 2.0.0.7;
see [HOST-CONTRACT.md](HOST-CONTRACT.md). **It has only been run against the mock below, never against a real printer
or the real Anycubic cloud.** The slicer does not load this page yet (there is no native bridge for it in our fork).

## Layout of the code

| Path | What |
|---|---|
| `src/host/bridge.ts` | host bridge (`<base><module>/<resource>`), config, login, public headers |
| `src/host/cloud.ts` | cloud REST client (base from host config, headers from the host, success `code: 1`) |
| `src/host/mqtt.ts` | cloud and per-printer LAN MQTT bridges, topics, payload envelope |
| `src/host/commands.ts` | **the only table of device commands** (cloud order ids and LAN messages) |
| `src/host/lanPair.ts`, `md5.ts`, `crc32.ts` | LAN discovery and pairing |
| `src/model/` | printer model, report handling, enable rules (`caps.ts`), per-model limits, drying presets |
| `src/components/`, `src/dialogs/` | UI |
| `src/i18n/en-US.json`, `pt-BR.json` | all user-visible text |
| `mock/` | mock host + cloud, fake printer pushes, headless-Chrome scenes |

## Build

```bash
cd web/workbench
npm install
npm run build        # type-check + build into ../../resources/web/workbench
```

## Run against the mock

```bash
cd web/workbench
python3 mock/gen_mock.py 8770                                        # writes mock/mock_data*.json (invented data)
python3 mock/mock_server.py ../../resources/web/workbench 8770 &     # static files + /api/v1 + /cloud + /lan
# open http://127.0.0.1:8770/index.html?api=http://127.0.0.1:8770/api/v1/&language=pt_BR
```

Page query parameters (development): `api=<bridge base>`, `language=en|pt_BR`, `theme=dark|light`.
In the browser console, `mock/helpers.js` (paste it, or let `drive.mjs` inject it) fakes what the host would push:
`__mock.cloudConnect()`, `__mock.lanConnect('ks1')`, `__mock.lanAll('ks1', 'printing'|'paused'|'failed'|'idle')`,
`__mock.ssdp(8770)`, `__mock.camera()`. Datasets: `curl 'http://127.0.0.1:8770/mock/use?name=loggedout'`
(`''` default, `loggedout`, `lanonly`, `empty`, `k2`, `printjob`). Every bridge and cloud call is appended to `mock/api.log`.

Screenshots of every state and dialog (en/pt × light/dark × 1600x900/1280x720, external hosts blocked):

```bash
./mock/run-all.sh /path/to/output
```

Other scenes: `mock/scenes/commands.mjs` clicks every command path once (then read `mock/api.log` to see the exact
cloud orders and LAN messages sent), `theme.mjs` checks dark-mode switching, `overflow.mjs` lists cut text and
unreachable entries, `r2-k2-stop.mjs` proves the Kobra 2 forced-stop paths (dataset `k2`), `r2-misc.mjs` the
offline / print-ended-by-itself / section-door / skip-highlight behaviour. Run one with `node mock/drive.mjs mock/scenes/<scene>.mjs 1280 720 /tmp/out`
(`LANG_UI=pt_BR`, `DARK=1`, `ONLY=<shot-name-part>` for `all.mjs`).

## Not in this version

Farm mode (device management, farm task list), Cloud Space, Message Center, starting a print, print-plate and nozzle
profile dialogs, general settings (screen/standby, factory reset), cloud camera (Agora / Kinesis WebRTC).
