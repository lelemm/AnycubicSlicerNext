# Fake cloud REST data (exec'd by gen_mock.py). All values invented.
import json, time
NOW = 1797400000
FEATURES = {k: 1 for k in ['auto_leveling_support','vibration_compensation_support','flow_calibration_support','drying_first_support','camera_timelapse_support','camera_support','gcode_3mf_support','delete_batch_support','fod_support','preheating_support','pre_cancel_support','keep_print_head_temp_support','screen_sleep_support','custom_colors_support','one_click_update_support','calibration_support','factory_reset_support','material_remove_support']}
def slot(i, typ, rgb, status=5):
    return {"index": i, "status": status, "sku": "", "type": typ, "color": list(rgb), "edit_status": 0, "source": 2, "name": typ}
ACE = {"id": 0, "model_id": 40001, "status": 1, "temp": 38, "humidity": 31, "auto_feed": 1, "loaded_slot": 1,
       "drying_status": {"status": 0, "target_temp": 0, "duration": 0, "remain_time": 0},
       "slots": [slot(0, "PLA", (33, 39, 33)), slot(1, "PLA", (255, 127, 50)), slot(2, "PETG", (0, 53, 148)), slot(3, "PLA", (239, 240, 241))]}
def printer(pid, key, name, model, model_id, online=1, printing=1, img="", **kw):
    d = {"id": pid, "key": key, "name": name, "model_name": model, "model": model, "machine_type": "FDM", "type": "FDM", "model_id": model_id,
         "device_status": online, "is_printing": printing, "img": img, "image": img, "create_time": NOW - 86400 * 60, "last_update_time": NOW,
         "material_type": "PLA", "available": 1, "type_function_ids": [22, 48, 67], "reason": "", "device_message": None}
    d.update(kw); return d
PRINTERS = [
    printer(70001, "ks1-demo-key-01", "Kobra S1 - Workshop", "Anycubic Kobra S1", 20025, 1, 2),
    printer(70002, "k3-demo-key-02", "Kobra 3 Combo", "Anycubic Kobra 3", 20024, 1, 1),
    printer(70003, "k3m-demo-key-03", "Kobra 3 Max", "Anycubic Kobra 3 Max", 20026, 2, 1),
    printer(70004, "ks1-demo-key-04", "Kobra S1 - Office", "Anycubic Kobra S1", 20025, 1, 2),
]
def home(p, printing):
    h = dict(p)
    h.update({
        "cn_code": "", "features": FEATURES, "has_camera": 1,
        "fan_speed_pct": 100 if printing else 0, "aux_fan_speed_pct": 60 if printing else 0, "box_fan_level": 40 if printing else 0,
        "version": {"firmware_version": "2.4.8.6", "need_update": 0, "update_status": 0},
        "temperature": {"curr_nozzle_temp": 220 if printing else 26, "target_nozzle_temp": 220 if printing else 0,
                        "curr_hotbed_temp": 60 if printing else 25, "target_hotbed_temp": 60 if printing else 0},
        "material_shelves": {"head_tools_model": 0, "max_box_num": 4, "multi_color_box": [ACE],
                             "multi_color_box_version": [{"box_id": 0, "firmware_version": "1.3.2", "need_update": 0}],
                             "external_shelves": {"id": -1, "slots": [slot(0, "PLA", (0, 150, 57))]}},
        "statistics": {"print_count": 128, "print_totaltime": "312h"},
        "current_project": ({"id": 880001, "task_id": 880001, "name": "3DBenchy_PLA_0.2mm.gcode", "progress": 47, "print_status": 1,
                             "pause": 0, "curr_layer": 112, "total_layers": 240, "remain_time": 46, "print_time": 41,
                             "estimate": 87 * 60, "estimate_supplies_usage": 14.6, "print_speed_mode": 2, "img": "",
                             "settings": {"fan_speed_pct": 100, "aux_fan_speed_pct": 60, "box_fan_level": 40, "print_speed_mode": 2},
                             "print_speed_model_des": [{"print_speed_mode": 1, "title": "Silent"}, {"print_speed_mode": 2, "title": "Standard"}, {"print_speed_mode": 3, "title": "Sport"}],
                             "fan_speed_pct": 100, "aux_fan_speed_pct": 60, "box_fan_level": 40,
                             "create_time": NOW - 41 * 60, "start_time": NOW - 41 * 60} if printing else None),
    })
    return h
