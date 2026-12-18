# Workbench host contract

What this web app needs from the native host (the slicer window that embeds it), what it calls on the
Anycubic cloud, and exactly what it sends to printers. It is the same contract the shipping Anycubic
Workbench 2.0.0.7 uses, learned by reading that app's bundle (reference only; none of its code is used
here). A native bridge for our fork has to implement §1–§3; §4 is fixed by the printers' firmware.

**Nothing here was tested against a real printer or the real cloud.** Everything was exercised only
against the mock in `mock/`. Items marked *unverified* are read from the reference bundle but have open
questions.

Code map: `src/host/bridge.ts` (§1), `src/host/cloud.ts` (§2), `src/host/mqtt.ts` (§3),
`src/host/commands.ts` (§4, the only place device payloads are built), `src/host/lanPair.ts` (§5),
`src/model/caps.ts` (§6, enable rules).

---

## 1. Host bridge (HTTP-style)

Every call is `fetch(<base><module>/<resource>)`. Replies are JSON `{code, data, msg?}`; the app only reads `data`.

- Base: `http://ac.localhost/api/v1/` on Windows, `anycubic://localhost/api/v1/` elsewhere.
  Override for development: page query `?api=<base>`. (The reference app uses an empty base on Linux.)
- GET sends arguments as a query string; POST/PUT/DELETE send a JSON body with `Content-Type: application/json`.
- The host calls back into the page by evaluating `window.<name>(...)` for names the page registered.

| Module / resource | Method | Body / query | Reply `data` | Used for |
|---|---|---|---|---|
| `app/config_read` | GET | `?key=<k>` | string value (`""` when missing) | keys below |
| `app/config_write` | POST | `{key, value:String}` | 0 | `machine_list_of_LAN` |
| `account/logged` | GET | – | `{status:1, user_info:"<json>", access_token, login_token}`; status ≠ 1 = signed out | login state |
| `account/headers` | GET | – | `{status:1, host, headers:{…}}` | headers copied onto **every** cloud request (auth/signature are built by the host; the page never sees credentials) |
| `account/status_notify` | POST | `{script:"window.status_notify"}` | 0 | host calls `window.status_notify(status, user_info)` on login/logout |
| `cloud_mqtt/event_call` | POST | `{script:"window.cloud_mqtt_event_func_v2"}` | | event callback `(action, code, msg)`; action 500 code 0 = connected, 500 ≠0 = failed, 501/503 subscription lost, 502 SUBACK |
| `cloud_mqtt/data_call` | POST | `{script:"window.cloud_mqtt_data_func_v2"}` | | data callback `(topic, payloadJsonString)` |
| `cloud_mqtt/connected` | GET | – | truthy = connected | |
| `cloud_mqtt/connect` | PUT | `{device_type:"fdm"}` | | host owns the cloud MQTT credentials |
| `cloud_mqtt/subscribe` | POST | `{topic}` | | 3 topics per printer, see §3 |
| `mach_mqtt/create` | POST | `{cn:<uuid>, identity}` | 0 or -1 = ok | one client per LAN printer |
| `mach_mqtt/event_call` | POST | `{identity, script:"window.mach_event_call_v2_<identity>"}` | | `(action, code, msg)`: (1,0) connected; (1,≠0), 2, 4 = failed/lost |
| `mach_mqtt/data_call` | POST | `{identity, script:"window.mach_data_call_v2_<identity>"}` | | `(topic, payloadJsonString)` |
| `mach_mqtt/connected` | GET | `?identity=` | 1 connected, 0 not, -1 credential error | |
| `mach_mqtt/connect` | PUT | `{identity, url:<broker>, device_type:"fdm", username, password, clientid:<fresh uuid>, Certificate:<devicecrt>, PrivateKey:<devicepk>, KeyStore:""}` | -1 = refused | |
| `mach_mqtt/subscribe` | POST | `{identity, topic}` | | |
| `mach_mqtt/publish` | POST | `{identity, topic, payload:<JSON string>}` | 0 ok, -1 fail | §4 |
| `mach_mqtt/disconnect` | PUT | `{identity}` | | printer removed |
| `ssdp/device_notify` | POST | `{script:"window.device_notify"}` | | host calls `device_notify(usn, model, url, last)` per found device; `last=1` ends the search |
| `ssdp/search_device` | POST | `{st:"fdm", count:2, timeout:5000}` | | start LAN discovery |

