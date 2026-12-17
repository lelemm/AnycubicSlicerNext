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
CLOUD_TOKEN = "mock-cloud-token-" + os.urandom(6).hex()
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
        if path == "/work/operation/sendOrder":
            log("cloud.log", f"ORDER {body}")
        resp = None
        pairs = list(q.items()) + ([(k, v) for k, v in bj.items() if not isinstance(v, (dict, list))] if isinstance(bj, dict) else [])
        for k, v in pairs:
            if resp is None: resp = CLOUD.get(f"{path}?{k}={v}")
        if resp is None: resp = CLOUD.get(f"{method} {path}", CLOUD.get(path, {"code": 1, "data": None, "msg": "mock-default"}))
        self.reply(resp)
    def do_GET(self): self.handle_any("GET")
    def do_POST(self): self.handle_any("POST")
    def do_DELETE(self): self.handle_any("DELETE")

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