def patch(data):
    c = data["cloud"]
    LIGHTS = {"lights": [{"type": 1, "status": 1, "brightness": 100}, {"type": 2, "status": 0, "brightness": 0}, {"type": 3, "status": 1, "brightness": 100}]}
    c["/work/operation/sendOrder?order_id=1232"] = {"code": 1, "msg": "ok", "data": LIGHTS}
    c["/v5/printer/list"] = {"code": 1, "msg": "ok", "data": {"printers": PRINTERS}}
    paused = home(PRINTERS[3], True)
    paused["current_project"] = dict(paused["current_project"], name="Planter_PETG_0.24mm.gcode", progress=12, pause=1, print_status=1, curr_layer=31, total_layers=410, remain_time=212, id=880002, task_id=880002)
    patch2(data)
    patch3(data)
    patch_farm_common(c)
    patch_space(c)
    c["/work/printer/getPrinters"] = {"code": 1, "msg": "ok", "data": PRINTERS}
    c["/v3/printer/getList"] = {"code": 1, "msg": "ok", "data": PRINTERS}
    c["/v5/printer/properties/query"] = {"code": 1, "msg": "ok", "data": {
        "assistant_settings": {"value": [{"option": 0, "status": 1}, {"option": 2, "status": 1}, {"option": 3, "status": 1}, {"option": 4, "status": 0}, {"option": 5, "status": 1}]},
        "hotbed_settings": {"value": {"material": 1}},
        "hardware_settings": {"value": [{"diameter": 0.4, "material": 1, "type": 1}]},
        "option_settings": {"value": {"screen_off_time": 5, "standby_time": 30}},
        "head_channel_count": {"value": 0}, "camera": {"value": 1}, "multi_color_box": {"value": 1}}}
    k3 = home(PRINTERS[1], False)
    k3["version"] = {"firmware_version": "2.4.8.6", "need_update": 1, "update_status": 0, "target_version": "2.5.0.2", "update_desc": "1. Improved ACE Pro auto-refill.\n2. Faster bed leveling.\n3. Bug fixes.", "time_cost": 6}
    k3["material_shelves"] = dict(k3["material_shelves"], multi_color_box_version=[{"box_id": 0, "firmware_version": "1.3.2", "need_update": 1, "target_version": "1.3.5", "update_desc": "Drying accuracy improvements."}])
    for p in PRINTERS:
        c[f"/v5/printer/home?printer_id={p['id']}"] = {"code": 1, "msg": "ok", "data": {"has_printer": 1, "printer": paused if p["id"] == 70004 else k3 if p["id"] == 70002 else home(p, p["is_printing"] == 2 and p["device_status"] == 1)}}

def patch2(data):
    c = data["cloud"]
    info = {"id": 880001, "task_id": 880001, "printer_id": 70001, "printer_name": "Kobra S1 - Workshop", "gcode_name": "3DBenchy_PLA_0.2mm.gcode", "name": "3DBenchy_PLA_0.2mm.gcode",
            "progress": 47, "print_status": 1, "estimated_time_s": 87 * 60, "estimate": 87 * 60, "model_dimensions": {"length": 60.0, "width": 31.0, "height": 48.0},
            "material_used": 14.6, "estimate_supplies_usage": 14.6, "total_layers": 240,
            "slice_param": {"layer_height": 0.2, "sparse_infill_density": "15%", "enable_support": 0, "brim_type": "auto_brim", "hot_plate_temp": 60, "nozzle_temperature": 220,
                            "fan_speed": 100, "retraction_length": 0.8, "wall_loops": 2, "outer_wall_line_width": 0.42, "outer_wall_speed": 200, "travel_speed": 500},
            "slice_result": {"size_x": 60.0, "size_y": 31.0, "size_z": 48.0, "print_time": 87 * 60, "supplies_usage": 14.6}}
    c["/v5/project/info"] = {"code": 1, "msg": "ok", "data": info}
    c["/v5/project/printHistory/detail"] = {"code": 1, "msg": "ok", "data": info}

