// Fake host pushes for the mock. Inject before the app loads (or paste in the console).
// They call the same window callbacks the native host would call. All data is invented.
window.__mock = {
  topic(model, key, type) { return `anycubic/anycubicCloud/v1/printer/public/${model}/${key}/${type}/report`; },
  msg(type, action, state, data, code = 200) { return JSON.stringify({ type, action, state, code, msgid: 'mock-' + Math.random().toString(16).slice(2), timestamp: Date.now(), data }); },
  // ---- cloud ----
  cloudConnect() { window.cloud_mqtt_event_func_v2 && window.cloud_mqtt_event_func_v2(500, 0, ''); },
  cloud(key, model, type, action, state, data, code) { window.cloud_mqtt_data_func_v2 && window.cloud_mqtt_data_func_v2(this.topic(model, key, type), this.msg(type, action, state, data, code)); },
  cloudBasics(key, model, printing) {
    this.cloud(key, model, 'light', 'query', 'done', { lights: [{ type: 1, status: 1, brightness: 100 }, { type: 2, status: 0, brightness: 0 }, { type: 3, status: 1, brightness: 100 }] });
    this.cloud(key, model, 'fan', 'query', 'done', { fan_speed_pct: printing ? 100 : 0, aux_fan_speed_pct: printing ? 60 : 0, box_fan_level: printing ? 40 : 0 });
  },
  // ---- LAN ---- [identity = |crc32(uuid+uuid)|, modelId, deviceId]
  P: { ks1: [192045005, '20025', 'lanks1dev0001'], k3: [1583946804, '20024', 'lank3dev0002'], k3m: [43094037, '20026', 'lank3mdev0003'] },
  lanConnect(which, code = 0) { const f = window['mach_event_call_v2_' + this.P[which][0]]; f && f(1, code, ''); },
  lan(which, type, action, state, data, code = 200) {
    const [id, mode, dev] = this.P[which];
    const f = window['mach_data_call_v2_' + id];
    f && f(this.topic(mode, dev, type), this.msg(type, action, state, data, code));
  },
  slot(i, t, rgb, status = 5) { return { index: i, status, sku: '', type: t, color: rgb, edit_status: 0, source: 2 }; },
  lanAll(which, mode = 'printing') {
    const printing = mode !== 'idle';
    const proj = { taskid: '9001', filename: which === 'ks1' ? 'Phone_stand_PETG_0.2mm.gcode' : 'Bracket_v2.gcode', progress: 63, curr_layer: 151, total_layers: 240, remain_time: 38, print_time: 64,
      print_status: 1, pause: mode === 'paused' ? 1 : 0, print_speed_mode: 2 };
    this.lan(which, 'info', 'query', 'done', { state: printing ? 'busy' : 'free', is_printing: printing ? 1 : 0, printerName: which === 'ks1' ? 'Kobra S1 (LAN)' : 'Kobra 3 (LAN)',
      firmware_version: '2.4.8.6', machine_mac: 'AA:BB:CC:00:11:22', project: printing ? proj : null, urls: { rtspUrl: location.origin + '/lan/flv' },
      temp: { curr_nozzle_temp: printing ? 240 : 27, target_nozzle_temp: printing ? 240 : 0, curr_hotbed_temp: printing ? 75 : 26, target_hotbed_temp: printing ? 75 : 0 },
      features: { camera_support: 1, preheating_support: 1, calibration_support: 1, auto_leveling_support: 1, vibration_compensation_support: 1, fod_support: 1 },
      print_count: 57, print_total_minutes: 9123, material_used_value: 4210 });
    this.lan(which, 'status', 'query', printing ? 'busy' : 'free', { action_type: printing ? 1 : 0 });
    if (printing) this.lan(which, 'print', 'query', mode === 'paused' ? 'paused' : mode === 'failed' ? 'failed' : 'printing', proj, mode === 'failed' ? 10213 : 200);
    this.lan(which, 'tempature', 'auto', 'done', { curr_nozzle_temp: printing ? 240 : 27, target_nozzle_temp: printing ? 240 : 0, curr_hotbed_temp: printing ? 75 : 26, target_hotbed_temp: printing ? 75 : 0 });
    this.lan(which, 'fan', 'query', 'done', { fan_speed_pct: printing ? 80 : 0, aux_fan_speed_pct: printing ? 30 : 0, box_fan_level: printing ? 50 : 0 });
    this.lan(which, 'light', 'query', 'done', { lights: [{ type: 1, status: 1, brightness: 100 }, { type: 3, status: 0, brightness: 0 }] });
    this.lan(which, 'peripherie', 'query', 'done', { camera: 1, multiColorBox: 1, udisk: 0 });
    this.lan(which, 'properties', 'read', 'done', { assistant_settings: [{ option: 0, value: 1 }, { option: 2, value: 1 }, { option: 3, value: 1 }, { option: 4, value: 0 }, { option: 5, value: 1 }] });
    this.lan(which, 'multiColorBox', 'getInfo', 'done', { multi_color_box: [{ id: 0, model_id: 40001, status: 1, temp: 36, humidity: 28, auto_feed: 1, loaded_slot: 2,
      drying_status: which === 'k3' ? { status: 1, target_temp: 55, duration: 480, remain_time: 312 } : { status: 0 },
      slots: [this.slot(0, 'PLA', [253, 219, 39]), this.slot(1, 'PLA', [206, 56, 69]), this.slot(2, 'PETG', [0, 150, 57]), this.slot(3, '', [0, 0, 0], 4)] }] });
    this.lan(which, 'extfilbox', 'getInfo', 'done', { type: 'TPU', color: [30, 30, 30], loaded: 0 });
  },
  // SSDP: pretend one LAN printer answered on the network
  ssdp(port) {
    const url = `http://127.0.0.1:${port}/lan/ssdp?deviceName=${encodeURIComponent('Kobra 3 (new)')}&modelName=${encodeURIComponent('Anycubic Kobra 3')}&cn=&ctrlType=lan&ip=192.168.1.60`;
    window.device_notify && window.device_notify('uuid:fdm:aa-bb-cc-00-11-99', 'Anycubic Kobra 3', url, 0);
    window.device_notify && window.device_notify('uuid:fdm:aa-bb-cc-00-11-98', 'Anycubic Kobra S1', url.replace('Kobra%203%20(new)', 'Kobra%20S1%20Shop').replace('ctrlType=lan', 'ctrlType=cloud').replace('cn=', 'cn=ABCD1234EFGH5678'), 0);
    window.device_notify && window.device_notify('', '', '', 1);
  },
  // Placeholder camera picture (labelled MOCK) drawn into the app's <video>
  camera() {
    const c = document.createElement('canvas'); c.width = 1280; c.height = 720; const g = c.getContext('2d');
    const draw = () => { const grd = g.createLinearGradient(0, 0, 0, 720); grd.addColorStop(0, '#3a3f44'); grd.addColorStop(1, '#15181b'); g.fillStyle = grd; g.fillRect(0, 0, 1280, 720);
      g.fillStyle = '#2a2d30'; g.fillRect(140, 520, 1000, 120); g.fillStyle = '#5aa06a'; g.fillRect(520, 400, 240, 120);
      g.fillStyle = '#777'; g.fillRect(590, 120, 100, 90); g.fillStyle = 'rgba(255,255,255,.55)'; g.font = '28px sans-serif'; g.fillText('MOCK CAMERA PLACEHOLDER', 40, 680); requestAnimationFrame(draw); };
    draw();
    const v = document.querySelector('video'); v.srcObject = c.captureStream(15); v.muted = true; v.play();
  },
};
