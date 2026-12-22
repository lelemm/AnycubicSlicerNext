# Anycubic cloud (and LAN details) — what the official client does, and what our bridge does

Research by static reading of the closed official client 2.0.0.7 (Windows) with the Zword RE tool; nothing of it was
executed and no network was used. Addresses are virtual addresses in the named DLL (image base `0x180000000`)
unless marked as file offsets. **No vendor secret values are written here** — only where they live.
Raw evidence (masked) is kept outside the repository (`.ux-review/build/evidence/track-e/research/`).

## Status in our native bridge (`src/slic3r/GUI/Workbench/`)

| Piece | Our implementation | Verified |
|---|---|---|
| REST signature headers (C) | `CloudAccount::request_headers()` adds `XX-Nonce/Timestamp/Signature/Version/IS-CN/Device-Type/Token` in our proxy (`/<token>/cloud/…`); the page never sees credentials (`account/headers` returns an empty set) | mock cloud only (signature checked there) |
| K1/K2, MQTT client cert/key, CA | **not in the repository**: read at run time from a folder the user configures (`workbench_vendor_dir` in the app config, or `ACNEXT_VENDOR_DIR`), files `cloud.json`, `mqtt_client.crt`, `mqtt_client.key`, `mqtt_ca.crt` | mock (invented values) |
| Login (B) | `account/login` opens a web dialog on `cloud.json` `login_url`; catches `acnext://login?code=`; `GET /v3/public/getoauthToken?code=<code>` (no body) → `data.access_token`; then `POST /v3/public/loginWithAccessToken {"device_type":"pcf","access_token":…,"pc_id":<install id>}` → `data.token` + `data.user`. See "Login, confirmed" below | **real sign-in done** (overseas account, 2026-12-17) and mock |
| Token storage | wxSecretStore (libsecret / Windows credential store / Keychain), service `AnycubicSlicerNext/WorkbenchCloud`; if no secret store, sign-in lasts until exit | not verified on a desktop with a keyring |
| Cloud MQTT (D) | `cloud_mqtt/connect`: TLS with the client cert from the vendor folder, no server verification, keep-alive 60, clean session; `clientid = pcf_ + md5(token)`, `password = base64(RSA-PKCS1v1.5(token, CA public key))`, `username = user|pcf|<U>|md5(clientid+password+clientid)` with **U = `user_email` of the user record (guess)** | mock broker checks all three |
| Send a sliced job (F) | **cloud**: `CloudPrint.cpp` — lockStorageSpace → PUT presigned URL → newUploadFile → getUploadStatus (≤ 4 queries, 1.5 s) → sendOrder order 1, as `.ux-review/official/PRINT-SEND-FLOW.md`; **LAN**: not implemented (upload format unknown) | strict mock only (`mock/native_mock.py`, `print.log`); never sent to the real cloud |
| Events | 500/0 connected, 500/≠0 failed, 501 lost, 502 SUBACK | mock |

### Login, confirmed (real sign-in, 2026-12-17)

Read in the official binaries and confirmed by a real sign-in with an overseas account. None of this is a secret.
- `login_url` = `https://uc.makeronline.com/login/oauth/authorize?client_id=<public id>&response_type=code&redirect_uri=acnext://login&scope=read&state=ac_slicer_next&lang=en`
  (Casdoor; `resources/cloud/cloud_profile.ini` of the official app). The official client also appends
  `&sa_identity_anonymous_id=<pc_id>`; the sign-in works without it. The reply is
  `acnext://login?code=<20 hex>&state=ac_slicer_next`. No PKCE: the `code_challenge`/`code_verifier` strings in
  `AnycubicSlicer.dll` belong to the bundled SimplyPrint login.
- **`XX-Device-Type` = `pcf`**, also the `device_type` of the `loginWithAccessToken` body
  (`cloud_sdk_cpp.dll` 0x1800cc170). The server uses it to pick the account-provider application for the code
  exchange: with `pc` (another Anycubic product) `getoauthToken` answers `{"code":0,"msg":"invalid_grant"}`.
- `XX-Version` = `2.0.0.7` (set at start-up by `cloud_setVersionHeader`; `V3.0.0` is only the fallback). The same
  string is hashed into `XX-Signature` = upper-case MD5 of `K1 + timestamp + version + K2 + nonce + K1`.
  `XX-IS-CN: 0`, `XX-LANGUAGE: US` for overseas.
- Step 1: `GET <rest_base>/v3/public/getoauthToken?code=<code>` with `Content-Type:
  application/x-www-form-urlencoded`, no body, no other parameter (`CloudClient::accessToken`, 0x180336bf0).
  The server reads the code from the query string only (a body answers `"code require"`). Reply `data` is an
  `AccessTokenResponse`: `access_token`, `id_token`, `refresh_token`, `expires`, `scope`, `token_type`.
