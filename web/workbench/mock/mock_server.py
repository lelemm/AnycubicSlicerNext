#!/usr/bin/env python3
"""Mock of the native host + cloud for developing the Workbench without the slicer or a printer.

Usage: python3 mock_server.py <static-dir> <port> [data.json]
  - static files from <static-dir> (the built app, resources/web/workbench)
  - /api/v1/<module>/<resource>   host bridge; answers from data["api"], config from data["config"]
                                   (config_write is kept in memory, so added/renamed LAN printers persist until restart)
  - /cloud/<path>                 cloud REST; answers from data["cloud"] ("<path>?<k>=<v>" keys match a param)
  - /lan/ssdp, /lan/info, /lan/ctrl   fake printer pairing endpoints (AES-CBC via the openssl CLI)
Every API call is appended to mock/api.log (one line each) so sent commands can be checked.
All data is invented."""
import hashlib, json, os, subprocess, sys, threading, urllib.parse
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
SERVE_DIR = os.path.abspath(sys.argv[1])
PORT = int(sys.argv[2])
DATA = sys.argv[3] if len(sys.argv) > 3 else os.path.join(HERE, "mock_data.json")
LOG = os.path.join(HERE, "api.log")
MODULES = {"app", "account", "downloader", "mach_mqtt", "cloud_mqtt", "ssdp", "print", "camera"}
# Cloud camera (module camera): what cloud_open answers, switched with /mock/camera?open=consent|order|ok
CAMERA = {"open": "consent"}
SDK_INFO = {"state": "missing", "version": "4.4.33.3", "size": 33717514, "host": "download.agora.io", "percent": 0}
CONFIG_OVERRIDES = {}
LOCK = threading.Lock()
PAIR_TOKEN = "0123456789abcdefFEDCBA9876543210"  # fake: first 16 sign, last 16 = AES key

CURRENT = {"name": None}
def load():
    path = os.path.join(HERE, f"mock_data_{CURRENT['name']}.json") if CURRENT["name"] else DATA
    with open(path, encoding="utf-8") as f:
        return json.load(f)

def log(line):
    with LOCK, open(LOG, "a", encoding="utf-8") as f:
        f.write(line + "\n")

def aes_encrypt(plain: bytes, key: str, iv: str) -> str:
    out = subprocess.run(["openssl", "enc", "-aes-128-cbc", "-K", key.encode().hex(), "-iv", iv.encode().hex(), "-base64", "-A"],
                         input=plain, capture_output=True, check=True).stdout
    return out.decode().strip()

