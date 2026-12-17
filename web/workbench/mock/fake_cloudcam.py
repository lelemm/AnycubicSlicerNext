#!/usr/bin/env python3
"""Fake cloud camera helper, for tests without Agora and without a real printer.

Same command line and pipes as the real helper (src/slic3r/GUI/Workbench/cloudcam/acnext_cloudcam.cpp):
  fake_cloudcam.py --sdk <dir> --data <dir> [--log-kb N] [--first-frame-timeout S]
  stdin: the 8 session lines from order 1001, then end of file = stop.  stdout: live FLV.  stderr: "cloudcam: ..." lines.
The app runs it instead of the real one with ACNEXT_NET_LOOPBACK=1 ACNEXT_CLOUDCAM_HELPER=<this file>.

It plays an FLV file in a loop, paced by its timestamps (env ACNEXT_FAKE_CAM_FLV, an H.264 video-only FLV, e.g. made
with ffmpeg testsrc). It checks that the session it got is the one the mock cloud handed out for order 1001
(env ACNEXT_FAKE_CAM_EXPECT = <mock work dir>/camera-session.json) and that --sdk holds the five SDK libraries.
Failure modes come from <mock work dir>/camera-mode.json (set with POST /mock/camera-mode?helper=... on the mock
cloud): ok | crash (abort after 4 s of video) | novideo (FAIL no-video after 6 s) | printerleft (FAIL after 5 s).
Log lines also go to <mock work dir>/camera.log (env ACNEXT_FAKE_CAM_LOG)."""
import json, os, signal, sys, threading, time

def arg(name, default=""):
    a = sys.argv
    return a[a.index(name) + 1] if name in a and a.index(name) + 1 < len(a) else default

T0 = time.time()
LOG = os.environ.get("ACNEXT_FAKE_CAM_LOG", "")
def say(msg):
    line = "cloudcam: [%6.1f s] %s" % (time.time() - T0, msg)
    print(line, file=sys.stderr, flush=True)
    if LOG:
        with open(LOG, "a") as f: f.write(time.strftime("%H:%M:%S ") + "fake helper pid %d: %s\n" % (os.getpid(), msg))

def fail(reason, code):
    say("FAIL " + reason); sys.exit(code)

sdk, data = arg("--sdk"), arg("--data")
if not sdk or not data:
    print("usage: fake_cloudcam.py --sdk <dir> --data <dir>", file=sys.stderr); sys.exit(2)
say("started: argv=%s" % " ".join(a if not a.startswith("/") else os.path.basename(a) for a in sys.argv[1:]))
lines = []
for _ in range(8):
    l = sys.stdin.readline()
    if not l: fail("session", 2)
    lines.append(l.rstrip("\n"))
names = ["appid", "channel", "rtc_token", "client_uid", "uid", "encryption_mode", "encryption_key", "encryption_kdf_salt"]
exp_path = os.environ.get("ACNEXT_FAKE_CAM_EXPECT", "")
if exp_path and os.path.exists(exp_path):
    exp = json.load(open(exp_path))
    bad = [n for n, v in zip(names, lines) if str(exp.get(n, "")) != v]
    say("session %s the order 1001 reply%s" % ("matches" if not bad else "DIFFERS from", "" if not bad else " (" + ", ".join(bad) + ")"))
    if bad: fail("session", 2)
else:
    say("session read (no expectation file)")
libs = ["libagora_rtc_sdk.so", "libagora-ffmpeg.so", "libagora-fdkaac.so", "libagora-soundtouch.so", "libaosl.so"]
missing = [l for l in libs if not os.path.isfile(os.path.join(sdk, l))]
if missing: fail("sdk-load", 3)
say("sdk folder ok (%s), LD_LIBRARY_PATH %s" % (os.path.basename(sdk), "set" if os.environ.get("LD_LIBRARY_PATH") == sdk else "NOT set"))
mode = "ok"
mpath = os.path.join(os.path.dirname(exp_path), "camera-mode.json") if exp_path else ""
if mpath and os.path.exists(mpath):
    mode = json.load(open(mpath)).get("helper", "ok")
say("mode " + mode)

stop = threading.Event()
signal.signal(signal.SIGTERM, lambda *a: stop.set())
def watch_stdin():
    while sys.stdin.read(1): pass
    stop.set()
threading.Thread(target=watch_stdin, daemon=True).start()

if mode == "novideo":
    stop.wait(6)
    if stop.is_set(): say("leaving"); sys.exit(0)
    fail("no-video", 6)

flv = open(os.environ.get("ACNEXT_FAKE_CAM_FLV", ""), "rb").read() if os.environ.get("ACNEXT_FAKE_CAM_FLV") else b""
if flv[:3] != b"FLV": fail("no-video", 6)
tags, i = [], 13
while i + 11 <= len(flv):
    t, sz = flv[i], int.from_bytes(flv[i + 1:i + 4], "big")
    ts = int.from_bytes(flv[i + 4:i + 7], "big") | (flv[i + 7] << 24)
    tags.append((t, ts, flv[i:i + 11 + sz + 4]))
    i += 11 + sz + 4
span = (tags[-1][1] if tags else 0) + 100
out = sys.stdout.buffer
time.sleep(1.5)  # the real printer needs 2-5 s for its first frame
start, loop, frames, first = time.time(), 0, 0, True
try:
    out.write(flv[:13])
    while not stop.is_set():
        for t, ts, raw in tags:
            if stop.is_set(): break
            if loop > 0 and (t != 9 or raw[12] == 0): continue  # later loops: no metadata, no second sequence header
            at = loop * span + ts
            delay = start + at / 1000.0 - time.time()
            if delay > 0: stop.wait(delay)
            if stop.is_set(): break
            b = bytearray(raw)
            b[4:7] = (at & 0xFFFFFF).to_bytes(3, "big"); b[7] = (at >> 24) & 0xFF
            out.write(b); out.flush()
            if t == 9:
                frames += 1
                if first: say("first frame: codec 2, 1280x720 (fake)"); first = False
            if mode == "crash" and time.time() - start > 4:
                say("crashing on purpose (mode crash)"); os.abort()
            if mode == "printerleft" and time.time() - start > 5:
                say("printer left (reason 0)"); out.close(); fail("printer-left", 7)
        loop += 1
except (BrokenPipeError, ValueError):
    say("the reader closed the stream")
say("leaving (%d frames)" % frames)
sys.exit(0)