`identity` = `Math.abs(crc32(uuid + uuid))` (CRC-32/IEEE over UTF-8, signed result as in the `crc-32` package).

Host config keys read: `language` (we also accept `?language=`), `Workbench_App_Base_Api` (cloud REST base),
`machine_list_of_LAN` (JSON array, §5), `pc_device_id` (LAN pairing), `has_proxies` (`"1"` changes an error text).
Written: `machine_list_of_LAN`. Not used by this app: `anycubic_show_sendprinter` (farm mode, out of scope).

Dark mode: the host signals it with the substring `dark` in the user agent. We read it at load, on window
`focus` and on `visibilitychange` (no polling), and also follow `prefers-color-scheme`. `?theme=dark|light` overrides.

## 2. Cloud REST

Base URL = host config `Workbench_App_Base_Api` (when it starts with `http`). Before every request the app
fetches `account/headers` and copies all `headers` onto the request; it adds `XX-LANGUAGE: US|CN|DE|RU`.
Success is `code: 1`. `code: 10001` = token expired (the app shows the signed-out state). `1007` = printer deleted.

| Call | Purpose |
|---|---|
| `GET /v5/printer/list` | cloud printers `{printers:[{id, key, name, model_name, model_id, device_status, is_printing, img}]}` |
| `GET /v5/printer/home?printer_id=` | detail: `temperature`, `material_shelves` (ACE boxes, rack, box versions), `version` (firmware), `features`, `current_project`, `statistics`, `type_function_ids`, `is_queue_task`, fan fields |
| `POST /v5/printer/properties/query {printer_id, properties:[]}` | `assistant_settings`, `hotbed_settings`, … (each `{value}`) |
| `POST /work/operation/sendOrder {order_id, printer_id, project_id?, data?}` | every device command, §4 |
| `POST /v3/printer/getPrinterFileDetails {taskid, printer_id}` | part-skip object list + plate SVG, `file_support_skip`, `firmware_support_skip` |
| `GET /v5/project/printHistory/detail?task_id=` | task details |
| `GET /farm/device/bulkProjectList?printer_id=` | task queue `{list:[{id, name, printer_status, work_project_id}]}` |
| `POST /farm/task/adjust {bulk_printer_id, direction_printer_id}` | move a queued task to the top |
| `DELETE /farm/device/bulkPrinter {bulk_printer_ids:[id]}` | remove a queued task |
| `GET /work/printer/update_version?id=&target_version=` | start printer firmware update |
| `POST /v2/printer/update_multi_color_box_version {id, box_id}` | start ACE firmware update |
| `POST /work/operation/sendOrder {order_id:1258, printer_id, data:[version records]}` | one-click update (feature `one_click_update_support`) |
| `POST /work/work/addprinter {key:<CN16>, support_fdm:"1"}` | bind a printer by CN code |
| `POST /work/printer/Info {id, name}` | rename (cloud) |
| `GET /work/printer/unsetprinters?id=` | unbind (cloud) |
| `GET /portal/index/reason` | error code list `{reason, desc, help_url}` (no token needed) |

Status: `device_status != 1` → offline; else `is_printing == 2` → busy; else free.

## 3. MQTT topics and reports

Topic grammar `anycubic/anycubicCloud/v1/<who>/<scope>/<modelId>/<deviceId>/<type>/…`; the app routes by
segment 6 (device key / LAN deviceId).

- Cloud subscriptions per printer (after event 500/0, replayed on reconnect):
  `…/+/public/<model_id>/<key>/+/report`, `…/+/public/<model_id>/<key>/ota/multiColorBox/+/report`, `…/+/public/<model_id>/<key>/print/report`.
- LAN subscription: `anycubic/anycubicCloud/v1/printer/+/<modeId>/<deviceId>/#`.
- LAN command topic: `anycubic/anycubicCloud/v1/web/printer/<modeId>/<deviceId>/<suffix>`, payload `{type, action, timestamp, msgid, data}`.
- Report payload: `{type, action, state, code, msg?, msgid, timestamp, data}`; success = code 200 or 0.

