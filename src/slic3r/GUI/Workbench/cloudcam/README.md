# Cloud camera helper (`acnext-cloudcam`)

Live video of a cloud-connected Anycubic printer, shown in the Device tab's camera card with the same player as the
LAN camera. Linux only for now.

## Why a separate program

Anycubic printers publish cloud video through Agora RTC (encrypted channel, H.264). The only Agora client that works
in our WebKitGTK is Agora's **native Linux SDK** (WebKitGTK ships without WebRTC). That SDK is proprietary, and its
licence does not allow combining it with AGPLv3 code such as this slicer. So:

- the SDK is **not** in this repository, not shipped with the app and not linked into the slicer;
- this helper is its own small executable; the slicer talks to it only through pipes (session in on stdin, live FLV
  out on stdout);
- the helper itself is compiled against the SDK **headers only** and loads `libagora_rtc_sdk.so` with `dlopen` at run
  time from the folder the app downloaded it to, after the user agreed.

## Build

CMake builds the helper next to the slicer binary only when it finds the SDK headers:

```
cmake ... -DACNEXT_AGORA_SDK_DIR=/path/to/agora_sdk          # or: export ACNEXT_AGORA_SDK_DIR=... before configuring
```

`/path/to/agora_sdk` is the folder of the unpacked SDK zip that contains `include/IAgoraService.h` (the zip below,
folder `agora_sdk/`). Without it the helper is skipped (CMake prints "Cloud camera helper: skipped") and the app
reports the cloud camera as unavailable. Only the headers are read; no library of the SDK is needed at build time.

## Run time: the SDK download

When the user first plays a cloud camera, the card asks for permission to download the SDK. On "Download" the app
fetches, from Agora's own server:

| | |
|---|---|
| URL | `https://download.agora.io/sdk/release/agora_rtc_sdk.v4.4.33.3_29118_SERVER_20261124_1102_ubuntu14_04_5_1403129_external-20251021_1427-3a.zip` |
| Size | 33,717,514 bytes (32.2 MiB) |
| SHA-256 | `8622349762f67fe8c75785ba77eba1a222de9da78ccbf03ca5d1b3963b393c85` (checked; any other content is refused) |
| Unpacked | `libagora_rtc_sdk.so`, `libagora-ffmpeg.so`, `libagora-fdkaac.so`, `libagora-soundtouch.so`, `libaosl.so` (47.7 MB) into `<datadir>/workbench/agora/4.4.33.3/` |
| SDK files at run time | `<datadir>/workbench/agora/run/` (`agora-sdk.log` capped at 512 KB, `agora_cache.db`, `agoradns.dat`, `agorareport.dat`, `xdump_config`); the SDK's API log `agoraapi.log`, which records the channel name and uids, is deleted by the helper at start and exit |
| Remove | delete `<datadir>/workbench/agora/` (the app asks again next time) |

The URL is the one Agora publishes in its own Python server SDK (`agora_python_server_sdk` 2.4.11).

## Protocol between the app and the helper

```
acnext-cloudcam --sdk <dir> --data <dir> [--log-kb N] [--first-frame-timeout S]
```

- stdin: 8 lines — app id, channel, RTC token, own uid, printer (publisher) uid, encryption mode, encryption key,
  KDF salt (base64). Then stdin stays open; end of file (or SIGTERM) = leave the channel and exit.
- stdout: live FLV (video only, H.264). The SDK's own console output is sent to /dev/null.
- stderr: `cloudcam: …` lines with states and numbers only (never tokens, keys, salts or uids); on failure the last
  line is `cloudcam: FAIL <reason>`, reason one of `session sdk-load sdk-init connect encryption no-video
  printer-left token-expired`.
- exit code: 0 stopped / reader gone; 2 session; 3 sdk-load; 4 sdk-init; 5 connect; 6 no-video; 7 printer-left;
  8 encryption; 9 token-expired.

The session comes from order 1001 (`POST /work/operation/sendOrder {"order_id":1001,"printer_id":…,
"shengwang_rtc_support":true}`), sent by the app (`CloudCamera.cpp`); the page never sees it. There is no stop order:
the printer stops publishing ~30 s after its last viewer left.

For tests, `web/workbench/mock/fake_cloudcam.py` has the same command line and plays an FLV file in a loop
(selected with `ACNEXT_CLOUDCAM_HELPER`, honoured only with `ACNEXT_NET_LOOPBACK=1`).
