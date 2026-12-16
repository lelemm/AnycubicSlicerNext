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
Logs: <work-dir>/broker.log (every MQTT packet the broker routes, commands highlighted), <work-dir>/http.log.
"""
import argparse, asyncio, base64, hashlib, json, os, ssl, subprocess, sys, threading, time, urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ap = argparse.ArgumentParser()
ap.add_argument("work")
ap.add_argument("--ssdp-port", type=int, default=19000)
ap.add_argument("--http-port", type=int, default=18910)
ap.add_argument("--mqtt-port", type=int, default=8883)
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
                 "project": project(), "temp": temps(), "urls": {}, "print_count": 12, "print_total_minutes": 840, "material_used_value": 1234,
                 "features": {"preheating_support": 1, "calibration_support": 1, "auto_leveling_support": 1, "vibration_compensation_support": 1}})]
    if t == "tempature": return [("tempature", "auto", "done", temps())]
    if t == "fan": return [("fan", "query", "done", {"fan_speed_pct": S["fan"], "aux_fan_speed_pct": S["aux"], "box_fan_level": S["box_fan"]})]
    if t == "light": return [("light", "query", "done", {"lights": [{"type": k, "status": v, "brightness": 100 if v else 0} for k, v in S["lights"].items()]})]
    if t == "peripherie": return [("peripherie", "query", "done", {"camera": 0, "multiColorBox": 1, "udisk": 0})]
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
        ok = user == MQTT_USER and pw == MQTT_PASS
        log("broker.log", f"CONNECT client={cid} from={peer} keepalive={keep} user_ok={ok} client_cert={'CN=' + dict(x[0] for x in cert['subject']).get('commonName', '?') if cert else 'none'}")
        writer.write(pkt(0x20, bytes([0, 0 if ok else 5])))
        if not ok: return
        BROKER.clients[writer] = subs
        while True:
            h, body = await read_packet(reader)
            t = h >> 4
            if t == 8:  # SUBSCRIBE
                pid = body[0:2]; i = 2; granted = []
                while i < len(body):
                    l = int.from_bytes(body[i:i + 2], "big"); f = body[i + 2:i + 2 + l].decode(); i += 2 + l
                    q = body[i]; i += 1; subs.append(f); granted.append(min(q, 1))
                    log("broker.log", f"SUBSCRIBE client={cid} {f}")
                writer.write(pkt(0x90, pid + bytes(granted)))
            elif t == 3:  # PUBLISH
                qos = (h >> 1) & 3
                l = int.from_bytes(body[0:2], "big"); topic = body[2:2 + l].decode(); i = 2 + l
                if qos: writer.write(pkt(0x40, body[i:i + 2])); i += 2
                payload = body[i:]
                BROKER.route(topic, payload)
                handle_command(topic, payload.decode("utf-8", "replace"))
            elif t == 12: writer.write(bytes([0xD0, 0]))
            elif t == 14: log("broker.log", f"DISCONNECT client={cid}"); return
            await writer.drain()
    except (asyncio.IncompleteReadError, ConnectionError, ssl.SSLError):
        pass
    finally:
        BROKER.clients.pop(writer, None)
        log("broker.log", f"CLOSED client={cid}")
        try: writer.close()
        except Exception: pass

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
    srv = await asyncio.start_server(mqtt_client, HOST, args.mqtt_port, ssl=ctx)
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

async def main():
    global LOOP
    LOOP = asyncio.get_running_loop()
    srv = ThreadingHTTPServer((HOST, args.http_port), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    await LOOP.create_datagram_endpoint(Ssdp, local_addr=(HOST, args.ssdp_port))
    print(f"mock printer: ssdp udp {HOST}:{args.ssdp_port}, http {HOST}:{args.http_port}, mqtt tls {HOST}:{args.mqtt_port}; logs in {WORK}", flush=True)
    await mqtt_main()

asyncio.run(main())