| type | read fields (what the UI uses) |
|---|---|
| `info` | `printerName`, `firmware_version`, `machine_mac`, `features{}`, `project{}`, `temp{}`, `urls.rtspUrl` (LAN camera, HTTP-FLV), `print_count`, `print_total_minutes`, `material_used_value` |
| `status` | `state` busy/free/offline, `data.action_type` |
| `lastWill` | `state` online/offline/busy/free |
| `print` | `state` (printing, paused, pausing, resuming, stoping/stopped, failed, finished, downloading, checking, preheating), `taskid`, `filename`, `progress`, `curr_layer`, `total_layers`, `remain_time` (min), `print_time` (min), `print_status`, `pause`, `print_speed_mode`, `print_speed_model_des[]` |
| `tempature` (sic) | `curr_/target_nozzle_temp`, `curr_/target_hotbed_temp`, `curr_/target_chamber_temp` |
| `fan` | `fan_speed_pct`, `aux_fan_speed_pct`, `box_fan_level`, `box_fan_level_limit` |
| `light` | `lights[{type, status, brightness}]` — 1 head, 2 chamber/box, 3 camera |
| `peripherie` | `camera`, `multiColorBox` |
| `multiColorBox` | `multi_color_box[{id, temp, humidity, loaded_slot, auto_feed, drying_status{status, target_temp, duration, remain_time(min)}, slots[{index, type, color[r,g,b], status (4 = empty)}]}]` |
| `extfilbox` | rack slot `{type, color}` |
| `properties` | `assistant_settings[{option, value}]`, `camera`, … |
| `aiSettings` | `ai_settings` |
| `calibration` | `{status running/completed/failed, current_item, remain_time_s, results[]}` |
| `skip` | `query_obj` → `objects_skip_parts[]` |
| `file` | `fileDetails` → `file_details{objects_skip_parts, svg_image, png_image}` (LAN only) |
| `ota` | `state` start/downloading/update-success/update-failed/download-failed/updating, `data.progress`, `data.box_id` |
| `video` | `state` pushStarted/pushFailed/pushStopped, code 11404 = last viewer left |

Any report with `code` 10000–19999 (except the reference app's blacklist: 11401, 11402, 10502, 10347–10349,
11305–11309, 11400, 11404, 11408–11410, 11810, 10609, 10601, 11501, 11601) raises the error notification;
its text and help link come from `/portal/index/reason`.

Queries the app sends: cloud, on selecting a printer — `queryTemps`, `queryFans`, `queryLights`, `calibrationQuery`,
`queryPeripherals`. LAN, after connecting — lastWill, status, info, tempature, fan, light, peripherie,
properties/read, print/query, info/net, info/statistic-query, multiColorBox/getInfo, extfilbox/getInfo.

## 4. Device commands (`src/host/commands.ts`)

Cloud = `POST /work/operation/sendOrder {order_id, printer_id:Number, project_id?, data?}`.
LAN = publish `{type, action, timestamp, msgid, data}` to `…/web/printer/<modeId>/<deviceId>/<suffix>` (suffix = type).

