#!/usr/bin/env python3
"""Mock Anycubic LAN printer on 127.0.0.1, for testing the slicer's native Workbench bridge end to end.

Everything listens on 127.0.0.1 only and all data is invented. Standard library + the openssl CLI.

  python3 -I native_printer.py <work-dir> [--ssdp-port 19000] [--http-port 18910] [--mqtt-port 8883]

It provides
  - an SSDP responder (UDP 127.0.0.1:<ssdp-port>) answering M-SEARCH with a LOCATION on the pairing server;
  - the pairing endpoint (HTTP 127.0.0.1:<http-port>): GET /info -> {ctrlInfoUrl, token, usn, ...};
    POST /ctrl?ts&nonce&sign&did -> checks the signature, returns the AES-CBC encrypted connection record;
  - a minimal MQTT 3.1.1 broker over TLS (127.0.0.1:<mqtt-port>) with a mock CA, server certificate and a device
    client certificate (given to the client in the pairing record) — client certificates are required and verified;
  - the printer itself: answers the Workbench's queries, applies commands, and simulates a print
    (idle -> printing with progress, temperatures and ACE slots) when POST /mock/start is called.
and a mock Anycubic cloud (signed REST with the Workbench data of mock/gen_mock.py, a login page that redirects
to acnext://login?code=, the token exchange, and a cloud MQTT broker with mutual TLS that checks the derived
user name / password). It writes an invented "vendor folder" to <work-dir>/vendor for the slicer
(ACNEXT_VENDOR_DIR): invented app id / secret, a mock CA and client certificate. Nothing in it is Anycubic's.
Logs: <work-dir>/broker.log (every MQTT packet the broker routes, commands highlighted), <work-dir>/http.log.
"""
import argparse, asyncio, base64, hashlib, json, os, ssl, subprocess, sys, threading, time, urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ap = argparse.ArgumentParser()
ap.add_argument("work")
ap.add_argument("--ssdp-port", type=int, default=19000)
ap.add_argument("--http-port", type=int, default=18910)
ap.add_argument("--mqtt-port", type=int, default=8883)
ap.add_argument("--camera-port", type=int, default=18088, help="HTTP-FLV camera stub")
ap.add_argument("--camera-flv", default="", help="FLV file streamed by the camera stub (e.g. made with ffmpeg testsrc)")
ap.add_argument("--cloud-port", type=int, default=8790, help="mock cloud REST + login page")
ap.add_argument("--cloud-mqtt-port", type=int, default=8884, help="mock cloud MQTT broker (TLS)")
ap.add_argument("--storage-port", type=int, default=8791, help="mock storage host for the presigned PUT of a print job")
args = ap.parse_args()
WORK = os.path.abspath(args.work)
os.makedirs(WORK, exist_ok=True)
HOST = "127.0.0.1"

MODE_ID, DEVICE_ID = "20025", "mockdev0001"
USN = "uuid:fdm:aa-bb-cc-00-11-22"
PAIR_TOKEN = "0123456789abcdefFEDCBA9876543210"  # fake: [0:16] signs, [16:32] = AES key
MQTT_USER, MQTT_PASS = "mockuser", "mockpass"

LOCK = threading.Lock()
def log(name, line):
    with LOCK, open(os.path.join(WORK, name), "a", encoding="utf-8") as f:
        f.write(time.strftime("%H:%M:%S ") + line + "\n")

# ---------------------------------------------------------------- certificates (mock CA, server, device client)
def openssl(*a):
    subprocess.run(["openssl", *a], check=True, capture_output=True)

def make_certs():
    d = os.path.join(WORK, "certs"); os.makedirs(d, exist_ok=True)
    p = lambda n: os.path.join(d, n)
    if not os.path.exists(p("device.crt")):
        openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", p("ca.key"), "-out", p("ca.crt"), "-days", "30", "-subj", "/CN=Mock Printer CA")
        for n, cn in (("server", "127.0.0.1"), ("device", "mock-device")):
            openssl("req", "-newkey", "rsa:2048", "-nodes", "-keyout", p(n + ".key"), "-out", p(n + ".csr"), "-subj", "/CN=" + cn)
            openssl("x509", "-req", "-in", p(n + ".csr"), "-CA", p("ca.crt"), "-CAkey", p("ca.key"), "-CAcreateserial", "-out", p(n + ".crt"), "-days", "30")
    return d

CERTS = make_certs()
DEVICE_CRT = open(os.path.join(CERTS, "device.crt")).read()
DEVICE_KEY = open(os.path.join(CERTS, "device.key")).read()

def aes_encrypt(plain: bytes, key: str, iv: str) -> str:
    out = subprocess.run(["openssl", "enc", "-aes-128-cbc", "-K", key.encode().hex(), "-iv", iv.encode().hex(), "-base64", "-A"],
                         input=plain, capture_output=True, check=True).stdout
    return out.decode().strip()

def md5(s: str) -> str: return hashlib.md5(s.encode()).hexdigest()

# ---------------------------------------------------------------- printer state
S = {
    "state": "free", "printing": False, "paused": False, "progress": 0, "layer": 0, "layers": 240, "remain": 0, "elapsed": 0,
    "nozzle": 26.0, "nozzle_t": 0, "bed": 25.0, "bed_t": 0, "fan": 0, "aux": 0, "box_fan": 0,
    "lights": {1: 1, 3: 0}, "name": "Mock Kobra S1",
    "slots": [[0, "PLA", [253, 219, 39], 5], [1, "PLA", [206, 56, 69], 5], [2, "PETG", [0, 150, 57], 5], [3, "", [0, 0, 0], 4]],
    "loaded": 1, "taskid": "4242", "file": "Mock_part_PLA_0.2mm.gcode", "auto_feed": 1,
}

def project():
    if not S["printing"]: return None
    return {"taskid": S["taskid"], "filename": S["file"], "progress": S["progress"], "curr_layer": S["layer"], "total_layers": S["layers"],
            "remain_time": S["remain"], "print_time": S["elapsed"], "print_status": 1, "pause": 1 if S["paused"] else 0, "print_speed_mode": 2}

def temps():
    return {"curr_nozzle_temp": round(S["nozzle"]), "target_nozzle_temp": S["nozzle_t"], "curr_hotbed_temp": round(S["bed"]), "target_hotbed_temp": S["bed_t"]}

def boxes():
    return {"multi_color_box": [{"id": 0, "model_id": 40001, "status": 1, "temp": 31, "humidity": 33, "auto_feed": S["auto_feed"], "loaded_slot": S["loaded"],
             "drying_status": {"status": 0},
             "slots": [{"index": i, "status": st, "sku": "", "type": t, "color": c, "edit_status": 0, "source": 2} for i, t, c, st in S["slots"]]}]}

def reports_for(t, action):
    """(type, action, state, data) reports answering a query/command of type t."""
    busy = "busy" if S["printing"] else "free"
    if t == "lastWill": return [("lastWill", "query", "online", {})]
    if t == "status": return [("status", "query", busy, {"action_type": 1 if S["printing"] else 0})]
    if t == "info":
        if action == "setPrinterName": return [("info", action, "done", {"printerName": S["name"]})]
        if action == "net": return [("info", "net", "done", {"ip": HOST})]
        return [("info", "query", "done", {"state": busy, "printerName": S["name"], "firmware_version": "2.9.9.mock", "machine_mac": "AA:BB:CC:00:11:22",
                 "project": project(), "temp": temps(), "urls": {"rtspUrl": f"http://{HOST}:{args.camera_port}/flv"} if args.camera_flv else {}, "print_count": 12, "print_total_minutes": 840, "material_used_value": 1234,
                 "features": {"camera_support": 1 if args.camera_flv else 0, "preheating_support": 1, "calibration_support": 1, "auto_leveling_support": 1, "vibration_compensation_support": 1}})]
    if t == "tempature": return [("tempature", "auto", "done", temps())]
    if t == "fan": return [("fan", "query", "done", {"fan_speed_pct": S["fan"], "aux_fan_speed_pct": S["aux"], "box_fan_level": S["box_fan"]})]
    if t == "light": return [("light", "query", "done", {"lights": [{"type": k, "status": v, "brightness": 100 if v else 0} for k, v in S["lights"].items()]})]
    if t == "peripherie": return [("peripherie", "query", "done", {"camera": 1 if args.camera_flv else 0, "multiColorBox": 1, "udisk": 0})]
    if t == "properties": return [("properties", "read", "done", {"assistant_settings": [{"option": 0, "value": 1}, {"option": 3, "value": 1}, {"option": 4, "value": 1}, {"option": 5, "value": 1}]})]
    if t == "print":
        st = "paused" if S["paused"] else ("printing" if S["printing"] else "free")
        return [("print", action if action in ("query",) else "query", st, project() or {})] if S["printing"] or action == "query" else []
    if t == "multiColorBox": return [("multiColorBox", "getInfo", "done", boxes())]
    if t == "extfilbox": return [("extfilbox", "getInfo", "done", {"type": "", "color": [0, 0, 0], "loaded": 0})]
    return []

