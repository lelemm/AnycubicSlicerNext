#!/usr/bin/env python3
"""Writes the mock datasets (all values invented): mock_data.json (signed in: 4 cloud + 3 LAN printers),
mock_data_loggedout.json (not signed in, no LAN printers), mock_data_lanonly.json (not signed in, 3 LAN printers),
mock_data_empty.json (signed in, no printers). Usage: python3 gen_mock.py [port]"""
import copy, json, os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 8770
USER = {"id": 900001, "nickname": "Demo User", "name": "Demo User", "email": "demo@example.invalid", "avatar": ""}
LAN = [
    {"uuid": "lan-uuid-ks1-0001", "deviceId": "lanks1dev0001", "modeId": "20025", "modelName": "Anycubic Kobra S1", "name": "Kobra S1 (LAN)", "ip": "192.168.1.50",
     "broker": "mqtts://192.168.1.50:9883", "username": "mock", "password": "mock", "devicecrt": "", "devicepk": "", "machine_mac": "aa:bb:cc:00:11:22",
     "version": {"firmware_version": "2.4.8.6"}, "status": "busy", "device_status": 1, "is_printing": 1, "create_time": 1795000000},
    {"uuid": "lan-uuid-k3-0002", "deviceId": "lank3dev0002", "modeId": "20024", "modelName": "Anycubic Kobra 3", "name": "Kobra 3 (LAN)", "ip": "192.168.1.51",
     "broker": "mqtts://192.168.1.51:9883", "username": "mock", "password": "mock", "devicecrt": "", "devicepk": "", "machine_mac": "aa:bb:cc:00:11:33",
     "version": {"firmware_version": "2.4.8.6"}, "status": "free", "device_status": 1, "is_printing": 0, "create_time": 1795000000},
    {"uuid": "lan-uuid-k3m-0003", "deviceId": "lank3mdev0003", "modeId": "20026", "modelName": "Anycubic Kobra 3 Max", "name": "Kobra 3 Max (LAN)", "ip": "192.168.1.52",
     "broker": "mqtts://192.168.1.52:9883", "username": "mock", "password": "mock", "devicecrt": "", "devicepk": "",
     "status": "offline", "device_status": 2, "is_printing": 0, "create_time": 1795000000},
]
data = {
    "config": {"language": "en_US", "anycubic_show_sendprinter": "", "machine_list_of_LAN": json.dumps(LAN),
               "Workbench_App_Base_Api": f"http://127.0.0.1:{PORT}/cloud", "pc_device_id": "mock-pc-0001"},
    "api": {
        "GET account/logged": {"code": 0, "data": {"status": 1, "user_info": json.dumps(USER), "access_token": "mock-access", "login_token": "mock-login"}},
        "GET account/headers": {"code": 0, "data": {"status": 1, "host": None, "headers": {"X-Mock": "1"}}},
        "POST account/status_notify": {"code": 0, "data": 0},
        "GET cloud_mqtt/connected": {"code": 0, "data": 0},
        "GET mach_mqtt/connected": {"code": 0, "data": 0},
    },
    "cloud": {},
}
ns = {}
exec(open(os.path.join(HERE, "cloud_data.py")).read(), ns)
ns["patch"](data)
c = data["cloud"]
# extras for this app
c["/portal/index/reason"] = {"code": 1, "msg": "ok", "data": [
    {"reason": 10213, "desc": "Filament runout detected on ACE slot 2. Load filament and resume.", "help_url": "https://wiki.example.invalid/error/10213"},
    {"reason": 10102, "desc": "Nozzle temperature abnormal.", "help_url": ""}]}
for k, v in list(c.items()):
    if k.startswith("/v5/printer/home?printer_id=70001"):
        v["data"]["printer"]["is_queue_task"] = 1
json.dump(data, open(os.path.join(HERE, "mock_data.json"), "w"), indent=1)
lo = copy.deepcopy(data)
lo["api"]["GET account/logged"] = {"code": 0, "data": {"status": 0, "user_info": ""}}
lan_only = copy.deepcopy(lo)
lo["config"]["machine_list_of_LAN"] = "[]"
json.dump(lo, open(os.path.join(HERE, "mock_data_loggedout.json"), "w"), indent=1)
json.dump(lan_only, open(os.path.join(HERE, "mock_data_lanonly.json"), "w"), indent=1)
em = copy.deepcopy(data)
em["config"]["machine_list_of_LAN"] = "[]"
em["cloud"]["/v5/printer/list"] = {"code": 1, "msg": "ok", "data": {"printers": []}}
json.dump(em, open(os.path.join(HERE, "mock_data_empty.json"), "w"), indent=1)
# k2: adds two printing Kobra 2 cloud printers; the cloud refuses every order for the second one.
k2 = copy.deepcopy(data)
kc = k2["cloud"]
k2p = []
for pid, key, name, mid in ((70007, "k2pro-demo-key-07", "Kobra 2 Pro - Garage", 20021), (70008, "k2max-demo-key-08", "Kobra 2 Max - Lab", 20023)):
    pr = ns["printer"](pid, key, name, "Anycubic " + name.split(" - ")[0], mid, 1, 2)
    k2p.append(pr)
    h = ns["home"](pr, True)
    h["current_project"] = dict(h["current_project"], name=f"Bracket_{pid}.gcode", id=880000 + pid - 70000, task_id=880000 + pid - 70000)
    h["material_shelves"] = {"multi_color_box": [], "external_shelves": {"id": -1, "slots": [ns["slot"](0, "PLA", (200, 200, 200))]}}
    kc[f"/v5/printer/home?printer_id={pid}"] = {"code": 1, "msg": "ok", "data": {"has_printer": 1, "printer": h}}
kc["/v5/printer/list"] = {"code": 1, "msg": "ok", "data": {"printers": k2p + kc["/v5/printer/list"]["data"]["printers"]}}
k2["delays"] = {"/work/operation/sendOrder?printer_id=70007": 1.5}  # lets the printer's "stopping" report land before the reply
kc["/work/operation/sendOrder?printer_id=70008"] = {"code": 0, "msg": "mock: order refused", "data": None}
json.dump(k2, open(os.path.join(HERE, "mock_data_k2.json"), "w"), indent=1)
# printjob: the slicer handed over a sliced two-filament plate (send sheet). The page-only mock does not send.
pj = copy.deepcopy(data)
pj["api"]["GET print/job"] = {"code": 0, "data": {"busy": False, "last": {}, "job": {"id": "mockjob1", "task_name": "TwoColour_Cube",
    "printer_model": "Anycubic Kobra 3", "has_3mf": True, "size": 2167240,
    "filaments": [{"index": 0, "color": [26, 26, 26], "type": "PLA"}, {"index": 1, "color": [242, 122, 46], "type": "PETG"}]}}}
json.dump(pj, open(os.path.join(HERE, "mock_data_printjob.json"), "w"), indent=1)
print("written")