| Action (our name) | Cloud order / data | LAN type.action / data | Confirm | Allowed when (`caps.ts`) |
|---|---|---|---|---|
| Pause (`pause`) | 2, `project_id:Number(taskid)` | print.pause `{taskid:"<id>"}` | – | printing |
| Resume (`resume`) | 3, `project_id` | print.resume `{taskid}` | – | paused |
| End (`stop`) | 4, `project_id` | print.stop `{taskid}` | **yes** | job not finished/failed, not pausing/resuming/stopping, no command pending |
| Forced stop (`forceStop`) | 44, `project_id` | – (cloud only) | follows the confirmed End | Kobra 2 family, see below |
| Change running job (`printUpdate`) | 6, `project_id`, `{settings:{changed keys}, taskid}` | print.update same data | – | printing; keys: `target_nozzle_temp`, `target_hotbed_temp`, `target_chamber_temp`, `fan_speed_pct`, `aux_fan_speed_pct`, `box_fan_level`, `print_speed_mode`, `light` (K2 camera light) |
| Nozzle target (`setNozzleTemp`) | 1216 `{type:0, target_hotbed_temp:0, target_nozzle_temp:t}` | tempature.set same | – | idle, feature `preheating_support`, not Kobra X preheating |
| Bed target (`setBedTemp`) | 1216 `{type:1, target_hotbed_temp:t, target_nozzle_temp:0}` | tempature.set | – | same |
| Chamber target (`setChamberTemp`) | 1216 `{type:0, target_hotbed_temp:0, target_nozzle_temp:0, target_chamber_temp:t}` *unverified: relies on the firmware ignoring the 0 nozzle target* | tempature.set | – | chamber reported (S1 Max) |
| Fan (`setFan`) | 1221, one of `{fan_speed_pct}` `{aux_fan_speed_pct}` `{box_fan_level}` per message | fan.setSpeed | – | online; box fan only with a valid limit (S1 family: 0–100 %, others: level 0–3 = 0/25/50/100 %) |
| Speed mode (`setSpeedMode`) | 1218 `{speed_mode}` (not used: speed changes go through `printUpdate` while printing, as in the reference app) | print.setSpeedMode | – | printing |
| Light (`setLight`) | `"1233"` (string) `{type, status:0/1, brightness:0/100}` | light.control | – | online |
| Move axis (`moveAxis`) | 201 `{axis, move_type, distance}`; axis 1 X 2 Y 3 Z 4 XY 5 XYZ; move_type 0 −, 1 +, 2 home (distance 0); Kobra S1 swaps Z up/down | axis.move | – (as reference) | LAN, idle |
| Motors off (`motorsOff`) | 1213 | axis.turnOff | – | LAN, idle |
| Extruder (`extrude`) | 1261 `{operate_type:1, move_type:1 extrude / 0 retract}` | extrudeControl.set | – | LAN, idle |
| Camera start/stop | – | video.startCapture / video.stopCapture | – | LAN; axis commands also send startCapture first, as the reference app does |
| Slot material (`setSlot`) | 1211 `{multi_color_box:[{id, slots:[{index, type, color, brand_name, edit_status:1, status, sku:"", icon_type:0, color_group:[[r,g,b,255]]}]}]}` | multiColorBox.setInfo | – | not printing |
| Rack material (`setRack`) | 1229 `{type, color}` | extfilbox.setInfo | – | not printing |
| Load / unload ACE slot (`feedFilament`) | 1208 `{multi_color_box:[{id, feed_status:{slot_index, type:1 load / 2 unload / 3 cancel}}]}` | multiColorBox.feedFilament | **yes** | idle |
| Load / unload rack (`rackFeed`) | 1215 `{type}` | filament.replace | **yes** | idle |
| Auto refill (`setAutoFeed`) | 1212 `{multi_color_box:[{id, auto_feed}]}` (one per box) | multiColorBox.setAutoFeed | – | online |
| Drying (`setDrying`) | 1207 `{multi_color_box:[{id, drying_status:{status:1, target_temp 40–65 °C, duration 5–1440 min}}]}`; stop `{status:0}` | multiColorBox.setDry | – | online, ACE present |
| AI detection (`aiQuery`/`aiSet`) | 1242 / 1243 `{ai_settings:{status bitmask 1 spaghetti 2 foreign, type, count, sensitivity_level[3], notice_type[3]}}` | aiSettings.query / .set | – | **cloud only** (as reference), idle, feature key `fod_support` present |
| Print assist (`assistQuery`/`assistSet`) | 1252 `data:["assistant_settings"]` / 1253 `{assistant_settings:[{option, value}]}` (changed only) | properties.read / properties.write | – | online; options 0 belt, 2 auto refill (sent with setAutoFeed), 3 break alert, 4 jam alert, 5 remaining |
| Calibration (`calibrationStart`/`calibrationQuery`) | 1259 `{target_items:[pid_calibration, shaper_calibration, auto_leveling, active_noise_reduction]}` / 1260 `{}` | calibration.start / .getInfo | **yes** (cannot be cancelled) | idle, `calibration_support`; items gated by `calibration_support`, `vibration_compensation_support`, `auto_leveling_support` |
| Skip objects (`skipQuery`/`skipObjects`) | 1236 `{taskid}` / 1238 `{objects_skip_parts:[all skipped so far + new]}` | skip.query_obj / skip.start | **yes** | printing/paused; cloud needs function id 48 and the file/firmware support flags |
| Rename LAN (`renameLan`) | – | info.setPrinterName `{printerName}` | – | |