def apply_command(t, action, data):
    """Apply a command to the state. Returns extra reports."""
    data = data or {}
    if t == "print" and action == "pause" and S["printing"]: S["paused"] = True
    elif t == "print" and action == "resume" and S["printing"]: S["paused"] = False
    elif t == "print" and action == "stop" and S["printing"]:
        S.update(printing=False, paused=False, nozzle_t=0, bed_t=0, fan=0, aux=0)
        return [("print", "stop", "stoped", {"taskid": S["taskid"]})]
    elif t == "print" and action == "update":
        for k, v in (data.get("settings") or {}).items():
            if k == "target_nozzle_temp": S["nozzle_t"] = v
            elif k == "target_hotbed_temp": S["bed_t"] = v
            elif k == "fan_speed_pct": S["fan"] = v
            elif k == "aux_fan_speed_pct": S["aux"] = v
    elif t == "tempature" and action == "set":
        if data.get("type") == 1: S["bed_t"] = data.get("target_hotbed_temp", 0)
        else: S["nozzle_t"] = data.get("target_nozzle_temp", 0)
    elif t == "light" and action == "control": S["lights"][int(data.get("type", 1))] = int(data.get("status", 0))
    elif t == "fan" and action == "setSpeed":
        for k, key in (("fan_speed_pct", "fan"), ("aux_fan_speed_pct", "aux"), ("box_fan_level", "box_fan")):
            if k in data: S[key] = data[k]
    elif t == "info" and action == "setPrinterName": S["name"] = data.get("printerName", S["name"])
    elif t == "multiColorBox" and action == "setAutoFeed":
        b = (data.get("multi_color_box") or [{}])[0]; S["auto_feed"] = b.get("auto_feed", S["auto_feed"])
    return []

def start_print():
    S.update(printing=True, paused=False, progress=0, layer=0, remain=60, elapsed=0, nozzle_t=220, bed_t=60, fan=100, aux=40, loaded=1)

# ---------------------------------------------------------------- MQTT broker (3.1.1 subset)
class Broker:
    def __init__(self): self.clients = {}  # writer -> [subscriptions]
    @staticmethod
    def match(f, t):
        fp, tp = f.split("/"), t.split("/")
        for i, p in enumerate(fp):
            if p == "#": return True
            if i >= len(tp): return False
            if p != "+" and p != tp[i]: return False
        return len(fp) == len(tp)
    def route(self, topic, payload: bytes, origin="printer"):
        for w, subs in list(self.clients.items()):
            if any(self.match(s, topic) for s in subs):
                try: w.write(pkt(0x30, enc_str(topic) + payload))
                except Exception: pass
BROKER = Broker()

def enc_len(n):
    out = bytearray()
    while True:
        b = n % 128; n //= 128
        out.append(b | (0x80 if n else 0))
        if not n: return bytes(out)
def pkt(h, body): return bytes([h]) + enc_len(len(body)) + body
def enc_str(s): b = s.encode(); return len(b).to_bytes(2, "big") + b

def report_topic(t): return f"anycubic/anycubicCloud/v1/printer/public/{MODE_ID}/{DEVICE_ID}/{t}/report"

def publish_report(t, action, state, data, code=200):
    msg = {"type": t, "action": action, "state": state, "code": code, "msg": "", "msgid": os.urandom(8).hex(), "timestamp": int(time.time() * 1000), "data": data}
    BROKER.route(report_topic(t), json.dumps(msg).encode())

def handle_command(topic, payload):
    parts = topic.split("/")
    if len(parts) < 8 or parts[3] != "web" or parts[5] != MODE_ID or parts[6] != DEVICE_ID: return
    try: m = json.loads(payload)
    except Exception: log("broker.log", f"COMMAND (unparseable) {topic} {payload[:300]!r}"); return
    t, action = m.get("type", parts[7]), m.get("action", "")
    log("broker.log", f"COMMAND {topic} {json.dumps(m, separators=(',', ':'))}")
    extra = apply_command(t, action, m.get("data"))
    for r in extra + reports_for(t, action): publish_report(*r)

async def read_packet(reader):
    h = (await reader.readexactly(1))[0]
    n, mul = 0, 1
    for _ in range(4):
        b = (await reader.readexactly(1))[0]
        n += (b & 0x7F) * mul; mul *= 128
        if not b & 0x80: break
    return h, (await reader.readexactly(n) if n else b"")

def make_mqtt_handler(broker, auth, on_publish, logname):
  async def mqtt_client(reader, writer):
      peer = writer.get_extra_info("peername")
      cert = writer.get_extra_info("peercert")
      subs = []
      cid = "?"
      try:
          h, body = await read_packet(reader)
          if h >> 4 != 1: return
          pos = 2 + int.from_bytes(body[0:2], "big") + 1
          flags = body[pos]; keep = int.from_bytes(body[pos + 1:pos + 3], "big"); pos += 3
          def rd():
              nonlocal pos
              l = int.from_bytes(body[pos:pos + 2], "big"); s = body[pos + 2:pos + 2 + l].decode("utf-8", "replace"); pos += 2 + l; return s
          cid = rd(); user = rd() if flags & 0x80 else ""; pw = rd() if flags & 0x40 else ""
          ok = auth(cid, user, pw)
          log(logname, f"CONNECT client={cid} from={peer} keepalive={keep} user_ok={ok} client_cert={'CN=' + dict(x[0] for x in cert['subject']).get('commonName', '?') if cert else 'none'}")
          writer.write(pkt(0x20, bytes([0, 0 if ok else 5])))
          if not ok: return
          broker.clients[writer] = subs
          while True:
              h, body = await read_packet(reader)
              t = h >> 4
              if t == 8:  # SUBSCRIBE
                  pid = body[0:2]; i = 2; granted = []
                  while i < len(body):
                      l = int.from_bytes(body[i:i + 2], "big"); f = body[i + 2:i + 2 + l].decode(); i += 2 + l
                      q = body[i]; i += 1; subs.append(f); granted.append(min(q, 1))
                      log(logname, f"SUBSCRIBE client={cid} {f}")
                  writer.write(pkt(0x90, pid + bytes(granted)))
              elif t == 3:  # PUBLISH
                  qos = (h >> 1) & 3
                  l = int.from_bytes(body[0:2], "big"); topic = body[2:2 + l].decode(); i = 2 + l
                  if qos: writer.write(pkt(0x40, body[i:i + 2])); i += 2
                  payload = body[i:]
                  broker.route(topic, payload)
                  on_publish(topic, payload.decode("utf-8", "replace"))
              elif t == 12: writer.write(bytes([0xD0, 0]))
              elif t == 14: log(logname, f"DISCONNECT client={cid}"); return
              await writer.drain()
      except (asyncio.IncompleteReadError, ConnectionError, ssl.SSLError) as e:
          log(logname, f"connection error client={cid}: {e!r}")
      except Exception as e:
          log(logname, f"broker error client={cid}: {e!r}")
      finally:
          broker.clients.pop(writer, None)
          log(logname, f"CLOSED client={cid}")
          try: writer.close()
          except Exception: pass
  return mqtt_client