class H(SimpleHTTPRequestHandler):
    def __init__(self, *a, **k):
        super().__init__(*a, directory=SERVE_DIR, **k)
    def log_message(self, *a):
        pass
    def reply(self, obj, code=200):
        out = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Content-Length", str(len(out)))
        self.end_headers()
        self.wfile.write(out)
    def body(self):
        n = int(self.headers.get("Content-Length") or 0)
        return self.rfile.read(n).decode("utf-8", "replace") if n else ""
    def api(self, method):
        u = urllib.parse.urlsplit(self.path)
        parts = [p for p in u.path.split("/") if p]
        q = dict(urllib.parse.parse_qsl(u.query))
        if len(parts) >= 4 and parts[0] == "api" and parts[1] == "v1" and parts[2] in MODULES:
            module, resource = parts[2], "/".join(parts[3:])
            body = self.body()
            data = load()
            key = f"{method} {module}/{resource}"
            if resource == "config_read":
                k = q.get("key", "")
                v = CONFIG_OVERRIDES.get(k, data.get("config", {}).get(k, ""))
                resp = {"code": 0, "data": v}
                key += f"?key={k}"
            elif resource == "config_write":
                try:
                    b = json.loads(body or "{}"); CONFIG_OVERRIDES[b.get("key")] = b.get("value", "")
                except Exception:
                    pass
                resp = {"code": 0, "data": 0}
            elif module == "camera":
                if resource == "cloud_open":
                    resp = {"consent": {"code": -1, "data": {"reason": "sdk-missing", "sdk": SDK_INFO}},
                            "order": {"code": -1, "data": {"reason": "order", "msg": "The printer is offline."}},
                            "ok": {"code": 0, "data": {"stream": "lan/flv", "id": "mock1"}}}[CAMERA["open"]]
                elif resource == "cloud_state":
                    resp = {"code": 0, "data": {"helper": True, "sdk": dict(SDK_INFO, state="downloading", percent=42)}}
                elif resource == "cloud_status":
                    resp = {"code": 0, "data": {"state": "starting", "reason": ""}}
                else:
                    resp = {"code": 0, "data": 0}
            else:
                resp = data.get("api", {}).get(key, data.get("api", {}).get(f"{module}/{resource}", {"code": 0, "data": 0}))
            log(f"HOST {key} q={json.dumps(q)} body={body[:600]}")
            return self.reply(resp) or True
        if parts and parts[0] == "cloud":
            path = "/" + "/".join(parts[1:])
            body = self.body()
            cl = load().get("cloud", {})
            try:
                bj = json.loads(body) if body else {}
            except Exception:
                bj = {}
            resp = None
            pairs = list(q.items()) + ([(k, v) for k, v in bj.items() if not isinstance(v, (dict, list))] if isinstance(bj, dict) else [])
            for k, v in pairs:
                if resp is None:
                    resp = cl.get(f"{path}?{k}={v}")
            if resp is None:
                resp = cl.get(f"{method} {path}", cl.get(path, {"code": 1, "data": None, "msg": "mock-default"}))
            # optional reply delay, e.g. "delays": {"/work/operation/sendOrder?printer_id=70007": 1.5}
            for k, v in pairs:
                d = load().get("delays", {}).get(f"{path}?{k}={v}")
                if d:
                    import time; time.sleep(float(d)); break
            log(f"CLOUD {method} {path} q={json.dumps(q)} body={body[:600]}")
            return self.reply(resp) or True
        if parts[:2] == ["mock", "camera"]:
            CAMERA["open"] = q.get("open", "consent")
            return self.reply(CAMERA) or True
        if parts[:2] == ["mock", "use"]:
            # switch dataset at runtime: /mock/use?name=loggedout  (empty name = default); also clears config writes
            CURRENT["name"] = q.get("name") or None
            CONFIG_OVERRIDES.clear()
            return self.reply({"ok": True, "name": CURRENT["name"]}) or True
        if parts and parts[0] == "lan":
            body = self.body()
            log(f"LANPAIR {method} {u.path} q={json.dumps(q)}")
            if parts[1:2] == ["ssdp"] or parts[1:2] == ["info"]:
                return self.reply({"ctrlInfoUrl": f"http://127.0.0.1:{PORT}/lan/ctrl", "token": PAIR_TOKEN, "usn": "uuid:fdm:aa-bb-cc-00-11-99",
                                   "deviceName": "Kobra 3 (new)", "modelName": "Anycubic Kobra 3"}) or True
            if parts[1:2] == ["flv"]:
                import time; time.sleep(25)  # a camera that never sends a frame (keeps the player "connecting")
                return self.reply({}) or True
            if parts[1:2] == ["ctrl"]:
                ts, nonce, sign = q.get("ts", ""), q.get("nonce", ""), q.get("sign", "")
                want = hashlib.md5((hashlib.md5(PAIR_TOKEN[:16].encode()).hexdigest() + ts + nonce).encode()).hexdigest()
                if sign != want:
                    return self.reply({"code": 401, "msg": "bad sign"}) or True
                rec = {"broker": "mqtts://192.168.1.60:9883", "username": "mock", "password": "mock", "devicecrt": "", "devicepk": "",
                       "modeId": "20024", "deviceId": "lank3newdev", "modelName": "Anycubic Kobra 3", "ip": "192.168.1.60",
                       "version": {"firmware_version": "2.4.9.0"}}
                iv = "abcdefghijklmnop"
                return self.reply({"code": 200, "data": {"token": iv, "info": aes_encrypt(json.dumps(rec).encode(), PAIR_TOKEN[16:32], iv)}}) or True
        return False
    def do_OPTIONS(self):
        self.send_response(204)
        for h, v in (("Access-Control-Allow-Origin", "*"), ("Access-Control-Allow-Headers", "*"), ("Access-Control-Allow-Methods", "*")):
            self.send_header(h, v)
        self.end_headers()
    def do_GET(self):
        if not self.api("GET"):
            super().do_GET()
    def do_POST(self):
        if not self.api("POST"):
            self.send_error(404)
    def do_PUT(self):
        if not self.api("PUT"):
            self.send_error(404)
    def do_DELETE(self):
        if not self.api("DELETE"):
            self.send_error(404)

if __name__ == "__main__":
    ThreadingHTTPServer(("127.0.0.1", PORT), H).serve_forever()