Kobra 2 forced stop (cloud only, `stopPrint()` in `src/model/store.ts`): after End is confirmed the page sends order 4; if
the cloud refuses it, or the printer does not confirm within 15 s (polled every 400 ms), it sends order 44 **once** and
reloads the printer. "Confirmed" copies the reference client: the job is gone or finished/stopped/failed, or the printer
is busy without reporting "stopping" — so a printer that sends no report at all counts as confirmed (reference quirk).
While waiting the job card shows "Stopping…" / "Forcing the stop…" and End stays disabled.

Not implemented although the reference app has them: factory reset (1257), screen/standby times (1253 option_settings), flush volume (1254),
nozzle/hotbed plate profiles, extruder channel switch (1264).

## 5. Adding a LAN printer

1. Discovery: `ssdp/device_notify` + `ssdp/search_device`; each `device_notify(usn, model, url, last)` gives a URL whose
   query has `deviceName, modelName, cn, ctrlType (lan|cloud), ip`. `ctrlType=cloud` rows are bound by CN (§2).
   By IP: `GET http://<ip>:18910/info`.
2. Either reply is `{ctrlInfoUrl, token, usn?, deviceName?, modelName?}`.
3. `POST <ctrlInfoUrl>?ts=<ms>&nonce=<6 alnum>&sign=<s>&did=<pc_device_id>`, no body;
   `s = encodeURI(encodeURIComponent(md5(md5(token[0:16]) + ts + nonce)))`. Reply `{code:200, data:{token, info}}`;
   19002 = printer's client limit reached.
4. Decrypt `data.info`: AES-CBC, PKCS#7, key = UTF-8 `token[16:32]`, IV = UTF-8 `data.token`, base64 ciphertext →
   JSON `{broker, username, password, devicecrt, devicepk, modeId, deviceId, modelName, ip, version, …}`.
5. Add `uuid` (the SSDP USN), `name`, `machine_mac`, `status:"free"`, `create_time`; append to `machine_list_of_LAN`
   (stripped of `project, isConnect, haveTip, retryCount, retriesNumber`); connect (§1) and subscribe (§3).

Removing a LAN printer only edits `machine_list_of_LAN` and disconnects; renaming publishes info.setPrinterName and
updates the list.

## 6. What a native bridge for our fork must provide

All of §1 (including running MQTT clients with TLS client certificates and calling the registered window callbacks
on the UI thread), the `account/headers` signing for the Anycubic cloud, SSDP discovery, and config storage. The page
must be served from an origin that allows `fetch` to the bridge base, to the cloud base and to printers on the LAN
(`http://<ip>:18910`, the ctrlInfo URL and the HTTP-FLV camera URL); the built files use ES modules, so they must be
served over a scheme with CORS semantics (not `file://`).

## 7. Minimum native bridge for LAN-only use

The smallest host our fork must implement so this page can find, pair, monitor and control **LAN printers** with no
Anycubic account. Calls are listed in the order the page makes them. Every example is a real request the page sent to
the mock (`mock/api.log`); the identity, uuid and ids are mock values. Everything about the cloud (`account/*`,
`cloud_mqtt/*`, the REST API) can be absent: the page treats an empty `account/logged` as "not signed in" and an
empty `Workbench_App_Base_Api` as "no cloud", and runs LAN-only.

**Transport.** Answer `GET|POST|PUT|DELETE <base><module>/<resource>` with JSON `{"code":0,"data":…}`. GET arguments
are a query string, other methods a JSON body. Callbacks into the page are `window.<name>(…)` evaluated on the UI
thread; MQTT payloads are passed as a JSON **string**.

### 7.1 Start-up (every load)
| # | Call | Example body / query | Reply `data` |
|---|---|---|---|
| 1 | `GET app/config_read` | `?key=language` | `"pt_BR"` (anything starting with `pt` → Portuguese, else English) |
| 2 | `GET account/logged` | – | `{"status":0}` (LAN-only) |
| 3 | `GET app/config_read` | `?key=Workbench_App_Base_Api` | `""` (no cloud) |
| 4 | `GET app/config_read` | `?key=machine_list_of_LAN` | JSON **string** of the saved printers (see 7.4) |