import base64
SVG = """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 256 256"><rect x="0" y="0" width="256" height="256" fill="#2b2e30"/>
<g id="Benchy_1" opacity="1"><path d="M40 60 h60 l10 20 v30 h-80 v-30 z" fill="#c9cdd0" stroke="#8a8f93" stroke-width="2"/></g>
<g id="Benchy_2" opacity="1"><path d="M140 60 h60 l10 20 v30 h-80 v-30 z" fill="#c9cdd0" stroke="#8a8f93" stroke-width="2"/></g>
<g id="Cube_20mm" opacity="1"><rect x="45" y="150" width="60" height="60" fill="#c9cdd0" stroke="#8a8f93" stroke-width="2"/></g>
<g id="Cylinder" opacity="1"><circle cx="175" cy="180" r="32" fill="#c9cdd0" stroke="#8a8f93" stroke-width="2"/></g></svg>"""
def patch3(data):
    data["cloud"]["/v3/printer/getPrinterFileDetails"] = {"code": 1, "msg": "ok", "data": {"file_support_skip": 1, "firmware_support_skip": 1, "error_message": "",
        "objects_skip_parts": ["Benchy_1", "Benchy_2", "Cube_20mm", "Cylinder"], "svg_image": base64.b64encode(SVG.encode()).decode(), "png_image": "", "thumbnail": ""}}