- Step 2: `POST <rest_base>/v3/public/loginWithAccessToken`, `Content-Type: application/json; charset=UTF-8`, body
  `{"device_type":"pcf","access_token":"<data.access_token>","pc_id":"<id>"}` (format string 0x18064f680).
  Reply: `data.token` is the session token sent as `XX-Token` afterwards; `data.user` is the user record
  (`id, user_login, user_email, user_nickname, avatar, casdoor_user_id, …`, parser 0x1803341f0).
- REST base `https://cloud-universe.anycubic.com/p/p/workbench/api`, broker
  `mqtts://mqtt-universe.anycubic.com:8883`. Mainland: host `cloud-platform.anycubicloud.com`, `XX-IS-CN: 1`.
- Full evidence per fact (function and string addresses): `.ux-review/official/LOGIN-FLOW.md` (not in the repo).

STILL UNVERIFIED:
- `U` in the cloud MQTT user name (we use `user_email`), and the RSA padding (PKCS#1 v1.5 assumed).
- If a step fails, the app shows "Signing in to the Anycubic cloud failed." and logs which step and the server's
  message (never the token).

### Vendor folder default

`ACNEXT_VENDOR_DIR`, else app config `workbench_vendor_dir`, else `<data folder>/vendor` when it holds `cloud.json`
(Windows: `%APPDATA%\AnycubicSlicerNext\vendor\`), else `<base>/.secrets/anycubic-cloud` (base = folder
holding `resources/`: repository root in a build tree, install folder otherwise; git-ignored). With
`ACNEXT_NET_LOOPBACK=1` only an explicit `ACNEXT_VENDOR_DIR` is used.

What the user must decide/provide for the real cloud: whether to use Anycubic's app credentials at all (items 1–4 in
the table at the end belong to Anycubic); if yes, put them into a vendor folder on their own machine. The token exchange
and `XX-Device-Type` are confirmed by a real sign-in; `U` of the cloud MQTT user name still is not.

---

Legend: **FACT** = read directly in the binary/bundle at the cited place. **GUESS** = inference, not proven.

---

## A. Page hosting and CORS

**FACT**
- The web view is wxWidgets' `wxWebViewEdge` (WebView2). The Workbench panel is `Slic3r::GUI::WorkbenchPanel`
  (source path string `...\src\slic3r\Anycubic\Cloud\WorkbenchPanel.cpp`), constructor `0x181659b70` in
  `AnycubicSlicer.dll`. It loads `Workbench.dll` (string `0x1836189f8`; "load module failed" on error) and
  registers two `wxWebViewHandler` subclasses on the view:
  1. `WebRequestInject` (RTTI `.?AVWebRequestInject@@`, vtable `0x18363e340`, ctor `0x181788630`): a static
     file server. `slot_7` (`0x18178a6f0`, StartRequest) resolves the request path, picks a MIME type from a
     table by file extension (`0x181789080`: html, js, mjs, css, json, png, svg, woff2, wasm, map, …; default
     `application/octet-stream`) and replies with `Access-Control-Allow-Origin: *` and
     `Access-Control-Allow-Methods: GET, POST, OPTIONS`. Its data source is an object taken from the loaded
     Workbench module (ctor argument 5) — the ZIP inside `Workbench.dll`.
  2. The bridge router handler (ctor `0x181803ba0`, vtable `0x18364c940`): handler name `xhttp`, virtual host
     `ac.localhost` (strings `0x18364c980`, `0x18364c988`). It owns an `Anycubic::WKWebKit::Router`
     (`0x1819977f0`).
- Page URL: built in `0x1812787d0` as `<scheme>://<host>/Workbench/index.html`, where the two globals are
  initialised to `http` (`0x1800afb50`) and `localhost` (`0x1800afb20`) → **`http://localhost/Workbench/index.html`**.
  Environment variable `ACNEXT_WORKBENCH_ENV_VAR`, when set, replaces the whole URL (development override; the
  file handler is then created with the alternative scheme name `sftp`).
- How a plain `http://` URL reaches the handlers: this wx build has `wxWebViewHandler::GetVirtualHost()`
  (`0x1827f6d40`: returns the set virtual host, else `<name>.wxsite`), and the Edge backend registers a
  WebView2 `WebResourceRequested` filter with the pattern `*://%s/*` (string `0x1838a6af0`, used in
  `0x182806a20`, `0x182808b10`). So every request to host `localhost` or `ac.localhost`, any scheme, is answered
  natively; no local TCP server is involved.
- Bridge replies (`0x181997f90`, the router's dispatch) always carry
  `Access-Control-Allow-Origin: *`, `Access-Control-Allow-Methods: GET, POST, PUT, DELETE, OPTIONS`,
  `Access-Control-Allow-Headers: Content-Type, Authorization`, `Access-Control-Max-Age: 3600000`,
  `X-Content-Type-Options: nosniff`, content type `application/json;charset=UTF-8`.
  `OPTIONS` → `{"code":200,"msg":"Ok"}`; unknown route → `{"code":404,"msg":"NotFound"}`.
  Accepted methods: GET, POST, PUT, DELETE, OPTIONS.
- Complete list of bridge routes present in the binary: `raw/as_bridge_routes.txt` (49 routes: `account/*`,
  `app/*`, `downloader/*`, `cloud_mqtt/*`, `mach_mqtt/*`, `ssdp/*`, `FramSelectGcodeFile/*`).
  **There is no proxy/forward route**: nothing that fetches an arbitrary URL on the page's behalf.
- No web-security switch: the only WebView2 command-line argument strings in the binary are wx's own
  `--proxy-server="%s"` (`0x1838a6540` area); there is no `--disable-web-security`, no
  `--disable-features`, no `--ignore-certificate-errors`, and no `SetVirtualHostNameToFolderMapping`.

**GUESS**
- Since the native side neither proxies nor relaxes CORS, the page's cross-origin `fetch` calls to
  `http://<printer-ip>:18910/info`, to the `ctrlInfoUrl` and to the cloud REST base work in the official app only
  because **those servers answer with permissive CORS headers themselves** (printer firmware and Anycubic's API
  gateway). This cannot be confirmed without talking to a printer / the cloud.
- For our fork: serving the page from a custom scheme with `Access-Control-Allow-Origin: *` on the bridge is
  equivalent to what the official app does. If a printer firmware does not send CORS headers, a native proxy
  route would be an addition of ours, not a copy of the official behaviour.

---

## C. Cloud REST signing (`account/headers`)

**FACT**
- The header set is produced by `RequestFilter.dll`, whose single export is
  `const char* make_js(Account*)` (`0x180001de8` → `0x18009f360`). It returns a JSON object string
  `{"<name>":"<value>",…}` (format string `"%s":"%s",` at `0x180223028`) built from a `std::map`.
  `AnycubicSlicer.dll` imports it (import name string at `0x184084a9c`) and serves it from the
  `/api/v1/account/headers` route (route table `0x181754b20`).
- `Account` is an abstract interface implemented in `AnycubicSlicer.dll` (RTTI `.?AUAccount@@`). `make_js`
  calls: vtable+0x08 with argument 1 → token string; vtable+0x18 → bool "is CN"; vtable+0x20 → device-type
  string; vtable+0x28 → language string.
- Headers written by `0x18009eae0`:

  | Header | Value |
  |---|---|
  | `XX-Nonce` | random UUID string, 36 chars (boost::uuid random generator over `BCryptGenRandom`, `0x18009e440`) |
  | `XX-Timestamp` | current time in **milliseconds** as decimal (`_Xtime_get_ticks()/10000`, `0x1800a0010`) |
  | `XX-Signature` | see below |
  | `XX-Device-Type` | from `Account` vtable+0x20 |
  | `XX-Version` | constant `V3.0.0` (`0x180222f98`) |
  | `XX-LANGUAGE` | from `Account` vtable+0x28 |
  | `XX-IS-CN` | `"1"` or `"0"` (`0x18009e6b0`) from `Account` vtable+0x18 |
  | `XX-Token` | only when the token string is non-empty: the account token (`Account` vtable+0x08) |

- Signature (`0x18009e720`): `HEX_UPPER( MD5( K1 + timestamp + "V3.0.0" + K2 + nonce + K1 ) )`, plain string
  concatenation with no separators. MD5 is OpenSSL `EVP_md5` (the `EVP_MD` at `0x1802232a0` has type 4,
  size 16); the hex table at `0x180222fa0` is `0123456789ABCDEF` (upper case).
  `K1` and `K2` are two 32-character lowercase-hex constants at `0x180222f48` and `0x180222f70`
  (file offsets `0x221b48`, `0x221b70`). The token is **not** part of the signature.
- The web page adds `XX-LANGUAGE` itself as well (see HOST-CONTRACT §2); error codes 51000–51003 on the cloud
  side refer to these public parameters (track C notes).
- REST bases (plain text in `resources/cloud/cloud_profile.ini`, section `[cloud_platform]`):
  overseas `https://cloud-universe.anycubic.com/p/p/workbench/api`, mainland
  `https://cloud-platform.anycubicloud.com/p/p/workbench/api`, plus `…-test…/p/t/workbench/api` test hosts.
  `[work_bench]` has web bases `https://cloud-universe.anycubic.com/w/p/AcOrcaWeb` (and CN/test variants).

**GUESS**
- `K1` = cloud "app id", `K2` = cloud "app secret" (naming used by public write-ups of the Anycubic cloud API;
  the formula has the same shape). Not named in the binary.
- `XX-Device-Type` value and the exact language codes come from `AnycubicSlicer.dll` (see section B for what
  was found); the server is assumed to recompute the same MD5.

---

## E. LAN MQTT and SSDP

### E.1 Which DLL does what

**FACT** (imports of `AnycubicSlicer.dll`, `raw/imports_AnycubicSlicer.txt`; exports in `raw/exports.txt`)
- `mqtt_client.dll` — the actual MQTT client used for both LAN and cloud. C API: `mqtt_init_client`,
  `mqtt_create_client`, `mqtt_enable_feature`, `mqtt_connect_to_broker`, `mqtt_is_connected`, `mqtt_subscribe`,
  `mqtt_unsubscribe`, `mqtt_publish`, `mqtt_disconnect`, `mqtt_add_sink`/`mqtt_clear_sink`, `mqtt_destroy_client`.
  It statically contains **Eclipse Paho Asynchronous MQTT C Client 1.3.13** (strings `MQTTAsyncV3_Version 1.3.13`,
  source paths `…\dep_mqtt\src\MQTTAsync.c`) and OpenSSL.
- `MachMQTT.dll` — `MachMqtt_CreateClient(name, config, handler)` wraps `mqtt_client` for LAN printers
  (only that one function is imported).
- `mach_mqtt.dll` — message model/encoder for the printer protocol (`CreateTopic`, `CreateRequest`,
  `PushMessage`, `get_mach_mqtt_encoder`, `MachActionToEnum`, …; RTTI `mach_mqtt::FDM::Report::*Response`).
  Used by the native slicer UI (device panels), not by the Workbench bridge, which passes topic/payload through.
- `cloud_mqtt.dll` — same for the cloud (`CreateTopic`, `PushMessage`, router of `…Report` types) **plus**
  `CalculatePassword` and `GetPems` (section D).

### E.2 LAN connect (`PUT mach_mqtt/connect`)

**FACT**
- Route table: `0x1818f66b0` (source `…\Anycubic\WKWebKit\mach_mqtt.cpp`). JSON keys read for `connect`, in
  order: `identity, url, device_type, username, password, clientid, Certificate, PrivateKey, KeyStore`.
  `create` reads `cn, identity`.
- Handler `0x1818f3f10`: looks the instance up by `identity` (must have been made by `create`); if it has no
  client yet it fills a config and calls `MachMqtt_CreateClient`. Config values set there:
  **keep-alive 10 s** (`+0x48 = 0xa`), a second int `5` at `+0x4c`, features `mqtt_enable_feature(cfg, 9)`
  (bit 0 and bit 3).
- What `mqtt_client.dll` does with the config (`0x1800a8dc0`, `MqttClientImpl.cpp` "connect"):
  - `MQTTAsync_createWithOptions(serverURI, clientId, persistence = NONE)`.
  - `MQTTAsync_connectOptions` (struct version 8): `keepAliveInterval` = config keep-alive;
    `cleansession` = feature bit 0 (**set for LAN → clean session**); `maxInflight` 65535;
    `username`/`password` from config; `connectTimeout` **10 s**; `MQTTVersion` 0 = Paho default
    (**MQTT 3.1.1, falling back to 3.1**; not MQTT 5); `automaticReconnect` = feature bit 4
    (**not set for LAN**, so Paho does not reconnect by itself; `minRetryInterval` 1, `maxRetryInterval` 60, or 5
    when bit 4 is set). No Last-Will.
  - TLS options are attached only when the URI starts with `mqtts://` (prefix pointer `0x1803c01a8` →
    `0x1802ed090`): `MQTTAsync_SSLOptions` version 5 with `trustStore`, `keyStore`, `privateKey` from the
    config, **`enableServerCertAuth = 0` and `verify = 0`** — the server certificate is *not* verified and
    the host name is not checked. `sslVersion` default.
  - Each of the three PEM inputs goes through `0x1800cb550`: an **empty string is replaced by an embedded
    "AC Root CA" certificate** (`mqtt_client.dll` file offset `0x2f0d70`, self-signed, O=Anycubic, valid to
    2123); a value holding PEM text is written to a file (`fileop.cpp` `write_file`, directory given to
    `mqtt_init_client`) and the path is handed to Paho; anything else is treated as a path.
- QoS: the wrapper's publish/subscribe (`0x1800cab70`, `0x1800caf30`) take the QoS from the caller. Not traced
  further (see unknowns).
- Return values: every per-identity bridge call (`connected`, `subscribe`, `publish`, `disconnect`, …) goes
  through one helper (`0x1818f3160` pattern) that returns **-1 when no instance exists for that identity or the
  instance has no MQTT client object** (`instance+0x98 == 0`), i.e. `create`/`connect` has not happened or the
  client was destroyed. `connected` otherwise returns `mqtt_is_connected()` as 0/1.

**GUESS**
- Mapping of the three JSON fields: `Certificate` → Paho `keyStore` (client certificate = printer-issued
  `devicecrt`), `PrivateKey` → `privateKey` (`devicepk`), `KeyStore` → `trustStore` (the page sends `""`, which
  selects the embedded AC Root CA). The slots are filled in argument order, which fits this, but the stack
  shuffling was not followed instruction by instruction.
- Feature bit 3 (value 8) meaning is unknown (candidates: "TLS client certificate" or "log payloads").
- The broker URL in the decrypted pairing record is `mqtts://<ip>:<port>`; a client certificate is therefore
  mandatory on the printer side (mutual TLS) while the app accepts any server certificate. For our bridge:
  use TLS, present `devicecrt`/`devicepk`, **do not verify the server certificate** (or pin the AC Root CA as
  an optional hardening; unverified whether printers' certificates chain to it).

### E.3 SSDP (`ssdplib.dll`)

**FACT**
- Exports `search_devices` (`0x18000170d` → `0x1800242e0`, starts a detached thread) and `wait_search_devices`.
- Request (`0x180033d70`, sent by `0x18001b560`), exact bytes:
  `M-SEARCH * HTTP/1.1\r\nHost: 239.255.255.250:1900\r\nST: ac:3dprinter:{}\r\nMan: "ssdp:discover"\r\nMX: 5\r\n\r\n`
  where `{}` is the `st` argument (the page passes `fdm` → `ST: ac:3dprinter:fdm`).
  UDP to multicast `239.255.255.250`, port `1900` (`htons(0x76c)` in `0x1800231e0`), with a multicast group join
  ("joinMulticastGroup error:" on failure).
- Response parsing (`0x1800219d0`): HTTP-style headers into a map; it uses **`USN`** and **`LOCATION`**, and
  parses the LOCATION URL's query for **`modelId`**, **`ctrlType`** and **`cn`**; the literal `lan` is compared
  with `ctrlType`, and the `ac:3dprinter:` prefix is handled when reading the USN.
  It then calls the callback with `(context, id, model, url, 0)`.
- The bridge (`0x1818fbe10`, routes `ssdp/device_notify`, `ssdp/search_device`) turns that into the page call
  `window.device_notify(usn, model, url, last)`.

**GUESS**
- `id` is the USN with the `ac:3dprinter:` prefix removed, replaced by the `cn` query value depending on
  `ctrlType` (the branch condition's polarity was not resolved). `last = 1` is sent once after the search
  thread ends (count × timeout from `search_device {count, timeout}`).

---

## D. Cloud MQTT

**FACT**
- Brokers (plain strings in `AnycubicSlicer.dll`, file offsets `0x35b62a0`–`0x35b6318`):
  `mqtts://mqtt-universe.anycubic.com:8883` (overseas), `mqtts://mqtt.anycubic.com:8883` (mainland),
  tests `mqtts://mqtt-universe-testnew.anycubic.com:8883`, `mqtts://mqtt-test.anycubic.com:8883`.
  The URL is finally formatted as `%1%://%2%:%3%` with scheme `mqtts` or `mqtt` from a config flag
  (`0x18149be80`, source `…\Anycubic\MQTT\PluginsImpl\CloudMqttClient\CloudMqttClient.cpp`).
- **No REST call fetches MQTT credentials.** `cloud_mqtt/connect {device_type}` ends in `0x18149be80` →
  `0x18149f3b0`, which computes everything locally:
  1. `CloudMqtt::GetPems(Pem[])` returns three embedded PEM blobs named `AnycubicSlicer.crt`,
     `AnycubicSlicer.key`, `ca.crt` (`cloud_mqtt.dll` file offsets `0x30e770` certificate CN=AnycubicSlicer
     issued by AC Root CA; `0x30eea0` **private key**; `0x30f6f0` AC Root CA). These are the TLS client
     certificate/key and trust store: **cloud MQTT uses mutual TLS with one app-wide client certificate**.
     If `GetPems` fails: log "mqtt connect GetPems failed". If not logged in / not configured: "mqtt connect
     skipped: not allowed or not configured".
  2. `CloudMqtt::CalculatePassword(CalculateConfig&)` (`cloud_mqtt.dll` `0x1800b4e50`). Inputs: user
     identifier `U` (a string from the account config object), account token `T`, the constant app tag
     **`pcf`**, and an RSA public key opened from `ca.crt` ("openRootKey ca: {}", `0x1814a0660`). Outputs:
     - `clientid = "pcf_" + md5hex(T)` (format `{0}_{1}`, lower-case hex)
     - `password = base64( RSA_public_encrypt(T) )` (`0x18013d4b0` EVP_PKEY encrypt, `0x18013d090` base64)
     - `username = "user|pcf|" + U + "|" + md5hex(clientid + password + clientid)` (format `user|{0}|{1}|{2}`)
  3. `mqtt_create_client` with keep-alive **60 s**, `mqtt_enable_feature(cfg, 1)` (clean session only; no
     Paho automatic reconnect), then `mqtt_connect_to_broker`. TLS as in E.2: client cert + key presented,
     **server certificate not verified**.
- Topic templates in `cloud_mqtt.dll` (`CreateTopic`): `anycubic/anycubicCloud/v1/slicer/printer/{}/{}/{}`
  (publish, file offset `0x30bb80`) and `anycubic/anycubicCloud/v1/+/public/{}/{}/#` (subscribe, `0x30bbc0`).
- The bridge also has `cloud_mqtt/disconnect`, `unsubscribe` and `publish` routes (not used by our page).
- Event names in `cloud_mqtt.dll`: `CONNECT`, `DISCONNECT`, `SUBSCRIBE`, `CONNECT_LOST`, `PUBLISH`
  (these map to the numeric `action` 500–503 the page receives).

**GUESS**
- `U` is the account e-mail or user id from `user_info` (public write-ups of this protocol use the e-mail).
- RSA padding (PKCS#1 v1.5 vs OAEP) was not read; OpenSSL's default for `EVP_PKEY_encrypt` is PKCS#1 v1.5.
- The native side does not subscribe to anything by itself for the Workbench; the page asks for its three
  topics per printer. Reconnect is driven by the page (`cloud_mqtt/connected` polling + `connect`), since
  Paho auto-reconnect is off.

---

## B. Login ("Casdoor")

**FACT**
- Configuration is read from `resources/cloud/cloud_profile.ini` by `0x1812745a0` with a key suffix `_en` /
  `_cn` plus optional `_test`: `cloud_platform/cloud_platform_api`, `casdoor/casdoor_base_url`,
  `casdoor/casdoor_logout_base_url`, `casdoor/casdoor_client_id`, `captcha/captcha`,
  `makeronline/makeronline_url`, `casdoor/webwaken_download_file_base_url`.
  Production values (plain text in the ini): authorize `https://uc.makeronline.com/login/oauth/authorize`,
  logout `https://uc.makeronline.com/api/logout`; each region has its own `casdoor_client_id`
  (a 20-character hex string in the ini — an OAuth *public* client id, value not copied here) and a URL scheme
  (`acnext` overseas, `acnextcn` mainland).
- Login URL built in `0x181780000` (`CasdoorWebDialog`, source `…\Anycubic\Cloud\CasdoorWebDialog.cpp`):
  `<casdoor_base_url>?client_id=<id>&response_type=code&redirect_uri=acnext://login&scope=read&state=ac_slicer_next&lang=<zh|en>&sa_identity_anonymous_id=<analytics id>`
  (authorization-code flow; no `code_challenge`/PKCE and no client secret string next to it — the PKCE strings
  in the binary belong to the SimplyPrint integration).
- The dialog is a wx web view (`CasdoorWebDialog::OnNavigationRequest`/`OnNewWindow`/`OnScriptMessage`).
  The redirect `acnext://login?code=…` is handled by `AnycubicContext::HandleCasdoorLoginUrl` (`0x18126db80`):
  scheme `acnext`, host `login`, query `code`; logs "received login code", or "acnext://login without code".
  The same URL can arrive from the OS (`acnext://login`, `acnext://open` protocol handler strings at
  `0x18358faf8`), i.e. login in the system browser also works ("WebWakeUpHandle::casdoorMsgCallback").
- Code → token happens in `cloud_sdk_cpp.dll`, REST paths `/v3/public/getoauthToken` and
  `/v3/public/loginWithAccessToken` (file offsets `0x63f700`, `0x63f6d8`); the result arrives as
  `AccessTokenResponse` (`CloudEventHandler::event, AccessTokenResponse`, `CloudClientEvent.cpp`). Older
  password endpoints `/user/public/login`, `/user/public/logout` are also still present.
- Logout URL (`0x181780000`):
  `<casdoor_logout_base_url>?post_logout_redirect_uri=acnext://logout&state=ac_slicer_next&id_token_hint=<id_token>`.
  The embedded home/model pages get the session as `…&id_token=<id_token>` (`0x1814b3c00`, regex
  `(id_token=)[^&]*` to replace it) and `%sapi/auth-redirect?id_token_hint=%s&target_uri=%s`.
- Bridge `account/*` (`0x181754b20`, `…\WKWebKit\account.cpp`, class `WKAccount`): `login`, `logout`,
  `logged` (reply keys `status`, `user_info`, `access_token`, `login_token`), `headers` (reply keys `status`,
  `host`, `headers`), `status_notify`.
- Persisted settings keys seen in the account code: `access_token` and `autoLogin` (strings `0x1835b7758`,
  `0x1835b7768`, written through the app-config setter `0x1811f0040`), next to the section-like string `account`.
  User-info JSON fields parsed (`ACUserInfo::parse`): `casdoor_user_id`, `casdoor_user`, `user_email`,
  `user_nickname`, `avatar`, `mobile`, ….
- Environment overrides exist: `ORCA_MQTT_ENV_VAR` (cloud broker URL), `ACNEXT_WORKBENCH_ENV_VAR`,
  `ACNEXT_HOMEPAGE_ENV_VAR`.

**GUESS**
- Flow: Casdoor code → `getoauthToken` (returns Casdoor `access_token` + `id_token`) →
  `loginWithAccessToken` (returns the Anycubic session token used as `XX-Token` and the user record).
  Request/response field names were not read.
- `access_token` is stored in the app's normal config file under an `account` section and re-used at start
  when `autoLogin` is set (calling `loginWithAccessToken` again). A separate refresh-token call was not found;
  expiry is signalled by cloud code 10001 and the user logs in again.
- `logged.login_token` = the Anycubic session token (same value as `XX-Token`); `logged.access_token` = the
  Casdoor access token.

---

## F. Sending a sliced job to a printer

**FACT — LAN** (class `Slic3r::GUI::LanManger`, strings at file offsets `0x3639d00`–`0x363ac18`)
- The native slicer keeps its own LAN MQTT session (not the Workbench page's): it reads the same pairing
  record fields (`broker, username, password, cacrt, devicecrt, devicepk, modeId, deviceType`) and uses
  `mach_mqtt.dll` topics `anycubic/anycubicCloud/v1/slicer/printer/{modeId}/{deviceId}/{type}` (publish)
  and `anycubic/anycubicCloud/v1/printer/public/{modeId}/{deviceId}/#` (subscribe). Note the `slicer`
  segment where the web page uses `web`.
- Upload: `LanManger::LAN_GcodeUpload` (`0x181776f90`, `0x181777bf0`, lambdas `0x1817694e0` …) does an HTTP
  POST (libcurl through `Slic3r::Http`) with header **`X-File-Length: <decimal size>`**; progress log
  "Sending file! progress:", then it parses a JSON reply with `code`, `message`, `data`
  ("Invalid or no JSON data on token response", "Data content is empty!", "Sending system info success! body:").
  The target URL is not a constant in the binary; `mach_mqtt.dll` decodes an `info` report field
  **`urls.fileUploadurl`** (beside `urls.rtspUrl`).
- Start: `LanManger::LAN_SendRemotePrint` (`0x181778720`) checks the device is connected, builds a request of
  type **`print`** (action `start` in `mach_mqtt.dll`), logs the filament mapping
  (`paint_index, ams_index, paint_color RGBA, ams_color RGBA, material_type`) and "Sending print start
  success! fileName:". Field names of the encoded request in `mach_mqtt.dll`: `taskid, url, filename,
  filepath, filesize, filetype, md5, task_mode, task_settings{auto_leveling, vibration_compensation,
  flow_calibration, timelapse, dry_mode, drying_settings, ams_settings{use_ams, ams_box_mapping[{paint_index,
  ams_index, paint_color, ams_color, material_type}]}}, print_parameters, print_speed_mode`.
  The function also references the dummy URL `https://anycubic.com/store/aaa.gcode` and a 32-character
  constant beside it (`0x18363b940`, `0x18363b968`).
- Before file operations: `EnsureLanDeviceReadyForFileOps` (no client / not connected / "resubscribe print
  topic"); file actions `listLocal, fileDetails, renameFile, deleteLocal, listVideo, deleteVideo`.
- Bridge routes for the farm/"send to printers" page: `FramSelectGcodeFile/showSelectDialog`,
  `sendGcodeCreateBulkTask`, `sendCloudFileIdBulkTask`, `sendLanPrinterOperate`, `sendLanPrintersList`.

**FACT — cloud** (`cloud_sdk_cpp.dll` paths, `raw/cloud_sdk_api_paths.txt`)
- Storage/upload: `/v2/cloud_storage/lockStorageSpace`, `/user/cloud_storage/getTcCosTempToken` (Tencent COS
  temporary credentials), `/v2/profile/newUploadFile`, `/v2/cloud_storage/unlockStorageSpace`,
  `/work/index/getUploadStatus`, `/work/index/getModelFileInfo`.
- Start: `/work/operation/sendOrder` (same call the page uses), `/v3/printer/sendFile`,
  `/v2/device/getPrintOption`, farm: `/farm/printer/createBulkTask`, `/farm/device/createBulkTask`,
  `/farm/file/info`. UI text: "Task sent successfully, redirecting to the Workbench".

**FACT (2.0.0.7, read later — PRINT-SEND-FLOW.md, not in the repo)** — the cloud send uses no Tencent COS credentials:
lock storage space (`is_temp_file:1`) → one plain PUT to `data.preSignUrl` (no Content-Type, no XX-* headers) →
`/v2/profile/newUploadFile` with the upper-case MD5 → `getUploadStatus` (form `id=`) up to 3 retries → `sendOrder`
form-urlencoded, keys sorted, `order_id=1`, `data` JSON with `task_settings`, `ams_info` for multi-material jobs. This
replaces the cloud GUESS below; our implementation follows it (`CloudPrint.cpp`).

**GUESS**
- LAN sequence: (1) MQTT connected and `info` report received → take `urls.fileUploadurl`; (2) HTTP POST the
  `.gcode`/`.gcode.3mf` there with `X-File-Length`; (3) publish `print`/`start` with `filename`, `filepath`,
  `filesize`, `md5`, `taskid` and `task_settings`; the dummy `aaa.gcode` URL and fixed 32-char value fill
  `url`/`md5` when the file is already on the printer. Whether the upload body is raw or multipart, and any
  auth on that URL, were **not** determined.
- Cloud sequence: lock space → COS temp token → upload to COS → `newUploadFile` (register, returns file id) →
  unlock → `sendOrder` with order id 1 (start print) and the file id + print options. Order id and body were
  not read from the binary.

---

## Vendor secrets the cloud path needs, and where they live (no values here)

| # | What | Where | Needed for |
|---|---|---|---|
| 1 | Signing constant K1 (32 lower-case hex chars; probably the cloud "app id") | `RequestFilter.dll` VA `0x180222f48` (file offset `0x221b48`), used in `0x18009e720` | `XX-Signature` of every cloud REST call |
| 2 | Signing constant K2 (32 lower-case hex chars; probably the "app secret") | `RequestFilter.dll` VA `0x180222f70` (file offset `0x221b70`) | same |
| 3 | App-wide MQTT client certificate (CN=AnycubicSlicer, issued by "AC Root CA") | `cloud_mqtt.dll` file offset `0x30e770`, returned by `GetPems` as `AnycubicSlicer.crt` | TLS client auth to the cloud broker |
| 4 | **Private key** of that certificate (PEM, 1730 bytes) | `cloud_mqtt.dll` file offset `0x30eea0`, `AnycubicSlicer.key` | same |
| 5 | "AC Root CA" certificate (public; its RSA key encrypts the MQTT password) | `cloud_mqtt.dll` `0x30f6f0` (`ca.crt`), also `mqtt_client.dll` `0x2f0d70`, `MachMQTT.dll` `0x248a10` | MQTT password derivation; default trust store |
| 6 | Casdoor OAuth client ids (public identifiers, per region) | `resources/cloud/cloud_profile.ini` `[casdoor] casdoor_client_id_*` | login URL |
| 7 | A 32-character constant next to the dummy g-code URL | `AnycubicSlicer.dll` VA `0x18363b968` | LAN print start (probably a placeholder md5, not a secret) |

Not secrets but fixed protocol values: `XX-Version: V3.0.0`, MQTT app tag `pcf`, state `ac_slicer_next`,
redirect `acnext://login`.

Per-user/per-device material (never in the binaries): Casdoor code and tokens, the Anycubic session token
(`XX-Token`), and each LAN printer's `username/password/devicecrt/devicepk` from the pairing record.

Items 1–4 are Anycubic's own credentials. Shipping them in our fork (or extracting them at run time from an
installed official app) is a legal/policy decision for the project owner, not a technical one; without them
the cloud REST and cloud MQTT paths cannot work, while the **LAN path needs none of them**.

---

## Still unknown

- A: whether printers and the cloud gateway really send CORS headers (inferred from the absence of any proxy).
- B: request/response fields of `getoauthToken` / `loginWithAccessToken`; where exactly tokens are stored on
  disk; whether a refresh call exists.
- C: the exact `XX-Device-Type` string and language codes the `Account` object returns; whether the server
  accepts upper-case hex only.
- D: which account field is `U` in the MQTT username; RSA padding mode; meaning of numeric events 500–503 vs
  the enum names (mapping assumed by order).
- E: exact mapping `Certificate/PrivateKey/KeyStore` → Paho slots; meaning of feature bit 3; QoS values used
  by the bridge's subscribe/publish; the `ctrlType` branch in the SSDP parser; how `last=1` is emitted.
- F: LAN upload body format and authentication; exact `print/start` payload values; cloud order id and body
  for starting a print from an uploaded file.