### 7.2 Discovery (Add printer → "Find on network")
| # | Call | Example |
|---|---|---|
| 5 | `POST ssdp/device_notify` | `{"script":"window.device_notify"}` |
| 6 | `POST ssdp/search_device` | `{"st":"fdm","count":2,"timeout":5000}` — run an SSDP M-SEARCH |
| 7 | host → `window.device_notify(usn, model, url, last)` | once per answer: `("uuid:fdm:aa-bb-cc-00-11-99", "Anycubic Kobra 3", "http://192.168.1.60:…?deviceName=Kobra%203&modelName=Anycubic%20Kobra%203&cn=&ctrlType=lan&ip=192.168.1.60", 0)`; then `("", "", "", 1)` when the search ends |

`url` is the device's description URL; the page reads only its query parameters (`deviceName, modelName, cn,
ctrlType, ip`). Rows with `ctrlType=cloud` need an account; LAN-only users get only `ctrlType=lan` rows.

### 7.3 Pairing (done by the page over plain HTTP — the bridge only stores the result)
| # | Request (made by the page with `fetch`) | Note |
|---|---|---|
| 8 | `GET <url from 7>` or, by IP, `GET http://<ip>:18910/info` | reply `{"ctrlInfoUrl":…, "token":"<32 chars>", "usn":…, "deviceName":…, "modelName":…}` |
| 9 | `GET app/config_read?key=pc_device_id` (bridge) | a stable id for this computer; sent as `did` |
| 10 | `POST <ctrlInfoUrl>?ts=<ms>&nonce=<6 alnum>&sign=<md5…>&did=<pc_device_id>` | reply `{"code":200,"data":{"token":"<iv>","info":"<base64 AES-CBC>"}}`; the page decrypts it (§5) |
| 11 | `POST app/config_write` (bridge) | `{"key":"machine_list_of_LAN","value":"[{\"uuid\":\"…\",\"deviceId\":\"lank3newdev\",\"modeId\":\"20024\",\"broker\":\"mqtts://192.168.1.60:9883\",\"username\":\"…\",\"password\":\"…\",\"devicecrt\":\"…\",\"devicepk\":\"…\",…}]"}` |