def patch_farm_common(c):
    def dev(pid, key, name, model, mt, st, proj=None, label=(0, "")):
        d = {"id": pid, "key": key, "name": name, "model": model, "model_name": model, "machine_type": mt, "printer_status": st, "device_status": 2 if st == 4 else 1,
             "label_id": label[0], "label_name": label[1], "machine_code": "CN" + str(pid), "is_clean_plate": 0, "img": "",
             "multi_color_box": [ACE] if mt in (20025, 20024) else [], "project": proj or {}}
        return d
    pr = lambda tid, name, prog, cl, tl, rem, ps=1: {"id": tid, "task_id": tid, "taskid": tid, "name": name, "progress": prog, "curr_layer": cl, "total_layers": tl, "remain_time": rem, "print_status": ps}
    devs = [dev(70001, "ks1-demo-key-01", "Kobra S1 - Workshop", "Anycubic Kobra S1", 20025, 1, pr(880001, "3DBenchy_PLA_0.2mm.gcode", 47, 112, 240, 46), (11, "Workshop")),
            dev(70004, "ks1-demo-key-04", "Kobra S1 - Office", "Anycubic Kobra S1", 20025, 2, pr(880002, "Planter_PETG_0.24mm.gcode", 12, 31, 410, 212), (12, "Office")),
            dev(70002, "k3-demo-key-02", "Kobra 3 Combo", "Anycubic Kobra 3", 20024, 3, None, (11, "Workshop")),
            dev(70005, "k3-demo-key-05", "Kobra 3 #2", "Anycubic Kobra 3", 20024, 0, None, (11, "Workshop")),
            dev(70006, "k3m-demo-key-06", "Kobra 3 Max - Big", "Anycubic Kobra 3 Max", 20026, 1, pr(880003, "Helmet_PLA_0.28mm.gcode", 81, 702, 870, 95)),
            dev(70003, "k3m-demo-key-03", "Kobra 3 Max", "Anycubic Kobra 3 Max", 20026, 4)]
    page = lambda n: {"total": n, "count": n, "page": 1, "limit": 20}
    c["/farm/device/list"] = {"code": 1, "msg": "ok", "data": devs, "pageData": page(len(devs))}
    c["/farm/label/label"] = {"code": 1, "msg": "ok", "data": [{"id": 11, "name": "Workshop", "label_name": "Workshop", "printer_count": 3}, {"id": 12, "name": "Office", "label_name": "Office", "printer_count": 1}]}
    c["/farm/label/getUserLabelList"] = c["/farm/label/label"]
    now = 1797400000
    tasks = [{"id": 990001, "name": "Benchy batch x6", "thumbnail": "", "create_time": now - 7200, "total_task": 6, "completed_number": 2, "printer_number": 2, "print_number": 3, "used_filament": 87.6, "total_layers": 240,
              "printer_list": [{"id": 70001, "name": "Kobra S1 - Workshop", "model": "Anycubic Kobra S1", "label_name": "Workshop", "print_number": 3, "current_print_number": 2, "progrees": 47, "task_list": []},
                               {"id": 70002, "name": "Kobra 3 Combo", "model": "Anycubic Kobra 3", "label_name": "Workshop", "print_number": 3, "current_print_number": 1, "progrees": 100, "task_list": []}]},
             {"id": 990002, "name": "Helmet_PLA_0.28mm", "thumbnail": "", "create_time": now - 20000, "total_task": 1, "completed_number": 0, "printer_number": 1, "print_number": 1, "used_filament": 412.0, "total_layers": 870,
              "printer_list": [{"id": 70006, "name": "Kobra 3 Max - Big", "model": "Anycubic Kobra 3 Max", "label_name": "", "print_number": 1, "current_print_number": 1, "progrees": 81, "task_list": []}]}]
    c["/farm/task/list"] = {"code": 1, "msg": "ok", "data": tasks, "pageData": page(len(tasks))}
    msgs = [{"id": 1, "reason_desc": "Filament runout detected on ACE slot 2", "task_name": "Benchy batch x6", "alarm_code": "10213", "device_number": 1, "latest_time": now - 900, "created_time": now - 900, "status": 0},
            {"id": 2, "reason_desc": "Nozzle temperature abnormal", "task_name": "Helmet_PLA_0.28mm", "alarm_code": "10102", "device_number": 1, "latest_time": now - 5400, "created_time": now - 5400, "status": 1},
            {"id": 3, "reason_desc": "Spaghetti detected by AI camera, print paused", "task_name": "Planter_PETG_0.24mm", "alarm_code": "11701", "device_number": 1, "latest_time": now - 86400, "created_time": now - 86400, "status": 1}]
    c["/farm/message/list"] = {"code": 1, "msg": "ok", "data": msgs, "pageData": page(len(msgs))}
    c["/farm/device/bulkProjectList"] = {"code": 1, "msg": "ok", "data": {"list": [{"id": 880010, "name": "Benchy_copy_2.gcode", "status": 0, "sort": 1, "printer_id": 70001}, {"id": 880011, "name": "Benchy_copy_3.gcode", "status": 0, "sort": 2, "printer_id": 70001}]}}

def patch_space(c):
    now = 1797400000
    files = []
    for i, (n, ext, sz, st) in enumerate([("3DBenchy_PLA_0.2mm", "gcode", 3_812_455, 2), ("Planter_PETG_0.24mm", "gcode", 12_544_120, 2), ("Helmet_PLA_0.28mm", "gcode", 48_120_772, 2),
                                          ("Cable_clips_x12", "3mf", 914_002, 1), ("Desk_organizer", "gcode", 7_250_310, 2), ("Calibration_cube_20mm", "gcode", 402_118, 2)]):
        files.append({"id": 77000 + i, "old_filename": f"{n}.{ext}", "filename": f"{n}.{ext}", "file_extension": ext, "size": sz, "status": st, "thumbnail": "",
                      "create_time": now - 3600 * (i + 1) * 7, "update_time": now - 3600 * (i + 1) * 7, "user_lock_space_id": 0, "gcode_id": 66000 + i, "plate_number": 1, "type": 1})
    c["/v3/index/userFiles"] = {"code": 1, "msg": "ok", "data": files, "pageData": {"page": 1, "page_count": 20, "total": len(files)}}
    c["/work/index/getUserStore"] = {"code": 1, "msg": "ok", "data": {"total_bytes": 8 * 1024**3, "used_bytes": int(1.37 * 1024**3), "total": "8.00GB", "used": "1.37GB"}}