async def simulate():
    while True:
        await asyncio.sleep(2)
        # temperatures move toward their targets
        for cur, tgt, amb in (("nozzle", "nozzle_t", 26.0), ("bed", "bed_t", 25.0)):
            target = S[tgt] or amb
            S[cur] += max(-15, min(15, (target - S[cur]) * 0.5))
        if S["printing"] and not S["paused"]:
            S["progress"] = min(100, S["progress"] + 3); S["layer"] = S["layers"] * S["progress"] // 100
            S["remain"] = max(0, 60 - 60 * S["progress"] // 100); S["elapsed"] += 1
            if S["progress"] % 30 == 0: S["loaded"] = (S["loaded"] + 1) % 3
            if S["progress"] >= 100:
                S.update(printing=False, nozzle_t=0, bed_t=0, fan=0, aux=0)
                publish_report("print", "query", "finished", {"taskid": S["taskid"], "filename": S["file"], "progress": 100})
                continue
            publish_report("print", "query", "paused" if S["paused"] else "printing", project())
            if S["progress"] % 9 == 0: publish_report(*reports_for("multiColorBox", "getInfo")[0])
        publish_report(*reports_for("tempature", "auto")[0])

async def mqtt_main():
    ctx = ssl.create_default_context(ssl.Purpose.CLIENT_AUTH, cafile=os.path.join(CERTS, "ca.crt"))
    ctx.load_cert_chain(os.path.join(CERTS, "server.crt"), os.path.join(CERTS, "server.key"))
    ctx.verify_mode = ssl.CERT_REQUIRED
    ctx.verify_flags &= ~getattr(ssl, "VERIFY_X509_STRICT", 0)  # mock certificates carry no extensions
    srv = await asyncio.start_server(make_mqtt_handler(BROKER, lambda cid, u, p: u == MQTT_USER and p == MQTT_PASS, handle_command, "broker.log"), HOST, args.mqtt_port, ssl=ctx)
    log("broker.log", f"broker listening on {HOST}:{args.mqtt_port} (TLS, client certificate required)")
    asyncio.get_running_loop().create_task(simulate())
    async with srv: await srv.serve_forever()

# ---------------------------------------------------------------- pairing HTTP + control
LOOP = None
class H(BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def reply(self, obj, code=200):
        out = json.dumps(obj).encode()
        self.send_response(code); self.send_header("Content-Type", "application/json"); self.send_header("Content-Length", str(len(out))); self.end_headers()
        self.wfile.write(out)
    def do_GET(self):
        u = urllib.parse.urlsplit(self.path)
        log("http.log", f"GET {self.path} origin={self.headers.get('Origin')}")
        if u.path == "/info":
            return self.reply({"ctrlInfoUrl": f"http://{HOST}:{args.http_port}/ctrl", "token": PAIR_TOKEN, "usn": USN, "deviceName": S["name"], "modelName": "Anycubic Kobra S1"})
        self.reply({"code": 404}, 404)
    def do_POST(self):
        u = urllib.parse.urlsplit(self.path)
        q = dict(urllib.parse.parse_qsl(u.query))
        log("http.log", f"POST {self.path} origin={self.headers.get('Origin')}")
        if u.path == "/ctrl":
            want = md5(md5(PAIR_TOKEN[:16]) + q.get("ts", "") + q.get("nonce", ""))
            got = urllib.parse.unquote(q.get("sign", ""))
            if got != want or not q.get("did"):
                log("http.log", f"  pairing REFUSED (sign ok={got == want}, did={q.get('did')!r})")
                return self.reply({"code": 401, "msg": "bad signature"})
            iv = os.urandom(8).hex()
            rec = {"broker": f"ssl://{HOST}:{args.mqtt_port}", "username": MQTT_USER, "password": MQTT_PASS, "devicecrt": DEVICE_CRT, "devicepk": DEVICE_KEY,
                   "modeId": MODE_ID, "deviceId": DEVICE_ID, "modelName": "Anycubic Kobra S1", "ip": HOST, "version": {"firmware_version": "2.9.9.mock"}}
            log("http.log", f"  pairing OK for did={q.get('did')}")
            return self.reply({"code": 200, "data": {"token": iv, "info": aes_encrypt(json.dumps(rec).encode(), PAIR_TOKEN[16:32], iv)}})
        if u.path == "/mock/start":
            LOOP.call_soon_threadsafe(start_print); log("broker.log", "MOCK: print started"); return self.reply({"ok": 1})
        if u.path == "/mock/stop":
            LOOP.call_soon_threadsafe(lambda: S.update(printing=False)); return self.reply({"ok": 1})
        self.reply({"code": 404}, 404)

# ---------------------------------------------------------------- SSDP responder (unicast on loopback)
class Ssdp(asyncio.DatagramProtocol):
    def connection_made(self, t): self.t = t
    def datagram_received(self, data, addr):
        text = data.decode("utf-8", "replace")
        if not text.startswith("M-SEARCH"): return
        st = next((l.split(":", 1)[1].strip() for l in text.split("\r\n") if l.lower().startswith("st:")), "")
        log("http.log", f"SSDP M-SEARCH from {addr} ST={st}")
        loc = f"http://{HOST}:{args.http_port}/info?" + urllib.parse.urlencode({"deviceName": S["name"], "modelName": "Anycubic Kobra S1", "cn": "", "ctrlType": "lan", "ip": HOST})
        resp = f"HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=60\r\nST: {st}\r\nUSN: {USN}\r\nLOCATION: {loc}\r\nSERVER: Anycubic Kobra S1\r\n\r\n"
        self.t.sendto(resp.encode(), addr)


# ---------------------------------------------------------------- mock cloud
_tokf = os.path.join(WORK, "cloud-token.txt")  # stable across mock restarts, so a signed-in app stays signed in
CLOUD_TOKEN = open(_tokf).read().strip() if os.path.exists(_tokf) else "mock-cloud-token-" + os.urandom(6).hex()
open(_tokf, "w").write(CLOUD_TOKEN)
CLOUD_USER = {"id": 900001, "user_nickname": "Mock User", "user_email": "mock.user@example.invalid", "avatar": "", "casdoor_user_id": "mock-casdoor-1"}
API_PREFIX = "/p/p/workbench/api"

def make_vendor():
    d = os.path.join(WORK, "vendor"); os.makedirs(d, exist_ok=True)
    p = lambda n: os.path.join(d, n)
    if not os.path.exists(p("cloud.json")):
        openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", p("mock_ca.key"), "-out", p("mqtt_ca.crt"), "-days", "30", "-subj", "/CN=Mock Cloud Root CA")
        openssl("req", "-newkey", "rsa:2048", "-nodes", "-keyout", p("mqtt_client.key"), "-out", p("client.csr"), "-subj", "/CN=MockSlicer")
        openssl("x509", "-req", "-in", p("client.csr"), "-CA", p("mqtt_ca.crt"), "-CAkey", p("mock_ca.key"), "-CAcreateserial", "-out", p("mqtt_client.crt"), "-days", "30")
        json.dump({"app_id": os.urandom(16).hex(), "app_secret": os.urandom(16).hex(),
                   "login_url": f"http://{HOST}:{args.cloud_port}/login/oauth/authorize?client_id=mock&response_type=code&redirect_uri=acnext://login&scope=read&state=mock",
                   "device_type": "mock"}, open(p("cloud.json"), "w"), indent=1)
    return d, json.load(open(p("cloud.json")))

VENDOR_DIR, VENDOR = make_vendor()

def cloud_data():
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "mock_data.json")
    if not os.path.exists(path):
        subprocess.run([sys.executable, "-I", os.path.join(os.path.dirname(os.path.abspath(__file__)), "gen_mock.py")], check=True, capture_output=True)
    return json.load(open(path))["cloud"]
CLOUD = cloud_data()

def check_signature(h):
    ts, nonce, sig = h.get("XX-Timestamp", ""), h.get("XX-Nonce", ""), h.get("XX-Signature", "")
    a, s = VENDOR["app_id"], VENDOR["app_secret"]
    ver = "2.0.0.7"  # XX-Version of the official client; also hashed into the signature
    want = hashlib.md5((a + ts + ver + s + nonce + a).encode()).hexdigest().upper()
    fresh = ts.isdigit() and abs(int(ts) - time.time() * 1000) < 300000
    return sig == want and fresh and h.get("XX-Version") == ver

LOGIN_PAGE = """<!doctype html><meta charset=utf-8><title>Mock sign-in</title>
<body style="font:15px sans-serif;padding:40px;background:#f4f5f7"><div style="background:#fff;padding:28px;border-radius:10px;max-width:360px;margin:auto">
<h2 style="margin-top:0">MOCK account provider</h2><p>Test page on 127.0.0.1. No real account.</p>
<p><a id=go href="acnext://login?code=MOCKCODE123&state=mock" style="display:inline-block;background:#1f6feb;color:#fff;padding:10px 18px;border-radius:6px;text-decoration:none">Sign in as Mock User</a></p></div>"""

class CloudH(BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def reply(self, obj, code=200, ctype="application/json"):
        out = obj.encode() if isinstance(obj, str) else json.dumps(obj).encode()
        self.send_response(code); self.send_header("Content-Type", ctype); self.send_header("Content-Length", str(len(out))); self.end_headers()
        self.wfile.write(out)
    def handle_any(self, method):
        u = urllib.parse.urlsplit(self.path)
        q = dict(urllib.parse.parse_qsl(u.query))
        n = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(n).decode("utf-8", "replace") if n else ""
        if u.path.startswith("/login/"):
            log("cloud.log", f"LOGIN PAGE {u.path} client_id={q.get('client_id')} redirect_uri={q.get('redirect_uri')}")
            return self.reply(LOGIN_PAGE, ctype="text/html; charset=utf-8")
        if u.path == "/mock/camera-mode":
            for k in ("order", "sdk", "helper"):
                if k in q: CAMERA_MODE[k] = q[k]
            json.dump(CAMERA_MODE, open(os.path.join(WORK, "camera-mode.json"), "w"))
            log("camera.log", f"MODE {json.dumps(CAMERA_MODE)}")
            return self.reply(CAMERA_MODE)
        if u.path == "/mock/agora-sdk.zip":
            return self.agora_zip()
        if u.path == "/mock/print-mode":
            for k in ("put", "parse", "order"):
                if k in q: PRINT_MODE[k] = q[k]
            if "free" in q:  # free=<printer id>: the printer finished its job (idle again)
                pr = cloud_printer(q["free"])
                if pr:
                    pr["is_printing"] = 1
                    h = CLOUD.get(f"/v5/printer/home?printer_id={pr['id']}", {}).get("data", {}).get("printer")
                    if h: h["is_printing"] = 1; h["current_project"] = None
            if "ace" in q:  # ace=nopetg: the PETG slot of "S1 Print · ACE" holds PLA (a PETG filament then has no slot)
                sl = CLOUD["/v5/printer/home?printer_id=70011"]["data"]["printer"]["material_shelves"]["multi_color_box"][0]["slots"][2]
                sl.update({"type": "PLA", "name": "PLA", "color": [128, 128, 128]} if q["ace"] == "nopetg" else {"type": "PETG", "name": "PETG", "color": [10, 70, 160]})
                PRINT_MODE["ace"] = q["ace"]
            plog(f"MODE {json.dumps(PRINT_MODE)}")
            return self.reply(PRINT_MODE)
        if not u.path.startswith(API_PREFIX):
            return self.reply({"code": 404}, 404)
        path = u.path[len(API_PREFIX):]
        sig_ok = check_signature(self.headers)
        tok = self.headers.get("XX-Token", "")
        log("cloud.log", f"REST {method} {path} q={json.dumps(q)} sig_ok={sig_ok} token_ok={tok == CLOUD_TOKEN} lang={self.headers.get('XX-LANGUAGE')} body={body[:500]}")
        if not sig_ok:
            return self.reply({"code": 51001, "msg": "mock: bad signature", "data": None})
        try: bj = json.loads(body) if body else {}
        except Exception: bj = {}
        if path == "/v3/public/getoauthToken":
            # As the real server: a GET with the code in the query string only, no body.
            ok = method == "GET" and q.get("code") == "MOCKCODE123" and not body
            return self.reply({"code": 1, "msg": "ok", "data": {"access_token": "mock-access", "id_token": "mock-id", "refresh_token": "mock-refresh", "expires": 7200, "scope": "read", "token_type": "Bearer"}} if ok else {"code": 10002, "msg": "bad code", "data": None})
        if path == "/v3/public/loginWithAccessToken":
            ok = bj.get("access_token") == "mock-access" and set(bj) == {"device_type", "access_token", "pc_id"} and bj.get("pc_id")
            log("cloud.log", f"  loginWithAccessToken body keys={sorted(bj)} device_type={bj.get('device_type')} pc_id_present={bool(bj.get('pc_id'))} ok={bool(ok)}")
            return self.reply({"code": 1, "msg": "ok", "data": {"token": CLOUD_TOKEN, "user": CLOUD_USER}} if ok else {"code": 10002, "msg": "bad", "data": None})
        if path != "/portal/index/reason" and tok != CLOUD_TOKEN:
            return self.reply({"code": 10001, "msg": "mock: token expired", "data": None})
        if path == "/work/operation/sendOrder" and bj.get("order_id") == 1001:
            return self.reply(camera_order(self.headers, body, bj))
        if path in PRINT_PATHS or (path == "/work/operation/sendOrder" and self.headers.get("Content-Type", "").startswith("application/x-www-form-urlencoded")):
            return self.reply(print_call(path, method, self.headers, body))
        if path == "/work/operation/sendOrder":
            log("cloud.log", f"ORDER {body}")
        resp = None
        pairs = list(q.items()) + ([(k, v) for k, v in bj.items() if not isinstance(v, (dict, list))] if isinstance(bj, dict) else [])
        for k, v in pairs:
            if resp is None: resp = CLOUD.get(f"{path}?{k}={v}")
        if resp is None: resp = CLOUD.get(f"{method} {path}", CLOUD.get(path, {"code": 1, "data": None, "msg": "mock-default"}))
        self.reply(resp)
    def agora_zip(self):
        log("camera.log", f"SDK download requested (mode sdk={CAMERA_MODE['sdk']}) ua={self.headers.get('User-Agent')}")
        if CAMERA_MODE["sdk"] == "fail":
            return self.reply({"code": 404}, 404)
        data = MOCK_SDK_ZIP if CAMERA_MODE["sdk"] != "badsum" else MOCK_SDK_ZIP[:-1] + bytes([MOCK_SDK_ZIP[-1] ^ 1])
        self.send_response(200); self.send_header("Content-Type", "application/zip"); self.send_header("Content-Length", str(len(data))); self.end_headers()
        try:
            for i in range(0, len(data), 65536):  # ~3 s, so the progress can be seen
                self.wfile.write(data[i:i + 65536]); self.wfile.flush(); time.sleep(0.1)
        except (BrokenPipeError, ConnectionResetError):
            log("camera.log", "  SDK download aborted by the client"); return
        log("camera.log", f"  SDK zip sent ({len(data)} bytes)")
    def do_GET(self): self.handle_any("GET")
    def do_POST(self): self.handle_any("POST")
    def do_DELETE(self): self.handle_any("DELETE")

# ---------------------------------------------------------------- mock cloud: camera (order 1001, Agora session)
# Order 1001 answers in the shape of the real service (checked on the user's account, 2026-12-17): data.shengwang with
# appid, channel, client_uid, uid (the printer's publisher uid), rtc_token, encryption_mode AES_256_GCM2,
# encryption_key, encryption_kdf_salt (base64 of 32 bytes), event_id. All values here are invented. Without
# "shengwang_rtc_support": true the real server refuses ("Video service upgraded…"). The session handed out is written
# to <work>/camera-session.json so the fake helper (fake_cloudcam.py) can check what the app passed on.
# Modes (POST /mock/camera-mode?...): order=ok|refuse|offline|nortc|expired, sdk=ok|fail|badsum, helper=ok|crash|novideo|printerleft.
# The mock SDK zip (GET /mock/agora-sdk.zip) holds five placeholder files named like the SDK's libraries; its
# SHA-256 and size are written to <work>/agora-sdk.sha256 / agora-sdk.size for ACNEXT_AGORA_SDK_SHA256 / _SIZE.
CAMERA_MODE = {"order": "ok", "sdk": "ok", "helper": "ok"}
json.dump(CAMERA_MODE, open(os.path.join(WORK, "camera-mode.json"), "w"))

def make_mock_sdk_zip():
    import io, random, zipfile
    rnd = random.Random(1001)
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_STORED) as z:
        z.writestr("agora_sdk/include/IAgoraService.h", "// mock SDK: placeholder, not Agora's\n")
        for name, size in (("libagora_rtc_sdk.so", 1200000), ("libagora-ffmpeg.so", 400000), ("libagora-fdkaac.so", 100000),
                           ("libagora-soundtouch.so", 80000), ("libaosl.so", 60000), ("libagora_rtm_sdk.so", 50000)):
            z.writestr("agora_sdk/" + name, rnd.randbytes(size))
    data = buf.getvalue()
    open(os.path.join(WORK, "agora-sdk.sha256"), "w").write(hashlib.sha256(data).hexdigest())
    open(os.path.join(WORK, "agora-sdk.size"), "w").write(str(len(data)))
    return data
MOCK_SDK_ZIP = make_mock_sdk_zip()

def camera_order(headers, body, bj):
    pid = bj.get("printer_id")
    pr = cloud_printer(str(pid)) if pid is not None else None
    ct = headers.get("Content-Type", "")
    log("camera.log", f"ORDER 1001 body={body} content_type={ct!r} mode={CAMERA_MODE['order']}")
    if not ct.startswith("application/json"):
        return {"code": 99001, "msg": "mock: order 1001 must be JSON", "data": None}
    if list(bj.keys()) != ["order_id", "printer_id", "shengwang_rtc_support"] or not isinstance(pid, int):
        log("camera.log", f"  REJECT: keys {list(bj.keys())}, printer_id type {type(pid).__name__}")
        return {"code": 99001, "msg": "mock: unexpected order 1001 body", "data": None}
    if bj.get("shengwang_rtc_support") is not True or CAMERA_MODE["order"] == "nortc":
        return {"code": 10107, "msg": "Video service upgraded, please update the app to the latest version.", "data": None}
    if pr is None:
        return {"code": 10004, "msg": "Printer not found", "data": None}
    if CAMERA_MODE["order"] == "offline" or int(pr.get("device_status", 1)) != 1:
        return {"code": 10011, "msg": "The printer is offline.", "data": None}
    if CAMERA_MODE["order"] == "expired":  # what the cloud answers when the sign-in has expired
        return {"code": 10001, "msg": "Token expired, please log in again.", "data": None}
    if CAMERA_MODE["order"] == "refuse":
        return {"code": 10012, "msg": "The printer is busy with another video session.", "data": None}
    sw = {"appid": os.urandom(16).hex(), "channel": "mock-" + os.urandom(6).hex(), "client_uid": 100000 + int.from_bytes(os.urandom(2), "big"),
          "uid": 200000 + int.from_bytes(os.urandom(2), "big"), "rtc_token": "007mock" + base64.b64encode(os.urandom(90)).decode(),
          "encryption_mode": "AES_256_GCM2", "encryption_key": os.urandom(32).hex(),
          "encryption_kdf_salt": base64.b64encode(os.urandom(32)).decode(), "event_id": os.urandom(8).hex()}
    json.dump({k: str(v) for k, v in sw.items()}, open(os.path.join(WORK, "camera-session.json"), "w"))
    log("camera.log", f"  OK: session issued for printer {pid} (values in camera-session.json)")
    return {"code": 1, "msg": "success", "data": {"shengwang": sw, "token": None}}

# ---------------------------------------------------------------- mock cloud: "Print" (PRINT-SEND-FLOW.md §1 B-F)
# Every request of the send sequence is checked strictly against the official client's wire format and REJECTED
# (code 99001, reason in print.log) on any deviation: method, content type, header set, JSON key order and
# compactness, form key set/order, percent-encoding, MD5 case, ids that do not belong together.
# Error modes (POST /mock/print-mode?put=fail|ok&parse=never|ready&order=refuse|ok on the cloud port) let the
# client's error paths be exercised. Log: <work>/print.log.
PRINT_PATHS = {"/v2/cloud_storage/lockStorageSpace", "/v2/cloud_storage/unlockStorageSpace", "/v2/profile/newUploadFile", "/work/index/getUploadStatus"}
PRINT_MODE = {"put": "ok", "parse": "ready", "order": "ok"}
LOCKS = {}     # lock id -> {size, name, state, md5, query}
FILES = {}     # file id -> {lock, queries, times}
NEXT = {"lock": 51000, "file": 61000, "task": 71000}
REST_HEADERS = {"host", "accept", "accept-encoding", "content-type", "content-length", "xx-nonce", "xx-timestamp", "xx-signature",
                "xx-version", "xx-device-type", "xx-is-cn", "xx-language", "xx-token"}
PUT_HEADERS = {"host", "accept", "accept-encoding", "content-length"}
CT_JSON, CT_FORM = "application/json; charset=UTF-8", "application/x-www-form-urlencoded"

def plog(line): log("print.log", line)
def reject(call, why):
    plog(f"REJECT {call}: {why}")
    return {"code": 99001, "msg": f"mock rejected {call}: {why}", "data": None}

def pairs_dump(v):
    """Compact JSON of a value parsed with object_pairs_hook=list (keeps order and duplicate keys)."""
    if isinstance(v, PairList): return "{" + ",".join(json.dumps(k, ensure_ascii=False) + ":" + pairs_dump(x) for k, x in v) + "}"
    if isinstance(v, list): return "[" + ",".join(pairs_dump(x) for x in v) + "]"
    return json.dumps(v, ensure_ascii=False)
class PairList(list): pass
def parse_pairs(text): return json.loads(text, object_pairs_hook=lambda kv: PairList(kv))
def keys(pl): return [k for k, _ in pl]
def val(pl, k): return next(v for kk, v in pl if kk == k)

def check_headers(call, headers, allowed):
    extra = [h for h in headers.keys() if h.lower() not in allowed]
    return f"unexpected header(s) {extra}" if extra else None

def strict_json(call, headers, body, want_keys):
    if headers.get("Content-Type") != CT_JSON: return None, f"Content-Type {headers.get('Content-Type')!r}, want {CT_JSON!r}"
    try: pl = parse_pairs(body)
    except Exception as e: return None, f"body is not JSON: {e}"
    if not isinstance(pl, PairList): return None, "body is not a JSON object"
    if keys(pl) != want_keys: return None, f"keys {keys(pl)}, want {want_keys} (order matters)"
    if pairs_dump(pl) != body: return None, f"body is not the compact serialization: {body!r}"
    return pl, None

def form_pairs(call, headers, body):
    if headers.get("Content-Type") != CT_FORM: return None, f"Content-Type {headers.get('Content-Type')!r}, want {CT_FORM!r}"
    out = []
    for part in body.split("&"):
        if "=" not in part: return None, f"form part without '=': {part!r}"
        k, raw = part.split("=", 1)
        dec = urllib.parse.unquote(raw)
        if urllib.parse.quote(dec, safe="-._~") != raw: return None, f"value of {k!r} is not upper-case RFC 3986 percent-encoded: {raw[:80]!r}"
        out.append((k, dec))
    return out, None

def cloud_printer(pid):
    for p in CLOUD["/v5/printer/list"]["data"]["printers"]:
        if str(p["id"]) == str(pid): return p
    return None

def print_call(path, method, headers, body):
    call = path.rsplit("/", 1)[-1]
    if method != "POST": return reject(call, f"method {method}, want POST")
    why = check_headers(call, headers, REST_HEADERS)
    if why: return reject(call, why)
    if path == "/v2/cloud_storage/lockStorageSpace":
        pl, why = strict_json(call, headers, body, ["is_temp_file", "size", "name"])
        if why: return reject(call, why)
        if val(pl, "is_temp_file") != 1: return reject(call, "is_temp_file must be 1 for a print job")
        if not isinstance(val(pl, "size"), int) or val(pl, "size") <= 0: return reject(call, "size must be a positive integer")
        name = val(pl, "name")
        if not isinstance(name, str) or not (name.endswith(".gcode") or name.endswith(".gcode.3mf")) or name in (".gcode", ".gcode.3mf"):
            return reject(call, f"name {name!r} must be '<task>.gcode' or '<task>.gcode.3mf'")
        NEXT["lock"] += 1; lid = NEXT["lock"]
        sig = os.urandom(8).hex()
        LOCKS[lid] = {"size": val(pl, "size"), "name": name, "state": "locked", "md5": None, "query": f"X-Amz-Signature={sig}&X-Amz-Expires=900"}
        url = f"http://{HOST}:{args.storage_port}/temp/{lid}/{urllib.parse.quote(name)}?{LOCKS[lid]['query']}"
        plog(f"OK lockStorageSpace size={val(pl, 'size')} name={name!r} -> lock id {lid}")
        return {"code": 1, "msg": "ok", "data": {"id": lid, "url": f"http://{HOST}:{args.storage_port}/temp/{lid}/{urllib.parse.quote(name)}", "preSignUrl": url}}
    if path == "/v2/cloud_storage/unlockStorageSpace":
        pl, why = strict_json(call, headers, body, ["id", "is_delete_cos"])
        if why: return reject(call, why)
        lid = val(pl, "id")
        if lid not in LOCKS: return reject(call, f"unknown lock id {lid}")
        if val(pl, "is_delete_cos") != 1: return reject(call, "is_delete_cos must be 1 (native client, after a failed PUT)")
        if LOCKS[lid]["state"] != "put-failed": return reject(call, f"unlock of lock {lid} in state {LOCKS[lid]['state']} (native client only unlocks after a failed PUT)")
        LOCKS[lid]["state"] = "unlocked"
        plog(f"OK unlockStorageSpace id={lid} is_delete_cos=1 (after the failed PUT)")
        return {"code": 1, "msg": "ok", "data": None}
    if path == "/v2/profile/newUploadFile":
        pl, why = strict_json(call, headers, body, ["user_lock_space_id", "official_file_id", "official_file_type", "folder_id", "origin_file_md5", "official_file_key"])
        if why: return reject(call, why)
        lid = val(pl, "user_lock_space_id")
        if lid not in LOCKS or LOCKS[lid]["state"] != "uploaded": return reject(call, f"lock {lid} has no completed upload")
        if [val(pl, k) for k in ("official_file_id", "official_file_type", "folder_id")] != [0, 0, 0] or val(pl, "official_file_key") != "":
            return reject(call, "official_file_id/type, folder_id must be 0 and official_file_key empty for a slicer job")
        md5v = val(pl, "origin_file_md5")
        if not isinstance(md5v, str) or len(md5v) != 32 or md5v != md5v.upper() or any(c not in "0123456789ABCDEF" for c in md5v):
            return reject(call, f"origin_file_md5 {md5v!r} is not 32 upper-case hex characters")
        if md5v != LOCKS[lid]["md5"].upper(): return reject(call, f"origin_file_md5 {md5v} differs from the uploaded bytes ({LOCKS[lid]['md5'].upper()})")
        LOCKS[lid]["state"] = "registered"
        NEXT["file"] += 1; fid = NEXT["file"]
        FILES[fid] = {"lock": lid, "queries": 0, "times": [], "uploaded_at": LOCKS[lid].get("uploaded_at", time.time())}
        plog(f"OK newUploadFile lock={lid} md5={md5v} -> file id {fid}")
        return {"code": 1, "msg": "ok", "data": {"id": fid}}
    if path == "/work/index/getUploadStatus":
        fp, why = form_pairs(call, headers, body)
        if why: return reject(call, why)
        if [k for k, _ in fp] != ["id"]: return reject(call, f"form keys {[k for k, _ in fp]}, want ['id']")
        fid = int(fp[0][1]) if fp[0][1].isdigit() else -1
        if fid not in FILES: return reject(call, f"unknown file id {fp[0][1]!r}")
        f = FILES[fid]; f["queries"] += 1; now = time.time(); f["times"].append(now)
        gap = now - (f["times"][-2] if len(f["times"]) > 1 else f["uploaded_at"])
        ready = PRINT_MODE["parse"] == "ready" and f["queries"] >= 2
        plog(f"OK getUploadStatus id={fid} query #{f['queries']} ({gap:.2f} s after the {'previous query' if len(f['times']) > 1 else 'upload'}) -> status {1 if ready else 0}")
        return {"code": 1, "msg": "ok", "data": {"id": fid, "status": 1 if ready else 0, "gcode_id": 81000 + fid if ready else 0}}
    if path == "/work/operation/sendOrder":
        fp, why = form_pairs(call, headers, body)
        if why: return reject(call, why)
        ks = [k for k, _ in fp]
        base = ["data", "is_delete_file", "order_id", "printer_id", "project_id"]
        if ks not in (base, base + ["ams_info"]): return reject(call, f"form keys {ks}, want {base} [+ ams_info last]")
        f = dict(fp)
        if f["order_id"] != "1" or f["is_delete_file"] != "0" or f["project_id"] != "0":
            return reject(call, f"order_id={f['order_id']} is_delete_file={f['is_delete_file']} project_id={f['project_id']}, want 1/0/0")
        try: d = parse_pairs(f["data"])
        except Exception as e: return reject(call, f"data is not JSON: {e}")
        if pairs_dump(d) != f["data"]: return reject(call, "data is not compact JSON")
        if keys(d) != ["file_id", "filetype", "project_type", "template_id", "matrix", "task_settings", "evoke_from"]: return reject(call, f"data keys {keys(d)}")
        ts = val(d, "task_settings")
        want_ts = ["ai_detect", "camera_timelapse", "auto_leveling", "vibration_compensation", "flow_calibration", "camera_timelapse", "dry_mode", "drying_settings"]
        if not isinstance(ts, PairList) or keys(ts) != want_ts: return reject(call, f"task_settings keys {keys(ts) if isinstance(ts, PairList) else ts}, want {want_ts}")
        if keys(val(ts, "drying_settings")) != ["duration", "target_temp"]: return reject(call, "drying_settings keys")
        tsv = [v for _, v in ts]
        if tsv[1] != tsv[5]: return reject(call, "the two camera_timelapse values differ")
        if any(v not in (0, 1) for v in tsv[:6]): return reject(call, "task_settings flags must be 0 or 1")
        if [val(d, "filetype"), val(d, "project_type"), val(d, "template_id"), val(d, "matrix"), val(d, "evoke_from")] != [0, 1, 5, "1,1", 0]:
            return reject(call, "filetype/project_type/template_id/matrix/evoke_from must be 0/1/5/'1,1'/0")
        fid = val(d, "file_id")
        if fid not in FILES: return reject(call, f"unknown file_id {fid}")
        pr = cloud_printer(f["printer_id"])
        if not pr: return reject(call, f"unknown printer_id {f['printer_id']}")
        ams = None
        if "ams_info" in f:
            try: a = parse_pairs(f["ams_info"])
            except Exception as e: return reject(call, f"ams_info is not JSON: {e}")
            if pairs_dump(a) != f["ams_info"] or keys(a) != ["use_ams", "ams_box_mapping"] or val(a, "use_ams") is not True:
                return reject(call, f"ams_info must be compact {{use_ams:true, ams_box_mapping:[...]}}: {f['ams_info'][:200]}")
            for it in val(a, "ams_box_mapping"):
                if keys(it) != ["paint_index", "ams_index", "paint_color", "ams_color", "material_type"]: return reject(call, f"ams_box_mapping item keys {keys(it)}")
                for k in ("paint_color", "ams_color"):
                    c = val(it, k)
                    if not (isinstance(c, list) and len(c) == 3 and all(isinstance(x, int) and 0 <= x <= 255 for x in c)): return reject(call, f"{k} {c} is not [R,G,B]")
                if val(it, "ams_index") < 0: return reject(call, "ams_index -1 (unmapped filament)")
            ams = [{k: v for k, v in it} for it in val(a, "ams_box_mapping")]
        if PRINT_MODE["order"] == "refuse":
            plog(f"REFUSED (mode order=refuse) sendOrder printer={f['printer_id']} file={fid}")
            return {"code": 10900, "msg": "Mock: the printer did not accept the task", "data": None}
        if pr["device_status"] != 1 or pr["is_printing"] == 2:
            plog(f"REFUSED sendOrder printer={f['printer_id']} is offline/busy")
            return {"code": 10901, "msg": "Mock: printer is offline or busy", "data": None}
        NEXT["task"] += 1; tid = NEXT["task"]
        lk = LOCKS[FILES[fid]["lock"]]
        plog(f"OK sendOrder printer={f['printer_id']} file_id={fid} task_settings={dict((k, v) for k, v in ts if k != 'drying_settings')} drying={dict(val(ts, 'drying_settings'))} "
             f"ams_info={json.dumps(ams) if ams is not None else 'absent'} -> task {tid}")
        plog(f"  raw body: {body}")
        start_cloud_job(pr, tid, lk["name"])
        return {"code": 1, "msg": "ok", "data": {"msgid": os.urandom(8).hex(), "task_id": tid}}
    return reject(call, "unhandled")

class StorageH(BaseHTTPRequestHandler):
    """The presigned upload target (S3-like): one PUT of the raw bytes."""
    def log_message(self, *a): pass
    def send(self, code, body=b"", etag=None):
        self.send_response(code)
        if etag: self.send_header("ETag", f'"{etag}"')
        self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
    def do_PUT(self):
        u = urllib.parse.urlsplit(self.path)
        parts = u.path.split("/")
        lid = int(parts[2]) if len(parts) > 2 and parts[2].isdigit() else -1
        n = int(self.headers.get("Content-Length") or -1)
        data = self.rfile.read(n) if n > 0 else b""
        hdrs = ", ".join(f"{k}: {v}" for k, v in self.headers.items())
        if lid not in LOCKS: plog(f"REJECT PUT: unknown upload {u.path}"); return self.send(404)
        L = LOCKS[lid]
        why = check_headers("PUT", self.headers, PUT_HEADERS)
        if not why and u.query != L["query"]: why = "query string of the presigned URL was changed"
        if not why and self.headers.get("Transfer-Encoding"): why = "chunked upload (must be one request with Content-Length)"
        if not why and n != L["size"]: why = f"Content-Length {n} differs from the locked size {L['size']}"
        if why:
            plog(f"REJECT PUT lock={lid}: {why}; headers: {hdrs}"); L["state"] = "put-failed"; return self.send(400, b"<Error>mock</Error>")
        if PRINT_MODE["put"] == "fail":
            plog(f"FAIL PUT lock={lid} (mode put=fail) -> HTTP 403; headers: {hdrs}"); L["state"] = "put-failed"; return self.send(403, b"<Error><Code>AccessDenied</Code></Error>")
        L["md5"] = hashlib.md5(data).hexdigest(); L["state"] = "uploaded"; L["uploaded_at"] = time.time()
        L["bytes_head"] = data[:200]
        plog(f"OK PUT lock={lid} {n} bytes md5={L['md5']} headers: {hdrs}")
        self.send(200, b"", etag=L["md5"])
    def do_POST(self): plog(f"REJECT upload with POST {self.path}"); self.send(405)

def start_cloud_job(pr, tid, fname):
    """The printer starts the task: cloud list/home show it busy and its print/report messages follow."""
    pr["is_printing"] = 2
    key = f"/v5/printer/home?printer_id={pr['id']}"
    if key in CLOUD and CLOUD[key].get("data", {}).get("printer"):
        h = CLOUD[key]["data"]["printer"]; h["is_printing"] = 2
        h["current_project"] = {"id": tid, "task_id": tid, "name": fname, "progress": 0, "print_status": 1, "pause": 0, "curr_layer": 0, "total_layers": 120, "remain_time": 30, "print_time": 0}
    async def run():
        base = f"anycubic/anycubicCloud/v1/printer/public/{pr['model_id']}/{pr['key']}/print/report"
        seq = [("downloading", 0), ("checking", 0), ("preheating", 0)] + [("printing", p) for p in range(2, 101, 7)]
        for state, prog in seq:
            await asyncio.sleep(2)
            msg = {"type": "print", "action": "start", "state": state, "code": 200, "msgid": os.urandom(8).hex(), "timestamp": int(time.time() * 1000),
                   "data": {"taskid": str(tid), "filename": fname, "progress": prog, "curr_layer": prog * 120 // 100, "total_layers": 120, "remain_time": max(0, 30 - prog * 30 // 100), "print_time": prog // 4}}
            CLOUD_BROKER.route(base, json.dumps(msg).encode())
    asyncio.run_coroutine_threadsafe(run(), LOOP)

def add_print_printers():
    """Printers for the send scenario (sliced preset: Anycubic Kobra S1). Shapes as the real cloud (read from the user's
    account by the coordinating agent, 2026-12-17): in /v5/printer/list `features` and `type_function_ids` are null;
    /v5/printer/home has `features` as [{name, value}] and the ACE slots with color_group etc."""
    lst = CLOUD["/v5/printer/list"]["data"]["printers"]
    def slot(i, typ, rgb, status=5):
        return {"index": i, "type": typ, "color": list(rgb), "color_group": [list(rgb) + [255]], "status": status, "consumables_percent": 80,
                "brand_name": "Anycubic", "material_name": typ, "sku": "", "edit_status": 0, "icon_type": 0}
    def rec(pid, key, name, features, has_camera, boxes, model=("Anycubic Kobra S1", 20025), tfi=(22, 48), off_features=()):
        p = {"id": pid, "key": key, "name": name, "model_name": model[0], "model": model[0], "machine_type": "FDM", "type": "FDM", "model_id": model[1],
             "device_status": 1, "is_printing": 1, "protocol_version": "2", "features": None, "type_function_ids": None,
             "img": "", "image": "", "create_time": 1797400000 - 86400, "last_update_time": 1797400000, "material_type": "PLA", "available": 1, "reason": "", "device_message": None}
        feats = [{"name": k, "value": True} for k in features] + [{"name": k, "value": False} for k in off_features]
        h = dict(p, cn_code="", features=feats, type_function_ids=list(tfi), version={"firmware_version": "2.5.0.1", "need_update": 0, "update_status": 0},
                 temperature={"curr_nozzle_temp": 26, "target_nozzle_temp": 0, "curr_hotbed_temp": 25, "target_hotbed_temp": 0},
                 material_shelves={"head_tools_model": 0, "max_box_num": 4, "multi_color_box": boxes, "multi_color_box_version": [],
                                   "external_shelves": {"color": [255, 255, 255], "type": "", "status_type": 0, "current_status": 0}},
                 statistics={"print_count": 3, "print_totaltime": "4h"}, current_project=None)
        if has_camera: h["has_camera"] = 1
        lst.insert(0, p)
        CLOUD[f"/v5/printer/home?printer_id={pid}"] = {"code": 1, "msg": "ok", "data": {"has_printer": 1, "printer": h}}
    def box(model_id, slots, box_id=0): return [{"id": box_id, "model_id": model_id, "status": 1, "temp": 30, "humidity": 35, "auto_feed": 1, "loaded_slot": -1,
                                       "drying_status": {"status": 0, "target_temp": 0, "duration": 0, "remain_time": 0}, "slots": slots}]
    ace = box(40001, [slot(0, "PLA", (20, 20, 20)), slot(1, "PLA", (250, 120, 40)), slot(2, "PETG", (10, 70, 160)), slot(3, "PLA", (235, 235, 235))])
    rec(70011, "ks1-print-ace", "S1 Print · ACE", ["auto_leveling_support", "vibration_compensation_support", "flow_calibration_support", "camera_timelapse_support", "drying_first_support", "extfilbox_multicolor_model_suport"], 1, ace)
    rec(70012, "ks1-print-noace", "S1 Print · no ACE", ["auto_leveling_support", "flow_calibration_support", "camera_timelapse_support"], 0, [])
    rec(70013, "ks1-print-3mf", "S1 Print · gcode.3mf", ["auto_leveling_support", "gcode_3mf_support"], 0, [])
    # Copy of the user's Kobra X record (ids, key and name replaced; slot colours invented, the record's were not passed on).
    kx_true = ["file_rename_support", "flow_calibration_support", "gcode_3mf_support", "material_remove_support", "one_click_update_support", "fod_support",
               "pre_cancel_support", "shengwang_rdt_support", "delete_batch_support", "vibration_compensation_support", "auto_leveling_support",
               "custom_colors_support", "keep_print_head_temp_support", "preheating_support", "screen_sleep_support", "shengwang_rtc_support",
               "calibration_support", "camera_timelapse_support", "factory_reset_support"]
    # The real record reports this box with id -1 (and loaded_slot -1): ams_index must come from the box's position.
    kx_box = box(40002, [slot(0, "PETG", (30, 30, 30), 5), slot(1, "PETG", (200, 40, 40), 5), slot(2, "PLA", (240, 240, 240), 4), slot(3, "PETG", (40, 90, 200), 4)], box_id=-1)
    rec(70014, "kx-print-copy", "Kobra X (record copy)", kx_true, 0, kx_box, model=("Anycubic Kobra X", 20030),
        tfi=(2, 13, 22, 37, 38, 39, 44, 45, 46, 48, 67, 2006), off_features=["drying_first_support"])
add_print_printers()

CLOUD_BROKER = Broker()

def cloud_auth(cid, user, pw):
    try:
        raw = base64.b64decode(pw)
        tok = subprocess.run(["openssl", "pkeyutl", "-decrypt", "-inkey", os.path.join(VENDOR_DIR, "mock_ca.key")], input=raw, capture_output=True, check=True).stdout.decode()
    except Exception as e:
        log("cloud-broker.log", f"AUTH password not decryptable: {e!r}"); return False
    want_cid = "pcf_" + md5(tok)
    want_user = f"user|pcf|{CLOUD_USER['user_email']}|" + md5(cid + pw + cid)
    ok = tok == CLOUD_TOKEN and cid == want_cid and user == want_user
    log("cloud-broker.log", f"AUTH token_ok={tok == CLOUD_TOKEN} clientid_ok={cid == want_cid} username_ok={user == want_user}")
    return ok

def cloud_on_publish(topic, payload):
    log("cloud-broker.log", f"PUBLISH from client {topic} {payload[:300]}")

async def cloud_simulate():
    """Reports for the first mock cloud printer (key ks1-demo-key-01, model 20025), as the cloud would relay them."""
    prog = 47
    while True:
        await asyncio.sleep(3)
        prog = prog + 2 if prog < 98 else 10
        base = "anycubic/anycubicCloud/v1/printer/public/20025/ks1-demo-key-01"
        for t, action, state, data in (
            ("print", "query", "printing", {"taskid": "880001", "filename": "3DBenchy_PLA_0.2mm.gcode", "progress": prog, "curr_layer": prog * 240 // 100,
                                            "total_layers": 240, "remain_time": (100 - prog), "print_time": 41 + prog, "print_status": 1, "pause": 0}),
            ("tempature", "auto", "done", {"curr_nozzle_temp": 219 + prog % 3, "target_nozzle_temp": 220, "curr_hotbed_temp": 60, "target_hotbed_temp": 60})):
            msg = {"type": t, "action": action, "state": state, "code": 200, "msgid": os.urandom(8).hex(), "timestamp": int(time.time() * 1000), "data": data}
            CLOUD_BROKER.route(f"{base}/{t}/report", json.dumps(msg).encode())

async def cloud_main():
    srv = ThreadingHTTPServer((HOST, args.cloud_port), CloudH)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    st = ThreadingHTTPServer((HOST, args.storage_port), StorageH)
    threading.Thread(target=st.serve_forever, daemon=True).start()
    log("print.log", f"mock storage (presigned PUT) on {HOST}:{args.storage_port}; print modes {json.dumps(PRINT_MODE)}")
    ctx = ssl.create_default_context(ssl.Purpose.CLIENT_AUTH, cafile=os.path.join(VENDOR_DIR, "mqtt_ca.crt"))
    ctx.load_cert_chain(os.path.join(CERTS, "server.crt"), os.path.join(CERTS, "server.key"))
    ctx.verify_mode = ssl.CERT_REQUIRED
    ctx.verify_flags &= ~getattr(ssl, "VERIFY_X509_STRICT", 0)
    msrv = await asyncio.start_server(make_mqtt_handler(CLOUD_BROKER, cloud_auth, cloud_on_publish, "cloud-broker.log"), HOST, args.cloud_mqtt_port, ssl=ctx)
    log("cloud-broker.log", f"cloud broker listening on {HOST}:{args.cloud_mqtt_port} (TLS, client certificate required)")
    asyncio.get_running_loop().create_task(cloud_simulate())
    async with msrv: await msrv.serve_forever()


# ---------------------------------------------------------------- camera stub (HTTP-FLV, chunked, paced)
class CamH(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def do_GET(self):
        log("camera.log", f"GET {self.path} from {self.client_address} ua={self.headers.get('User-Agent')}")
        if not self.path.startswith("/flv") or not args.camera_flv:
            self.send_response(404); self.send_header("Content-Length", "0"); self.end_headers(); return
        self.send_response(200); self.send_header("Content-Type", "video/x-flv"); self.send_header("Transfer-Encoding", "chunked")
        self.send_header("X-Stub-Header", "must-not-pass"); self.end_headers()
        sent, t0 = 0, time.time()
        try:
            with open(args.camera_flv, "rb") as f:
                while True:
                    b = f.read(16384)
                    if not b: break
                    self.wfile.write(b"%x\r\n" % len(b) + b + b"\r\n"); self.wfile.flush(); sent += len(b)
                    time.sleep(0.12)
            self.wfile.write(b"0\r\n\r\n")
        except (BrokenPipeError, ConnectionResetError):
            pass
        log("camera.log", f"  stream ended after {sent} bytes, {time.time() - t0:.1f} s")

async def main():
    global LOOP
    LOOP = asyncio.get_running_loop()
    srv = ThreadingHTTPServer((HOST, args.http_port), H)
    cam = ThreadingHTTPServer((HOST, args.camera_port), CamH)
    threading.Thread(target=cam.serve_forever, daemon=True).start()
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    await LOOP.create_datagram_endpoint(Ssdp, local_addr=(HOST, args.ssdp_port))
    print(f"mock printer: ssdp udp {HOST}:{args.ssdp_port}, http {HOST}:{args.http_port}, mqtt tls {HOST}:{args.mqtt_port}; logs in {WORK}", flush=True)
    print(f"mock cloud: rest http://{HOST}:{args.cloud_port}{API_PREFIX}, mqtt tls {HOST}:{args.cloud_mqtt_port}, vendor folder {VENDOR_DIR}", flush=True)
    await asyncio.gather(mqtt_main(), cloud_main())

asyncio.run(main())