The webview must allow these cross-origin requests from the page to private-network addresses (printer port 18910, the
`ctrlInfoUrl` and the camera's HTTP-FLV URL), or the bridge must proxy them. Our native bridge proxies them (§8):
the page routes requests 8 and 10 through `lanUrl()` (`src/host/lanPair.ts`) when the host passes `?lan=`.

### 7.4 MQTT, per LAN printer (on start-up for each saved printer, and right after pairing)
| # | Call | Example body | Reply `data` |
|---|---|---|---|
| 12 | `POST mach_mqtt/create` | `{"cn":"lan-uuid-ks1-0001","identity":192045005}` | `0` (or `-1` = already exists) |
| 13 | `POST mach_mqtt/event_call` | `{"identity":192045005,"script":"window.mach_event_call_v2_192045005"}` | `0` |
| 14 | `POST mach_mqtt/data_call` | `{"identity":192045005,"script":"window.mach_data_call_v2_192045005"}` | `0` |
| 15 | `GET mach_mqtt/connected` | `?identity=192045005` | `1` connected / `0` not / `-1` (see §8) |
| 16 | `PUT mach_mqtt/connect` (only if not connected) | `{"identity":192045005,"url":"mqtts://192.168.1.50:9883","device_type":"fdm","username":"…","password":"…","clientid":"<fresh uuid>","Certificate":"<devicecrt PEM>","PrivateKey":"<devicepk PEM>","KeyStore":""}` | `0`, `-1` refused |
| 17 | host → `window.mach_event_call_v2_<identity>(action, code, msg)` | `(1, 0, "")` connected; `(1, ≠0)` failed; `(2, …)` disconnected; `(4, …)` connection lost | |
| 18 | `POST mach_mqtt/subscribe` (after 17 = connected) | `{"identity":192045005,"topic":"anycubic/anycubicCloud/v1/printer/+/20025/lanks1dev0001/#"}` | `0` |
| 19 | `POST mach_mqtt/publish` | `{"identity":192045005,"topic":"anycubic/anycubicCloud/v1/web/printer/20025/lanks1dev0001/info","payload":"{\"type\":\"info\",\"action\":\"query\",\"timestamp\":1797451254913,\"msgid\":\"2b18dfa7-…\",\"data\":null}"}` | `0` ok, `-1` failed |
| 20 | host → `window.mach_data_call_v2_<identity>(topic, payload)` | `("anycubic/anycubicCloud/v1/printer/public/20025/lanks1dev0001/print/report", "{\"type\":\"print\",\"action\":\"query\",\"state\":\"printing\",\"code\":200,\"data\":{…}}")` | |
| 21 | `PUT mach_mqtt/disconnect` (printer removed) | `{"identity":192045005}` | |

`identity = |crc32(uuid + uuid)|` (§1). After 18 the page publishes its start-up queries (§3) and from then on only
step 19 (commands, §4) and the callback in step 20 are used. The bridge must keep the connection up and report drops
through step 17; the page turns every pending command off and disables controls on a drop.

### 7.5 Not needed for LAN-only
`account/*`, `cloud_mqtt/*`, all cloud REST calls (§2), `downloader/*`, `app/show_toast` and the other app helpers. Two
features degrade without the cloud: error codes show without text or help link (the text list comes from
`/portal/index/reason`), and drying presets use the built-in table (which this page always uses anyway).

## 8. The native bridge of this fork (`src/slic3r/GUI/Workbench/`)

- The page and the bridge are served by the app from `http://127.0.0.1:<random port>/<session token>/`; the page
  gets `?api=<that>/api/v1/`, `?lan=<that>/lan/` and `?language=` in its URL. Only same-origin requests with
  the token, our `Host` and (when present) our `Origin` are answered; no CORS headers are sent.
- `?lan=`: LAN pairing requests (`/info`, the ctrlInfo URL) go through the host (`lanUrl()` in `bridge.ts`), which
  only forwards to private IPv4 addresses. The official client has no such proxy; it relies on the printer's own
  CORS headers, which we could not check.
- Cloud REST goes through `Workbench_App_Base_Api` = `<that>/cloud`; the host adds the signature and token, so
  `account/headers` returns an empty header set and the page never holds credentials.
- Extra routes used by this page: `account/login` (opens the sign-in dialog) and `account/logout` — both exist in the
  official bridge as well. The page shows "Sign in / Sign out" only when the host offers the cloud.
- Test switch: `ACNEXT_NET_LOOPBACK=1` confines discovery and every connection to 127.0.0.1; see
  `mock/native_mock.py` for the loopback printer and cloud. Details of the cloud side: `CLOUD-NOTES.md`.

### 8.1 How this bridge meets §7 (LAN-only minimum)
All of §7.1–7.4 is implemented and was exercised against the loopback mock printer (`mock/native_mock.py`):
start-up reads, SSDP (search target `ac:3dprinter:fdm`, as the official client), pairing through the `?lan=` proxy,
`machine_list_of_LAN` storage (`<data dir>/workbench/config.json`, owner-only permissions), and one MQTT client per
printer (TLS with the printer's client certificate, no server-certificate check, keep-alive 10 s, automatic reconnect
with back-off). Differences in detail, none of which the page depends on:
- `mach_mqtt/connected` returns `-1` when the printer refused the user name / password. In the official client `-1`
  means "no client exists for this identity" (CLOUD-NOTES.md E.2); the page treats both as "not connected".
- A dropped connection is reported as event `(2, -1, msg)`; `(4, …)` is not sent. The page handles both the same way.
- `mach_mqtt/create` always answers `0`.

### 8.2 Print a sliced plate on a cloud printer (module `print`, this fork only)
The slicer's **Print** button (Anycubic printer, no print host, signed in) exports the plate's G-code (and, with the
existing Bambu-style export, a `.gcode.3mf`) to a temporary folder, hands the job to the host and switches to the
Device tab. The page shows the send sheet; the upload and start run natively (`src/slic3r/GUI/Workbench/CloudPrint.cpp`),
exactly as the official client (`.ux-review/official/PRINT-SEND-FLOW.md` §1 B–F). The page never sees the token.

| Resource | Method | Body / reply |
|---|---|---|
| `print/job_call`, `print/progress_call` | POST | `{script}`; the host calls `window.<name>()` when a job arrives / `window.<name>(progress)` |
| `print/job` | GET | `{job:{id, task_name, printer_model, filaments:[{index, color:[r,g,b], type}], has_3mf, size} \| null, busy, last}` |
| `print/send` | POST | `{job_id, printer_id, task_name, use_3mf, settings:{auto_leveling, vibration_compensation, flow_calibration, camera_timelapse}, ams:[{paint_index, ams_index, paint_color, ams_color, material_type}]}` → `0`, or code −1 with `{msg}` (`busy`, `no job`, `not signed in`, `empty name`, `no printer`, `unmapped filament`) |
| `print/discard` | POST | `{job_id}`: the sheet was closed; temporary files are removed |

Progress: `{job_id, step: lock|upload|register|parse|start|done, state: running|error|done, percent?, msg?, failed_step?, task_id?}`.
Sheet rules (`src/model/printSend.ts`): cloud printers only; blocked when offline, busy, model mismatch, ≥ 2 filaments
without ACE slots, an unassigned filament, a `gcode_3mf_support` printer without a package, or an empty name. Options
shown are those in `features` (time-lapse also needs a camera); they are remembered per printer (config key
`print_task_settings`). ACE mapping only for ≥ 2 filaments: same type first, then nearest colour.
Mock: `mock/native_mock.py` checks every request strictly and logs to `<work>/print.log`; `mock/scenes/printsheet.mjs`
renders the sheet against `mock_server.py` (dataset `printjob`).


### 8.3 Cloud camera (module `camera` and route `cloudcam/`, this fork only)

Cloud video of Anycubic printers is Agora RTC. WebKitGTK has no WebRTC, so the host plays it with a separate helper
program built on Agora's native Linux SDK (`src/slic3r/GUI/Workbench/cloudcam/README.md`; licence: the SDK is
downloaded on first use after the user agreed, never shipped or linked). The page never sees the Agora session.

| Resource | Method | Arguments → reply |
|---|---|---|
| `camera/cloud_state` | GET | → `{helper: bool, sdk: {state: ready\|missing\|downloading\|failed, version, size, host, percent, error?}}` |
| `camera/sdk_install` | POST | `{}` → `0`; starts the SDK download (poll `cloud_state`) |
| `camera/cloud_open` | POST | `{printer_id}` → `{stream: "cloudcam/<id>", id}`; or code −1 with `{reason, msg?, sdk?}`, reason one of `signin`, `helper-missing`, `sdk-missing` (with `sdk`), `network`, `order` (`msg` = the cloud's message), `unsupported` |
| `camera/cloud_status` | GET | `{id}` → `{state: ready\|starting\|playing\|ended\|failed, reason}`; reasons of a failed helper: `no-video`, `printer-left`, `token-expired`, `connect`, `encryption`, `sdk-load`, `sdk-init`, `session`, `crashed`, `helper-missing` |
| `camera/cloud_close` | POST | `{id}` → `0`; stops the helper (closing the stream does the same) |
| `GET /<token>/cloudcam/<id>` | | one-time live FLV (`video/x-flv`, chunked) from the helper; ends when the helper ends |

`cloud_open` sends order 1001 natively: `POST /work/operation/sendOrder` JSON
`{"order_id":1001,"printer_id":<id>,"shengwang_rtc_support":true}` → `data.shengwang {appid, channel, client_uid,
uid (printer), rtc_token, encryption_mode, encryption_key, encryption_kdf_salt, event_id}`. No stop order exists:
the printer stops publishing ~30 s after its last viewer left. The page plays the stream with the LAN camera's
mpegts.js settings and first checks `MediaSource.isTypeSupported('video/mp4; codecs="avc1.640028"')` (a GStreamer
H.264 decoder is needed). Mock: `mock/native_mock.py` answers order 1001 in the real shape and serves a mock SDK zip
(modes: `POST /mock/camera-mode?order=ok|refuse|offline|nortc|expired&sdk=ok|fail|badsum&helper=ok|crash|novideo|printerleft`);
`mock/fake_cloudcam.py` stands in for the helper (`ACNEXT_CLOUDCAM_HELPER`, loopback mode only).
